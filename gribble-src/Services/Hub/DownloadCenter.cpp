/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/ByteBuffer.h>
#include <AK/CharacterTypes.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/Random.h>
#include <AK/QuickSort.h>
#include <AK/NumericLimits.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Timer.h>
#include <AK/StringBuilder.h>
#include <Hub/Application.h>
#include <Hub/ConnectionFromUI.h>
#include <Hub/DownloadCenter.h>
#include <Hub/View.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibHTTP/Header.h>
#include <LibURL/Parser.h>
#include <LibURL/Host.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/Profile.h>
#include <LibWebCommon/Downloads/DownloadPlanner.h>
#include <LibWebCommon/Loader/DownloadFilename.h>
#include <LibWebCommon/MimeSniff/MimeType.h>

#ifdef AK_OS_WINDOWS
#    include <filesystem>
#endif

namespace Hub {

static constexpr size_t maximum_persisted_queue_bytes = 32 * 1024 * 1024;
static constexpr size_t maximum_queue_jobs = 10'000;
static constexpr size_t maximum_items_per_enqueue = 10'000;

static JsonObject error_result(StringView message)
{
    JsonObject result;
    result.set("ok"sv, false);
    result.set("error"sv, message);
    return result;
}

static bool destination_exists(StringView path)
{
    return FileSystem::exists(path) || FileSystem::is_link(path);
}

template<typename IsReserved>
static Optional<String> available_numbered_destination(String const& destination, IsReserved is_reserved)
{
    auto path = LexicalPath { destination.bytes_as_string_view() };
    for (u32 suffix = 1; suffix < 10'000; ++suffix) {
        auto filename = Web::numbered_download_filename(path.basename(), suffix);
        auto candidate = LexicalPath::join(path.dirname(), filename);
        if (!destination_exists(candidate.string()) && !is_reserved(candidate.string()))
            return MUST(String::from_utf8(candidate.string().view()));
    }
    return {};
}

template<size_t N>
static JsonObject error_result(char const (&message)[N])
{
    return error_result(StringView { message, N - 1 });
}

static String string_from_path_bytes(ByteString const& bytes)
{
    return MUST(String::from_utf8(bytes.view()));
}

static LexicalPath lexical_path(StringView path)
{
    return LexicalPath { ByteString { path } };
}

static bool is_http_url(URL::URL const& url)
{
    return (url.scheme() == "http"sv || url.scheme() == "https"sv)
        && url.host().has_value()
        && url.username().is_empty()
        && url.password().is_empty();
}

bool DownloadCenter::is_absolute_download_path(StringView path)
{
#ifdef AK_OS_WINDOWS
    return path.length() >= 3 && is_ascii_alpha(path[0]) && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
#else
    return LexicalPath::is_absolute_path(path);
#endif
}

ErrorOr<ByteString> DownloadCenter::canonical_download_directory(StringView path)
{
    if (path.contains('\0'))
        return Error::from_string_literal("Invalid download directory");
#ifdef AK_OS_WINDOWS
    // LexicalPath interprets drive paths as relative. Resolve junctions first
    // and preserve the drive prefix in the slash-separated queue paths.
    if (!is_absolute_download_path(path))
        return Error::from_string_literal("Choose a folder on a local drive");
    std::error_code error;
    auto input = std::u8string_view { reinterpret_cast<char8_t const*>(path.characters_without_null_termination()), path.length() };
    auto canonical = std::filesystem::canonical(input, error);
    if (error)
        return Error::from_string_literal("Cannot resolve download directory");
    auto encoded = canonical.generic_u8string();
    auto result = StringView { reinterpret_cast<char const*>(encoded.data()), encoded.size() };
    // A bare C:/ would become drive-relative C: when joined by LexicalPath.
    if (!is_absolute_download_path(result) || result.length() <= 3)
        return Error::from_string_literal("Choose a subfolder on a local drive");
    return ByteString { result };
#else
    return FileSystem::real_path(path);
#endif
}

bool DownloadCenter::is_safe_relative_path(StringView path)
{
    if (path.is_empty() || path.bytes().size() > 4096 || path.starts_with('/') || path.starts_with('\\') || path.contains('\0'))
        return false;
    while (true) {
        auto slash = path.find('/');
        auto part = slash.has_value() ? path.substring_view(0, *slash) : path;
        if (part.is_empty() || part == "."sv || part == ".."sv || part.ends_with(':'))
            return false;
#ifdef AK_OS_WINDOWS
        if (part.contains(':') || part.ends_with('.') || part.ends_with(' '))
            return false;
#endif
        for (auto ch : part.bytes()) {
            if (ch < 0x20 || ch == 0x7f || ch == '\\')
                return false;
        }
        if (!slash.has_value())
            break;
        path = path.substring_view(*slash + 1);
    }
    return true;
}

static bool is_destination_within_root(StringView root, StringView candidate)
{
    if (candidate == root)
        return true;
    if (root == "/"sv)
        return candidate.starts_with('/') && candidate.length() > 1;
    return candidate.starts_with(root) && candidate.length() > root.length() && candidate[root.length()] == '/';
}

bool DownloadCenter::is_job_destination_still_safe(StringView root, StringView relative_path, StringView expected_destination)
{
    if (!is_safe_relative_path(relative_path))
        return false;
    auto canonical_root = canonical_download_directory(root);
    if (canonical_root.is_error() || !FileSystem::is_directory(canonical_root.value()))
        return false;
    auto expected = LexicalPath::join(canonical_root.value(), relative_path).string();
    if (expected != expected_destination)
        return false;
    auto parent = lexical_path(expected.view()).parent();
    auto canonical_parent = canonical_download_directory(parent.string());
    return !canonical_parent.is_error() && is_destination_within_root(canonical_root.value().view(), canonical_parent.value().view());
}

static String state_for(WebView::FileDownloader::DownloadStatus status)
{
    switch (status) {
    case WebView::FileDownloader::DownloadStatus::InProgress:
        return "running"_string;
    case WebView::FileDownloader::DownloadStatus::Paused:
        return "paused"_string;
    case WebView::FileDownloader::DownloadStatus::Completed:
        return "complete"_string;
    case WebView::FileDownloader::DownloadStatus::Canceled:
        return "canceled"_string;
    case WebView::FileDownloader::DownloadStatus::Failed:
        return "failed"_string;
    }
    VERIFY_NOT_REACHED();
}

static JsonArray json_array_from_strings(Vector<String> const& values)
{
    JsonArray array;
    for (auto const& value : values)
        array.must_append(value);
    return array;
}

static bool is_table_column_id(StringView id)
{
    return id == "file"sv || id == "status"sv || id == "transferred"sv || id == "speed"sv || id == "eta"sv || id == "destination"sv || id == "source"sv;
}

static JsonObject default_table_layout()
{
    JsonObject layout;
    layout.set("version"sv, 1);
    JsonArray order;
    for (auto id : { "file"sv, "status"sv, "transferred"sv, "speed"sv, "eta"sv, "destination"sv, "source"sv })
        order.must_append(id);
    layout.set("order"sv, order);
    layout.set("hidden"sv, JsonArray {});
    layout.set("widths"sv, JsonObject {});
    return layout;
}

static Optional<JsonObject> normalize_table_layout(JsonObject const& input)
{
    if (input.is_empty())
        return default_table_layout();
    if (input.size() > 4)
        return {};
    bool keys_valid = true;
    input.for_each_member([&](String const& key, JsonValue const&) {
        if (key != "version"sv && key != "order"sv && key != "hidden"sv && key != "widths"sv)
            keys_valid = false;
    });
    if (!keys_valid || input.get_integer<u32>("version"sv) != 1u)
        return {};
    auto order = input.get_array("order"sv);
    if (!order.has_value() || order->size() != 7)
        return {};
    JsonArray normalized_order;
    HashTable<String> seen_order;
    for (auto const& value : order->values()) {
        if (!value.is_string())
            return {};
        auto const& id = value.as_string();
        if (!is_table_column_id(id) || seen_order.contains(id))
            return {};
        seen_order.set(id);
        normalized_order.must_append(id);
    }
    if (seen_order.size() != 7)
        return {};

    JsonArray normalized_hidden;
    if (input.has("hidden"sv)) {
        auto hidden = input.get_array("hidden"sv);
        if (!hidden.has_value() || hidden->size() > 7)
            return {};
        HashTable<String> seen_hidden;
        for (auto const& value : hidden->values()) {
            if (!value.is_string())
                return {};
            auto const& id = value.as_string();
            if (!is_table_column_id(id) || id == "file"sv || id == "status"sv || seen_hidden.contains(id))
                return {};
            seen_hidden.set(id);
            normalized_hidden.must_append(id);
        }
    }

    JsonObject normalized_widths;
    if (input.has("widths"sv)) {
        auto widths = input.get_object("widths"sv);
        if (!widths.has_value() || widths->size() > 7)
            return {};
        bool widths_valid = true;
        widths->for_each_member([&](String const& id, JsonValue const& value) {
            if (!is_table_column_id(id)) {
                widths_valid = false;
                return;
            }
            auto width = value.get_integer<u32>();
            if (!width.has_value() || *width < 40 || *width > 1600) {
                widths_valid = false;
                return;
            }
            normalized_widths.set(id, *width);
        });
        if (!widths_valid)
            return {};
    }

    JsonObject normalized;
    normalized.set("version"sv, 1);
    normalized.set("order"sv, move(normalized_order));
    normalized.set("hidden"sv, move(normalized_hidden));
    normalized.set("widths"sv, move(normalized_widths));
    return normalized;
}

static bool bounded_text(StringView value, size_t maximum_bytes)
{
    if (value.bytes().size() > maximum_bytes)
        return false;
    for (auto byte : value.bytes()) {
        if (byte < 0x20 && byte != '\t')
            return false;
        if (byte == 0x7f)
            return false;
    }
    return true;
}

static bool bounded_import_text(StringView value, size_t maximum_bytes, bool allow_newlines = false)
{
    if (value.bytes().size() > maximum_bytes)
        return false;
    for (auto byte : value.bytes()) {
        if ((byte < 0x20 && byte != '\t' && !(allow_newlines && byte == '\n')) || byte == 0x7f)
            return false;
    }
    return true;
}

static Optional<JsonObject> normalize_date_parts(JsonObject const& input)
{
    static constexpr struct {
        StringView key;
        u64 minimum;
        u64 maximum;
        u64 fallback;
    } fields[] = {
        { "y"sv, 1, 9999, 1970 },
        { "m"sv, 1, 12, 1 },
        { "d"sv, 1, 31, 1 },
        { "hh"sv, 0, 23, 0 },
        { "mm"sv, 0, 59, 0 },
        { "ss"sv, 0, 59, 0 },
    };
    JsonObject normalized;
    for (auto const& field : fields) {
        auto value = input.get_integer<u64>(field.key);
        if (input.has(field.key) && (!value.has_value() || *value < field.minimum || *value > field.maximum))
            return {};
        normalized.set(field.key, value.value_or(field.fallback));
    }
    return normalized;
}

static ErrorOr<JsonArray> normalize_presets(JsonArray const& presets)
{
    JsonObject request;
    request.set("operation"sv, "validatePresets"sv);
    request.set("presets"sv, presets);
    auto planned = TRY(Web::Downloads::plan(JsonValue { move(request) }));
    if (!planned.is_object() || !planned.as_object().get_bool("ok"sv).value_or(false))
        return Error::from_string_literal("Preset definitions are invalid");
    auto errors = planned.as_object().get_array("errors"sv);
    if (!errors.has_value() || !errors->is_empty())
        return Error::from_string_literal("One or more preset definitions are invalid");
    auto normalized = planned.as_object().get_array("presets"sv);
    if (!normalized.has_value())
        return Error::from_string_literal("Preset validation returned an invalid result");
    return *normalized;
}

static bool string_array_has_unique_bounded_values(JsonArray const& values, size_t maximum_count, size_t maximum_bytes)
{
    if (values.size() > maximum_count)
        return false;
    HashTable<String> seen;
    for (auto const& value : values.values()) {
        if (!value.is_string())
            return false;
        auto const& text = value.as_string();
        if (text.is_empty() || !bounded_text(text.bytes_as_string_view(), maximum_bytes) || seen.contains(text))
            return false;
        seen.set(text);
    }
    return true;
}

static Optional<Vector<String>> parse_string_array(JsonArray const& values, size_t maximum_count, size_t maximum_bytes)
{
    if (!string_array_has_unique_bounded_values(values, maximum_count, maximum_bytes))
        return {};
    Vector<String> parsed;
    parsed.ensure_capacity(values.size());
    for (auto const& value : values.values())
        parsed.append(value.as_string());
    return parsed;
}

static Optional<JsonObject> normalize_host_limits(JsonObject const& values)
{
    if (values.size() > 128)
        return {};

    JsonObject normalized;
    bool valid = true;
    values.for_each_member([&](String const& key, JsonValue const& value) {
        if (!valid)
            return;
        auto limit = value.get_integer<u32>();
        if (key.is_empty() || key.bytes().size() > 253 || !limit.has_value() || *limit < 1 || *limit > 8) {
            valid = false;
            return;
        }
        for (auto ch : key.bytes()) {
            if (!(is_ascii_alphanumeric(ch) || ch == '-' || ch == '.' || ch == ':' || ch == '[' || ch == ']')) {
                valid = false;
                return;
            }
        }
        auto parsed = URL::Parser::basic_parse(MUST(String::formatted("https://{}/", key)));
        if (!parsed.has_value() || !parsed->host().has_value()) {
            valid = false;
            return;
        }
        auto canonical_host = parsed->serialized_host();
        auto group = parsed->host()->registrable_domain();
        auto normalized_group = group.has_value() ? *group : MUST(String::from_utf8(canonical_host));
        if (normalized_group != key) {
            valid = false;
            return;
        }
        normalized.set(key, *limit);
    });
    if (!valid)
        return {};
    return normalized;
}

static void remember_recent(Vector<String>& values, String value, size_t maximum_count)
{
    values.remove_first_matching([&](auto const& current) { return current == value; });
    values.insert(0, move(value));
    while (values.size() > maximum_count)
        values.remove(values.size() - 1);
}

static String download_host_group(URL::URL const& url)
{
    if (auto host = url.host(); host.has_value()) {
        if (auto registrable_domain = host->registrable_domain(); registrable_domain.has_value())
            return registrable_domain.release_value();
    }
    return MUST(String::from_utf8(url.serialized_host()));
}

static ErrorOr<void> write_atomically(StringView path, StringView contents)
{
#if defined(AK_OS_WINDOWS)
    auto parent = LexicalPath { path }.parent();
    if (!FileSystem::is_directory(parent.string()))
        TRY(Core::Directory::create(parent, Core::Directory::CreateDirectories::Yes));
    auto temporary = TRY(Core::File::create_temporary(parent.string(), "DownloadCenter-"sv, ".tmp"sv, Core::File::OpenMode::Write));
    ArmedScopeGuard cleanup = [&] {
        temporary.file->close();
        (void)FileSystem::remove(temporary.path, FileSystem::RecursionMode::Disallowed);
    };
    TRY(temporary.file->write_until_depleted(contents.bytes()));
    temporary.file->close();
    TRY(FileSystem::move_file(path, temporary.path));
    cleanup.disarm();
    return {};
#else
    auto parent = LexicalPath { path }.parent();
    TRY(Core::Directory::create(parent, Core::Directory::CreateDirectories::Yes));
    auto template_path = TRY(String::formatted("{}.tmp.XXXXXX", path));
    auto length = template_path.bytes().size();
    int fd = -1;
    auto storage = TRY(ByteString::create_and_overwrite(length + 1, [&](Bytes bytes) -> ErrorOr<void> {
        memcpy(bytes.data(), template_path.bytes().data(), length);
        bytes[length] = '\0';
        fd = TRY(Core::System::mkstemp(Span<char> { reinterpret_cast<char*>(bytes.data()), bytes.size() }));
        TRY(Core::System::fchmod(fd, 0600));
        return {};
    }));
    auto temporary_path = StringView { storage.bytes().data(), length };
    ArmedScopeGuard cleanup = [&] {
        if (fd >= 0)
            (void)Core::System::close(fd);
        (void)Core::System::unlink(temporary_path);
    };
    auto file = TRY(Core::File::adopt_fd(fd, Core::File::OpenMode::Write));
    fd = -1;
    TRY(file->write_until_depleted(contents.bytes()));
    file->close();
    TRY(Core::System::rename(temporary_path, path));
    cleanup.disarm();
    return {};
#endif
}

DownloadCenter& DownloadCenter::the()
{
    static DownloadCenter center;
    return center;
}

DownloadCenter::DownloadCenter()
{
    m_normal_preferences.table_layout = default_table_layout();
    m_private_preferences.table_layout = default_table_layout();
    m_state_path = string_from_path_bytes(LexicalPath::join(WebView::Application::profile().paths().data, "DownloadCenter.json"sv).string());
    if (auto result = load_persistent_state(); result.is_error())
        dbgln("Download Center queue could not be restored: {}", result.error());
    rebuild_job_indexes();
}

DownloadPreferences const& DownloadCenter::preferences_for(WebView::IsPrivate is_private) const
{
    return is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;
}

void DownloadCenter::remember_save_directory(WebView::IsPrivate is_private, String directory)
{
    auto& prefs = is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;
    if (!prefs.remember_directory || directory == prefs.save_directory || !bounded_text(directory, 4096) || !is_absolute_download_path(directory) || !FileSystem::is_directory(directory))
        return;
    prefs.save_directory = move(directory);
    changed(is_private, true);
}

ErrorOr<void> DownloadCenter::load_persistent_state()
{
    auto file = Core::File::open(m_state_path, Core::File::OpenMode::Read | Core::File::OpenMode::Nonblocking);
    if (file.is_error()) {
        if (file.error().is_errno() && file.error().code() == ENOENT)
            return {};
        return file.release_error();
    }
    auto stat = TRY(file.value()->stat());
    if (!S_ISREG(stat.st_mode) || stat.st_size < 0 || static_cast<size_t>(stat.st_size) > maximum_persisted_queue_bytes)
        return Error::from_string_literal("Download Center queue file is invalid or too large");
    auto bytes = TRY(ByteBuffer::create_uninitialized(static_cast<size_t>(stat.st_size)));
    size_t offset = 0;
    while (offset < bytes.size()) {
        auto part = TRY(file.value()->read_some(bytes.bytes().slice(offset)));
        if (part.is_empty())
            break;
        offset += part.size();
    }
    auto parsed = TRY(JsonValue::from_string(StringView { ReadonlyBytes { bytes.data(), offset } }));
    if (!parsed.is_object())
        return Error::from_string_literal("Download Center queue has invalid JSON");
    auto const& root = parsed.as_object();
    auto version = root.get_integer<u32>("version"sv);
    if (version != 1u && version != 2u)
        return Error::from_string_literal("Download Center queue version is unsupported");
    auto jobs = root.get_array("jobs"sv);
    if (!jobs.has_value() || jobs->size() > maximum_queue_jobs)
        return Error::from_string_literal("Download Center queue has invalid job count");
    HashTable<String> seen_job_ids;
    for (auto const& value : jobs->values()) {
        if (!value.is_object())
            continue;
        auto const& object = value.as_object();
        auto id = object.get_string("id"sv);
        auto url_text = object.get_string("url"sv);
        auto torrent = version == 2u && object.get_string("kind"sv) == "torrent"sv;
        auto destination = object.get_string("destination"sv);
        auto destination_root = object.get_string("destinationRoot"sv);
        auto relative_path = object.get_string("relativePath"sv);
        auto order = object.get_integer<u64>("order"sv);
        auto candidate = object.get_object("candidate"sv);
        if (!id.has_value() || id->bytes().size() > 128 || !id->bytes_as_string_view().starts_with("queue:"sv) || seen_job_ids.contains(*id) || (!torrent && (!url_text.has_value() || url_text->bytes().size() > 8192)) || !destination.has_value() || destination->bytes().size() > 4096 || !destination_root.has_value() || destination_root->bytes().size() > 4096 || !relative_path.has_value() || !order.has_value() || !is_safe_relative_path(*relative_path))
            continue;
        auto canonical_root = canonical_download_directory(*destination_root);
        if (canonical_root.is_error() || !FileSystem::is_directory(canonical_root.value()))
            continue;
        auto expected_destination = LexicalPath::join(canonical_root.value(), *relative_path).string();
        if (expected_destination.view() != destination->bytes_as_string_view())
            continue;
        Job job;
        if (torrent) {
            auto source = object.get_string("source"sv);
            auto details = object.get_object("details"sv);
            auto selected = object.get_array("selection"sv);
            if (!source.has_value() || !valid_torrent_source(*source) || relative_path->contains('/') || !details.has_value() || !valid_torrent_identity(*details) || !selected.has_value() || selected->is_empty() || selected->size() > maximum_items_per_enqueue)
                continue;
            job.torrent = make<Torrent>();
            job.torrent->source = source.release_value();
            for (auto key : { "protocol"sv, "v1"sv, "v2"sv, "isDirectory"sv, "files"sv, "trackers"sv, "totalSize"sv, "downloadedSize"sv, "uploadedSize"sv, "seedSeconds"sv, "ratio"sv }) {
                if (auto field = details->get(key); field.has_value())
                    job.torrent->details.set(key, *field);
            }
            job.torrent->selection = selected.release_value();
            job.torrent->did_notify = object.get_bool("didNotify"sv).value_or(false);
            job.torrent->can_recheck = object.get_bool("canRecheck"sv).value_or(false);
        } else {
            auto url = URL::Parser::basic_parse(*url_text);
            if (!url.has_value() || !is_http_url(*url))
                continue;
            job.url = url.release_value();
        }
        job.id = id.release_value();
        seen_job_ids.set(job.id);
        job.destination = destination.release_value();
        job.destination_root = destination_root.release_value();
        job.relative_path = relative_path.release_value();
        job.user_agent = object.get_string("userAgent"sv).value_or(WebView::Application::the().user_agent_string());
        job.order = *order;
        if (!torrent && candidate.has_value())
            job.candidate = candidate.release_value();
        job.state = object.get_string("state"sv).value_or("paused"_string);
        if (!torrent)
            job.download_id = object.get_integer<u64>("downloadId"sv);
        job.queue_batch = object.get_integer<u32>("queueBatch"sv).value_or(job.candidate.get_integer<u32>("batch"sv).value_or(0));
        job.error = object.get_string("error"sv).value_or(String {});
        job.force_start = object.get_bool("forceStart"sv).value_or(false);
        job.may_replace_destination = object.get_bool("mayReplaceDestination"sv).value_or(false);
        if (job.state == "seeding"sv && torrent)
            job.state = "complete"_string;
        if (job.transferring() || job.state == "queued"sv) {
            job.started = torrent;
            job.state = "paused"_string;
        }
        if (job.state != "paused"sv && job.state != "complete"sv && job.state != "failed"sv && job.state != "canceled"sv)
            continue;
        job.is_private = WebView::IsPrivate::No;
        m_jobs.append(move(job));
    }
    if (auto preferences = root.get_object("preferences"sv); preferences.has_value()) {
        (void)m_normal_preferences.apply_download_preferences(*preferences, false);
        if (auto limit = preferences->get_integer<u32>("globalLimit"sv); limit.has_value() && *limit >= 1 && *limit <= 16)
            m_normal_preferences.global_limit = *limit;
        if (auto limit = preferences->get_integer<u32>("perHostLimit"sv); limit.has_value() && *limit >= 1 && *limit <= 8)
            m_normal_preferences.per_host_limit = *limit;
        m_normal_preferences.start_paused = preferences->get_bool("startPaused"sv).value_or(false);
        m_normal_preferences.completion_notifications = preferences->get_bool("completionNotifications"sv).value_or(true);
        m_normal_preferences.sound_notifications = preferences->get_bool("soundNotifications"sv).value_or(false);
        m_normal_preferences.show_url = preferences->get_bool("showURL"sv).value_or(true);
        m_normal_preferences.show_tooltips = preferences->get_bool("showTooltips"sv).value_or(true);
        m_normal_preferences.remove_missing_on_start = preferences->get_bool("removeMissingOnStart"sv).value_or(false);
        m_normal_preferences.open_manager_on_queue = preferences->get_bool("openManagerOnQueue"sv).value_or(true);
        if (auto height = preferences->get_integer<u32>("toolbarPopoverHeight"sv); height.has_value() && *height <= 1200)
            m_normal_preferences.toolbar_popover_height = *height;
        if (auto layout = preferences->get_object("tableLayout"sv); layout.has_value()) {
            if (auto normalized = normalize_table_layout(*layout); normalized.has_value())
                m_normal_preferences.table_layout = normalized.release_value();
        }
        if (auto scope = preferences->get_string("scope"sv); scope.has_value() && (*scope == "current"sv || *scope == "selection"sv || *scope == "all"sv))
            m_normal_preferences.scope = scope.release_value();
        m_normal_preferences.include_links = preferences->get_bool("includeLinks"sv).value_or(true);
        m_normal_preferences.include_media = preferences->get_bool("includeMedia"sv).value_or(true);
        m_normal_preferences.include_text = preferences->get_bool("includeText"sv).value_or(true);
        if (auto query = preferences->get_string("query"sv); query.has_value() && bounded_text(*query, 512))
            m_normal_preferences.query = query.release_value();
        if (auto query_mode = preferences->get_string("queryMode"sv); query_mode.has_value() && (*query_mode == "text"sv || *query_mode == "glob"sv || *query_mode == "regex"sv))
            m_normal_preferences.query_mode = query_mode.release_value();
        m_normal_preferences.inverted = preferences->get_bool("inverted"sv).value_or(false);
        if (auto retry_count = preferences->get_integer<u8>("retryCount"sv); retry_count.has_value() && *retry_count <= 10)
            m_normal_preferences.retry_count = *retry_count;
        if (auto retry_delay_ms = preferences->get_integer<u32>("retryDelayMs"sv); retry_delay_ms.has_value() && *retry_delay_ms >= 100 && *retry_delay_ms <= 60'000)
            m_normal_preferences.retry_delay_ms = *retry_delay_ms;
        if (auto host_limits = preferences->get_object("hostLimits"sv); host_limits.has_value()) {
            if (auto normalized = normalize_host_limits(*host_limits); normalized.has_value())
                m_normal_preferences.host_limits = normalized.release_value();
        }
        auto conflict = preferences->get_string("conflict"sv);
        if (conflict.has_value() && (*conflict == "uniquify"sv || *conflict == "skip"sv || *conflict == "overwrite"sv))
            m_normal_preferences.conflict = conflict.release_value();
        m_normal_preferences.directory = preferences->get_string("directory"sv).value_or(String {});
        m_normal_preferences.mask = preferences->get_string("mask"sv).value_or("*name*.*ext*"_string);
        m_normal_preferences.subfolder = preferences->get_string("subfolder"sv).value_or(String {});
        if (auto next_batch = preferences->get_integer<u32>("nextBatch"sv); next_batch.has_value() && *next_batch >= 1 && *next_batch <= 10000)
            m_normal_preferences.next_batch = *next_batch;
        if (auto current_batch = preferences->get_integer<u32>("currentBatch"sv); current_batch.has_value() && *current_batch <= 10000)
            m_normal_preferences.current_batch = *current_batch;
        if (auto values = preferences->get_array("presets"sv); values.has_value()) {
            if (auto normalized = normalize_presets(*values); !normalized.is_error())
                m_normal_preferences.presets = normalized.release_value();
        }
        if (auto values = preferences->get_array("enabledPresetIds"sv); values.has_value()) {
            if (auto parsed = parse_string_array(*values, 128, 64); parsed.has_value())
                m_normal_preferences.enabled_preset_ids = parsed.release_value();
        }
        if (auto values = preferences->get_array("recentDirectories"sv); values.has_value()) {
            if (auto parsed = parse_string_array(*values, 16, 4096); parsed.has_value())
                m_normal_preferences.recent_directories = parsed.release_value();
        }
        if (auto values = preferences->get_array("recentMasks"sv); values.has_value()) {
            if (auto parsed = parse_string_array(*values, 16, 2048); parsed.has_value())
                m_normal_preferences.recent_masks = parsed.release_value();
        }
    }
    rebuild_job_indexes();
    return {};
}

void DownloadCenter::initialize_after_connection()
{
    if (m_initialized_after_connection)
        return;
    m_initialized_after_connection = true;
    auto native_downloads = WebView::Application::the().file_downloader().downloads_of_session(WebView::IsPrivate::No);
    for (auto& job : m_jobs) {
        if (job.torrent && job.started && m_normal_preferences.torrent_enabled && m_normal_preferences.torrent_resume)
            job.state = "queued"_string;
        if (!job.download_id.has_value())
            continue;
        auto native = native_downloads.find_if([&](auto const& download) { return download.id == *job.download_id; });
        if (native == native_downloads.end() || native->is_private != WebView::IsPrivate::No || native->url != job.url || native->destination.string().view() != job.destination.bytes_as_string_view()) {
            job.download_id = {};
        } else {
            job.state = state_for(native->status);
            job.error = native->error.value_or(String {});
        }
    }
    bool removed_missing_completed = false;
    if (m_normal_preferences.remove_missing_on_start) {
        HashTable<u64> removed_ids;
        for (auto const& job : m_jobs) {
            if (job.state == "complete"sv && !FileSystem::exists(job.destination) && job.download_id.has_value())
                removed_ids.set(*job.download_id);
        }
        auto before_missing_cleanup = m_jobs.size();
        m_jobs.remove_all_matching([&](auto const& job) { return job.state == "complete"sv && !FileSystem::exists(job.destination); });
        removed_missing_completed = m_jobs.size() != before_missing_cleanup;
        for (auto id : removed_ids)
            WebView::Application::the().file_downloader().remove_inactive_download(id, WebView::IsPrivate::No);
        for (auto const& download : native_downloads) {
            if (download.status == WebView::FileDownloader::DownloadStatus::Completed && !FileSystem::exists(download.destination.string()))
                WebView::Application::the().file_downloader().remove_inactive_download(download.id, WebView::IsPrivate::No);
        }
    }
    rebuild_job_indexes();
    if (m_normal_preferences.torrent_enabled && m_normal_preferences.torrent_resume)
        pump(WebView::IsPrivate::No);
    if (removed_missing_completed) {
        if (auto result = persist_normal_state(); result.is_error()) {
            m_persistence_error = MUST(String::formatted("{}", result.error()));
            dbgln("Unable to persist startup cleanup for Download Center: {}", result.error());
        }
    }
}

void DownloadCenter::flush_before_shutdown()
{
    if (m_torrent_timer) {
        m_torrent_timer->stop();
        m_torrent_timer = nullptr;
    }
    checkpoint_torrents_before_shutdown();
    m_normal_torrents.reset();
    m_private_torrents.reset();
    if (m_persist_timer) {
        m_persist_timer->stop();
        m_persist_timer = nullptr;
    }
    if (m_change_timer) {
        m_change_timer->stop();
        m_change_timer = nullptr;
    }
    if (!m_normal_persist_pending)
        return;

    m_normal_persist_pending = false;
    if (auto result = persist_normal_state(); result.is_error()) {
        m_persistence_error = MUST(String::formatted("{}", result.error()));
        dbgln("Unable to flush Download Center queue during shutdown: {}", result.error());
    } else {
        m_persistence_error = {};
    }
}

ErrorOr<void> DownloadCenter::persist_normal_state() const
{
    JsonObject root;
    root.set("version"sv, 2);
    JsonArray jobs;
    for (auto const& job : m_jobs) {
        if (job.is_private == WebView::IsPrivate::Yes)
            continue;
        JsonObject object;
        object.set("id"sv, job.id);
        if (job.torrent) {
            object.set("kind"sv, "torrent"sv);
            object.set("source"sv, job.torrent->source);
            object.set("details"sv, job.torrent->details);
            object.set("selection"sv, job.torrent->selection);
            object.set("didNotify"sv, job.torrent->did_notify);
            object.set("canRecheck"sv, job.torrent->can_recheck);
        } else {
            object.set("kind"sv, "http"sv);
            object.set("url"sv, job.url.serialize());
        }
        object.set("filename"sv, lexical_path(job.destination.bytes_as_string_view()).basename());
        object.set("destination"sv, job.destination);
        object.set("destinationRoot"sv, job.destination_root);
        object.set("relativePath"sv, job.relative_path);
        object.set("userAgent"sv, job.user_agent);
        object.set("candidate"sv, job.candidate);
        object.set("state"sv, job.state);
        if (job.download_id.has_value())
            object.set("downloadId"sv, *job.download_id);
        object.set("queueBatch"sv, job.queue_batch);
        object.set("order"sv, job.order);
        object.set("error"sv, job.error);
        object.set("forceStart"sv, job.force_start);
        object.set("mayReplaceDestination"sv, job.may_replace_destination);
        jobs.must_append(object);
    }
    root.set("jobs"sv, jobs);
    JsonObject preferences;
    m_normal_preferences.write_download_preferences(preferences);
    preferences.set("globalLimit"sv, m_normal_preferences.global_limit);
    preferences.set("perHostLimit"sv, m_normal_preferences.per_host_limit);
    preferences.set("startPaused"sv, m_normal_preferences.start_paused);
    preferences.set("completionNotifications"sv, m_normal_preferences.completion_notifications);
    preferences.set("soundNotifications"sv, m_normal_preferences.sound_notifications);
    preferences.set("showURL"sv, m_normal_preferences.show_url);
    preferences.set("showTooltips"sv, m_normal_preferences.show_tooltips);
    preferences.set("removeMissingOnStart"sv, m_normal_preferences.remove_missing_on_start);
    preferences.set("openManagerOnQueue"sv, m_normal_preferences.open_manager_on_queue);
    preferences.set("toolbarPopoverHeight"sv, m_normal_preferences.toolbar_popover_height);
    preferences.set("tableLayout"sv, m_normal_preferences.table_layout.is_empty() ? default_table_layout() : m_normal_preferences.table_layout);
    preferences.set("scope"sv, m_normal_preferences.scope);
    preferences.set("includeLinks"sv, m_normal_preferences.include_links);
    preferences.set("includeMedia"sv, m_normal_preferences.include_media);
    preferences.set("includeText"sv, m_normal_preferences.include_text);
    preferences.set("query"sv, m_normal_preferences.query);
    preferences.set("queryMode"sv, m_normal_preferences.query_mode);
    preferences.set("inverted"sv, m_normal_preferences.inverted);
    preferences.set("hostLimits"sv, m_normal_preferences.host_limits);
    preferences.set("retryCount"sv, m_normal_preferences.retry_count);
    preferences.set("retryDelayMs"sv, m_normal_preferences.retry_delay_ms);
    preferences.set("conflict"sv, m_normal_preferences.conflict);
    preferences.set("directory"sv, m_normal_preferences.directory);
    if (m_normal_preferences.presets.has_value())
        preferences.set("presets"sv, *m_normal_preferences.presets);
    preferences.set("enabledPresetIds"sv, json_array_from_strings(m_normal_preferences.enabled_preset_ids));
    preferences.set("mask"sv, m_normal_preferences.mask);
    preferences.set("subfolder"sv, m_normal_preferences.subfolder);
    preferences.set("recentDirectories"sv, json_array_from_strings(m_normal_preferences.recent_directories));
    preferences.set("recentMasks"sv, json_array_from_strings(m_normal_preferences.recent_masks));
    preferences.set("nextBatch"sv, m_normal_preferences.next_batch);
    preferences.set("currentBatch"sv, m_normal_preferences.current_batch);
    root.set("preferences"sv, preferences);
    auto serialized = root.serialized();
    if (serialized.bytes().size() > maximum_persisted_queue_bytes)
        return Error::from_string_literal("Download Center queue exceeds the persistence bound");
    return write_atomically(m_state_path, serialized.bytes_as_string_view());
}

static void append_native_progress(JsonObject& object, WebView::FileDownloader::Download const& download)
{
    object.set("downloadedSize"sv, download.downloaded_size);
    if (download.total_size.has_value())
        object.set("totalSize"sv, *download.total_size);
    if (download.bytes_per_second.has_value())
        object.set("bytesPerSecond"sv, *download.bytes_per_second);
    object.set("canPause"sv, download.status == WebView::FileDownloader::DownloadStatus::InProgress && download.can_resume);
    object.set("canResume"sv, download.status == WebView::FileDownloader::DownloadStatus::Paused && download.can_resume);
    object.set("canRetry"sv, download.can_retry);
    object.set("isWaitingToRetry"sv, download.is_waiting_to_retry);
}

// The toolbar already observes native transfer telemetry. Include only jobs with
// no native ID here, including queued HTTP jobs and every torrent.
JsonObject DownloadCenter::toolbar_summary(WebView::IsPrivate is_private) const
{
    u32 active = 0, completed = 0, seeding = 0, failed = 0, paused = 0, queued = 0;
    u64 downloaded = 0, total = 0;
    bool indeterminate = false;
    for (auto const& job : m_jobs) {
        if (job.is_private != is_private || job.download_id.has_value())
            continue;
        if (job.transferring()) {
            ++active;
            auto size = job.torrent ? job.torrent->details.get_integer<u64>("totalSize"sv) : job.total_size;
            auto done = job.torrent ? job.torrent->details.get_integer<u64>("downloadedSize"sv).value_or(0) : 0;
            if (!size.has_value() || !*size || *size > NumericLimits<u64>::max() - total) {
                indeterminate = true;
            } else {
                total += *size;
                downloaded += min(done, *size);
            }
        } else if (job.completed()) {
            ++completed;
            if (job.state == "seeding"sv)
                ++seeding;
        } else if (job.state == "failed"sv) {
            ++failed;
        } else if (job.state == "paused"sv) {
            ++paused;
        } else if (job.state == "queued"sv) {
            ++queued;
        }
    }
    JsonObject summary;
    summary.set("ok"sv, true);
    summary.set("active"sv, active);
    summary.set("completed"sv, completed);
    summary.set("seeding"sv, seeding);
    summary.set("failed"sv, failed);
    summary.set("paused"sv, paused);
    summary.set("queued"sv, queued);
    summary.set("downloadedSize"sv, downloaded);
    summary.set("totalSize"sv, total);
    summary.set("indeterminate"sv, indeterminate);
    return summary;
}

Vector<size_t> DownloadCenter::ordered_job_indexes(WebView::IsPrivate is_private) const
{
    Vector<size_t> ordered;
    for (size_t index = 0; index < m_jobs.size(); ++index) {
        if (m_jobs[index].is_private == is_private)
            ordered.append(index);
    }
    quick_sort(ordered, [&](size_t left, size_t right) { return m_jobs[left].order < m_jobs[right].order; });
    return ordered;
}

JsonValue DownloadCenter::make_snapshot(WebView::IsPrivate is_private, bool compact) const
{
    JsonObject result;
    result.set("ok"sv, true);
    JsonArray jobs;
    HashTable<u64> represented_download_ids;
    auto native_downloads = WebView::Application::the().file_downloader().downloads_of_session(is_private);
    HashMap<u64, size_t> native_download_indexes;
    native_download_indexes.ensure_capacity(native_downloads.size());
    for (size_t index = 0; index < native_downloads.size(); ++index)
        native_download_indexes.set(native_downloads[index].id, index);
    for (auto job_index : ordered_job_indexes(is_private)) {
        auto const& job = m_jobs[job_index];
        JsonObject object;
        if (job.torrent) {
            if (compact) {
                for (auto key : { "protocol"sv, "isDirectory"sv, "totalSize"sv, "downloadedSize"sv, "bytesPerSecond"sv, "uploadedSize"sv, "uploadBytesPerSecond"sv }) {
                    if (auto value = job.torrent->details.get(key); value.has_value())
                        object.set(key, *value);
                }
            } else {
                object = job.torrent->details;
                object.set("selection"sv, job.torrent->selection);
            }
            object.set("kind"sv, "torrent"sv);
            object.set("canPause"sv, job.transferring() || job.state == "queued"sv);
            object.set("canResume"sv, job.state == "paused"sv);
            object.set("canRetry"sv, job.state == "failed"sv || job.state == "canceled"sv);
        } else {
            object.set("kind"sv, "http"sv);
            if (!compact)
                object.set("url"sv, job.url.serialize());
        }
        object.set("filename"sv, lexical_path(job.destination.bytes_as_string_view()).basename());
        object.set("destination"sv, job.destination);
        object.set("destinationRoot"sv, job.destination_root);
        object.set("relativePath"sv, job.relative_path);
        object.set("id"sv, job.id);
        if (!compact) {
            object.set("batch"sv, job.candidate.get_integer<u32>("batch"sv).value_or(job.queue_batch));
            object.set("queueBatch"sv, job.queue_batch);
            object.set("candidate"sv, job.candidate);
        }
        object.set("state"sv, job.state);
        object.set("order"sv, job.order);
        if (job.download_id.has_value()) {
            object.set("downloadId"sv, *job.download_id);
            represented_download_ids.set(*job.download_id);
            if (auto index = native_download_indexes.get(*job.download_id); index.has_value()) {
                auto const& download = native_downloads[*index];
                append_native_progress(object, download);
                if (job.state == "failed"sv || job.state == "canceled"sv)
                    object.set("canRetry"sv, true);
            }
        }
        if (!job.error.is_empty())
            object.set("error"sv, job.error);
        jobs.must_append(object);
    }
    for (auto const& download : native_downloads) {
        if (represented_download_ids.contains(download.id))
            continue;
        JsonObject object;
        object.set("id"sv, MUST(String::formatted("download:{}", download.id)));
        object.set("downloadId"sv, download.id);
        if (!compact)
            object.set("url"sv, download.url.serialize());
        object.set("filename"sv, download.destination.basename());
        auto native_destination = download.destination.string();
        object.set("destination"sv, MUST(String::from_utf8(native_destination.view())));
        object.set("state"sv, state_for(download.status));
        object.set("kind"sv, "native"sv);
        append_native_progress(object, download);
        if (download.error.has_value())
            object.set("error"sv, *download.error);
        jobs.must_append(object);
    }
    result.set("jobs"sv, jobs);
    size_t completed_count = 0;
    for (auto const& job : m_jobs) {
        if (job.is_private == is_private && job.completed())
            ++completed_count;
    }
    for (auto const& download : native_downloads) {
        if (download.status == WebView::FileDownloader::DownloadStatus::Completed && !represented_download_ids.contains(download.id))
            ++completed_count;
    }
    result.set("completedCount"sv, static_cast<u64>(completed_count));
    if (is_private == WebView::IsPrivate::No && !m_persistence_error.is_empty())
        result.set("persistenceError"sv, m_persistence_error);
    auto const& prefs = is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;
    result.set("nextBatch"sv, prefs.next_batch);
    result.set("currentBatch"sv, prefs.current_batch);
    JsonObject preferences;
    if (compact) {
        preferences.set("showTooltips"sv, prefs.show_tooltips);
        preferences.set("showURL"sv, prefs.show_url);
        preferences.set("toolbarPopoverHeight"sv, prefs.toolbar_popover_height);
        result.set("preferences"sv, move(preferences));
        return result;
    }
    prefs.write_download_preferences(preferences);
    preferences.set("globalLimit"sv, prefs.global_limit);
    preferences.set("perHostLimit"sv, prefs.per_host_limit);
    preferences.set("startPaused"sv, prefs.start_paused);
    preferences.set("completionNotifications"sv, prefs.completion_notifications);
    preferences.set("soundNotifications"sv, prefs.sound_notifications);
    preferences.set("showURL"sv, prefs.show_url);
    preferences.set("showTooltips"sv, prefs.show_tooltips);
    preferences.set("removeMissingOnStart"sv, prefs.remove_missing_on_start);
    preferences.set("openManagerOnQueue"sv, prefs.open_manager_on_queue);
    preferences.set("toolbarPopoverHeight"sv, prefs.toolbar_popover_height);
    preferences.set("tableLayout"sv, prefs.table_layout.is_empty() ? default_table_layout() : prefs.table_layout);
    preferences.set("scope"sv, prefs.scope);
    preferences.set("includeLinks"sv, prefs.include_links);
    preferences.set("includeMedia"sv, prefs.include_media);
    preferences.set("includeText"sv, prefs.include_text);
    preferences.set("query"sv, prefs.query);
    preferences.set("queryMode"sv, prefs.query_mode);
    preferences.set("inverted"sv, prefs.inverted);
    preferences.set("hostLimits"sv, prefs.host_limits);
    preferences.set("retryCount"sv, prefs.retry_count);
    preferences.set("retryDelayMs"sv, prefs.retry_delay_ms);
    preferences.set("conflict"sv, prefs.conflict);
    preferences.set("directory"sv, prefs.directory);
    if (prefs.presets.has_value())
        preferences.set("presets"sv, *prefs.presets);
    preferences.set("enabledPresetIds"sv, json_array_from_strings(prefs.enabled_preset_ids));
    preferences.set("mask"sv, prefs.mask);
    preferences.set("subfolder"sv, prefs.subfolder);
    preferences.set("recentDirectories"sv, json_array_from_strings(prefs.recent_directories));
    preferences.set("recentMasks"sv, json_array_from_strings(prefs.recent_masks));
    preferences.set("nextBatch"sv, prefs.next_batch);
    preferences.set("currentBatch"sv, prefs.current_batch);
    result.set("preferences"sv, preferences);
    return result;
}

DownloadCenter::Job* DownloadCenter::find_job(StringView id, WebView::IsPrivate is_private)
{
    auto index = m_job_indexes.get(id);
    if (!index.has_value() || *index >= m_jobs.size())
        return nullptr;
    auto& job = m_jobs[*index];
    return job.is_private == is_private ? &job : nullptr;
}

DownloadCenter::Job* DownloadCenter::find_job_for_download(u64 id, WebView::IsPrivate is_private)
{
    auto const& indexes = is_private == WebView::IsPrivate::Yes ? m_private_download_indexes : m_normal_download_indexes;
    auto index = indexes.get(id);
    if (!index.has_value() || *index >= m_jobs.size())
        return nullptr;
    auto& job = m_jobs[*index];
    return job.is_private == is_private && job.download_id == id ? &job : nullptr;
}

void DownloadCenter::rebuild_job_indexes()
{
    m_job_indexes.clear();
    m_normal_download_indexes.clear();
    m_private_download_indexes.clear();
    for (size_t index = 0; index < m_jobs.size(); ++index) {
        auto const& job = m_jobs[index];
        m_job_indexes.set(job.id, index);
        if (job.download_id.has_value()) {
            auto& indexes = job.is_private == WebView::IsPrivate::Yes ? m_private_download_indexes : m_normal_download_indexes;
            indexes.set(*job.download_id, index);
        }
    }
}

void DownloadCenter::index_job_download(StringView job_id, u64 download_id, WebView::IsPrivate is_private)
{
    auto index = m_job_indexes.get(job_id);
    if (!index.has_value() || *index >= m_jobs.size())
        return;
    auto& job = m_jobs[*index];
    if (job.is_private != is_private)
        return;
    auto& indexes = is_private == WebView::IsPrivate::Yes ? m_private_download_indexes : m_normal_download_indexes;
    indexes.set(download_id, *index);
}

void DownloadCenter::unindex_job_download(u64 download_id, WebView::IsPrivate is_private)
{
    auto& indexes = is_private == WebView::IsPrivate::Yes ? m_private_download_indexes : m_normal_download_indexes;
    indexes.remove(download_id);
}

void DownloadCenter::changed(WebView::IsPrivate is_private, bool persist)
{
    if (persist && is_private == WebView::IsPrivate::No) {
        m_normal_persist_pending = true;
        if (!m_persist_timer) {
            m_persist_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(80), [this] {
                m_persist_timer = nullptr;
                flush_pending_persistence();
            });
        }
        if (!m_persist_timer->is_active())
            m_persist_timer->start();
    }
    if (is_private == WebView::IsPrivate::Yes) {
        ++m_private_revision;
        m_private_change_pending = true;
    } else {
        ++m_normal_revision;
        m_normal_change_pending = true;
    }
    if (!m_change_timer) {
        m_change_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(80), [this] {
            m_change_timer = nullptr;
            dispatch_pending_change_events();
        });
    }
    if (!m_change_timer->is_active())
        m_change_timer->start();
}

