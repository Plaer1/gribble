/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <LibDatabase/Database.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibHTTP/Header.h>
#include <LibURL/Parser.h>
#include <LibTest/TestCase.h>
#include <LibWebView/DownloadStore.h>

static NonnullRefPtr<Database::Database> create_database()
{
    return MUST(Database::Database::create_memory_backed());
}

static NonnullOwnPtr<WebView::DownloadStore> create_store(Database::Database& database)
{
    EXPECT_EQ(MUST(WebView::DownloadStore::migrate_schema(database)), Database::MigrationOutcome::Success);
    return MUST(WebView::DownloadStore::create(database));
}

static WebView::DownloadRecord example_download(i64 id = 7)
{
    return WebView::DownloadRecord {
        .id = id,
        .url = "https://cdn.example.com/big.iso"_string,
        .display_url = "https://example.com/big.iso"_string,
        .destination = "/home/anon/Downloads/big.iso"sv,
        .temporary_destination = "/home/anon/Downloads/big.iso.7.abc.download"sv,
        .total_size = 4096,
        .etag = "\"abc123\""_string,
        .last_modified = {},
        .segments = { { 0, 2047, 1024 }, { 2048, 4095, 2048 } },
        .created_time = UnixDateTime::from_seconds_since_epoch(1000),
        .can_restart_from_zero = true,
        .may_replace_destination = true,
        .same_site_context = { .status = HTTP::Cookie::SameSiteStatus::CrossSite, .is_top_level_navigation = true, .is_safe_method = true },
    };
}

TEST_CASE(downloads_round_trip)
{
    auto database = create_database();
    auto store = create_store(database);

    store->save_download(example_download());

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);

    auto const& download = downloads.first();
    EXPECT_EQ(download.id, 7u);
    EXPECT_EQ(download.url, "https://cdn.example.com/big.iso"_string);
    EXPECT_EQ(download.display_url, "https://example.com/big.iso"_string);
    EXPECT_EQ(download.destination, "/home/anon/Downloads/big.iso"sv);
    EXPECT_EQ(download.temporary_destination, "/home/anon/Downloads/big.iso.7.abc.download"sv);
    EXPECT_EQ(download.total_size, 4096u);
    EXPECT_EQ(download.etag, "\"abc123\""_string);
    EXPECT(!download.last_modified.has_value());
    EXPECT_EQ(download.created_time, UnixDateTime::from_seconds_since_epoch(1000));
    EXPECT(download.can_restart_from_zero);
    EXPECT(download.may_replace_destination);
    EXPECT_EQ(download.same_site_context.status, HTTP::Cookie::SameSiteStatus::CrossSite);
    EXPECT(download.same_site_context.is_top_level_navigation);
    EXPECT(download.same_site_context.is_safe_method);

    EXPECT_EQ(download.segments.size(), 2u);
    EXPECT_EQ(download.segments[0].start_offset, 0u);
    EXPECT_EQ(download.segments[0].end_offset, 2047u);
    EXPECT_EQ(download.segments[0].next_offset, 1024u);
    EXPECT_EQ(download.segments[1].start_offset, 2048u);
    EXPECT_EQ(download.segments[1].end_offset, 4095u);
    EXPECT_EQ(download.segments[1].next_offset, 2048u);
}

TEST_CASE(paths_that_are_not_valid_utf8_round_trip)
{
    auto database = create_database();
    auto store = create_store(database);

    auto download = example_download();
    download.destination = "/home/\xff/Downloads/file-\xfe.bin"sv;
    download.temporary_destination = "/home/\xff/Downloads/file-\xfe.bin.7.abc.download"sv;
    store->save_download(download);

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().destination, "/home/\xff/Downloads/file-\xfe.bin"sv);
    EXPECT_EQ(downloads.first().temporary_destination, "/home/\xff/Downloads/file-\xfe.bin.7.abc.download"sv);
}

