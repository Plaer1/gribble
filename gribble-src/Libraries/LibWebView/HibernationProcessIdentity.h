/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Types.h>
#include <LibWebView/Export.h>

namespace WebView {

struct WEBVIEW_API HibernationProcessBirthIdentity {
    String boot_id;
    i64 pid { 0 };
    u64 start_time_ticks { 0 };
    u64 child_id { 0 };
    bool operator==(HibernationProcessBirthIdentity const&) const = default;
};

// The process's pidfs inode distinguishes struct-pid instances even when a PID is recycled at the same proc-stat tick.
struct WEBVIEW_API HibernationVerifiedProcessIdentity {
    HibernationProcessBirthIdentity birth;
    u64 pidfs_inode { 0 };

    bool operator==(HibernationVerifiedProcessIdentity const&) const = default;
};

}
