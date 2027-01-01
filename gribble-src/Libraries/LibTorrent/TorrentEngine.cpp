// SPDX-License-Identifier: BSD-2-Clause
#include "TorrentEngine.h"

#include <libtorrent/disabled_disk_io.hpp>
#include <libtorrent/disk_interface.hpp>
#include <libtorrent/extensions.hpp>
#include <libtorrent/ip_filter.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/torrent_status.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Settings = lt::settings_pack;
constexpr int max_metadata = 8 * 1024 * 1024;
constexpr int max_pieces = 1 << 20;
constexpr int max_tokens = 300000;

// Only explicit diagnostics cross the ABI. Third-party exceptions can contain
// passkeys, complete magnet URIs or local filesystem paths.
struct Error {
    char const* message;
};

void check(bool valid, char const* message)
{
    if (!valid)
        throw Error { message };
}

std::string utf8(fs::path const& path)
{
    auto text = path.generic_u8string();
    return { reinterpret_cast<char const*>(text.data()), text.size() };
}

fs::path path_from(std::string const& text)
{
    check(!text.empty() && text.size() < 4096 && text.find('\0') == std::string::npos, "Invalid path.");
    return fs::path(std::u8string(reinterpret_cast<char8_t const*>(text.data()), text.size()));
}

std::string lower(std::string value)
{
    for (auto& c : value) {
        if ('A' <= c && c <= 'Z')
            c = static_cast<char>(c + ('a' - 'A'));
    }
    return value;
}

void validate_component(std::string_view value)
{
    constexpr auto message = "Unsafe file or directory name in torrent.";
    check(!value.empty() && value.size() <= 255 && value.back() != '.' && value.back() != ' ', message);
    check(value.find_first_of("/\\:*?\"<>|") == value.npos, message);
    for (auto c : value)
        check(static_cast<unsigned char>(c) >= 32 && c != 127, message);
    auto base = lower(std::string(value.substr(0, value.find('.'))));
    check(base != "con" && base != "prn" && base != "aux" && base != "nul" && base != "conin$" && base != "conout$", message);
    check(!(base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) && base.back() >= '0' && base.back() <= '9'), message);
}

void validate_tree(lt::bdecode_node const& node, unsigned depth = 0)
{
    check(depth < 64 && node.type() == lt::bdecode_node::dict_t, "Invalid torrent file tree.");
    for (int i = 0; i < node.dict_size(); ++i) {
        auto [key, child] = node.dict_at(i);
        if (!key.empty()) {
            validate_component(key);
            validate_tree(child, depth + 1);
        } else {
            check(child.type() == lt::bdecode_node::dict_t && !child.dict_find("symlink path"), "Torrent links are not allowed.");
        }
    }
}

void validate_metainfo(lt::torrent_info const& info)
{
    // libtorrent sanitizes some components. Reject hazardous original paths
    // before displaying or writing the sanitized layout.
    auto root = lt::bdecode(info.info_section(), 100, max_tokens);
    check(root.type() == lt::bdecode_node::dict_t, "Invalid metadata.");
    for (auto key : { "name", "name.utf-8" }) {
        if (auto name = root.dict_find_string(key))
            validate_component(name.string_value());
    }
    if (auto tree = root.dict_find_dict("file tree"))
        validate_tree(tree);
    if (auto files = root.dict_find_list("files")) {
        for (int i = 0; i < files.list_size(); ++i) {
            auto item = files.list_at(i);
            check(item.type() == lt::bdecode_node::dict_t && !item.dict_find("symlink path"), "Invalid file entry.");
            for (auto key : { "path", "path.utf-8" }) {
                if (auto path = item.dict_find_list(key)) {
                    check(path.list_size() <= 64, "Torrent directory nesting too deep.");
                    for (int j = 0; j < path.list_size(); ++j)
                        validate_component(path.list_string_value_at(j));
                }
            }
        }
    }
}