TEST_CASE(sqlite_integer_boundaries_round_trip)
{
    auto database = create_database();
    auto store = create_store(database);

    auto download = example_download(NumericLimits<i64>::max());
    download.total_size = NumericLimits<i64>::max();
    store->save_download(download);

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().id, NumericLimits<i64>::max());
    EXPECT_EQ(downloads.first().total_size, NumericLimits<i64>::max());
    EXPECT_EQ(store->maximum_download_id(), NumericLimits<i64>::max());
}

TEST_CASE(negative_records_are_not_saved)
{
    auto database = create_database();
    auto store = create_store(database);

    store->save_download(example_download(-1));
    auto negative_size = example_download(1);
    negative_size.total_size = -1;
    store->save_download(negative_size);

    auto count = MUST(database->prepare_statement("SELECT COUNT(*) FROM Downloads;"sv));
    i64 stored_records = -1;
    database->execute_statement(count, [&](auto statement_id) -> ErrorOr<void> {
        stored_records = database->result_column<i64>(statement_id, 0);
        return {};
    });
    EXPECT_EQ(stored_records, 0);
}

TEST_CASE(corrupt_numeric_fields_are_skipped)
{
    auto database = create_database();
    auto store = create_store(database);

    store->save_download(example_download(1));
    store->save_download(example_download(2));
    store->save_download(example_download(3));
    MUST(database->execute_raw(R"#(
        UPDATE Downloads SET id = -1 WHERE id = 1;
        UPDATE Downloads SET total_size = -1 WHERE id = 2;
        UPDATE Downloads SET total_size = 'not an integer' WHERE id = 3;
    )#"));

    EXPECT(store->resumable_downloads().is_empty());

    store->remove_download(2);
    store->remove_download(3);
    EXPECT_EQ(store->maximum_download_id(), 0);
}

TEST_CASE(invalid_persisted_same_site_context_is_skipped)
{
    auto database = create_database();
    auto store = create_store(database);
    store->save_download(example_download(1));

    auto invalid_update = example_download(1);
    invalid_update.same_site_context.status = static_cast<HTTP::Cookie::SameSiteStatus>(255);
    store->save_download(invalid_update);
    auto unchanged = store->resumable_downloads();
    ASSERT(unchanged.size() == 1u);
    EXPECT_EQ(unchanged.first().same_site_context.status, HTTP::Cookie::SameSiteStatus::CrossSite);

    MUST(database->execute_raw("UPDATE Downloads SET safe_method = 2 WHERE id = 1;"sv));
    EXPECT(store->resumable_downloads().is_empty());
}

TEST_CASE(saving_a_download_again_replaces_its_segments)
{
    auto database = create_database();
    auto store = create_store(database);

    store->save_download(example_download());

    auto updated = example_download();
    updated.segments = { { 0, 4095, 3000 } };
    updated.can_restart_from_zero = false;
    store->save_download(updated);

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().segments.size(), 1u);
    EXPECT_EQ(downloads.first().segments[0].next_offset, 3000u);
    EXPECT(!downloads.first().can_restart_from_zero);
}

TEST_CASE(downloads_can_be_removed)
{
    auto database = create_database();
    auto store = create_store(database);

    store->save_download(example_download(1));
    store->save_download(example_download(2));
    store->remove_download(1);

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().id, 2u);

    store->remove_download(99);
    EXPECT_EQ(store->resumable_downloads().size(), 1u);
}

TEST_CASE(maximum_download_id_outlives_the_rows_it_counted)
{
    auto database = create_database();
    auto store = create_store(database);

    EXPECT_EQ(store->maximum_download_id(), 0u);

    store->save_download(example_download(4));
    store->save_download(example_download(9));
    EXPECT_EQ(store->maximum_download_id(), 9u);

    store->remove_download(9);
    EXPECT_EQ(store->maximum_download_id(), 4u);
}

