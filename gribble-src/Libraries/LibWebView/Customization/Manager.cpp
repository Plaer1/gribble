/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Hex.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/Random.h>
#include <AK/StdLibExtras.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>
#include <LibWebCommon/Customization/URLMatcher.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
#include <LibWebCommon/Customization/UserCSSVariables.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/Customization/UserCSSCompilerDispatcher.h>
#include <LibWebView/Customization/UserscriptMetadata.h>

namespace WebView::Customization {

static constexpr size_t MAX_PROVENANCE_BYTES = 64 * 1024;
static constexpr size_t MAX_PROVENANCE_DIRECTIVES = 4096;
static constexpr size_t MAX_REVIEW_TEXT_BYTES = 512;
static constexpr size_t MAX_PREVIEW_RESOURCES = 100;

static Error invalid_source(StringView message = "Customization source is invalid"sv)
{
    return Error::from_string_view(message);
}

struct CompiledStyleInput {
    UserCSSCompiler::CompilerKind kind;
    String source_body;
    String modify_vars_json;
    String resolved_variables_digest;
};

static Optional<UserCSSCompiler::CompilerKind> compiler_kind_for_preprocessor(Web::Customization::UserCSSPreprocessor preprocessor)
{
    switch (preprocessor) {
    case Web::Customization::UserCSSPreprocessor::Less:
        return UserCSSCompiler::CompilerKind::Less;
    case Web::Customization::UserCSSPreprocessor::Stylus:
        return UserCSSCompiler::CompilerKind::Stylus;
    case Web::Customization::UserCSSPreprocessor::Default:
    case Web::Customization::UserCSSPreprocessor::Uso:
        return {};
    }
    VERIFY_NOT_REACHED();
}

static bool valid_stylus_variable_name(StringView name)
{
    if (name.is_empty() || name == "-"sv)
        return false;
    auto first = static_cast<u8>(name[0]);
    if (!is_ascii_alpha(first) && first != '_' && first != '-')
        return false;
    return all_of(name.bytes(), [](auto byte) { return is_ascii_alphanumeric(byte) || byte == '_' || byte == '-'; });
}

static ErrorOr<CompiledStyleInput> compiled_style_input(StringView source, StringView variable_override_record)
{
    auto metadata = Web::Customization::parse_usercss_metadata(source);
    if (!metadata.is_valid() || !metadata.metadata.has_value())
        return Error::from_string_literal("The candidate is not valid UserCSS");
    auto kind = compiler_kind_for_preprocessor(metadata.metadata->preprocessor);
    if (!kind.has_value())
        return Error::from_string_literal("Only Less and Stylus UserCSS can be compiled");
    auto overrides_json = TRY(JsonValue::from_string(variable_override_record));
    if (!overrides_json.is_object())
        return Error::from_string_literal("Stored UserCSS variable overrides are not an object");
    Vector<Web::Customization::UserCSSVariableOverride> overrides;
    bool all_strings = true;
    overrides_json.as_object().for_each_member([&](String const& name, JsonValue const& value) {
        if (!value.is_string()) {
            all_strings = false;
            return;
        }
        overrides.append({ name, value.as_string() });
    });
    if (!all_strings)
        return Error::from_string_literal("Stored UserCSS variable overrides contain a non-string value");
    auto resolved = TRY(Web::Customization::resolve_usercss_variable_values(metadata.metadata->variables, overrides));
    JsonObject modify_vars;
    for (auto const& variable : resolved.variables) {
        String compiler_name;
        if (*kind == UserCSSCompiler::CompilerKind::Less)
            compiler_name = TRY(String::formatted("@{}", variable.name));
        else {
            if (!valid_stylus_variable_name(variable.name.bytes_as_string_view()))
                return Error::from_string_literal("A UserCSS variable name is not a supported Stylus identifier");
            compiler_name = variable.name;
        }
        modify_vars.set(compiler_name, variable.value);
    }
    StringBuilder source_body;
    auto metadata_range = metadata.metadata->metadata_comment_range;
    source_body.append(source.substring_view(0, metadata_range.start));
    source_body.append(source.substring_view(metadata_range.end));
    return CompiledStyleInput {
        .kind = *kind,
        .source_body = TRY(source_body.to_string()),
        .modify_vars_json = modify_vars.serialized(),
        .resolved_variables_digest = TRY(compiled_style_variables_digest(source, variable_override_record)),
    };
}

static ErrorOr<String> source_sha256(StringView source)
{
    auto digest = Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, source.bytes());
    return String::from_byte_string(encode_hex(digest.bytes()));
}

static void append_diagnostic(SourcePreview& preview, StringView code, StringView message, size_t line, bool is_error)
{
    auto bounded_string = [](StringView input, size_t maximum_bytes) {
        auto length = min(input.bytes().size(), maximum_bytes);
        while (true) {
            auto candidate = String::from_utf8(input.bytes().slice(0, length));
            if (!candidate.is_error())
                return candidate.release_value();
            VERIFY(length > 0);
            --length;
        }
    };
    ManagerDiagnostic diagnostic { bounded_string(code, 64), bounded_string(message, MAX_REVIEW_TEXT_BYTES), line, is_error };
    if (is_error)
        preview.has_errors = true;

    if (preview.diagnostics.size() < Manager::maximum_diagnostics) {
        preview.diagnostics.append(AK::move(diagnostic));
        return;
    }

    // Keep at least one actionable error visible even when earlier warnings filled the diagnostic cap.
    if (is_error) {
        for (auto& existing : preview.diagnostics) {
            if (!existing.is_error) {
                existing = AK::move(diagnostic);
                return;
            }
        }
    }
}

static ErrorOr<String> serialize_directives(ReadonlySpan<Directive> directives)
{
    if (directives.size() > MAX_PROVENANCE_DIRECTIVES)
        return invalid_source("Customization metadata contains too many directives"sv);

    JsonArray values;
    for (auto const& directive : directives) {
        JsonObject value;
        value.set("name"sv, directive.name);
        value.set("value"sv, directive.value);
        value.set("line"sv, directive.line);
        values.must_append(AK::move(value));
    }
    JsonObject provenance;
    provenance.set("version"sv, 1);
    provenance.set("directives"sv, AK::move(values));
    auto serialized = provenance.serialized();
    if (serialized.bytes().size() > MAX_PROVENANCE_BYTES)
        return invalid_source("Customization metadata exceeds its storage limit"sv);
    return serialized;
}

static ErrorOr<String> serialize_usercss_directives(ReadonlySpan<Web::Customization::UserCSSDirective> directives)
{
    if (directives.size() > MAX_PROVENANCE_DIRECTIVES)
        return invalid_source("UserCSS metadata contains too many directives"sv);

    JsonArray values;
    for (auto const& directive : directives) {
        JsonObject value;
        value.set("name"sv, directive.key);
        value.set("value"sv, directive.value);
        value.set("line"sv, directive.line);
        values.must_append(AK::move(value));
    }
    JsonObject provenance;
    provenance.set("version"sv, 1);
    provenance.set("directives"sv, AK::move(values));
    auto serialized = provenance.serialized();
    if (serialized.bytes().size() > MAX_PROVENANCE_BYTES)
        return invalid_source("UserCSS metadata exceeds its storage limit"sv);
    return serialized;
}

static bool diagnostics_have_errors(SourcePreview const& preview)
{
    return preview.has_errors || preview.diagnostics.contains([](auto const& diagnostic) { return diagnostic.is_error; });
}

static bool contains_string(ReadonlySpan<String> values, StringView needle)
{
    for (auto const& value : values) {
        if (value == needle)
            return true;
    }
    return false;
}

static void append_unique(Vector<String>& values, String value)
{
    if (!contains_string(values, value))
        values.append(AK::move(value));
}

