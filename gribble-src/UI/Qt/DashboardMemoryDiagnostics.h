/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Ladybird {

struct DashboardMemoryDiagnostics {
    bool pss_available { false };
    bool pss_complete { false };
    uint64_t pss_bytes { 0 };
    size_t pss_process_count { 0 };

    bool vram_available { false };
    bool vram_complete { false };
    uint64_t vram_bytes { 0 };
    size_t vram_client_count { 0 };
    bool gtt_available { false };
    bool gtt_complete { false };
    uint64_t gtt_bytes { 0 };
    size_t gtt_client_count { 0 };
    bool drm_coverage_complete { false };

    std::optional<uint64_t> host_available_bytes;
    std::optional<uint64_t> swap_free_bytes;
    std::optional<double> psi_memory_some_avg10;
    std::optional<double> psi_memory_full_avg10;
};

struct DashboardDrmClientInfo {
    std::optional<uint64_t> client_id;
    std::optional<std::string> device;
    std::optional<uint64_t> vram_bytes;
    std::optional<uint64_t> gtt_bytes;
};

// These parsers are intentionally independent of /proc so accounting edge cases are deterministic in tests.
std::optional<uint64_t> parse_dashboard_pss(std::string_view smaps_rollup);
std::optional<DashboardDrmClientInfo> parse_dashboard_drm_fdinfo(std::string_view fdinfo);
void account_dashboard_drm_clients(std::vector<DashboardDrmClientInfo> const&, DashboardMemoryDiagnostics&);

DashboardMemoryDiagnostics collect_dashboard_memory_diagnostics(std::vector<int> const& owned_pids);

}