TEST_CASE(a_download_with_unreadable_segments_is_skipped)
{
    auto database = create_database();
    auto store = create_store(database);

    store->save_download(example_download(1));
    store->save_download(example_download(2));

    auto corrupt = MUST(database->prepare_statement("UPDATE Downloads SET segments = ? WHERE id = ?;"sv));
    database->execute_statement(corrupt, {}, "not json at all"_string, static_cast<i64>(1));

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().id, 2u);

    database->execute_statement(corrupt, {}, "[]"_string, static_cast<i64>(2));
    EXPECT(store->resumable_downloads().is_empty());
}

TEST_CASE(a_download_with_nonsensical_segment_offsets_is_skipped)
{
    auto database = create_database();
    auto store = create_store(database);

    auto save_with_segments = [&](u64 id, Vector<WebView::DownloadSegmentRecord> segments) {
        auto download = example_download(id);
        download.segments = move(segments);
        store->save_download(download);
    };

    save_with_segments(1, { { 0, 2047, 1024 }, { 2048, 4095, 2048 } });
    save_with_segments(2, { { 0, 2047, 1024 }, { 1024, 4095, 2048 } });
    save_with_segments(3, { { 0, 2047, 1024 }, { 4096, 4095, 4096 } });
    save_with_segments(4, { { 2047, 0, 0 } });
    save_with_segments(5, { { 1, 4095, 1 } });
    save_with_segments(6, { { 0, 2047, 4000 } });
    save_with_segments(7, { { 2048, 4095, 1024 } });

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().id, 1u);
}

TEST_CASE(a_disabled_store_remembers_nothing)
{
    auto store = WebView::DownloadStore::create_disabled();

    store->save_download(example_download());

    EXPECT(store->resumable_downloads().is_empty());
    EXPECT_EQ(store->maximum_download_id(), 0u);

    store->remove_download(7);
}