static ErrorOr<Installation> parse_installation(Kind kind, String id, String source, bool is_local_edit, i64 order, bool enabled, SourcePreview& preview)
{
    if (source.bytes().size() > Manager::maximum_source_bytes) {
        append_diagnostic(preview, "source-too-large"sv, "Source exceeds the 2 MiB manager limit"sv, 0, true);
        return invalid_source();
    }
    if (kind != Kind::Script && kind != Kind::Style)
        return invalid_source("Unknown customization kind"sv);

    preview.kind = kind;
    Installation installation {
        .id = AK::move(id),
        .kind = kind,
        .name = {},
        .version = {},
        .source = source,
        .provenance_json = "{}"_string,
        .grants = {},
        .dependencies = {},
        .order = order,
        .enabled = enabled,
        .has_local_edits = is_local_edit,
    };

    if (kind == Kind::Script) {
        auto parsed = parse_userscript_metadata(source);
        for (auto const& diagnostic : parsed.diagnostics)
            append_diagnostic(preview, diagnostic.code, diagnostic.message, diagnostic.line, diagnostic.severity == DiagnosticSeverity::Error);
        if (!parsed.metadata.has_value())
            return invalid_source("Userscript metadata could not be parsed"sv);

        auto& metadata = *parsed.metadata;
        if (!metadata.name.has_value() || metadata.name->is_empty())
            append_diagnostic(preview, "missing-name"sv, "Userscript metadata needs a non-empty @name"sv, 0, true);
        if (diagnostics_have_errors(preview))
            return invalid_source("Userscript metadata contains errors"sv);

        installation.name = metadata.name.value_or("Unnamed userscript"_string);
        installation.version = metadata.version.value_or(String {});
        installation.grants = metadata.grants;
        for (auto const& dependency : metadata.require_urls)
            installation.dependencies.append(dependency.serialize());
        preview.name = installation.name;
        preview.version = installation.version;
        preview.description = metadata.description.value_or(String {});
        for (auto const& grant : metadata.grants)
            append_unique(preview.requested_grants, grant);
        for (auto const& dependency : metadata.require_urls)
            preview.dependencies.append(dependency.serialize());
        preview.total_resources = metadata.resources.size();
        for (size_t index = 0; index < min(metadata.resources.size(), MAX_PREVIEW_RESOURCES); ++index) {
            auto const& resource = metadata.resources[index];
            auto display_url = resource.url.serialize_for_display();
            preview.resources.append({
                .name = resource.name,
                .url = TRY(String::from_utf8(display_url.bytes())),
                .line = resource.line,
            });
        }
        for (auto const& directive : metadata.unknown_directives)
            append_unique(preview.unknown_metadata, MUST(String::formatted("@{}", directive.name)));
        installation.provenance_json = TRY(serialize_directives(metadata.raw_directives));
    } else {
        auto parsed = Web::Customization::parse_usercss_metadata(source);
        for (auto const& diagnostic : parsed.diagnostics)
            append_diagnostic(preview, diagnostic.code, diagnostic.message, diagnostic.line, diagnostic.severity == Web::Customization::UserCSSDiagnosticSeverity::Error);
        if (!parsed.metadata.has_value())
            return invalid_source("UserCSS metadata could not be parsed"sv);

        auto& metadata = *parsed.metadata;
        if (!metadata.name.has_value() || metadata.name->is_empty())
            append_diagnostic(preview, "missing-name"sv, "UserCSS metadata needs a non-empty name"sv, 0, true);
        if (diagnostics_have_errors(preview))
            return invalid_source("UserCSS metadata contains errors"sv);

        installation.name = metadata.name.value_or("Unnamed user style"_string);
        installation.version = metadata.version.value_or(String {});
        preview.name = installation.name;
        preview.version = installation.version;
        preview.description = metadata.description.value_or(String {});
        for (auto const& directive : metadata.unknown_directives)
            append_unique(preview.unknown_metadata, MUST(String::formatted("@{}", directive.key)));
        for (auto const& variable : metadata.variables)
            preview.variables.append(MUST(String::formatted("{}: {}", variable.name, variable.label)));
        installation.provenance_json = TRY(serialize_usercss_directives(metadata.directives));
    }

    preview.valid = !diagnostics_have_errors(preview);
    if (!preview.valid)
        return invalid_source("Customization source contains metadata errors"sv);
    return installation;
}

ErrorOr<NonnullOwnPtr<Manager>> Manager::create(NonnullRefPtr<Database::Database> database)
{
    TRY(Store::migrate_schema(*database));
    auto store = TRY(Store::create(AK::move(database)));
    return adopt_own(*new Manager(AK::move(store)));
}

static ErrorOr<Installation> parse_bundled_userscript(StringView installation_id, StringView source)
{
    SourcePreview preview;
    auto installation = TRY(parse_installation(Kind::Script, TRY(String::from_utf8(installation_id)), TRY(String::from_utf8(source)), false, 0, true, preview));
    auto metadata = parse_userscript_metadata(source);
    if (!preview.valid || !metadata.metadata.has_value() || !installation.grants.is_empty() || !installation.dependencies.is_empty()
        || preview.total_resources != 0 || metadata.metadata->update_url.has_value() || metadata.metadata->download_url.has_value())
        return Error::from_string_literal("Bundled userscript must be valid and request no capabilities, dependencies, resources, or update URLs");
    return installation;
}

ErrorOr<void> Manager::install_bundled_github_repository_file_list_userscript_once(StringView source)
{
    auto installation = TRY(parse_bundled_userscript("gribble-github-repository-file-list"sv, source));
    if (TRY(m_store->install_bundled_example_once(installation, "GribbleBundledGitHubRepositoryFileList"sv)) == Database::MigrationOutcome::DatabaseTooNew)
        return Error::from_string_literal("Bundled GitHub userscript receipt is newer than this build understands");
    return {};
}

ErrorOr<void> Manager::install_bundled_youtube_windowed_userscript_once(StringView source)
{
    auto installation = TRY(parse_bundled_userscript("gribble-youtube-windowed-fullscreen"sv, source));
    // The original and interim bundles both used version 1.0.0.
    static constexpr StringView superseded_source_digests[] = {
        "f42625e6fc6cedf8f73e224252d2cf0449f99ff571217eb163df49410a870bc0"sv,
        "4ce82f7950f665ddfa06dd3b7a4d39dbd1464288770c6d1664462efca20cc395"sv,
    };
    static constexpr StringView second_upgrade_digests[] = {
        "e214dbcc84d6c68b50d63ad25892ecf17e3d65c4277af3353a505a640dd9e37f"sv,
    };
    static constexpr StringView third_upgrade_digests[] = {
        "8791f09d5ddce2326072d0139a4fd3d0f1b5402410e520218f21ae8601245c18"sv,
    };
    ReadonlySpan<StringView> first_upgrade;
    ReadonlySpan<StringView> second_upgrade;
    ReadonlySpan<StringView> third_upgrade;
    if (installation.version == "1.1.0"sv || installation.version == "1.2.0"sv || installation.version == "1.3.0"sv)
        first_upgrade = superseded_source_digests;
    if (installation.version == "1.2.0"sv || installation.version == "1.3.0"sv)
        second_upgrade = second_upgrade_digests;
    if (installation.version == "1.3.0"sv)
        third_upgrade = third_upgrade_digests;
    auto outcome = TRY(m_store->install_bundled_youtube_windowed_userscript_once(installation, first_upgrade, second_upgrade, third_upgrade));
    if (outcome == Database::MigrationOutcome::DatabaseTooNew)
        return Error::from_string_literal("Bundled YouTube userscript receipt is newer than this build understands");
    return {};
}

ErrorOr<void> Manager::install_bundled_comic_clank_style_once(StringView source)
{
    SourcePreview preview;
    auto style = TRY(parse_installation(Kind::Style, "gribble-comic-clankify-everything"_string, TRY(String::from_utf8(source)), false, 0, false, preview));
    if (TRY(m_store->install_bundled_example_once(style, "GribbleBundledComicClankify"sv)) == Database::MigrationOutcome::DatabaseTooNew)
        return Error::from_string_literal("Bundled style receipt is newer than this build understands");
    return {};
}

Manager::Manager(NonnullOwnPtr<Store> store)
    : m_store(AK::move(store))
{
}

Manager::~Manager() = default;