template<typename Hash>
std::string hex(Hash const& hash)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (auto byte : hash) {
        auto value = static_cast<unsigned char>(byte);
        result.push_back(digits[value >> 4]);
        result.push_back(digits[value & 15]);
    }
    return result;
}

std::string tracker_host(std::string const& url)
{
    auto pos = url.find("://");
    if (pos == url.npos || url.size() > 4096)
        return {};
    auto protocol = lower(url.substr(0, pos));
    if (protocol != "udp" && protocol != "https" && protocol != "http")
        return {};
    auto start = pos + 3;
    auto host = url.substr(start, url.find_first_of("/?#", start) - start);
    if (host.empty() || host.size() > 260 || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.:[]-") != host.npos)
        return {};
    return host;
}

void check_preferences(Json const& p)
{
    check(p.is_object() && p.value("torrentEnabled", true), "Torrents are disabled.");
    check(p.value("torrentTCP", true) && !p.value("torrentUPnP", false) && !p.value("torrentUTP", false)
        && p.value("torrentInterface", "").empty() && p.value("torrentProxy", "").empty(), "Unsupported torrent network policy.");
}

// Drop every payload request at the protocol boundary as well as keeping
// unchoke slots at zero. An upload rate limit of zero would mean unlimited.
struct RejectRequests final : lt::peer_plugin {
    bool on_request(lt::peer_request const&) override { return true; }
};
struct DownloadOnly final : lt::torrent_plugin {
    std::shared_ptr<lt::peer_plugin> new_connection(lt::peer_connection_handle const&) override
    {
        return std::make_shared<RejectRequests>();
    }
};

void set_ip_policy(lt::ip_filter& filter, bool ipv4_only)
{
    auto deny = [&](char const* start, char const* end) {
        filter.add_rule(lt::make_address(start), lt::make_address(end), lt::ip_filter::blocked);
    };
    deny("0.0.0.0", "0.255.255.255");
    deny("10.0.0.0", "10.255.255.255");
    deny("100.64.0.0", "100.127.255.255");
    deny("127.0.0.0", "127.255.255.255");
    deny("169.254.0.0", "169.254.255.255");
    deny("172.16.0.0", "172.31.255.255");
    deny("192.0.0.0", "192.0.0.255");
    deny("192.168.0.0", "192.168.255.255");
    deny("198.18.0.0", "198.19.255.255");
    deny("224.0.0.0", "255.255.255.255");
    deny("::", "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff");
    if (!ipv4_only) {
        filter.add_rule(lt::make_address("2000::"), lt::make_address("3fff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"), 0);
        deny("2002::", "2002:ffff:ffff:ffff:ffff:ffff:ffff:ffff");
        deny("2001::", "2001:0:ffff:ffff:ffff:ffff:ffff:ffff");
    }
#ifdef GRIBBLE_TORRENT_LOOPBACK
    // Fixture builds never contact the public swarm.
    deny("0.0.0.0", "255.255.255.255");
    deny("::", "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff");
    filter.add_rule(lt::make_address("127.0.0.1"), lt::make_address("127.0.0.1"), 0);
#endif
}

int limit(Json const& p, char const* name)
{
    return std::clamp(p.value(name, 0), 0, 4194303) * 1024;
}

struct Transfer {
    lt::add_torrent_params params;
    std::unique_ptr<lt::session> session;
    lt::torrent_handle handle;
    bool uploading = false;

    void connect(Json const& p, bool resolving)
    {
        auto add = params;
        bool private_tracker = add.ti && add.ti->priv();
        uploading = !resolving && p.value("torrentUpload", false);
        bool dht = !private_tracker && p.value("torrentDHT", true);
        bool local_discovery = !private_tracker && p.value("torrentLSD", false);
        bool ipv4_only = p.value("torrentIPv4Only", false);
        int port = std::clamp(p.value("torrentPort", 0), 0, 65535);
        auto interfaces = "0.0.0.0:" + std::to_string(port);
        if (!ipv4_only)
            interfaces += ",[::]:" + std::to_string(port);
#ifdef GRIBBLE_TORRENT_LOOPBACK
        dht = local_discovery = false;
        interfaces = "127.0.0.1:" + std::to_string(port);
#endif
        lt::session_params conf;
        set_ip_policy(conf.ip_filter, ipv4_only);
        auto& s = conf.settings;
        s.set_str(Settings::listen_interfaces, interfaces);
        s.set_bool(Settings::enable_incoming_tcp, port != 0);
        s.set_bool(Settings::enable_incoming_utp, false);
        s.set_bool(Settings::enable_outgoing_utp, false);
        s.set_bool(Settings::enable_upnp, false);
        s.set_bool(Settings::enable_natpmp, false);
        s.set_bool(Settings::enable_dht, dht);
        s.set_bool(Settings::enable_lsd, local_discovery);
        s.set_bool(Settings::apply_ip_filter_to_trackers, true);
        s.set_bool(Settings::validate_https_trackers, true);
        s.set_bool(Settings::ssrf_mitigation, true);
        s.set_int(Settings::max_metadata_size, max_metadata);
        s.set_int(Settings::max_piece_count, max_pieces);
        s.set_int(Settings::metadata_token_limit, max_tokens);
        s.set_int(Settings::stop_tracker_timeout, 0);
        s.set_int(Settings::aio_threads, 2);
        s.set_int(Settings::alert_mask, 0);
        if (!dht)
            s.set_str(Settings::dht_bootstrap_nodes, "");
        if (!uploading) {
            s.set_int(Settings::choking_algorithm, Settings::fixed_slots_choker);
            s.set_int(Settings::unchoke_slots_limit, 0);
            add.extensions.emplace_back([](lt::torrent_handle const&, lt::client_data_t) {
                return std::make_shared<DownloadOnly>();
            });
        }
        if (!p.value("torrentTrackers", true)) {
            add.trackers.clear();
            add.tracker_tiers.clear();
        }
        add.flags &= ~(lt::torrent_flags::auto_managed | lt::torrent_flags::paused);
        add.flags |= lt::torrent_flags::apply_ip_filter;
        if (!dht)
            add.flags |= lt::torrent_flags::disable_dht;
        if (!local_discovery)
            add.flags |= lt::torrent_flags::disable_lsd;
        if (private_tracker || !p.value("torrentPEX", false))
            add.flags |= lt::torrent_flags::disable_pex;
        if (resolving) {
            conf.disk_io_constructor = lt::disabled_disk_io_constructor;
            add.save_path = ".";
            add.flags |= lt::torrent_flags::upload_mode | lt::torrent_flags::default_dont_download;
        }
        add.max_connections = std::clamp(p.value("torrentPeers", 50), 1, 1000);
        add.download_limit = limit(p, "torrentDownloadKiB");
        add.upload_limit = limit(p, "torrentUploadKiB");
        session = std::make_unique<lt::session>(std::move(conf));
        handle = session->add_torrent(std::move(add));
    }

    void disconnect()
    {
        handle = {};
        session.reset();
    }
};

void validate_destination(fs::path const& root, Json const& files, bool resume)
{
    check(root.is_absolute() && fs::is_directory(root), "Choose an existing absolute destination folder.");
    std::set<fs::path> checked;
    for (auto const& file : files) {
        auto path = root;
        auto relative = path_from(file.at("path").get<std::string>());
        for (auto const& component : relative) {
            path /= component;
            if (!checked.insert(path).second)
                continue;
            auto mode = fs::symlink_status(path);
            if (!fs::exists(mode))
                continue;
            check(resume && !fs::is_symlink(mode), "Destination is occupied. Choose another folder.");
            if (path != root / relative)
                check(fs::is_directory(mode), "Invalid existing path in torrent destination.");
            else
                check(fs::is_regular_file(mode) && fs::hard_link_count(path) == 1 && fs::file_size(path) <= file.at("size").get<uint64_t>(), "Unsafe existing torrent file.");
        }
    }
}

// Reserve the top-level entry exclusively. In particular, a second job must
// not be able to win the race between the picker and the first disk write.
void reserve_target(fs::path const& target, bool directory)
{
    constexpr auto message = "Cannot reserve torrent destination. Choose a different folder.";
    if (directory) {
        check(fs::create_directory(target), message);
    } else {
#ifdef _WIN32
        auto* file = _wfopen(target.c_str(), L"wbx");
#else
        auto* file = std::fopen(target.c_str(), "wbx");
#endif
        check(file != nullptr, message);
        std::fclose(file);
    }
}

// One worker owns libtorrent for the duration of a job. A ready preview has
// no live session. The caller polls snapshots without calling into
// libtorrent's network thread on the browser's event loop.
struct Job {
    std::mutex lock;
    std::condition_variable changed;
    Json status = { { "state", "resolving" } };
    Json files = Json::array();
    Json trackers = Json::array();
    Json preferences;
    bool start_requested = false;
    bool paused = false;
    bool removed = false;
    bool reconfigure = false;
    Transfer transfer;
    std::thread worker;

    explicit Job(std::string source, Json p)
        : preferences(std::move(p))
        , worker([this, source = std::move(source)] { run(source); })
    {
    }

    ~Job()
    {
        {
            std::lock_guard guard(lock);
            removed = true;
        }
        changed.notify_one();
        worker.join();
    }

    void fail(char const* message)
    {
        transfer.disconnect();
        std::lock_guard guard(lock);
        status = { { "state", "failed" }, { "error", message } };
    }

    void run(std::string const& source)
    {
        try {
            if (!preview(source))
                return;
            std::unique_lock guard(lock);
            status["state"] = "ready";
            changed.wait(guard, [&] { return start_requested || removed; });
            if (removed)
                return;
            auto p = preferences;
            guard.unlock();
            transfer.connect(p, false);
            monitor();
            transfer.disconnect();
        } catch (Error const& e) {
            fail(e.message);
        } catch (...) {
            fail("Could not read torrent metadata or start the transfer.");
        }
    }

    bool preview(std::string const& source)
    {
        check(source.size() <= 65536 && source.find('\0') == source.npos, "Invalid torrent source.");
        bool magnet = lower(source.substr(0, 8)) == "magnet:?";
        auto& params = transfer.params;
        if (magnet) {
            params = lt::parse_magnet_uri("magnet:?" + source.substr(8));
            check(params.info_hashes.has_v1() || params.info_hashes.has_v2(), "Missing torrent identity.");
        } else {
            auto path = path_from(source);
            check(path.is_absolute() && lower(utf8(path.extension())) == ".torrent"
                    && fs::is_regular_file(fs::symlink_status(path)), "Choose a regular .torrent file.");
            auto size = fs::file_size(path);
            check(size > 0 && size <= max_metadata, "Torrent metadata must be at most 8 MiB.");
            std::vector<char> bytes(size);
            std::ifstream stream(path, std::ios::binary);
            check(bool(stream.read(bytes.data(), static_cast<std::streamsize>(size))), "Cannot read torrent file.");
            lt::load_torrent_limits limits;
            limits.max_buffer_size = max_metadata;
            limits.max_pieces = max_pieces;
            limits.max_decode_tokens = max_tokens;
            params = lt::load_torrent_buffer(bytes, limits);
        }

        // The browser decides where data is written and which files transfer.
        // Neither magnet hints nor the torrent's web seeds may override this.
        params.url_seeds.clear();
        params.dht_nodes.clear();
        params.file_priorities.clear();
#ifndef GRIBBLE_TORRENT_LOOPBACK
        params.peers.clear();
#endif
        check(params.trackers.size() <= 128, "Too many trackers.");
        std::erase_if(params.trackers, [](auto const& url) { return tracker_host(url).empty(); });
        params.tracker_tiers.clear();

        if (magnet) {
            Json p;
            {
                std::lock_guard guard(lock);
                if (removed)
                    return false;
                p = preferences;
            }
            transfer.connect(p, true);
            auto deadline = Clock::now() + 2min;
            while (true) {
                auto s = transfer.handle.status({});
                check(!s.errc, "Torrent metadata lookup failed.");
                if (s.has_metadata)
                    break;
                check(Clock::now() < deadline, "Torrent metadata lookup timed out.");
                std::unique_lock guard(lock);
                if (changed.wait_for(guard, 150ms, [&] { return removed; }))
                    return false;
            }
            auto info = transfer.handle.torrent_file();
            check(bool(info), "Torrent metadata unavailable.");
            auto hashes = info->info_hashes();
            check((!params.info_hashes.has_v1() || params.info_hashes.v1 == hashes.v1)
                    && (!params.info_hashes.has_v2() || params.info_hashes.v2 == hashes.v2), "Torrent identity mismatch.");
            params.ti = std::make_shared<lt::torrent_info>(*info);
            transfer.disconnect();
        }

        check(bool(params.ti), "Missing torrent metadata.");
        auto const& info = *params.ti;
        auto const& layout = info.layout();
        check(layout.num_files() <= 20000, "Torrent contains too many files.");
        validate_metainfo(info);
        validate_component(info.name());
        params.info_hashes = info.info_hashes();
        auto const& hashes = params.info_hashes;
        check(hashes.has_v1() || hashes.has_v2(), "Missing torrent identity.");
        Json rows = Json::array();
        std::set<std::string> names;
        int64_t total = 0;
        bool directory = false;
        size_t path_bytes = 0;
        for (auto index : layout.file_range()) {
            if (layout.pad_file_at(index))
                continue;
            check(!(layout.file_flags(index) & lt::file_storage::flag_symlink), "Torrent symlinks are not supported.");
            auto relative = path_from(layout.file_path(index));
            auto filename = utf8(relative);
            path_bytes += filename.size();
            check(!relative.is_absolute() && !relative.has_root_name() && utf8(*relative.begin()) == info.name()
                    && path_bytes <= 2 * 1024 * 1024 && names.insert(lower(filename)).second, "Invalid or conflicting torrent paths.");
            for (auto const& component : relative)
                validate_component(utf8(component));
            if (filename != info.name())
                directory = true;
            auto size = layout.file_size(index);
            total += size;
            rows.push_back({ { "index", static_cast<int>(index) }, { "path", filename }, { "size", size } });
        }
        check(!rows.empty() && rows.size() <= 10000, "Select a torrent with 1 to 10,000 files.");
        std::lock_guard guard(lock);
        files = std::move(rows);
        for (auto const& tracker : params.trackers)
            trackers.push_back(tracker_host(tracker));
        status["name"] = info.name();
        status["isDirectory"] = directory;
        status["totalSize"] = total;
        status["protocol"] = hashes.has_v2() ? (hashes.has_v1() ? "hybrid" : "v2") : "v1";
        if (hashes.has_v1())
            status["v1"] = hex(hashes.v1);
        if (hashes.has_v2())
            status["v2"] = hex(hashes.v2);
        return true;
    }

    void monitor()
    {
        auto& handle = transfer.handle;
        bool was_paused = false;
        for (;;) {
            std::unique_lock guard(lock);
            if (removed)
                return;
            if (paused != was_paused) {
                was_paused = paused;
                if (paused)
                    handle.pause();
                else
                    handle.resume();
            }
            if (reconfigure) {
                handle.set_download_limit(limit(preferences, "torrentDownloadKiB"));
                handle.set_upload_limit(limit(preferences, "torrentUploadKiB"));
                handle.set_max_connections(std::clamp(preferences.value("torrentPeers", 50), 1, 1000));
                reconfigure = false;
            }
            guard.unlock();
            auto s = handle.status({});
            check(!s.errc, "Torrent transfer stopped due to an error. Check file access and storage.");
            guard.lock();
            bool checking = s.state == lt::torrent_status::checking_files || s.state == lt::torrent_status::checking_resume_data;
            auto total = status.at("totalSize").get<int64_t>();
            double ratio = total > 0 ? static_cast<double>(s.all_time_upload) / static_cast<double>(total) : 0;
            status["downloadedSize"] = std::min(total, s.total_wanted_done);
            status["uploadedSize"] = s.all_time_upload;
            // Finished time excludes pauses and covers partial file selections.
            status["seedSeconds"] = s.finished_duration.count();
            status["bytesPerSecond"] = paused ? 0 : s.download_payload_rate;
            status["uploadBytesPerSecond"] = paused ? 0 : s.upload_payload_rate;
            status["peers"] = s.num_peers;
            status["seeds"] = s.num_seeds;
            status["ratio"] = ratio;
            if (!paused && !checking && s.is_finished) {
                auto target = preferences.value("torrentRatio", 1.);
                auto minutes = preferences.value("torrentMinutes", 60);
                if (!transfer.uploading || !preferences.value("torrentSeed", false)
                    || (target > 0 && ratio >= target) || (minutes > 0 && s.finished_duration >= std::chrono::minutes(minutes))) {
                    guard.unlock();
                    transfer.disconnect();
                    guard.lock();
                    status["downloadedSize"] = total;
                    status["state"] = "complete";
                    return;
                }
                status["state"] = "seeding";
            } else {
                status["state"] = paused ? "paused" : checking ? "checking" : "running";
            }
            changed.wait_for(guard, 250ms, [&] { return removed || was_paused != paused || reconfigure; });
        }
    }

    Json command(std::string const& op, Json const& request)
    {
        std::lock_guard guard(lock);
        if (op == "status") {
            auto result = status;
            if (request.value("details", false) && !files.empty()) {
                result["files"] = files;
                result["trackers"] = trackers;
            }
            return result;
        }
        auto p = request.value("preferences", preferences);
        check_preferences(p);
        if (op == "start") {
            check(status.at("state") == "ready" && !start_requested, "No ready preview.");
            auto root = path_from(request.at("directory").get<std::string>());
            check(root.is_absolute(), "Choose an absolute torrent destination.");
            root = fs::canonical(root);
            bool resume = request.value("resume", false);
            validate_destination(root, files, resume);
            auto const& selection = request.at("files");
            check(selection.is_array() && !selection.empty() && selection.size() <= files.size(), "Select at least one file.");
            auto& params = transfer.params;
            // Rechecking files reconstructs downloaded bytes, but cannot
            // reconstruct the sharing budget already spent in earlier sessions.
            params.total_uploaded = resume ? request.value("uploadedSize", int64_t { 0 }) : 0;
            params.finished_time = resume ? request.value("seedSeconds", 0) : 0;
            check(params.total_uploaded >= 0 && params.total_uploaded <= (int64_t { 1 } << 62)
                    && params.finished_time >= 0 && params.finished_time <= 1000000000,
                "Invalid torrent sharing counters.");
            status["uploadedSize"] = params.total_uploaded;
            status["seedSeconds"] = params.finished_time;
            auto const& layout = params.ti->layout();
            params.file_priorities.assign(static_cast<size_t>(layout.num_files()), lt::dont_download);
            int64_t size = 0;
            for (auto const& index : selection) {
                check(index.is_number_integer() && index >= 0 && index < layout.num_files(), "Invalid file index.");
                auto i = index.get<int>();
                auto& priority = params.file_priorities[static_cast<size_t>(i)];
                check(priority == lt::dont_download && !layout.pad_file_at(lt::file_index_t(i)), "Invalid file selection.");
                priority = lt::default_priority;
                size += layout.file_size(lt::file_index_t(i));
            }
            // Also check libtorrent's implicit partial-piece file. A link here
            // could otherwise redirect partial writes outside the chosen root.
            auto target = root / path_from(params.ti->name());
            auto part = root / ("." + hex(params.info_hashes.get_best()) + ".parts");
            auto mode = fs::symlink_status(part);
            check(target != part && (!fs::exists(mode) || (resume && fs::is_regular_file(mode) && fs::hard_link_count(part) == 1)), "Unsafe partial file in torrent destination.");
            auto native = root.make_preferred().u8string();
            params.save_path.assign(reinterpret_cast<char const*>(native.data()), native.size());
            if (!resume)
                reserve_target(target, status.at("isDirectory").get<bool>());
            status["destination"] = utf8(target);
            status["totalSize"] = size;
            status["state"] = "checking";
            start_requested = true;
            preferences = std::move(p);
        } else if (op == "pause" || op == "resume") {
            check(start_requested && status.at("state") != "failed" && status.at("state") != "complete", "No active transfer.");
            paused = op == "pause";
            status["state"] = paused ? "paused" : "checking";
        } else if (op == "configure") {
            if (start_requested || status.at("state") == "resolving") {
                for (auto key : { "torrentUpload", "torrentDHT", "torrentLSD", "torrentPEX", "torrentPort", "torrentIPv4Only", "torrentTrackers" })
                    check(preferences.value(key, Json(nullptr)) == p.value(key, Json(nullptr)), "Network policy changed. Restart this transfer.");
            }
            preferences = std::move(p);
            reconfigure = true;
        } else {
            throw Error { "Unknown torrent command." };
        }
        changed.notify_one();
        return Json::object();
    }
};
}