TEST_CASE(a_database_left_at_an_older_schema_is_brought_forward)
{
    auto database = create_database();

    MUST(database->execute_raw(R"#(
        CREATE TABLE Downloads (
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
        CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
        INSERT INTO SchemaVersions (store, version) VALUES ('Downloads', 1);
        INSERT INTO Downloads VALUES (5, 'https://example.com/a', 'https://example.com/a', '/tmp/a', '/tmp/a.download', 4096, '"e"', '', '[{"start":0,"end":4095,"next":100}]', 10, 10);
    )#"));

    EXPECT_EQ(MUST(WebView::DownloadStore::migrate_schema(database)), Database::MigrationOutcome::Success);

    auto store = MUST(WebView::DownloadStore::create(database));

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().id, 5u);
    EXPECT_EQ(downloads.first().destination, "/tmp/a"sv);
    EXPECT_EQ(downloads.first().temporary_destination, "/tmp/a.download"sv);

    EXPECT(!downloads.first().can_restart_from_zero);

    store->save_download(example_download(6));
    EXPECT_EQ(store->resumable_downloads().size(), 2u);
}

TEST_CASE(version_four_download_schemas_reconcile_both_persisted_contexts)
{
    for (bool had_request_context : { false, true }) {
        auto database = create_database();
        auto context_columns = had_request_context
            ? "request_context TEXT"sv
            : "same_site INTEGER NOT NULL DEFAULT 1, top_level_navigation INTEGER NOT NULL DEFAULT 0, safe_method INTEGER NOT NULL DEFAULT 0"sv;

        auto schema = MUST(String::formatted(R"(
            CREATE TABLE Downloads (
                id INTEGER PRIMARY KEY, url TEXT NOT NULL, display_url TEXT NOT NULL,
                destination TEXT NOT NULL, temporary_destination TEXT NOT NULL,
                total_size INTEGER NOT NULL, etag TEXT NOT NULL, last_modified TEXT NOT NULL,
                segments TEXT NOT NULL, created_time INTEGER NOT NULL, updated_time INTEGER NOT NULL,
                can_restart_from_zero INTEGER NOT NULL DEFAULT 0,
                may_replace_destination INTEGER NOT NULL DEFAULT 0,
                {}
            );
            CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
            INSERT INTO SchemaVersions (store, version) VALUES ('Downloads', 4);
            INSERT INTO Downloads (id, url, display_url, destination, temporary_destination, total_size, etag, last_modified, segments, created_time, updated_time, can_restart_from_zero, may_replace_destination)
                VALUES (9, 'https://example.com/file', 'https://example.com/file', '/tmp/file', '/tmp/file.download', 12, '', '', '[{{"start":0,"end":11,"next":0}}]', 10, 10, 1, 1);
        )",
            context_columns)).to_byte_string();
        MUST(database->execute_raw(move(schema)));

        if (had_request_context) {
            WebView::ManagedDownloadRequestContext legacy_context {
                .headers = { { "User-Agent"sv, "Legacy v4"sv } },
                .include_credentials = HTTP::Cookie::IncludeCredentials::No,
            };
            auto serialized_context = MUST(WebView::serialize_download_request_context(legacy_context));
            auto update = MUST(database->prepare_statement("UPDATE Downloads SET request_context = ? WHERE id = 9;"sv));
            MUST(database->try_execute_statement(update, {}, serialized_context));
        } else {
            MUST(database->execute_raw("UPDATE Downloads SET same_site = 0, top_level_navigation = 1, safe_method = 1 WHERE id = 9;"sv));
        }

        EXPECT_EQ(MUST(WebView::DownloadStore::migrate_schema(*database)), Database::MigrationOutcome::Success);
        auto store = MUST(WebView::DownloadStore::create(*database));
        auto legacy_rows = store->resumable_downloads();
        EXPECT_EQ(legacy_rows.size(), 1u);
        EXPECT_EQ(legacy_rows.first().id, 9);
        EXPECT(legacy_rows.first().can_restart_from_zero);
        EXPECT(legacy_rows.first().may_replace_destination);
        EXPECT_EQ(legacy_rows.first().same_site_context.status, had_request_context ? HTTP::Cookie::SameSiteStatus::SameSite : HTTP::Cookie::SameSiteStatus::CrossSite);
        EXPECT_EQ(legacy_rows.first().same_site_context.is_top_level_navigation, !had_request_context);
        EXPECT_EQ(legacy_rows.first().same_site_context.is_safe_method, !had_request_context);
        EXPECT_EQ(legacy_rows.first().request_context.has_value(), had_request_context);
        if (had_request_context) {
            ASSERT(legacy_rows.first().request_context.has_value());
            EXPECT_EQ(legacy_rows.first().request_context->include_credentials, HTTP::Cookie::IncludeCredentials::No);
            EXPECT_EQ(legacy_rows.first().request_context->headers.first().value, "Legacy v4"sv);
        }

        auto updated = example_download(9);
        updated.request_context = WebView::ManagedDownloadRequestContext {
            .headers = { { "User-Agent"sv, "Gribble test"sv } },
            .include_credentials = HTTP::Cookie::IncludeCredentials::No,
        };
        updated.same_site_context = {
            .status = HTTP::Cookie::SameSiteStatus::CrossSite,
            .is_top_level_navigation = true,
            .is_safe_method = false,
        };
        store->save_download(updated);

        auto round_tripped = store->resumable_downloads();
        EXPECT_EQ(round_tripped.size(), 1u);
        EXPECT(round_tripped.first().request_context.has_value());
        EXPECT_EQ(round_tripped.first().request_context->include_credentials, HTTP::Cookie::IncludeCredentials::No);
        EXPECT_EQ(round_tripped.first().request_context->headers.size(), 1u);
        EXPECT_EQ(round_tripped.first().request_context->headers.first().value, "Gribble test"sv);
        EXPECT_EQ(round_tripped.first().same_site_context.status, HTTP::Cookie::SameSiteStatus::CrossSite);
        EXPECT(round_tripped.first().same_site_context.is_top_level_navigation);
        EXPECT(!round_tripped.first().same_site_context.is_safe_method);
    }
}

