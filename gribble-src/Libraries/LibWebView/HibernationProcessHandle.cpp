/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/HibernationProcessHandle.h>

#include <AK/ByteBuffer.h>
#include <AK/NumericLimits.h>
#include <AK/ScopeGuard.h>
#include <AK/String.h>
#include <AK/Time.h>
#include <errno.h>
#include <sys/stat.h>

// Android lacks name_to_handle_at for verifying pidfs identities. Keep hibernation unsupported.
#if defined(__linux__) && !defined(AK_OS_ANDROID)
#    define WEBVIEW_HAS_PIDFS
#    include <fcntl.h>
#    include <linux/magic.h>
#    include <poll.h>
#    include <signal.h>
#    include <sys/statfs.h>
#    include <sys/syscall.h>
#    include <sys/types.h>
#    include <sys/vfs.h>
#    include <unistd.h>
#endif

namespace WebView {

static constexpr size_t max_proc_stat_bytes = 4096;

static void close_pidfd_if_open(int fd)
{
#if defined(WEBVIEW_HAS_PIDFS)
    if (fd >= 0)
        (void)::close(fd);
#else
    (void)fd;
#endif
}

#if defined(WEBVIEW_HAS_PIDFS)
static constexpr size_t max_boot_id_bytes = 64;

static bool is_canonical_boot_id(StringView view)
{
    if (view.length() != 36)
        return false;
    for (size_t index = 0; index < view.length(); ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (view[index] != '-')
                return false;
            continue;
        }
        auto ch = view[index];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return false;
    }
    return true;
}

static ErrorOr<int> open_pidfd(pid_t pid)
{
#    if defined(SYS_pidfd_open)
    auto fd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
    if (fd < 0)
        return Error::from_errno(errno);
    return fd;
#    else
    (void)pid;
    return Error::from_errno(ENOTSUP);
#    endif
}

