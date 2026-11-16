/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/DashboardMemoryDiagnostics.h>

using namespace Ladybird;
using namespace std::string_view_literals;

TEST_CASE(pss_requires_a_valid_kilobyte_value)
{
    EXPECT_EQ(parse_dashboard_pss("Rss: 3 kB\nPss: 2048 kB\n"sv).value_or(0), 2'097'152u);
    EXPECT(!parse_dashboard_pss("Rss: 3 kB\n"sv).has_value());
    EXPECT(!parse_dashboard_pss("Pss: broken kB\n"sv).has_value());
    EXPECT(!parse_dashboard_pss("Pss: 18446744073709551615 kB\n"sv).has_value());
}

TEST_CASE(drm_clients_deduplicate_by_device_and_client_identity)
{
    auto first = parse_dashboard_drm_fdinfo("drm-client-id: 7\ndrm-pdev: 0000:03:00.0\ndrm-memory-vram: 10 KiB\ndrm-memory-gtt: 20 KiB\n"sv);
    auto duplicate_fd = parse_dashboard_drm_fdinfo("drm-client-id: 7\ndrm-pdev: 0000:03:00.0\ndrm-memory-vram: 10 KiB\ndrm-memory-gtt: 20 KiB\n"sv);
    auto other_device = parse_dashboard_drm_fdinfo("drm-client-id: 7\ndrm-pdev: 0000:04:00.0\ndrm-memory-vram: 30 KiB\ndrm-memory-gtt: 40 KiB\n"sv);
    ASSERT(first.has_value());
    ASSERT(duplicate_fd.has_value());
    ASSERT(other_device.has_value());

    DashboardMemoryDiagnostics result;
    account_dashboard_drm_clients({ *first, *duplicate_fd, *other_device }, result);
    EXPECT_EQ(result.vram_bytes, 40 * 1024u);
    EXPECT_EQ(result.gtt_bytes, 60 * 1024u);
    EXPECT_EQ(result.vram_client_count, 2u);
    EXPECT_EQ(result.gtt_client_count, 2u);
    EXPECT(result.vram_complete);
    EXPECT(result.gtt_complete);
}

TEST_CASE(missing_malformed_and_overflow_counters_stay_unknown)
{
    auto missing_client = parse_dashboard_drm_fdinfo("drm-memory-vram: 12 KiB\ndrm-memory-gtt: 16 KiB\n"sv);
    auto malformed = parse_dashboard_drm_fdinfo("drm-client-id: 8\ndrm-pdev: 0000:03:00.0\ndrm-memory-vram: nope KiB\ndrm-memory-gtt: 16 KiB\n"sv);
    auto overflow = parse_dashboard_drm_fdinfo("drm-client-id: 9\ndrm-pdev: 0000:03:00.0\ndrm-memory-vram: 18446744073709551615 KiB\ndrm-memory-gtt: 16 KiB\n"sv);
    EXPECT(missing_client.has_value());
    EXPECT(malformed.has_value());
    EXPECT(overflow.has_value());
    EXPECT(!malformed->vram_bytes.has_value());
    EXPECT(!overflow->vram_bytes.has_value());

    DashboardMemoryDiagnostics result;
    account_dashboard_drm_clients({ *missing_client, *malformed, *overflow }, result);
    EXPECT(!result.vram_complete);
    EXPECT(!result.gtt_complete);
    EXPECT(!result.drm_coverage_complete);
}
