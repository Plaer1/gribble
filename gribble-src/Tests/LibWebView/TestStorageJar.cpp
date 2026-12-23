/*
 * Copyright (c) 2026, Luke Wilde <luke@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteBuffer.h>
#include <AK/Hex.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibCore/System.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibDatabase/Database.h>
#include <LibTest/TestCase.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/StorageJar.h>

namespace WebView {

struct StorageJarTestAccess {
    static void set_last_access_time(StorageJar& jar, String const& storage_key, Utf16String const& item_key, UnixDateTime timestamp)
    {
        auto bottle = jar.m_transient_storage.m_bottles.get({ StorageEndpointType::SessionStorage, storage_key });
        VERIFY(bottle.has_value());
        auto entry = bottle->items.get(item_key);
        VERIFY(entry.has_value());
        entry->last_access_time = timestamp;
    }

    static UnixDateTime last_access_time(StorageJar const& jar, String const& storage_key, Utf16String const& item_key)
    {
        auto bottle = jar.m_transient_storage.m_bottles.get({ StorageEndpointType::SessionStorage, storage_key });
        VERIFY(bottle.has_value());
        auto entry = bottle->items.get(item_key);
        VERIFY(entry.has_value());
        return entry->last_access_time;
    }
};

}

static String session_snapshot_digest(ReadonlyBytes payload)
{
    return MUST(String::from_byte_string(encode_hex(Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, payload).bytes())));
}

static u32 read_u32_le_for_test(ByteBuffer const& buffer, size_t offset)
{
    auto bytes = buffer.bytes();
    return static_cast<u32>(bytes[offset])
        | (static_cast<u32>(bytes[offset + 1]) << 8)
        | (static_cast<u32>(bytes[offset + 2]) << 16)
        | (static_cast<u32>(bytes[offset + 3]) << 24);
}

static void write_u32_le_for_test(ByteBuffer& buffer, size_t offset, u32 value)
{
    for (size_t i = 0; i < sizeof(value); ++i)
        buffer[offset + i] = static_cast<u8>(value >> (i * 8));
}

static void write_u16_le_for_test(ByteBuffer& buffer, size_t offset, u16 value)
{
    buffer[offset] = static_cast<u8>(value);
    buffer[offset + 1] = static_cast<u8>(value >> 8);
}

static void insert_bytes_for_test(ByteBuffer& buffer, size_t offset, ReadonlyBytes inserted)
{
    auto expanded = MUST(ByteBuffer::create_uninitialized(buffer.size() + inserted.size()));
    auto source = buffer.bytes();
    auto destination = expanded.bytes();
    __builtin_memcpy(destination.data(), source.data(), offset);
    __builtin_memcpy(destination.data() + offset, inserted.data(), inserted.size());
    __builtin_memcpy(destination.data() + offset + inserted.size(), source.data() + offset, source.size() - offset);
    buffer = move(expanded);
}

static size_t first_session_timestamp_offset(ByteBuffer const& buffer)
{
    size_t offset = 12;
    auto storage_key_length = read_u32_le_for_test(buffer, offset);
    offset += sizeof(u32) + storage_key_length;
    VERIFY(read_u32_le_for_test(buffer, offset) > 0);
    offset += sizeof(u32);
    auto key_length = read_u32_le_for_test(buffer, offset);
    offset += sizeof(u32) + static_cast<size_t>(key_length) * sizeof(u16);
    auto value_length = read_u32_le_for_test(buffer, offset);
    offset += sizeof(u32) + static_cast<size_t>(value_length) * sizeof(u16);
    return offset;
}

static UnixDateTime unix_time(i64 seconds, long nanoseconds)
{
    timespec time { .tv_sec = static_cast<time_t>(seconds), .tv_nsec = nanoseconds };
    return UnixDateTime::from_unix_timespec(time);
}

static void refresh_session_snapshot_digest(WebView::SessionStorageSnapshot& snapshot)
{
    snapshot.digest = session_snapshot_digest(snapshot.payload.bytes());
}

static NonnullRefPtr<WebView::CanonicalSessionHistoryEntry> initial_history_entry()
{
    return MUST(WebView::CanonicalSessionHistoryEntry::create_from_descriptor(Web::HTML::create_initial_session_history_entry_descriptor({}, {}, {}, {})));
}

TEST_CASE(storage_round_trips_on_fresh_database)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database)), Database::MigrationOutcome::Success);

    auto jar = TRY_OR_FAIL(WebView::StorageJar::create(*database));

    EXPECT_EQ(jar->get_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "foo"_utf16), Optional<Utf16String> {});
    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "foo"_utf16, "bar"_utf16);
    EXPECT_EQ(jar->get_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "foo"_utf16), Optional<Utf16String> { "bar"_utf16 });

    EXPECT_EQ(TRY_OR_FAIL(database->schema_version("WebStorage"sv)), Optional<u32> { 2u });
}

TEST_CASE(newer_storage_schema_reports_database_too_new)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());

    TRY_OR_FAIL(database->execute_raw("CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);"));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SchemaVersions (store, version) VALUES ('WebStorage', 99);"));

    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database)), Database::MigrationOutcome::DatabaseTooNew);
    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database, Database::MigrationMode::CheckOnly)), Database::MigrationOutcome::DatabaseTooNew);
}

TEST_CASE(storage_schema_version_2_database_migrates_cleanly)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());

    // Databases written while schema version 2 shipped must still migrate, not be rejected as too new.
    TRY_OR_FAIL(database->execute_raw(R"#(
        CREATE TABLE WebStorage (
            storage_endpoint INTEGER,
            storage_key TEXT,
            bottle_key TEXT,
            bottle_value TEXT,
            last_access_time INTEGER,
            PRIMARY KEY(storage_endpoint, storage_key, bottle_key)
        );
    )#"));
    TRY_OR_FAIL(database->execute_raw("CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);"));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SchemaVersions (store, version) VALUES ('WebStorage', 2);"));

    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database)), Database::MigrationOutcome::Success);

    auto jar = TRY_OR_FAIL(WebView::StorageJar::create(*database));
    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "foo"_utf16, "bar"_utf16);
    EXPECT_EQ(jar->get_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "foo"_utf16), Optional<Utf16String> { "bar"_utf16 });
}

TEST_CASE(storage_usage_tracks_item_sizes)
{
    auto jar = WebView::StorageJar::create();

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "key"_utf16, "value"_utf16);
    EXPECT_EQ(jar->usage("https://example.com"_string), 8u);

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "key"_utf16, "v"_utf16);
    EXPECT_EQ(jar->usage("https://example.com"_string), 4u);

    jar->remove_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "key"_utf16);
    EXPECT_EQ(jar->usage("https://example.com"_string), 0u);
}

TEST_CASE(storage_usage_counts_utf8_bytes_not_code_units)
{
    auto jar = WebView::StorageJar::create();

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "k"_utf16, "\u00e9"_utf16);
    EXPECT_EQ(jar->usage("https://example.com"_string), 3u);

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "k"_utf16, "\U0001f600"_utf16);
    EXPECT_EQ(jar->usage("https://example.com"_string), 5u);
}

TEST_CASE(legacy_cloning_a_canonical_traversable_creates_an_independent_copy)
{
    WebView::CanonicalTraversable source { {}, initial_history_entry() };
    WebView::CanonicalTraversable clone { {}, initial_history_entry() };

    source.session_storage().set_item(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string, "key"_utf16, "source"_utf16);
    source.session_storage().set_item(WebView::StorageEndpointType::SessionStorage, "https://b.example"_string, "other"_utf16, "preserved"_utf16);

    clone.clone_session_storage_from(source);
    clone.session_storage().set_item(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string, "key"_utf16, "clone"_utf16);

    EXPECT_EQ(source.session_storage().get_item(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string, "key"_utf16), Optional<Utf16String> { "source"_utf16 });
    EXPECT_EQ(clone.session_storage().get_item(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string, "key"_utf16), Optional<Utf16String> { "clone"_utf16 });
    EXPECT_EQ(clone.session_storage().get_item(WebView::StorageEndpointType::SessionStorage, "https://b.example"_string, "other"_utf16), Optional<Utf16String> { "preserved"_utf16 });
}

TEST_CASE(storage_quota_is_enforced_per_storage_key)
{
    auto jar = WebView::StorageJar::create();

    auto large_value = Utf16String::repeated('x', Web::StorageAPI::StorageEndpoint::LOCAL_STORAGE_QUOTA / 2 - 16);

    EXPECT(jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16, large_value).has<Optional<Utf16String>>());
    EXPECT(jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "b"_utf16, large_value).has<Optional<Utf16String>>());

    // A third value exceeds the quota for this storage key.
    EXPECT(jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "c"_utf16, large_value).has<WebView::StorageOperationError>());

    // A different storage key has its own quota.
    EXPECT(jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://other.example"_string, "a"_utf16, large_value).has<Optional<Utf16String>>());
}

// Access times have microsecond resolution, so a moment "after" the last write needs a pause on both sides.
static UnixDateTime a_moment_later()
{
    MUST(Core::System::sleep_ms(2));
    auto since = UnixDateTime::now();
    MUST(Core::System::sleep_ms(2));
    return since;
}

TEST_CASE(set_emits_once_per_change)
{
    auto jar = WebView::StorageJar::create();
    Vector<WebView::StorageChange> changes;
    jar->on_change = [&changes](WebView::StorageChange const& change) { changes.append(change); };

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16, "1"_utf16);
    EXPECT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].type, WebView::StorageChange::Type::Set);
    EXPECT_EQ(changes[0].storage_endpoint, WebView::StorageEndpointType::LocalStorage);
    EXPECT_EQ(changes[0].storage_key, "https://example.com"_string);
    EXPECT_EQ(changes[0].key, Optional<Utf16String> { "a"_utf16 });
    EXPECT_EQ(changes[0].old_value, Optional<Utf16String> {});
    EXPECT_EQ(changes[0].new_value, Optional<Utf16String> { "1"_utf16 });

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16, "1"_utf16);
    EXPECT_EQ(changes.size(), 1u);

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16, "2"_utf16);
    EXPECT_EQ(changes.size(), 2u);
    EXPECT_EQ(changes[1].old_value, Optional<Utf16String> { "1"_utf16 });
    EXPECT_EQ(changes[1].new_value, Optional<Utf16String> { "2"_utf16 });

    // A refused write changes nothing, so it reports nothing.
    auto too_large = Utf16String::repeated('x', Web::StorageAPI::StorageEndpoint::LOCAL_STORAGE_QUOTA);
    EXPECT(jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "b"_utf16, too_large).has<WebView::StorageOperationError>());
    EXPECT_EQ(changes.size(), 2u);
}

TEST_CASE(remove_emits_only_for_existing)
{
    auto jar = WebView::StorageJar::create();
    Vector<WebView::StorageChange> changes;
    jar->on_change = [&changes](WebView::StorageChange const& change) { changes.append(change); };

    jar->remove_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16);
    EXPECT_EQ(changes.size(), 0u);

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16, "1"_utf16);
    jar->remove_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16);
    EXPECT_EQ(changes.size(), 2u);
    EXPECT_EQ(changes[1].type, WebView::StorageChange::Type::Removed);
    EXPECT_EQ(changes[1].key, Optional<Utf16String> { "a"_utf16 });
    EXPECT_EQ(changes[1].old_value, Optional<Utf16String> { "1"_utf16 });
    EXPECT_EQ(changes[1].new_value, Optional<Utf16String> {});
}

TEST_CASE(clear_emits_only_when_nonempty)
{
    auto jar = WebView::StorageJar::create();
    Vector<WebView::StorageChange> changes;
    jar->on_change = [&changes](WebView::StorageChange const& change) { changes.append(change); };

    jar->clear_storage_key(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string);
    EXPECT_EQ(changes.size(), 0u);

    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16, "1"_utf16);
    jar->clear_storage_key(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string);
    EXPECT_EQ(changes.size(), 2u);
    EXPECT_EQ(changes[1].type, WebView::StorageChange::Type::Cleared);
    EXPECT_EQ(changes[1].storage_key, "https://example.com"_string);
    EXPECT_EQ(changes[1].key, Optional<Utf16String> {});
}

TEST_CASE(remove_items_accessed_since_emits_reset_per_affected_bottle)
{
    auto jar = WebView::StorageJar::create();
    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://a.example"_string, "k"_utf16, "1"_utf16);
    jar->set_item(WebView::StorageEndpointType::LocalStorage, "https://b.example"_string, "k"_utf16, "2"_utf16);
    jar->set_item(WebView::StorageEndpointType::SessionStorage, "https://b.example"_string, "k"_utf16, "3"_utf16);

    auto since = a_moment_later();
    jar->mark_accessed(WebView::StorageEndpointType::LocalStorage, "https://b.example"_string);

    Vector<WebView::StorageChange> changes;
    jar->on_change = [&changes](WebView::StorageChange const& change) { changes.append(change); };
    jar->remove_items_accessed_since(since);

    EXPECT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].type, WebView::StorageChange::Type::Reset);
    EXPECT_EQ(changes[0].storage_endpoint, WebView::StorageEndpointType::LocalStorage);
    EXPECT_EQ(changes[0].storage_key, "https://b.example"_string);
    EXPECT_EQ(jar->get_item(WebView::StorageEndpointType::LocalStorage, "https://a.example"_string, "k"_utf16), Optional<Utf16String> { "1"_utf16 });
    EXPECT_EQ(jar->get_item(WebView::StorageEndpointType::LocalStorage, "https://b.example"_string, "k"_utf16), Optional<Utf16String> {});
    EXPECT_EQ(jar->get_item(WebView::StorageEndpointType::SessionStorage, "https://b.example"_string, "k"_utf16), Optional<Utf16String> { "3"_utf16 });
}

static void get_item_does_not_mark_accessed_in(WebView::StorageJar& jar)
{
    jar.set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "k"_utf16, "1"_utf16);
    auto since = a_moment_later();

    EXPECT_EQ(jar.get_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "k"_utf16), Optional<Utf16String> { "1"_utf16 });
    jar.remove_items_accessed_since(since);
    EXPECT_EQ(jar.get_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "k"_utf16), Optional<Utf16String> { "1"_utf16 });

    jar.mark_accessed(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string);
    jar.remove_items_accessed_since(since);
    EXPECT_EQ(jar.get_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "k"_utf16), Optional<Utf16String> {});
}

TEST_CASE(get_item_does_not_mark_accessed_transient)
{
    auto jar = WebView::StorageJar::create();
    get_item_does_not_mark_accessed_in(*jar);
}

TEST_CASE(get_item_does_not_mark_accessed_persisted)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database)), Database::MigrationOutcome::Success);
    auto jar = TRY_OR_FAIL(WebView::StorageJar::create(*database));
    get_item_does_not_mark_accessed_in(*jar);
}

static void bottle_usage_is_per_endpoint_in(WebView::StorageJar& jar)
{
    jar.set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "key"_utf16, "value"_utf16);
    jar.set_item(WebView::StorageEndpointType::SessionStorage, "https://example.com"_string, "k"_utf16, "\u00e9"_utf16);

    EXPECT_EQ(jar.bottle_usage(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string).value(), 8u);
    EXPECT_EQ(jar.bottle_usage(WebView::StorageEndpointType::SessionStorage, "https://example.com"_string).value(), 3u);
    EXPECT_EQ(jar.bottle_usage(WebView::StorageEndpointType::LocalStorage, "https://other.example"_string).value(), 0u);
    EXPECT_EQ(jar.usage("https://example.com"_string), 11u);
}

TEST_CASE(bottle_usage_is_per_endpoint_transient)
{
    auto jar = WebView::StorageJar::create();
    bottle_usage_is_per_endpoint_in(*jar);
}

TEST_CASE(bottle_usage_is_per_endpoint_persisted)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database)), Database::MigrationOutcome::Success);
    auto jar = TRY_OR_FAIL(WebView::StorageJar::create(*database));
    bottle_usage_is_per_endpoint_in(*jar);
}

static void get_all_items_returns_every_pair_in(WebView::StorageJar& jar)
{
    jar.set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "a"_utf16, "1"_utf16);
    jar.set_item(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string, "b"_utf16, "2"_utf16);
    jar.set_item(WebView::StorageEndpointType::SessionStorage, "https://example.com"_string, "c"_utf16, "3"_utf16);

    auto items = jar.get_all_items(WebView::StorageEndpointType::LocalStorage, "https://example.com"_string).release_value();
    EXPECT_EQ(items.size(), 2u);
    HashMap<Utf16String, Utf16String> by_key;
    for (auto const& item : items)
        by_key.set(item.key, item.value);
    EXPECT_EQ(by_key.get("a"_utf16), Optional<Utf16String> { "1"_utf16 });
    EXPECT_EQ(by_key.get("b"_utf16), Optional<Utf16String> { "2"_utf16 });
    EXPECT(jar.get_all_items(WebView::StorageEndpointType::LocalStorage, "https://other.example"_string).value().is_empty());
}

TEST_CASE(get_all_items_returns_every_pair_transient)
{
    auto jar = WebView::StorageJar::create();
    get_all_items_returns_every_pair_in(*jar);
}

TEST_CASE(get_all_items_returns_every_pair_persisted)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database)), Database::MigrationOutcome::Success);
    auto jar = TRY_OR_FAIL(WebView::StorageJar::create(*database));
    get_all_items_returns_every_pair_in(*jar);
}

TEST_CASE(session_storage_snapshot_round_trips_all_shelves_and_utf16_code_units)
{
    auto source = WebView::StorageJar::create();
    char16_t value_with_lone_surrogate[] { u'A', 0xd800 };
    auto lone_surrogate = Utf16String::from_utf16({ value_with_lone_surrogate, 2 });
    source->set_item(WebView::StorageEndpointType::SessionStorage, "https://b.example"_string, "z"_utf16, lone_surrogate);
    source->set_item(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string, "a"_utf16, "value"_utf16);
    source->set_item(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string, "b"_utf16, "second"_utf16);

    auto snapshot = TRY_OR_FAIL(source->snapshot_session_storage());
    EXPECT_EQ(snapshot.digest, session_snapshot_digest(snapshot.payload.bytes()));

    auto restored = TRY_OR_FAIL(WebView::StorageJar::create_from_session_storage_snapshot(snapshot));
    EXPECT_EQ(TRY_OR_FAIL(restored->get_all_items(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string)).size(), 2u);
    EXPECT_EQ(restored->get_item(WebView::StorageEndpointType::SessionStorage, "https://a.example"_string, "b"_utf16), Optional<Utf16String> { "second"_utf16 });
    auto restored_surrogate = restored->get_item(WebView::StorageEndpointType::SessionStorage, "https://b.example"_string, "z"_utf16);
    EXPECT(restored_surrogate.has_value());
    EXPECT_EQ(restored_surrogate->utf16_view().length_in_code_units(), 2u);
    EXPECT_EQ(restored_surrogate->utf16_view().utf16_span()[1], 0xd800);
}

TEST_CASE(session_storage_snapshot_round_trips_exact_timestamp_boundaries)
{
    auto source = WebView::StorageJar::create();
    auto storage_key = "https://timestamps.example"_string;
    Vector<Utf16String> keys { "earliest"_utf16, "negative-fraction"_utf16, "epoch"_utf16, "subsecond"_utf16, "latest"_utf16 };
    Vector<UnixDateTime> timestamps {
        UnixDateTime::earliest(),
        unix_time(-2, 999'999'999),
        UnixDateTime::epoch(),
        unix_time(0, 1),
        UnixDateTime::latest(),
    };
    for (size_t index = 0; index < keys.size(); ++index) {
        source->set_item(WebView::StorageEndpointType::SessionStorage, storage_key, keys[index], "value"_utf16);
        WebView::StorageJarTestAccess::set_last_access_time(*source, storage_key, keys[index], timestamps[index]);
    }

    auto snapshot = TRY_OR_FAIL(source->snapshot_session_storage());
    EXPECT_EQ(read_u32_le_for_test(snapshot.payload, first_session_timestamp_offset(snapshot.payload) + sizeof(i64)), 0u);
    auto restored = TRY_OR_FAIL(WebView::StorageJar::create_from_session_storage_snapshot(snapshot));
    for (size_t index = 0; index < keys.size(); ++index) {
        auto original = WebView::StorageJarTestAccess::last_access_time(*source, storage_key, keys[index]).offset_to_epoch().to_timespec();
        auto round_tripped = WebView::StorageJarTestAccess::last_access_time(*restored, storage_key, keys[index]).offset_to_epoch().to_timespec();
        EXPECT_EQ(round_tripped.tv_sec, original.tv_sec);
        EXPECT_EQ(round_tripped.tv_nsec, original.tv_nsec);
    }
}

TEST_CASE(session_storage_clear_since_keeps_the_same_subset_before_and_after_snapshot_hydration)
{
    auto source = WebView::StorageJar::create();
    auto storage_key = "https://clear-since.example"_string;
    auto before_key = "before"_utf16;
    auto equal_key = "equal"_utf16;
    auto after_key = "after"_utf16;
    source->set_item(WebView::StorageEndpointType::SessionStorage, storage_key, before_key, "1"_utf16);
    source->set_item(WebView::StorageEndpointType::SessionStorage, storage_key, equal_key, "2"_utf16);
    source->set_item(WebView::StorageEndpointType::SessionStorage, storage_key, after_key, "3"_utf16);
    WebView::StorageJarTestAccess::set_last_access_time(*source, storage_key, before_key, unix_time(-1, 999'999'999));
    WebView::StorageJarTestAccess::set_last_access_time(*source, storage_key, equal_key, unix_time(0, 0));
    WebView::StorageJarTestAccess::set_last_access_time(*source, storage_key, after_key, unix_time(0, 1));

    auto snapshot = TRY_OR_FAIL(source->snapshot_session_storage());
    auto restored = TRY_OR_FAIL(WebView::StorageJar::create_from_session_storage_snapshot(snapshot));
    auto since = UnixDateTime::epoch();
    source->remove_items_accessed_since(since);
    restored->remove_items_accessed_since(since);

    for (auto* jar : { source.ptr(), restored.ptr() }) {
        EXPECT_EQ(jar->get_item(WebView::StorageEndpointType::SessionStorage, storage_key, before_key), Optional<Utf16String> { "1"_utf16 });
        EXPECT(!jar->get_item(WebView::StorageEndpointType::SessionStorage, storage_key, equal_key).has_value());
        EXPECT(!jar->get_item(WebView::StorageEndpointType::SessionStorage, storage_key, after_key).has_value());
    }
}

TEST_CASE(session_storage_snapshot_is_deterministic_across_insertion_order)
{
    auto first = WebView::StorageJar::create();
    auto second = WebView::StorageJar::create();

    first->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "b"_utf16, "2"_utf16);
    first->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "a"_utf16, "1"_utf16);
    second->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "a"_utf16, "1"_utf16);
    second->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "b"_utf16, "2"_utf16);
    auto first_a_time = unix_time(-2, 999'999'999);
    auto first_b_time = unix_time(10, 20);
    WebView::StorageJarTestAccess::set_last_access_time(*first, "https://example.test"_string, "a"_utf16, first_a_time);
    WebView::StorageJarTestAccess::set_last_access_time(*first, "https://example.test"_string, "b"_utf16, first_b_time);
    WebView::StorageJarTestAccess::set_last_access_time(*second, "https://example.test"_string, "a"_utf16, first_a_time);
    WebView::StorageJarTestAccess::set_last_access_time(*second, "https://example.test"_string, "b"_utf16, first_b_time);

    auto first_snapshot = TRY_OR_FAIL(first->snapshot_session_storage());
    auto second_snapshot = TRY_OR_FAIL(second->snapshot_session_storage());
    EXPECT_EQ(first_snapshot.payload, second_snapshot.payload);
    EXPECT_EQ(first_snapshot.digest, second_snapshot.digest);
}

TEST_CASE(session_storage_snapshot_round_trips_empty_utf16_key_and_value)
{
    auto source = WebView::StorageJar::create();
    auto const& storage_key = "https://empty-strings.example"_string;
    source->set_item(WebView::StorageEndpointType::SessionStorage, storage_key, ""_utf16, "value for empty key"_utf16);
    source->set_item(WebView::StorageEndpointType::SessionStorage, storage_key, "empty-value"_utf16, ""_utf16);

    auto snapshot = TRY_OR_FAIL(source->snapshot_session_storage());
    auto restored = TRY_OR_FAIL(WebView::StorageJar::create_from_session_storage_snapshot(snapshot));
    auto round_tripped = TRY_OR_FAIL(restored->snapshot_session_storage());
    EXPECT_EQ(round_tripped.payload, snapshot.payload);
    EXPECT_EQ(round_tripped.digest, snapshot.digest);
    EXPECT_EQ(restored->get_item(WebView::StorageEndpointType::SessionStorage, storage_key, ""_utf16), Optional<Utf16String> { "value for empty key"_utf16 });
    EXPECT_EQ(restored->get_item(WebView::StorageEndpointType::SessionStorage, storage_key, "empty-value"_utf16), Optional<Utf16String> { ""_utf16 });
}

TEST_CASE(session_storage_snapshot_rejects_persisted_and_non_session_jars)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    EXPECT_EQ(TRY_OR_FAIL(WebView::StorageJar::migrate_schema(*database)), Database::MigrationOutcome::Success);
    auto persisted = TRY_OR_FAIL(WebView::StorageJar::create(*database));
    persisted->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "key"_utf16, "value"_utf16);
    EXPECT(persisted->snapshot_session_storage().is_error());
    EXPECT_EQ(persisted->get_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "key"_utf16), Optional<Utf16String> { "value"_utf16 });

    auto mixed = WebView::StorageJar::create();
    mixed->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "session"_utf16, "kept"_utf16);
    mixed->set_item(WebView::StorageEndpointType::LocalStorage, "https://example.test"_string, "local"_utf16, "private"_utf16);
    EXPECT(mixed->snapshot_session_storage().is_error());
    EXPECT_EQ(mixed->get_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "session"_utf16), Optional<Utf16String> { "kept"_utf16 });
    EXPECT_EQ(mixed->get_item(WebView::StorageEndpointType::LocalStorage, "https://example.test"_string, "local"_utf16), Optional<Utf16String> { "private"_utf16 });
}

TEST_CASE(session_storage_snapshot_rejects_digest_mismatch_and_noncanonical_duplicate_items)
{
    auto source = WebView::StorageJar::create();
    source->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "a"_utf16, "1"_utf16);
    source->set_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "b"_utf16, "2"_utf16);
    auto valid = TRY_OR_FAIL(source->snapshot_session_storage());

    auto mismatched = valid;
    mismatched.payload[0] ^= 1;
    EXPECT(WebView::StorageJar::create_from_session_storage_snapshot(mismatched).is_error());

    auto duplicate = valid;
    size_t offset = 12;
    auto storage_key_length = read_u32_le_for_test(duplicate.payload, offset);
    offset += sizeof(u32) + storage_key_length;
    EXPECT_EQ(read_u32_le_for_test(duplicate.payload, offset), 2u);
    offset += sizeof(u32);
    auto first_key_length = read_u32_le_for_test(duplicate.payload, offset);
    offset += sizeof(u32) + first_key_length * sizeof(u16);
    auto first_value_length = read_u32_le_for_test(duplicate.payload, offset);
    offset += sizeof(u32) + first_value_length * sizeof(u16);
    offset += sizeof(i64) + sizeof(u32);
    auto second_key_length_offset = offset;
    EXPECT_EQ(read_u32_le_for_test(duplicate.payload, second_key_length_offset), 1u);
    offset += sizeof(u32);
    duplicate.payload[offset] = 'a';
    duplicate.payload[offset + 1] = 0;
    refresh_session_snapshot_digest(duplicate);
    EXPECT(WebView::StorageJar::create_from_session_storage_snapshot(duplicate).is_error());

    auto old_version = valid;
    write_u16_le_for_test(old_version.payload, 4, 1);
    refresh_session_snapshot_digest(old_version);
    EXPECT(WebView::StorageJar::create_from_session_storage_snapshot(old_version).is_error());

    auto noncanonical_timestamp = valid;
    auto timestamp_offset = first_session_timestamp_offset(noncanonical_timestamp.payload);
    write_u32_le_for_test(noncanonical_timestamp.payload, timestamp_offset + sizeof(i64), 1'000'000'000);
    refresh_session_snapshot_digest(noncanonical_timestamp);
    EXPECT(WebView::StorageJar::create_from_session_storage_snapshot(noncanonical_timestamp).is_error());

    auto trailing = valid;
    trailing.payload.append(0);
    refresh_session_snapshot_digest(trailing);
    EXPECT(WebView::StorageJar::create_from_session_storage_snapshot(trailing).is_error());

    // Rejected imports never mutate the live source jar.
    EXPECT_EQ(source->get_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "a"_utf16), Optional<Utf16String> { "1"_utf16 });
    EXPECT_EQ(source->get_item(WebView::StorageEndpointType::SessionStorage, "https://example.test"_string, "b"_utf16), Optional<Utf16String> { "2"_utf16 });
}

TEST_CASE(session_storage_snapshot_rejects_over_quota_and_oversized_payloads)
{
    auto source = WebView::StorageJar::create();
    auto maximum_value = Utf16String::repeated('x', Web::StorageAPI::StorageEndpoint::SESSION_STORAGE_QUOTA);
    source->set_item(WebView::StorageEndpointType::SessionStorage, "https://quota.test"_string, ""_utf16, maximum_value);
    auto over_quota = TRY_OR_FAIL(source->snapshot_session_storage());

    size_t value_length_offset = 12;
    value_length_offset += sizeof(u32) + read_u32_le_for_test(over_quota.payload, value_length_offset);
    value_length_offset += sizeof(u32); // item count
    value_length_offset += sizeof(u32); // key length (empty)
    auto value_length = read_u32_le_for_test(over_quota.payload, value_length_offset);
    write_u32_le_for_test(over_quota.payload, value_length_offset, value_length + 1);
    auto timestamp_offset = value_length_offset + sizeof(u32) + static_cast<size_t>(value_length) * sizeof(u16);
    u8 added_code_unit[] { 'x', 0 };
    insert_bytes_for_test(over_quota.payload, timestamp_offset, ReadonlyBytes { added_code_unit, sizeof(added_code_unit) });
    refresh_session_snapshot_digest(over_quota);
    EXPECT(WebView::StorageJar::create_from_session_storage_snapshot(over_quota).is_error());

    auto oversized_payload = TRY_OR_FAIL(ByteBuffer::create_zeroed(WebView::SessionStorageSnapshot::maximum_serialized_bytes + 1));
    WebView::SessionStorageSnapshot oversized { move(oversized_payload), {} };
    EXPECT(WebView::StorageJar::create_from_session_storage_snapshot(oversized).is_error());
    EXPECT_EQ(source->get_item(WebView::StorageEndpointType::SessionStorage, "https://quota.test"_string, ""_utf16)->length_in_code_units(), maximum_value.length_in_code_units());
}

TEST_CASE(session_storage_snapshot_export_preflights_aggregate_size)
{
    auto source = WebView::StorageJar::create();
    auto first_storage_key = "https://a.example"_string;
    auto second_storage_key = "https://b.example"_string;
    // Two single-item shelves have a fixed 12-byte file header and 16 bytes of record headers each.
    auto fixed_size = 12 + 16 + 12 + first_storage_key.bytes().size() + 16 + 12 + second_storage_key.bytes().size();
    auto value_code_units = (WebView::SessionStorageSnapshot::maximum_serialized_bytes - fixed_size) / 2;
    auto first_length = value_code_units / 2;
    auto second_length = value_code_units - first_length;
    auto first_value = Utf16String::repeated('x', first_length);
    auto second_value = Utf16String::repeated('y', second_length);
    source->set_item(WebView::StorageEndpointType::SessionStorage, first_storage_key, ""_utf16, first_value);
    source->set_item(WebView::StorageEndpointType::SessionStorage, second_storage_key, ""_utf16, second_value);

    auto at_limit = TRY_OR_FAIL(source->snapshot_session_storage());
    EXPECT_EQ(at_limit.payload.size(), WebView::SessionStorageSnapshot::maximum_serialized_bytes);

    auto one_over = Utf16String::repeated('y', second_length + 1);
    source->set_item(WebView::StorageEndpointType::SessionStorage, second_storage_key, ""_utf16, one_over);
    EXPECT(source->snapshot_session_storage().is_error());
    EXPECT_EQ(source->get_item(WebView::StorageEndpointType::SessionStorage, first_storage_key, ""_utf16)->length_in_code_units(), first_length);
    EXPECT_EQ(source->get_item(WebView::StorageEndpointType::SessionStorage, second_storage_key, ""_utf16)->length_in_code_units(), second_length + 1);
}
