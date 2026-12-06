/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Types.h>
#include <AK/Vector.h>

namespace WebView::Customization {

struct SiteHotlistRow {
    String installation_id;
    String installation_incarnation;
    u32 active_revision { 0 };
    bool is_style { false };
    String name;
    bool enabled { false };
    bool site_disabled { false };
    bool metadata_matches { false };
    bool metadata_preview_unavailable { false };
    u64 matching_style_sections { 0 };
    u64 total_style_sections { 0 };
    String script_activity { "pending"_string };
    bool style_active_here { false };
    bool style_activity_known { false };
};

struct SiteHotlistPage {
    u64 request_id { 0 };
    String current_url;
    bool is_private { false };
    bool scripts_globally_enabled { true };
    bool styles_globally_enabled { true };
    u64 activity_revision { 0 };
    u32 executed_script_count { 0 };
    u32 active_style_count { 0 };
    bool activity_complete { false };
    Vector<SiteHotlistRow> rows;
    u64 offset { 0 };
    u64 next_offset { 0 };
    bool has_more { false };
    bool has_more_activity { false };
    String error;
};

}