Runtime& Manager::runtime(BrowsingSession& session)
{
    if (!m_runtime)
        m_runtime = make<Runtime>(*this, session);
    return *m_runtime;
}

void Manager::notify_changed(StringView installation_id)
{
    if (m_runtime)
        m_runtime->installation_changed(installation_id);
}

ErrorOr<String> Manager::style_variable_overrides(StringView installation_id)
{
    auto value = TRY(m_store->get_value(installation_id, style_variables_value_key));
    if (!value.has_value())
        return "{}"_string;
    return value->data;
}

ErrorOr<void> Manager::set_style_variable_overrides(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, StringView json_object)
{
    auto active = TRY(m_store->active_revisioned_installation(installation_id));
    if (!active.has_value() || active->installation.kind != Kind::Style || active->installation_incarnation != expected_installation_incarnation || active->revision != expected_active_revision || active->mutation_generation != expected_mutation_generation)
        return Error::from_string_literal("Variables can only be set on the expected active style revision");
    auto metadata = Web::Customization::parse_usercss_metadata(active->installation.source);
    if (metadata.is_valid() && metadata.metadata.has_value() && compiler_kind_for_preprocessor(metadata.metadata->preprocessor).has_value())
        return Error::from_string_literal("Compiled style variable changes must compile before they are saved");
    auto parsed = TRY(JsonValue::from_string(json_object));
    if (!parsed.is_object())
        return Error::from_string_literal("Style variable overrides must be a JSON object");
    bool all_strings = true;
    parsed.as_object().for_each_member([&](auto const&, JsonValue const& value) {
        if (!value.is_string())
            all_strings = false;
    });
    if (!all_strings)
        return Error::from_string_literal("Style variable override values must be strings");
    TRY(m_store->set_value_for_active_style(installation_id, expected_installation_incarnation, expected_active_revision, expected_mutation_generation, style_variables_value_key, parsed.serialized()));
    if (m_runtime)
        m_runtime->broadcast_user_styles_if_changed();
    return {};
}

ErrorOr<void> Manager::compile_active_style_variables(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, String replacement_variable_record, u64 session_id, AsyncMutationCompletion completion)
{
    auto active = TRY(m_store->active_revisioned_installation(installation_id));
    if (!active.has_value() || active->installation.kind != Kind::Style || active->installation_incarnation != expected_installation_incarnation || active->revision != expected_active_revision || active->mutation_generation != expected_mutation_generation)
        return Error::from_string_literal("Variables can only be compiled for the expected active style revision");
    auto compile_input = TRY(compiled_style_input(active->installation.source, replacement_variable_record));
    auto compiler_kind = compile_input.kind;
    auto source_digest = TRY(source_sha256(active->installation.source));
    auto previous_variable = TRY(m_store->get_value(installation_id, style_variables_value_key));
    Optional<String> expected_variable_record;
    if (previous_variable.has_value())
        expected_variable_record = previous_variable->data;
    auto variable_digest = AK::move(compile_input.resolved_variables_digest);
    auto source = active->installation.source;
    auto id = TRY(String::from_utf8(installation_id));
    auto incarnation = TRY(String::from_utf8(expected_installation_incarnation));
    auto job_id = id;
    auto job_incarnation = incarnation;
    auto weak_manager = make_weak_ptr();
    auto compiler_source = AK::move(compile_input.source_body);
    auto dispatched = UserCSSCompilerDispatcher::the().submit(session_id, compiler_kind, job_id, job_incarnation, AK::move(compiler_source), AK::move(compile_input.modify_vars_json), [weak_manager, completion = AK::move(completion), id = AK::move(id), incarnation = AK::move(incarnation), compiler_kind, expected_active_revision, expected_mutation_generation, expected_variable_record = AK::move(expected_variable_record), replacement_variable_record = AK::move(replacement_variable_record), source_digest = AK::move(source_digest), variable_digest = AK::move(variable_digest)](UserCSSCompiler::Result result) mutable {
        auto* manager = weak_manager.ptr();
        if (!manager) {
            completion(Error::from_string_literal("The customization session closed before style compilation completed"));
            return;
        }
        if (!result.success) {
            completion(Error::from_string_literal("Style compilation failed; the prior variable values remain active"));
            return;
        }
        if (result.compiler_identity != UserCSSCompiler::compiler_identity_for_kind(compiler_kind)) {
            completion(Error::from_string_literal("The style helper identity changed; variable values were not saved"));
            return;
        }
        auto current = manager->m_store->active_revisioned_installation(id);
        if (current.is_error() || !current.value().has_value()
            || current.value()->installation_incarnation != incarnation
            || current.value()->revision != expected_active_revision
            || current.value()->mutation_generation != expected_mutation_generation) {
            completion(Error::from_string_literal("The active style changed while it was compiling"));
            return;
        }
        auto current_source_digest = source_sha256(current.value()->installation.source);
        if (current_source_digest.is_error() || current_source_digest.value() != source_digest) {
            completion(Error::from_string_literal("The active style changed while it was compiling"));
            return;
        }
        CompiledStyleArtifact artifact {
            .compiler_identity = AK::move(result.compiler_identity),
            .source_digest = AK::move(source_digest),
            .resolved_variables_digest = AK::move(variable_digest),
            .css = AK::move(result.css),
        };
        auto saved = manager->m_store->set_active_style_variables_with_compiled_style(id, incarnation, expected_active_revision, expected_mutation_generation, expected_variable_record.has_value() ? Optional<StringView> { *expected_variable_record } : Optional<StringView> {}, replacement_variable_record, artifact);
        if (saved.is_error()) {
            completion(saved.release_error());
            return;
        }
        if (manager->m_runtime)
            manager->m_runtime->broadcast_user_styles_if_changed();
        completion({});
    });
    if (dispatched.is_error())
        return dispatched.release_error();
    return {};
}

ErrorOr<void> Manager::recompile_active_style(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u64 session_id, AsyncMutationCompletion completion)
{
    auto active = TRY(m_store->active_revisioned_installation(installation_id));
    if (!active.has_value() || active->installation.kind != Kind::Style || active->installation_incarnation != expected_installation_incarnation || active->revision != expected_active_revision || active->mutation_generation != expected_mutation_generation)
        return Error::from_string_literal("Only the expected active style revision can be recompiled");
    auto override_value = TRY(m_store->get_value(installation_id, style_variables_value_key));
    Optional<String> expected_variable_record;
    String override_record = "{}"_string;
    if (override_value.has_value()) {
        expected_variable_record = override_value->data;
        override_record = override_value->data;
    }
    auto compile_input = TRY(compiled_style_input(active->installation.source, override_record));
    auto compiler_kind = compile_input.kind;
    auto source = active->installation.source;
    auto source_digest_value = TRY(source_sha256(source));
    auto variable_digest = AK::move(compile_input.resolved_variables_digest);
    auto id = TRY(String::from_utf8(installation_id));
    auto incarnation = TRY(String::from_utf8(expected_installation_incarnation));
    auto job_id = id;
    auto job_incarnation = incarnation;
    auto weak_manager = make_weak_ptr();
    auto compiler_source = AK::move(compile_input.source_body);
    auto dispatched = UserCSSCompilerDispatcher::the().submit(session_id, compiler_kind, job_id, job_incarnation, AK::move(compiler_source), AK::move(compile_input.modify_vars_json), [weak_manager, completion = AK::move(completion), id = AK::move(id), incarnation = AK::move(incarnation), compiler_kind, expected_active_revision, expected_mutation_generation, expected_variable_record = AK::move(expected_variable_record), source_digest_value = AK::move(source_digest_value), variable_digest = AK::move(variable_digest)](UserCSSCompiler::Result result) mutable {
        auto* manager = weak_manager.ptr();
        if (!manager) {
            completion(Error::from_string_literal("The customization session closed before style compilation completed"));
            return;
        }
        if (!result.success) {
            completion(Error::from_string_literal("Style compilation failed; no active style data changed"));
            return;
        }
        if (result.compiler_identity != UserCSSCompiler::compiler_identity_for_kind(compiler_kind)) {
            completion(Error::from_string_literal("The style helper identity changed; no active style data changed"));
            return;
        }
        auto current = manager->m_store->active_revisioned_installation(id);
        if (current.is_error() || !current.value().has_value()
            || current.value()->installation_incarnation != incarnation
            || current.value()->revision != expected_active_revision
            || current.value()->mutation_generation != expected_mutation_generation) {
            completion(Error::from_string_literal("The active style changed while it was compiling"));
            return;
        }
        CompiledStyleArtifact artifact {
            .compiler_identity = AK::move(result.compiler_identity),
            .source_digest = AK::move(source_digest_value),
            .resolved_variables_digest = AK::move(variable_digest),
            .css = AK::move(result.css),
        };
        auto stored = manager->m_store->store_active_compiled_style_artifact(id, incarnation, expected_active_revision, expected_mutation_generation, expected_variable_record.has_value() ? Optional<StringView> { *expected_variable_record } : Optional<StringView> {}, artifact);
        if (stored.is_error()) {
            completion(stored.release_error());
            return;
        }
        if (manager->m_runtime)
            manager->m_runtime->broadcast_user_styles_if_changed();
        completion({});
    });
    if (dispatched.is_error())
        return dispatched.release_error();
    return {};
}

