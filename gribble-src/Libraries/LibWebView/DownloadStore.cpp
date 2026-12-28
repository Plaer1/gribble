/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Base64.h>
#include <AK/ByteString.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/NumericLimits.h>
#include <LibDatabase/Database.h>
#include <LibURL/Parser.h>
#include <LibWebView/DownloadStore.h>
#include <LibWebView/Utilities.h>

namespace WebView {

static constexpr u32 DOWNLOAD_SCHEMA_BASELINE_VERSION = 1u;
static constexpr u32 DOWNLOAD_SCHEMA_RESTARTABILITY_VERSION = 2u;
static constexpr u32 DOWNLOAD_SCHEMA_REPLACEMENT_VERSION = 3u;
static constexpr u32 DOWNLOAD_SCHEMA_CONTEXTS_VERSION = 4u;
static constexpr u32 DOWNLOAD_SCHEMA_CONTEXT_RECONCILIATION_VERSION = 5u;
static constexpr u32 DOWNLOAD_SCHEMA_FINISHED_HISTORY_VERSION = 6u;
static constexpr size_t maximum_request_context_headers = 256;
static constexpr size_t maximum_request_context_raw_bytes = 64 * 1024;
static constexpr size_t maximum_request_context_json_bytes = 128 * 1024;
static constexpr size_t maximum_request_referrer_bytes = 4096;

static bool is_valid_request_referrer(URL::URL const& url)
{
    return (url.scheme() == "http"sv || url.scheme() == "https"sv)
        && url.host().has_value()
        && url.username().is_empty()
        && url.password().is_empty()
        && url.serialize().bytes().size() <= maximum_request_referrer_bytes;
}

static bool is_allowed_request_context_header(StringView name)
{
    static constexpr auto allowed_headers = to_array<StringView>({
        "Accept"sv,
        "Accept-Language"sv,
        "User-Agent"sv,
        "Upgrade-Insecure-Requests"sv,
        "Sec-Fetch-Dest"sv,
        "Sec-Fetch-Mode"sv,
        "Sec-Fetch-Site"sv,
        "Sec-Fetch-User"sv,
        "Pragma"sv,
        "Cache-Control"sv,
        "Sec-GPC"sv,
        "Sec-CH-UA"sv,
        "Sec-CH-UA-Mobile"sv,
        "Sec-CH-UA-Platform"sv,
    });
    return any_of(allowed_headers, [&](auto allowed) { return name.equals_ignoring_ascii_case(allowed); });
}

static ErrorOr<void> validate_download_request_context(ManagedDownloadRequestContext const& context)
{
    if (context.include_credentials != HTTP::Cookie::IncludeCredentials::Yes
        && context.include_credentials != HTTP::Cookie::IncludeCredentials::No)
        return Error::from_string_literal("Invalid download request credential mode");
    if (context.headers.size() > maximum_request_context_headers)
        return Error::from_string_literal("Download request context has too many headers");
    if (context.maximum_retries > 10 || context.retry_delay_ms > 60'000)
        return Error::from_string_literal("Download retry settings are outside their supported bounds");
    if (context.referrer.has_value() && !is_valid_request_referrer(*context.referrer))
        return Error::from_string_literal("Download request context contains an invalid referrer URL");

    size_t raw_bytes = 0;
    size_t user_agent_count = 0;
    Vector<StringView> seen_names;
    seen_names.ensure_capacity(context.headers.size());
    for (auto const& header : context.headers) {
        if (!HTTP::is_header_name(header.name) || !HTTP::is_header_value(header.value))
            return Error::from_string_literal("Download request context contains an invalid HTTP header");
        if (!is_allowed_request_context_header(header.name))
            return Error::from_string_literal("Download request context contains a disallowed HTTP header");
        if (header.name.equals_ignoring_ascii_case("User-Agent"sv))
            ++user_agent_count;
        if (any_of(seen_names, [&](auto name) { return name.equals_ignoring_ascii_case(header.name); }))
            return Error::from_string_literal("Download request context contains duplicate header names");
        seen_names.append(header.name);

        if (header.name.length() > maximum_request_context_raw_bytes - raw_bytes)
            return Error::from_string_literal("Download request context exceeds the byte limit");
        raw_bytes += header.name.length();
        if (header.value.length() > maximum_request_context_raw_bytes - raw_bytes)
            return Error::from_string_literal("Download request context exceeds the byte limit");
        raw_bytes += header.value.length();
    }
    if (user_agent_count != 1)
        return Error::from_string_literal("Download request context must contain exactly one User-Agent header");
    return {};
}

ErrorOr<String> serialize_download_request_context(ManagedDownloadRequestContext const& context)
{
    TRY(validate_download_request_context(context));

    JsonArray headers;
    for (auto const& header : context.headers) {
        JsonObject serialized_header;
        serialized_header.set("name"sv, TRY(String::from_utf8(header.name.view())));
        serialized_header.set("valueBase64"sv, TRY(encode_base64(header.value.bytes())));
        headers.must_append(move(serialized_header));
    }

    JsonObject serialized;
    serialized.set("version"sv, context.network_context.has_value() ? 4 : 3);
    if (auto const& network = context.network_context; network.has_value()) {
        JsonObject saved;
        saved.set("page"sv, network->is_started_by_page);
        saved.set("sameSite"sv, network->same_site_context.status == HTTP::Cookie::SameSiteStatus::SameSite);
        saved.set("top"sv, network->same_site_context.is_top_level_navigation);
        saved.set("safe"sv, network->same_site_context.is_safe_method);
        saved.set("originalSameSite"sv, network->original_same_site_status == HTTP::Cookie::SameSiteStatus::SameSite);
        saved.set("fixed"sv, network->has_fixed_same_site_status);
        saved.set("subframe"sv, network->is_subframe_document);
        saved.set("crossSiteAncestor"sv, network->has_cross_site_ancestor);
        saved.set("topSite"sv, network->top_level_site.has_value() ? network->top_level_site->to_utf8() : String {});
        saved.set("frameSite"sv, network->frame_site.has_value() ? network->frame_site->to_utf8() : String {});
        saved.set("parentSite"sv, network->parent_site.has_value() ? network->parent_site->to_utf8() : String {});
        serialized.set("network"sv, move(saved));
    }
    serialized.set("includeCredentials"sv, context.include_credentials == HTTP::Cookie::IncludeCredentials::Yes ? "include"sv : "omit"sv);
    serialized.set("headers"sv, move(headers));
    serialized.set("maximumRetries"sv, context.maximum_retries);
    serialized.set("retryDelayMs"sv, context.retry_delay_ms);
    serialized.set("referrer"sv, context.referrer.has_value() ? context.referrer->serialize() : ""_string);
    auto result = serialized.serialized();
    if (result.bytes().size() > maximum_request_context_json_bytes)
        return Error::from_string_literal("Serialized download request context exceeds the byte limit");
    return result;
}

ErrorOr<ManagedDownloadRequestContext> parse_download_request_context(StringView serialized)
{
    if (serialized.bytes().size() > maximum_request_context_json_bytes)
        return Error::from_string_literal("Serialized download request context exceeds the byte limit");
    auto json = JsonValue::from_string(serialized);
    if (json.is_error() || !json.value().is_object())
        return Error::from_string_literal("Invalid serialized download request context");

    auto const& object = json.value().as_object();
    auto version = object.get_integer<u32>("version"sv);
    if (!version.has_value() || *version < 1u || *version > 4u || object.size() != (*version == 1u ? 3uz : *version + 3uz))
        return Error::from_string_literal("Unsupported serialized download request context");
    auto credential_mode = object.get_string("includeCredentials"sv);
    auto serialized_headers = object.get_array("headers"sv);
    if (!credential_mode.has_value() || !serialized_headers.has_value() || serialized_headers->size() > maximum_request_context_headers)
        return Error::from_string_literal("Invalid serialized download request context fields");

    Optional<HTTP::Cookie::IncludeCredentials> include_credentials;
    if (*credential_mode == "include"sv)
        include_credentials = HTTP::Cookie::IncludeCredentials::Yes;
    else if (*credential_mode == "omit"sv)
        include_credentials = HTTP::Cookie::IncludeCredentials::No;
    if (!include_credentials.has_value())
        return Error::from_string_literal("Invalid serialized download credential mode");

    ManagedDownloadRequestContext context;
    context.include_credentials = *include_credentials;
    if (*version >= 2u) {
        auto maximum_retries = object.get_integer<u8>("maximumRetries"sv);
        auto retry_delay_ms = object.get_integer<u32>("retryDelayMs"sv);
        if (!maximum_retries.has_value() || !retry_delay_ms.has_value())
            return Error::from_string_literal("Invalid serialized download retry policy");
        context.maximum_retries = *maximum_retries;
        context.retry_delay_ms = *retry_delay_ms;
    }
    if (*version == 4u) {
        auto saved = object.get_object("network"sv);
        if (!saved.has_value() || saved->size() != 11)
            return Error::from_string_literal("Invalid download network context");
        auto flag = [&](StringView name) -> ErrorOr<bool> {
            auto value = saved->get_bool(name);
            if (!value.has_value())
                return Error::from_string_literal("Invalid download context flag");
            return *value;
        };
        auto site = [&](StringView name) -> ErrorOr<Optional<Utf16String>> {
            auto text = saved->get_string(name);
            if (!text.has_value())
                return Error::from_string_literal("Invalid download context site");
            if (text->is_empty())
                return Optional<Utf16String> {};
            auto url = URL::Parser::basic_parse(*text);
            if (!url.has_value() || url->includes_credentials())
                return Error::from_string_literal("Invalid download site URL");
            return Optional<Utf16String> { Utf16String::from_utf8(*text) };
        };
        using Status = HTTP::Cookie::SameSiteStatus;
        context.network_context = DownloadRequestContext::Saved {
            .is_started_by_page = TRY(flag("page"sv)),
            .same_site_context = {
                .status = TRY(flag("sameSite"sv)) ? Status::SameSite : Status::CrossSite,
                .is_top_level_navigation = TRY(flag("top"sv)),
                .is_safe_method = TRY(flag("safe"sv)),
            },
            .original_same_site_status = TRY(flag("originalSameSite"sv)) ? Status::SameSite : Status::CrossSite,
            .has_fixed_same_site_status = TRY(flag("fixed"sv)),
            .top_level_site = TRY(site("topSite"sv)),
            .frame_site = TRY(site("frameSite"sv)),
            .is_subframe_document = TRY(flag("subframe"sv)),
            .parent_site = TRY(site("parentSite"sv)),
            .has_cross_site_ancestor = TRY(flag("crossSiteAncestor"sv)),
        };
    }
    if (*version >= 3u) {
        auto referrer_text = object.get_string("referrer"sv);
        if (!referrer_text.has_value() || referrer_text->bytes().size() > maximum_request_referrer_bytes)
            return Error::from_string_literal("Invalid serialized download referrer");
        if (!referrer_text->is_empty()) {
            auto referrer = URL::Parser::basic_parse(*referrer_text);
            if (!referrer.has_value() || !is_valid_request_referrer(*referrer))
                return Error::from_string_literal("Invalid serialized download referrer");
            context.referrer = referrer.release_value();
        }
    }
    context.headers.ensure_capacity(serialized_headers->size());
    for (auto const& value : serialized_headers->values()) {
        if (!value.is_object() || value.as_object().size() != 2)
            return Error::from_string_literal("Invalid serialized download request header");
        auto name = value.as_object().get_string("name"sv);
        auto encoded_value = value.as_object().get_string("valueBase64"sv);
        if (!name.has_value() || !encoded_value.has_value() || encoded_value->bytes().size() > maximum_request_context_raw_bytes * 4 / 3 + 8)
            return Error::from_string_literal("Invalid serialized download request header");
        auto decoded_value = decode_base64(*encoded_value, AK::LastChunkHandling::Strict);
        if (decoded_value.is_error())
            return Error::from_string_literal("Invalid base64 download request header value");
        HTTP::Header header {
            .name = name->to_byte_string(),
            .value = ByteString::copy(decoded_value.value().bytes()),
        };
        context.headers.append(move(header));
    }

    TRY(validate_download_request_context(context));
    return context;
}

static ErrorOr<bool> download_column_exists(Database::Database& database, StringView column_name)
{
    bool exists = false;
    auto statement = TRY(database.prepare_statement("SELECT 1 FROM pragma_table_info('Downloads') WHERE name = ?;"sv));
    TRY(database.try_execute_statement(statement, [&](auto) -> ErrorOr<void> {
        exists = true;
        return {}; }, TRY(String::from_utf8(column_name))));
    return exists;
}

static ErrorOr<void> ensure_download_column(Database::Database& database, StringView column_name, StringView declaration)
{
    if (TRY(download_column_exists(database, column_name)))
        return {};
    return database.execute_raw(ByteString::formatted("ALTER TABLE Downloads ADD COLUMN {} {};", column_name, declaration));
}

static String serialize_segments(Vector<DownloadSegmentRecord> const& segments)
{
    JsonArray serialized;

    for (auto const& segment : segments) {
        JsonObject serialized_segment;
        serialized_segment.set("start"sv, segment.start_offset);
        serialized_segment.set("end"sv, segment.end_offset);
        serialized_segment.set("next"sv, segment.next_offset);

        serialized.must_append(move(serialized_segment));
    }

    return serialized.serialized();
}

static Optional<Vector<DownloadSegmentRecord>> deserialize_segments(StringView serialized)
{
    auto json = JsonValue::from_string(serialized);
    if (json.is_error() || !json.value().is_array())
        return {};

    Vector<DownloadSegmentRecord> segments;

    u64 expected_start = 0;

    for (auto const& value : json.value().as_array().values()) {
        if (!value.is_object())
            return {};

        auto const& object = value.as_object();
        auto start_offset = object.get_integer<u64>("start"sv);
        auto end_offset = object.get_integer<u64>("end"sv);
        auto next_offset = object.get_integer<u64>("next"sv);

        if (!start_offset.has_value() || !end_offset.has_value() || !next_offset.has_value())
            return {};

        if (*start_offset != expected_start || *end_offset < *start_offset)
            return {};
        if (*next_offset < *start_offset || *next_offset > *end_offset + 1)
            return {};

        expected_start = *end_offset + 1;
        segments.append({ *start_offset, *end_offset, *next_offset });
    }

    if (segments.is_empty())
        return {};

    return segments;
}

ErrorOr<Database::MigrationOutcome> DownloadStore::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = DOWNLOAD_SCHEMA_BASELINE_VERSION,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS Downloads (
                    id INTEGER PRIMARY KEY,
                    url TEXT NOT NULL,
                    display_url TEXT NOT NULL,
                    destination TEXT NOT NULL,
                    temporary_destination TEXT NOT NULL,
                    total_size INTEGER NOT NULL,
                    etag TEXT NOT NULL,
                    last_modified TEXT NOT NULL,
                    segments TEXT NOT NULL,
                    created_time INTEGER NOT NULL,
                    updated_time INTEGER NOT NULL
                );
            )#"sv,
        },
        {
            .version = DOWNLOAD_SCHEMA_RESTARTABILITY_VERSION,
            .sql = R"#(
                ALTER TABLE Downloads ADD COLUMN can_restart_from_zero INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = DOWNLOAD_SCHEMA_REPLACEMENT_VERSION,
            .sql = R"#(
                ALTER TABLE Downloads ADD COLUMN may_replace_destination INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = DOWNLOAD_SCHEMA_CONTEXTS_VERSION,
            .sql = R"#(
                ALTER TABLE Downloads ADD COLUMN request_context TEXT;
                ALTER TABLE Downloads ADD COLUMN same_site INTEGER NOT NULL DEFAULT 1;
                ALTER TABLE Downloads ADD COLUMN top_level_navigation INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE Downloads ADD COLUMN safe_method INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            // Version 4 was independently used for request_context and SameSiteContext.
            // Reconcile either already-migrated schema without dropping persisted download state.
            .version = DOWNLOAD_SCHEMA_CONTEXT_RECONCILIATION_VERSION,
            .backfill = [](Database::Database& database) -> ErrorOr<void> {
                TRY(ensure_download_column(database, "request_context"sv, "TEXT"sv));
                TRY(ensure_download_column(database, "same_site"sv, "INTEGER NOT NULL DEFAULT 1"sv));
                TRY(ensure_download_column(database, "top_level_navigation"sv, "INTEGER NOT NULL DEFAULT 0"sv));
                TRY(ensure_download_column(database, "safe_method"sv, "INTEGER NOT NULL DEFAULT 0"sv));
                return {};
            },
        },
        {
            .version = DOWNLOAD_SCHEMA_FINISHED_HISTORY_VERSION,
            .sql = R"#(
                CREATE TABLE FinishedDownloads (
                    id INTEGER PRIMARY KEY CHECK (id >= 0),
                    url TEXT NOT NULL, destination TEXT NOT NULL,
                    status TEXT NOT NULL CHECK (status IN ('completed', 'failed', 'canceled')),
                    downloaded_size INTEGER NOT NULL CHECK (downloaded_size >= 0),
                    total_size INTEGER CHECK (total_size >= 0), error TEXT, created_time INTEGER NOT NULL
                );
                CREATE TRIGGER finish_native_download AFTER INSERT ON FinishedDownloads BEGIN
                    DELETE FROM Downloads WHERE id = NEW.id;
                    DELETE FROM FinishedDownloads WHERE id IN (
                        SELECT id FROM FinishedDownloads ORDER BY id DESC LIMIT -1 OFFSET 33
                    );
                END;
            )#"sv,
        },
    });

    return database.migrate("Downloads"sv, migrations, mode);
}

