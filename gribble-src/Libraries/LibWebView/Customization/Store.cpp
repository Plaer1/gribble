/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/Checked.h>
#include <AK/Hex.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/Time.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/NumericLimits.h>
#include <AK/StdLibExtras.h>
#include <AK/StringBuilder.h>
#include <LibDatabase/Database.h>
#include <LibDatabase/ResultRow.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
#include <LibWebCommon/Customization/UserCSSVariables.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebView/Customization/Store.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>

namespace WebView::Customization {

static constexpr size_t MAX_INSTALLATIONS = 10'000;
static constexpr size_t MAX_PAGE_SIZE = 500;
static constexpr size_t MAX_SEARCH_QUERY_BYTES = 128;
static constexpr size_t MAX_ID_BYTES = 128;
static constexpr size_t MAX_NAME_BYTES = 512;
static constexpr size_t MAX_VERSION_BYTES = 128;
static constexpr size_t MAX_SOURCE_BYTES = 2 * 1024 * 1024;
static constexpr size_t MAX_METADATA_BYTES = 64 * 1024;
static constexpr size_t MAX_VALUE_KEY_BYTES = 1024;
static constexpr size_t MAX_VALUE_BYTES = 1024 * 1024;
static constexpr size_t MAX_VALUES_PER_INSTALLATION = 10'000;
static constexpr size_t MAX_VALUE_BYTES_PER_INSTALLATION = 16 * 1024 * 1024;
static constexpr i64 MAX_VALUE_REVISION = NumericLimits<i64>::max();
static constexpr i64 MAX_INSTALLATION_REVISION = NumericLimits<u32>::max();
static constexpr i64 MAX_ORDER_GENERATION = NumericLimits<i64>::max();
static constexpr size_t MAX_DEPENDENCY_URL_BYTES = 8 * 1024;
static constexpr size_t MAX_DEPENDENCY_CONTENT_TYPE_BYTES = 256;
static constexpr size_t MAX_DEPENDENCY_BODY_BYTES = 8 * 1024 * 1024;
static constexpr size_t MAX_COMPILED_STYLE_BYTES = 2 * 1024 * 1024;
static constexpr size_t MAX_COMPILER_IDENTITY_BYTES = 192;

static ErrorOr<String> sha256_hex(StringView input)
{
    auto hash = Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, input.bytes());
    return String::from_byte_string(encode_hex(hash.bytes()));
}

static Optional<StringView> compiler_identity_for_style_source(StringView source)
{
    auto metadata = Web::Customization::parse_usercss_metadata(source);
    if (!metadata.is_valid() || !metadata.metadata.has_value())
        return {};
    switch (metadata.metadata->preprocessor) {
    case Web::Customization::UserCSSPreprocessor::Less:
        return UserCSSCompiler::compiler_identity;
    case Web::Customization::UserCSSPreprocessor::Stylus:
        return UserCSSCompiler::stylus_compiler_identity;
    case Web::Customization::UserCSSPreprocessor::Default:
    case Web::Customization::UserCSSPreprocessor::Uso:
        return {};
    }
    VERIFY_NOT_REACHED();
}

static bool is_supported_compiler_identity(StringView identity)
{
    return identity == UserCSSCompiler::compiler_identity || identity == UserCSSCompiler::stylus_compiler_identity;
}

ErrorOr<String> compiled_style_variables_digest(StringView source, StringView variable_override_record)
{
    auto metadata = Web::Customization::parse_usercss_metadata(source);
    if (!metadata.is_valid() || !metadata.metadata.has_value()
        || (metadata.metadata->preprocessor != Web::Customization::UserCSSPreprocessor::Less && metadata.metadata->preprocessor != Web::Customization::UserCSSPreprocessor::Stylus))
        return Error::from_string_literal("Compiled style metadata is invalid or missing");

    auto parsed_overrides = TRY(JsonValue::from_string(variable_override_record));
    if (!parsed_overrides.is_object())
        return Error::from_string_literal("Style variable overrides must be an object");
    Vector<Web::Customization::UserCSSVariableOverride> overrides;
    bool all_strings = true;
    parsed_overrides.as_object().for_each_member([&](String const& name, JsonValue const& value) {
        if (!value.is_string()) {
            all_strings = false;
            return;
        }
        overrides.append({ name, value.as_string() });
    });
    if (!all_strings)
        return Error::from_string_literal("Style variable override values must be strings");

    auto resolved = TRY(Web::Customization::resolve_usercss_variable_values(metadata.metadata->variables, overrides));
    JsonArray canonical_values;
    for (auto const& variable : resolved.variables) {
        JsonObject entry;
        entry.set("name"sv, variable.name);
        entry.set("value"sv, variable.value);
        entry.set("allowSafePngUrl"sv, variable.allows_safe_png_url);
        canonical_values.must_append(move(entry));
    }
    return sha256_hex(canonical_values.serialized());
}

static ErrorOr<void> validate_compiled_style_artifact(CompiledStyleArtifact const& artifact)
{
    if (!is_supported_compiler_identity(artifact.compiler_identity)
        || artifact.compiler_identity.bytes().size() > MAX_COMPILER_IDENTITY_BYTES
        || artifact.source_digest.bytes().size() != 64
        || artifact.resolved_variables_digest.bytes().size() != 64
        || artifact.css.bytes().size() > MAX_COMPILED_STYLE_BYTES)
        return Error::from_string_literal("Compiled style artifact identity or size is invalid");
    if (Web::Customization::check_user_css_resource_policy(artifact.css).is_error())
        return Error::from_string_literal("Compiled style output violates the final resource policy");
    auto sections = Web::Customization::UserCSSSectionSet::parse(artifact.css);
    if (sections.is_error() || !sections.value().is_valid())
        return Error::from_string_literal("Compiled style output has invalid document sections");
    return {};
}

static ErrorOr<void> validate_style_variable_record_for_source(StringView source, StringView variable_override_record)
{
    auto parsed = TRY(JsonValue::from_string(variable_override_record));
    if (!parsed.is_object())
        return Error::from_string_literal("Style variable overrides must be a JSON object");
    auto metadata = Web::Customization::parse_usercss_metadata(source);
    if (!metadata.is_valid() || !metadata.metadata.has_value()) {
        if (parsed.as_object().size() == 0)
            return {};
        return Error::from_string_literal("Style metadata is invalid; variable overrides were not saved");
    }
    Vector<Web::Customization::UserCSSVariableOverride> overrides;
    bool all_strings = true;
    parsed.as_object().for_each_member([&](String const& name, JsonValue const& value) {
        if (!value.is_string()) {
            all_strings = false;
            return;
        }
        overrides.append({ name, value.as_string() });
    });
    if (!all_strings)
        return Error::from_string_literal("Style variable override values must be strings");
    if (metadata.is_valid() && metadata.metadata.has_value() && metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Uso) {
        auto cooked = Web::Customization::preprocess_usercss_uso(source, overrides);
        if (cooked.is_error())
            return Error::from_string_literal("USO variable values or cooked stylesheet violate the accepted policy");
        return {};
    }
    auto resolved = Web::Customization::resolve_usercss_variable_values(metadata.metadata->variables, overrides);
    if (resolved.is_error())
        return Error::from_string_literal("Style variable overrides do not match the reviewed metadata");
    return {};
}

static ErrorOr<void> validate_style_variable_preimage(Database::Database& database, StringView id, Optional<StringView> expected)
{
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(database.prepare_statement("SELECT data FROM CustomizationValues WHERE id = :id AND key = 'usercss.variables';"sv));
    Optional<String> current;
    TRY(database.try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        current = TRY(row.read_text("data"sv, 1024 * 1024));
        return {};
    }));
    if (current.has_value() != expected.has_value() || (current.has_value() && current.value() != expected.value()))
        return Error::from_string_literal("Style variables changed while compilation was running");
    return {};
}

static ErrorOr<String> read_style_variable_record(Database::Database& database, StringView id)
{
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(database.prepare_statement("SELECT data FROM CustomizationValues WHERE id = :id AND key = 'usercss.variables';"sv));
    Optional<String> current;
    TRY(database.try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        current = TRY(row.read_text("data"sv, MAX_VALUE_BYTES));
        return {};
    }));
    if (current.has_value())
        return current.release_value();
    return "{}"_string;
}

static ErrorOr<void> store_compiled_style_artifact(Database::Database& database, StringView id, StringView incarnation, u32 revision, StringView source, StringView variable_override_record, CompiledStyleArtifact const& artifact)
{
    TRY(validate_compiled_style_artifact(artifact));
    auto expected_identity = compiler_identity_for_style_source(source);
    if (!expected_identity.has_value() || artifact.compiler_identity != *expected_identity)
        return Error::from_string_literal("Compiled style identity does not match the source preprocessor");
    if (TRY(sha256_hex(source)) != artifact.source_digest)
        return Error::from_string_literal("Compiled style source changed before its artifact could be stored");
    if (TRY(compiled_style_variables_digest(source, variable_override_record)) != artifact.resolved_variables_digest)
        return Error::from_string_literal("Compiled style variable values changed before their artifact could be stored");
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(incarnation));
    auto statement = TRY(database.prepare_statement(R"#(
        INSERT INTO CustomizationCompiledStyleArtifacts (id, incarnation, revision, compiler_identity, source_digest, variables_digest, css)
        VALUES (:id, :incarnation, :revision, :compiler_identity, :source_digest, :variables_digest, :css)
        ON CONFLICT(id) DO UPDATE SET
            incarnation = excluded.incarnation,
            revision = excluded.revision,
            compiler_identity = excluded.compiler_identity,
            source_digest = excluded.source_digest,
            variables_digest = excluded.variables_digest,
            css = excluded.css;
    )#"sv));
    return database.try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        TRY(bind("incarnation"sv, incarnation_string));
        TRY(bind("revision"sv, static_cast<i64>(revision)));
        TRY(bind("compiler_identity"sv, artifact.compiler_identity));
        TRY(bind("source_digest"sv, artifact.source_digest));
        TRY(bind("variables_digest"sv, artifact.resolved_variables_digest));
        return bind("css"sv, artifact.css);
    });
}

static ErrorOr<void> set_style_variable_record_in_transaction(Database::Database& database, StringView id, StringView data)
{
    if (data.bytes().size() > MAX_VALUE_BYTES)
        return Error::from_string_literal("Style variable override exceeds the stored-value limit");
    auto parsed = TRY(JsonValue::from_string(data));
    if (!parsed.is_object())
        return Error::from_string_literal("Style variable override must be an object");
    bool all_strings = true;
    parsed.as_object().for_each_member([&](auto const&, JsonValue const& value) { all_strings &= value.is_string(); });
    if (!all_strings)
        return Error::from_string_literal("Style variable override values must be strings");
    auto id_string = TRY(String::from_utf8(id));
    auto data_string = TRY(String::from_utf8(data));

    auto quota_statement = TRY(database.prepare_statement(R"#(
        SELECT COUNT(*) AS count, COALESCE(SUM(length(CAST(data AS BLOB))), 0) AS total_bytes
        FROM CustomizationValues WHERE id = :id;
    )#"sv));
    struct Quota { u32 count; i64 total_bytes; };
    auto quota = TRY(database.try_execute_bound_statement_one<Quota>(quota_statement,
        [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); },
        [](Database::ResultRow& row) -> ErrorOr<Quota> { return Quota { TRY(row.read_integer<u32>("count"sv)), TRY(row.read_integer<i64>("total_bytes"sv)) }; }));
    auto old_statement = TRY(database.prepare_statement("SELECT length(CAST(data AS BLOB)) AS data_bytes, revision FROM CustomizationValues WHERE id = :id AND key = 'usercss.variables';"sv));
    Optional<i64> old_bytes;
    Optional<i64> old_revision;
    TRY(database.try_execute_bound_statement(old_statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        old_bytes = TRY(row.read_integer<i64>("data_bytes"sv));
        old_revision = TRY(row.read_integer<i64>("revision"sv));
        return {};
    }));
    if (!old_revision.has_value() && quota.count >= MAX_VALUES_PER_INSTALLATION)
        return Error::from_string_literal("Customization value count limit exceeded");
    if (old_revision.has_value() && *old_revision >= MAX_VALUE_REVISION)
        return Error::from_string_literal("Customization value revision limit reached");
    auto adjusted_bytes = quota.total_bytes - old_bytes.value_or(0) + static_cast<i64>(data.bytes().size());
    if (adjusted_bytes > static_cast<i64>(MAX_VALUE_BYTES_PER_INSTALLATION))
        return Error::from_string_literal("Customization value storage limit exceeded");

    auto upsert = TRY(database.prepare_statement(R"#(
        INSERT INTO CustomizationValues (id, key, data, revision)
        VALUES (:id, 'usercss.variables', :data, 1)
        ON CONFLICT(id, key) DO UPDATE SET data = excluded.data, revision = CustomizationValues.revision + 1;
    )#"sv));
    return database.try_execute_bound_statement(upsert, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        return bind("data"sv, data_string);
    });
}

static ErrorOr<void> validate_management_snapshot(Database::Database&, StringView id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation);

static ErrorOr<void> increment_order_generation(Database::Database& database, i64 kind)
{
    if (kind < 0 || kind > 1)
        return Error::from_string_literal("Invalid customization kind");
    auto query = TRY(database.prepare_statement("SELECT generation FROM CustomizationOrderGenerations WHERE kind = :kind;"sv));
    auto generation = TRY(database.try_execute_bound_statement_one<i64>(query, [&](auto& bind) -> ErrorOr<void> { return bind("kind"sv, kind); }, [](Database::ResultRow& row) { return row.read_integer<i64>("generation"sv); }));
    if (generation <= 0 || generation >= MAX_ORDER_GENERATION)
        return Error::from_string_literal("Customization ordering generation limit reached");
    auto update = TRY(database.prepare_statement("UPDATE CustomizationOrderGenerations SET generation = :generation WHERE kind = :kind;"sv));
    return database.try_execute_bound_statement(update, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("generation"sv, generation + 1));
        return bind("kind"sv, kind);
    });
}
static constexpr size_t MAX_CACHED_DEPENDENCIES = 4096;
static constexpr size_t MAX_CUSTOMIZATION_SITE_HOST_BYTES = 255;
static constexpr size_t MAX_SITE_OVERRIDES_PER_INSTALLATION = 512;
static constexpr size_t MAX_SITE_OVERRIDES_TOTAL = 65'536;