void DownloadCenter::dispatch_pending_change_events()
{
    auto dispatch = [&](WebView::IsPrivate is_private, u64 revision) {
        JsonObject event;
        event.set("version"sv, 1);
        event.set("type"sv, "changed"sv);
        event.set("isPrivate"sv, is_private == WebView::IsPrivate::Yes);
        event.set("revision"sv, revision);
        event.set("toolbarSummary"sv, toolbar_summary(is_private));
        size_t completed_count = 0;
        for (auto const& job : m_jobs) {
            if (job.is_private == is_private && job.completed())
                ++completed_count;
        }
        auto native_downloads = WebView::Application::the().file_downloader().downloads_of_session(is_private);
        for (auto const& download : native_downloads) {
            if (download.status != WebView::FileDownloader::DownloadStatus::Completed)
                continue;
            auto* represented = find_job_for_download(download.id, is_private);
            if (!represented)
                ++completed_count;
        }
        auto const& prefs = is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;
        event.set("completedCount"sv, static_cast<u64>(completed_count));
        auto& completed_delta = is_private == WebView::IsPrivate::Yes ? m_private_completed_pending : m_normal_completed_pending;
        event.set("completedDelta"sv, completed_delta);
        completed_delta = 0;
        event.set("completionNotifications"sv, prefs.completion_notifications);
        event.set("soundNotifications"sv, prefs.sound_notifications);
        event.set("showURL"sv, prefs.show_url);
        event.set("showTooltips"sv, prefs.show_tooltips);
        if (is_private == WebView::IsPrivate::No && !m_persistence_error.is_empty())
            event.set("persistenceError"sv, m_persistence_error);
        if (m_on_change)
            m_on_change(JsonValue { move(event) });
    };
    if (m_normal_change_pending) {
        m_normal_change_pending = false;
        dispatch(WebView::IsPrivate::No, m_normal_revision);
    }
    if (m_private_change_pending) {
        m_private_change_pending = false;
        dispatch(WebView::IsPrivate::Yes, m_private_revision);
    }

    Vector<u64> cleanup_ids;
    cleanup_ids.ensure_capacity(m_native_cleanup_ready.size());
    for (auto id : m_native_cleanup_ready)
        cleanup_ids.append(id);
    m_native_cleanup_ready.clear();
    auto& downloader = WebView::Application::the().file_downloader();
    for (auto id : cleanup_ids) {
        auto download = downloader.download(id);
        if (download.has_value() && !WebView::FileDownloader::status_is_active(download->status))
            downloader.remove_inactive_download(id, download->is_private);
    }

    bool pump_normal = m_normal_pump_after_notification;
    bool pump_private = m_private_pump_after_notification;
    m_normal_pump_after_notification = false;
    m_private_pump_after_notification = false;
    if (pump_normal)
        pump(WebView::IsPrivate::No);
    if (pump_private)
        pump(WebView::IsPrivate::Yes);
}