TEST_CASE(migrating_an_already_migrated_schema_is_a_no_op)
{
    auto database = create_database();

    EXPECT_EQ(MUST(WebView::DownloadStore::migrate_schema(database)), Database::MigrationOutcome::Success);
    EXPECT_EQ(MUST(WebView::DownloadStore::migrate_schema(database)), Database::MigrationOutcome::Success);
    EXPECT_EQ(MUST(WebView::DownloadStore::migrate_schema(database, Database::MigrationMode::CheckOnly)), Database::MigrationOutcome::Success);
}

static WebView::ManagedDownloadRequestContext example_request_context()
{
    static constexpr u8 non_utf8_bytes[] { 'a', 0x80, 'b' };
    auto non_utf8_value = ByteString::copy(ReadonlyBytes { non_utf8_bytes, sizeof(non_utf8_bytes) });
    return {
        .headers = {
            { "User-Agent"sv, ""sv },
            { "Accept"sv, move(non_utf8_value) },
            { "Upgrade-Insecure-Requests"sv, "1"sv },
            { "Sec-Fetch-Site"sv, "same-origin"sv },
        },
        .include_credentials = HTTP::Cookie::IncludeCredentials::No,
    };
}

TEST_CASE(download_request_context_codec_preserves_order_bytes_and_empty_values)
{
    auto context = example_request_context();
    auto serialized = MUST(WebView::serialize_download_request_context(context));
    auto decoded = MUST(WebView::parse_download_request_context(serialized));

    EXPECT_EQ(decoded.include_credentials, HTTP::Cookie::IncludeCredentials::No);
    EXPECT_EQ(decoded.headers.size(), 4u);
    EXPECT_EQ(decoded.headers[0].name, "User-Agent"sv);
    EXPECT(decoded.headers[0].value.is_empty());
    EXPECT_EQ(decoded.headers[1].name, "Accept"sv);
    EXPECT_EQ(decoded.headers[1].value.bytes(), context.headers[1].value.bytes());
    EXPECT_EQ(decoded.headers[2].name, "Upgrade-Insecure-Requests"sv);
    EXPECT_EQ(decoded.headers[2].value, "1"sv);
    EXPECT_EQ(decoded.headers[3].name, "Sec-Fetch-Site"sv);
}

TEST_CASE(download_request_context_retry_policy_is_bounded_and_versioned)
{
    auto context = example_request_context();
    context.maximum_retries = 0;
    context.retry_delay_ms = 2500;
    context.referrer = URL::Parser::basic_parse("https://source.example.test/path?token=value#fragment"sv);
    ASSERT(context.referrer.has_value());
    auto serialized = MUST(WebView::serialize_download_request_context(context));
    auto decoded = MUST(WebView::parse_download_request_context(serialized));
    EXPECT_EQ(decoded.maximum_retries, 0);
    EXPECT_EQ(decoded.retry_delay_ms, 2500u);
    ASSERT(decoded.referrer.has_value());
    EXPECT_EQ(decoded.referrer->serialize(), "https://source.example.test/path?token=value#fragment"sv);

    auto retry_v2 = MUST(WebView::parse_download_request_context(R"({"version":2,"includeCredentials":"omit","headers":[{"name":"User-Agent","valueBase64":"dGVzdA=="}],"maximumRetries":2,"retryDelayMs":500})"sv));
    EXPECT_EQ(retry_v2.maximum_retries, 2);
    EXPECT_EQ(retry_v2.retry_delay_ms, 500u);
    EXPECT(!retry_v2.referrer.has_value());

    auto legacy = MUST(WebView::parse_download_request_context(R"({"version":1,"includeCredentials":"omit","headers":[{"name":"User-Agent","valueBase64":"dGVzdA=="}]})"sv));
    EXPECT_EQ(legacy.maximum_retries, 5);
    EXPECT_EQ(legacy.retry_delay_ms, 0u);

    auto invalid_count = example_request_context();
    invalid_count.maximum_retries = 11;
    EXPECT(WebView::serialize_download_request_context(invalid_count).is_error());
    auto invalid_delay = example_request_context();
    invalid_delay.retry_delay_ms = 60'001;
    EXPECT(WebView::serialize_download_request_context(invalid_delay).is_error());
    auto invalid_referrer = example_request_context();
    invalid_referrer.referrer = URL::Parser::basic_parse("https://user:password@example.test/path"sv);
    EXPECT(WebView::serialize_download_request_context(invalid_referrer).is_error());

    EXPECT(WebView::parse_download_request_context(R"({"version":2,"includeCredentials":"omit","headers":[{"name":"User-Agent","valueBase64":"dGVzdA=="}],"maximumRetries":11,"retryDelayMs":2500})"sv).is_error());
    EXPECT(WebView::parse_download_request_context(R"({"version":2,"includeCredentials":"omit","headers":[{"name":"User-Agent","valueBase64":"dGVzdA=="}],"maximumRetries":1,"retryDelayMs":60001})"sv).is_error());
}