static Error invalid_input()
{
    return Error::from_string_literal("Invalid customization store input");
}

static bool valid_id(StringView id)
{
    if (id.is_empty() || id.length() > MAX_ID_BYTES)
        return false;
    for (auto ch : id.bytes()) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'))
            return false;
    }
    return true;
}

static ErrorOr<String> serialize_string_list(Vector<String> const& values)
{
    if (values.size() > 256)
        return invalid_input();
    JsonArray array;
    for (auto const& value : values) {
        if (value.is_empty() || value.bytes().size() > 2048)
            return invalid_input();
        TRY(array.append(JsonValue(value)));
    }
    auto serialized = array.serialized();
    if (serialized.bytes().size() > MAX_METADATA_BYTES)
        return invalid_input();
    return serialized;
}

static ErrorOr<Vector<String>> parse_string_list(StringView source)
{
    auto parsed = TRY(JsonParser::parse(source));
    if (!parsed.is_array())
        return invalid_input();
    Vector<String> result;
    parsed.as_array().for_each([&](auto const& item) {
        if (!item.is_string())
            return;
        result.append(item.as_string());
    });
    if (result.size() != parsed.as_array().size() || result.size() > 256)
        return invalid_input();
    return result;
}

static ErrorOr<void> validate_provenance_json(StringView source)
{
    if (source.is_empty() || source.bytes().size() > MAX_METADATA_BYTES)
        return invalid_input();
    auto parsed = TRY(JsonParser::parse(source));
    if (!parsed.is_object())
        return invalid_input();
    return {};
}

static ErrorOr<void> validate(Installation const& installation)
{
    if (!valid_id(installation.id) || installation.name.is_empty() || installation.name.bytes().size() > MAX_NAME_BYTES || installation.version.bytes().size() > MAX_VERSION_BYTES || installation.source.bytes().size() > MAX_SOURCE_BYTES)
        return invalid_input();
    if (installation.kind != Kind::Script && installation.kind != Kind::Style)
        return invalid_input();
    (void)TRY(serialize_string_list(installation.grants));
    (void)TRY(serialize_string_list(installation.dependencies));
    TRY(validate_provenance_json(installation.provenance_json));
    return {};
}

ErrorOr<Database::MigrationOutcome> Store::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = 1,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS CustomizationInstallations (
                    id TEXT PRIMARY KEY,
                    active_revision INTEGER NOT NULL DEFAULT 0
                );
                CREATE TABLE IF NOT EXISTS CustomizationRevisions (
                    id TEXT NOT NULL,
                    revision INTEGER NOT NULL,
                    kind INTEGER NOT NULL,
                    name TEXT NOT NULL,
                    version TEXT NOT NULL,
                    source TEXT NOT NULL,
                    grants_json TEXT NOT NULL,
                    dependencies_json TEXT NOT NULL,
                    item_order INTEGER NOT NULL,
                    enabled INTEGER NOT NULL,
                    local_edits INTEGER NOT NULL,
                    staged INTEGER NOT NULL,
                    PRIMARY KEY (id, revision),
                    FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
                );
                CREATE TABLE IF NOT EXISTS CustomizationValues (
                    id TEXT NOT NULL,
                    key TEXT NOT NULL,
                    data TEXT NOT NULL,
                    revision INTEGER NOT NULL,
                    PRIMARY KEY (id, key),
                    FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
                );
                CREATE INDEX IF NOT EXISTS CustomizationRevisionStage ON CustomizationRevisions(id, staged, revision);
            )#"sv,
        },
        {
            .version = 2,
            .sql = "ALTER TABLE CustomizationRevisions ADD COLUMN provenance_json TEXT NOT NULL DEFAULT '{}'"sv,
        },
        {
            .version = 3,
            .sql = R"#(
                ALTER TABLE CustomizationInstallations ADD COLUMN next_revision INTEGER NOT NULL DEFAULT 1;
                UPDATE CustomizationInstallations
                SET next_revision = COALESCE((
                    SELECT CASE
                        WHEN MAX(revision) >= 4294967295 THEN 4294967296
                        ELSE COALESCE(MAX(revision), 0) + 1
                    END
                    FROM CustomizationRevisions
                    WHERE CustomizationRevisions.id = CustomizationInstallations.id
                ), 1);
            )#"sv,
        },
        {
            .version = 4,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS CustomizationDependencyCache (
                    url TEXT PRIMARY KEY,
                    content_type TEXT NOT NULL,
                    body_base64 TEXT NOT NULL,
                    fetched_at INTEGER NOT NULL
                );
            )#"sv,
        },
        {
            .version = 5,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS CustomizationOrderGenerations (
                    kind INTEGER PRIMARY KEY CHECK (kind IN (0, 1)),
                    generation INTEGER NOT NULL CHECK (generation > 0)
                );
                INSERT OR IGNORE INTO CustomizationOrderGenerations (kind, generation) VALUES (0, 1), (1, 1);
            )#"sv,
        },
        {
            .version = 6,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS CustomizationSiteOverrides (
                    installation_id TEXT NOT NULL,
                    canonical_host TEXT NOT NULL,
                    PRIMARY KEY (installation_id, canonical_host),
                    FOREIGN KEY (installation_id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
                );
                CREATE INDEX IF NOT EXISTS CustomizationSiteOverridesHost ON CustomizationSiteOverrides(canonical_host);
            )#"sv,
        },
        {
            .version = 7,
            .sql = R"#(
                ALTER TABLE CustomizationInstallations ADD COLUMN incarnation TEXT NOT NULL DEFAULT '';
                UPDATE CustomizationInstallations SET incarnation = lower(hex(randomblob(16))) WHERE incarnation = '';
            )#"sv,
        },
        {
            .version = 8,
            .sql = R"#(
                ALTER TABLE CustomizationInstallations ADD COLUMN mutation_generation INTEGER NOT NULL DEFAULT 1 CHECK (mutation_generation > 0);
            )#"sv,
        },
        {
            .version = 9,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS CustomizationCompiledStyleArtifacts (
                    id TEXT PRIMARY KEY,
                    incarnation TEXT NOT NULL,
                    revision INTEGER NOT NULL CHECK (revision > 0),
                    compiler_identity TEXT NOT NULL,
                    source_digest TEXT NOT NULL,
                    variables_digest TEXT NOT NULL,
                    css TEXT NOT NULL,
                    FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
                );
            )#"sv,
        },
        {
            .version = 10,
            .sql = R"#(
                ALTER TABLE CustomizationInstallations ADD COLUMN active_revision_day TEXT NOT NULL DEFAULT '';
                CREATE TRIGGER CustomizationTrackActiveRevisionDay
                AFTER UPDATE OF active_revision ON CustomizationInstallations
                WHEN NEW.active_revision != OLD.active_revision
                BEGIN
                    UPDATE CustomizationInstallations SET active_revision_day = date('now', 'localtime') WHERE id = NEW.id;
                END;
                CREATE TABLE CustomizationSiteFavicons (
                    site TEXT PRIMARY KEY NOT NULL,
                    png_base64 TEXT NOT NULL,
                    refreshed_on TEXT NOT NULL
                );
            )#"sv,
        },
    });
    return database.migrate("Customization"sv, migrations, mode);
}

ErrorOr<NonnullOwnPtr<Store>> Store::create(NonnullRefPtr<Database::Database> database)
{
    TRY(database->set_busy_timeout(250));
    return adopt_own(*new Store { move(database) });
}

Store::Store(NonnullRefPtr<Database::Database> database)
    : m_database(move(database))
{
}

ErrorOr<SiteFavicon> Store::site_favicon(Summary const& item, String const& site)
{
    if (!m_read_site_favicon.has_value())
        m_read_site_favicon = TRY(m_database->prepare_statement(R"#(
        SELECT COALESCE(f.png_base64, '') AS png_base64,
            f.site IS NULL OR (i.active_revision_day = date('now', 'localtime') AND f.refreshed_on < i.active_revision_day) AS may_refresh
        FROM CustomizationInstallations i LEFT JOIN CustomizationSiteFavicons f ON f.site = :site
        WHERE i.id = :id AND i.active_revision = :revision AND i.incarnation = :incarnation;
    )#"sv));
    SiteFavicon result;
    TRY(m_database->try_execute_bound_statement(*m_read_site_favicon, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("site"sv, site));
        TRY(bind("id"sv, item.id));
        TRY(bind("revision"sv, item.active_revision));
        return bind("incarnation"sv, item.installation_incarnation);
    }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        result.png_base64 = TRY(row.read_text("png_base64"sv, maximum_site_favicon_png_bytes * 4 / 3));
        result.may_refresh = TRY(row.read_bool("may_refresh"sv));
        return {};
    }));
    return result;
}

ErrorOr<void> Store::cache_site_favicon(String const& site, String const& png_base64)
{
    if (!m_cache_site_favicon.has_value())
        m_cache_site_favicon = TRY(m_database->prepare_statement(R"#(
        INSERT INTO CustomizationSiteFavicons (site, png_base64, refreshed_on)
        VALUES (:site, :png_base64, date('now', 'localtime'))
        ON CONFLICT(site) DO UPDATE SET png_base64 = excluded.png_base64, refreshed_on = excluded.refreshed_on
        WHERE CustomizationSiteFavicons.refreshed_on < excluded.refreshed_on;
    )#"sv));
    return m_database->try_execute_bound_statement(*m_cache_site_favicon, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("site"sv, site));
        return bind("png_base64"sv, png_base64);
    });
}

static ErrorOr<i64> advance_mutation_generation(Database::Database& database, StringView id)
{
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(database.prepare_statement("UPDATE CustomizationInstallations SET mutation_generation = mutation_generation + 1 WHERE id = :id AND mutation_generation < 9223372036854775807;"sv));
    TRY(database.try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }));
    auto current = TRY(database.prepare_statement("SELECT mutation_generation FROM CustomizationInstallations WHERE id = :id;"sv));
    Optional<i64> generation;
    TRY(database.try_execute_bound_statement(current, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        generation = TRY(row.read_integer<i64>("mutation_generation"sv));
        return {};
    }));
    if (!generation.has_value())
        return Error::from_string_literal("Customization installation disappeared during mutation");
    if (*generation == NumericLimits<i64>::max())
        return Error::from_string_literal("Customization mutation generation limit reached");
    return *generation;
}

static ErrorOr<u32> stage_install_in_transaction(Database::Database& database, Installation const& installation)
{
    auto grants = TRY(serialize_string_list(installation.grants));
    auto dependencies = TRY(serialize_string_list(installation.dependencies));
    auto exists = TRY(database.prepare_statement("SELECT COUNT(*) AS count FROM CustomizationInstallations;"sv));
    auto count = TRY(database.try_execute_bound_statement_one<u32>(exists, [](auto&) -> ErrorOr<void> { return {}; }, [](Database::ResultRow& row) { return row.read_integer<u32>("count"sv); }));
    if (count >= MAX_INSTALLATIONS) {
        auto exists_statement = TRY(database.prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id;"sv));
        bool already_exists = false;
        TRY(database.try_execute_bound_statement(exists_statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [&](Database::ResultRow&) -> ErrorOr<void> { already_exists = true; return {}; }));
        if (!already_exists)
            return invalid_input();
    }
    bool already_exists = false;
    auto existing_row = TRY(database.prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id;"sv));
    TRY(database.try_execute_bound_statement(existing_row, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [&](Database::ResultRow&) -> ErrorOr<void> { already_exists = true; return {}; }));
    auto ensure = TRY(database.prepare_statement("INSERT INTO CustomizationInstallations (id, incarnation, mutation_generation) VALUES (:id, lower(hex(randomblob(16))), 1) ON CONFLICT(id) DO NOTHING;"sv));
    TRY(database.try_execute_bound_statement(ensure, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }));
    if (already_exists)
        TRY(advance_mutation_generation(database, installation.id));
    auto conflicting_kind_query = TRY(database.prepare_statement(R"#(
        SELECT 1 AS found
        FROM CustomizationInstallations AS i
        JOIN CustomizationRevisions AS r ON r.id = i.id
        WHERE i.id = :id
          AND r.kind != :kind
          AND (r.staged = 1 OR (r.staged = 0 AND i.active_revision > 0 AND r.revision = i.active_revision))
        LIMIT 1;
    )#"sv));
    bool has_conflicting_kind = false;
    TRY(database.try_execute_bound_statement(conflicting_kind_query, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, installation.id));
        return bind("kind"sv, static_cast<i64>(installation.kind));
    }, [&](Database::ResultRow&) -> ErrorOr<void> { has_conflicting_kind = true; return {}; }));
    if (has_conflicting_kind)
        return Error::from_string_literal("Installation kind cannot change");
    auto next_revision = TRY(database.prepare_statement("SELECT next_revision FROM CustomizationInstallations WHERE id = :id;"sv));
    auto revision = TRY(database.try_execute_bound_statement_one<i64>(next_revision, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [](Database::ResultRow& row) { return row.read_integer<i64>("next_revision"sv); }));
    if (revision <= 0 || revision > MAX_INSTALLATION_REVISION)
        return Error::from_string_literal("Customization installation revision limit reached");
    auto reserve_revision = TRY(database.prepare_statement("UPDATE CustomizationInstallations SET next_revision = :next_revision WHERE id = :id;"sv));
    TRY(database.try_execute_bound_statement(reserve_revision, [&](auto& bind) -> ErrorOr<void> { TRY(bind("next_revision"sv, revision + 1)); return bind("id"sv, installation.id); }));
    auto delete_pending = TRY(database.prepare_statement("DELETE FROM CustomizationRevisions WHERE id = :id AND staged = 1;"sv));
    TRY(database.try_execute_bound_statement(delete_pending, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }));
    auto insert = TRY(database.prepare_statement(R"#(
            INSERT INTO CustomizationRevisions (id, revision, kind, name, version, source, grants_json, dependencies_json, item_order, enabled, local_edits, staged, provenance_json)
            VALUES (:id, :revision, :kind, :name, :version, :source, :grants, :dependencies, :item_order, :enabled, :local_edits, 1, :provenance);
        )#"sv));
    TRY(database.try_execute_bound_statement(insert, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, installation.id));
        TRY(bind("revision"sv, revision));
        TRY(bind("kind"sv, static_cast<i64>(installation.kind)));
        TRY(bind("name"sv, installation.name));
        TRY(bind("version"sv, installation.version));
        TRY(bind("source"sv, installation.source));
        TRY(bind("provenance"sv, installation.provenance_json));
        TRY(bind("grants"sv, grants));
        TRY(bind("dependencies"sv, dependencies));
        TRY(bind("item_order"sv, installation.order));
        TRY(bind("enabled"sv, installation.enabled));
        TRY(bind("local_edits"sv, installation.has_local_edits));
        return {};
    }));
    return static_cast<u32>(revision);
}

