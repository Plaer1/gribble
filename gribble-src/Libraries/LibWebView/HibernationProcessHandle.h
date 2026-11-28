/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Types.h>
#include <LibWebView/ChildIdentity.h>
#include <LibWebView/Export.h>
#include <LibWebView/HibernationProcessIdentity.h>

namespace WebView {

class ProcessManager;

struct HibernationProcessStatIdentity {
    pid_t pid { -1 };
    u64 start_time_ticks { 0 };
};

class WEBVIEW_API HibernationProcessHandle {
public:
    HibernationProcessHandle(HibernationProcessHandle const&) = delete;
    HibernationProcessHandle& operator=(HibernationProcessHandle const&) = delete;
    HibernationProcessHandle(HibernationProcessHandle&&);
    HibernationProcessHandle& operator=(HibernationProcessHandle&&);
    ~HibernationProcessHandle();

    // Parses only the stable PID and field 22 from /proc/PID/stat. The parenthesized comm field may contain spaces,
    // parentheses, or newlines; callers must not split on its first closing parenthesis.
    static ErrorOr<HibernationProcessStatIdentity> parse_proc_stat(StringView);

    // Captures metadata for a ChildIdentity supplied by its owner. This does not prove ProcessManager registration,
    // current wait ownership, or permission to release a host; those checks belong to the future coordinator.
    static ErrorOr<HibernationProcessHandle> capture(ChildIdentity);

    // Returns an empty Optional when a well-formed recorded process is absent, from another boot, or has a different
    // pidfs identity. Unsupported/ambiguous identity checks return an error and never fall back to kill(pid).
    static ErrorOr<Optional<HibernationProcessHandle>> probe(HibernationVerifiedProcessIdentity const&);

    HibernationVerifiedProcessIdentity const& identity() const { return m_identity; }
    ErrorOr<bool> is_close_on_exec() const;
    ErrorOr<bool> is_terminal() const;
    // Waits only on this verified pidfd. Returns false on timeout; it never reaps the child.
    ErrorOr<bool> wait_until_terminal(u32 timeout_milliseconds) const;

    // This handle intentionally exposes only the one recovery termination operation.
    ErrorOr<void> request_forceful_termination();

private:
    friend class ProcessManager;

    ErrorOr<void> request_continue();

    HibernationProcessHandle(int pidfd, HibernationVerifiedProcessIdentity identity)
        : m_pidfd(pidfd)
        , m_identity(move(identity))
    {
    }

    int m_pidfd { -1 };
    HibernationVerifiedProcessIdentity m_identity;
};

}