void DownloadCenter::flush_pending_persistence()
{
    if (!m_normal_persist_pending)
        return;
    m_normal_persist_pending = false;
    if (auto result = persist_normal_state(); result.is_error()) {
        m_persistence_error = MUST(String::formatted("{}", result.error()));
        dbgln("Unable to persist Download Center queue: {}", result.error());
    } else {
        m_persistence_error = {};
    }
    ++m_normal_revision;
    m_normal_change_pending = true;
    if (!m_change_timer) {
        m_change_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(80), [this] {
            m_change_timer = nullptr;
            dispatch_pending_change_events();
        });
    }
    if (!m_change_timer->is_active())
        m_change_timer->start();
}

void DownloadCenter::did_download_change(WebView::FileDownloader::Download const& download)
{
    auto* job = find_job_for_download(download.id, download.is_private);
    if (!job) {
        if (m_remove_native_when_inactive.contains(download.id) && !WebView::FileDownloader::status_is_active(download.status)) {
            m_remove_native_when_inactive.remove(download.id);
            m_native_cleanup_ready.set(download.id);
            if (download.is_private == WebView::IsPrivate::Yes)
                m_private_pump_after_notification = true;
            else
                m_normal_pump_after_notification = true;
            changed(download.is_private, false);
            return;
        }
        auto& statuses = download.is_private == WebView::IsPrivate::Yes ? m_private_native_statuses : m_normal_native_statuses;
        auto previous = statuses.get(download.id);
        if (!previous.has_value()) {
            if (WebView::FileDownloader::status_is_active(download.status))
                statuses.set(download.id, download.status);
            changed(download.is_private, false);
        } else if (*previous != download.status) {
            if (*previous != WebView::FileDownloader::DownloadStatus::Completed && download.status == WebView::FileDownloader::DownloadStatus::Completed) {
                if (download.is_private == WebView::IsPrivate::Yes)
                    ++m_private_completed_pending;
                else
                    ++m_normal_completed_pending;
            }
            if (WebView::FileDownloader::status_is_active(download.status))
                statuses.set(download.id, download.status);
            else
                statuses.remove(download.id);
            if (*previous == WebView::FileDownloader::DownloadStatus::InProgress
                && download.status != WebView::FileDownloader::DownloadStatus::InProgress) {
                if (download.is_private == WebView::IsPrivate::Yes)
                    m_private_pump_after_notification = true;
                else
                    m_normal_pump_after_notification = true;
            }
            changed(download.is_private, false);
        }
        return;
    }
    m_normal_native_statuses.remove(download.id);
    m_private_native_statuses.remove(download.id);
    if (download.status == WebView::FileDownloader::DownloadStatus::Completed
        && download.destination.string().view() != job->destination.bytes_as_string_view()) {
        auto destination = download.destination.string().view();
        auto root = job->destination_root.bytes_as_string_view();
        if (is_destination_within_root(root, destination) && destination.length() > root.length()) {
            job->destination = string_from_path_bytes(download.destination.string());
            job->relative_path = MUST(String::from_utf8(destination.substring_view(root.ends_with('/') ? root.length() : root.length() + 1)));
        }
    }
    auto new_state = state_for(download.status);
    if (job->state == new_state)
        return; // Progress stays on the existing DownloadState channel; do not serialize the queue per chunk.
    if (job->state != "complete"sv && new_state == "complete"sv) {
        if (download.is_private == WebView::IsPrivate::Yes)
            ++m_private_completed_pending;
        else
            ++m_normal_completed_pending;
    }
    job->state = move(new_state);
    job->error = download.error.value_or(String {});
    if (download.is_private == WebView::IsPrivate::Yes)
        m_private_pump_after_notification = true;
    else
        m_normal_pump_after_notification = true;
    changed(download.is_private, true);
}