ErrorOr<Database::MigrationOutcome> Store::install_bundled_youtube_windowed_userscript_once(Installation const& installation, ReadonlySpan<StringView> superseded_source_digests, ReadonlySpan<StringView> second_upgrade_digests, ReadonlySpan<StringView> third_upgrade_digests)
{
    if (installation.id != "gribble-youtube-windowed-fullscreen"sv || installation.kind != Kind::Script || !installation.enabled)
        return invalid_input();
    return install_bundled_example_once(installation, "GribbleBundledYouTubeWindowedFullscreen"sv, superseded_source_digests, second_upgrade_digests, third_upgrade_digests);
}

ErrorOr<Database::MigrationOutcome> Store::install_bundled_example_once(Installation const& installation, StringView receipt, ReadonlySpan<StringView> superseded_source_digests, ReadonlySpan<StringView> second_upgrade_digests, ReadonlySpan<StringView> third_upgrade_digests)
{
    auto bundled_installation_id = installation.id.bytes_as_string_view();
    if (!installation.grants.is_empty() || !installation.dependencies.is_empty())
        return invalid_input();
    TRY(validate(installation));

    auto activate_bundle = [&](Database::Database& database, Installation const& candidate) -> ErrorOr<void> {
        auto staged_revision = TRY(stage_install_in_transaction(database, candidate));
        auto activate = TRY(database.prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(database.try_execute_bound_statement(activate, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("revision"sv, staged_revision));
            return bind("id"sv, candidate.id);
        }));
        auto mark_active = TRY(database.prepare_statement("UPDATE CustomizationRevisions SET staged = 0 WHERE id = :id AND revision = :revision AND staged = 1;"sv));
        TRY(database.try_execute_bound_statement(mark_active, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, candidate.id));
            return bind("revision"sv, staged_revision);
        }));
        TRY(advance_mutation_generation(database, candidate.id));
        TRY(increment_order_generation(database, static_cast<i64>(candidate.kind)));
        return {};
    };

    auto upgrade_bundle = [&](Database::Database& database, ReadonlySpan<StringView> accepted_digests) -> ErrorOr<void> {
        auto current = TRY(active_installation(bundled_installation_id));
        if (!current.has_value() || current->kind != Kind::Script || current->has_local_edits
            || TRY(pending_installation(bundled_installation_id)).has_value())
            return {};
        auto digest = TRY(sha256_hex(current->source));
        if (!accepted_digests.contains_slow(digest))
            return {};
        auto updated = installation;
        updated.enabled = current->enabled;
        updated.order = current->order;
        return activate_bundle(database, updated);
    };

    auto migrations = to_array<Database::Migration>({
        {
            .version = 1,
            .backfill = [&](Database::Database& database) -> ErrorOr<void> {
                // This receipt is intentionally independent from the Customization schema
                // version and has no foreign key to the installation. Removal therefore
                // remains durable across later session creation.
                auto exists_query = TRY(database.prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id LIMIT 1;"sv));
                bool installation_exists = false;
                TRY(database.try_execute_bound_statement(exists_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [&](Database::ResultRow&) -> ErrorOr<void> {
                    installation_exists = true;
                    return {};
                }));
                if (installation_exists)
                    return {};

                if (installation.kind == Kind::Style && installation.id == "gribble-comic-clankify-everything"sv) {
                    // Adopt an existing Clank adaptation in place, retaining its chosen face, settings and ID.
                    auto query = TRY(database.prepare_statement(R"(
                        SELECT r.id FROM CustomizationRevisions r JOIN CustomizationInstallations i
                            ON r.id = i.id AND r.revision = i.active_revision
                        WHERE r.kind = :kind AND r.name = 'Comic Neuify Everything!'
                          AND instr(r.source, 'github.com/Comic-Neuify-Everything/') > 0
                          AND instr(r.source, 'Comic Clank') > 0
                    )"sv));
                    Vector<String> ids;
                    TRY(database.try_execute_bound_statement(query, [&](auto& bind) { return bind("kind"sv, static_cast<i64>(Kind::Style)); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                        ids.append(TRY(row.read_text("id"sv, 1024)));
                        return {};
                    }));
                    bool adopted = false;
                    for (auto const& id : ids) {
                        auto current = TRY(active_installation(id));
                        if (!current.has_value() || TRY(pending_installation(id)).has_value())
                            continue;
                        current->source = TRY(current->source.replace(current->name, installation.name, ReplaceMode::FirstOnly));
                        current->provenance_json = TRY(current->provenance_json.replace(current->name, installation.name, ReplaceMode::All));
                        current->name = installation.name;
                        TRY(activate_bundle(database, *current));
                        adopted = true;
                    }
                    if (adopted)
                        return {};
                }
                return activate_bundle(database, installation);
            },
        },
        {
            .version = 2,
            .backfill = [&](Database::Database& database) -> ErrorOr<void> {
                return upgrade_bundle(database, superseded_source_digests);
            },
        },
        {
            .version = 3,
            .backfill = [&](Database::Database& database) -> ErrorOr<void> {
                return upgrade_bundle(database, second_upgrade_digests);
            },
        },
        {
            .version = 4,
            .backfill = [&](Database::Database& database) -> ErrorOr<void> {
                return upgrade_bundle(database, third_upgrade_digests);
            },
        },
    });
    size_t migration_count = 1;
    if (!third_upgrade_digests.is_empty())
        migration_count = 4;
    else if (!second_upgrade_digests.is_empty())
        migration_count = 3;
    else if (!superseded_source_digests.is_empty())
        migration_count = 2;
    return m_database->migrate(receipt, migrations.span().trim(migration_count));
}

ErrorOr<u32> Store::stage_install(Installation const& installation)
{
    TRY(validate(installation));
    u32 staged_revision = 0;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        staged_revision = TRY(stage_install_in_transaction(*m_database, installation));
        return {};
    }));
    return staged_revision;
}

ErrorOr<RevisionedInstallation> Store::stage_install_and_read_pending(Installation const& installation, Optional<u32> expected_active_revision, Optional<u32> expected_pending_revision, Optional<StringView> expected_installation_incarnation, Optional<i64> expected_mutation_generation)
{
    TRY(validate(installation));
    Optional<RevisionedInstallation> staged_snapshot;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        auto active_query = TRY(m_database->prepare_statement("SELECT active_revision, mutation_generation FROM CustomizationInstallations WHERE id = :id;"sv));
        Optional<u32> active_revision;
        Optional<i64> mutation_generation;
        TRY(m_database->try_execute_bound_statement(active_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            active_revision = TRY(row.read_integer<u32>("active_revision"sv));
            mutation_generation = TRY(row.read_integer<i64>("mutation_generation"sv));
            return {};
        }));
        if (active_revision.value_or(0) != expected_active_revision.value_or(0))
            return Error::from_string_literal("Active customization changed before staging");
        if (mutation_generation != expected_mutation_generation)
            return Error::from_string_literal("Customization changed before staging");
        auto current_incarnation = TRY(this->installation_incarnation(installation.id));
        if (current_incarnation.has_value() != expected_installation_incarnation.has_value()
            || (current_incarnation.has_value() && *current_incarnation != *expected_installation_incarnation))
            return Error::from_string_literal("Customization installation changed before staging");

        auto pending_query = TRY(m_database->prepare_statement("SELECT revision FROM CustomizationRevisions WHERE id = :id AND staged = 1 ORDER BY revision DESC LIMIT 1;"sv));
        Optional<u32> pending_revision;
        TRY(m_database->try_execute_bound_statement(pending_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            pending_revision = TRY(row.read_integer<u32>("revision"sv));
            return {};
        }));
        if (pending_revision != expected_pending_revision)
            return Error::from_string_literal("Pending customization candidate changed before staging");

        auto candidate_revision = TRY(stage_install_in_transaction(*m_database, installation));
        auto candidate = TRY(revisioned_installation(installation.id, true));
        if (!candidate.has_value() || candidate->revision != candidate_revision)
            return Error::from_string_literal("Customization candidate could not be read in its staging transaction");
        staged_snapshot = candidate.release_value();
        return {};
    }));
    if (!staged_snapshot.has_value())
        return Error::from_string_literal("Customization staging transaction produced no candidate");
    return staged_snapshot.release_value();
}

ErrorOr<bool> Store::discard_staged_installation(StringView id, u32 expected_staged_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation)
{
    if (!valid_id(id) || expected_staged_revision == 0 || expected_installation_incarnation.bytes().size() != 32 || expected_mutation_generation <= 0)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_parameter = TRY(String::from_utf8(expected_installation_incarnation));
    bool discarded = false;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        auto current_incarnation = TRY(this->installation_incarnation(id_string));
        if (!current_incarnation.has_value() || *current_incarnation != expected_installation_incarnation) {
            discarded = false;
            return {};
        }
        auto current_generation = TRY(this->mutation_generation(id_string));
        if (!current_generation.has_value() || *current_generation != expected_mutation_generation) {
            discarded = false;
            return {};
        }
        auto statement = TRY(m_database->prepare_statement(R"#(
            DELETE FROM CustomizationRevisions
            WHERE id = :id
                AND revision = :revision
                AND staged = 1
                AND :incarnation = (SELECT incarnation FROM CustomizationInstallations WHERE id = :id)
                AND revision != (SELECT active_revision FROM CustomizationInstallations WHERE id = :id);
        )#"sv));
        TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            TRY(bind("revision"sv, expected_staged_revision));
            return bind("incarnation"sv, incarnation_parameter);
        }));
        auto remaining = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationRevisions WHERE id = :id AND revision = :revision AND staged = 1;"sv));
        bool still_staged = false;
        TRY(m_database->try_execute_bound_statement(remaining, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("revision"sv, expected_staged_revision);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { still_staged = true; return {}; }));
        discarded = !still_staged;
        if (!discarded)
            return {};
        auto active_revision_query = TRY(m_database->prepare_statement("SELECT active_revision FROM CustomizationInstallations WHERE id = :id;"sv));
        auto active_revision = TRY(m_database->try_execute_bound_statement_one<u32>(active_revision_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) { return row.read_integer<u32>("active_revision"sv); }));
        if (active_revision > 0)
            TRY(advance_mutation_generation(*m_database, id_string));

        // Candidate deletion and empty placeholder removal share this transaction. A newer
        // staged candidate or an active revision prevents removal, even if another connection
        // tries to stage between cancellation's earlier reads and cleanup.
        auto remove_empty = TRY(m_database->prepare_statement(R"#(
            DELETE FROM CustomizationInstallations
            WHERE id = :id
              AND active_revision = 0
              AND :incarnation = incarnation
              AND NOT EXISTS (SELECT 1 FROM CustomizationRevisions WHERE id = :id AND staged = 1);
        )#"sv));
        TRY(m_database->try_execute_bound_statement(remove_empty, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("incarnation"sv, incarnation_parameter);
        }));
        return {};
    }));
    return discarded;
}