ErrorOr<void> Manager::rollback_with_compilation(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u64 session_id, AsyncMutationCompletion completion)
{
    auto active = TRY(m_store->active_revisioned_installation(installation_id));
    if (!active.has_value() || active->installation_incarnation != expected_installation_incarnation || active->revision != expected_active_revision || active->mutation_generation != expected_mutation_generation)
        return Error::from_string_literal("Only the expected active revision can be rolled back");
    auto target = TRY(m_store->previous_revisioned_installation(installation_id, expected_active_revision));
    if (!target.has_value())
        return Error::from_string_literal("No previous customization revision");
    auto metadata = Web::Customization::parse_usercss_metadata(target->installation.source);
    if (target->installation.kind != Kind::Style || !metadata.is_valid() || !metadata.metadata.has_value() || !compiler_kind_for_preprocessor(metadata.metadata->preprocessor).has_value()) {
        auto result = rollback(installation_id, expected_installation_incarnation, expected_active_revision, expected_mutation_generation);
        completion(AK::move(result));
        return {};
    }

    auto variable_value = TRY(m_store->get_value(installation_id, style_variables_value_key));
    Optional<String> expected_variable_record;
    String override_record = "{}"_string;
    if (variable_value.has_value()) {
        expected_variable_record = variable_value->data;
        override_record = variable_value->data;
    }
    auto compile_input = TRY(compiled_style_input(target->installation.source, override_record));
    auto compiler_kind = compile_input.kind;
    auto source_hash = TRY(source_sha256(target->installation.source));
    auto variable_hash = AK::move(compile_input.resolved_variables_digest);
    auto id = TRY(String::from_utf8(installation_id));
    auto incarnation = TRY(String::from_utf8(expected_installation_incarnation));
    auto target_source_digest = TRY(digest(*target));
    auto active_source_digest = TRY(digest(*active));
    auto job_id = id;
    auto job_incarnation = incarnation;
    auto compiler_source = AK::move(compile_input.source_body);
    auto target_revision = target->revision;
    auto weak_manager = make_weak_ptr();
    auto dispatched = UserCSSCompilerDispatcher::the().submit(session_id, compiler_kind, job_id, job_incarnation, AK::move(compiler_source), AK::move(compile_input.modify_vars_json), [weak_manager, completion = AK::move(completion), id = AK::move(id), incarnation = AK::move(incarnation), compiler_kind, target_revision, expected_active_revision, expected_mutation_generation, expected_variable_record = AK::move(expected_variable_record), target_source_digest = AK::move(target_source_digest), active_source_digest = AK::move(active_source_digest), source_hash = AK::move(source_hash), variable_hash = AK::move(variable_hash)](UserCSSCompiler::Result result) mutable {
        auto* manager = weak_manager.ptr();
        if (!manager) {
            completion(Error::from_string_literal("The customization session closed before style compilation completed"));
            return;
        }
        if (!result.success) {
            completion(Error::from_string_literal("The previous style revision could not be compiled; the active style was preserved"));
            return;
        }
        if (result.compiler_identity != UserCSSCompiler::compiler_identity_for_kind(compiler_kind)) {
            completion(Error::from_string_literal("The style helper identity changed; the active style was preserved"));
            return;
        }
        auto active_now = manager->m_store->active_revisioned_installation(id);
        auto target_now = manager->m_store->revisioned_installation(id, target_revision);
        if (active_now.is_error() || target_now.is_error() || !active_now.value().has_value() || !target_now.value().has_value()
            || active_now.value()->installation_incarnation != incarnation
            || active_now.value()->revision != expected_active_revision
            || active_now.value()->mutation_generation != expected_mutation_generation) {
            completion(Error::from_string_literal("The active or previous style revision changed during compilation"));
            return;
        }
        auto active_hash = digest(active_now.value().value());
        auto target_hash = digest(target_now.value().value());
        if (active_hash.is_error() || target_hash.is_error() || active_hash.value() != active_source_digest || target_hash.value() != target_source_digest) {
            completion(Error::from_string_literal("The active or previous style revision changed during compilation"));
            return;
        }
        CompiledStyleArtifact artifact {
            .compiler_identity = AK::move(result.compiler_identity),
            .source_digest = AK::move(source_hash),
            .resolved_variables_digest = AK::move(variable_hash),
            .css = AK::move(result.css),
        };
        auto rolled_back = manager->m_store->rollback_with_compiled_style(id, incarnation, expected_active_revision, expected_mutation_generation, target_revision, expected_variable_record.has_value() ? Optional<StringView> { *expected_variable_record } : Optional<StringView> {}, artifact);
        if (rolled_back.is_error()) {
            completion(rolled_back.release_error());
            return;
        }
        manager->invalidate_reviews(id);
        manager->notify_changed(id);
        completion({});
    });
    if (dispatched.is_error())
        return dispatched.release_error();
    return {};
}

ErrorOr<Vector<Summary>> Manager::list(size_t offset, size_t limit)
{
    return list(""sv, {}, offset, limit);
}

ErrorOr<Vector<Summary>> Manager::list(StringView query, Optional<Kind> kind, size_t offset, size_t limit)
{
    auto page = TRY(list_page(query, kind, offset, limit));
    return AK::move(page.items);
}

ErrorOr<SummarySearchPage> Manager::list_page(StringView query, Optional<Kind> kind, size_t offset, size_t limit, Optional<bool> enabled, Optional<bool> has_site_overrides, SummarySortOrder sort_order)
{
    if (limit == 0 || limit > 100)
        return invalid_source("Customization page size must be between 1 and 100"sv);
    if (query.bytes().size() > 128 || String::from_utf8(query).is_error())
        return invalid_source("Customization search must be valid UTF-8 and at most 128 bytes"sv);
    if (sort_order != SummarySortOrder::ExecutionOrder && sort_order != SummarySortOrder::Name)
        return invalid_source("Invalid customization list sort order"sv);
    return m_store->search_installations_page(query, kind, offset, limit, enabled, has_site_overrides, sort_order);
}

ErrorOr<Optional<RevisionedInstallation>> Manager::active(StringView installation_id)
{
    return m_store->active_revisioned_installation(installation_id);
}

