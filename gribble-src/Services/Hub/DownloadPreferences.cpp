/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <Hub/DownloadPreferences.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <cmath>
#ifdef AK_OS_WINDOWS
#    include <LibFileSystem/DirectoryAccessWindows.h>
#else
#    include <unistd.h>
#endif

namespace Hub {

namespace {
struct Switch {
    StringView key;
    bool DownloadPreferences::*field;
};

constexpr Switch switches[] {
    { "askWhereToSave"sv, &DownloadPreferences::ask_where_to_save },
    { "rememberDirectory"sv, &DownloadPreferences::remember_directory },
    { "torrentEnabled"sv, &DownloadPreferences::torrent_enabled },
    { "torrentStartPaused"sv, &DownloadPreferences::torrent_start_paused },
    { "torrentResume"sv, &DownloadPreferences::torrent_resume },
    { "torrentUpload"sv, &DownloadPreferences::torrent_upload },
    { "torrentSeed"sv, &DownloadPreferences::torrent_seed },
    { "torrentDHT"sv, &DownloadPreferences::torrent_dht },
    { "torrentLSD"sv, &DownloadPreferences::torrent_lsd },
    { "torrentUPnP"sv, &DownloadPreferences::torrent_upnp },
    { "torrentPEX"sv, &DownloadPreferences::torrent_pex },
    { "torrentTCP"sv, &DownloadPreferences::torrent_tcp },
    { "torrentUTP"sv, &DownloadPreferences::torrent_utp },
    { "torrentIPv4Only"sv, &DownloadPreferences::torrent_ipv4_only },
    { "torrentTrackers"sv, &DownloadPreferences::torrent_trackers },
};

struct Limit {
    StringView key;
    u32 DownloadPreferences::*field;
    u32 minimum;
    u32 maximum;
};

constexpr Limit limits[] {
    { "torrentActive"sv, &DownloadPreferences::torrent_active, 1, 16 },
    { "torrentPeers"sv, &DownloadPreferences::torrent_peers, 1, 1000 },
    { "torrentDownloadKiB"sv, &DownloadPreferences::torrent_download_kib, 0, 4'194'303 },
    { "torrentUploadKiB"sv, &DownloadPreferences::torrent_upload_kib, 0, 4'194'303 },
    { "torrentMinutes"sv, &DownloadPreferences::torrent_minutes, 0, 525'600 },
    { "torrentPort"sv, &DownloadPreferences::torrent_port, 0, 65'535 },
};

struct Text {
    StringView key;
    String DownloadPreferences::*field;
    size_t maximum;
    bool is_directory;
};

constexpr Text texts[] {
    { "saveDirectory"sv, &DownloadPreferences::save_directory, 4096, true },
    { "torrentDirectory"sv, &DownloadPreferences::torrent_directory, 4096, true },
    { "torrentInterface"sv, &DownloadPreferences::torrent_interface, 128, false },
    { "torrentProxy"sv, &DownloadPreferences::torrent_proxy, 512, false },
};

bool valid_directory(StringView path, bool validate_access)
{
    if (path.is_empty())
        return true;
#ifdef AK_OS_WINDOWS
    if (!validate_access)
        return FileSystem::is_absolute_directory_path(path);
    return !FileSystem::check_directory_write_access(path).is_error();
#else
    if (!path.starts_with('/'))
        return false;
    if (!validate_access)
        return true;
    if (!FileSystem::is_directory(path))
        return false;
    return !Core::System::access(path, W_OK | X_OK).is_error();
#endif
}
}

Optional<String> DownloadPreferences::apply_download_preferences(JsonObject const& patch, bool validate_directories)
{
    auto next = *this;
    for (auto const& setting : switches) {
        if (!patch.has(setting.key))
            continue;
        auto value = patch.get_bool(setting.key);
        if (!value.has_value())
            return MUST(String::formatted("{} must be a switch.", setting.key));
        next.*setting.field = *value;
    }
    for (auto const& setting : limits) {
        if (!patch.has(setting.key))
            continue;
        auto value = patch.get_integer<u32>(setting.key);
        if (!value.has_value() || *value < setting.minimum || *value > setting.maximum)
            return MUST(String::formatted("{} must be an integer between {} and {}.", setting.key, setting.minimum, setting.maximum));
        next.*setting.field = *value;
    }
    for (auto const& setting : texts) {
        if (!patch.has(setting.key))
            continue;
        auto value = patch.get_string(setting.key);
        if (!value.has_value() || value->bytes().size() > setting.maximum)
            return MUST(String::formatted("{} must be text up to {} bytes.", setting.key, setting.maximum));
        for (auto ch : value->bytes()) {
            if (ch < 0x20 || ch == 0x7f)
                return "Control characters are not allowed in download settings."_string;
        }
        if (setting.is_directory && !valid_directory(value->bytes_as_string_view(), validate_directories))
            return "Choose an existing writable download folder."_string;
        next.*setting.field = *value;
    }
    if (!next.torrent_proxy.is_empty() || !next.torrent_interface.is_empty() || next.torrent_upnp || next.torrent_utp || !next.torrent_tcp)
        return "Unsupported torrent network setting. This build requires TCP without a proxy, interface binding, uTP or UPnP."_string;
    if (patch.has("torrentRatio"sv)) {
        auto ratio = patch.get_double_with_precision_loss("torrentRatio"sv);
        if (!ratio.has_value() || !std::isfinite(*ratio) || *ratio < 0 || *ratio > 1000)
            return "The seeding ratio must be between 0 and 1000."_string;
        next.torrent_ratio = *ratio;
    }
    if (next.torrent_seed && !next.torrent_upload)
        return "Enable uploading before seeding."_string;
    *this = move(next);
    return {};
}

void DownloadPreferences::write_download_preferences(JsonObject& result) const
{
    for (auto const& setting : switches)
        result.set(setting.key, this->*setting.field);
    for (auto const& setting : limits)
        result.set(setting.key, this->*setting.field);
    for (auto const& setting : texts)
        result.set(setting.key, this->*setting.field);
    result.set("torrentRatio"sv, torrent_ratio);
}

}