ErrorOr<void> Store::promote_staged(StringView id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits)
{
    if (!valid_id(id) || expected_staged_revision == 0 || (expected_active_revision.has_value() && *expected_active_revision == 0) || expected_installation_incarnation.bytes().size() != 32 || expected_mutation_generation <= 0)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto statement = TRY(m_database->prepare_statement(R"#(
            SELECT active_revision, local_edits, incarnation, mutation_generation FROM CustomizationInstallations AS i
            LEFT JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
            WHERE i.id = :id;
        )#"sv));
        struct State {
            i64 active;
            bool local_edits;
            String incarnation;
            i64 mutation_generation;
        };
        auto state = TRY(m_database->try_execute_bound_statement_one<State>(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<State> { return State { TRY(row.read_integer<i64>("active_revision"sv)), TRY(row.read_optional_integer<i64>("local_edits"sv)).value_or(0) != 0, TRY(row.read_text("incarnation"sv, 64)), TRY(row.read_integer<i64>("mutation_generation"sv)) }; }));
        if (state.incarnation != expected_installation_incarnation)
            return Error::from_string_literal("Customization installation changed during review");
        if (state.mutation_generation != expected_mutation_generation)
            return Error::from_string_literal("Customization changed during review");
        auto staged_query = TRY(m_database->prepare_statement("SELECT revision, kind, source FROM CustomizationRevisions WHERE id = :id AND staged = 1 ORDER BY revision DESC LIMIT 1;"sv));
        struct Candidate {
            i64 revision;
            i64 kind;
            String source;
        };
        auto candidate = TRY(m_database->try_execute_bound_statement_one<Candidate>(staged_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<Candidate> { return Candidate { TRY(row.read_integer<i64>("revision"sv)), TRY(row.read_integer<i64>("kind"sv)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)) }; }));
        auto expected_active = expected_active_revision.value_or(0);
        if (state.active != expected_active)
            return Error::from_string_literal("Active customization revision changed during review");
        if (candidate.revision != static_cast<i64>(expected_staged_revision))
            return Error::from_string_literal("Staged customization revision changed during review");
        if (state.active > 0 && state.local_edits && !allow_overwrite_local_edits)
            return Error::from_string_literal("Promotion would overwrite local edits");
        if (candidate.kind == static_cast<i64>(Kind::Style) && compiler_identity_for_style_source(candidate.source).has_value())
            return Error::from_string_literal("Compiled styles must use the compile-before-promotion transaction");
        auto update_installation = TRY(m_database->prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(update_installation, [&](auto& bind) -> ErrorOr<void> { TRY(bind("revision"sv, candidate.revision)); return bind("id"sv, id_string); }));
        auto update_revision = TRY(m_database->prepare_statement("UPDATE CustomizationRevisions SET staged = 0 WHERE id = :id AND revision = :revision;"sv));
        TRY(m_database->try_execute_bound_statement(update_revision, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("revision"sv, candidate.revision); }));
        TRY(advance_mutation_generation(*m_database, id_string));
        TRY(increment_order_generation(*m_database, candidate.kind));
        return {};
    });
}

ErrorOr<void> Store::promote_staged_with_compiled_style(StringView id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, Optional<StringView> expected_variable_record, Optional<StringView> replacement_variable_record, CompiledStyleArtifact const& artifact)
{
    return promote_staged_with_style_variables_impl(id, expected_staged_revision, expected_active_revision, expected_installation_incarnation, expected_mutation_generation, allow_overwrite_local_edits, expected_variable_record, replacement_variable_record, &artifact);
}

ErrorOr<void> Store::promote_staged_with_style_variables(StringView id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, Optional<StringView> expected_variable_record, StringView replacement_variable_record)
{
    return promote_staged_with_style_variables_impl(id, expected_staged_revision, expected_active_revision, expected_installation_incarnation, expected_mutation_generation, allow_overwrite_local_edits, expected_variable_record, replacement_variable_record, nullptr);
}

ErrorOr<void> Store::promote_staged_with_style_variables_impl(StringView id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, Optional<StringView> expected_variable_record, Optional<StringView> replacement_variable_record, CompiledStyleArtifact const* artifact)
{
    if (!valid_id(id) || expected_staged_revision == 0 || (expected_active_revision.has_value() && *expected_active_revision == 0) || expected_installation_incarnation.bytes().size() != 32 || expected_mutation_generation <= 0)
        return invalid_input();
    if (!replacement_variable_record.has_value() && !artifact)
        return invalid_input();
    if (artifact)
        TRY(validate_compiled_style_artifact(*artifact));
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(expected_installation_incarnation));
    return m_database->transaction([&]() -> ErrorOr<void> {
        TRY(validate_style_variable_preimage(*m_database, id_string, expected_variable_record));
        auto state_query = TRY(m_database->prepare_statement(R"#(
            SELECT active_revision, incarnation, mutation_generation,
                   COALESCE((SELECT local_edits FROM CustomizationRevisions WHERE id = CustomizationInstallations.id AND revision = CustomizationInstallations.active_revision), 0) AS local_edits
            FROM CustomizationInstallations WHERE id = :id;
        )#"sv));
        struct State { i64 active_revision; String incarnation; i64 mutation_generation; bool local_edits; };
        auto state = TRY(m_database->try_execute_bound_statement_one<State>(state_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<State> {
            return State { TRY(row.read_integer<i64>("active_revision"sv)), TRY(row.read_text("incarnation"sv, 64)), TRY(row.read_integer<i64>("mutation_generation"sv)), TRY(row.read_bool("local_edits"sv)) };
        }));
        if (state.incarnation != incarnation_string || state.mutation_generation != expected_mutation_generation)
            return Error::from_string_literal("Customization changed while style compilation was running");
        if (state.active_revision != static_cast<i64>(expected_active_revision.value_or(0)))
            return Error::from_string_literal("Active customization changed while style compilation was running");
        if (state.active_revision > 0 && state.local_edits && !allow_overwrite_local_edits)
            return Error::from_string_literal("Promotion would overwrite local edits");

        auto candidate_query = TRY(m_database->prepare_statement("SELECT revision, kind, source FROM CustomizationRevisions WHERE id = :id AND staged = 1 ORDER BY revision DESC LIMIT 1;"sv));
        struct Candidate { i64 revision; i64 kind; String source; };
        auto candidate = TRY(m_database->try_execute_bound_statement_one<Candidate>(candidate_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<Candidate> {
            return Candidate { TRY(row.read_integer<i64>("revision"sv)), TRY(row.read_integer<i64>("kind"sv)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)) };
        }));
        if (candidate.revision != static_cast<i64>(expected_staged_revision))
            return Error::from_string_literal("Staged customization changed while style compilation was running");
        if (candidate.kind != static_cast<i64>(Kind::Style))
            return Error::from_string_literal("Style variables can only be promoted with a user style");

        auto variable_record = replacement_variable_record.has_value()
            ? TRY(String::from_utf8(*replacement_variable_record))
            : TRY(read_style_variable_record(*m_database, id_string));
        TRY(validate_style_variable_record_for_source(candidate.source, variable_record));
        auto candidate_metadata = Web::Customization::parse_usercss_metadata(candidate.source);
        bool candidate_requires_compilation = candidate_metadata.is_valid() && candidate_metadata.metadata.has_value()
            && (candidate_metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Less || candidate_metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Stylus);
        if (candidate_requires_compilation && !artifact)
            return Error::from_string_literal("Compiled styles must compile successfully before promotion");
        if (artifact) {
            TRY(store_compiled_style_artifact(*m_database, id_string, incarnation_string, expected_staged_revision, candidate.source, variable_record, *artifact));
        } else {
            auto delete_artifact = TRY(m_database->prepare_statement("DELETE FROM CustomizationCompiledStyleArtifacts WHERE id = :id;"sv));
            TRY(m_database->try_execute_bound_statement(delete_artifact, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }));
        }
        if (replacement_variable_record.has_value())
            TRY(set_style_variable_record_in_transaction(*m_database, id_string, *replacement_variable_record));
        auto update_installation = TRY(m_database->prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(update_installation, [&](auto& bind) -> ErrorOr<void> { TRY(bind("revision"sv, candidate.revision)); return bind("id"sv, id_string); }));
        auto update_revision = TRY(m_database->prepare_statement("UPDATE CustomizationRevisions SET staged = 0 WHERE id = :id AND revision = :revision;"sv));
        TRY(m_database->try_execute_bound_statement(update_revision, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("revision"sv, candidate.revision); }));
        TRY(advance_mutation_generation(*m_database, id_string));
        TRY(increment_order_generation(*m_database, static_cast<i64>(Kind::Style)));
        return {};
    });
}

ErrorOr<void> Store::set_active_style_variables_with_compiled_style(StringView id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, Optional<StringView> expected_variable_record, StringView replacement_variable_record, CompiledStyleArtifact const& artifact)
{
    if (!valid_id(id) || expected_installation_incarnation.bytes().size() != 32 || expected_active_revision == 0 || expected_mutation_generation <= 0)
        return invalid_input();
    TRY(validate_compiled_style_artifact(artifact));
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(expected_installation_incarnation));
    return m_database->transaction([&]() -> ErrorOr<void> {
        TRY(validate_management_snapshot(*m_database, id_string, incarnation_string, expected_active_revision, expected_mutation_generation));
        TRY(validate_style_variable_preimage(*m_database, id_string, expected_variable_record));
        auto active_query = TRY(m_database->prepare_statement("SELECT kind, source FROM CustomizationRevisions WHERE id = :id AND revision = :revision AND staged = 0;"sv));
        struct ActiveStyle { i64 kind; String source; };
        auto active = TRY(m_database->try_execute_bound_statement_one<ActiveStyle>(active_query, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("revision"sv, expected_active_revision);
        }, [](Database::ResultRow& row) -> ErrorOr<ActiveStyle> { return ActiveStyle { TRY(row.read_integer<i64>("kind"sv)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)) }; }));
        if (active.kind != static_cast<i64>(Kind::Style))
            return Error::from_string_literal("Compiled style variables can only be changed on an active user style");
        TRY(store_compiled_style_artifact(*m_database, id_string, incarnation_string, expected_active_revision, active.source, replacement_variable_record, artifact));
        TRY(set_style_variable_record_in_transaction(*m_database, id_string, replacement_variable_record));
        return {};
    });
}

ErrorOr<void> Store::store_active_compiled_style_artifact(StringView id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, Optional<StringView> expected_variable_record, CompiledStyleArtifact const& artifact)
{
    if (!valid_id(id) || expected_installation_incarnation.bytes().size() != 32 || expected_active_revision == 0 || expected_mutation_generation <= 0)
        return invalid_input();
    TRY(validate_compiled_style_artifact(artifact));
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(expected_installation_incarnation));
    return m_database->transaction([&]() -> ErrorOr<void> {
        TRY(validate_management_snapshot(*m_database, id_string, incarnation_string, expected_active_revision, expected_mutation_generation));
        TRY(validate_style_variable_preimage(*m_database, id_string, expected_variable_record));
        auto active_query = TRY(m_database->prepare_statement("SELECT kind, source FROM CustomizationRevisions WHERE id = :id AND revision = :revision AND staged = 0;"sv));
        struct ActiveStyle { i64 kind; String source; };
        auto active = TRY(m_database->try_execute_bound_statement_one<ActiveStyle>(active_query, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("revision"sv, expected_active_revision);
        }, [](Database::ResultRow& row) -> ErrorOr<ActiveStyle> { return ActiveStyle { TRY(row.read_integer<i64>("kind"sv)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)) }; }));
        if (active.kind != static_cast<i64>(Kind::Style))
            return Error::from_string_literal("Only an active user style can be recompiled");
        auto variable_record = TRY(read_style_variable_record(*m_database, id_string));
        return store_compiled_style_artifact(*m_database, id_string, incarnation_string, expected_active_revision, active.source, variable_record, artifact);
    });
}

ErrorOr<void> Store::promote_staged_and_replace_values(StringView id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, ReadonlySpan<Value> values)
{
    if (!valid_id(id) || expected_staged_revision == 0 || (expected_active_revision.has_value() && *expected_active_revision == 0) || expected_installation_incarnation.bytes().size() != 32 || expected_mutation_generation <= 0)
        return invalid_input();

    if (values.size() > MAX_VALUES_PER_INSTALLATION)
        return Error::from_string_literal("Customization value count limit exceeded");
    HashTable<String> keys;
    Checked<size_t> total_bytes { 0 };
    for (auto const& value : values) {
        if (value.key.is_empty() || value.key.bytes().size() > MAX_VALUE_KEY_BYTES || value.data.bytes().size() > MAX_VALUE_BYTES)
            return Error::from_string_literal("Backup contains an invalid or oversized stored value");
        if (keys.contains(value.key))
            return Error::from_string_literal("Backup contains duplicate stored value keys");
        keys.set(value.key);
        total_bytes += value.key.bytes().size();
        total_bytes += value.data.bytes().size();
        if (total_bytes.has_overflow() || total_bytes.value() > MAX_VALUE_BYTES_PER_INSTALLATION)
            return Error::from_string_literal("Customization value storage limit exceeded");
        // Backup values are the same serialized JSON strings accepted by the GM bridge.
        // Parse with the repository's bounded JSON parser before opening the transaction.
        if (JsonValue::from_string(value.data).is_error())
            return Error::from_string_literal("Backup contains an invalid serialized stored value");
    }

    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(expected_installation_incarnation));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto state_statement = TRY(m_database->prepare_statement(R"#(
            SELECT active_revision, incarnation, mutation_generation,
                   COALESCE((SELECT local_edits FROM CustomizationRevisions
                             WHERE id = CustomizationInstallations.id
                               AND revision = CustomizationInstallations.active_revision), 0) AS local_edits,
                   COALESCE((SELECT kind FROM CustomizationRevisions
                             WHERE id = CustomizationInstallations.id
                               AND revision = CustomizationInstallations.active_revision), -1) AS active_kind
            FROM CustomizationInstallations WHERE id = :id;
        )#"sv));
        struct State {
            i64 active_revision;
            String incarnation;
            i64 mutation_generation;
            bool local_edits;
            i64 active_kind;
        };
        auto state = TRY(m_database->try_execute_bound_statement_one<State>(state_statement,
            [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); },
            [](Database::ResultRow& row) -> ErrorOr<State> {
                return State {
                    TRY(row.read_integer<i64>("active_revision"sv)),
                    TRY(row.read_text("incarnation"sv, 64)),
                    TRY(row.read_integer<i64>("mutation_generation"sv)),
                    TRY(row.read_bool("local_edits"sv)),
                    TRY(row.read_integer<i64>("active_kind"sv)),
                };
            }));
        if (state.incarnation != incarnation_string)
            return Error::from_string_literal("Customization installation changed during backup restore");
        if (state.mutation_generation != expected_mutation_generation)
            return Error::from_string_literal("Customization changed during backup restore");
        if (state.active_revision != static_cast<i64>(expected_active_revision.value_or(0)))
            return Error::from_string_literal("Active customization revision changed during backup restore");
        if (state.active_revision > 0 && state.active_kind != static_cast<i64>(Kind::Script))
            return Error::from_string_literal("Stored values can only be restored to a userscript");
        if (state.active_revision > 0 && state.local_edits && !allow_overwrite_local_edits)
            return Error::from_string_literal("Promotion would overwrite local edits");

        auto staged_statement = TRY(m_database->prepare_statement("SELECT revision, kind FROM CustomizationRevisions WHERE id = :id AND staged = 1 ORDER BY revision DESC LIMIT 1;"sv));
        struct Candidate {
            i64 revision;
            i64 kind;
        };
        auto candidate = TRY(m_database->try_execute_bound_statement_one<Candidate>(staged_statement,
            [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); },
            [](Database::ResultRow& row) -> ErrorOr<Candidate> {
                return Candidate { TRY(row.read_integer<i64>("revision"sv)), TRY(row.read_integer<i64>("kind"sv)) };
            }));
        if (candidate.revision != static_cast<i64>(expected_staged_revision))
            return Error::from_string_literal("Staged customization revision changed during backup restore");
        if (candidate.kind != static_cast<i64>(Kind::Script))
            return Error::from_string_literal("Stored values can only be restored with a userscript");

        auto delete_values = TRY(m_database->prepare_statement("DELETE FROM CustomizationValues WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(delete_values, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }));

        auto insert_value = TRY(m_database->prepare_statement("INSERT INTO CustomizationValues (id, key, data, revision) VALUES (:id, :key, :data, 1);"sv));
        for (auto const& value : values) {
            TRY(m_database->try_execute_bound_statement(insert_value, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("id"sv, id_string));
                TRY(bind("key"sv, value.key));
                return bind("data"sv, value.data);
            }));
        }

        auto update_installation = TRY(m_database->prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(update_installation, [&](auto& bind) -> ErrorOr<void> { TRY(bind("revision"sv, candidate.revision)); return bind("id"sv, id_string); }));
        auto update_revision = TRY(m_database->prepare_statement("UPDATE CustomizationRevisions SET staged = 0 WHERE id = :id AND revision = :revision;"sv));
        TRY(m_database->try_execute_bound_statement(update_revision, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("revision"sv, candidate.revision); }));
        TRY(advance_mutation_generation(*m_database, id_string));
        TRY(increment_order_generation(*m_database, candidate.kind));
        return {};
    });
}

