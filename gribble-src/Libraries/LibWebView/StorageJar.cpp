/*
 * Copyright (c) 2025, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/BitCast.h>
#include <AK/Checked.h>
#include <AK/Hex.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/QuickSort.h>
#include <AK/StdLibExtras.h>
#include <AK/Utf8View.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibDatabase/Database.h>
#include <LibWebView/StorageAreaRegistry.h>
#include <LibWebView/StorageJar.h>

using Web::StorageAPI::quota_for;
using Web::StorageAPI::storage_quota_size;

namespace WebView {

namespace {

static constexpr Array<u8, 4> SESSION_STORAGE_SNAPSHOT_MAGIC { 'L', 'B', 'S', 'S' };
static constexpr size_t SESSION_STORAGE_SNAPSHOT_HEADER_SIZE = 12;
static constexpr size_t MAX_STORAGE_KEY_BYTES = 16 * 1024;

static ErrorOr<size_t> checked_add_size(size_t left, size_t right)
{
    auto sum = Checked<size_t> { left };
    sum.add(right);
    if (sum.has_overflow())
        return Error::from_string_literal("Session storage snapshot size overflow");
    return sum.value();
}

static ErrorOr<size_t> checked_mul_size(size_t left, size_t right)
{
    auto product = Checked<size_t> { left };
    product.mul(right);
    if (product.has_overflow())
        return Error::from_string_literal("Session storage snapshot size overflow");
    return product.value();
}

static u16 read_u16_le(ReadonlyBytes bytes, size_t offset)
{
    return static_cast<u16>(bytes[offset]) | static_cast<u16>(static_cast<u16>(bytes[offset + 1]) << 8);
}

static u32 read_u32_le(ReadonlyBytes bytes, size_t offset)
{
    return static_cast<u32>(bytes[offset])
        | (static_cast<u32>(bytes[offset + 1]) << 8)
        | (static_cast<u32>(bytes[offset + 2]) << 16)
        | (static_cast<u32>(bytes[offset + 3]) << 24);
}

static u64 read_u64_le(ReadonlyBytes bytes, size_t offset)
{
    u64 value = 0;
    for (size_t i = 0; i < sizeof(value); ++i)
        value |= static_cast<u64>(bytes[offset + i]) << (i * 8);
    return value;
}

static void write_u16_le(Bytes bytes, size_t& offset, u16 value)
{
    bytes[offset++] = static_cast<u8>(value);
    bytes[offset++] = static_cast<u8>(value >> 8);
}

static void write_u32_le(Bytes bytes, size_t& offset, u32 value)
{
    for (size_t i = 0; i < sizeof(value); ++i)
        bytes[offset++] = static_cast<u8>(value >> (i * 8));
}

static void write_u64_le(Bytes bytes, size_t& offset, u64 value)
{
    for (size_t i = 0; i < sizeof(value); ++i)
        bytes[offset++] = static_cast<u8>(value >> (i * 8));
}

static ErrorOr<UnixDateTime> session_storage_time_from_components(i64 seconds, u32 nanoseconds)
{
    if (nanoseconds >= 1'000'000'000)
        return Error::from_string_literal("Session storage timestamp nanoseconds are not canonical");

    timespec time {};
    if (!AK::is_within_range<decltype(time.tv_sec)>(seconds))
        return Error::from_string_literal("Session storage timestamp seconds are not representable");
    time.tv_sec = static_cast<decltype(time.tv_sec)>(seconds);
    time.tv_nsec = static_cast<decltype(time.tv_nsec)>(nanoseconds);
    auto decoded = UnixDateTime::from_unix_timespec(time);
    auto round_trip = decoded.offset_to_epoch().to_timespec();
    if (round_trip.tv_sec != time.tv_sec || round_trip.tv_nsec != time.tv_nsec)
        return Error::from_string_literal("Session storage timestamp is not exactly representable");
    return decoded;
}

static ErrorOr<void> write_session_storage_time(Bytes output, size_t& offset, UnixDateTime value)
{
    auto time = value.offset_to_epoch().to_timespec();
    if (!AK::is_within_range<i64>(time.tv_sec) || time.tv_nsec < 0 || time.tv_nsec >= 1'000'000'000
        || !AK::is_within_range<u32>(time.tv_nsec))
        return Error::from_string_literal("Session storage timestamp is not representable");
    auto seconds = static_cast<i64>(time.tv_sec);
    auto nanoseconds = static_cast<u32>(time.tv_nsec);
    auto round_trip = session_storage_time_from_components(seconds, nanoseconds);
    if (round_trip.is_error() || round_trip.value() != value)
        return Error::from_string_literal("Session storage timestamp is not exactly representable");
    write_u64_le(output, offset, bit_cast<u64>(seconds));
    write_u32_le(output, offset, nanoseconds);
    return {};
}

static size_t utf16_code_unit_count(Utf16String const& string)
{
    return string.utf16_view().length_in_code_units();
}

static u16 utf16_code_unit_at(Utf16String const& string, size_t index)
{
    auto view = string.utf16_view();
    if (view.has_ascii_storage())
        return static_cast<u8>(view.ascii_span()[index]);
    return view.utf16_span()[index];
}

static void write_utf16_le(Bytes bytes, size_t& offset, Utf16String const& string)
{
    for (size_t i = 0; i < utf16_code_unit_count(string); ++i)
        write_u16_le(bytes, offset, utf16_code_unit_at(string, i));
}

static ErrorOr<u64> utf16_quota_size(ReadonlyBytes little_endian_code_units)
{
    if (little_endian_code_units.size() % 2 != 0)
        return Error::from_string_literal("Malformed UTF-16 session storage field");

    u64 size = 0;
    auto code_unit_count = little_endian_code_units.size() / 2;
    for (size_t i = 0; i < code_unit_count; ++i) {
        auto code_unit = read_u16_le(little_endian_code_units, i * 2);
        u64 increment = 0;
        if (code_unit < 0x80)
            increment = 1;
        else if (code_unit < 0x800)
            increment = 2;
        else if (code_unit >= 0xd800 && code_unit <= 0xdbff && i + 1 < code_unit_count) {
            auto next = read_u16_le(little_endian_code_units, (i + 1) * 2);
            if (next >= 0xdc00 && next <= 0xdfff) {
                increment = 4;
                ++i;
            } else {
                increment = 3;
            }
        } else {
            increment = 3;
        }
        if (size > NumericLimits<u64>::max() - increment)
            return Error::from_string_literal("Session storage quota size overflow");
        size += increment;
    }
    return size;
}

static int compare_u16_le_sequences(ReadonlyBytes left, ReadonlyBytes right)
{
    auto left_count = left.size() / 2;
    auto right_count = right.size() / 2;
    auto common_count = min(left_count, right_count);
    for (size_t i = 0; i < common_count; ++i) {
        auto left_unit = read_u16_le(left, i * 2);
        auto right_unit = read_u16_le(right, i * 2);
        if (left_unit != right_unit)
            return left_unit < right_unit ? -1 : 1;
    }
    if (left_count == right_count)
        return 0;
    return left_count < right_count ? -1 : 1;
}

class SnapshotReader {
public:
    explicit SnapshotReader(ReadonlyBytes bytes)
        : m_bytes(bytes)
    {
    }

    size_t offset() const { return m_offset; }
    bool is_at_end() const { return m_offset == m_bytes.size(); }

    ErrorOr<u32> read_u32()
    {
        TRY(read_bytes(4));
        return read_u32_le(m_bytes, m_offset - 4);
    }

    ErrorOr<i64> read_i64()
    {
        TRY(read_bytes(8));
        return bit_cast<i64>(read_u64_le(m_bytes, m_offset - 8));
    }

    ErrorOr<ReadonlyBytes> read_bytes(size_t count)
    {
        if (count > m_bytes.size() - m_offset)
            return Error::from_string_literal("Truncated session storage snapshot");
        auto result = m_bytes.slice(m_offset, count);
        m_offset += count;
        return result;
    }

private:
    ReadonlyBytes m_bytes;
    size_t m_offset { 0 };
};

struct DecodedShelf {
    String storage_key;
    struct Item {
        StorageItem storage_item;
        UnixDateTime last_access_time;
    };
    Vector<Item> items;
};

static ErrorOr<u64> validate_session_storage_payload(ReadonlyBytes payload)
{
    if (payload.size() < SESSION_STORAGE_SNAPSHOT_HEADER_SIZE || payload.size() > SessionStorageSnapshot::maximum_serialized_bytes)
        return Error::from_string_literal("Session storage snapshot is outside the supported size range");

    SnapshotReader reader { payload };
    auto magic = TRY(reader.read_bytes(SESSION_STORAGE_SNAPSHOT_MAGIC.size()));
    if (__builtin_memcmp(magic.data(), SESSION_STORAGE_SNAPSHOT_MAGIC.data(), SESSION_STORAGE_SNAPSHOT_MAGIC.size()) != 0)
        return Error::from_string_literal("Invalid session storage snapshot magic");
    auto version = TRY(reader.read_bytes(2));
    if (read_u16_le(version, 0) != SessionStorageSnapshot::version)
        return Error::from_string_literal("Unsupported session storage snapshot version");
    auto flags = TRY(reader.read_bytes(2));
    if (read_u16_le(flags, 0) != 0)
        return Error::from_string_literal("Unsupported session storage snapshot flags");

    auto shelf_count = TRY(reader.read_u32());
    if (shelf_count > SessionStorageSnapshot::maximum_shelves)
        return Error::from_string_literal("Too many session storage shelves");

    Optional<ReadonlyBytes> previous_storage_key;
    size_t total_items = 0;
    auto per_storage_key_quota = Web::StorageAPI::quota_for(StorageEndpointType::SessionStorage);
    VERIFY(per_storage_key_quota.has_value());

    for (u32 shelf_index = 0; shelf_index < shelf_count; ++shelf_index) {
        auto storage_key_length = TRY(reader.read_u32());
        if (storage_key_length == 0 || storage_key_length > MAX_STORAGE_KEY_BYTES)
            return Error::from_string_literal("Invalid session storage key length");
        auto storage_key = TRY(reader.read_bytes(storage_key_length));
        auto storage_key_view = StringView { reinterpret_cast<char const*>(storage_key.data()), storage_key.size() };
        if (!Utf8View { storage_key_view }.validate(AllowLonelySurrogates::No))
            return Error::from_string_literal("Session storage key is not valid UTF-8");
        if (previous_storage_key.has_value()) {
            auto previous_view = StringView { reinterpret_cast<char const*>(previous_storage_key->data()), previous_storage_key->size() };
            if (previous_view.compare(storage_key_view) >= 0)
                return Error::from_string_literal("Session storage shelves are duplicated or not canonical");
        }
        previous_storage_key = storage_key;

        auto item_count = TRY(reader.read_u32());
        if (item_count == 0)
            return Error::from_string_literal("Empty session storage shelves are not canonical");
        if (item_count > SessionStorageSnapshot::maximum_items - total_items)
            return Error::from_string_literal("Too many session storage items");
        total_items += item_count;

        u64 shelf_quota_usage = 0;
        Optional<ReadonlyBytes> previous_item_key;
        for (u32 item_index = 0; item_index < item_count; ++item_index) {
            auto key_code_units = TRY(reader.read_u32());
            auto key_byte_count = TRY(checked_mul_size(key_code_units, sizeof(u16)));
            auto key = TRY(reader.read_bytes(key_byte_count));
            if (previous_item_key.has_value() && compare_u16_le_sequences(*previous_item_key, key) >= 0)
                return Error::from_string_literal("Session storage items are duplicated or not canonical");
            previous_item_key = key;

            auto value_code_units = TRY(reader.read_u32());
            auto value_byte_count = TRY(checked_mul_size(value_code_units, sizeof(u16)));
            auto value = TRY(reader.read_bytes(value_byte_count));
            auto timestamp_seconds = TRY(reader.read_i64());
            auto timestamp_nanoseconds = TRY(reader.read_u32());
            (void)TRY(session_storage_time_from_components(timestamp_seconds, timestamp_nanoseconds));

            auto key_quota = TRY(utf16_quota_size(key));
            auto value_quota = TRY(utf16_quota_size(value));
            if (key_quota > *per_storage_key_quota || value_quota > *per_storage_key_quota - key_quota)
                return Error::from_string_literal("Session storage shelf exceeds its quota");
            auto item_quota = key_quota + value_quota;
            if (shelf_quota_usage > *per_storage_key_quota - item_quota)
                return Error::from_string_literal("Session storage shelf exceeds its quota");
            shelf_quota_usage += item_quota;
        }
    }

    if (!reader.is_at_end())
        return Error::from_string_literal("Trailing bytes in session storage snapshot");
    return total_items;
}

static String snapshot_digest(ReadonlyBytes payload)
{
    return MUST(String::from_byte_string(encode_hex(Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, payload).bytes())));
}

static ErrorOr<Vector<DecodedShelf>> decode_session_storage_payload(ReadonlyBytes payload)
{
    (void)TRY(validate_session_storage_payload(payload));
    SnapshotReader reader { payload };
    TRY(reader.read_bytes(8));
    auto shelf_count = TRY(reader.read_u32());

    Vector<DecodedShelf> shelves;
    TRY(shelves.try_ensure_capacity(shelf_count));
    for (u32 shelf_index = 0; shelf_index < shelf_count; ++shelf_index) {
        DecodedShelf shelf;
        auto storage_key_length = TRY(reader.read_u32());
        auto storage_key_bytes = TRY(reader.read_bytes(storage_key_length));
        auto storage_key_view = StringView { reinterpret_cast<char const*>(storage_key_bytes.data()), storage_key_bytes.size() };
        shelf.storage_key = TRY(String::from_utf8(storage_key_view));
        auto item_count = TRY(reader.read_u32());
        TRY(shelf.items.try_ensure_capacity(item_count));
        for (u32 item_index = 0; item_index < item_count; ++item_index) {
            auto read_utf16 = [&](u32 code_unit_count) -> ErrorOr<Utf16String> {
                if (code_unit_count == 0)
                    return Utf16String {};
                auto byte_count = TRY(checked_mul_size(code_unit_count, sizeof(u16)));
                auto encoded_units = TRY(reader.read_bytes(byte_count));
                Vector<char16_t> units;
                TRY(units.try_ensure_capacity(code_unit_count));
                for (u32 i = 0; i < code_unit_count; ++i)
                    TRY(units.try_append(static_cast<char16_t>(read_u16_le(encoded_units, static_cast<size_t>(i) * 2))));
                return Utf16String::from_utf16({ units.data(), units.size() });
            };

            auto key_length = TRY(reader.read_u32());
            auto key = TRY(read_utf16(key_length));
            auto value_length = TRY(reader.read_u32());
            auto value = TRY(read_utf16(value_length));
            auto timestamp_seconds = TRY(reader.read_i64());
            auto timestamp_nanoseconds = TRY(reader.read_u32());
            auto last_access_time = TRY(session_storage_time_from_components(timestamp_seconds, timestamp_nanoseconds));
            TRY(shelf.items.try_append({ { move(key), move(value) }, last_access_time }));
        }
        TRY(shelves.try_append(move(shelf)));
    }
    return shelves;
}

}

static constexpr u32 WEB_STORAGE_SCHEMA_BASELINE_VERSION = 2u;

ErrorOr<Database::MigrationOutcome> StorageJar::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = WEB_STORAGE_SCHEMA_BASELINE_VERSION,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS WebStorage (
                    storage_endpoint INTEGER,
                    storage_key TEXT,
                    bottle_key TEXT,
                    bottle_value TEXT,
                    last_access_time INTEGER,
                    PRIMARY KEY(storage_endpoint, storage_key, bottle_key)
                );
            )#"sv,
        },
    });

    return database.migrate("WebStorage"sv, migrations, mode);
}

ErrorOr<NonnullOwnPtr<StorageJar>> StorageJar::create(Database::Database& database)
{
    Statements statements {};

    statements.get_item = TRY(database.prepare_statement("SELECT bottle_value FROM WebStorage WHERE storage_endpoint = ? AND storage_key = ? AND bottle_key = ?;"sv));
    statements.set_item = TRY(database.prepare_statement("INSERT OR REPLACE INTO WebStorage (storage_endpoint, storage_key, bottle_key, bottle_value, last_access_time) VALUES (?, ?, ?, ?, ?);"sv));
    statements.delete_item = TRY(database.prepare_statement("DELETE FROM WebStorage WHERE storage_endpoint = ? AND storage_key = ? AND bottle_key = ?;"sv));
    statements.delete_items_accessed_since = TRY(database.prepare_statement("DELETE FROM WebStorage WHERE last_access_time >= ?;"sv));
    statements.bottles_accessed_since = TRY(database.prepare_statement("SELECT DISTINCT storage_endpoint, storage_key FROM WebStorage WHERE last_access_time >= ?;"sv));
    statements.mark_accessed = TRY(database.prepare_statement("UPDATE WebStorage SET last_access_time = ? WHERE storage_endpoint = ? AND storage_key = ?;"sv));
    statements.clear = TRY(database.prepare_statement("DELETE FROM WebStorage WHERE storage_endpoint = ? AND storage_key = ?;"sv));
    statements.get_keys = TRY(database.prepare_statement("SELECT bottle_key FROM WebStorage WHERE storage_endpoint = ? AND storage_key = ?;"sv));
    statements.get_items = TRY(database.prepare_statement("SELECT bottle_key, bottle_value FROM WebStorage WHERE storage_endpoint = ? AND storage_key = ?;"sv));
    statements.calculate_size_excluding_bottle_key = TRY(database.prepare_statement("SELECT COALESCE(SUM(OCTET_LENGTH(bottle_key) + OCTET_LENGTH(bottle_value)), 0) FROM WebStorage WHERE storage_endpoint = ? AND storage_key = ? AND bottle_key != ?;"sv));
    statements.calculate_size = TRY(database.prepare_statement("SELECT COALESCE(SUM(COALESCE(OCTET_LENGTH(bottle_key), 0) + COALESCE(OCTET_LENGTH(bottle_value), 0)), 0) FROM WebStorage WHERE storage_key = ?;"sv));
    statements.calculate_bottle_size = TRY(database.prepare_statement("SELECT COALESCE(SUM(COALESCE(OCTET_LENGTH(bottle_key), 0) + COALESCE(OCTET_LENGTH(bottle_value), 0)), 0) FROM WebStorage WHERE storage_endpoint = ? AND storage_key = ?;"sv));
    statements.estimate_storage_size_accessed_since = TRY(database.prepare_statement("SELECT COALESCE(SUM(COALESCE(OCTET_LENGTH(storage_key), 0) + COALESCE(OCTET_LENGTH(bottle_key), 0) + COALESCE(OCTET_LENGTH(bottle_value), 0)), 0) FROM WebStorage WHERE last_access_time >= ?;"sv));

    statements.storage_keys_in_range = TRY(database.prepare_statement("SELECT DISTINCT storage_key FROM WebStorage WHERE storage_endpoint = ? AND storage_key >= ? AND storage_key < ?;"sv));

    return adopt_own(*new StorageJar { PersistedStorage { database, statements } });
}

NonnullOwnPtr<StorageJar> StorageJar::create()
{
    return adopt_own(*new StorageJar { OptionalNone {} });
}

StorageJar::StorageJar(Optional<PersistedStorage> persisted_storage)
    : m_persisted_storage(move(persisted_storage))
{
}

StorageJar::~StorageJar()
{
    StorageAreaRegistry::the().remove_areas_of({}, *this);
}

void StorageJar::notify(StorageChange const& change)
{
    // The registry hears of every change to every jar, by construction: nothing installed and nothing to forget.
    StorageAreaRegistry::the().did_change({}, *this, change);
    if (on_change)
        on_change(change);
}

Optional<Utf16String> StorageJar::get_item(StorageEndpointType storage_endpoint, String const& storage_key, Utf16String const& bottle_key)
{
    StorageLocation storage_location { storage_endpoint, storage_key, bottle_key };

    if (!m_persisted_storage.has_value())
        return m_transient_storage.get_item(storage_location);
    auto item = m_persisted_storage->get_item(storage_location);
    if (item.is_error()) {
        m_persisted_storage->warn_of_failure("read"sv, item.error());
        return {};
    }
    return item.release_value();
}

ErrorOr<Vector<StorageItem>> StorageJar::get_all_items(StorageEndpointType storage_endpoint, String const& storage_key)
{
    if (!m_persisted_storage.has_value())
        return m_transient_storage.get_items(storage_endpoint, storage_key);
    auto items = m_persisted_storage->get_items(storage_endpoint, storage_key);
    if (items.is_error())
        m_persisted_storage->warn_of_failure("read"sv, items.error());
    return items;
}

StorageSetResult StorageJar::set_item(StorageEndpointType storage_endpoint, String const& storage_key, Utf16String const& bottle_key, Utf16String const& bottle_value)
{
    StorageLocation storage_location { storage_endpoint, storage_key, bottle_key };

    auto result = m_persisted_storage.has_value()
        ? m_persisted_storage->set_item(storage_location, bottle_value)
        : m_transient_storage.set_item(storage_location, bottle_value);

    // A refused write and a write of the value already there change nothing, so neither is reported.
    if (auto const* old_value = result.get_pointer<Optional<Utf16String>>(); old_value && *old_value != bottle_value)
        notify({ StorageChange::Type::Set, storage_endpoint, storage_key, bottle_key, *old_value, bottle_value });
    return result;
}

bool StorageJar::remove_item(StorageEndpointType storage_endpoint, String const& storage_key, Utf16String const& key)
{
    StorageLocation storage_location { storage_endpoint, storage_key, key };
    Optional<Utf16String> old_value;
    if (m_persisted_storage.has_value()) {
        auto removal = [&]() -> ErrorOr<void> {
            old_value = TRY(m_persisted_storage->get_item(storage_location));
            if (old_value.has_value())
                TRY(m_persisted_storage->delete_item(storage_location));
            return {};
        }();
        if (removal.is_error()) {
            warnln("Unable to remove an item of the Web Storage of {}: {}", storage_key, removal.error());
            return false;
        }
    } else {
        old_value = m_transient_storage.get_item(storage_location);
        if (old_value.has_value())
            m_transient_storage.delete_item(storage_location);
    }

    if (old_value.has_value())
        notify({ StorageChange::Type::Removed, storage_endpoint, storage_key, key, move(old_value), {} });
    return true;
}

void StorageJar::remove_items_accessed_since(UnixDateTime since)
{
    Vector<StorageBottleLocation> affected_bottles;
    if (m_persisted_storage.has_value()) {
        auto result = m_persisted_storage->delete_items_accessed_since(since);
        if (result.is_error())
            warnln("Unable to remove the Web Storage items accessed of late: {}", result.error());
        else
            affected_bottles = result.release_value();
    } else {
        affected_bottles = m_transient_storage.delete_items_accessed_since(since);
    }

    for (auto const& bottle : affected_bottles)
        notify({ StorageChange::Type::Reset, bottle.storage_endpoint, bottle.storage_key, {}, {}, {} });
}

bool StorageJar::clear_storage_key(StorageEndpointType storage_endpoint, String const& storage_key)
{
    auto had_items = true;
    if (m_persisted_storage.has_value()) {
        // NB: A clear that failed keeps the items and says so, so that nobody takes them for gone. Like every removal
        //     that failed, it is logged each time.
        auto clear = [&]() -> ErrorOr<void> {
            had_items = !TRY(m_persisted_storage->get_keys(storage_endpoint, storage_key)).is_empty();
            if (had_items)
                TRY(m_persisted_storage->clear(storage_endpoint, storage_key));
            return {};
        }();
        if (clear.is_error()) {
            warnln("Unable to clear the Web Storage of {}: {}", storage_key, clear.error());
            return false;
        }
    } else {
        had_items = !m_transient_storage.get_keys(storage_endpoint, storage_key).is_empty();
        m_transient_storage.clear(storage_endpoint, storage_key);
    }

    if (had_items)
        notify({ StorageChange::Type::Cleared, storage_endpoint, storage_key, {}, {}, {} });
    return true;
}

void StorageJar::mark_accessed(StorageEndpointType storage_endpoint, String const& storage_key)
{
    if (!m_persisted_storage.has_value()) {
        m_transient_storage.mark_accessed(storage_endpoint, storage_key);
        return;
    }
    // NB: The access time only decides what clearing recent data removes, so the items stay usable without it.
    if (auto result = m_persisted_storage->mark_accessed(storage_endpoint, storage_key); result.is_error())
        m_persisted_storage->warn_of_failure("mark as accessed"sv, result.error());
}

u64 StorageJar::usage(String const& storage_key)
{
    if (!m_persisted_storage.has_value())
        return m_transient_storage.usage(storage_key);
    auto usage = m_persisted_storage->usage(storage_key);
    if (usage.is_error()) {
        m_persisted_storage->warn_of_failure("read"sv, usage.error());
        return 0;
    }
    return usage.value();
}

ErrorOr<u64> StorageJar::bottle_usage(StorageEndpointType storage_endpoint, String const& storage_key)
{
    if (!m_persisted_storage.has_value())
        return m_transient_storage.bottle_usage(storage_endpoint, storage_key);
    auto usage = m_persisted_storage->bottle_usage(storage_endpoint, storage_key);
    if (usage.is_error())
        m_persisted_storage->warn_of_failure("read"sv, usage.error());
    return usage;
}

Requests::CacheSizes StorageJar::estimate_storage_size_accessed_since(UnixDateTime since) const
{
    if (!m_persisted_storage.has_value())
        return m_transient_storage.estimate_storage_size_accessed_since(since);
    auto sizes = m_persisted_storage->estimate_storage_size_accessed_since(since);
    if (sizes.is_error()) {
        m_persisted_storage->warn_of_failure("read"sv, sizes.error());
        return {};
    }
    return sizes.value();
}

void StorageJar::clone_from(StorageJar const& other)
{
    VERIFY(!m_persisted_storage.has_value());
    VERIFY(!other.m_persisted_storage.has_value());
    m_transient_storage = other.m_transient_storage;
}

ErrorOr<SessionStorageSnapshot> StorageJar::snapshot_session_storage() const
{
    if (m_persisted_storage.has_value())
        return Error::from_string_literal("Persisted storage jars cannot be snapshotted as sessionStorage");
    return m_transient_storage.snapshot_session_storage();
}

ErrorOr<NonnullOwnPtr<StorageJar>> StorageJar::create_from_session_storage_snapshot(SessionStorageSnapshot const& snapshot)
{
    auto transient_storage = TRY(TransientStorage::create_from_session_storage_snapshot(snapshot));
    auto jar = StorageJar::create();
    jar->m_transient_storage = move(transient_storage);
    return jar;
}

Optional<Utf16String> StorageJar::TransientStorage::get_item(StorageLocation const& key)
{
    auto bottle = m_bottles.get({ key.storage_endpoint, key.storage_key });
    if (!bottle.has_value())
        return {};

    if (auto entry = bottle->items.get(key.bottle_key); entry.has_value())
        return entry->value;

    return {};
}

Vector<StorageItem> StorageJar::TransientStorage::get_items(StorageEndpointType storage_endpoint, String const& storage_key)
{
    Vector<StorageItem> items;
    auto bottle = m_bottles.get({ storage_endpoint, storage_key });
    if (!bottle.has_value())
        return items;

    items.ensure_capacity(bottle->items.size());
    for (auto const& [bottle_key, entry] : bottle->items)
        items.unchecked_append({ bottle_key, entry.value });
    return items;
}

bool StorageJar::TransientStorage::contains_only_session_storage() const
{
    return all_of(m_bottles, [](auto const& entry) {
        return entry.key.storage_endpoint == StorageEndpointType::SessionStorage;
    });
}

ErrorOr<SessionStorageSnapshot> StorageJar::TransientStorage::snapshot_session_storage() const
{
    if (!contains_only_session_storage())
        return Error::from_string_literal("Storage jar contains non-session storage");

    struct ShelfReference {
        String const* storage_key;
        Bottle const* bottle;
    };

    size_t shelf_count = 0;
    size_t item_count = 0;
    size_t serialized_size = SESSION_STORAGE_SNAPSHOT_HEADER_SIZE;
    auto per_storage_key_quota = Web::StorageAPI::quota_for(StorageEndpointType::SessionStorage);
    VERIFY(per_storage_key_quota.has_value());

    // Preflight the complete structure and byte size before allocating the reference list or encoded payload.
    for (auto const& [location, bottle] : m_bottles) {
        if (bottle.items.is_empty())
            continue;
        auto storage_key_size = location.storage_key.bytes().size();
        if (storage_key_size == 0 || storage_key_size > MAX_STORAGE_KEY_BYTES || !AK::is_within_range<u32>(storage_key_size))
            return Error::from_string_literal("Invalid session storage key length");
        if (bottle.items.size() > SessionStorageSnapshot::maximum_items - item_count)
            return Error::from_string_literal("Too many session storage items");
        if (++shelf_count > SessionStorageSnapshot::maximum_shelves)
            return Error::from_string_literal("Too many session storage shelves");
        item_count += bottle.items.size();

        auto shelf_record_size = TRY(checked_add_size(sizeof(u32), storage_key_size));
        shelf_record_size = TRY(checked_add_size(shelf_record_size, sizeof(u32)));
        serialized_size = TRY(checked_add_size(serialized_size, shelf_record_size));
        u64 shelf_usage = 0;
        for (auto const& [key, entry] : bottle.items) {
            auto key_length = utf16_code_unit_count(key);
            auto value_length = utf16_code_unit_count(entry.value);
            if (!AK::is_within_range<u32>(key_length) || !AK::is_within_range<u32>(value_length))
                return Error::from_string_literal("Session storage field is too long");
            auto key_bytes = TRY(checked_mul_size(key_length, sizeof(u16)));
            auto value_bytes = TRY(checked_mul_size(value_length, sizeof(u16)));
            auto item_record_size = TRY(checked_add_size(sizeof(u32), key_bytes));
            item_record_size = TRY(checked_add_size(item_record_size, sizeof(u32)));
            item_record_size = TRY(checked_add_size(item_record_size, value_bytes));
            item_record_size = TRY(checked_add_size(item_record_size, sizeof(i64) + sizeof(u32)));
            serialized_size = TRY(checked_add_size(serialized_size, item_record_size));
            auto key_usage = Web::StorageAPI::storage_quota_size(key);
            auto value_usage = Web::StorageAPI::storage_quota_size(entry.value);
            if (key_usage > *per_storage_key_quota || value_usage > *per_storage_key_quota - key_usage)
                return Error::from_string_literal("Session storage shelf exceeds its quota");
            auto item_usage = key_usage + value_usage;
            if (shelf_usage > *per_storage_key_quota - item_usage)
                return Error::from_string_literal("Session storage shelf exceeds its quota");
            shelf_usage += item_usage;
        }
    }

    if (serialized_size > SessionStorageSnapshot::maximum_serialized_bytes)
        return Error::from_string_literal("Session storage snapshot exceeds its size limit");

    Vector<ShelfReference> shelves;
    TRY(shelves.try_ensure_capacity(shelf_count));
    for (auto const& [location, bottle] : m_bottles) {
        if (!bottle.items.is_empty())
            TRY(shelves.try_append({ &location.storage_key, &bottle }));
    }
    quick_sort(shelves, [](auto const& left, auto const& right) { return *left.storage_key < *right.storage_key; });

    auto payload = TRY(ByteBuffer::create_uninitialized(serialized_size));
    auto output = payload.bytes();
    size_t offset = 0;
    for (auto byte : SESSION_STORAGE_SNAPSHOT_MAGIC)
        output[offset++] = byte;
    write_u16_le(output, offset, SessionStorageSnapshot::version);
    write_u16_le(output, offset, 0);
    write_u32_le(output, offset, static_cast<u32>(shelf_count));

    for (auto const& shelf : shelves) {
        auto storage_key_bytes = shelf.storage_key->bytes_as_string_view();
        write_u32_le(output, offset, static_cast<u32>(storage_key_bytes.length()));
        __builtin_memcpy(output.data() + offset, storage_key_bytes.characters_without_null_termination(), storage_key_bytes.length());
        offset += storage_key_bytes.length();

        write_u32_le(output, offset, static_cast<u32>(shelf.bottle->items.size()));
        Vector<Utf16String> item_keys;
        TRY(item_keys.try_ensure_capacity(shelf.bottle->items.size()));
        for (auto const& item : shelf.bottle->items)
            TRY(item_keys.try_append(item.key));
        quick_sort(item_keys);
        for (auto const& key : item_keys) {
            auto entry = shelf.bottle->items.get(key);
            VERIFY(entry.has_value());
            auto key_length = utf16_code_unit_count(key);
            write_u32_le(output, offset, static_cast<u32>(key_length));
            write_utf16_le(output, offset, key);
            auto value_length = utf16_code_unit_count(entry->value);
            write_u32_le(output, offset, static_cast<u32>(value_length));
            write_utf16_le(output, offset, entry->value);
            TRY(write_session_storage_time(output, offset, entry->last_access_time));
        }
    }
    VERIFY(offset == serialized_size);
    auto digest = snapshot_digest(payload.bytes());
    return SessionStorageSnapshot { move(payload), move(digest) };
}

ErrorOr<StorageJar::TransientStorage> StorageJar::TransientStorage::create_from_session_storage_snapshot(SessionStorageSnapshot const& snapshot)
{
    if (snapshot.payload.size() > SessionStorageSnapshot::maximum_serialized_bytes
        || snapshot.digest != snapshot_digest(snapshot.payload.bytes()))
        return Error::from_string_literal("Session storage snapshot identity does not match its payload");

    auto shelves = TRY(decode_session_storage_payload(snapshot.payload.bytes()));
    TransientStorage result;
    for (auto const& shelf : shelves) {
        for (auto const& item : shelf.items) {
            auto set_result = result.set_item({ StorageEndpointType::SessionStorage, shelf.storage_key, item.storage_item.key }, item.storage_item.value);
            if (!set_result.has<Optional<Utf16String>>())
                return Error::from_string_literal("Session storage snapshot violates storage quota");
            auto bottle = result.m_bottles.get({ StorageEndpointType::SessionStorage, shelf.storage_key });
            VERIFY(bottle.has_value());
            auto entry = bottle->items.get(item.storage_item.key);
            VERIFY(entry.has_value());
            entry->last_access_time = item.last_access_time;
        }
    }
    return result;
}

StorageSetResult StorageJar::TransientStorage::set_item(StorageLocation const& key, Utf16String const& value)
{
    auto& bottle = m_bottles.ensure({ key.storage_endpoint, key.storage_key });

    Optional<Utf16String> old_value;
    auto current_size = bottle.usage;

    if (auto entry = bottle.items.get(key.bottle_key); entry.has_value()) {
        old_value = entry->value;
        current_size -= entry->quota_size;
    }

    auto new_size = storage_quota_size(key.bottle_key) + storage_quota_size(value);
    if (auto quota = quota_for(key.storage_endpoint); quota.has_value() && current_size + new_size > *quota)
        return StorageOperationError::QuotaExceededError;

    bottle.items.set(key.bottle_key, { value, UnixDateTime::now(), new_size });
    bottle.usage = current_size + new_size;
    return old_value;
}

void StorageJar::TransientStorage::delete_item(StorageLocation const& key)
{
    auto bottle = m_bottles.get({ key.storage_endpoint, key.storage_key });
    if (!bottle.has_value())
        return;

    if (auto entry = bottle->items.take(key.bottle_key); entry.has_value())
        bottle->usage -= entry->quota_size;
}

Vector<StorageBottleLocation> StorageJar::TransientStorage::delete_items_accessed_since(UnixDateTime since)
{
    Vector<StorageBottleLocation> affected_bottles;
    for (auto& [location, bottle] : m_bottles) {
        auto removed = bottle.items.remove_all_matching([&](auto const&, auto const& entry) {
            if (entry.last_access_time < since)
                return false;
            bottle.usage -= entry.quota_size;
            return true;
        });
        if (removed)
            affected_bottles.append(location);
    }
    return affected_bottles;
}

void StorageJar::TransientStorage::mark_accessed(StorageEndpointType storage_endpoint, String const& storage_key)
{
    auto bottle = m_bottles.get({ storage_endpoint, storage_key });
    if (!bottle.has_value())
        return;

    auto now = UnixDateTime::now();
    for (auto& entry : bottle->items)
        entry.value.last_access_time = now;
}

u64 StorageJar::TransientStorage::bottle_usage(StorageEndpointType storage_endpoint, String const& storage_key)
{
    auto bottle = m_bottles.get({ storage_endpoint, storage_key });
    return bottle.has_value() ? bottle->usage : 0;
}

void StorageJar::TransientStorage::clear(StorageEndpointType storage_endpoint, String const& storage_key)
{
    m_bottles.remove({ storage_endpoint, storage_key });
}

Vector<Utf16String> StorageJar::TransientStorage::get_keys(StorageEndpointType storage_endpoint, String const& storage_key)
{
    auto bottle = m_bottles.get({ storage_endpoint, storage_key });
    if (!bottle.has_value())
        return {};
    return bottle->items.keys();
}

Vector<String> StorageJar::storage_keys_in_range(String const& first, String const& end) const
{
    if (m_persisted_storage.has_value())
        return m_persisted_storage->storage_keys_in_range(first, end);
    return {};
}

Requests::CacheSizes StorageJar::TransientStorage::estimate_storage_size_accessed_since(UnixDateTime since) const
{
    Requests::CacheSizes sizes;

    for (auto const& [location, bottle] : m_bottles) {
        for (auto const& [bottle_key, entry] : bottle.items) {
            auto size = location.storage_key.byte_count() + entry.quota_size;
            sizes.total += size;

            if (entry.last_access_time >= since)
                sizes.since_requested_time += size;
        }
    }

    return sizes;
}

void StorageJar::PersistedStorage::warn_of_failure(StringView operation, Error const& error) const
{
    if (has_warned_of_failure)
        return;
    has_warned_of_failure = true;
    warnln("Web Storage was unable to {} in the profile's database, which may be read-only or full: {}", operation, error);
}

ErrorOr<Optional<Utf16String>> StorageJar::PersistedStorage::get_item(StorageLocation const& key)
{
    Optional<Utf16String> result;

    TRY(database->try_execute_statement(
        statements.get_item,
        [&](auto statement_id) -> ErrorOr<void> {
            result = database->result_column<Utf16String>(statement_id, 0);
            return {};
        },
        to_underlying(key.storage_endpoint),
        key.storage_key,
        key.bottle_key));

    return result;
}

ErrorOr<Vector<StorageItem>> StorageJar::PersistedStorage::get_items(StorageEndpointType storage_endpoint, String const& storage_key)
{
    Vector<StorageItem> items;

    TRY(database->try_execute_statement(
        statements.get_items,
        [&](auto statement_id) -> ErrorOr<void> {
            items.append({ database->result_column<Utf16String>(statement_id, 0), database->result_column<Utf16String>(statement_id, 1) });
            return {};
        },
        to_underlying(storage_endpoint),
        storage_key));

    return items;
}

StorageSetResult StorageJar::PersistedStorage::set_item(StorageLocation const& key, Utf16String const& value)
{
    auto result = [&]() -> ErrorOr<StorageSetResult> {
        auto old_value = TRY(get_item(key));

        size_t current_size = 0;
        TRY(database->try_execute_statement(
            statements.calculate_size_excluding_bottle_key,
            [&](auto statement_id) -> ErrorOr<void> {
                current_size = database->result_column<i64>(statement_id, 0);
                return {};
            },
            to_underlying(key.storage_endpoint),
            key.storage_key,
            key.bottle_key));

        auto new_size = storage_quota_size(key.bottle_key) + storage_quota_size(value);
        if (auto quota = quota_for(key.storage_endpoint); quota.has_value() && current_size + new_size > *quota)
            return StorageSetResult { StorageOperationError::QuotaExceededError };

        TRY(database->try_execute_statement(
            statements.set_item,
            {},
            to_underlying(key.storage_endpoint),
            key.storage_key,
            key.bottle_key,
            value,
            UnixDateTime::now()));

        return StorageSetResult { move(old_value) };
    }();

    // NB: A value that cannot be stored is refused as one over the quota is, as other browsers do.
    if (result.is_error()) {
        warn_of_failure("store an item"sv, result.error());
        return StorageOperationError::QuotaExceededError;
    }
    return result.release_value();
}

ErrorOr<void> StorageJar::PersistedStorage::delete_item(StorageLocation const& key)
{
    return database->try_execute_statement(
        statements.delete_item,
        {},
        to_underlying(key.storage_endpoint),
        key.storage_key,
        key.bottle_key);
}

ErrorOr<Vector<StorageBottleLocation>> StorageJar::PersistedStorage::delete_items_accessed_since(UnixDateTime since)
{
    Vector<StorageBottleLocation> affected_bottles;

    TRY(database->try_execute_statement(
        statements.bottles_accessed_since,
        [&](auto statement_id) -> ErrorOr<void> {
            affected_bottles.append({ static_cast<StorageEndpointType>(database->result_column<i64>(statement_id, 0)), database->result_column<String>(statement_id, 1) });
            return {};
        },
        since));

    TRY(database->try_execute_statement(statements.delete_items_accessed_since, {}, since));
    return affected_bottles;
}

ErrorOr<void> StorageJar::PersistedStorage::mark_accessed(StorageEndpointType storage_endpoint, String const& storage_key)
{
    return database->try_execute_statement(
        statements.mark_accessed,
        {},
        UnixDateTime::now(),
        to_underlying(storage_endpoint),
        storage_key);
}

ErrorOr<u64> StorageJar::PersistedStorage::bottle_usage(StorageEndpointType storage_endpoint, String const& storage_key)
{
    u64 current_size_in_bytes = 0;
    TRY(database->try_execute_statement(
        statements.calculate_bottle_size,
        [&](auto statement_id) -> ErrorOr<void> {
            current_size_in_bytes = static_cast<u64>(database->result_column<i64>(statement_id, 0));
            return {};
        },
        to_underlying(storage_endpoint),
        storage_key));
    return current_size_in_bytes;
}

ErrorOr<void> StorageJar::PersistedStorage::clear(StorageEndpointType storage_endpoint, String const& storage_key)
{
    return database->try_execute_statement(
        statements.clear,
        {},
        to_underlying(storage_endpoint),
        storage_key);
}

ErrorOr<Vector<Utf16String>> StorageJar::PersistedStorage::get_keys(StorageEndpointType storage_endpoint, String const& storage_key)
{
    Vector<Utf16String> keys;

    TRY(database->try_execute_statement(
        statements.get_keys,
        [&](auto statement_id) -> ErrorOr<void> {
            keys.append(database->result_column<Utf16String>(statement_id, 0));
            return {};
        },
        to_underlying(storage_endpoint),
        storage_key));

    return keys;
}

ErrorOr<u64> StorageJar::PersistedStorage::usage(String const& storage_key)
{
    u64 current_size_in_bytes = 0;
    TRY(database->try_execute_statement(
        statements.calculate_size,
        [&](auto statement_id) -> ErrorOr<void> {
            current_size_in_bytes = static_cast<u64>(database->result_column<i64>(statement_id, 0));
            return {};
        },
        storage_key));
    return current_size_in_bytes;
}

ErrorOr<Requests::CacheSizes> StorageJar::PersistedStorage::estimate_storage_size_accessed_since(UnixDateTime since) const
{
    Requests::CacheSizes sizes;

    TRY(database->try_execute_statement(
        statements.estimate_storage_size_accessed_since,
        [&](auto statement_id) -> ErrorOr<void> { sizes.since_requested_time = static_cast<u64>(database->result_column<i64>(statement_id, 0)); return {}; },
        since));

    TRY(database->try_execute_statement(
        statements.estimate_storage_size_accessed_since,
        [&](auto statement_id) -> ErrorOr<void> { sizes.total = static_cast<u64>(database->result_column<i64>(statement_id, 0)); return {}; },
        UnixDateTime::earliest()));

    return sizes;
}

u64 StorageJar::TransientStorage::usage(String const& storage_key)
{
    u64 current_size_in_bytes = 0;
    for (auto const& [location, bottle] : m_bottles) {
        if (location.storage_key == storage_key)
            current_size_in_bytes += bottle.usage;
    }
    return current_size_in_bytes;
}

Vector<String> StorageJar::PersistedStorage::storage_keys_in_range(String const& first, String const& end) const
{
    Vector<String> storage_keys;
    auto result = database->try_execute_statement(
        statements.storage_keys_in_range,
        [&](auto statement_id) -> ErrorOr<void> {
            storage_keys.append(database->result_column<String>(statement_id, 0));
            return {};
        },
        to_underlying(StorageEndpointType::LocalStorage), first, end);
    if (result.is_error())
        warnln("Unable to list the storage keys of Web Storage: {}", result.error());
    return storage_keys;
}

}
