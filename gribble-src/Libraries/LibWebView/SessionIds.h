/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Types.h>

namespace WebView {

using SessionWindowId = i64;
using SessionTabId = i64;
using SessionCloseSequence = i64;

// A UI-owned SessionStore tab ID plus an incarnation, stable across restarts but never reused when
// a logical tab is newly created after its prior row has been deleted. Hub binds this identity to
// one live View; it is not derived from a renderer, page, or Hub view ID.
struct LogicalTabIdentity {
    SessionTabId tab_id { 0 };
    String incarnation;

    bool is_valid() const
    {
        if (tab_id <= 0 || incarnation.bytes_as_string_view().length() != 32)
            return false;
        for (auto ch : incarnation.bytes_as_string_view()) {
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
                return false;
        }
        return true;
    }

    bool operator==(LogicalTabIdentity const&) const = default;
};

enum class TabRestoreDisposition : u8 {
    NativeSessionRestore,
    HubCandidateWake,
    FailedClosed,
};

}