void DownloadCenter::did_download_remove(u64 id, WebView::IsPrivate is_private)
{
    m_remove_native_when_inactive.remove(id);
    auto* job = find_job_for_download(id, is_private);
    unindex_job_download(id, is_private);
    if (job) {
        m_normal_native_statuses.remove(id);
        m_private_native_statuses.remove(id);
        job->download_id = {};
        if (job->state == "running"sv || job->state == "paused"sv)
            job->state = "canceled"_string;
        if (is_private == WebView::IsPrivate::Yes)
            m_private_pump_after_notification = true;
        else
            m_normal_pump_after_notification = true;
        changed(is_private, true);
    } else {
        auto& statuses = is_private == WebView::IsPrivate::Yes ? m_private_native_statuses : m_normal_native_statuses;
        statuses.remove(id);
        if (is_private == WebView::IsPrivate::Yes)
            m_private_pump_after_notification = true;
        else
            m_normal_pump_after_notification = true;
        changed(is_private, false);
    }
}

bool DownloadCenter::reserves_destination(StringView path) const
{
    return any_of(m_jobs, [&](auto const& job) {
        return job.destination == path && (job.state == "queued"sv || job.state == "paused"sv || job.active());
    });
}

void DownloadCenter::discard_private_queue()
{
    m_private_torrents.reset();
    m_private_completed_pending = 0;
    for (auto const& download : WebView::Application::the().file_downloader().downloads_of_session(WebView::IsPrivate::Yes))
        m_remove_native_when_inactive.remove(download.id);
    bool had_private_state = any_of(m_jobs, [](auto const& job) { return job.is_private == WebView::IsPrivate::Yes; });
    m_jobs.remove_all_matching([](auto const& job) { return job.is_private == WebView::IsPrivate::Yes; });
    rebuild_job_indexes();
    had_private_state = had_private_state || !m_private_native_statuses.is_empty();
    m_private_native_statuses.clear();
    m_private_preferences = {};
    m_private_session_id.clear();
    if (had_private_state)
        changed(WebView::IsPrivate::Yes, false);
}

