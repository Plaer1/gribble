/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <LibCore/File.h>
#include <LibWebView/SessionStoreLock.h>

#include <errno.h>

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>
#else
#    include <sys/file.h>
#endif

namespace WebView {

ErrorOr<NonnullOwnPtr<SessionStoreLock>> SessionStoreLock::acquire(StringView runtime_directory)
{
    auto path = LexicalPath::join(runtime_directory, "session-store.lock"sv).string();
    // ReadWrite creates a missing lock file but does not truncate an existing one.
    // Core::File opens it non-inheritable on supported platforms.
    auto file = TRY(Core::File::open(path, Core::File::OpenMode::ReadWrite, 0600));
    auto lock = TRY(adopt_nonnull_own_or_enomem(new (nothrow) SessionStoreLock(move(file))));

#if defined(AK_OS_WINDOWS)
    if (!LockFileEx(to_handle(lock->m_file->fd()), LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &lock->m_lock_state))
        return Error::from_windows_error();
#else
    int result;
    do {
        result = flock(lock->m_file->fd(), LOCK_EX);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
        return Error::from_syscall("flock"sv, errno);
#endif

    return lock;
}

}