static ErrorOr<bool> pidfd_reports_terminal(int pidfd)
{
    pollfd descriptor { .fd = pidfd, .events = POLLIN, .revents = 0 };
    int result;
    do {
        result = ::poll(&descriptor, 1, 0);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
        return Error::from_errno(errno);
    if (result == 0)
        return false;

    auto allowed_events = static_cast<short>(POLLIN | POLLRDNORM | POLLHUP);
    if ((descriptor.revents & POLLIN) == 0 || (descriptor.revents & ~allowed_events) != 0)
        return Error::from_errno(EIO);
    return true;
}

static ErrorOr<ByteBuffer> read_bounded_file(StringView path, size_t maximum_size)
{
    auto fd = ::open(path.to_byte_string().characters(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return Error::from_errno(errno);
    ScopeGuard close_fd = [&] { close_pidfd_if_open(fd); };

    auto bytes = TRY(ByteBuffer::create_uninitialized(maximum_size + 1));
    size_t total = 0;
    while (total < bytes.size()) {
        auto amount = ::read(fd, bytes.data() + total, bytes.size() - total);
        if (amount < 0) {
            if (errno == EINTR)
                continue;
            return Error::from_errno(errno);
        }
        if (amount == 0)
            break;
        total += static_cast<size_t>(amount);
    }
    if (total > maximum_size)
        return Error::from_errno(E2BIG);
    bytes.trim(total, true);
    return bytes;
}

static ErrorOr<String> read_boot_id()
{
    auto bytes = TRY(read_bounded_file("/proc/sys/kernel/random/boot_id"sv, max_boot_id_bytes));
    auto view = StringView { bytes };
    if (view.ends_with('\n'))
        view = view.substring_view(0, view.length() - 1);
    if (!is_canonical_boot_id(view))
        return Error::from_errno(EINVAL);
    return String::from_utf8(view);
}

static ErrorOr<HibernationProcessStatIdentity> read_proc_stat(pid_t expected_pid)
{
    auto path = ByteString::formatted("/proc/{}/stat", expected_pid);
    auto bytes = TRY(read_bounded_file(path, max_proc_stat_bytes));
    return HibernationProcessHandle::parse_proc_stat(StringView { bytes });
}

static ErrorOr<u64> verified_pidfs_inode(int pidfd)
{
    if (sizeof(void*) != 8)
        return Error::from_errno(ENOTSUP);

    struct statfs filesystem {};
    if (::fstatfs(pidfd, &filesystem) < 0)
        return Error::from_errno(errno);
    if (static_cast<unsigned long>(filesystem.f_type) != static_cast<unsigned long>(PID_FS_MAGIC))
        return Error::from_errno(ENOTSUP);

    struct stat descriptor_stat {};
    if (::fstat(pidfd, &descriptor_stat) < 0)
        return Error::from_errno(errno);
    if (sizeof(descriptor_stat.st_ino) < sizeof(u64))
        return Error::from_errno(ENOTSUP);
    if (descriptor_stat.st_ino <= 0)
        return Error::from_errno(EINVAL);
    auto inode = static_cast<u64>(descriptor_stat.st_ino);
    if (static_cast<decltype(descriptor_stat.st_ino)>(inode) != descriptor_stat.st_ino)
        return Error::from_errno(ENOTSUP);

    struct HandleBuffer {
        struct file_handle handle;
        u8 storage[8];
    } handle_buffer {};
    handle_buffer.handle.handle_bytes = sizeof(handle_buffer.storage);
    int mount_id = 0;
    if (::name_to_handle_at(pidfd, "", &handle_buffer.handle, &mount_id, AT_EMPTY_PATH) < 0)
        return Error::from_errno(errno);
    if (handle_buffer.handle.handle_bytes != sizeof(handle_buffer.storage) || handle_buffer.handle.handle_type != 254)
        return Error::from_errno(ENOTSUP);

    u64 handle_inode = 0;
    __builtin_memcpy(&handle_inode, handle_buffer.storage, sizeof(handle_inode));
    if (handle_inode == 0 || handle_inode != inode)
        return Error::from_errno(ESTALE);
    return inode;
}
#endif

ErrorOr<HibernationProcessStatIdentity> HibernationProcessHandle::parse_proc_stat(StringView input)
{
    if (input.is_empty() || input.length() > max_proc_stat_bytes)
        return Error::from_errno(E2BIG);

    size_t offset = 0;
    auto skip_spaces = [&] {
        while (offset < input.length() && input[offset] == ' ')
            ++offset;
    };
    auto parse_unsigned = [&](u64& value) -> bool {
        skip_spaces();
        if (offset >= input.length() || input[offset] < '0' || input[offset] > '9')
            return false;
        value = 0;
        while (offset < input.length() && input[offset] >= '0' && input[offset] <= '9') {
            auto digit = static_cast<u64>(input[offset] - '0');
            if (value > (NumericLimits<u64>::max() - digit) / 10)
                return false;
            value = value * 10 + digit;
            ++offset;
        }
        if (offset < input.length() && input[offset] != ' ' && input[offset] != '\n')
            return false;
        return true;
    };

    if (input[0] < '0' || input[0] > '9')
        return Error::from_errno(EINVAL);
    u64 parsed_pid = 0;
    if (!parse_unsigned(parsed_pid) || parsed_pid == 0 || !AK::is_within_range<pid_t>(parsed_pid))
        return Error::from_errno(EINVAL);
    auto after_pid = offset;
    skip_spaces();
    if (offset == after_pid || offset >= input.length() || input[offset] != '(')
        return Error::from_errno(EINVAL);

    // comm is parenthesized but may itself contain ')', whitespace and newlines. The final ')' is the delimiter.
    auto closing_paren = input.length();
    while (closing_paren > offset && input[closing_paren - 1] != ')')
        --closing_paren;
    if (closing_paren <= offset + 1 || closing_paren >= input.length())
        return Error::from_errno(EINVAL);
    offset = closing_paren;
    auto after_comm = offset;
    skip_spaces();
    if (offset == after_comm || offset >= input.length())
        return Error::from_errno(EINVAL);

    // The first token after comm is field 3 (state); field 22 is token 19.
    size_t field = 3;
    while (field < 22) {
        skip_spaces();
        if (offset >= input.length())
            return Error::from_errno(EINVAL);
        while (offset < input.length() && input[offset] != ' ' && input[offset] != '\n')
            ++offset;
        ++field;
    }
    u64 start_ticks = 0;
    if (!parse_unsigned(start_ticks) || start_ticks == 0)
        return Error::from_errno(EINVAL);
    return HibernationProcessStatIdentity { static_cast<pid_t>(parsed_pid), start_ticks };
}

HibernationProcessHandle::HibernationProcessHandle(HibernationProcessHandle&& other)
    : m_pidfd(exchange(other.m_pidfd, -1))
    , m_identity(move(other.m_identity))
{
}

HibernationProcessHandle& HibernationProcessHandle::operator=(HibernationProcessHandle&& other)
{
    if (this == &other)
        return *this;
    close_pidfd_if_open(m_pidfd);
    m_pidfd = exchange(other.m_pidfd, -1);
    m_identity = move(other.m_identity);
    return *this;
}

HibernationProcessHandle::~HibernationProcessHandle()
{
    close_pidfd_if_open(m_pidfd);
}

ErrorOr<HibernationProcessHandle> HibernationProcessHandle::capture(ChildIdentity child)
{
#if defined(WEBVIEW_HAS_PIDFS)
    if (child.child_id == 0 || child.pid <= 0)
        return Error::from_errno(EINVAL);
    if (!AK::is_within_range<i64>(child.child_id))
        return Error::from_errno(EOVERFLOW);
    if (sizeof(void*) != 8)
        return Error::from_errno(ENOTSUP);

    auto boot_id = TRY(read_boot_id());
    auto before = TRY(read_proc_stat(child.pid));
    if (before.pid != child.pid)
        return Error::from_errno(ESTALE);
    auto pidfd = TRY(open_pidfd(child.pid));
    ScopeGuard close_pidfd = [&] { close_pidfd_if_open(pidfd); };

    auto descriptor_flags = ::fcntl(pidfd, F_GETFD);
    if (descriptor_flags < 0)
        return Error::from_errno(errno);
    if ((descriptor_flags & FD_CLOEXEC) == 0)
        return Error::from_errno(ENOTSUP);
    auto inode = TRY(verified_pidfs_inode(pidfd));
    auto after = TRY(read_proc_stat(child.pid));
    if (after.pid != before.pid || after.start_time_ticks != before.start_time_ticks)
        return Error::from_errno(ESTALE);

    if (TRY(pidfd_reports_terminal(pidfd)))
        return Error::from_errno(ESRCH);

    HibernationVerifiedProcessIdentity identity {
        .birth = {
            .boot_id = move(boot_id),
            .pid = child.pid,
            .start_time_ticks = before.start_time_ticks,
            .child_id = child.child_id,
        },
        .pidfs_inode = inode,
    };
    auto handle = HibernationProcessHandle(pidfd, move(identity));
    pidfd = -1;
    return handle;
#else
    (void)child;
    return Error::from_errno(ENOTSUP);
#endif
}

ErrorOr<Optional<HibernationProcessHandle>> HibernationProcessHandle::probe(HibernationVerifiedProcessIdentity const& identity)
{
#if defined(WEBVIEW_HAS_PIDFS)
    auto const& birth = identity.birth;
    if (sizeof(void*) != 8 || identity.pidfs_inode == 0 || birth.child_id == 0 || !AK::is_within_range<i64>(birth.child_id) || birth.pid <= 0 || birth.start_time_ticks == 0
        || birth.start_time_ticks > static_cast<u64>(NumericLimits<i64>::max()) || !is_canonical_boot_id(birth.boot_id))
        return Error::from_errno(EINVAL);
    if (!AK::is_within_range<pid_t>(birth.pid))
        return Error::from_errno(EINVAL);
    auto current_boot_id = TRY(read_boot_id());
    if (current_boot_id != birth.boot_id)
        return Optional<HibernationProcessHandle> {};
    auto pid = static_cast<pid_t>(birth.pid);

    auto before = read_proc_stat(pid);
    if (before.is_error()) {
        if (before.error().code() != ENOENT && before.error().code() != ESRCH)
            return before.release_error();
        auto absent_probe = open_pidfd(pid);
        if (absent_probe.is_error()) {
            if (absent_probe.error().code() == ESRCH)
                return Optional<HibernationProcessHandle> {};
            return absent_probe.release_error();
        }
        auto fd = absent_probe.release_value();
        ScopeGuard close_fd = [&] { close_pidfd_if_open(fd); };
        auto inode = TRY(verified_pidfs_inode(fd));
        if (inode != identity.pidfs_inode)
            return Optional<HibernationProcessHandle> {};
        if (TRY(pidfd_reports_terminal(fd)))
            return Optional<HibernationProcessHandle> {};
        return Error::from_errno(EACCES);
    }

    auto pidfd = open_pidfd(pid);
    if (pidfd.is_error()) {
        if (pidfd.error().code() == ESRCH)
            return Optional<HibernationProcessHandle> {};
        return pidfd.release_error();
    }
    auto fd = pidfd.release_value();
    ScopeGuard close_fd = [&] { close_pidfd_if_open(fd); };
    auto descriptor_flags = ::fcntl(fd, F_GETFD);
    if (descriptor_flags < 0)
        return Error::from_errno(errno);
    if ((descriptor_flags & FD_CLOEXEC) == 0)
        return Error::from_errno(ENOTSUP);
    auto inode = TRY(verified_pidfs_inode(fd));
    if (inode != identity.pidfs_inode)
        return Optional<HibernationProcessHandle> {};

    if (before.value().pid != pid)
        return Error::from_errno(ESTALE);
    if (before.value().start_time_ticks != birth.start_time_ticks)
        return Error::from_errno(ESTALE);
    auto after = read_proc_stat(pid);
    if (after.is_error()) {
        if (TRY(pidfd_reports_terminal(fd)))
            return Optional<HibernationProcessHandle> {};
        return Error::from_errno(EACCES);
    }
    if (after.value().pid != pid || after.value().start_time_ticks != birth.start_time_ticks)
        return Error::from_errno(ESTALE);
    if (TRY(pidfd_reports_terminal(fd)))
        return Optional<HibernationProcessHandle> {};

    auto handle = HibernationProcessHandle(fd, identity);
    fd = -1;
    return Optional<HibernationProcessHandle> { move(handle) };
#else
    (void)identity;
    return Error::from_errno(ENOTSUP);
#endif
}

ErrorOr<bool> HibernationProcessHandle::is_close_on_exec() const
{
#if defined(WEBVIEW_HAS_PIDFS)
    if (m_pidfd < 0)
        return Error::from_errno(EBADF);
    auto flags = ::fcntl(m_pidfd, F_GETFD);
    if (flags < 0)
        return Error::from_errno(errno);
    return (flags & FD_CLOEXEC) != 0;
#else
    return Error::from_errno(ENOTSUP);
#endif
}

ErrorOr<bool> HibernationProcessHandle::is_terminal() const
{
#if defined(WEBVIEW_HAS_PIDFS)
    if (m_pidfd < 0)
        return Error::from_errno(EBADF);
    return pidfd_reports_terminal(m_pidfd);
#else
    return Error::from_errno(ENOTSUP);
#endif
}

ErrorOr<bool> HibernationProcessHandle::wait_until_terminal(u32 timeout_milliseconds) const
{
#if defined(WEBVIEW_HAS_PIDFS)
    if (m_pidfd < 0)
        return Error::from_errno(EBADF);
    auto deadline = MonotonicTime::now() + AK::Duration::from_milliseconds(timeout_milliseconds);
    for (;;) {
        auto remaining = deadline - MonotonicTime::now();
        auto milliseconds = remaining.to_floored_milliseconds();
        if (milliseconds <= 0)
            return pidfd_reports_terminal(m_pidfd);
        pollfd descriptor { .fd = m_pidfd, .events = POLLIN, .revents = 0 };
        auto result = ::poll(&descriptor, 1, static_cast<int>(min(milliseconds, static_cast<i64>(NumericLimits<int>::max()))));
        if (result < 0 && errno == EINTR)
            continue;
        if (result < 0)
            return Error::from_errno(errno);
        if (result == 0)
            continue;
        return pidfd_reports_terminal(m_pidfd);
    }
#else
    (void)timeout_milliseconds;
    return Error::from_errno(ENOTSUP);
#endif
}

ErrorOr<void> HibernationProcessHandle::request_forceful_termination()
{
    if (m_pidfd < 0)
        return Error::from_errno(EBADF);
#if defined(WEBVIEW_HAS_PIDFS) && defined(SYS_pidfd_send_signal)
    if (::syscall(SYS_pidfd_send_signal, m_pidfd, SIGKILL, nullptr, 0) < 0)
        return Error::from_errno(errno);
    return {};
#else
    return Error::from_errno(ENOTSUP);
#endif
}

ErrorOr<void> HibernationProcessHandle::request_continue()
{
    if (m_pidfd < 0)
        return Error::from_errno(EBADF);
#if defined(WEBVIEW_HAS_PIDFS) && defined(SYS_pidfd_send_signal)
    if (::syscall(SYS_pidfd_send_signal, m_pidfd, SIGCONT, nullptr, 0) < 0)
        return Error::from_errno(errno);
    return {};
#else
    return Error::from_errno(ENOTSUP);
#endif
}

}
