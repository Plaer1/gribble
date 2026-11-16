/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/DashboardMemoryDiagnostics.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_set>

#if defined(__linux__)
#    include <dirent.h>
#    include <fcntl.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

namespace Ladybird {

using namespace std::string_view_literals;

#if defined(__linux__)
static constexpr size_t MAX_PIDS = 128;
static constexpr size_t MAX_FDS_PER_PROCESS = 64;
static constexpr size_t MAX_FDS_TOTAL = 512;
static constexpr size_t MAX_FDINFO_BYTES = 4096;
static constexpr size_t MAX_FDINFO_TOTAL_BYTES = 2 * 1024 * 1024;
static constexpr size_t MAX_SMAPS_BYTES = 64 * 1024;
static constexpr size_t MAX_SMAPS_TOTAL_BYTES = 2 * 1024 * 1024;
static constexpr auto MAX_TRAVERSAL_TIME = std::chrono::milliseconds(50);
#endif

static std::string_view trim(std::string_view value)
{
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r'))
        value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r'))
        value.remove_suffix(1);
    return value;
}

static std::optional<uint64_t> decimal(std::string_view value)
{
    value = trim(value);
    if (value.empty())
        return {};
    uint64_t result = 0;
    auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (error != std::errc {} || end != value.data() + value.size())
        return {};
    return result;
}

static std::optional<uint64_t> kilobytes(std::string_view value)
{
    constexpr uint64_t multiplier = 1024;
    auto amount = decimal(value);
    if (!amount || *amount > UINT64_MAX / multiplier)
        return {};
    return *amount * multiplier;
}

static bool add_saturating(uint64_t& total, uint64_t value)
{
    if (value > UINT64_MAX - total)
        return false;
    total += value;
    return true;
}

std::optional<uint64_t> parse_dashboard_pss(std::string_view text)
{
    constexpr std::string_view key = "Pss:";
    size_t position = 0;
    while (position < text.size()) {
        auto end = text.find('\n', position);
        if (end == std::string_view::npos)
            end = text.size();
        auto line = trim(text.substr(position, end - position));
        if (line.starts_with(key)) {
            auto value = trim(line.substr(key.size()));
            auto unit = value.find(" kB");
            if (unit == std::string_view::npos || !trim(value.substr(unit + 3)).empty())
                return {};
            return kilobytes(value.substr(0, unit));
        }
        position = end + (end < text.size());
    }
    return {};
}

static std::optional<uint64_t> value_after_colon(std::string_view line, std::string_view key, bool& malformed)
{
    if (!line.starts_with(key))
        return {};
    auto value = trim(line.substr(key.size()));
    auto unit = value.find(" KiB");
    if (unit != std::string_view::npos) {
        if (!trim(value.substr(unit + 4)).empty()) {
            malformed = true;
            return {};
        }
        auto parsed = kilobytes(value.substr(0, unit));
        if (!parsed)
            malformed = true;
        return parsed;
    }
    auto parsed = decimal(value);
    if (!parsed)
        malformed = true;
    return parsed;
}

std::optional<DashboardDrmClientInfo> parse_dashboard_drm_fdinfo(std::string_view text)
{
    DashboardDrmClientInfo info;
    bool saw_drm_field = false;
    bool malformed = false;
    size_t position = 0;
    while (position < text.size()) {
        auto end = text.find('\n', position);
        if (end == std::string_view::npos)
            end = text.size();
        auto line = trim(text.substr(position, end - position));
        if (line.starts_with("drm-client-id:"sv)) {
            saw_drm_field = true;
            info.client_id = value_after_colon(line, "drm-client-id:"sv, malformed);
        } else if (line.starts_with("drm-pdev:"sv)) {
            auto value = trim(line.substr("drm-pdev:"sv.size()));
            if (!value.empty() && value.size() <= 64)
                info.device = std::string(value);
        } else if (line.starts_with("drm-memory-vram:"sv)) {
            saw_drm_field = true;
            info.vram_bytes = value_after_colon(line, "drm-memory-vram:"sv, malformed);
        } else if (line.starts_with("drm-memory-gtt:"sv)) {
            saw_drm_field = true;
            info.gtt_bytes = value_after_colon(line, "drm-memory-gtt:"sv, malformed);
        }
        position = end + (end < text.size());
    }
    if (!saw_drm_field)
        return {};
    // Invalid values become unknown. The caller will mark coverage partial rather than treating them as zero.
    if (malformed) {
        if (info.vram_bytes.has_value())
            info.vram_bytes.reset();
        if (info.gtt_bytes.has_value())
            info.gtt_bytes.reset();
    }
    return info;
}

void account_dashboard_drm_clients(std::vector<DashboardDrmClientInfo> const& clients, DashboardMemoryDiagnostics& result)
{
    struct ClientKey {
        std::string device;
        uint64_t id;
        bool operator==(ClientKey const&) const = default;
    };
    struct Hash {
        size_t operator()(ClientKey const& key) const
        {
            return std::hash<std::string> {}(key.device) ^ (std::hash<uint64_t> {}(key.id) << 1);
        }
    };
    std::unordered_set<ClientKey, Hash> seen;
    bool vram_complete = true;
    bool gtt_complete = true;
    bool found_drm_client = false;
    for (auto const& client : clients) {
        found_drm_client = true;
        if (!client.client_id || !client.device || client.device->empty()) {
            vram_complete = false;
            gtt_complete = false;
            continue;
        }
        if (!seen.insert({ *client.device, *client.client_id }).second)
            continue;
        if (client.vram_bytes) {
            if (!add_saturating(result.vram_bytes, *client.vram_bytes))
                vram_complete = false;
            else
                ++result.vram_client_count;
        } else {
            vram_complete = false;
        }
        if (client.gtt_bytes) {
            if (!add_saturating(result.gtt_bytes, *client.gtt_bytes))
                gtt_complete = false;
            else
                ++result.gtt_client_count;
        } else {
            gtt_complete = false;
        }
    }
    result.vram_available = found_drm_client && result.vram_client_count > 0;
    result.gtt_available = found_drm_client && result.gtt_client_count > 0;
    result.vram_complete = result.vram_available && vram_complete;
    result.gtt_complete = result.gtt_available && gtt_complete;
    result.drm_coverage_complete = found_drm_client && vram_complete && gtt_complete;
}

#if defined(__linux__)
static std::optional<std::string> read_bounded(std::string const& path, size_t limit, size_t& bytes_read)
{
    auto fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return {};
    std::string contents;
    char buffer[4096];
    while (contents.size() < limit) {
        auto remaining = limit - contents.size();
        auto amount = read(fd, buffer, std::min(sizeof(buffer), remaining));
        if (amount < 0 && errno == EINTR)
            continue;
        if (amount < 0) {
            close(fd);
            return {};
        }
        if (amount == 0)
            break;
        contents.append(buffer, static_cast<size_t>(amount));
        bytes_read += static_cast<size_t>(amount);
    }
    close(fd);
    if (contents.size() == limit)
        return {};
    return contents;
}

static std::optional<std::string> read_bounded(std::string const& path, size_t limit)
{
    size_t ignored = 0;
    return read_bounded(path, limit, ignored);
}

static std::optional<uint64_t> parse_meminfo_value(std::string_view text, std::string_view key)
{
    size_t position = 0;
    while (position < text.size()) {
        auto end = text.find('\n', position);
        if (end == std::string_view::npos)
            end = text.size();
        auto line = trim(text.substr(position, end - position));
        if (line.starts_with(key)) {
            auto value = trim(line.substr(key.size()));
            auto unit = value.find(" kB");
            if (unit == std::string_view::npos || !trim(value.substr(unit + 3)).empty())
                return {};
            return kilobytes(value.substr(0, unit));
        }
        position = end + (end < text.size());
    }
    return {};
}

static std::optional<double> parse_psi_avg10(std::string_view text, std::string_view wanted)
{
    size_t position = 0;
    while (position < text.size()) {
        auto end = text.find('\n', position);
        if (end == std::string_view::npos)
            end = text.size();
        auto line = text.substr(position, end - position);
        if (line.starts_with(wanted)) {
            auto marker = line.find("avg10=");
            if (marker == std::string_view::npos)
                return {};
            auto value = line.substr(marker + 6);
            auto value_end = value.find(' ');
            if (value_end != std::string_view::npos)
                value = value.substr(0, value_end);
            double parsed = 0;
            auto [last, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (error != std::errc {} || last != value.data() + value.size() || !std::isfinite(parsed) || parsed < 0)
                return {};
            return parsed;
        }
        position = end + (end < text.size());
    }
    return {};
}
#endif

DashboardMemoryDiagnostics collect_dashboard_memory_diagnostics(std::vector<int> const& owned_pids)
{
    DashboardMemoryDiagnostics result;
#if defined(__linux__)
    auto meminfo = read_bounded("/proc/meminfo", 32 * 1024);
    if (meminfo) {
        result.host_available_bytes = parse_meminfo_value(*meminfo, "MemAvailable:"sv);
        result.swap_free_bytes = parse_meminfo_value(*meminfo, "SwapFree:"sv);
    }
    if (auto pressure = read_bounded("/proc/pressure/memory", 4096)) {
        result.psi_memory_some_avg10 = parse_psi_avg10(*pressure, "some "sv);
        result.psi_memory_full_avg10 = parse_psi_avg10(*pressure, "full "sv);
    }

    std::unordered_set<int> seen_pids;
    std::vector<DashboardDrmClientInfo> drm_clients;
    size_t fd_count = 0;
    size_t fdinfo_bytes = 0;
    size_t smaps_bytes = 0;
    bool pss_complete = !owned_pids.empty();
    bool drm_coverage_complete = true;
    size_t accepted_pids = 0;
    auto deadline = std::chrono::steady_clock::now() + MAX_TRAVERSAL_TIME;
    for (auto pid : owned_pids) {
        if (pid <= 0)
            continue;
        if (!seen_pids.insert(pid).second)
            continue;
        if (accepted_pids >= MAX_PIDS || std::chrono::steady_clock::now() >= deadline) {
            pss_complete = false;
            drm_coverage_complete = false;
            break;
        }
        ++accepted_pids;
        std::string proc_path = "/proc/" + std::to_string(pid);
        if (smaps_bytes < MAX_SMAPS_TOTAL_BYTES) {
            auto smaps = read_bounded(proc_path + "/smaps_rollup", MAX_SMAPS_BYTES, smaps_bytes);
            if (smaps) {
                auto pss = parse_dashboard_pss(*smaps);
                if (pss && add_saturating(result.pss_bytes, *pss))
                    ++result.pss_process_count;
                else
                    pss_complete = false;
            } else {
                pss_complete = false;
            }
        } else {
            pss_complete = false;
        }

        DIR* directory = opendir((proc_path + "/fdinfo").c_str());
        if (!directory) {
            drm_coverage_complete = false;
            continue;
        }
        size_t process_fds = 0;
        size_t entries_seen = 0;
        while (auto* entry = readdir(directory)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                drm_coverage_complete = false;
                break;
            }
            if (entry->d_name[0] == '.')
                continue;
            if (++entries_seen > MAX_FDS_PER_PROCESS * 2 || process_fds >= MAX_FDS_PER_PROCESS || fd_count >= MAX_FDS_TOTAL || fdinfo_bytes >= MAX_FDINFO_TOTAL_BYTES) {
                drm_coverage_complete = false;
                break;
            }
            if (!std::all_of(entry->d_name, entry->d_name + std::char_traits<char>::length(entry->d_name), [](char c) { return c >= '0' && c <= '9'; }))
                continue;
            ++process_fds;
            ++fd_count;
            auto remaining = MAX_FDINFO_TOTAL_BYTES - fdinfo_bytes;
            auto fdinfo = read_bounded(proc_path + "/fdinfo/" + entry->d_name, std::min(MAX_FDINFO_BYTES, remaining), fdinfo_bytes);
            if (!fdinfo) {
                // Permission failures, concurrent close, and oversized entries mean unknown coverage.
                drm_coverage_complete = false;
                continue;
            }
            if (auto client = parse_dashboard_drm_fdinfo(*fdinfo))
                drm_clients.push_back(std::move(*client));
        }
        closedir(directory);
    }
    result.pss_available = result.pss_process_count > 0;
    result.pss_complete = result.pss_available && pss_complete && result.pss_process_count == accepted_pids;
    account_dashboard_drm_clients(drm_clients, result);
    result.drm_coverage_complete &= drm_coverage_complete;
    result.vram_complete &= drm_coverage_complete;
    result.gtt_complete &= drm_coverage_complete;
#else
    (void)owned_pids;
#endif
    return result;
}

}