TEST_CASE(download_request_context_round_trips_with_store_and_legacy_rows_remain_null)
{
    auto database = create_database();
    auto contextual_context = example_request_context();
    {
        auto store = create_store(database);
        auto legacy = example_download(1);
        auto contextual = example_download(2);
        contextual.request_context = contextual_context;
        store->save_download(legacy);
        store->save_download(contextual);
    }
    auto store = create_store(database);

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 2u);
    EXPECT(!downloads[0].request_context.has_value());
    ASSERT(downloads[1].request_context.has_value());
    EXPECT_EQ(downloads[1].request_context->include_credentials, HTTP::Cookie::IncludeCredentials::No);
    EXPECT_EQ(downloads[1].request_context->headers.size(), 4u);
    EXPECT_EQ(downloads[1].request_context->headers[0].value, ""sv);
    EXPECT_EQ(downloads[1].request_context->headers[1].value.bytes(), contextual_context.headers[1].value.bytes());
    EXPECT_EQ(downloads[1].request_context->headers[2].name, "Upgrade-Insecure-Requests"sv);
    EXPECT_EQ(downloads[1].request_context->headers[2].value, "1"sv);
}

TEST_CASE(invalid_download_request_context_does_not_replace_last_good_row)
{
    auto database = create_database();
    auto store = create_store(database);
    auto good = example_download();
    good.request_context = example_request_context();
    store->save_download(good);

    auto invalid = example_download();
    invalid.url = "https://cdn.example.com/changed.iso"_string;
    invalid.request_context = example_request_context();
    invalid.request_context->headers.append(HTTP::Header { "Cookie"sv, "secret=1"sv });
    store->save_download(invalid);

    auto downloads = store->resumable_downloads();
    ASSERT(downloads.size() == 1u);
    EXPECT_EQ(downloads.first().url, good.url);
    ASSERT(downloads.first().request_context.has_value());
    EXPECT_EQ(downloads.first().request_context->headers.size(), 4u);
}

TEST_CASE(corrupt_download_request_context_rows_are_skipped_not_legacy)
{
    auto database = create_database();
    auto store = create_store(database);
    auto good = example_download(1);
    good.request_context = example_request_context();
    store->save_download(good);
    store->save_download(example_download(2));

    auto corrupt = MUST(database->prepare_statement("UPDATE Downloads SET request_context = ? WHERE id = ?;"sv));
    database->execute_statement(corrupt, {}, "{not-json"_string, 1);

    auto downloads = store->resumable_downloads();
    EXPECT_EQ(downloads.size(), 1u);
    EXPECT_EQ(downloads.first().id, 2);
    EXPECT(!downloads.first().request_context.has_value());
}