ErrorOr<bool> Manager::preview_script_match(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, URL::URL const& url, bool is_subframe)
{
    auto active_installation = TRY(m_store->active_revisioned_installation(installation_id));
    if (!active_installation.has_value() || active_installation->installation.kind != Kind::Script)
        return Error::from_string_literal("Selected userscript is no longer available");
    if (active_installation->revision != expected_active_revision || active_installation->installation_incarnation != expected_installation_incarnation)
        return Error::from_string_literal("Selected userscript changed since this page was loaded");

    auto parsed = parse_userscript_metadata(active_installation->installation.source);
    if (!parsed.metadata.has_value())
        return Error::from_string_literal("Selected userscript metadata is invalid");
    auto const& metadata = *parsed.metadata;
    auto matcher_result = Web::Customization::URLMatcher::create({
        .matches = metadata.matches,
        .includes = metadata.includes,
        .excludes = metadata.excludes,
        .exclude_matches = metadata.exclude_matches,
        .noframes = metadata.noframes,
    });
    if (matcher_result.is_error())
        return Error::from_string_view(matcher_result.error().bytes_as_string_view());
    auto result = TRY(matcher_result.value().matches(url, { .is_subframe = is_subframe }));
    auto current_installation = TRY(m_store->active_revisioned_installation(installation_id));
    if (!current_installation.has_value() || current_installation->revision != expected_active_revision
        || current_installation->installation_incarnation != expected_installation_incarnation)
        return Error::from_string_literal("Selected userscript changed during match preview");
    return result;
}

static StringView user_style_condition_kind_name(Web::Customization::UserCSSSectionConditionKind kind)
{
    using Kind = Web::Customization::UserCSSSectionConditionKind;
    switch (kind) {
    case Kind::Url:
        return "url"sv;
    case Kind::UrlPrefix:
        return "url-prefix"sv;
    case Kind::Domain:
        return "domain"sv;
    case Kind::Regexp:
        return "regexp"sv;
    }
    VERIFY_NOT_REACHED();
}

ErrorOr<UserStyleSectionPreview> Manager::preview_user_style_sections(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, URL::URL const& url, size_t offset)
{
    auto active_installation = TRY(m_store->active_revisioned_installation(installation_id));
    if (!active_installation.has_value() || active_installation->installation.kind != Kind::Style)
        return Error::from_string_literal("Selected UserCSS style is no longer available");
    if (active_installation->revision != expected_active_revision || active_installation->installation_incarnation != expected_installation_incarnation)
        return Error::from_string_literal("Selected UserCSS style changed since this page was loaded");

    // Mirror the section selector used by build_user_style_bundle(), but return only counts.
    // The preview never exposes CSS source, constructs a stylesheet, or participates in policy.
    auto sections = TRY(Web::Customization::UserCSSSectionSet::parse(active_installation->installation.source));
    if (!sections.is_valid())
        return Error::from_string_literal("Selected UserCSS section syntax is invalid");
    if (offset > sections.sections().size())
        return Error::from_string_literal("UserCSS section preview offset is out of range");

    UserStyleSectionPreview result {
        .matching_ranges = 0,
        .total_ranges = sections.sections().size(),
        .offset = offset,
        .sections = {},
    };
    auto page_end = min(sections.sections().size(), offset + UserStyleSectionPreview::maximum_page_size);
    auto source = sections.source().bytes_as_string_view();
    for (size_t section_index = 0; section_index < sections.sections().size(); ++section_index) {
        auto matches = TRY(sections.matches_section(section_index, url));
        if (matches)
            ++result.matching_ranges;

        if (section_index < offset || section_index >= page_end)
            continue;

        auto const& section = sections.sections()[section_index];
        size_t end_line = section.line;
        auto range = section.source_range;
        if (range.end <= source.length() && range.start <= range.end) {
            for (size_t byte_offset = range.start; byte_offset < range.end; ++byte_offset) {
                if (source[byte_offset] == '\n')
                    ++end_line;
            }
        }

        String scope;
        if (section.conditions.is_empty()) {
            scope = "global"_string;
        } else {
            StringBuilder builder;
            Vector<Web::Customization::UserCSSSectionConditionKind> seen_kinds;
            for (size_t condition_index = 0; condition_index < section.conditions.size(); ++condition_index) {
                auto kind = section.conditions[condition_index].kind;
                if (seen_kinds.contains([&](auto seen) { return seen == kind; }))
                    continue;
                if (!seen_kinds.is_empty())
                    builder.append(", "sv);
                builder.append(user_style_condition_kind_name(kind));
                seen_kinds.append(kind);
            }
            scope = TRY(builder.to_string());
        }
        result.sections.append({
            .index = section_index + 1,
            .start_line = section.line,
            .end_line = end_line,
            .matches = matches,
            .scope = AK::move(scope),
        });
    }
    result.has_more = page_end < sections.sections().size();

    auto current_installation = TRY(m_store->active_revisioned_installation(installation_id));
    if (!current_installation.has_value() || current_installation->revision != expected_active_revision
        || current_installation->installation_incarnation != expected_installation_incarnation)
        return Error::from_string_literal("Selected UserCSS style changed during section preview");
    return result;
}

ErrorOr<SourcePreview> Manager::preview_source(Kind kind, StringView source)
{
    SourcePreview preview;
    if (source.bytes().size() > maximum_source_bytes) {
        append_diagnostic(preview, "source-too-large"sv, "Source exceeds the 2 MiB manager limit"sv, 0, true);
        return preview;
    }

    auto owned_source = String::from_utf8(source);
    if (owned_source.is_error()) {
        append_diagnostic(preview, "invalid-utf8"sv, "Source is not valid UTF-8"sv, 0, true);
        return preview;
    }
    auto parsed = parse_installation(kind, "preview"_string, owned_source.release_value(), false, 0, true, preview);
    if (parsed.is_error())
        preview.valid = false;
    return preview;
}

ErrorOr<Installation> Manager::derive_installation(Optional<StringView> existing_installation_id, Kind kind, String source, bool is_local_edit, i64 order, bool enabled, SourcePreview& preview)
{
    auto id = existing_installation_id.has_value() ? TRY(String::from_utf8(*existing_installation_id)) : generate_random_uuid();
    return parse_installation(kind, AK::move(id), AK::move(source), is_local_edit, order, enabled, preview);
}

ErrorOr<StagedReview> Manager::stage_source(Optional<StringView> existing_installation_id, Kind kind, String source, bool is_local_edit, i64 order, bool enabled, Optional<URL::URL> install_url, Optional<StringView> expected_installation_incarnation, Optional<i64> expected_mutation_generation)
{
    SourcePreview preview;
    auto installation = TRY(derive_installation(existing_installation_id, kind, AK::move(source), is_local_edit, order, enabled, preview));
    // Keep the URL the user installed from so update checks can fall back to it, as Tampermonkey does.
    Optional<String> install_url_text;
    if (install_url.has_value())
        install_url_text = install_url->serialize();
    else if (existing_installation_id.has_value()) {
        if (auto active = TRY(m_store->active_revisioned_installation(*existing_installation_id)); active.has_value()) {
            if (auto previous = JsonValue::from_string(active->installation.provenance_json); !previous.is_error() && previous.value().is_object())
                if (auto previous_url = previous.value().as_object().get_string("installUrl"sv); previous_url.has_value())
                    install_url_text = *previous_url;
        }
    }
    if (install_url_text.has_value()) {
        auto provenance = TRY(JsonValue::from_string(installation.provenance_json));
        if (provenance.is_object()) {
            auto object = provenance.as_object();
            object.set("installUrl"sv, *install_url_text);
            auto serialized = object.serialized();
            if (serialized.bytes().size() <= MAX_PROVENANCE_BYTES)
                installation.provenance_json = AK::move(serialized);
        }
    }
    return stage_derived(AK::move(installation), AK::move(preview), expected_installation_incarnation, expected_mutation_generation);
}

ErrorOr<StagedReview> Manager::stage_import(Installation const& imported)
{
    Optional<StringView> id;
    Optional<String> expected_incarnation;
    Optional<i64> expected_mutation_generation;
    if (!imported.id.is_empty())
        id = imported.id;
    if (id.has_value()) {
        // Backup IDs are identifiers only. Derive the current management token from
        // this Store, then let the same compare-and-stage transaction reject a
        // concurrent replacement or mutation.
        expected_incarnation = TRY(m_store->installation_incarnation(*id));
        expected_mutation_generation = TRY(m_store->mutation_generation(*id));
        if (expected_incarnation.has_value() != expected_mutation_generation.has_value())
            return Error::from_string_literal("Customization management state is incomplete");
    }
    return stage_source(id, imported.kind, imported.source, false, imported.order, imported.enabled, {},
        expected_incarnation.has_value() ? Optional<StringView>(*expected_incarnation) : Optional<StringView> {}, expected_mutation_generation);
}