static ErrorOr<void> validate_management_snapshot(Database::Database& database, StringView id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation)
{
    if (expected_incarnation.bytes().size() != 32 || expected_active_revision == 0 || expected_mutation_generation <= 0)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(database.prepare_statement("SELECT active_revision, incarnation, mutation_generation FROM CustomizationInstallations WHERE id = :id;"sv));
    struct Snapshot {
        u32 active_revision;
        String incarnation;
        i64 mutation_generation;
    };
    auto current = TRY(database.try_execute_bound_statement_one<Snapshot>(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<Snapshot> {
        return Snapshot { TRY(row.read_integer<u32>("active_revision"sv)), TRY(row.read_text("incarnation"sv, 64)), TRY(row.read_integer<i64>("mutation_generation"sv)) };
    }));
    if (current.incarnation != expected_incarnation || current.active_revision != expected_active_revision || current.mutation_generation != expected_mutation_generation)
        return Error::from_string_literal("Customization changed since this page was loaded; refresh before retrying");
    return {};
}

ErrorOr<void> Store::remove_installation(StringView id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        TRY(validate_management_snapshot(*m_database, id_string, expected_incarnation, expected_active_revision, expected_mutation_generation));

        auto active_kind_query = TRY(m_database->prepare_statement(R"#(
            SELECT r.kind FROM CustomizationInstallations AS i
            JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
            WHERE i.id = :id AND i.active_revision > 0;
        )#"sv));
        Optional<i64> active_kind;
        TRY(m_database->try_execute_bound_statement(active_kind_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            active_kind = TRY(row.read_integer<i64>("kind"sv));
            return {}; }));
        if (active_kind.has_value())
            TRY(increment_order_generation(*m_database, *active_kind));

        auto delete_rows = [&](StringView sql) -> ErrorOr<void> {
            auto remove = TRY(m_database->prepare_statement(sql));
            return m_database->try_execute_bound_statement(remove, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); });
        };
        // Store instances may use a database where SQLite foreign-key enforcement is
        // disabled. Delete dependent rows explicitly so uninstall/reinstall never
        // revives site policy or leaves orphaned rows consuming the global quota.
        TRY(delete_rows("DELETE FROM CustomizationSiteOverrides WHERE installation_id = :id;"sv));
        TRY(delete_rows("DELETE FROM CustomizationCompiledStyleArtifacts WHERE id = :id;"sv));
        TRY(delete_rows("DELETE FROM CustomizationValues WHERE id = :id;"sv));
        TRY(delete_rows("DELETE FROM CustomizationRevisions WHERE id = :id;"sv));
        TRY(advance_mutation_generation(*m_database, id_string));
        TRY(delete_rows("DELETE FROM CustomizationInstallations WHERE id = :id;"sv));
        return {};
    });
}

ErrorOr<void> Store::rollback(StringView id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        TRY(validate_management_snapshot(*m_database, id_string, expected_incarnation, expected_active_revision, expected_mutation_generation));
        auto query = TRY(m_database->prepare_statement(R"#(
            SELECT MAX(revision) AS revision FROM CustomizationRevisions
            WHERE id = :id AND revision < (SELECT active_revision FROM CustomizationInstallations WHERE id = :id) AND staged = 0;
        )#"sv));
        auto previous = TRY(m_database->try_execute_bound_statement_one<Optional<i64>>(query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) { return row.read_optional_integer<i64>("revision"sv); }));
        if (!previous.has_value())
            return Error::from_string_literal("No previous customization revision");
        auto update = TRY(m_database->prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(update, [&](auto& bind) -> ErrorOr<void> { TRY(bind("revision"sv, *previous)); return bind("id"sv, id_string); }));
        auto kind_query = TRY(m_database->prepare_statement("SELECT kind FROM CustomizationRevisions WHERE id = :id AND revision = :revision;"sv));
        auto kind = TRY(m_database->try_execute_bound_statement_one<i64>(kind_query, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("revision"sv, *previous); }, [](Database::ResultRow& row) { return row.read_integer<i64>("kind"sv); }));
        TRY(increment_order_generation(*m_database, kind));
        TRY(advance_mutation_generation(*m_database, id_string));
        return {};
    });
}

ErrorOr<void> Store::rollback_with_compiled_style(StringView id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u32 target_revision, Optional<StringView> expected_variable_record, CompiledStyleArtifact const& artifact)
{
    if (!valid_id(id) || target_revision == 0 || target_revision >= expected_active_revision)
        return invalid_input();
    TRY(validate_compiled_style_artifact(artifact));
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(expected_incarnation));
    return m_database->transaction([&]() -> ErrorOr<void> {
        TRY(validate_management_snapshot(*m_database, id_string, incarnation_string, expected_active_revision, expected_mutation_generation));
        TRY(validate_style_variable_preimage(*m_database, id_string, expected_variable_record));
        auto target_query = TRY(m_database->prepare_statement("SELECT kind, staged, source FROM CustomizationRevisions WHERE id = :id AND revision = :revision;"sv));
        struct Target { i64 kind; bool staged; String source; };
        auto target = TRY(m_database->try_execute_bound_statement_one<Target>(target_query, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("revision"sv, target_revision);
        }, [](Database::ResultRow& row) -> ErrorOr<Target> { return Target { TRY(row.read_integer<i64>("kind"sv)), TRY(row.read_bool("staged"sv)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)) }; }));
        if (target.kind != static_cast<i64>(Kind::Style) || target.staged)
            return Error::from_string_literal("The selected rollback revision is not a saved user style");
        auto variable_record = TRY(read_style_variable_record(*m_database, id_string));
        TRY(store_compiled_style_artifact(*m_database, id_string, incarnation_string, target_revision, target.source, variable_record, artifact));
        auto update = TRY(m_database->prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(update, [&](auto& bind) -> ErrorOr<void> { TRY(bind("revision"sv, target_revision)); return bind("id"sv, id_string); }));
        TRY(increment_order_generation(*m_database, static_cast<i64>(Kind::Style)));
        TRY(advance_mutation_generation(*m_database, id_string));
        return {};
    });
}

ErrorOr<i64> Store::set_enabled(StringView id, StringView expected_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, bool enabled)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    i64 resulting_generation = expected_mutation_generation;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        TRY(validate_management_snapshot(*m_database, id_string, expected_incarnation, expected_active_revision, expected_mutation_generation));
        auto current_enabled_query = TRY(m_database->prepare_statement("SELECT enabled FROM CustomizationRevisions WHERE id = :id AND revision = :revision;"sv));
        auto current_enabled = TRY(m_database->try_execute_bound_statement_one<bool>(current_enabled_query, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("revision"sv, expected_active_revision);
        }, [](Database::ResultRow& row) { return row.read_bool("enabled"sv); }));
        if (current_enabled == enabled)
            return {};
        auto statement = TRY(m_database->prepare_statement(R"#(
            UPDATE CustomizationRevisions SET enabled = :enabled
            WHERE id = :id AND revision = (SELECT active_revision FROM CustomizationInstallations WHERE id = :id);
        )#"sv));
        TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { TRY(bind("enabled"sv, enabled)); return bind("id"sv, id_string); }));
        resulting_generation = TRY(advance_mutation_generation(*m_database, id_string));
        return {};
    }));
    return resulting_generation;
}

static ErrorOr<String> canonical_site_override_host(StringView host)
{
    if (host.is_empty() || host.bytes().size() > MAX_CUSTOMIZATION_SITE_HOST_BYTES)
        return invalid_input();
    auto canonical_host = Web::canonical_content_blocking_host(host);
    if (!canonical_host.has_value() || canonical_host->bytes().size() > MAX_CUSTOMIZATION_SITE_HOST_BYTES)
        return invalid_input();
    return canonical_host.release_value();
}

ErrorOr<Vector<String>> Store::disabled_sites(StringView id)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto exists = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id AND active_revision > 0;"sv));
    bool found = false;
    TRY(m_database->try_execute_bound_statement(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow&) -> ErrorOr<void> { found = true; return {}; }));
    if (!found)
        return Error::from_string_literal("Customization installation is not active");

    auto statement = TRY(m_database->prepare_statement("SELECT canonical_host FROM CustomizationSiteOverrides WHERE installation_id = :id ORDER BY canonical_host;"sv));
    Vector<String> hosts;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        hosts.append(TRY(row.read_text("canonical_host"sv, MAX_CUSTOMIZATION_SITE_HOST_BYTES)));
        return {};
    }));
    return hosts;
}

ErrorOr<Vector<String>> Store::installations_with_site_overrides(ReadonlySpan<String> installation_ids)
{
    constexpr size_t maximum_installation_ids = 100;
    if (installation_ids.size() > maximum_installation_ids)
        return invalid_input();
    if (installation_ids.is_empty())
        return Vector<String> {};

    HashTable<String> seen;
    Vector<String> unique_ids;
    unique_ids.ensure_capacity(installation_ids.size());
    for (auto const& id : installation_ids) {
        if (!valid_id(id))
            return invalid_input();
        if (seen.set(id) == HashSetResult::InsertedNewEntry)
            unique_ids.append(id);
    }
    if (unique_ids.is_empty())
        return Vector<String> {};

    StringBuilder sql;
    sql.append("SELECT DISTINCT installation_id FROM CustomizationSiteOverrides WHERE installation_id IN ("sv);
    for (size_t index = 0; index < unique_ids.size(); ++index) {
        if (index > 0)
            sql.append(", "sv);
        sql.appendff(":id{}", index);
    }
    sql.append(");"sv);
    auto statement = TRY(m_database->prepare_statement(sql.string_view()));
    Vector<String> restricted_installations;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        for (size_t index = 0; index < unique_ids.size(); ++index) {
            auto parameter_name = MUST(String::formatted("id{}", index));
            TRY(bind(parameter_name, unique_ids[index]));
        }
        return {};
    }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        restricted_installations.append(TRY(row.read_text("installation_id"sv, MAX_ID_BYTES)));
        return {};
    }));
    return restricted_installations;
}

ErrorOr<bool> Store::is_site_disabled(StringView id, StringView host)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto canonical_host = TRY(canonical_site_override_host(host));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT 1 AS found FROM CustomizationSiteOverrides AS site
        JOIN CustomizationInstallations AS install ON install.id = site.installation_id
        WHERE site.installation_id = :id AND site.canonical_host = :host AND install.active_revision > 0;
    )#"sv));
    bool found = false;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        return bind("host"sv, canonical_host);
    }, [&](Database::ResultRow&) -> ErrorOr<void> { found = true; return {}; }));
    if (found)
        return true;

    auto exists = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id AND active_revision > 0;"sv));
    bool installation_found = false;
    TRY(m_database->try_execute_bound_statement(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow&) -> ErrorOr<void> { installation_found = true; return {}; }));
    if (!installation_found)
        return Error::from_string_literal("Customization installation is not active");
    return false;
}