struct GribbleTorrentEngine {
    std::mutex lock;
    std::map<std::string, std::unique_ptr<Job>> jobs;

    Json request(Json const& request)
    {
        auto id = request.at("id").get<std::string>();
        auto op = request.at("op").get<std::string>();
        check(!id.empty() && id.size() <= 128, "Invalid torrent ID.");
        std::lock_guard guard(lock);
        if (op == "preview") {
            auto p = request.value("preferences", Json::object());
            check_preferences(p);
            check(jobs.size() < 64 && !jobs.contains(id), "Too many active torrents or duplicate ID.");
            jobs.emplace(id, std::make_unique<Job>(request.at("source").get<std::string>(), std::move(p)));
            return Json::object();
        }
        if (op == "remove") {
            jobs.erase(id);
            return Json::object();
        }
        auto it = jobs.find(id);
        check(it != jobs.end(), "Unknown torrent ID.");
        return it->second->command(op, request);
    }
};

extern "C" GribbleTorrentEngine* gribble_torrent_create()
{
    try {
        return new GribbleTorrentEngine;
    } catch (...) {
        return nullptr;
    }
}

extern "C" void gribble_torrent_destroy(GribbleTorrentEngine* engine)
{
    delete engine;
}

extern "C" char* gribble_torrent_request(GribbleTorrentEngine* engine, char const* request)
{
    try {
        Json response;
        try {
            check(engine && request && std::strlen(request) <= 1024 * 1024, "Invalid torrent command.");
            response = engine->request(Json::parse(request));
        } catch (Error const& e) {
            response = { { "error", e.message } };
        } catch (...) {
            response = { { "error", "Malformed torrent request or inaccessible destination." } };
        }
        auto text = response.dump();
        auto* data = static_cast<char*>(std::malloc(text.size() + 1));
        if (data)
            std::memcpy(data, text.c_str(), text.size() + 1);
        return data;
    } catch (...) {
        return nullptr;
    }
}

extern "C" void gribble_torrent_free(char* response)
{
    std::free(response);
}