ErrorOr<String> Manager::digest(RevisionedInstallation const& revisioned)
{
    auto const& installation = revisioned.installation;
    JsonArray grants;
    for (auto const& grant : installation.grants)
        grants.must_append(grant);
    JsonArray dependencies;
    for (auto const& dependency : installation.dependencies)
        dependencies.must_append(dependency);
    JsonObject snapshot;
    snapshot.set("id"sv, installation.id);
    snapshot.set("kind"sv, static_cast<u8>(installation.kind));
    snapshot.set("name"sv, installation.name);
    snapshot.set("version"sv, installation.version);
    snapshot.set("source"sv, installation.source);
    snapshot.set("provenance"sv, installation.provenance_json);
    snapshot.set("grants"sv, AK::move(grants));
    snapshot.set("dependencies"sv, AK::move(dependencies));
    snapshot.set("order"sv, installation.order);
    snapshot.set("enabled"sv, installation.enabled);
    snapshot.set("localEdits"sv, installation.has_local_edits);
    snapshot.set("revision"sv, revisioned.revision);
    auto serialized = snapshot.serialized();
    auto hash = Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, serialized.bytes());
    auto encoded = encode_hex(hash.bytes());
    return String::from_utf8(encoded.bytes());
}

ErrorOr<StagedReview> Manager::stage_derived(Installation installation, SourcePreview preview, Optional<StringView> expected_installation_incarnation, Optional<i64> expected_mutation_generation)
{
    bool has_existing_review = false;
    for (auto const& review : m_reviews) {
        if (review.value.installation_id == installation.id) {
            has_existing_review = true;
            break;
        }
    }
    if (m_reviews.size() >= maximum_review_keys && !has_existing_review)
        return invalid_source("Too many pending customization reviews"sv);

    auto current_active = TRY(m_store->active_revisioned_installation(installation.id));
    Optional<u32> active_revision;
    Optional<String> current_incarnation;
    Optional<i64> current_mutation_generation;
    Optional<String> active_digest;
    bool active_has_local_edits = false;
    Vector<String> added_grants;
    if (current_active.has_value()) {
        active_revision = current_active->revision;
        current_incarnation = current_active->installation_incarnation;
        current_mutation_generation = current_active->mutation_generation;
        active_digest = TRY(digest(*current_active));
        active_has_local_edits = current_active->installation.has_local_edits;
        for (auto const& requested_grant : installation.grants) {
            if (!contains_string(current_active->installation.grants, requested_grant))
                append_unique(added_grants, requested_grant);
        }
    } else {
        for (auto const& requested_grant : installation.grants)
            append_unique(added_grants, requested_grant);
    }

    auto current_pending = TRY(m_store->pending_installation(installation.id));
    Optional<u32> expected_pending_revision;
    if (current_pending.has_value()) {
        if (!current_incarnation.has_value())
            current_incarnation = current_pending->installation_incarnation;
        current_mutation_generation = current_pending->mutation_generation;
        auto pending_digest = TRY(digest(*current_pending));
        bool owned_by_review = false;
        for (auto const& review : m_reviews) {
            if (review.value.installation_id == installation.id
                && review.value.candidate_revision == current_pending->revision
                && review.value.installation_incarnation == current_pending->installation_incarnation
                && review.value.candidate_digest == pending_digest) {
                owned_by_review = true;
                break;
            }
        }
        if (!owned_by_review)
            return Error::from_string_literal("A customization candidate is already pending review elsewhere");
        expected_pending_revision = current_pending->revision;
    }

    if (!current_incarnation.has_value())
        current_incarnation = TRY(m_store->installation_incarnation(installation.id));
    if (!current_mutation_generation.has_value())
        current_mutation_generation = TRY(m_store->mutation_generation(installation.id));
    if (expected_installation_incarnation.has_value()
        && (!current_incarnation.has_value() || *current_incarnation != *expected_installation_incarnation))
        return Error::from_string_literal("Customization installation changed before the update could be staged");
    if (expected_mutation_generation != current_mutation_generation)
        return Error::from_string_literal("Customization changed before the update could be staged");

    auto staged_snapshot = TRY(m_store->stage_install_and_read_pending(installation, active_revision, expected_pending_revision, current_incarnation.has_value() ? Optional<StringView>(*current_incarnation) : Optional<StringView> {}, current_mutation_generation));
    auto candidate_revision = staged_snapshot.revision;
    auto candidate_digest = TRY(digest(staged_snapshot));
    invalidate_reviews(installation.id);

    String review_key;
    do {
        review_key = generate_random_uuid();
    } while (m_reviews.contains(review_key));

    m_reviews.set(review_key, PendingReview {
                                 .installation_id = installation.id,
                                 .candidate_revision = candidate_revision,
                                 .active_revision = active_revision,
                                 .installation_incarnation = staged_snapshot.installation_incarnation,
                                 .mutation_generation = staged_snapshot.mutation_generation,
                                 .candidate_digest = candidate_digest,
                                 .active_digest = active_digest,
                                 .added_grants = added_grants,
                                 .active_has_local_edits = active_has_local_edits,
                                 .revoked = false,
                             });

    return StagedReview {
        .review_key = AK::move(review_key),
        .installation_id = installation.id,
        .installation_incarnation = staged_snapshot.installation_incarnation,
        .candidate_revision = candidate_revision,
        .active_revision = active_revision,
        .mutation_generation = staged_snapshot.mutation_generation,
        .preview = AK::move(preview),
        .added_grants = AK::move(added_grants),
        .overwrites_local_edits = active_has_local_edits,
    };
}

static bool exactly_matches_strings(ReadonlySpan<String> expected, ReadonlySpan<String> received)
{
    if (expected.size() != received.size())
        return false;
    for (auto const& value : received) {
        if (!contains_string(expected, value))
            return false;
    }
    for (size_t i = 0; i < received.size(); ++i) {
        for (size_t j = i + 1; j < received.size(); ++j) {
            if (received[i] == received[j])
                return false;
        }
    }
    return true;
}

ErrorOr<void> Manager::promote(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits)
{
    return promote_impl(review_key, acknowledged_added_grants, allow_overwrite_local_edits, {}, {});
}

ErrorOr<void> Manager::promote_and_restore_values(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits, ReadonlySpan<Value> values)
{
    return promote_impl(review_key, acknowledged_added_grants, allow_overwrite_local_edits, values, {});
}