ErrorOr<void> Store::set_site_disabled(StringView id, StringView host, bool disabled)
{
    if (!valid_id(id))
        return invalid_input();
    auto canonical_host = TRY(canonical_site_override_host(host));
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto exists = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id AND active_revision > 0;"sv));
        bool found = false;
        TRY(m_database->try_execute_bound_statement(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow&) -> ErrorOr<void> { found = true; return {}; }));
        if (!found)
            return Error::from_string_literal("Customization installation is not active");

        if (!disabled) {
            auto remove = TRY(m_database->prepare_statement("DELETE FROM CustomizationSiteOverrides WHERE installation_id = :id AND canonical_host = :host;"sv));
            return m_database->try_execute_bound_statement(remove, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("id"sv, id_string));
                return bind("host"sv, canonical_host);
            });
        }

        auto existing = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationSiteOverrides WHERE installation_id = :id AND canonical_host = :host;"sv));
        bool already_disabled = false;
        TRY(m_database->try_execute_bound_statement(existing, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("host"sv, canonical_host);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { already_disabled = true; return {}; }));
        if (already_disabled)
            return {};

        auto counts = TRY(m_database->prepare_statement(R"#(
            SELECT
                (SELECT COUNT(*) FROM CustomizationSiteOverrides WHERE installation_id = :id) AS installation_count,
                (SELECT COUNT(*) FROM CustomizationSiteOverrides) AS total_count;
        )#"sv));
        Optional<u32> installation_count;
        Optional<u32> total_count;
        TRY(m_database->try_execute_bound_statement(counts, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            installation_count = TRY(row.read_integer<u32>("installation_count"sv));
            total_count = TRY(row.read_integer<u32>("total_count"sv));
            return {};
        }));
        if (!installation_count.has_value() || !total_count.has_value()
            || *installation_count >= MAX_SITE_OVERRIDES_PER_INSTALLATION || *total_count >= MAX_SITE_OVERRIDES_TOTAL)
            return Error::from_string_literal("Customization site override limit reached");

        auto insert = TRY(m_database->prepare_statement("INSERT INTO CustomizationSiteOverrides (installation_id, canonical_host) VALUES (:id, :host);"sv));
        TRY(m_database->try_execute_bound_statement(insert, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("host"sv, canonical_host);
        }));
        return {};
    });
}

ErrorOr<OrderMoveResult> Store::move_installation(StringView id, u32 expected_active_revision, i64 expected_order, i64 expected_order_generation, bool toward_start)
{
    if (!valid_id(id) || expected_active_revision == 0 || expected_order_generation <= 0)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    Optional<OrderMoveResult> move_result;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        struct ActiveOrderRow {
            String id;
        };

        auto active_query = TRY(m_database->prepare_statement(R"#(
            SELECT i.active_revision, r.kind, r.item_order, g.generation AS order_generation
            FROM CustomizationInstallations AS i
            JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
            JOIN CustomizationOrderGenerations AS g ON g.kind = r.kind
            WHERE i.id = :id;
        )#"sv));
        Optional<i64> active_revision;
        Optional<i64> kind;
        Optional<i64> current_order;
        Optional<i64> order_generation;
        TRY(m_database->try_execute_bound_statement(active_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            active_revision = TRY(row.read_integer<i64>("active_revision"sv));
            kind = TRY(row.read_integer<i64>("kind"sv));
            current_order = TRY(row.read_integer<i64>("item_order"sv));
            order_generation = TRY(row.read_integer<i64>("order_generation"sv));
            return {}; }));
        if (!active_revision.has_value() || *active_revision != static_cast<i64>(expected_active_revision) || !kind.has_value() || !current_order.has_value() || *current_order != expected_order || !order_generation.has_value() || *order_generation != expected_order_generation)
            return Error::from_string_literal("Customization order changed before ordering update");

        auto rows_query = TRY(m_database->prepare_statement(R"#(
            SELECT i.id
            FROM CustomizationInstallations AS i
            JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
            WHERE r.kind = :kind
            ORDER BY r.item_order, i.id;
        )#"sv));
        auto rows = TRY(m_database->try_collect_bound_statement<ActiveOrderRow>(rows_query, MAX_INSTALLATIONS, [&](auto& bind) -> ErrorOr<void> { return bind("kind"sv, *kind); }, [](Database::ResultRow& row) -> ErrorOr<ActiveOrderRow> { return ActiveOrderRow { TRY(row.read_text("id"sv, MAX_ID_BYTES)) }; }));
        size_t current_index = rows.size();
        for (size_t index = 0; index < rows.size(); ++index) {
            if (rows[index].id == id_string) {
                current_index = index;
                break;
            }
        }
        if (current_index == rows.size())
            return Error::from_string_literal("Customization installation is not active");

        if ((toward_start && current_index == 0) || (!toward_start && current_index + 1 == rows.size())) {
            move_result = OrderMoveResult {};
            return {};
        }

        auto target_index = toward_start ? current_index - 1 : current_index + 1;
        swap(rows[current_index], rows[target_index]);

        // Reassign dense installation order values in a single transaction. Updating retained
        // revisions too keeps rollback from unexpectedly restoring an old order.
        auto update = TRY(m_database->prepare_statement(R"#(
            UPDATE CustomizationRevisions SET item_order = :item_order
            WHERE id = :id;
        )#"sv));
        i64 moved_order = -1;
        for (size_t index = 0; index < rows.size(); ++index) {
            auto order = static_cast<i64>(index);
            TRY(m_database->try_execute_bound_statement(update, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("item_order"sv, order));
                return bind("id"sv, rows[index].id);
            }));
            if (rows[index].id == id_string)
                moved_order = order;
        }
        VERIFY(moved_order >= 0);
        TRY(increment_order_generation(*m_database, *kind));

        auto position_query = TRY(m_database->prepare_statement(R"#(
            SELECT COUNT(*) AS position
            FROM CustomizationInstallations AS i
            JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
            WHERE r.kind = :kind AND (r.item_order < :item_order OR (r.item_order = :item_order AND i.id <= :id));
        )#"sv));
        auto position = TRY(m_database->try_execute_bound_statement_one<i64>(position_query, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("kind"sv, *kind));
            TRY(bind("item_order"sv, moved_order));
            return bind("id"sv, id_string); }, [](Database::ResultRow& row) { return row.read_integer<i64>("position"sv); }));
        if (position <= 0 || position > static_cast<i64>(MAX_INSTALLATIONS))
            return Error::from_string_literal("Unable to determine moved customization position");
        OrderMoveResult result;
        result.order = moved_order;
        result.global_index = static_cast<size_t>(position - 1);
        for (auto const& row : rows)
            result.affected_installation_ids.append(row.id);
        move_result = AK::move(result);
        return {};
    }));
    if (!move_result.has_value())
        return Error::from_string_literal("Customization order update did not produce a result");
    return move_result.release_value();
}

ErrorOr<Vector<InjectionCandidate>> Store::injection_candidates()
{
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT i.id, r.kind, r.name, i.active_revision, i.incarnation
        FROM CustomizationInstallations AS i
        JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
        WHERE r.enabled = 1
        ORDER BY r.item_order, i.id;
    )#"sv));
    return m_database->try_collect_bound_statement<InjectionCandidate>(statement, MAX_INSTALLATIONS, [](auto&) -> ErrorOr<void> { return {}; }, [](Database::ResultRow& row) -> ErrorOr<InjectionCandidate> {
        auto kind = TRY(row.read_integer<u8>("kind"sv));
        if (kind > static_cast<u8>(Kind::Style))
            return invalid_input();
        return InjectionCandidate {
            TRY(row.read_text("id"sv, MAX_ID_BYTES)),
            static_cast<Kind>(kind),
            TRY(row.read_text("name"sv, MAX_NAME_BYTES)),
            TRY(row.read_integer<u32>("active_revision"sv)),
            TRY(row.read_text("incarnation"sv, 64)),
        };
    });
}

ErrorOr<Vector<Summary>> Store::list_installations(size_t offset, size_t limit)
{
    return search_installations(""sv, {}, offset, limit);
}

ErrorOr<Vector<Summary>> Store::search_installations(StringView query, Optional<Kind> kind, size_t offset, size_t limit)
{
    auto page = TRY(search_installations_page(query, kind, offset, limit));
    return AK::move(page.items);
}

ErrorOr<SummarySearchPage> Store::search_installations_page(StringView query, Optional<Kind> kind, size_t offset, size_t limit, Optional<bool> enabled, Optional<bool> has_site_overrides, SummarySortOrder sort_order)
{
    if (query.bytes().size() > MAX_SEARCH_QUERY_BYTES || String::from_utf8(query).is_error() || (kind.has_value() && *kind != Kind::Script && *kind != Kind::Style) || limit == 0 || limit > MAX_PAGE_SIZE || offset > MAX_INSTALLATIONS || (sort_order != SummarySortOrder::ExecutionOrder && sort_order != SummarySortOrder::Name))
        return invalid_input();
    auto owned_query = TRY(String::from_utf8(query));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT i.id, r.kind, r.name, r.version, r.item_order, r.enabled, r.local_edits, i.active_revision, g.generation AS order_generation, i.incarnation, i.mutation_generation,
            EXISTS (SELECT 1 FROM CustomizationSiteOverrides AS site WHERE site.installation_id = i.id) AS restricted
        FROM CustomizationInstallations AS i JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
        JOIN CustomizationOrderGenerations AS g ON g.kind = r.kind
        WHERE instr(lower(r.name), lower(:query)) > 0
            AND (:kind < 0 OR r.kind = :kind)
            AND (:enabled < 0 OR r.enabled = :enabled)
            AND (:has_site_overrides < 0 OR restricted = :has_site_overrides)
        ORDER BY
            CASE WHEN :sort_order = 0 THEN r.item_order END ASC,
            CASE WHEN :sort_order = 1 THEN lower(r.name) END ASC,
            i.id ASC
        LIMIT :limit OFFSET :offset;
    )#"sv));
    auto items = TRY(m_database->try_collect_bound_statement<Summary>(statement, limit + 1, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("query"sv, owned_query));
        TRY(bind("kind"sv, kind.has_value() ? static_cast<i64>(*kind) : -1));
        TRY(bind("enabled"sv, enabled.has_value() ? (*enabled ? 1 : 0) : -1));
        TRY(bind("has_site_overrides"sv, has_site_overrides.has_value() ? (*has_site_overrides ? 1 : 0) : -1));
        TRY(bind("sort_order"sv, static_cast<i64>(sort_order)));
        TRY(bind("limit"sv, static_cast<i64>(limit + 1)));
        return bind("offset"sv, static_cast<i64>(offset));
    }, [](Database::ResultRow& row) -> ErrorOr<Summary> {
        auto kind = TRY(row.read_integer<i64>("kind"sv));
        if (kind < 0 || kind > 1) return invalid_input();
        return Summary { TRY(row.read_text("id"sv, MAX_ID_BYTES)), static_cast<Kind>(kind), TRY(row.read_text("name"sv, MAX_NAME_BYTES)), TRY(row.read_text("version"sv, MAX_VERSION_BYTES)), TRY(row.read_integer<i64>("item_order"sv)), TRY(row.read_bool("enabled"sv)), TRY(row.read_bool("local_edits"sv)), TRY(row.read_integer<u32>("active_revision"sv)), TRY(row.read_integer<i64>("order_generation"sv)), TRY(row.read_text("incarnation"sv, 64)), TRY(row.read_integer<i64>("mutation_generation"sv)), TRY(row.read_bool("restricted"sv)) };
    }));
    bool has_more = items.size() > limit;
    if (has_more)
        items.take_last();
    return SummarySearchPage { AK::move(items), has_more };
}

ErrorOr<Optional<RevisionedInstallation>> Store::revisioned_installation(StringView id, bool pending)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT r.revision, i.active_revision, i.incarnation, i.mutation_generation, r.kind, r.name, r.version, r.source, r.provenance_json, r.grants_json, r.dependencies_json, r.item_order, r.enabled, r.local_edits
        FROM CustomizationInstallations AS i JOIN CustomizationRevisions AS r ON r.id = i.id
        WHERE i.id = :id
            AND ((:pending = 1 AND r.staged = 1) OR (:pending = 0 AND r.staged = 0 AND r.revision = i.active_revision))
        ORDER BY r.revision DESC LIMIT 1;
    )#"sv));
    Optional<RevisionedInstallation> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("pending"sv, pending); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        auto kind = TRY(row.read_integer<i64>("kind"sv));
        if (kind < 0 || kind > 1) return invalid_input();
        auto provenance_json = TRY(row.read_text("provenance_json"sv, MAX_METADATA_BYTES));
        TRY(validate_provenance_json(provenance_json));
        auto revision = TRY(row.read_integer<u32>("revision"sv));
        auto active_revision = TRY(row.read_integer<u32>("active_revision"sv));
        Installation installation { id_string, static_cast<Kind>(kind), TRY(row.read_text("name"sv, MAX_NAME_BYTES)), TRY(row.read_text("version"sv, MAX_VERSION_BYTES)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)), move(provenance_json), TRY(parse_string_list(TRY(row.read_text("grants_json"sv, MAX_METADATA_BYTES)))), TRY(parse_string_list(TRY(row.read_text("dependencies_json"sv, MAX_METADATA_BYTES)))), TRY(row.read_integer<i64>("item_order"sv)), TRY(row.read_bool("enabled"sv)), TRY(row.read_bool("local_edits"sv)) };
        result = RevisionedInstallation { move(installation), revision, !pending && revision == active_revision, TRY(row.read_text("incarnation"sv, 64)), TRY(row.read_integer<i64>("mutation_generation"sv)) };
        return {}; }));
    return result;
}

ErrorOr<Optional<RevisionedInstallation>> Store::active_revisioned_installation(StringView id)
{
    return revisioned_installation(id, false);
}

ErrorOr<Optional<RevisionedInstallation>> Store::pending_installation(StringView id)
{
    return revisioned_installation(id, true);
}

