/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Hex.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/Random.h>
#include <AK/StdLibExtras.h>
#include <LibCrypto/Hash/SHA2.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/UserscriptMetadata.h>

namespace WebView::Customization {

static constexpr size_t MAX_PROVENANCE_BYTES = 64 * 1024;
static constexpr size_t MAX_PROVENANCE_DIRECTIVES = 4096;
static constexpr size_t MAX_REVIEW_TEXT_BYTES = 512;

static Error invalid_source(StringView message = "Customization source is invalid"sv)
{
    return Error::from_string_view(message);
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
        preview.diagnostics.append(move(diagnostic));
        return;
    }

    // Keep at least one actionable error visible even when earlier warnings filled the diagnostic cap.
    if (is_error) {
        for (auto& existing : preview.diagnostics) {
            if (!existing.is_error) {
                existing = move(diagnostic);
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
        values.must_append(move(value));
    }
    JsonObject provenance;
    provenance.set("version"sv, 1);
    provenance.set("directives"sv, move(values));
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
        values.must_append(move(value));
    }
    JsonObject provenance;
    provenance.set("version"sv, 1);
    provenance.set("directives"sv, move(values));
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
        values.append(move(value));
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
        .id = move(id),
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
    auto store = TRY(Store::create(move(database)));
    return adopt_own(*new Manager(move(store)));
}

Manager::Manager(NonnullOwnPtr<Store> store)
    : m_store(move(store))
{
}

ErrorOr<Vector<Summary>> Manager::list(size_t offset, size_t limit)
{
    if (limit == 0 || limit > 100)
        return invalid_source("Customization page size must be between 1 and 100"sv);
    return m_store->list_installations(offset, limit);
}

ErrorOr<Optional<RevisionedInstallation>> Manager::active(StringView installation_id)
{
    return m_store->active_revisioned_installation(installation_id);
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
    return parse_installation(kind, move(id), move(source), is_local_edit, order, enabled, preview);
}

ErrorOr<StagedReview> Manager::stage_source(Optional<StringView> existing_installation_id, Kind kind, String source, bool is_local_edit, i64 order, bool enabled)
{
    SourcePreview preview;
    auto installation = TRY(derive_installation(existing_installation_id, kind, move(source), is_local_edit, order, enabled, preview));
    return stage_derived(move(installation), move(preview));
}

ErrorOr<StagedReview> Manager::stage_import(Installation const& imported)
{
    Optional<StringView> id;
    if (!imported.id.is_empty())
        id = imported.id;
    return stage_source(id, imported.kind, imported.source, false, imported.order, imported.enabled);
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
    snapshot.set("grants"sv, move(grants));
    snapshot.set("dependencies"sv, move(dependencies));
    snapshot.set("order"sv, installation.order);
    snapshot.set("enabled"sv, installation.enabled);
    snapshot.set("localEdits"sv, installation.has_local_edits);
    snapshot.set("revision"sv, revisioned.revision);
    auto serialized = snapshot.serialized();
    auto hash = Crypto::Hash::SHA256::hash(serialized.bytes());
    auto encoded = encode_hex(hash.bytes());
    return String::from_utf8(encoded.bytes());
}

ErrorOr<StagedReview> Manager::stage_derived(Installation installation, SourcePreview preview)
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
    Optional<String> active_digest;
    bool active_has_local_edits = false;
    Vector<String> added_grants;
    if (current_active.has_value()) {
        active_revision = current_active->revision;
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

    auto candidate_revision = TRY(m_store->stage_install(installation));
    auto pending = TRY(m_store->pending_installation(installation.id));
    if (!pending.has_value() || pending->revision != candidate_revision)
        return Error::from_string_literal("Customization candidate could not be read after staging");
    auto candidate_digest = TRY(digest(*pending));
    invalidate_reviews(installation.id);

    String review_key;
    do {
        review_key = generate_random_uuid();
    } while (m_reviews.contains(review_key));

    m_reviews.set(review_key, PendingReview {
                                 .installation_id = installation.id,
                                 .candidate_revision = candidate_revision,
                                 .active_revision = active_revision,
                                 .candidate_digest = candidate_digest,
                                 .active_digest = active_digest,
                                 .added_grants = added_grants,
                                 .active_has_local_edits = active_has_local_edits,
                             });

    return StagedReview {
        .review_key = move(review_key),
        .installation_id = installation.id,
        .candidate_revision = candidate_revision,
        .active_revision = active_revision,
        .preview = move(preview),
        .added_grants = move(added_grants),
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
    auto review_it = m_reviews.find(review_key);
    if (review_it == m_reviews.end())
        return Error::from_string_literal("Customization review expired or is unknown");
    auto review = review_it->value;

    auto pending = TRY(m_store->pending_installation(review.installation_id));
    if (!pending.has_value() || pending->revision != review.candidate_revision || TRY(digest(*pending)) != review.candidate_digest) {
        m_reviews.remove(review_key);
        return Error::from_string_literal("Customization candidate changed after review");
    }

    auto current_active = TRY(m_store->active_revisioned_installation(review.installation_id));
    Optional<u32> current_active_revision;
    Optional<String> current_active_digest;
    if (current_active.has_value()) {
        current_active_revision = current_active->revision;
        current_active_digest = TRY(digest(*current_active));
    }
    if (current_active_revision != review.active_revision || current_active_digest != review.active_digest) {
        m_reviews.remove(review_key);
        return Error::from_string_literal("Active customization changed after review");
    }
    if (!exactly_matches_strings(review.added_grants, acknowledged_added_grants))
        return Error::from_string_literal("Acknowledge exactly the newly requested metadata grants");
    if (review.active_has_local_edits && !allow_overwrite_local_edits)
        return Error::from_string_literal("Explicitly confirm overwriting local source edits");

    TRY(m_store->promote_staged(review.installation_id, review.candidate_revision, review.active_revision, allow_overwrite_local_edits));
    invalidate_reviews(review.installation_id);
    return {};
}

ErrorOr<void> Manager::cancel_review(StringView review_key)
{
    auto it = m_reviews.find(review_key);
    if (it == m_reviews.end())
        return {};
    if (!it->value.active_revision.has_value()) {
        auto active = TRY(m_store->active_revisioned_installation(it->value.installation_id));
        if (!active.has_value())
            TRY(m_store->remove_installation(it->value.installation_id));
    }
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

ErrorOr<void> Manager::set_enabled(StringView installation_id, bool enabled)
{
    auto result = m_store->set_enabled(installation_id, enabled);
    if (result.is_error())
        return result.release_error();
    invalidate_reviews(installation_id);
    return {};
}

ErrorOr<void> Manager::rollback(StringView installation_id)
{
    auto result = m_store->rollback(installation_id);
    if (result.is_error())
        return result.release_error();
    invalidate_reviews(installation_id);
    return {};
}

ErrorOr<void> Manager::remove(StringView installation_id)
{
    TRY(m_store->remove_installation(installation_id));
    invalidate_reviews(installation_id);
    return {};
}

}