ErrorOr<void> Manager::promote_with_compilation(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits, Optional<ReadonlySpan<Value>> values, Optional<String> replacement_style_variable_record, u64 session_id, AsyncMutationCompletion completion)
{
    auto review_it = m_reviews.find(review_key);
    if (review_it == m_reviews.end())
        return Error::from_string_literal("Customization review expired or is unknown");
    auto review = review_it->value;
    auto pending = TRY(m_store->pending_installation(review.installation_id));
    if (!pending.has_value() || pending->revision != review.candidate_revision || pending->installation_incarnation != review.installation_incarnation)
        return Error::from_string_literal("Customization candidate changed after review");

    auto metadata = Web::Customization::parse_usercss_metadata(pending->installation.source);
    bool is_compiled_style = pending->installation.kind == Kind::Style
        && metadata.is_valid() && metadata.metadata.has_value()
        && compiler_kind_for_preprocessor(metadata.metadata->preprocessor).has_value();
    if (!is_compiled_style) {
        if (replacement_style_variable_record.has_value() && !values.has_value()) {
            auto result = promote_impl(review_key, acknowledged_added_grants, allow_overwrite_local_edits, {}, AK::move(replacement_style_variable_record));
            completion(AK::move(result));
            return {};
        }
        auto result = values.has_value()
            ? promote_impl(review_key, acknowledged_added_grants, allow_overwrite_local_edits, values, {})
            : promote_impl(review_key, acknowledged_added_grants, allow_overwrite_local_edits, {}, {});
        completion(AK::move(result));
        return {};
    }

    if (values.has_value())
        return Error::from_string_literal("Stored GM values can only be restored with a userscript");
    if (review.revoked)
        return Error::from_string_literal("Customization review was revoked and is awaiting cleanup");
    if (!exactly_matches_strings(review.added_grants, acknowledged_added_grants))
        return Error::from_string_literal("Acknowledge exactly the newly requested metadata grants");
    if (review.active_has_local_edits && !allow_overwrite_local_edits)
        return Error::from_string_literal("Explicitly confirm overwriting local source edits");

    auto current_active = TRY(m_store->active_revisioned_installation(review.installation_id));
    Optional<u32> current_active_revision;
    Optional<String> current_active_digest;
    if (current_active.has_value()) {
        current_active_revision = current_active->revision;
        current_active_digest = TRY(digest(*current_active));
    }
    if (current_active_revision != review.active_revision || current_active_digest != review.active_digest
        || (current_active.has_value() && current_active->installation_incarnation != review.installation_incarnation))
        return Error::from_string_literal("Active customization changed after review");
    if (TRY(digest(*pending)) != review.candidate_digest)
        return Error::from_string_literal("Customization candidate changed after review");

    auto current_variable = TRY(m_store->get_value(review.installation_id, style_variables_value_key));
    Optional<String> expected_variable_record;
    String compile_variable_record = "{}"_string;
    if (current_variable.has_value()) {
        expected_variable_record = current_variable->data;
        compile_variable_record = current_variable->data;
    }
    if (replacement_style_variable_record.has_value())
        compile_variable_record = *replacement_style_variable_record;
    auto compile_input = TRY(compiled_style_input(pending->installation.source, compile_variable_record));
    auto compile_values = AK::move(compile_input);
    auto compiler_kind = compile_values.kind;
    auto source_digest = TRY(source_sha256(pending->installation.source));

    auto weak_manager = make_weak_ptr();
    auto installation_id = review.installation_id;
    auto incarnation = review.installation_incarnation;
    auto candidate_revision = review.candidate_revision;
    auto active_revision = review.active_revision;
    auto mutation_generation = review.mutation_generation;
    auto candidate_digest = review.candidate_digest;
    auto expected_active_digest = review.active_digest;
    auto grants = Vector<String> {};
    grants.ensure_capacity(acknowledged_added_grants.size());
    for (auto const& grant : acknowledged_added_grants)
        grants.append(grant);
    auto expected_review_key = TRY(String::from_utf8(review_key));
    auto job_installation_id = installation_id;
    auto job_incarnation = incarnation;
    auto compiler_source = AK::move(compile_values.source_body);
    auto dispatcher_result = UserCSSCompilerDispatcher::the().submit(session_id, compiler_kind, job_installation_id, job_incarnation, AK::move(compiler_source), AK::move(compile_values.modify_vars_json), [weak_manager, completion = AK::move(completion), compiler_kind, expected_review_key = AK::move(expected_review_key), installation_id = AK::move(installation_id), incarnation = AK::move(incarnation), candidate_revision, active_revision, mutation_generation, candidate_digest = AK::move(candidate_digest), expected_active_digest = AK::move(expected_active_digest), grants = AK::move(grants), allow_overwrite_local_edits, expected_variable_record = AK::move(expected_variable_record), replacement_style_variable_record = AK::move(replacement_style_variable_record), source_digest = AK::move(source_digest), variables_digest = AK::move(compile_values.resolved_variables_digest)](UserCSSCompiler::Result result) mutable {
        auto fail = [&](StringView message) {
            completion(Error::from_string_view(message));
        };
        if (!result.success) {
            if (result.error_code.is_empty())
                fail("Style compilation failed"sv);
            else
                completion(Error::from_string_view(result.error_code.bytes_as_string_view()));
            return;
        }
        if (result.compiler_identity != UserCSSCompiler::compiler_identity_for_kind(compiler_kind)) {
            fail("The style helper identity changed; no source or variable changes were saved"sv);
            return;
        }
        auto* manager = weak_manager.ptr();
        if (!manager) {
            fail("The customization session closed before style compilation completed"sv);
            return;
        }
        auto current_review = manager->m_reviews.find(expected_review_key);
        if (current_review == manager->m_reviews.end() || current_review->value.revoked
            || current_review->value.candidate_revision != candidate_revision
            || current_review->value.installation_incarnation != incarnation
            || current_review->value.candidate_digest != candidate_digest
            || current_review->value.active_revision != active_revision
            || current_review->value.active_digest != expected_active_digest
            || current_review->value.mutation_generation != mutation_generation) {
            fail("The reviewed style candidate changed while it was compiling"sv);
            return;
        }
        auto pending_now = manager->m_store->pending_installation(installation_id);
        auto active_now = manager->m_store->active_revisioned_installation(installation_id);
        if (pending_now.is_error() || !pending_now.value().has_value()
            || active_now.is_error()) {
            fail("The reviewed style candidate changed while it was compiling"sv);
            return;
        }
        auto pending_digest_now = digest(pending_now.value().value());
        if (pending_now.value()->revision != candidate_revision
            || pending_now.value()->installation_incarnation != incarnation
            || pending_digest_now.is_error()
            || pending_digest_now.value() != candidate_digest) {
            fail("The reviewed style candidate changed while it was compiling"sv);
            return;
        }
        Optional<u32> active_revision_now;
        Optional<String> active_digest_now;
        if (active_now.value().has_value()) {
            active_revision_now = active_now.value()->revision;
            auto computed_digest = digest(active_now.value().value());
            if (computed_digest.is_error()) {
                fail("The active style could not be verified after compilation"sv);
                return;
            }
            active_digest_now = computed_digest.release_value();
        }
        if (active_revision_now != active_revision || active_digest_now != expected_active_digest) {
            fail("The active style changed while it was compiling"sv);
            return;
        }
        CompiledStyleArtifact artifact {
            .compiler_identity = AK::move(result.compiler_identity),
            .source_digest = AK::move(source_digest),
            .resolved_variables_digest = AK::move(variables_digest),
            .css = AK::move(result.css),
        };
        auto promoted = manager->m_store->promote_staged_with_compiled_style(installation_id, candidate_revision, active_revision, incarnation, mutation_generation, allow_overwrite_local_edits, expected_variable_record.has_value() ? Optional<StringView> { *expected_variable_record } : Optional<StringView> {}, replacement_style_variable_record.has_value() ? Optional<StringView> { *replacement_style_variable_record } : Optional<StringView> {}, artifact);
        if (promoted.is_error()) {
            completion(promoted.release_error());
            return;
        }
        manager->invalidate_reviews(installation_id);
        manager->notify_changed(installation_id);
        completion({});
    });
    if (dispatcher_result.is_error())
        return dispatcher_result.release_error();
    return {};
}

