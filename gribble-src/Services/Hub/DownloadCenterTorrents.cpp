/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <Hub/Application.h>
#include <Hub/DownloadCenter.h>
#include <Hub/View.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibWebView/Application.h>

namespace Hub {

bool DownloadCenter::valid_torrent_source(StringView source)
{
    if (source.bytes().size() > 16 * 1024)
        return false;
    for (auto byte : source.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return false;
    }
    return source.starts_with("magnet:?"sv, CaseSensitivity::CaseInsensitive)
        || (is_absolute_download_path(source) && source.ends_with(".torrent"sv, CaseSensitivity::CaseInsensitive));
}

bool DownloadCenter::valid_torrent_identity(JsonObject const& details)
{
    bool found = false;
    for (auto key : { "v1"sv, "v2"sv }) {
        auto hash = details.get_string(key);
        if (!hash.has_value() || hash->is_empty())
            continue;
        if (hash->bytes().size() != (key == "v1"sv ? 40u : 64u))
            return false;
        for (auto byte : hash->bytes()) {
            if (!is_ascii_hex_digit(byte))
                return false;
        }
        found = true;
    }
    return found;
}

static bool same_torrent(JsonObject const& first, JsonObject const& second)
{
    // Never compare truncated v2 hashes. A verified hybrid has two aliases.
    for (auto key : { "v1"sv, "v2"sv }) {
        auto hash = first.get_string(key);
        if (hash.has_value() && !hash->is_empty() && hash == second.get_string(key))
            return true;
    }
    return false;
}

static JsonObject torrent_error(StringView error)
{
    JsonObject result;
    result.set("ok"sv, false);
    result.set("error"sv, error);
    return result;
}

static JsonObject engine_options(DownloadPreferences const& prefs)
{
    JsonObject options;
    JsonObject preferences;
    prefs.write_download_preferences(preferences);
    preferences.remove("saveDirectory"sv);
    preferences.remove("torrentDirectory"sv);
    options.set("preferences"sv, move(preferences));
    return options;
}

DownloadCenter::TorrentSession::~TorrentSession()
{
    reset();
}

void DownloadCenter::TorrentSession::reset()
{
    previews.clear();
    if (engine) {
        gribble_torrent_destroy(engine);
        engine = nullptr;
    }
}

JsonObject DownloadCenter::TorrentSession::call(StringView op, String const& token, JsonObject options)
{
    if (!engine && op == "preview"sv)
        engine = gribble_torrent_create();
    if (!engine)
        return torrent_error("The torrent engine is unavailable."sv);
    options.set("op"sv, op);
    options.set("id"sv, token);
    auto command = options.serialized().to_byte_string();
    auto* response = gribble_torrent_request(engine, command.characters());
    if (!response)
        return torrent_error("No response from the torrent engine."sv);
    ScopeGuard cleanup = [&] { gribble_torrent_free(response); };
    auto result = JsonValue::from_string(StringView { response, strlen(response) });
    if (result.is_error() || !result.value().is_object())
        return torrent_error("Invalid response from the torrent engine."sv);
    return move(result.value().as_object());
}

void DownloadCenter::TorrentSession::release(Torrent& torrent)
{
    if (!torrent.token.is_empty())
        call("remove"sv, torrent.token);
    torrent.token = {};
    torrent.paused_in_engine = false;
}

DownloadCenter::TorrentSession& DownloadCenter::torrents(WebView::IsPrivate is_private)
{
    return is_private == WebView::IsPrivate::Yes ? m_private_torrents : m_normal_torrents;
}

static void copy_progress(JsonObject& destination, JsonObject const& source)
{
    for (auto key : { "totalSize"sv, "downloadedSize"sv, "uploadedSize"sv, "seedSeconds"sv, "bytesPerSecond"sv, "uploadBytesPerSecond"sv, "peers"sv, "seeds"sv, "ratio"sv }) {
        if (auto value = source.get(key); value.has_value() && value->is_number())
            destination.set(key, *value);
    }
}

// Validate against the exact file indices shown in the picker, including partial
// selections. Engine indices may have gaps for pad files.
static Optional<u64> selection_size(JsonArray const& files, JsonArray const& selection)
{
    if (selection.is_empty() || selection.size() > files.size() || files.size() > 10'000)
        return {};
    HashTable<u32> indices;
    for (auto const& index : selection.values()) {
        auto id = index.get_integer<u32>();
        if (!id.has_value() || indices.contains(*id))
            return {};
        indices.set(*id);
    }
    u64 total = 0;
    for (auto const& value : files.values()) {
        if (!value.is_object())
            return {};
        auto index = value.as_object().get_integer<u32>("index"sv);
        auto size = value.as_object().get_integer<u64>("size"sv);
        if (!index.has_value() || !size.has_value())
            return {};
        if (indices.remove(*index)) {
            if (*size > NumericLimits<u64>::max() - total)
                return {};
            total += *size;
        }
    }
    if (!indices.is_empty())
        return {};
    return total;
}

JsonObject DownloadCenter::torrent_request(String const& operation, JsonObject const& request, View const& view)
{
    auto is_private = view.is_private();
    auto& session = torrents(is_private);
    auto& prefs = is_private == WebView::IsPrivate::Yes ? m_private_preferences : m_normal_preferences;
    if (!prefs.torrent_enabled)
        return torrent_error("Torrent handling is disabled in Downloads settings."sv);
    auto expiry = MonotonicTime::now() + AK::Duration::from_seconds(300);
    JsonObject result;
    result.set("ok"sv, true);
    if (operation == "torrentPreview"sv) {
        auto source = request.get_string("source"sv);
        if (!source.has_value() || !valid_torrent_source(*source))
            return torrent_error("Choose a local .torrent file or a magnet link."sv);
        if (session.previews.size() >= 8)
            return torrent_error("Close another torrent preview first."sv);
        auto token = generate_random_uuid();
        auto options = engine_options(prefs);
        options.set("source"sv, *source);
        auto reply = session.call("preview"sv, token, move(options));
        if (auto error = reply.get_string("error"sv); error.has_value())
            return torrent_error(*error);
        session.previews.set(token, Preview { view.view_id(), *source, expiry });
        ensure_torrent_timer();
        result.set("token"sv, token);
        return result;
    }

    auto token = request.get_string("token"sv);
    if (!token.has_value())
        return torrent_error("A torrent preview is required."sv);
    auto it = session.previews.find(*token);
    if (it == session.previews.end() || it->value.view_id != view.view_id())
        return torrent_error("This torrent preview has expired."sv);
    if (operation == "torrentDiscard"sv) {
        session.call("remove"sv, *token);
        session.previews.remove(it);
        return result;
    }
    it->value.expires = expiry;
    JsonObject options;
    options.set("details"sv, true);
    auto status = session.call("status"sv, *token, move(options));
    if (auto error = status.get_string("error"sv); error.has_value() && !error->is_empty())
        return torrent_error(*error);
    if (operation == "torrentStatus"sv) {
        status.set("ok"sv, true);
        return status;
    }
    if (operation != "torrentEnqueue"sv || status.get_string("state"sv) != "ready"sv || !valid_torrent_identity(status))
        return torrent_error("Wait for verified torrent metadata."sv);
    if (m_jobs.size() >= 10'000)
        return torrent_error("The Download Center queue is full."sv);
    auto name = status.get_string("name"sv);
    auto files = status.get_array("files"sv);
    auto selection = request.get_array("files"sv);
    auto directory = request.get_string("directory"sv);
    auto paused = request.get_bool("startPaused"sv);
    if (!name.has_value() || !is_safe_relative_path(*name) || name->contains('/') || !files.has_value() || !selection.has_value() || !directory.has_value() || directory->contains('\0') || !is_absolute_download_path(*directory) || !paused.has_value())
        return torrent_error("Choose valid torrent files and a destination folder."sv);
    auto size = selection_size(*files, *selection);
    if (!size.has_value())
        return torrent_error("The torrent file selection is invalid."sv);
    u64 order = 0;
    for (auto const& existing : m_jobs) {
        if (existing.is_private != is_private)
            continue;
        if (existing.torrent && same_torrent(existing.torrent->details, status))
            return torrent_error("This torrent already appears in Downloads."sv);
        order = max(order, existing.order);
    }
    auto root = canonical_download_directory(*directory);
    if (root.is_error() || !FileSystem::is_directory(root.value()))
        return torrent_error("The destination folder is unavailable."sv);
    auto target = LexicalPath::join(root.value(), *name).string();
    if (target.length() > 4096 || FileSystem::exists(target) || FileSystem::is_link(target) || reserves_destination(target))
        return torrent_error("Choose a new destination. Torrent files cannot overwrite existing data."sv);
    for (auto const& download : WebView::Application::the().file_downloader().downloads()) {
        if (WebView::FileDownloader::status_is_active(download.status) && download.destination.string() == target)
            return torrent_error("Another transfer is using this destination."sv);
    }
    Job job;
    job.id = MUST(String::formatted("queue:{}", generate_random_uuid()));
    job.is_private = is_private;
    job.state = *paused ? "paused"_string : "queued"_string;
    job.order = order + 1024;
    job.queue_batch = prefs.next_batch;
    auto root_path = String::from_utf8(root.value().view());
    auto destination_path = String::from_utf8(target.view());
    if (root_path.is_error() || destination_path.is_error())
        return torrent_error("The destination must be valid UTF-8."sv);
    job.destination_root = root_path.release_value();
    job.relative_path = *name;
    job.destination = destination_path.release_value();
    job.torrent = make<Torrent>();
    auto& torrent = *job.torrent;
    torrent.token = *token;
    torrent.source = it->value.source;
    torrent.selection = *selection;
    for (auto key : { "v1"sv, "v2"sv, "protocol"sv, "isDirectory"sv, "files"sv, "trackers"sv }) {
        if (auto value = status.get(key); value.has_value())
            torrent.details.set(key, *value);
    }
    torrent.details.set("totalSize"sv, *size);
    torrent.details.set("downloadedSize"sv, 0);
    auto job_id = job.id;
    auto previous_batch = prefs.current_batch;
    prefs.current_batch = prefs.next_batch;
    prefs.next_batch = prefs.current_batch == 10'000 ? 1 : prefs.current_batch + 1;
    m_jobs.append(move(job));
    if (is_private == WebView::IsPrivate::No) {
        if (auto saved = persist_normal_state(); saved.is_error()) {
            m_jobs.take_last();
            prefs.next_batch = prefs.current_batch;
            prefs.current_batch = previous_batch;
            return torrent_error("Could not save the download queue."sv);
        }
    }
    session.previews.remove(it);
    rebuild_job_indexes();
    changed(is_private, false);
    pump(is_private);
    // Don't keep a preview alive while waiting for admission.
    if (auto* accepted = find_job(job_id, is_private); accepted && !accepted->active())
        session.release(*accepted->torrent);
    JsonArray ids;
    ids.must_append(job_id);
    result.set("acceptedCount"sv, 1);
    result.set("acceptedIds"sv, move(ids));
    return result;
}

static void reset_rates(JsonObject& details)
{
    for (auto key : { "bytesPerSecond"sv, "uploadBytesPerSecond"sv, "peers"sv, "seeds"sv })
        details.set(key, 0);
}

void DownloadCenter::fail_torrent(Job& job, String const& message)
{
    torrents(job.is_private).release(*job.torrent);
    reset_rates(job.torrent->details);
    job.state = "failed"_string;
    job.error = message;
    changed(job.is_private, true);
}

void DownloadCenter::start_torrent(Job& job)
{
    auto& torrent = *job.torrent;
    job.force_start = false;
    if (!torrent.token.is_empty()) {
        transfer_torrent(job);
        return;
    }

    // A restored record is only a hint. Resolve the source again and verify
    // the complete identity before allowing the engine to touch existing data.
    torrent.token = generate_random_uuid();
    auto options = engine_options(preferences_for(job.is_private));
    options.set("source"sv, torrent.source);
    auto result = torrents(job.is_private).call("preview"sv, torrent.token, move(options));
    if (auto error = result.get_string("error"sv); error.has_value())
        return fail_torrent(job, *error);
    job.state = "resolving"_string;
    ensure_torrent_timer();
    changed(job.is_private, true);
}

void DownloadCenter::transfer_torrent(Job& job)
{
    auto& torrent = *job.torrent;
    if (!is_job_destination_still_safe(job.destination_root, job.relative_path, job.destination) || FileSystem::is_link(job.destination) || (!torrent.can_recheck && FileSystem::exists(job.destination)))
        return fail_torrent(job, "The torrent destination has changed or is unavailable."_string);

    auto options = engine_options(preferences_for(job.is_private));
    options.set("directory"sv, job.destination_root);
    options.set("files"sv, torrent.selection);
    options.set("resume"sv, torrent.can_recheck);
    options.set("uploadedSize"sv, torrent.details.get_integer<u64>("uploadedSize"sv).value_or(0));
    options.set("seedSeconds"sv, torrent.details.get_integer<u64>("seedSeconds"sv).value_or(0));
    auto result = torrents(job.is_private).call(torrent.paused_in_engine ? "resume"sv : "start"sv, torrent.token, move(options));
    if (auto error = result.get_string("error"sv); error.has_value())
        return fail_torrent(job, *error);
    torrent.paused_in_engine = false;
    torrent.can_recheck = true;
    job.state = "checking"_string;
    ensure_torrent_timer();
    changed(job.is_private, true);
}

bool DownloadCenter::stop_torrent(Job& job, StringView action)
{
    auto& torrent = *job.torrent;
    auto& session = torrents(job.is_private);
    if (!torrent.token.is_empty())
        ensure_torrent_timer();
    if (action == "remove"sv) {
        session.release(torrent);
        return true;
    }
    if (!job.active() && job.state != "queued"sv && !(job.state == "paused"sv && action == "cancel"sv))
        return false;
    if (action == "pause"sv && (job.state == "running"sv || job.state == "checking"sv))
        torrent.paused_in_engine = !session.call("pause"sv, torrent.token).has("error"sv);
    if (action == "cancel"sv || !torrent.paused_in_engine)
        session.release(torrent);
    reset_rates(torrent.details);
    job.force_start = false;
    if (job.state == "seeding"sv)
        job.state = "complete"_string;
    else
        job.state = action == "pause"sv ? "paused"_string : "canceled"_string;
    return true;
}

void DownloadCenter::update_torrent_settings(WebView::IsPrivate is_private)
{
    auto& session = torrents(is_private);
    auto const& prefs = preferences_for(is_private);
    for (auto& job : m_jobs) {
        if (job.is_private != is_private || !job.torrent)
            continue;
        auto& torrent = *job.torrent;
        if (!prefs.torrent_enabled) {
            if (job.active() || job.state == "queued"sv)
                stop_torrent(job, "pause"sv);
            session.release(torrent);
        } else if (!torrent.token.is_empty()) {
            auto result = session.call("configure"sv, torrent.token, engine_options(prefs));
            if (auto error = result.get_string("error"sv); error.has_value())
                fail_torrent(job, *error);
        }
    }
    if (!prefs.torrent_enabled) {
        session.reset();
        return;
    }
    session.previews.remove_all_matching([&](auto const& token, auto const&) {
        if (!session.call("configure"sv, token, engine_options(prefs)).has("error"sv))
            return false;
        session.call("remove"sv, token);
        return true;
    });
}

void DownloadCenter::ensure_torrent_timer()
{
    if (!m_torrent_timer)
        m_torrent_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(500), [this] { tick_torrents(); });
    if (!m_torrent_timer->is_active())
        m_torrent_timer->start();
}

void DownloadCenter::checkpoint_torrents_before_shutdown()
{
    if (!m_normal_torrents.engine)
        return;
    for (auto& job : m_jobs) {
        if (job.is_private == WebView::IsPrivate::Yes || !job.torrent || !job.active() || job.state == "resolving"sv)
            continue;
        auto& torrent = *job.torrent;
        copy_progress(torrent.details, m_normal_torrents.call("status"sv, torrent.token));
        m_normal_persist_pending = true;
    }
}

void DownloadCenter::tick_torrents()
{
    bool polling = false;
    auto now = MonotonicTime::now();
    for (auto is_private : { WebView::IsPrivate::No, WebView::IsPrivate::Yes }) {
        auto& session = torrents(is_private);
        if (!session.engine)
            continue;
        session.previews.remove_all_matching([&](auto const& token, auto const& preview) {
            if (preview.expires > now && Application::the().find_view(preview.view_id))
                return false;
            session.call("remove"sv, token);
            return true;
        });
        polling |= !session.previews.is_empty();
        size_t seeding = 0;
        bool in_use = !session.previews.is_empty();
        auto const& prefs = preferences_for(is_private);
        for (auto& job : m_jobs) {
            if (job.is_private != is_private || !job.torrent)
                continue;
            if (!job.active()) {
                in_use |= !job.torrent->token.is_empty();
                continue;
            }
            auto& torrent = *job.torrent;
            JsonObject options;
            if (job.state == "resolving"sv)
                options.set("details"sv, true);
            auto status = session.call("status"sv, torrent.token, move(options));
            auto state = status.get_string("state"sv).value_or(String {});
            auto was_transferring = job.transferring();
            if (auto error = status.get_string("error"sv); error.has_value() && !error->is_empty()) {
                fail_torrent(job, *error);
            } else if (state == "ready"sv && job.state == "resolving"sv) {
                // File indices may differ across engine versions (e.g. pad files).
                // Never silently reinterpret the user's saved file selection.
                auto original_files = torrent.details.get("files"sv);
                auto files = status.get("files"sv);
                if (!original_files.has_value() || !files.has_value() || !files->is_array() || !files->equals(*original_files)
                    || !selection_size(files->as_array(), torrent.selection).has_value()
                    || !valid_torrent_identity(status) || status.get_string("name"sv) != job.relative_path
                    || status.get_string("v1"sv) != torrent.details.get_string("v1"sv)
                    || status.get_string("v2"sv) != torrent.details.get_string("v2"sv))
                    fail_torrent(job, "The torrent no longer matches the original download."_string);
                else
                    transfer_torrent(job);
            } else if (state == "running"sv || state == "checking"sv || state == "complete"sv || state == "seeding"sv || state == "paused"sv || (state == "resolving"sv && job.state == state)) {
                if (state == "seeding"sv && (!prefs.torrent_seed || ++seeding > prefs.torrent_active))
                    state = "complete"_string;
                bool transition = job.state != state;
                job.state = move(state);
                if (job.state != "resolving"sv)
                    copy_progress(torrent.details, status);
                if (job.completed() && !torrent.did_notify) {
                    torrent.did_notify = true;
                    ++(is_private == WebView::IsPrivate::Yes ? m_private_completed_pending : m_normal_completed_pending);
                }
                if (!job.active()) {
                    reset_rates(torrent.details);
                    session.release(torrent);
                }
                // Rechecking recovers downloaded pieces, but not prior uploads.
                // Bound crash losses without rewriting the journal on every tick.
                bool checkpoint = prefs.torrent_upload && now >= torrent.next_checkpoint;
                if (checkpoint)
                    torrent.next_checkpoint = now + AK::Duration::from_seconds(10);
                changed(is_private, transition || checkpoint);
            } else {
                fail_torrent(job, "The torrent transfer failed."_string);
            }
            if (was_transferring && !job.transferring())
                (is_private == WebView::IsPrivate::Yes ? m_private_pump_after_notification : m_normal_pump_after_notification) = true;
            polling |= job.active();
            in_use |= !torrent.token.is_empty();
        }
        if (!in_use)
            session.reset();
    }
    if (!polling)
        m_torrent_timer->stop();
}

}