ErrorOr<Optional<LexicalPath>> DownloadCenter::update_job_from_response(StringView job_id, WebView::IsPrivate is_private, URL::URL const& response_url, HTTP::HeaderList const& headers)
{
    auto* job = find_job(job_id, is_private);
    if (!job || !is_http_url(response_url))
        return Error::from_string_literal("The queued download changed before its response metadata arrived");

    auto suggested = Web::HTML::suggested_download_filename(response_url, headers, {}, {});
    auto source_filename = String::from_utf8(suggested.view());
    if (source_filename.is_error() || source_filename.value().is_empty() || source_filename.value().bytes().size() > 1024)
        return Error::from_string_literal("The server supplied a filename that cannot be represented safely");

    JsonObject candidate = job->candidate;
    candidate.set("url"sv, response_url.serialize());
    candidate.set("sourceFilename"sv, source_filename.value());
    if (auto content_type = headers.get("Content-Type"sv); content_type.has_value() && content_type->bytes().size() <= 512) {
        auto essence = content_type->substring_view(0, content_type->find(';').value_or(content_type->length())).trim_whitespace();
        if (auto mime = Web::MimeSniff::MimeType::parse(essence); mime.has_value())
            candidate.set("mime"sv, mime->essence());
    }

    JsonArray candidates;
    candidates.must_append(candidate);
    JsonObject rename_request;
    rename_request.set("operation"sv, "rename"sv);
    rename_request.set("candidates"sv, move(candidates));
    auto planned = Web::Downloads::plan(JsonValue { rename_request });
    if (planned.is_error())
        return Error::from_string_literal("The response filename could not be applied to the saved download mask");
    if (!planned.value().is_object())
        return Error::from_string_literal("The download planner returned an invalid response filename");
    auto files = planned.value().as_object().get_array("files"sv);
    if (!files.has_value() || files->size() != 1 || !files->at(0).is_object())
        return Error::from_string_literal("The download planner returned an invalid response filename");
    auto planned_candidate = files->at(0).as_object();
    auto relative_path_view = planned_candidate.get_string("relativePath"sv);
    if (!relative_path_view.has_value() || !is_safe_relative_path(*relative_path_view))
        return Error::from_string_literal("The response filename produced an unsafe destination path");
    auto owned_relative_path = String::from_utf8(relative_path_view->bytes());
    if (owned_relative_path.is_error())
        return Error::from_string_literal("The response filename path is not valid UTF-8");
    auto relative_path = owned_relative_path.release_value();

    auto root = canonical_download_directory(job->destination_root);
    if (root.is_error() || !FileSystem::is_directory(root.value()) || root.value().view() != job->destination_root.bytes_as_string_view())
        return Error::from_string_literal("The download destination folder changed before response metadata was applied");
    auto target = string_from_path_bytes(LexicalPath::join(root.value().view(), relative_path.bytes_as_string_view()).string());
    auto root_view = root.value().view();
    if (!is_destination_within_root(root_view, target.bytes_as_string_view()))
        return Error::from_string_literal("The response filename escaped the selected destination folder");

    auto original_destination = job->destination;
    bool same_destination = target == original_destination;
    if (!same_destination) {
        auto is_reserved = [&](StringView path) {
            for (auto const& other : m_jobs) {
                if ((other.is_private != is_private || other.id != job->id) && other.destination == path
                    && (other.state == "queued"sv || other.state == "paused"sv || other.active()))
                    return true;
            }
            for (auto const& download : WebView::Application::the().file_downloader().downloads()) {
                if (job->download_id.has_value() && download.id == *job->download_id)
                    continue;
                if (download.destination.string().view() == path && WebView::FileDownloader::status_is_active(download.status))
                    return true;
            }
            return false;
        };
        if (is_reserved(target.bytes_as_string_view()) || destination_exists(target.bytes_as_string_view())) {
            auto const& prefs = is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;
            if (prefs.conflict != "uniquify"sv)
                return Error::from_string_literal("The response filename conflicts with another queued or existing file");
            auto unique_destination = available_numbered_destination(target, is_reserved);
            if (!unique_destination.has_value())
                return Error::from_string_literal("No unused destination name is available for the response filename");
            target = unique_destination.release_value();
            auto unique_relative_path = String::from_utf8(target.bytes_as_string_view().substring_view(root_view.ends_with('/') ? root_view.length() : root_view.length() + 1));
            if (unique_relative_path.is_error())
                return Error::from_string_literal("The unique response destination path is not valid UTF-8");
            relative_path = unique_relative_path.release_value();
        }
    }

    auto parent_path = lexical_path(target.bytes_as_string_view()).parent();
    auto existing_ancestor = parent_path;
    while (existing_ancestor.string().view() != root_view && !FileSystem::exists(existing_ancestor.string().view()))
        existing_ancestor = existing_ancestor.parent();
    auto canonical_ancestor = canonical_download_directory(existing_ancestor.string().view());
    if (canonical_ancestor.is_error() || !is_destination_within_root(root_view, canonical_ancestor.value().view()))
        return Error::from_string_literal("The response destination resolves outside the selected folder");
    auto create_parent = Core::Directory::create(parent_path, Core::Directory::CreateDirectories::Yes);
    if (create_parent.is_error())
        return Error::from_string_literal("Unable to create the response destination folder");
    auto canonical_parent = canonical_download_directory(parent_path.string().view());
    if (canonical_parent.is_error() || !is_destination_within_root(root_view, canonical_parent.value().view()))
        return Error::from_string_literal("The response destination folder changed outside the selected folder");

    auto previous_candidate = job->candidate;
    auto previous_destination = job->destination;
    auto previous_relative_path = job->relative_path;
    auto previous_may_replace = job->may_replace_destination;
    planned_candidate.set("relativePath"sv, relative_path);
    planned_candidate.set("filename"sv, lexical_path(target.bytes_as_string_view()).basename());
    job->candidate = move(planned_candidate);
    job->destination = target;
    job->relative_path = move(relative_path);
    if (!same_destination)
        job->may_replace_destination = false;
    if (is_private == WebView::IsPrivate::No) {
        if (auto persisted = persist_normal_state(); persisted.is_error()) {
            job->candidate = move(previous_candidate);
            job->destination = move(previous_destination);
            job->relative_path = move(previous_relative_path);
            job->may_replace_destination = previous_may_replace;
            return Error::from_string_literal("Unable to save the response filename update");
        }
    }
    changed(is_private, false);
    if (!same_destination)
        return Optional<LexicalPath> { lexical_path(target.bytes_as_string_view()) };
    return Optional<LexicalPath> {};
}

void DownloadCenter::pump(WebView::IsPrivate is_private)
{
    if (m_pump_suppression_depth > 0) {
        if (is_private == WebView::IsPrivate::Yes)
            m_private_pump_after_notification = true;
        else
            m_normal_pump_after_notification = true;
        return;
    }
    if (m_dispatching) {
        if (is_private == WebView::IsPrivate::Yes)
            m_private_pump_again = true;
        else
            m_normal_pump_again = true;
        return;
    }
    m_dispatching = true;
    ArmedScopeGuard done = [&] { m_dispatching = false; };
    bool destination_failed = false;

    do {
        m_pump_again = false;
        if (is_private == WebView::IsPrivate::Yes)
            m_private_pump_again = false;
        else
            m_normal_pump_again = false;
        auto const& prefs = is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;
        size_t active_count = 0;
        HashMap<String, size_t> host_counts;
        auto native_downloads = WebView::Application::the().file_downloader().downloads_of_session(is_private);
        for (auto const& download : native_downloads) {
            if (download.status != WebView::FileDownloader::DownloadStatus::InProgress)
                continue;
            ++active_count;
            auto host = download_host_group(download.url);
            ++host_counts.ensure(host);
        }
        // A job may be marked running before FileDownloader allocates/announces its ID.
        size_t active_torrents = 0;
        for (auto const& job : m_jobs) {
            if (job.is_private != is_private || !job.transferring() || job.download_id.has_value())
                continue;
            ++active_count;
            if (job.torrent)
                ++active_torrents;
        }
        Vector<size_t> candidates;
        candidates.ensure_capacity(m_jobs.size());
        for (size_t index = 0; index < m_jobs.size(); ++index) {
            if (m_jobs[index].is_private == is_private && m_jobs[index].state == "queued"sv)
                candidates.append(index);
        }
        quick_sort(candidates, [&](size_t left, size_t right) { return m_jobs[left].order < m_jobs[right].order; });

        for (auto index : candidates) {
            if (active_count >= prefs.global_limit && !m_jobs[index].force_start)
                continue;
            WebView::FileDownloader::DownloadSource source { is_private };
            if (is_private == WebView::IsPrivate::Yes && (!source.private_session || source.private_session->id() != m_private_session_id))
                continue;
            auto& pending = m_jobs[index];
            if (pending.torrent) {
                if (!prefs.torrent_enabled || (active_torrents >= prefs.torrent_active && !pending.force_start))
                    continue;
                start_torrent(pending);
                if (pending.transferring()) {
                    ++active_count;
                    ++active_torrents;
                }
                continue;
            }
            auto host = download_host_group(m_jobs[index].url);
            auto host_count = host_counts.get(host).value_or(0uz);
            auto host_limit = prefs.host_limits.get_integer<u32>(host).value_or(prefs.per_host_limit);
            if (host_count >= host_limit && !m_jobs[index].force_start)
                continue;

            if (!is_job_destination_still_safe(m_jobs[index].destination_root, m_jobs[index].relative_path, m_jobs[index].destination)) {
                m_jobs[index].state = "failed"_string;
                m_jobs[index].error = "The destination folder changed or is no longer inside the selected folder."_string;
                destination_failed = true;
                continue;
            }
            if (m_jobs[index].download_id.has_value()) {
                auto paused_download = WebView::Application::the().file_downloader().download(*m_jobs[index].download_id);
                if (paused_download.has_value() && paused_download->is_private == is_private && paused_download->url == m_jobs[index].url && paused_download->destination.string().view() == m_jobs[index].destination.bytes_as_string_view() && paused_download->status == WebView::FileDownloader::DownloadStatus::Paused && paused_download->can_resume) {
                    auto download_id = paused_download->id;
                    m_jobs[index].state = "running"_string;
                    m_jobs[index].started = true;
                    m_jobs[index].force_start = false;
                    ++active_count;
                    host_counts.set(host, host_count + 1);
                    WebView::Application::the().file_downloader().resume_download(download_id);
                    continue;
                }
                // A persisted ID is advisory only. A missing or mismatched native record must not attach to a reused ID.
                m_jobs[index].download_id = {};
                rebuild_job_indexes();
            }

            auto job_id = m_jobs[index].id;
            auto url = m_jobs[index].url;
            auto destination = m_jobs[index].destination;
            auto user_agent = m_jobs[index].user_agent;
            bool may_replace = m_jobs[index].may_replace_destination;
            m_jobs[index].state = "running"_string;
            m_jobs[index].started = true;
            m_jobs[index].force_start = false;
            if (is_private == WebView::IsPrivate::No)
                m_normal_persist_pending = true;
            ++active_count;
            host_counts.set(host, host_count + 1);

            WebView::ManagedDownloadRequestContext request_context;
            request_context.headers.append(HTTP::Header::isomorphic_encode("User-Agent"sv, user_agent));
            request_context.include_credentials = HTTP::Cookie::IncludeCredentials::Yes;
            request_context.maximum_retries = prefs.retry_count;
            request_context.retry_delay_ms = prefs.retry_delay_ms;
            if (auto referrer_text = m_jobs[index].candidate.get_string("referrer"sv); referrer_text.has_value()) {
                auto parsed_referrer = URL::Parser::basic_parse(*referrer_text);
                if (parsed_referrer.has_value() && is_http_url(*parsed_referrer))
                    request_context.referrer = parsed_referrer.release_value();
            }
            auto native_id = WebView::Application::the().file_downloader().download_file(source, url, lexical_path(destination.bytes_as_string_view()), may_replace ? WebView::FileDownloader::MayReplaceDestination::Yes : WebView::FileDownloader::MayReplaceDestination::No, {}, [this, job_id, is_private](u64 id) {
                if (auto* pending = find_job(job_id, is_private)) {
                    pending->download_id = id;
                    index_job_download(job_id, id, is_private);
                }
            }, move(request_context), [this, job_id, is_private](URL::URL const& response_url, HTTP::HeaderList const& headers) {
                return update_job_from_response(job_id, is_private, response_url, headers);
            });
            if (auto* started = find_job(job_id, is_private); started && !started->download_id.has_value()) {
                started->download_id = native_id;
                index_job_download(job_id, native_id, is_private);
            }
        }
        if (is_private == WebView::IsPrivate::Yes)
            m_pump_again = m_pump_again || m_private_pump_again;
        else
            m_pump_again = m_pump_again || m_normal_pump_again;
    } while (m_pump_again);
    if (destination_failed)
        changed(is_private, is_private == WebView::IsPrivate::No);
    else if (is_private == WebView::IsPrivate::No && m_normal_persist_pending)
        changed(WebView::IsPrivate::No, true);
    bool rerun_normal = is_private == WebView::IsPrivate::Yes && m_normal_pump_again;
    bool rerun_private = is_private == WebView::IsPrivate::No && m_private_pump_again;
    m_normal_pump_again = false;
    m_private_pump_again = false;
    m_dispatching = false;
    done.disarm();
    if (rerun_normal)
        pump(WebView::IsPrivate::No);
    if (rerun_private)
        pump(WebView::IsPrivate::Yes);
}