ErrorOr<void> Manager::promote_impl(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits, Optional<ReadonlySpan<Value>> values, Optional<String> replacement_style_variable_record)
{
    auto review_it = m_reviews.find(review_key);
    if (review_it == m_reviews.end())
        return Error::from_string_literal("Customization review expired or is unknown");
    auto review = review_it->value;
    if (review.revoked)
        return Error::from_string_literal("Customization review was revoked and is awaiting cleanup");

    auto pending = TRY(m_store->pending_installation(review.installation_id));
    if (!pending.has_value() || pending->revision != review.candidate_revision || pending->installation_incarnation != review.installation_incarnation || TRY(digest(*pending)) != review.candidate_digest) {
        m_reviews.remove(review_key);
        return Error::from_string_literal("Customization candidate changed after review");
    }
    if (pending->installation.kind == Kind::Style) {
        auto metadata = Web::Customization::parse_usercss_metadata(pending->installation.source);
        if (metadata.is_valid() && metadata.metadata.has_value() && compiler_kind_for_preprocessor(metadata.metadata->preprocessor).has_value())
            return Error::from_string_literal("Compiled styles must compile successfully before promotion");
    }

    auto current_active = TRY(m_store->active_revisioned_installation(review.installation_id));
    Optional<u32> current_active_revision;
    Optional<String> current_active_digest;
    if (current_active.has_value()) {
        current_active_revision = current_active->revision;
        current_active_digest = TRY(digest(*current_active));
    }
    if (current_active_revision != review.active_revision || current_active_digest != review.active_digest
        || (current_active.has_value() && current_active->installation_incarnation != review.installation_incarnation)) {
        m_reviews.remove(review_key);
        return Error::from_string_literal("Active customization changed after review");
    }
    if (!exactly_matches_strings(review.added_grants, acknowledged_added_grants))
        return Error::from_string_literal("Acknowledge exactly the newly requested metadata grants");
    if (review.active_has_local_edits && !allow_overwrite_local_edits)
        return Error::from_string_literal("Explicitly confirm overwriting local source edits");

    if (values.has_value()) {
        if (pending->installation.kind != Kind::Script)
            return Error::from_string_literal("Stored values can only be restored with a userscript");
        if (replacement_style_variable_record.has_value())
            return Error::from_string_literal("Stored values and style-variable overrides cannot be restored in the same promotion");
        if (m_runtime)
            TRY(m_runtime->promote_staged_and_replace_values(review.installation_id, review.candidate_revision, review.active_revision, review.installation_incarnation, review.mutation_generation, allow_overwrite_local_edits, *values));
        else {
            TRY(m_store->promote_staged_and_replace_values(review.installation_id, review.candidate_revision, review.active_revision, review.installation_incarnation, review.mutation_generation, allow_overwrite_local_edits, *values));
            notify_changed(review.installation_id);
        }
    } else if (replacement_style_variable_record.has_value()) {
        if (pending->installation.kind != Kind::Style)
            return Error::from_string_literal("Style-variable overrides can only be restored with a user style");
        auto current_variable = TRY(m_store->get_value(review.installation_id, style_variables_value_key));
        auto expected_variable_record = current_variable.has_value() ? Optional<StringView> { current_variable->data } : Optional<StringView> {};
        TRY(m_store->promote_staged_with_style_variables(review.installation_id, review.candidate_revision, review.active_revision, review.installation_incarnation, review.mutation_generation, allow_overwrite_local_edits, expected_variable_record, *replacement_style_variable_record));
        notify_changed(review.installation_id);
    } else {
        TRY(m_store->promote_staged(review.installation_id, review.candidate_revision, review.active_revision, review.installation_incarnation, review.mutation_generation, allow_overwrite_local_edits));
        notify_changed(review.installation_id);
    }
    invalidate_reviews(review.installation_id);
    return {};
}

ErrorOr<void> Manager::cancel_review(StringView review_key, u64 owning_session_id)
{
    auto it = m_reviews.find(review_key);
    if (it == m_reviews.end())
        return {};
    it->value.revoked = true;
    auto review = it->value;
    auto current_incarnation = TRY(m_store->installation_incarnation(review.installation_id));
    if (!current_incarnation.has_value() || *current_incarnation != review.installation_incarnation) {
        // The original row was removed/recreated. Never let a stale review touch the new row.
        m_reviews.remove(review_key);
        return {};
    }

    // Revoking a review also removes its exact staged candidate. Store performs the candidate
    // deletion and empty placeholder removal atomically, and its exact revision predicate leaves
    // a newer candidate untouched.
    auto pending = TRY(m_store->pending_installation(review.installation_id));
    if (!pending.has_value() || pending->revision != review.candidate_revision) {
        // The reviewed candidate has already been replaced or removed. Retire only
        // this local review key; never try to discard the newer Store candidate.
        m_reviews.remove(review_key);
        return {};
    }
    if (TRY(digest(*pending)) != review.candidate_digest)
        return Error::from_string_literal("Customization candidate changed during review cancellation");
    auto discarded = TRY(m_store->discard_staged_installation(review.installation_id, review.candidate_revision, review.installation_incarnation, review.mutation_generation));
    if (!discarded)
        return Error::from_string_literal("Customization candidate changed during review cancellation");

    // Do not cancel an installation-wide compile until the exact reviewed candidate
    // was successfully discarded. A stale review must not kill a newer valid job.
    if (owning_session_id != 0)
        UserCSSCompilerDispatcher::the().cancel_installation(owning_session_id, review.installation_id, review.installation_incarnation);
    m_reviews.remove(review_key);
    return {};
}

void Manager::invalidate_reviews(StringView installation_id)
{
    Vector<String> keys_to_remove;
    for (auto const& review : m_reviews) {
        if (review.value.installation_id == installation_id)
            keys_to_remove.append(review.key);
    }
    for (auto const& key : keys_to_remove)
        m_reviews.remove(key);
}

ErrorOr<i64> Manager::set_enabled(StringView installation_id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, bool enabled)
{
    auto result = m_store->set_enabled(installation_id, expected_incarnation, expected_active_revision, expected_mutation_generation, enabled);
    if (result.is_error())
        return result.release_error();
    invalidate_reviews(installation_id);
    notify_changed(installation_id);
    return result.release_value();
}

static ErrorOr<String> site_host_for_url(URL::URL const& url)
{
    auto host = Web::content_blocking_site(url);
    if (!host.has_value())
        return Error::from_string_literal("Site overrides require an HTTP or HTTPS URL with a hostname");
    return host.release_value();
}

ErrorOr<Vector<String>> Manager::disabled_sites(StringView installation_id)
{
    return m_store->disabled_sites(installation_id);
}

ErrorOr<Vector<String>> Manager::installations_with_site_overrides(ReadonlySpan<String> installation_ids)
{
    return m_store->installations_with_site_overrides(installation_ids);
}

ErrorOr<bool> Manager::is_site_disabled(StringView installation_id, URL::URL const& url)
{
    auto host = TRY(site_host_for_url(url));
    return m_store->is_site_disabled(installation_id, host);
}

ErrorOr<void> Manager::set_site_disabled(StringView installation_id, URL::URL const& url, bool disabled)
{
    auto host = TRY(site_host_for_url(url));
    TRY(m_store->set_site_disabled(installation_id, host, disabled));
    if (m_runtime)
        m_runtime->site_override_changed(installation_id, url, disabled);
    return {};
}

ErrorOr<OrderMoveResult> Manager::move(StringView installation_id, u32 expected_active_revision, i64 expected_order, i64 expected_order_generation, bool toward_start)
{
    auto result = m_store->move_installation(installation_id, expected_active_revision, expected_order, expected_order_generation, toward_start);
    if (result.is_error())
        return result.release_error();
    // Dense renumbering changes the active digest for every peer of this kind.
    // Invalidate only reviews tied to those installations; unrelated staged installs remain usable.
    for (auto const& affected_id : result.value().affected_installation_ids)
        invalidate_reviews(affected_id);
    auto move_result = result.release_value();
    if (move_result.order.has_value() && m_runtime)
        m_runtime->broadcast_user_styles_if_changed();
    return move_result;
}

ErrorOr<void> Manager::rollback(StringView installation_id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation)
{
    auto previous = TRY(m_store->previous_revisioned_installation(installation_id, expected_active_revision));
    if (previous.has_value() && previous->installation.kind == Kind::Style) {
        auto metadata = Web::Customization::parse_usercss_metadata(previous->installation.source);
        if (metadata.is_valid() && metadata.metadata.has_value() && compiler_kind_for_preprocessor(metadata.metadata->preprocessor).has_value())
            return Error::from_string_literal("The previous compiled-style revision must compile before rollback");
    }
    auto result = m_store->rollback(installation_id, expected_incarnation, expected_active_revision, expected_mutation_generation);
    if (result.is_error())
        return result.release_error();
    invalidate_reviews(installation_id);
    notify_changed(installation_id);
    return {};
}

ErrorOr<void> Manager::remove(StringView installation_id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u64 owning_session_id)
{
    TRY(m_store->remove_installation(installation_id, expected_incarnation, expected_active_revision, expected_mutation_generation));
    if (owning_session_id != 0)
        UserCSSCompilerDispatcher::the().cancel_installation(owning_session_id, installation_id, expected_incarnation);
    invalidate_reviews(installation_id);
    notify_changed(installation_id);
    return {};
}

}
