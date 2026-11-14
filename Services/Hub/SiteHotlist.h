/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ErrorOr.h>
#include <AK/StringView.h>
#include <LibWebView/Customization/SiteHotlist.h>

namespace Hub {
class View;

ErrorOr<WebView::Customization::SiteHotlistPage> query_site_customization_hotlist(View&, u64 request_id, StringView expected_url, u64 offset);
ErrorOr<void> set_site_customization_disabled(View&, StringView expected_url, StringView installation_id, StringView installation_incarnation, u32 active_revision, bool disabled);

}
