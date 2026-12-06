/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>

namespace WebView::Identity {

enum class NavigatorOverrideProperty : u8 {
    UserAgent,
    AppVersion,
    Platform,
    Vendor,
    Product,
    Oscpu,
    ProductSub,
    BuildID,
    UserAgentData,
};

enum class NavigatorOverrideKind : u8 {
    Value,
    Empty,
    Delete,
};

struct WEBVIEW_API NavigatorOverride {
    NavigatorOverrideProperty property;
    NavigatorOverrideKind kind;
    String value;
};

// One row in Ray's `parser` map: the key is the exact user-agent string.
struct WEBVIEW_API NavigatorOverrideEntry {
    String user_agent;
    Vector<NavigatorOverride> overrides;
};

class WEBVIEW_API NavigatorOverrides {
public:
    static constexpr size_t maximum_document_bytes = 256 * 1024;
    static constexpr size_t maximum_entries = 256;
    static constexpr size_t maximum_properties_per_entry = 32;
    static constexpr size_t maximum_user_agent_bytes = 4096;
    static constexpr size_t maximum_value_bytes = 4096;

    // Parses the Ray-style `parser` object, not its enclosing preferences.
    static ErrorOr<Vector<NavigatorOverrideEntry>> parse(StringView);
    static ErrorOr<String> serialize(ReadonlySpan<NavigatorOverrideEntry>);
};

}