ErrorOr<NonnullOwnPtr<DownloadStore>> DownloadStore::create(Database::Database& database)
{
    Statements statements {};

    statements.upsert_download = TRY(database.prepare_statement(R"#(
        INSERT INTO Downloads (
            id,
            url,
            display_url,
            destination,
            temporary_destination,
            total_size,
            etag,
            last_modified,
            segments,
            can_restart_from_zero,
            may_replace_destination,
            request_context,
            same_site,
            top_level_navigation,
            safe_method,
            created_time,
            updated_time
        )
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            url = excluded.url,
            display_url = excluded.display_url,
            destination = excluded.destination,
            temporary_destination = excluded.temporary_destination,
            total_size = excluded.total_size,
            etag = excluded.etag,
            last_modified = excluded.last_modified,
            segments = excluded.segments,
            can_restart_from_zero = excluded.can_restart_from_zero,
            may_replace_destination = excluded.may_replace_destination,
            request_context = excluded.request_context,
            same_site = excluded.same_site,
            top_level_navigation = excluded.top_level_navigation,
            safe_method = excluded.safe_method,
            updated_time = excluded.updated_time;
    )#"sv));

    statements.delete_download = TRY(database.prepare_statement(R"#(
        DELETE FROM Downloads
        WHERE id = ?;
    )#"sv));

    statements.save_finished = TRY(database.prepare_statement("INSERT OR REPLACE INTO FinishedDownloads (id, url, destination, status, downloaded_size, total_size, error, created_time) VALUES (?, ?, ?, ?, ?, ?, ?, ?);"sv));
    statements.delete_finished = TRY(database.prepare_statement("DELETE FROM FinishedDownloads WHERE id = ?;"sv));
    statements.list_finished = TRY(database.prepare_statement(R"#(
        SELECT id, url, destination, status, downloaded_size, COALESCE(total_size, -1), COALESCE(error, ''), created_time
        FROM (SELECT * FROM FinishedDownloads ORDER BY id DESC LIMIT 33) ORDER BY id;
    )#"sv));
    statements.list_downloads = TRY(database.prepare_statement(R"#(
        SELECT id, url, display_url, destination, temporary_destination, total_size, etag, last_modified, segments, can_restart_from_zero, created_time, may_replace_destination,
            CASE WHEN request_context IS NULL THEN 0 ELSE 1 END AS has_request_context,
            CASE WHEN request_context IS NOT NULL AND typeof(request_context) = 'text' AND length(CAST(request_context AS BLOB)) <= 131072 THEN request_context ELSE NULL END AS bounded_request_context,
            CASE WHEN request_context IS NULL OR (typeof(request_context) = 'text' AND length(CAST(request_context AS BLOB)) <= 131072) THEN 1 ELSE 0 END AS request_context_is_bounded_text,
            same_site,
            top_level_navigation,
            safe_method,
            CASE WHEN typeof(same_site) = 'integer' AND same_site IN (0, 1)
                AND typeof(top_level_navigation) = 'integer' AND top_level_navigation IN (0, 1)
                AND typeof(safe_method) = 'integer' AND safe_method IN (0, 1)
                THEN 1 ELSE 0 END AS same_site_context_is_valid
        FROM Downloads
        ORDER BY id ASC;
    )#"sv));

    statements.maximum_download_id = TRY(database.prepare_statement(R"#(
        SELECT MAX(IFNULL((SELECT MAX(id) FROM Downloads), 0), IFNULL((SELECT MAX(id) FROM FinishedDownloads), 0));
    )#"sv));

    return adopt_own(*new DownloadStore { database, move(statements) });
}

NonnullOwnPtr<DownloadStore> DownloadStore::create_disabled()
{
    return adopt_own(*new DownloadStore {});
}

static Atomic<bool> s_has_warned_of_write_failure { false };

DownloadStore::DownloadStore(Database::Database& database, Statements&& statements)
    : m_database(&database)
    , m_statements(move(statements))
{
}

DownloadStore::~DownloadStore() = default;

void DownloadStore::save_download(DownloadRecord const& download, UnixDateTime updated_at)
{
    if (!m_database)
        return;
    if (download.id < 0 || download.total_size < 0)
        return;
    if (download.same_site_context.status != HTTP::Cookie::SameSiteStatus::SameSite
        && download.same_site_context.status != HTTP::Cookie::SameSiteStatus::CrossSite)
        return;

    Optional<String> request_context;
    if (download.request_context.has_value()) {
        auto serialized_context = serialize_download_request_context(*download.request_context);
        if (serialized_context.is_error())
            return;
        request_context = serialized_context.release_value();
    }

    auto result = m_database->try_execute_statement(
        m_statements.upsert_download,
        {},
        download.id,
        download.url,
        download.display_url,
        download.destination,
        download.temporary_destination,
        download.total_size,
        download.etag.value_or(String {}),
        download.last_modified.value_or(String {}),
        serialize_segments(download.segments),
        download.can_restart_from_zero,
        download.may_replace_destination,
        request_context,
        download.same_site_context.status == HTTP::Cookie::SameSiteStatus::SameSite,
        download.same_site_context.is_top_level_navigation,
        download.same_site_context.is_safe_method,
        download.created_time,
        updated_at);
    warn_of_store_write_failure("download"sv, s_has_warned_of_write_failure, result);
}

void DownloadStore::save_finished_download(FinishedDownloadRecord const& download)
{
    if (!m_database || download.id < 0 || download.downloaded_size < 0 || download.total_size.value_or(0) < 0)
        return;
    if (!download.status.is_one_of("completed"sv, "failed"sv, "canceled"sv))
        return;
    auto result = m_database->try_execute_statement(m_statements.save_finished, {}, download.id, download.url, download.destination,
        download.status, download.downloaded_size, download.total_size, download.error, download.created_time);
    warn_of_store_write_failure("download"sv, s_has_warned_of_write_failure, result);
}

Vector<FinishedDownloadRecord> DownloadStore::finished_downloads()
{
    Vector<FinishedDownloadRecord> history;
    if (!m_database)
        return history;
    m_database->execute_statement(m_statements.list_finished, [&](auto id) -> ErrorOr<void> {
        auto record_id = m_database->result_i64_checked(id, 0);
        auto size = m_database->result_i64_checked(id, 4);
        auto total = m_database->result_i64_checked(id, 5);
        if (record_id.is_error() || record_id.value() < 0 || size.is_error() || size.value() < 0 || total.is_error() || total.value() < -1)
            return {};
        auto error = m_database->result_column<String>(id, 6);
        history.append({
            .id = record_id.value(),
            .url = m_database->result_column<String>(id, 1),
            .destination = m_database->result_column<String>(id, 2),
            .status = m_database->result_column<String>(id, 3),
            .downloaded_size = size.value(),
            .total_size = total.value() >= 0 ? Optional<i64> { total.value() } : Optional<i64> {},
            .error = error.is_empty() ? Optional<String> {} : Optional<String> { move(error) },
            .created_time = m_database->result_column<UnixDateTime>(id, 7),
        });
        return {};
    });
    return history;
}

void DownloadStore::remove_download(i64 id)
{
    if (!m_database)
        return;

    warn_of_store_delete_failure("download"sv, m_database->try_execute_statement(m_statements.delete_download, {}, id));
    warn_of_store_delete_failure("download"sv, m_database->try_execute_statement(m_statements.delete_finished, {}, id));
}

Vector<DownloadRecord> DownloadStore::resumable_downloads()
{
    if (!m_database)
        return {};

    Vector<DownloadRecord> downloads;

    m_database->execute_statement(
        m_statements.list_downloads,
        [&](auto statement_id) -> ErrorOr<void> {
            auto id = m_database->result_i64_checked(statement_id, 0);
            auto total_size = m_database->result_i64_checked(statement_id, 5);
            if (id.is_error() || total_size.is_error() || id.value() < 0 || total_size.value() < 0)
                return {};
            if (!m_database->result_column<bool>(statement_id, 18))
                return {};

            auto segments = deserialize_segments(m_database->result_column<String>(statement_id, 8));
            if (!segments.has_value())
                return {};

            Optional<ManagedDownloadRequestContext> request_context;
            if (m_database->result_column<bool>(statement_id, 12)) {
                if (!m_database->result_column<bool>(statement_id, 14))
                    return {};
                auto serialized_context = m_database->result_column<String>(statement_id, 13);
                auto parsed_context = parse_download_request_context(serialized_context);
                if (parsed_context.is_error())
                    return {};
                request_context = parsed_context.release_value();
            }

            auto etag = m_database->result_column<String>(statement_id, 6);
            auto last_modified = m_database->result_column<String>(statement_id, 7);

            downloads.append(DownloadRecord {
                .id = id.value(),
                .url = m_database->result_column<String>(statement_id, 1),
                .display_url = m_database->result_column<String>(statement_id, 2),
                .destination = m_database->result_column<ByteString>(statement_id, 3),
                .temporary_destination = m_database->result_column<ByteString>(statement_id, 4),
                .total_size = total_size.value(),
                .etag = etag.is_empty() ? Optional<String> {} : Optional<String> { move(etag) },
                .last_modified = last_modified.is_empty() ? Optional<String> {} : Optional<String> { move(last_modified) },
                .segments = segments.release_value(),
                .created_time = m_database->result_column<UnixDateTime>(statement_id, 10),
                .can_restart_from_zero = m_database->result_column<bool>(statement_id, 9),
                .may_replace_destination = m_database->result_column<bool>(statement_id, 11),
                .request_context = move(request_context),
                .same_site_context = {
                    .status = m_database->result_column<bool>(statement_id, 15) ? HTTP::Cookie::SameSiteStatus::SameSite : HTTP::Cookie::SameSiteStatus::CrossSite,
                    .is_top_level_navigation = m_database->result_column<bool>(statement_id, 16),
                    .is_safe_method = m_database->result_column<bool>(statement_id, 17),
                },
            });

            return {};
        });

    return downloads;
}

i64 DownloadStore::maximum_download_id()
{
    if (!m_database)
        return 0;

    i64 maximum_id = 0;

    m_database->execute_statement(
        m_statements.maximum_download_id,
        [&](auto statement_id) -> ErrorOr<void> {
            auto id = m_database->result_i64_checked(statement_id, 0);
            if (!id.is_error() && id.value() >= 0)
                maximum_id = id.value();
            return {};
        });

    return maximum_id;
}

}