TEST_CASE(oversized_or_non_text_download_request_context_rows_are_skipped)
{
    auto database = create_database();
    auto store = create_store(database);
    auto contextual = example_download(1);
    contextual.request_context = example_request_context();
    store->save_download(contextual);
    store->save_download(example_download(2));
    store->save_download(example_download(3));

    auto corrupt = MUST(database->prepare_statement("UPDATE Downloads SET request_context = ? WHERE id = ?;"sv));
    database->execute_statement(corrupt, {}, ByteString::repeated('x', 128 * 1024 + 1), 1);
    MUST(database->execute_raw("UPDATE Downloads SET request_context = zeroblob(32) WHERE id = 3;"sv));

    auto downloads = store->resumable_downloads();
    ASSERT(downloads.size() == 1u);
    EXPECT_EQ(downloads.first().id, 2);
    EXPECT(!downloads.first().request_context.has_value());
}

TEST_CASE(invalid_download_request_context_fields_are_rejected)
{
    WebView::ManagedDownloadRequestContext missing_user_agent {
        .headers = { { "Accept"sv, "*/*"sv } },
    };
    EXPECT(WebView::serialize_download_request_context(missing_user_agent).is_error());

    WebView::ManagedDownloadRequestContext duplicate_user_agent {
        .headers = { { "User-Agent"sv, "one"sv }, { "user-agent"sv, "two"sv } },
    };
    EXPECT(WebView::serialize_download_request_context(duplicate_user_agent).is_error());

    WebView::ManagedDownloadRequestContext forbidden_cookie {
        .headers = { { "User-Agent"sv, "test"sv }, { "Cookie"sv, "session=secret"sv } },
    };
    EXPECT(WebView::serialize_download_request_context(forbidden_cookie).is_error());

    WebView::ManagedDownloadRequestContext unknown_header {
        .headers = { { "User-Agent"sv, "test"sv }, { "X-Unknown"sv, "value"sv } },
    };
    EXPECT(WebView::serialize_download_request_context(unknown_header).is_error());

    WebView::ManagedDownloadRequestContext case_insensitive_upgrade_header {
        .headers = { { "User-Agent"sv, "test"sv }, { "upgrade-insecure-requests"sv, "1"sv } },
    };
    EXPECT(!WebView::serialize_download_request_context(case_insensitive_upgrade_header).is_error());

    WebView::ManagedDownloadRequestContext oversized {
        .headers = { { "User-Agent"sv, "test"sv }, { "Accept"sv, ByteString::repeated('x', 64 * 1024) } },
    };
    EXPECT(WebView::serialize_download_request_context(oversized).is_error());

    EXPECT(WebView::parse_download_request_context(R"({"version":1,"includeCredentials":"omit","headers":[],"extra":true})"sv).is_error());
    EXPECT(WebView::parse_download_request_context(R"({"version":1,"includeCredentials":"same-origin","headers":[]})"sv).is_error());
    EXPECT(WebView::parse_download_request_context(R"({"version":1,"includeCredentials":"omit","headers":[{"name":"User-Agent","valueBase64":"%%%"}]})"sv).is_error());
}

