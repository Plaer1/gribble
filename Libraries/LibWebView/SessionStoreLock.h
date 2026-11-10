/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/StringView.h>
#include <LibCore/File.h>
#include <LibWebView/Export.h>

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>
#endif

namespace WebView {

// Serializes persistent SessionStore inspection and mutation across Ladybird
// processes using the same profile. The lock file is persistent; lock ownership
// is the kernel lock on the open handle, not the existence or contents of the file.
class WEBVIEW_API SessionStoreLock {
public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<NonnullOwnPtr<SessionStoreLock>> acquire(StringView runtime_directory);

    SessionStoreLock(SessionStoreLock const&) = delete;
    SessionStoreLock& operator=(SessionStoreLock const&) = delete;
    ~SessionStoreLock() = default;

private:
    explicit SessionStoreLock(NonnullOwnPtr<Core::File> file)
        : m_file(move(file))
    {
    }

    NonnullOwnPtr<Core::File> m_file;
#if defined(AK_OS_WINDOWS)
    OVERLAPPED m_lock_state {};
#endif
};

}