ErrorOr<Optional<RevisionedInstallation>> Store::revisioned_installation(StringView id, u32 revision)
{
    if (!valid_id(id) || revision == 0)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT r.revision, i.active_revision, i.incarnation, i.mutation_generation, r.kind, r.name, r.version, r.source, r.provenance_json, r.grants_json, r.dependencies_json, r.item_order, r.enabled, r.local_edits
        FROM CustomizationInstallations AS i JOIN CustomizationRevisions AS r ON r.id = i.id
        WHERE i.id = :id AND r.revision = :revision AND r.staged = 0;
    )#"sv));
    Optional<RevisionedInstallation> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        return bind("revision"sv, revision);
    }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        auto kind = TRY(row.read_integer<i64>("kind"sv));
        if (kind < 0 || kind > 1)
            return invalid_input();
        auto provenance_json = TRY(row.read_text("provenance_json"sv, MAX_METADATA_BYTES));
        TRY(validate_provenance_json(provenance_json));
        auto row_revision = TRY(row.read_integer<u32>("revision"sv));
        auto active_revision = TRY(row.read_integer<u32>("active_revision"sv));
        Installation installation { id_string, static_cast<Kind>(kind), TRY(row.read_text("name"sv, MAX_NAME_BYTES)), TRY(row.read_text("version"sv, MAX_VERSION_BYTES)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)), move(provenance_json), TRY(parse_string_list(TRY(row.read_text("grants_json"sv, MAX_METADATA_BYTES)))), TRY(parse_string_list(TRY(row.read_text("dependencies_json"sv, MAX_METADATA_BYTES)))), TRY(row.read_integer<i64>("item_order"sv)), TRY(row.read_bool("enabled"sv)), TRY(row.read_bool("local_edits"sv)) };
        result = RevisionedInstallation { move(installation), row_revision, row_revision == active_revision, TRY(row.read_text("incarnation"sv, 64)), TRY(row.read_integer<i64>("mutation_generation"sv)) };
        return {};
    }));
    return result;
}

ErrorOr<Optional<RevisionedInstallation>> Store::previous_revisioned_installation(StringView id, u32 before_revision)
{
    if (!valid_id(id) || before_revision == 0)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto query = TRY(m_database->prepare_statement("SELECT MAX(revision) AS revision FROM CustomizationRevisions WHERE id = :id AND staged = 0 AND revision < :before_revision;"sv));
    auto previous = TRY(m_database->try_execute_bound_statement_one<Optional<u32>>(query, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        return bind("before_revision"sv, before_revision);
    }, [&](Database::ResultRow& row) -> ErrorOr<Optional<u32>> { return row.read_optional_integer<u32>("revision"sv); }));
    if (!previous.has_value())
        return Optional<RevisionedInstallation> {};
    return revisioned_installation(id, *previous);
}

ErrorOr<Optional<String>> Store::installation_incarnation(StringView id)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement("SELECT incarnation FROM CustomizationInstallations WHERE id = :id;"sv));
    Optional<String> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        auto incarnation = TRY(row.read_text("incarnation"sv, 64));
        if (incarnation.bytes().size() != 32)
            return Error::from_string_literal("Customization installation incarnation is invalid");
        result = move(incarnation);
        return {};
    }));
    return result;
}

ErrorOr<Optional<i64>> Store::mutation_generation(StringView id)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement("SELECT mutation_generation FROM CustomizationInstallations WHERE id = :id;"sv));
    Optional<i64> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        result = TRY(row.read_integer<i64>("mutation_generation"sv));
        return {};
    }));
    return result;
}

ErrorOr<Optional<Installation>> Store::active_installation(StringView id)
{
    auto revisioned = TRY(active_revisioned_installation(id));
    if (!revisioned.has_value())
        return Optional<Installation> {};
    return move(revisioned->installation);
}

ErrorOr<Optional<Installation>> Store::export_installation(StringView id)
{
    // Export is a structured snapshot. Callers choose their own serialization and destination.
    return active_installation(id);
}

ErrorOr<void> Store::set_value(StringView id, StringView key, StringView data)
{
    if (!valid_id(id) || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES || data.bytes().size() > MAX_VALUE_BYTES)
        return invalid_input();
    if (key == "usercss.variables"sv)
        return Error::from_string_literal("Style variable overrides must be written through the active-style transaction");
    auto id_string = TRY(String::from_utf8(id));
    auto key_string = TRY(String::from_utf8(key));
    auto data_string = TRY(String::from_utf8(data));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto exists = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id;"sv));
        auto found = TRY(m_database->try_execute_bound_statement_one<bool>(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow&) -> ErrorOr<bool> { return true; }));
        if (!found)
            return invalid_input();
        auto quota_stmt = TRY(m_database->prepare_statement(R"#(
            SELECT COUNT(*) AS count, COALESCE(SUM(length(CAST(data AS BLOB))), 0) AS total_bytes
            FROM CustomizationValues WHERE id = :id;
        )#"sv));
        struct Quota {
            u32 count;
            i64 total_bytes;
        };
        auto quota = TRY(m_database->try_execute_bound_statement_one<Quota>(quota_stmt, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<Quota> { return Quota { TRY(row.read_integer<u32>("count"sv)), TRY(row.read_integer<i64>("total_bytes"sv)) }; }));
        auto existing_stmt = TRY(m_database->prepare_statement("SELECT length(CAST(data AS BLOB)) AS data_bytes, revision FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
        Optional<i64> old_bytes;
        Optional<i64> old_revision;
        TRY(m_database->try_execute_bound_statement(existing_stmt, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("key"sv, key_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> { old_bytes = TRY(row.read_integer<i64>("data_bytes"sv)); old_revision = TRY(row.read_integer<i64>("revision"sv)); return {}; }));
        auto adjusted_bytes = quota.total_bytes - old_bytes.value_or(0) + static_cast<i64>(data_string.bytes().size());
        if (adjusted_bytes > static_cast<i64>(MAX_VALUE_BYTES_PER_INSTALLATION))
            return Error::from_string_literal("Customization value storage limit exceeded");
        if (old_revision.has_value() && *old_revision >= MAX_VALUE_REVISION)
            return Error::from_string_literal("Customization value revision limit reached");
        if (quota.count >= MAX_VALUES_PER_INSTALLATION && !old_bytes.has_value())
            return Error::from_string_literal("Customization value count limit exceeded");
        auto upsert = TRY(m_database->prepare_statement(R"#(
            INSERT INTO CustomizationValues (id, key, data, revision) VALUES (:id, :key, :data, 1)
            ON CONFLICT(id, key) DO UPDATE SET data = excluded.data, revision = CustomizationValues.revision + 1;
        )#"sv));
        return m_database->try_execute_bound_statement(upsert, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); TRY(bind("key"sv, key_string)); return bind("data"sv, data_string); });
    });
}

ErrorOr<Vector<String>> Store::apply_value_mutations(StringView id, ReadonlySpan<ValueMutation> mutations)
{
    if (!valid_id(id) || mutations.size() > maximum_value_mutation_count)
        return invalid_input();
    if (mutations.is_empty())
        return Vector<String> {};

    auto id_string = TRY(String::from_utf8(id));
    HashTable<String> keys;
    Vector<ValueMutation> owned_mutations;
    owned_mutations.ensure_capacity(mutations.size());
    for (auto const& mutation : mutations) {
        if (mutation.key.is_empty() || mutation.key.bytes().size() > MAX_VALUE_KEY_BYTES)
            return Error::from_string_literal("Customization value key is invalid or too large");
        if (keys.contains(mutation.key))
            return Error::from_string_literal("Customization value batch contains duplicate keys");
        keys.set(mutation.key);

        ValueMutation owned { .key = mutation.key, .data = {} };
        if (mutation.data.has_value()) {
            if (mutation.data->bytes().size() > MAX_VALUE_BYTES)
                return Error::from_string_literal("Customization value exceeds the per-key limit");
            if (JsonValue::from_string(*mutation.data).is_error())
                return Error::from_string_literal("Customization value is not valid serialized JSON");
            owned.data = *mutation.data;
        }
        owned_mutations.append(move(owned));
    }

    Vector<String> changed_keys;
    auto transaction_result = m_database->transaction([&]() -> ErrorOr<void> {
        auto exists = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id;"sv));
        auto found = TRY(m_database->try_execute_bound_statement_one<bool>(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow&) -> ErrorOr<bool> { return true; }));
        if (!found)
            return invalid_input();

        auto quota_statement = TRY(m_database->prepare_statement(R"#(
            SELECT COUNT(*) AS count, COALESCE(SUM(length(CAST(data AS BLOB))), 0) AS total_bytes
            FROM CustomizationValues WHERE id = :id;
        )#"sv));
        struct Quota {
            u32 count;
            i64 total_bytes;
        };
        auto quota = TRY(m_database->try_execute_bound_statement_one<Quota>(quota_statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<Quota> {
            return Quota { TRY(row.read_integer<u32>("count"sv)), TRY(row.read_integer<i64>("total_bytes"sv)) };
        }));
        size_t resulting_count = quota.count;
        size_t resulting_bytes = static_cast<size_t>(quota.total_bytes);

        struct ExistingValue {
            String data;
            i64 revision { 0 };
        };
        auto select_existing = TRY(m_database->prepare_statement("SELECT data, revision FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
        changed_keys.ensure_capacity(owned_mutations.size());
        HashTable<String> changed_key_set;
        changed_key_set.ensure_capacity(owned_mutations.size());

        for (auto const& mutation : owned_mutations) {
            Optional<ExistingValue> existing;
            TRY(m_database->try_execute_bound_statement(select_existing, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("id"sv, id_string));
                return bind("key"sv, mutation.key);
            }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                existing = ExistingValue {
                    .data = TRY(row.read_text("data"sv, MAX_VALUE_BYTES)),
                    .revision = TRY(row.read_integer<i64>("revision"sv)),
                };
                return {};
            }));

            if (mutation.data.has_value()) {
                if (existing.has_value() && existing->data == *mutation.data)
                    continue;
                if (existing.has_value() && existing->revision >= MAX_VALUE_REVISION)
                    return Error::from_string_literal("Customization value revision limit reached");
                if (existing.has_value())
                    resulting_bytes -= existing->data.bytes().size();
                else
                    ++resulting_count;
                resulting_bytes += mutation.data->bytes().size();
                changed_keys.append(mutation.key);
                changed_key_set.set(mutation.key);
            } else if (existing.has_value()) {
                --resulting_count;
                resulting_bytes -= existing->data.bytes().size();
                changed_keys.append(mutation.key);
                changed_key_set.set(mutation.key);
            }
        }

        if (resulting_count > MAX_VALUES_PER_INSTALLATION)
            return Error::from_string_literal("Customization value count limit exceeded");
        if (resulting_bytes > MAX_VALUE_BYTES_PER_INSTALLATION)
            return Error::from_string_literal("Customization value storage limit exceeded");

        auto upsert = TRY(m_database->prepare_statement(R"#(
            INSERT INTO CustomizationValues (id, key, data, revision) VALUES (:id, :key, :data, 1)
            ON CONFLICT(id, key) DO UPDATE SET data = excluded.data, revision = CustomizationValues.revision + 1;
        )#"sv));
        auto remove = TRY(m_database->prepare_statement("DELETE FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
        for (auto const& mutation : owned_mutations) {
            if (!changed_key_set.contains(mutation.key))
                continue;
            if (mutation.data.has_value()) {
                TRY(m_database->try_execute_bound_statement(upsert, [&](auto& bind) -> ErrorOr<void> {
                    TRY(bind("id"sv, id_string));
                    TRY(bind("key"sv, mutation.key));
                    return bind("data"sv, *mutation.data);
                }));
            } else {
                TRY(m_database->try_execute_bound_statement(remove, [&](auto& bind) -> ErrorOr<void> {
                    TRY(bind("id"sv, id_string));
                    return bind("key"sv, mutation.key);
                }));
            }
        }
        return {};
    });
    if (transaction_result.is_error())
        return transaction_result.release_error();
    return changed_keys;
}

ErrorOr<void> Store::set_value_for_active_style(StringView id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, StringView key, StringView data)
{
    if (!valid_id(id) || expected_installation_incarnation.bytes().size() != 32 || expected_active_revision == 0 || expected_mutation_generation <= 0 || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES || data.bytes().size() > MAX_VALUE_BYTES)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(expected_installation_incarnation));
    auto key_string = TRY(String::from_utf8(key));
    auto data_string = TRY(String::from_utf8(data));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto expected_style = TRY(m_database->prepare_statement(R"#(
            SELECT 1 AS found
            FROM CustomizationInstallations AS installations
            JOIN CustomizationRevisions AS revisions
              ON revisions.id = installations.id AND revisions.revision = installations.active_revision
            WHERE installations.id = :id
              AND installations.incarnation = :incarnation
              AND installations.active_revision = :revision
              AND installations.mutation_generation = :mutation_generation
              AND revisions.kind = :style_kind;
        )#"sv));
        auto matches = TRY(m_database->try_execute_bound_statement_one<bool>(expected_style, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            TRY(bind("incarnation"sv, incarnation_string));
            TRY(bind("revision"sv, static_cast<i64>(expected_active_revision)));
            TRY(bind("mutation_generation"sv, expected_mutation_generation));
            return bind("style_kind"sv, static_cast<i64>(Kind::Style));
        }, [](Database::ResultRow&) -> ErrorOr<bool> { return true; }));
        if (!matches)
            return Error::from_string_literal("Style variable save requires the expected active style incarnation, revision, and mutation generation");

        if (key_string == "usercss.variables"sv) {
            auto source_query = TRY(m_database->prepare_statement("SELECT source FROM CustomizationRevisions WHERE id = :id AND revision = :revision AND staged = 0;"sv));
            auto source = TRY(m_database->try_execute_bound_statement_one<String>(source_query, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("id"sv, id_string));
                return bind("revision"sv, expected_active_revision);
            }, [](Database::ResultRow& row) -> ErrorOr<String> { return row.read_text("source"sv, MAX_SOURCE_BYTES); }));
            auto metadata = Web::Customization::parse_usercss_metadata(source);
            if (metadata.is_valid() && metadata.metadata.has_value()
                && (metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Less || metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Stylus))
                return Error::from_string_literal("Compiled style variable changes require a compiled output transaction");
            if (metadata.is_valid() && metadata.metadata.has_value()
                && metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Uso)
                TRY(validate_style_variable_record_for_source(source, data_string));
        }

        auto quota_stmt = TRY(m_database->prepare_statement(R"#(
            SELECT COUNT(*) AS count, COALESCE(SUM(length(CAST(data AS BLOB))), 0) AS total_bytes
            FROM CustomizationValues WHERE id = :id;
        )#"sv));
        struct Quota {
            u32 count;
            i64 total_bytes;
        };
        auto quota = TRY(m_database->try_execute_bound_statement_one<Quota>(quota_stmt, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<Quota> {
            return Quota { TRY(row.read_integer<u32>("count"sv)), TRY(row.read_integer<i64>("total_bytes"sv)) };
        }));
        auto existing_stmt = TRY(m_database->prepare_statement("SELECT length(CAST(data AS BLOB)) AS data_bytes, revision FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
        Optional<i64> old_bytes;
        Optional<i64> old_revision;
        TRY(m_database->try_execute_bound_statement(existing_stmt, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("key"sv, key_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            old_bytes = TRY(row.read_integer<i64>("data_bytes"sv));
            old_revision = TRY(row.read_integer<i64>("revision"sv));
            return {};
        }));
        auto adjusted_bytes = quota.total_bytes - old_bytes.value_or(0) + static_cast<i64>(data_string.bytes().size());
        if (adjusted_bytes > static_cast<i64>(MAX_VALUE_BYTES_PER_INSTALLATION))
            return Error::from_string_literal("Customization value storage limit exceeded");
        if (old_revision.has_value() && *old_revision >= MAX_VALUE_REVISION)
            return Error::from_string_literal("Customization value revision limit reached");
        if (quota.count >= MAX_VALUES_PER_INSTALLATION && !old_bytes.has_value())
            return Error::from_string_literal("Customization value count limit exceeded");
        auto upsert = TRY(m_database->prepare_statement(R"#(
            INSERT INTO CustomizationValues (id, key, data, revision) VALUES (:id, :key, :data, 1)
            ON CONFLICT(id, key) DO UPDATE SET data = excluded.data, revision = CustomizationValues.revision + 1;
        )#"sv));
        return m_database->try_execute_bound_statement(upsert, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            TRY(bind("key"sv, key_string));
            return bind("data"sv, data_string);
        });
    });
}

