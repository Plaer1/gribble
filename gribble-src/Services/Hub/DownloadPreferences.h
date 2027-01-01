/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>

namespace Hub {

// Shared by normal and ephemeral queues. The owning DownloadCenter handles
// persistence and mutations atomically with the existing picker preferences.
struct DownloadPreferences {
    String save_directory;
    bool ask_where_to_save { false };
    bool remember_directory { false };

    bool torrent_enabled { true };
    String torrent_directory;
    bool torrent_start_paused { false };
    bool torrent_resume { false };
    u32 torrent_active { 2 };
    u32 torrent_peers { 50 };
    u32 torrent_download_kib { 0 };
    u32 torrent_upload_kib { 0 };
    bool torrent_upload { false };
    bool torrent_seed { false };
    double torrent_ratio { 1.0 };
    u32 torrent_minutes { 60 };
    bool torrent_dht { true };
    bool torrent_lsd { false };
    u32 torrent_port { 0 };
    bool torrent_upnp { false };
    bool torrent_pex { false };
    bool torrent_tcp { true };
    bool torrent_utp { false };
    bool torrent_ipv4_only { false };
    String torrent_interface;
    String torrent_proxy;
    bool torrent_trackers { true };

    Optional<String> apply_download_preferences(JsonObject const&, bool validate_directories = true);
    void write_download_preferences(JsonObject&) const;
};

}