TEST_CASE(download_schema_v3_migrates_existing_rows_as_legacy_context)
{
    auto database = create_database();
    MUST(database->execute_raw(R"(
        CREATE TABLE Downloads (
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
            updated_time INTEGER NOT NULL,
            can_restart_from_zero INTEGER NOT NULL DEFAULT 0,
            may_replace_destination INTEGER NOT NULL DEFAULT 0
        );
        CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
        INSERT INTO SchemaVersions (store, version) VALUES ('Downloads', 3);
        INSERT INTO Downloads VALUES (5, 'https://example.com/a', 'https://example.com/a', '/tmp/a', '/tmp/a.download', 4096, '"e"', '', '[{"start":0,"end":4095,"next":100}]', 10, 10, 1, 0);
    )"));

    EXPECT_EQ(MUST(WebView::DownloadStore::migrate_schema(database)), Database::MigrationOutcome::Success);
    auto store = MUST(WebView::DownloadStore::create(database));
    auto downloads = store->resumable_downloads();
    ASSERT(downloads.size() == 1u);
    EXPECT_EQ(downloads.first().id, 5);
    EXPECT(!downloads.first().request_context.has_value());
}

TEST_CASE(finished_history_replaces_resume_records_and_keeps_latest_33)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto record = WebView::FinishedDownloadRecord {
        .id = 0,
        .url = "https://example.com/archive"_string,
        .destination = "/tmp/archive"_string,
        .status = "completed"_string,
        .downloaded_size = 4096,
        .total_size = 4096,
        .error = {},
        .created_time = UnixDateTime::from_seconds_since_epoch(1234),
    };
    store->save_download(example_download(18));
    for (i64 id = 40; id > 0; --id) {
        record.id = id;
        store->save_finished_download(record);
    }
    auto reopened = MUST(WebView::DownloadStore::create(*database));
    EXPECT(reopened->resumable_downloads().is_empty());
    EXPECT_EQ(reopened->maximum_download_id(), 40);
    auto history = reopened->finished_downloads();
    ASSERT(history.size() == 33u);
    for (size_t i = 0; i < history.size(); ++i)
        EXPECT_EQ(history[i].id, static_cast<i64>(i) + 8);
    EXPECT_EQ(history.last().destination, record.destination);
    EXPECT_EQ(history.last().created_time, record.created_time);
    EXPECT_EQ(history.last().downloaded_size, 4096);
    record.id = 40;
    record.status = "failed"_string;
    record.error = "Interrupted"_string;
    record.total_size = {};
    reopened->save_finished_download(record);
    history = reopened->finished_downloads();
    ASSERT(history.size() == 33u);
    EXPECT_EQ(history.last().status, "failed"sv);
    EXPECT(!history.last().total_size.has_value());
    EXPECT_EQ(history.last().error, record.error);
    reopened->remove_download(40);
    EXPECT_EQ(reopened->maximum_download_id(), 39);
    EXPECT_EQ(reopened->finished_downloads().size(), 32u);
    auto disabled = WebView::DownloadStore::create_disabled();
    disabled->save_finished_download(record);
    EXPECT(disabled->finished_downloads().is_empty());
}

TEST_CASE(managed_download_preserves_page_partition_and_redirect_status)
{
    auto context = example_request_context();
    context.network_context = WebView::DownloadRequestContext::Saved {
        .same_site_context = { .status = HTTP::Cookie::SameSiteStatus::CrossSite, .is_safe_method = true },
        .original_same_site_status = HTTP::Cookie::SameSiteStatus::SameSite,
        .top_level_site = "https://outer.example"_utf16,
        .frame_site = "https://inner.example"_utf16,
        .is_subframe_document = true,
        .parent_site = "https://parent.example"_utf16,
        .has_cross_site_ancestor = true,
    };
    auto decoded = MUST(WebView::parse_download_request_context(MUST(WebView::serialize_download_request_context(context))));
    VERIFY(decoded.network_context.has_value());
    EXPECT_EQ(decoded.network_context->same_site_context.status, HTTP::Cookie::SameSiteStatus::CrossSite);
    EXPECT_EQ(decoded.network_context->original_same_site_status, HTTP::Cookie::SameSiteStatus::SameSite);
    EXPECT(decoded.network_context->same_site_context.is_safe_method);
    EXPECT(decoded.network_context->is_subframe_document);
    EXPECT(decoded.network_context->has_cross_site_ancestor);
    EXPECT(decoded.network_context->top_level_site == context.network_context->top_level_site);
    EXPECT(decoded.network_context->frame_site == context.network_context->frame_site);
    EXPECT(decoded.network_context->parent_site == context.network_context->parent_site);
}