ErrorOr<Optional<Value>> Store::get_value(StringView id, StringView key)
{
    if (!valid_id(id) || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto key_string = TRY(String::from_utf8(key));
    auto statement = TRY(m_database->prepare_statement("SELECT data, revision FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
    Optional<Value> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("key"sv, key_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        result = Value { key_string, TRY(row.read_text("data"sv, MAX_VALUE_BYTES)), TRY(row.read_integer<u64>("revision"sv)) };
        return {}; }));
    return result;
}

ErrorOr<Optional<String>> Store::compiled_style_css(StringView id, StringView incarnation, u32 revision, StringView compiler_identity, StringView source_digest, StringView resolved_variables_digest)
{
    if (!valid_id(id) || incarnation.bytes().size() != 32 || revision == 0 || compiler_identity.is_empty() || compiler_identity.bytes().size() > MAX_COMPILER_IDENTITY_BYTES || source_digest.bytes().size() != 64 || resolved_variables_digest.bytes().size() != 64)
        return invalid_input();
    // A well-formed but unsupported compiler identity cannot match a usable artifact.
    // Treat it as a cache miss; writes remain pinned to the exact supported identity.
    if (!is_supported_compiler_identity(compiler_identity))
        return Optional<String> {};
    auto id_string = TRY(String::from_utf8(id));
    auto incarnation_string = TRY(String::from_utf8(incarnation));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT revision, compiler_identity, source_digest, variables_digest, css
        FROM CustomizationCompiledStyleArtifacts WHERE id = :id AND incarnation = :incarnation;
    )#"sv));
    Optional<String> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        return bind("incarnation"sv, incarnation_string);
    }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        auto stored_revision = TRY(row.read_integer<u32>("revision"sv));
        auto stored_identity = TRY(row.read_text("compiler_identity"sv, MAX_COMPILER_IDENTITY_BYTES));
        auto stored_source_digest = TRY(row.read_text("source_digest"sv, 64));
        auto stored_variable_digest = TRY(row.read_text("variables_digest"sv, 64));
        if (stored_revision != revision || stored_identity != compiler_identity || stored_source_digest != source_digest || stored_variable_digest != resolved_variables_digest)
            return {};
        auto css = TRY(row.read_text("css"sv, MAX_COMPILED_STYLE_BYTES));
        result = move(css);
        return {};
    }));
    return result;
}

ErrorOr<ValueKeyPage> Store::list_value_keys(StringView id, size_t offset, size_t limit)
{
    if (!valid_id(id) || limit == 0 || limit > maximum_value_page_size || offset > MAX_VALUES_PER_INSTALLATION)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT key FROM CustomizationValues
        WHERE id = :id ORDER BY key LIMIT :limit OFFSET :offset;
    )#"sv));
    auto page = TRY(m_database->try_collect_bound_statement<String>(statement, limit + 1, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        TRY(bind("limit"sv, static_cast<i64>(limit + 1)));
        return bind("offset"sv, static_cast<i64>(offset));
    }, [](Database::ResultRow& row) -> ErrorOr<String> {
        return row.read_text("key"sv, MAX_VALUE_KEY_BYTES);
    }));
    ValueKeyPage result;
    result.has_more = page.size() > limit;
    if (result.has_more)
        page.take_last();
    result.keys = move(page);
    return result;
}

ErrorOr<void> Store::remove_value(StringView id, StringView key)
{
    if (!valid_id(id) || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto key_string = TRY(String::from_utf8(key));
    auto statement = TRY(m_database->prepare_statement("DELETE FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
    return m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        return bind("key"sv, key_string);
    });
}

ErrorOr<void> Store::remove_value_for_active_script(StringView id, u32 expected_active_revision, StringView key)
{
    if (!valid_id(id) || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto key_string = TRY(String::from_utf8(key));
    return m_database->transaction([&]() -> ErrorOr<void> {
        // Database::transaction begins with BEGIN IMMEDIATE. The revision/type check and
        // DELETE therefore serialize against promotion on every connection to this Store.
        auto active_script = TRY(m_database->prepare_statement(R"#(
            SELECT 1 AS found
            FROM CustomizationInstallations AS installations
            JOIN CustomizationRevisions AS revisions
              ON revisions.id = installations.id AND revisions.revision = installations.active_revision
            WHERE installations.id = :id
              AND installations.active_revision = :revision
              AND revisions.kind = :script_kind;
        )#"sv));
        auto matches = TRY(m_database->try_execute_bound_statement_one<bool>(active_script, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            TRY(bind("revision"sv, static_cast<i64>(expected_active_revision)));
            return bind("script_kind"sv, static_cast<i64>(Kind::Script));
        }, [](Database::ResultRow&) -> ErrorOr<bool> { return true; }));
        if (!matches)
            return Error::from_string_literal("Stored-value deletion requires the expected active userscript revision");

        auto statement = TRY(m_database->prepare_statement("DELETE FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
        TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, id_string));
            return bind("key"sv, key_string);
        }));
        return {};
    });
}

ErrorOr<Vector<Value>> Store::values_for_snapshot(StringView id, size_t maximum_total_bytes)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement("SELECT key, data, revision FROM CustomizationValues WHERE id = :id ORDER BY key;"sv));
    Vector<Value> values;
    size_t total_bytes = 0;
    bool exceeded = false;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        if (exceeded)
            return {};
        auto value = Value { TRY(row.read_text("key"sv, MAX_VALUE_KEY_BYTES)), TRY(row.read_text("data"sv, MAX_VALUE_BYTES)), TRY(row.read_integer<u64>("revision"sv)) };
        total_bytes += value.key.bytes().size() + value.data.bytes().size();
        if (total_bytes > maximum_total_bytes) {
            exceeded = true;
            return {};
        }
        values.append(move(value));
        return {}; }));
    if (exceeded)
        return Error::from_string_literal("Customization values exceed the document snapshot budget");
    return values;
}

static bool valid_dependency_url(StringView url)
{
    return !url.is_empty() && url.bytes().size() <= MAX_DEPENDENCY_URL_BYTES && (url.starts_with("http://"sv) || url.starts_with("https://"sv));
}

ErrorOr<void> Store::set_cached_dependency(StringView url, StringView content_type, ReadonlyBytes body)
{
    if (!valid_dependency_url(url) || content_type.bytes().size() > MAX_DEPENDENCY_CONTENT_TYPE_BYTES || body.size() > MAX_DEPENDENCY_BODY_BYTES)
        return invalid_input();
    auto url_string = TRY(String::from_utf8(url));
    auto content_type_string = TRY(String::from_utf8(content_type));
    auto encoded = TRY(encode_base64(body));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto count_statement = TRY(m_database->prepare_statement("SELECT COUNT(*) AS count FROM CustomizationDependencyCache WHERE url != :url;"sv));
        auto count = TRY(m_database->try_execute_bound_statement_one<u32>(count_statement, [&](auto& bind) -> ErrorOr<void> { return bind("url"sv, url_string); }, [](Database::ResultRow& row) { return row.read_integer<u32>("count"sv); }));
        if (count >= MAX_CACHED_DEPENDENCIES) {
            auto evict = TRY(m_database->prepare_statement("DELETE FROM CustomizationDependencyCache WHERE url IN (SELECT url FROM CustomizationDependencyCache ORDER BY fetched_at LIMIT 1);"sv));
            TRY(m_database->try_execute_bound_statement(evict, [](auto&) -> ErrorOr<void> { return {}; }));
        }
        auto statement = TRY(m_database->prepare_statement(R"#(
            INSERT INTO CustomizationDependencyCache (url, content_type, body_base64, fetched_at)
            VALUES (:url, :content_type, :body, :fetched_at)
            ON CONFLICT(url) DO UPDATE SET content_type = excluded.content_type, body_base64 = excluded.body_base64, fetched_at = excluded.fetched_at;
        )#"sv));
        return m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("url"sv, url_string));
            TRY(bind("content_type"sv, content_type_string));
            TRY(bind("body"sv, encoded));
            return bind("fetched_at"sv, UnixDateTime::now().milliseconds_since_epoch());
        });
    });
}

ErrorOr<Optional<CachedDependency>> Store::cached_dependency(StringView url)
{
    if (!valid_dependency_url(url))
        return invalid_input();
    auto url_string = TRY(String::from_utf8(url));
    auto statement = TRY(m_database->prepare_statement("SELECT content_type, body_base64 FROM CustomizationDependencyCache WHERE url = :url;"sv));
    Optional<CachedDependency> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("url"sv, url_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        result = CachedDependency {
            .url = url_string,
            .content_type = TRY(row.read_text("content_type"sv, MAX_DEPENDENCY_CONTENT_TYPE_BYTES)),
            .body_base64 = TRY(row.read_text("body_base64"sv, MAX_DEPENDENCY_BODY_BYTES * 4 / 3 + 16)),
        };
        return {}; }));
    return result;
}

ErrorOr<Optional<size_t>> Store::cached_dependency_body_base64_size(StringView url)
{
    if (!valid_dependency_url(url))
        return invalid_input();
    auto url_string = TRY(String::from_utf8(url));
    auto statement = TRY(m_database->prepare_statement("SELECT length(CAST(body_base64 AS BLOB)) AS body_bytes FROM CustomizationDependencyCache WHERE url = :url;"sv));
    Optional<size_t> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("url"sv, url_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        auto size = TRY(row.read_integer<u64>("body_bytes"sv));
        if (size > MAX_DEPENDENCY_BODY_BYTES * 4 / 3 + 16)
            return invalid_input();
        result = static_cast<size_t>(size);
        return {};
    }));
    return result;
}

ErrorOr<CachedDependencySnapshot> Store::cached_dependencies_for_snapshot(ReadonlySpan<String> urls, Function<ErrorOr<bool>(ReadonlySpan<size_t>)> preflight)
{
    constexpr size_t maximum_snapshot_dependencies = 256;
    if (urls.size() > maximum_snapshot_dependencies || !preflight)
        return invalid_input();

    CachedDependencySnapshot result;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        Vector<size_t> body_sizes;
        body_sizes.ensure_capacity(urls.size());
        for (auto const& url : urls) {
            auto size = TRY(cached_dependency_body_base64_size(url));
            if (!size.has_value()) {
                result.status = CachedDependencySnapshotStatus::Missing;
                return {};
            }
            body_sizes.append(*size);
        }

        if (!TRY(preflight(body_sizes))) {
            result.status = CachedDependencySnapshotStatus::PreflightRejected;
            return {};
        }

        result.dependencies.ensure_capacity(urls.size());
        for (size_t index = 0; index < urls.size(); ++index) {
            auto dependency = TRY(cached_dependency(urls[index]));
            if (!dependency.has_value() || dependency->body_base64.bytes().size() != body_sizes[index])
                return Error::from_string_literal("Cached dependency changed during snapshot read");
            result.dependencies.append(dependency.release_value());
        }
        result.status = CachedDependencySnapshotStatus::Ready;
        return {};
    }));
    return result;
}

ErrorOr<void> Store::stage_import(Vector<Installation> const& installations)
{
    if (installations.is_empty() || installations.size() > MAX_INSTALLATIONS)
        return invalid_input();
    HashTable<String> ids;
    for (auto const& installation : installations) {
        TRY(validate(installation));
        if (ids.contains(installation.id))
            return Error::from_string_literal("Duplicate customization installation ID");
        ids.set(installation.id);
    }
    return m_database->transaction([&]() -> ErrorOr<void> {
        for (auto const& installation : installations) {
            TRY(validate(installation));
            (void)TRY(stage_install_in_transaction(*m_database, installation));
        }
        return {};
    });
}

}
