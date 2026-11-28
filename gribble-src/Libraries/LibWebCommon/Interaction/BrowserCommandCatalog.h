/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebCommon/Export.h>
#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/StringView.h>
#include <AK/Types.h>

namespace Web::Interaction {

// These bits describe which live, native inputs a command needs. They are metadata for browser-owned
// consumers, not authority supplied by page script.
enum BrowserCommandContext : u16 {
    BrowserCommandWindow = 1 << 0,
    BrowserCommandActiveTab = 1 << 1,
    BrowserCommandHoveredLink = 1 << 2,
    BrowserCommandSelectedText = 1 << 3,
    BrowserCommandSiteHost = 1 << 4,
    BrowserCommandBookmarkItem = 1 << 5,
    BrowserCommandImage = 1 << 6,
    BrowserCommandMedia = 1 << 7,
    BrowserCommandDebugTools = 1 << 8,
    BrowserCommandStack = 1 << 9,
};

struct BrowserCommandDescriptor {
    StringView id;
    StringView label;
    StringView category;
    StringView description;
    u16 required_contexts;
};

WEBCOMMON_API ReadonlySpan<BrowserCommandDescriptor const> browser_command_catalog();
WEBCOMMON_API Optional<BrowserCommandDescriptor const&> browser_command_by_id(StringView);

}
