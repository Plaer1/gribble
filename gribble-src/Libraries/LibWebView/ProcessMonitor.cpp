/*
 * Copyright (c) 2025, ayeteadoe <ayeteadoe@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibCore/System.h>
#include <LibWebView/ProcessMonitor.h>

namespace WebView {

ProcessMonitor::ProcessMonitor(Function<void(pid_t, Optional<int> exit_status)> exit_handler,
    Function<void(pid_t, int wait_status, u64 sequence)> state_handler,
    Function<void(pid_t, ObservationErrorKind, int error_code)> observation_error_handler)
    : m_on_process_exit(move(exit_handler))
    , m_on_process_state(move(state_handler))
    , m_on_observation_error(move(observation_error_handler))
{
#if !defined(AK_OS_WINDOWS)
    m_signal_handle = Core::EventLoop::register_signal(SIGCHLD, [this](int) {
#    if defined(AK_OS_LINUX)
        drain_waitable_statuses();
#    else
        auto weak_monitor = make_weak_ptr();
        auto result = Core::System::waitpid(-1, WNOHANG);
        while (!result.is_error() && result.value().pid > 0) {
            auto [pid, status] = result.value();
            if ((WIFEXITED(status) || WIFSIGNALED(status)) && m_monitored_processes.remove(pid)) {
                m_wait_ownership_lost.remove(pid);
                m_reported_wait_errors.remove(pid);
                m_reported_sequence_errors.remove(pid);
                m_on_process_exit(pid, status);
                if (!weak_monitor)
                    return;
            }
            result = Core::System::waitpid(-1, WNOHANG);
        }
#    endif
    });
#endif
}

ProcessMonitor::~ProcessMonitor()
{
#if defined(AK_OS_WINDOWS)
    for (auto const& entry : m_monitored_processes)
        Core::EventLoop::unregister_process(entry.key);
#else
    Core::EventLoop::unregister_signal(m_signal_handle);
#endif
}

bool ProcessMonitor::add_process(pid_t pid)
{
    if (pid <= 0 || pid == Core::System::getpid() || m_monitored_processes.contains(pid))
        return false;
    VERIFY(m_monitored_processes.set(pid, MonitoredProcessKind::Managed) == AK::HashSetResult::InsertedNewEntry);

#if defined(AK_OS_WINDOWS)
    Core::EventLoop::register_process(pid, [this](pid_t exited_pid) {
        if (m_monitored_processes.remove(exited_pid)) {
            m_wait_ownership_lost.remove(exited_pid);
            m_reported_wait_errors.remove(exited_pid);
            m_reported_sequence_errors.remove(exited_pid);
            m_on_process_exit(exited_pid, {});
        }
    });
#elif defined(AK_OS_LINUX)
    schedule_deferred_drain();
#endif
    return true;
}

bool ProcessMonitor::add_auxiliary_process(pid_t pid)
{
    if (pid <= 0 || pid == Core::System::getpid() || m_monitored_processes.contains(pid))
        return false;
    VERIFY(m_monitored_processes.set(pid, MonitoredProcessKind::Auxiliary) == AK::HashSetResult::InsertedNewEntry);

#if defined(AK_OS_WINDOWS)
    Core::EventLoop::register_process(pid, [this](pid_t exited_pid) {
        if (m_monitored_processes.remove(exited_pid)) {
            m_wait_ownership_lost.remove(exited_pid);
            m_reported_wait_errors.remove(exited_pid);
            m_reported_sequence_errors.remove(exited_pid);
            m_on_process_exit(exited_pid, {});
        }
    });
#elif defined(AK_OS_LINUX)
    schedule_deferred_drain();
#endif
    return true;
}

#if defined(AK_OS_LINUX)
void ProcessMonitor::schedule_deferred_drain()
{
    if (m_deferred_drain_scheduled)
        return;
    m_deferred_drain_scheduled = true;
    Core::deferred_invoke([weak_monitor = make_weak_ptr()] {
        if (!weak_monitor)
            return;
        weak_monitor->m_deferred_drain_scheduled = false;
        weak_monitor->drain_waitable_statuses();
    });
}

void ProcessMonitor::drain_waitable_statuses()
{
    auto weak_this = make_weak_ptr();

    // The SIGCHLD callback may be caused by any child, including one owned by another subsystem. Poll only exact PIDs
    // registered with this monitor so wait statuses remain with their designated owner.
    Vector<pid_t> pids;
    pids.ensure_capacity(m_monitored_processes.size());
    for (auto const& entry : m_monitored_processes)
        pids.append(entry.key);

    for (auto pid : pids) {
        for (;;) {
            auto monitored_kind = m_monitored_processes.get(pid);
            if (!monitored_kind.has_value() || m_wait_ownership_lost.contains(pid))
                break;

            auto result = Core::System::waitpid(pid, WNOHANG | WUNTRACED | WCONTINUED);
            if (result.is_error()) {
                auto error_code = result.error().code();
                if (result.error().is_errno() && error_code == EINTR)
                    continue;

                (void)m_wait_ownership_lost.set(pid);
                if (m_reported_wait_errors.set(pid) == AK::HashSetResult::InsertedNewEntry) {
                    m_on_observation_error(pid, ObservationErrorKind::WaitOwnershipLost, error_code);
                    if (!weak_this)
                        return;
                }
                break;
            }

            auto [observed_pid, status] = result.value();
            if (observed_pid == 0)
                break;
            VERIFY(observed_pid == pid);

            if (WIFEXITED(status) || WIFSIGNALED(status)) {
                (void)m_monitored_processes.remove(pid);
                m_wait_ownership_lost.remove(pid);
                m_reported_wait_errors.remove(pid);
                m_reported_sequence_errors.remove(pid);
                m_on_process_exit(pid, status);
                if (!weak_this)
                    return;
                break;
            }

            if (!WIFSTOPPED(status) && !WIFCONTINUED(status))
                break;

            if (*monitored_kind == MonitoredProcessKind::Managed) {
                if (m_observation_sequence_exhausted || m_next_observation_sequence == NumericLimits<u64>::max()) {
                    m_observation_sequence_exhausted = true;
                    if (m_reported_sequence_errors.set(pid) == AK::HashSetResult::InsertedNewEntry) {
                        m_on_observation_error(pid, ObservationErrorKind::SequenceExhausted, EOVERFLOW);
                        if (!weak_this)
                            return;
                    }
                    continue;
                }

                auto sequence = m_next_observation_sequence++;
                m_on_process_state(pid, status, sequence);
                if (!weak_this)
                    return;
            }
            // Re-look up before the next waitpid call: callbacks can re-enter ProcessManager and change ownership.
        }
    }
}
#endif

}