JsonValue DownloadCenter::request(JsonObject const& request, View const& view)
{
    if (!view.session().may_start_download())
        return error_result("This browsing session has ended.");
    auto operation = request.get_string("operation"sv);
    if (!operation.has_value())
        return error_result("A Download Center operation is required.");
    auto is_private = view.is_private();
    if (is_private == WebView::IsPrivate::Yes) {
        // Closing the last private window can end a session without an explicit reset.
        if (m_private_session_id.has_value() && *m_private_session_id != view.session().id())
            discard_private_queue();
        m_private_session_id = view.session().id();
    }
    auto& prefs = is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;

    if (*operation == "plan"sv) {
        auto planner_request = request.get("planner"sv);
        if (!planner_request.has_value() || !planner_request->is_object())
            return error_result("A bounded planner request is required.");
        auto result = Web::Downloads::plan(*planner_request);
        if (result.is_error())
            return error_result(MUST(String::formatted("The download planner failed: {}", result.error())));
        return result.release_value();
    }

    if (*operation == "toolbarSummary"sv)
        return toolbar_summary(is_private);

    if (*operation == "snapshot"sv)
        return make_snapshot(is_private, request.get_bool("compact"sv).value_or(false));

    if (operation->bytes_as_string_view().starts_with("torrent"sv))
        return torrent_request(*operation, request, view);

    if (*operation == "getPreferences"sv) {
        JsonObject response;
        response.set("ok"sv, true);
        JsonObject preferences;
        prefs.write_download_preferences(preferences);
        preferences.set("globalLimit"sv, prefs.global_limit);
        preferences.set("perHostLimit"sv, prefs.per_host_limit);
        preferences.set("startPaused"sv, prefs.start_paused);
        preferences.set("completionNotifications"sv, prefs.completion_notifications);
        preferences.set("soundNotifications"sv, prefs.sound_notifications);
        preferences.set("showURL"sv, prefs.show_url);
        preferences.set("showTooltips"sv, prefs.show_tooltips);
        preferences.set("removeMissingOnStart"sv, prefs.remove_missing_on_start);
        preferences.set("openManagerOnQueue"sv, prefs.open_manager_on_queue);
    preferences.set("toolbarPopoverHeight"sv, prefs.toolbar_popover_height);
        preferences.set("tableLayout"sv, prefs.table_layout.is_empty() ? default_table_layout() : prefs.table_layout);
        preferences.set("scope"sv, prefs.scope);
        preferences.set("includeLinks"sv, prefs.include_links);
        preferences.set("includeMedia"sv, prefs.include_media);
        preferences.set("includeText"sv, prefs.include_text);
        preferences.set("query"sv, prefs.query);
        preferences.set("queryMode"sv, prefs.query_mode);
        preferences.set("inverted"sv, prefs.inverted);
        preferences.set("hostLimits"sv, prefs.host_limits);
        preferences.set("retryCount"sv, prefs.retry_count);
        preferences.set("retryDelayMs"sv, prefs.retry_delay_ms);
        preferences.set("conflict"sv, prefs.conflict);
        preferences.set("directory"sv, prefs.directory);
        if (prefs.presets.has_value())
            preferences.set("presets"sv, *prefs.presets);
        preferences.set("enabledPresetIds"sv, json_array_from_strings(prefs.enabled_preset_ids));
        preferences.set("mask"sv, prefs.mask);
        preferences.set("subfolder"sv, prefs.subfolder);
        preferences.set("recentDirectories"sv, json_array_from_strings(prefs.recent_directories));
        preferences.set("recentMasks"sv, json_array_from_strings(prefs.recent_masks));
        preferences.set("nextBatch"sv, prefs.next_batch);
        preferences.set("currentBatch"sv, prefs.current_batch);
        response.set("preferences"sv, move(preferences));
        return response;
    }

    if (*operation == "preferences"sv) {
        auto values = request.get_object("preferences"sv);
        if (!values.has_value())
            return error_result("Download Center preferences are missing.");
        auto candidate = prefs;
        if (auto error = candidate.apply_download_preferences(*values); error.has_value())
            return error_result(error->bytes_as_string_view());
        auto global = values->get_integer<u32>("globalLimit"sv);
        auto per_host = values->get_integer<u32>("perHostLimit"sv);
        auto start_paused = values->get_bool("startPaused"sv);
        auto completion_notifications = values->get_bool("completionNotifications"sv);
        auto sound_notifications = values->get_bool("soundNotifications"sv);
        auto show_url = values->get_bool("showURL"sv);
        auto show_tooltips = values->get_bool("showTooltips"sv);
        auto remove_missing = values->get_bool("removeMissingOnStart"sv);
        auto open_manager_on_queue = values->get_bool("openManagerOnQueue"sv);
        auto table_layout = values->get_object("tableLayout"sv);
        auto scope = values->get_string("scope"sv);
        auto include_links = values->get_bool("includeLinks"sv);
        auto include_media = values->get_bool("includeMedia"sv);
        auto include_text = values->get_bool("includeText"sv);
        auto query = values->get_string("query"sv);
        auto query_mode = values->get_string("queryMode"sv);
        auto inverted = values->get_bool("inverted"sv);
        auto retry_count = values->get_integer<u8>("retryCount"sv);
        auto retry_delay_ms = values->get_integer<u32>("retryDelayMs"sv);
        auto conflict = values->get_string("conflict"sv);
        auto directory = values->get_string("directory"sv);
        if ((values->has("conflict"sv) && !conflict.has_value()) || (values->has("directory"sv) && !directory.has_value()))
            return error_result("The conflict policy and destination path must be text.");
        if ((values->has("openManagerOnQueue"sv) && !open_manager_on_queue.has_value()) || (values->has("tableLayout"sv) && !table_layout.has_value()))
            return error_result("Download Center window preferences have invalid types.");
        if ((values->has("enabledPresetIds"sv) && !values->get_array("enabledPresetIds"sv).has_value()) || (values->has("recentDirectories"sv) && !values->get_array("recentDirectories"sv).has_value()) || (values->has("recentMasks"sv) && !values->get_array("recentMasks"sv).has_value()))
            return error_result("Preset and recent-choice preferences must be arrays.");
        if (values->has("hostLimits"sv) && !values->get_object("hostLimits"sv).has_value())
            return error_result("Per-domain limits must be an object.");
        if (values->has("globalLimit"sv) && !global.has_value())
            return error_result("The global active-download limit must be an integer between 1 and 16.");
        if (global.has_value()) {
            if (*global < 1 || *global > 16)
                return error_result("The global active-download limit must be between 1 and 16.");
            candidate.global_limit = *global;
        }
        if (values->has("perHostLimit"sv) && !per_host.has_value())
            return error_result("The per-host active-download limit must be an integer between 1 and 8.");
        if (values->has("hostLimits"sv)) {
            auto host_limits = values->get_object("hostLimits"sv);
            if (!host_limits.has_value())
                return error_result("Per-domain limits must be an object keyed by canonical registrable domains.");
            JsonObject merged = candidate.host_limits;
            bool valid_host_limits = true;
            host_limits->for_each_member([&](String const& host, JsonValue const& value) {
                if (!valid_host_limits)
                    return;
                auto limit = value.get_integer<u32>();
                if (!limit.has_value() || *limit > 8) {
                    valid_host_limits = false;
                    return;
                }
                if (*limit == 0) {
                    merged.remove(host);
                    return;
                }
                JsonObject singleton;
                singleton.set(host, *limit);
                auto normalized = normalize_host_limits(singleton);
                if (!normalized.has_value()) {
                    valid_host_limits = false;
                    return;
                }
                merged.set(host, *limit);
            });
            if (!valid_host_limits || merged.size() > 128)
                return error_result("Per-domain limits must contain at most 128 canonical domains with values from 1 to 8 (or 0 to remove an override).");
            candidate.host_limits = move(merged);
        }
        if (per_host.has_value()) {
            if (*per_host < 1 || *per_host > 8)
                return error_result("The per-host active-download limit must be between 1 and 8.");
            candidate.per_host_limit = *per_host;
        }
        if (values->has("startPaused"sv) && !start_paused.has_value())
            return error_result("The start-paused preference must be a boolean.");
        if (start_paused.has_value())
            candidate.start_paused = *start_paused;
        if ((values->has("completionNotifications"sv) && !completion_notifications.has_value()) || (values->has("soundNotifications"sv) && !sound_notifications.has_value()) || (values->has("showURL"sv) && !show_url.has_value()) || (values->has("showTooltips"sv) && !show_tooltips.has_value()) || (values->has("removeMissingOnStart"sv) && !remove_missing.has_value()))
            return error_result("Download Center display and notification preferences must be booleans.");
        if (open_manager_on_queue.has_value())
            candidate.open_manager_on_queue = *open_manager_on_queue;
        if (table_layout.has_value()) {
            auto normalized = normalize_table_layout(*table_layout);
            if (!normalized.has_value())
                return error_result("The Download Center column layout is invalid.");
            candidate.table_layout = normalized.release_value();
        }
        auto toolbar_popover_height = values->get_integer<u32>("toolbarPopoverHeight"sv);
        if (values->has("toolbarPopoverHeight"sv) && !toolbar_popover_height.has_value())
            return error_result("The toolbar popover height must be an unsigned integer.");
        if (toolbar_popover_height.has_value()) {
            // 0 restores the default fit; otherwise the value is a pixel height.
            if (*toolbar_popover_height != 0 && (*toolbar_popover_height < 150 || *toolbar_popover_height > 1200))
                return error_result("The toolbar popover height must be 0 or between 150 and 1200 pixels.");
            candidate.toolbar_popover_height = *toolbar_popover_height;
        }
        if (completion_notifications.has_value()) candidate.completion_notifications = *completion_notifications;
        if (sound_notifications.has_value()) candidate.sound_notifications = *sound_notifications;
        if (show_url.has_value()) candidate.show_url = *show_url;
        if (show_tooltips.has_value()) candidate.show_tooltips = *show_tooltips;
        if (remove_missing.has_value()) candidate.remove_missing_on_start = *remove_missing;
        if ((values->has("scope"sv) && !scope.has_value()) || (values->has("includeLinks"sv) && !include_links.has_value()) || (values->has("includeMedia"sv) && !include_media.has_value()) || (values->has("includeText"sv) && !include_text.has_value()) || (values->has("query"sv) && !query.has_value()) || (values->has("queryMode"sv) && !query_mode.has_value()) || (values->has("inverted"sv) && !inverted.has_value()))
            return error_result("Quick Download preferences have invalid field types.");
        if (scope.has_value()) {
            if (*scope != "current"sv && *scope != "selection"sv && *scope != "all"sv)
                return error_result("Quick Download scope is not supported.");
            candidate.scope = scope.release_value();
        }
        if (include_links.has_value()) candidate.include_links = *include_links;
        if (include_media.has_value()) candidate.include_media = *include_media;
        if (include_text.has_value()) candidate.include_text = *include_text;
        if (query.has_value()) {
            if (!bounded_text(*query, 512))
                return error_result("Quick Download query must be at most 512 UTF-8 bytes.");
            candidate.query = query.release_value();
        }
        if (query_mode.has_value()) {
            if (*query_mode != "text"sv && *query_mode != "glob"sv && *query_mode != "regex"sv)
                return error_result("Quick Download query mode is not supported.");
            candidate.query_mode = query_mode.release_value();
        }
        if (inverted.has_value()) candidate.inverted = *inverted;
        if (values->has("retryCount"sv) && !retry_count.has_value())
            return error_result("Retry count must be an integer between 0 and 10.");
        if (retry_count.has_value()) {
            if (*retry_count > 10)
                return error_result("Retry count must be between 0 and 10.");
            candidate.retry_count = *retry_count;
        }
        if (values->has("retryDelayMs"sv) && !retry_delay_ms.has_value())
            return error_result("Retry delay must be an integer between 100 and 60000 milliseconds.");
        if (retry_delay_ms.has_value()) {
            if (*retry_delay_ms < 100 || *retry_delay_ms > 60'000)
                return error_result("Retry delay must be between 100 and 60000 milliseconds.");
            candidate.retry_delay_ms = *retry_delay_ms;
        }
        if (directory.has_value()) {
            if (!bounded_text(*directory, 4096))
                return error_result("The destination path is too long.");
            candidate.directory = directory.release_value();
        }
        if (conflict.has_value()) {
            if (*conflict != "uniquify"sv && *conflict != "skip"sv && *conflict != "overwrite"sv)
                return error_result("The conflict policy is not supported.");
            candidate.conflict = conflict.release_value();
        }
        if (values->has("mask"sv) && !values->get_string("mask"sv).has_value())
            return error_result("The filename mask must be text.");
        if (auto mask = values->get_string("mask"sv); mask.has_value()) {
            if (!bounded_text(*mask, 2048))
                return error_result("The filename mask is invalid or too long.");
            candidate.mask = mask.release_value();
        }
        if (values->has("subfolder"sv) && !values->get_string("subfolder"sv).has_value())
            return error_result("The default subfolder must be text.");
        if (auto subfolder = values->get_string("subfolder"sv); subfolder.has_value()) {
            if (!subfolder->is_empty() && !is_safe_relative_path(*subfolder))
                return error_result("The default subfolder must be a safe relative path.");
            candidate.subfolder = subfolder.release_value();
        }
        if (values->has("presets"sv) && !values->get_array("presets"sv).has_value())
            return error_result("The filename preset catalog must be an array.");
        if (auto presets = values->get_array("presets"sv); presets.has_value()) {
            auto normalized = normalize_presets(*presets);
            if (normalized.is_error())
                return error_result("The filename presets are invalid.");
            candidate.presets = normalized.release_value();
        }
        if (auto enabled = values->get_array("enabledPresetIds"sv); enabled.has_value()) {
            auto parsed = parse_string_array(*enabled, 128, 64);
            if (!parsed.has_value())
                return error_result("The enabled preset list is invalid.");
            candidate.enabled_preset_ids = parsed.release_value();
        }
        if (auto directories = values->get_array("recentDirectories"sv); directories.has_value()) {
            auto parsed = parse_string_array(*directories, 16, 4096);
            if (!parsed.has_value())
                return error_result("The recent directory list is invalid.");
            candidate.recent_directories = parsed.release_value();
        }
        if (auto masks = values->get_array("recentMasks"sv); masks.has_value()) {
            auto parsed = parse_string_array(*masks, 16, 2048);
            if (!parsed.has_value())
                return error_result("The recent mask list is invalid.");
            candidate.recent_masks = parsed.release_value();
        }
        if (values->get_string("mask"sv).has_value())
            remember_recent(candidate.recent_masks, candidate.mask, 16);
        if (values->get_string("directory"sv).has_value() && !candidate.directory.is_empty())
            remember_recent(candidate.recent_directories, candidate.directory, 16);
        auto previous_preferences = prefs;
        prefs = move(candidate);
        if (is_private == WebView::IsPrivate::No) {
            if (auto result = persist_normal_state(); result.is_error()) {
                prefs = move(previous_preferences);
                return error_result(MUST(String::formatted("Unable to save preferences: {}", result.error())));
            }
            m_persistence_error = {};
        }
        if (torrents(is_private).engine) {
            JsonObject previous;
            JsonObject current;
            previous_preferences.write_download_preferences(previous);
            prefs.write_download_preferences(current);
            if (!JsonValue { move(previous) }.equals(JsonValue { move(current) }))
                update_torrent_settings(is_private);
        }
        changed(is_private, previous_preferences.torrent_enabled && !prefs.torrent_enabled);
        pump(is_private);
        JsonObject response;
        response.set("ok"sv, true);
        response.set("snapshot"sv, make_snapshot(is_private));
        return response;
    }

    if (*operation == "enqueue"sv) {
        if (m_jobs.size() >= maximum_queue_jobs)
            return error_result("The Download Center queue is full.");
        auto directory = request.get_string("directory"sv);
        auto items = request.get_array("items"sv);
        auto start_paused = request.get_bool("startPaused"sv).value_or(prefs.start_paused);
        auto conflict = request.get_string("conflict"sv).value_or(prefs.conflict);
        auto expected_batch = request.get_integer<u32>("expectedBatch"sv);
        if ((request.has("startPaused"sv) && !request.get_bool("startPaused"sv).has_value()) || (request.has("conflict"sv) && !request.get_string("conflict"sv).has_value()) || (request.has("expectedBatch"sv) && !expected_batch.has_value()))
            return error_result("The enqueue options are invalid.");
        if (!directory.has_value() || !items.has_value() || items->is_empty() || items->size() > maximum_items_per_enqueue)
            return error_result("Choose a destination and at least one valid item.");
        if (expected_batch.has_value() && *expected_batch != prefs.next_batch) {
            JsonObject stale_batch = error_result("The batch counter changed. Refresh the preview before enqueueing.");
            stale_batch.set("nextBatch"sv, prefs.next_batch);
            stale_batch.set("currentBatch"sv, prefs.current_batch);
            return stale_batch;
        }
        if (conflict != "uniquify"sv && conflict != "skip"sv && conflict != "overwrite"sv)
            return error_result("The conflict policy is not supported.");
        if (conflict == "overwrite"sv && !request.get_bool("confirmOverwrite"sv).value_or(false))
            return error_result("Replacing files requires a separate confirmation.");
        auto canonical_root = canonical_download_directory(*directory);
        if (canonical_root.is_error() || !FileSystem::is_directory(canonical_root.value()))
            return error_result("The destination folder is not available.");
        auto previous_preferences = prefs;
        struct PendingItem {
            size_t input_index { 0 };
            URL::URL url;
            String relative_path;
            String user_agent;
            JsonObject metadata;
        };
        Vector<PendingItem> pending_items;
        pending_items.ensure_capacity(items->size());
        size_t skipped_count = 0;
        JsonArray item_errors;
        auto report_skip = [&](size_t index, StringView reason) {
            ++skipped_count;
            JsonObject item_error;
            item_error.set("index"sv, static_cast<u64>(index));
            item_error.set("error"sv, reason);
            item_errors.must_append(move(item_error));
        };

        // Validate all submitted metadata before creating directories or modifying queue state.
        for (size_t item_index = 0; item_index < items->size(); ++item_index) {
            auto const& value = items->at(item_index);
            if (!value.is_object()) {
                report_skip(item_index, "Item must be an object."sv);
                continue;
            }
            auto const& item = value.as_object();
            auto url_text = item.get_string("url"sv);
            auto relative_path = item.get_string("relativePath"sv);
            if (!url_text.has_value() || url_text->bytes().size() > 8192 || !relative_path.has_value() || !is_safe_relative_path(*relative_path)) {
                report_skip(item_index, "Item URL or relative path is invalid."sv);
                continue;
            }
            auto url = URL::Parser::basic_parse(*url_text);
            if (!url.has_value() || !is_http_url(*url)) {
                report_skip(item_index, "Only credential-free HTTP and HTTPS URLs can be queued."sv);
                continue;
            }

            JsonObject metadata;
            bool invalid_metadata = false;
            StringView metadata_error;
            for (auto key : { "kind"sv, "filename"sv, "sourceFilename"sv, "title"sv, "description"sv, "pageTitle"sv, "mime"sv, "referrer"sv, "mask"sv, "subfolder"sv, "name"sv }) {
                if (!item.has(key))
                    continue;
                auto field = item.get_string(key);
                auto max_bytes = key == "description"sv ? 2048uz : key == "title"sv || key == "pageTitle"sv || key == "filename"sv || key == "sourceFilename"sv || key == "subfolder"sv || key == "name"sv ? 1024uz : key == "referrer"sv ? 8192uz : key == "mask"sv ? 2048uz : 256uz;
                bool allow_newlines = key == "title"sv || key == "description"sv || key == "pageTitle"sv;
                if (!field.has_value() || !bounded_import_text(*field, max_bytes, allow_newlines)) {
                    invalid_metadata = true;
                    metadata_error = "Item metadata contains an invalid or oversized text field."sv;
                    break;
                }
                metadata.set(key, *field);
            }
            if (invalid_metadata) {
                report_skip(item_index, metadata_error);
                continue;
            }
            if (auto referrer = metadata.get_string("referrer"sv); referrer.has_value() && !referrer->is_empty()) {
                auto parsed_referrer = URL::Parser::basic_parse(*referrer);
                if (!parsed_referrer.has_value() || !is_http_url(*parsed_referrer)) {
                    report_skip(item_index, "The optional referrer must be a credential-free HTTP or HTTPS URL."sv);
                    continue;
                }
            }
            if (auto kind = metadata.get_string("kind"sv); kind.has_value() && *kind != "link"sv && *kind != "media"sv && *kind != "text"sv) {
                report_skip(item_index, "Item kind is not supported."sv);
                continue;
            }
            for (auto key : { "batch"sv, "idx"sv }) {
                if (!item.has(key))
                    continue;
                auto value = item.get_integer<u32>(key);
                if (!value.has_value()) {
                    invalid_metadata = true;
                    metadata_error = "Import batch and index values must be unsigned 32-bit integers."sv;
                    break;
                }
                metadata.set(key, *value);
            }
            if (invalid_metadata) {
                report_skip(item_index, metadata_error);
                continue;
            }
            if (item.has("startDate"sv)) {
                auto value = item.get_integer<u64>("startDate"sv);
                if (!value.has_value() || *value == 0) {
                    report_skip(item_index, "Import startDate must be a positive millisecond timestamp."sv);
                    continue;
                }
                metadata.set("startDate"sv, *value);
            }
            if (item.has("dateParts"sv)) {
                auto date_parts = item.get_object("dateParts"sv);
                auto normalized = date_parts.has_value() ? normalize_date_parts(*date_parts) : Optional<JsonObject> {};
                if (!normalized.has_value()) {
                    report_skip(item_index, "Import dateParts are invalid."sv);
                    continue;
                }
                metadata.set("dateParts"sv, normalized.release_value());
            }
            if (item.has("viewId"sv)) {
                auto source_view_id = item.get_integer<u64>("viewId"sv);
                if (!source_view_id.has_value() || *source_view_id == 0) {
                    report_skip(item_index, "The source tab identifier is invalid."sv);
                    continue;
                }
                metadata.set("viewId"sv, *source_view_id);
            }
            if (item.has("sourceUrl"sv)) {
                auto source_url = item.get_string("sourceUrl"sv);
                if (!source_url.has_value() || source_url->bytes().size() > 8192) {
                    report_skip(item_index, "Item source URL is invalid."sv);
                    continue;
                }
                if (!source_url->is_empty()) {
                    auto parsed_source = URL::Parser::basic_parse(*source_url);
                    if (!parsed_source.has_value() || (parsed_source->scheme() != "http"sv && parsed_source->scheme() != "https"sv && parsed_source->scheme() != "about"sv) || parsed_source->includes_credentials()) {
                        report_skip(item_index, "Item source URL is invalid."sv);
                        continue;
                    }
                    metadata.set("sourceUrl"sv, parsed_source->serialize());
                }
            }
            if (auto referrer = metadata.get_string("referrer"sv); referrer.has_value() && !referrer->is_empty()) {
                auto parsed_referrer = URL::Parser::basic_parse(*referrer);
                if (!parsed_referrer.has_value() || !is_http_url(*parsed_referrer) || referrer->bytes().size() > 8192) {
                    report_skip(item_index, "Item referrer URL is invalid."sv);
                    continue;
                }
                metadata.set("referrer"sv, parsed_referrer->serialize());
            }
            auto user_agent = WebView::Application::the().user_agent_string();
            auto identity_view_id = metadata.get_integer<u64>("viewId"sv).value_or(view.view_id());
            // ConnectionFromUI has already required an explicit source tab to be live and in
            // the invoking session. Manual/imported rows inherit the invoking tab's identity.
            // Identity resolution reads policy only; it does not materialize or wake any view.
            auto resolved_identity = view.session().identity_service().resolve(identity_view_id, *url);
            if (resolved_identity.is_error()) {
                report_skip(item_index, "The source tab identity could not be resolved; this item was skipped."sv);
                continue;
            }
            user_agent = resolved_identity.value().snapshot.user_agent.value_or(move(user_agent));
            pending_items.append({
                .input_index = item_index,
                .url = url.release_value(),
                .relative_path = relative_path.release_value(),
                .user_agent = move(user_agent),
                .metadata = move(metadata),
            });
        }

        if (pending_items.is_empty()) {
            auto result = error_result("No valid items could be queued.");
            result.set("acceptedCount"sv, 0);
            result.set("skippedCount"sv, skipped_count);
            result.set("itemErrors"sv, move(item_errors));
            return result;
        }

        Vector<Job> candidates;
        candidates.ensure_capacity(pending_items.size());
        HashTable<String> reserved;
        for (auto const& existing : m_jobs) {
            if (existing.state == "queued"sv || existing.state == "paused"sv || existing.active())
                reserved.set(existing.destination);
        }
        for (auto const& download : WebView::Application::the().file_downloader().downloads()) {
            if (WebView::FileDownloader::status_is_active(download.status))
                reserved.set(string_from_path_bytes(download.destination.string()));
        }
        auto canonical_root_string = string_from_path_bytes(canonical_root.value());
        auto root_view = canonical_root.value().view();

        // Resolve all destinations and collisions before creating any destination subdirectories.
        for (auto& pending : pending_items) {
            auto target = string_from_path_bytes(LexicalPath::join(root_view, pending.relative_path.bytes_as_string_view()).string());
            auto parent_path = lexical_path(target.bytes_as_string_view()).parent();
            auto parent_view = parent_path.string().view();
            if (parent_view != root_view && !(parent_view.starts_with(root_view) && parent_view.length() > root_view.length() && parent_view[root_view.length()] == '/')) {
                report_skip(pending.input_index, "Destination path escapes the selected folder."sv);
                continue;
            }

            auto existing_ancestor = parent_path;
            while (existing_ancestor.string().view() != root_view && !FileSystem::exists(existing_ancestor.string().view()))
                existing_ancestor = existing_ancestor.parent();
            auto canonical_ancestor = canonical_download_directory(existing_ancestor.string().view());
            if (canonical_ancestor.is_error()) {
                report_skip(pending.input_index, "Destination parent is unavailable."sv);
                continue;
            }
            auto ancestor_view = canonical_ancestor.value().view();
            if (ancestor_view != root_view && !(ancestor_view.starts_with(root_view) && ancestor_view.length() > root_view.length() && ancestor_view[root_view.length()] == '/')) {
                report_skip(pending.input_index, "Destination parent resolves outside the selected folder."sv);
                continue;
            }

            bool reserved_destination = reserved.contains(target);
            bool target_exists = destination_exists(target.bytes_as_string_view());
            if (reserved_destination || target_exists) {
                if (reserved_destination && conflict != "uniquify"sv) {
                    report_skip(pending.input_index, "Another queued download already reserves this destination."sv);
                    continue;
                }
                if (conflict == "skip"sv) {
                    report_skip(pending.input_index, "A file already exists at this destination."sv);
                    continue;
                }
                if (conflict == "uniquify"sv) {
                    auto unique_destination = available_numbered_destination(target, [&](StringView path) {
                        return reserved.contains(MUST(String::from_utf8(path)));
                    });
                    if (!unique_destination.has_value()) {
                        report_skip(pending.input_index, "No unused destination name is available."sv);
                        continue;
                    }
                    target = unique_destination.release_value();
                } else if (conflict == "overwrite"sv && reserved_destination) {
                    report_skip(pending.input_index, "An active queued item cannot be overwritten."sv);
                    continue;
                } else if (conflict == "overwrite"sv && target_exists && (!FileSystem::is_regular_file(target) || FileSystem::is_link(target))) {
                    report_skip(pending.input_index, "Only an existing regular file can be replaced."sv);
                    continue;
                }
            }

            reserved.set(target);
            if (!pending.metadata.get_integer<u32>("batch"sv).has_value())
                pending.metadata.set("batch"sv, prefs.next_batch);
            pending.metadata.set("inputIndex"sv, static_cast<u64>(pending.input_index));
            Job job;
            job.id = MUST(String::formatted("queue:{}", generate_random_uuid()));
            job.is_private = is_private;
            job.url = move(pending.url);
            job.user_agent = move(pending.user_agent);
            job.candidate = move(pending.metadata);
            job.destination = move(target);
            job.destination_root = canonical_root_string;
            job.relative_path = MUST(String::from_utf8(job.destination.bytes_as_string_view().substring_view(root_view.ends_with('/') ? root_view.length() : root_view.length() + 1)));
            job.state = start_paused ? "paused"_string : "queued"_string;
            job.may_replace_destination = conflict == "overwrite"sv;
            candidates.append(move(job));
        }

        if (candidates.size() > maximum_queue_jobs - m_jobs.size())
            return error_result("The Download Center queue does not have room for all valid items.");

        // The complete candidate set has passed URL, metadata, path and collision validation. Only now create parents.
        Vector<Job> directory_validated_candidates;
        directory_validated_candidates.ensure_capacity(candidates.size());
        for (auto& job : candidates) {
            auto input_index = job.candidate.get_integer<u64>("inputIndex"sv).value_or(0);
            job.candidate.remove("inputIndex"sv);
            auto parent_path = lexical_path(job.destination.bytes_as_string_view()).parent();
            auto made_parent = Core::Directory::create(parent_path, Core::Directory::CreateDirectories::Yes);
            if (made_parent.is_error()) {
                report_skip(static_cast<size_t>(input_index), "Unable to create destination directory."sv);
                continue;
            }
            auto canonical_parent = canonical_download_directory(parent_path.string().view());
            if (canonical_parent.is_error() || !is_destination_within_root(job.destination_root.bytes_as_string_view(), canonical_parent.value().view())) {
                report_skip(static_cast<size_t>(input_index), "Destination directory changed outside the selected folder."sv);
                continue;
            }
            directory_validated_candidates.append(move(job));
        }
        candidates = move(directory_validated_candidates);
        if (candidates.is_empty()) {
            auto result = error_result("No items could be queued because their destination folders are unavailable.");
            result.set("acceptedCount"sv, 0);
            result.set("skippedCount"sv, skipped_count);
            result.set("itemErrors"sv, move(item_errors));
            return result;
        }

        // Keep the queue ordered by intent, then append after the actual tail. Reassigning compact
        // positions prevents long-running profiles from approaching integer overflow.
        Vector<u64> previous_job_orders;
        previous_job_orders.ensure_capacity(m_jobs.size());
        for (auto const& job : m_jobs)
            previous_job_orders.append(job.order);
        u64 position = 1024;
        for (auto index : ordered_job_indexes(is_private)) {
            m_jobs[index].order = position;
            position += 1024;
        }
        for (size_t index = 0; index < candidates.size(); ++index) {
            candidates[index].order = position;
            position += 1024;
        }
        prefs.directory = canonical_root_string;
        remember_recent(prefs.recent_directories, prefs.directory, 16);
        auto assigned_batch = prefs.next_batch;
        prefs.current_batch = assigned_batch;
        prefs.next_batch = assigned_batch == 10000 ? 1 : assigned_batch + 1;
        for (auto& job : candidates) {
            job.queue_batch = assigned_batch;
            if (!job.candidate.get_integer<u32>("batch"sv).has_value())
                job.candidate.set("batch"sv, assigned_batch);
        }
        auto appended_count = candidates.size();
        JsonArray accepted_ids;
        for (auto& job : candidates) {
            accepted_ids.must_append(job.id);
            m_jobs.append(move(job));
        }
        rebuild_job_indexes();
        if (is_private == WebView::IsPrivate::No) {
            if (auto result = persist_normal_state(); result.is_error()) {
                for (size_t i = 0; i < appended_count; ++i)
                    m_jobs.remove(m_jobs.size() - 1);
                for (size_t i = 0; i < m_jobs.size() && i < previous_job_orders.size(); ++i)
                    m_jobs[i].order = previous_job_orders[i];
                rebuild_job_indexes();
                prefs = move(previous_preferences);
                return error_result(MUST(String::formatted("Unable to save the queue: {}", result.error())));
            }
        }
        changed(is_private, false);
        pump(is_private);
        auto result = make_snapshot(is_private);
        result.as_object().set("acceptedCount"sv, static_cast<u64>(appended_count));
        result.as_object().set("acceptedIds"sv, move(accepted_ids));
        result.as_object().set("skippedCount"sv, static_cast<u64>(skipped_count));
        result.as_object().set("itemErrors"sv, move(item_errors));
        return result;
    }

    if (*operation == "action"sv) {
        if (request.get_string("action"sv) == "removeBatch"sv) {
            auto batch = request.get_integer<u32>("batch"sv);
            if (!batch.has_value())
                return error_result("A queue batch identifier is required.");
            JsonArray ids_for_batch;
            for (auto const& job : m_jobs) {
                if (job.is_private == is_private && job.queue_batch == *batch) {
                    if (job.active() && !request.get_bool("confirmed"sv).value_or(false))
                        return error_result("Removing an active batch requires confirmation.");
                    ids_for_batch.must_append(job.id);
                }
            }
            JsonObject remove_request = request;
            remove_request.set("action"sv, "remove"sv);
            remove_request.set("ids"sv, move(ids_for_batch));
            return this->request(remove_request, view);
        }
        auto ids = request.get_array("ids"sv);
        auto action = request.get_string("action"sv);
        if (!ids.has_value() || !action.has_value() || ids->size() > maximum_items_per_enqueue)
            return error_result("The queue action is invalid.");
        if (*action != "pause"sv && *action != "resume"sv && *action != "forceStart"sv && *action != "cancel"sv && *action != "retry"sv && *action != "remove"sv && *action != "deleteFiles"sv && *action != "moveTop"sv && *action != "moveBottom"sv && *action != "moveUp"sv && *action != "moveDown"sv && *action != "clearCompleted"sv && *action != "clearMissing"sv)
            return error_result("This queue action is not supported.");
        auto& downloader = WebView::Application::the().file_downloader();
        bool mutated = false;
        HashTable<String> selected_jobs_to_remove;
        if (!prefs.torrent_enabled && (*action == "resume"sv || *action == "forceStart"sv || *action == "retry"sv)) {
            for (auto const& value : ids->values()) {
                if (!value.is_string())
                    continue;
                if (auto* job = find_job(value.as_string(), is_private); job && job->torrent)
                    return error_result("Enable torrents in Downloads settings first.");
            }
        }
        if (*action == "remove"sv && !request.get_bool("confirmed"sv).value_or(false)) {
            for (auto const& value : ids->values()) {
                if (!value.is_string())
                    continue;
                auto id = value.as_string().bytes_as_string_view();
                if (id.starts_with("download:"sv)) {
                    auto native_id = id.substring_view("download:"sv.length()).to_number<u64>();
                    auto download = native_id.has_value() ? downloader.download(*native_id) : Optional<WebView::FileDownloader::Download const&> {};
                    if (download.has_value() && !download->is_detached && download->is_private == is_private && WebView::FileDownloader::status_is_active(download->status))
                        return error_result("Removing an active transfer requires confirmation; it will be canceled first.");
                    continue;
                }
                auto* job = find_job(value.as_string(), is_private);
                if (!job)
                    continue;
                if (job->active())
                    return error_result("Removing an active transfer requires confirmation; it will be canceled first.");
                if (job->download_id.has_value()) {
                    auto download = downloader.download(*job->download_id);
                    if (download.has_value() && !download->is_detached && download->is_private == is_private && WebView::FileDownloader::status_is_active(download->status))
                        return error_result("Removing an active transfer requires confirmation; it will be canceled first.");
                }
            }
        }

        if (*action == "deleteFiles"sv) {
            if (!request.get_bool("confirmed"sv).value_or(false))
                return error_result("Deleting completed files requires a separate confirmation.");
            Vector<String> deletable_paths;
            for (auto const& value : ids->values()) {
                if (!value.is_string())
                    continue;
                auto id = value.as_string().bytes_as_string_view();
                if (id.starts_with("download:"sv)) {
                    auto native_id = id.substring_view("download:"sv.length()).to_number<u64>();
                    if (!native_id.has_value())
                        continue;
                    auto download = downloader.download(*native_id);
                    if (!download.has_value() || download->is_private != is_private || download->status != WebView::FileDownloader::DownloadStatus::Completed || !FileSystem::is_regular_file(download->destination.string()) || FileSystem::is_link(download->destination.string()))
                        continue;
                    auto destination_bytes = download->destination.string();
                    deletable_paths.append(MUST(String::from_utf8(destination_bytes.view())));
                    continue;
                }
                auto* job = find_job(value.as_string(), is_private);
                if (!job || job->state != "complete"sv || (job->torrent && job->torrent->details.get_bool("isDirectory"sv).value_or(true)) || !is_job_destination_still_safe(job->destination_root, job->relative_path, job->destination) || !FileSystem::is_regular_file(job->destination) || FileSystem::is_link(job->destination))
                    continue;
                deletable_paths.append(job->destination);
            }
            for (auto const& path : deletable_paths) {
                if (FileSystem::remove(path, FileSystem::RecursionMode::Disallowed).is_error())
                    continue;
                mutated = true;
            }
            if (mutated) {
                changed(is_private, false);
                return make_snapshot(is_private);
            }
            return error_result("No selected completed file could be safely deleted.");
        }
        if (*action == "clearCompleted"sv || *action == "clearMissing"sv) {
            Vector<u64> native_ids_to_remove;
            HashTable<u64> seen_native_ids;
            for (auto const& job : m_jobs) {
                if (job.is_private != is_private || job.state != "complete"sv || !job.download_id.has_value())
                    continue;
                if (*action == "clearCompleted"sv || !FileSystem::exists(job.destination)) {
                    native_ids_to_remove.append(*job.download_id);
                    seen_native_ids.set(*job.download_id);
                }
            }
            for (auto const& download : downloader.downloads_of_session(is_private)) {
                if (download.status != WebView::FileDownloader::DownloadStatus::Completed || seen_native_ids.contains(download.id))
                    continue;
                if (*action == "clearCompleted"sv || !FileSystem::exists(download.destination.string()))
                    native_ids_to_remove.append(download.id);
            }
            auto before = m_jobs.size();
            m_jobs.remove_all_matching([&](auto const& job) {
                if (job.is_private != is_private)
                    return false;
                if (*action == "clearCompleted"sv)
                    return job.state == "complete"sv;
                return job.state == "complete"sv && !FileSystem::exists(job.destination);
            });
            rebuild_job_indexes();
            mutated = m_jobs.size() != before;
            for (auto id : native_ids_to_remove)
                mutated = downloader.remove_inactive_download(id, is_private) || mutated;
        } else if (*action == "moveTop"sv || *action == "moveBottom"sv || *action == "moveUp"sv || *action == "moveDown"sv) {
            HashTable<String> selected;
            for (auto const& value : ids->values()) {
                if (value.is_string())
                    selected.set(value.as_string());
            }
            auto ordered = ordered_job_indexes(is_private);
            if (*action == "moveTop"sv || *action == "moveBottom"sv) {
                Vector<size_t> moved;
                moved.ensure_capacity(ordered.size());
                for (auto index : ordered) {
                    if (selected.contains(m_jobs[index].id))
                        moved.append(index);
                }
                for (auto index : ordered) {
                    if (!selected.contains(m_jobs[index].id))
                        moved.append(index);
                }
                if (*action == "moveBottom"sv) {
                    moved.clear();
                    for (auto index : ordered) {
                        if (!selected.contains(m_jobs[index].id))
                            moved.append(index);
                    }
                    for (auto index : ordered) {
                        if (selected.contains(m_jobs[index].id))
                            moved.append(index);
                    }
                }
                ordered = move(moved);
            } else if (*action == "moveUp"sv) {
                for (size_t index = 1; index < ordered.size(); ++index) {
                    if (selected.contains(m_jobs[ordered[index]].id) && !selected.contains(m_jobs[ordered[index - 1]].id))
                        AK::swap(ordered[index], ordered[index - 1]);
                }
            } else {
                for (size_t index = ordered.size(); index > 1; --index) {
                    auto current = index - 2;
                    if (selected.contains(m_jobs[ordered[current]].id) && !selected.contains(m_jobs[ordered[current + 1]].id))
                        AK::swap(ordered[current], ordered[current + 1]);
                }
            }
            u64 position = 1024;
            for (auto index : ordered) {
                m_jobs[index].order = position;
                position += 1024;
            }
            mutated = !ordered.is_empty();
        }

        ++m_pump_suppression_depth;
        ArmedScopeGuard unsuppress_pumping = [&] { --m_pump_suppression_depth; };
        if (*action != "clearCompleted"sv && *action != "clearMissing"sv && *action != "deleteFiles"sv && *action != "moveTop"sv && *action != "moveBottom"sv && *action != "moveUp"sv && *action != "moveDown"sv) {
        for (auto const& value : ids->values()) {
            if (!value.is_string())
                continue;
            auto id = value.as_string();
            auto id_view = id.bytes_as_string_view();
            if (id_view.starts_with("download:"sv)) {
                auto parsed_id = id_view.substring_view("download:"sv.length()).to_number<u64>();
                if (!parsed_id.has_value())
                    continue;
                auto native_download = downloader.download(*parsed_id);
                if (!native_download.has_value() || native_download->is_detached || native_download->is_private != is_private)
                    continue;
                if (*action == "pause"sv)
                    downloader.pause_download(*parsed_id);
                else if (*action == "resume"sv || *action == "forceStart"sv)
                    downloader.resume_download(*parsed_id);
                else if (*action == "retry"sv)
                    downloader.retry_download(*parsed_id);
                else if (*action == "cancel"sv)
                    downloader.cancel_download(*parsed_id);
                else if (*action == "remove"sv) {
                    if (WebView::FileDownloader::status_is_active(native_download->status)) {
                        if (native_download->status == WebView::FileDownloader::DownloadStatus::InProgress && !request.get_bool("confirmed"sv).value_or(false))
                            return error_result("Removing an active transfer requires confirmation; it will be canceled first.");
                        m_remove_native_when_inactive.set(*parsed_id);
                        downloader.cancel_download(*parsed_id);
                        auto current = downloader.download(*parsed_id);
                        if (current.has_value() && !WebView::FileDownloader::status_is_active(current->status)) {
                            m_remove_native_when_inactive.remove(*parsed_id);
                            mutated = downloader.remove_inactive_download(*parsed_id, is_private) || mutated;
                        }
                    } else {
                        mutated = downloader.remove_inactive_download(*parsed_id, is_private) || mutated;
                    }
                }
                continue;
            }
            auto* job = find_job(id, is_private);
            if (!job)
                continue;
            if (job->torrent && (*action == "pause"sv || *action == "cancel"sv || *action == "remove"sv)) {
                if (!stop_torrent(*job, *action))
                    continue;
                if (*action == "remove"sv)
                    selected_jobs_to_remove.set(id);
                mutated = true;
                continue;
            }
            if (*action == "pause"sv) {
                if (job->download_id.has_value())
                    downloader.pause_download(*job->download_id);
                else if (job->state == "queued"sv)
                    job->state = "paused"_string;
                mutated = true;
            } else if (*action == "resume"sv || *action == "forceStart"sv) {
                if (job->state == "paused"sv || job->state == "failed"sv || job->state == "canceled"sv) {
                    job->state = "queued"_string;
                    job->error = {};
                }
                if (*action == "forceStart"sv && job->state == "queued"sv)
                    job->force_start = true;
                mutated = true;
            } else if (*action == "cancel"sv) {
                if (job->download_id.has_value())
                    downloader.cancel_download(*job->download_id);
                else if (job->state == "queued"sv || job->state == "paused"sv)
                    job->state = "canceled"_string;
                mutated = true;
            } else if (*action == "retry"sv) {
                if (job->state == "failed"sv || job->state == "canceled"sv) {
                    auto existing = job->download_id.has_value() ? downloader.download(*job->download_id) : Optional<WebView::FileDownloader::Download const&> {};
                    if (existing.has_value() && existing->is_private == is_private && existing->status == WebView::FileDownloader::DownloadStatus::Paused && existing->can_resume) {
                        job->state = "queued"_string;
                        job->error = {};
                    } else {
                        auto old_download_id = job->download_id;
                        job->state = "queued"_string;
                        job->error = {};
                        job->download_id = {};
                        if (old_download_id.has_value()) {
                            unindex_job_download(*old_download_id, is_private);
                            downloader.remove_inactive_download(*old_download_id, is_private);
                        }
                    }
                    mutated = true;
                }
            } else if (*action == "remove"sv) {
                auto state = job->state;
                auto old_download_id = job->download_id;
                auto current_download = old_download_id.has_value() ? downloader.download(*old_download_id) : Optional<WebView::FileDownloader::Download const&> {};
                bool active = state == "running"sv || (current_download.has_value() && current_download->status == WebView::FileDownloader::DownloadStatus::InProgress);
                bool needs_cancel = current_download.has_value() && WebView::FileDownloader::status_is_active(current_download->status);
                if (active && !request.get_bool("confirmed"sv).value_or(false))
                    return error_result("Removing an active transfer requires confirmation; it will be canceled first.");
                if (needs_cancel && old_download_id.has_value()) {
                    m_remove_native_when_inactive.set(*old_download_id);
                    downloader.cancel_download(*old_download_id);
                }
                if (old_download_id.has_value()) {
                    auto current = downloader.download(*old_download_id);
                    if (current.has_value() && !WebView::FileDownloader::status_is_active(current->status)) {
                        m_remove_native_when_inactive.remove(*old_download_id);
                        downloader.remove_inactive_download(*old_download_id, is_private);
                    }
                }
                selected_jobs_to_remove.set(id);
                mutated = true;
            }
        }
        }
        --m_pump_suppression_depth;
        unsuppress_pumping.disarm();
        if (!selected_jobs_to_remove.is_empty()) {
            m_jobs.remove_all_matching([&](auto const& job) { return job.is_private == is_private && selected_jobs_to_remove.contains(job.id); });
        }
        if (mutated) {
            rebuild_job_indexes();
            if (is_private == WebView::IsPrivate::No) {
                if (auto result = persist_normal_state(); result.is_error()) {
                    m_persistence_error = MUST(String::formatted("{}", result.error()));
                    m_normal_persist_pending = true;
                    if (!m_persist_timer) {
                        m_persist_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(80), [this] {
                            m_persist_timer = nullptr;
                            flush_pending_persistence();
                        });
                    }
                    if (!m_persist_timer->is_active())
                        m_persist_timer->start();
                } else {
                    m_persistence_error = {};
                }
            }
            changed(is_private, false);
            if (is_private == WebView::IsPrivate::Yes)
                m_private_pump_after_notification = false;
            else
                m_normal_pump_after_notification = false;
            pump(is_private);
        }
        return make_snapshot(is_private);
    }
    return error_result("This Download Center operation is not supported.");
}

}
