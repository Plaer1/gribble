/*
 * Copyright (c) 2025, ayeteadoe <ayeteadoe@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/WeakPtr.h>
#include <AK/Weakable.h>
#include <AK/Platform.h>
#include <LibCore/Forward.h>

namespace WebView {

class ProcessMonitor : public Weakable<ProcessMonitor> {
public:
    enum class ObservationErrorKind : u8 {
        WaitOwnershipLost,
        SequenceExhausted,
    };

    ProcessMonitor(Function<void(pid_t, Optional<int> exit_status)> exit_handler,
        Function<void(pid_t, int wait_status, u64 sequence)> state_handler,
        Function<void(pid_t, ObservationErrorKind, int error_code)> observation_error_handler);
    ~ProcessMonitor();

    bool add_auxiliary_process(Core::Process const&);
    ErrorOr<void> add_process(Core::Process const&);
#if !defined(AK_OS_WINDOWS)
    void handle_exited_processes();
#endif

private:
    enum class MonitoredProcessKind : u8 {
        Managed,
        Auxiliary,
    };

    bool watch_process(Core::Process const&, MonitoredProcessKind);
    void schedule_deferred_drain();
    void drain_waitable_statuses();

    Function<void(pid_t, Optional<int> exit_status)> m_on_process_exit;
    Function<void(pid_t, int wait_status, u64 sequence)> m_on_process_state;
    Function<void(pid_t, ObservationErrorKind, int error_code)> m_on_observation_error;
    HashMap<pid_t, MonitoredProcessKind> m_monitored_processes;
    HashTable<pid_t> m_wait_ownership_lost;
    HashTable<pid_t> m_reported_wait_errors;
    HashTable<pid_t> m_reported_sequence_errors;
    u64 m_next_observation_sequence { 1 };
    bool m_observation_sequence_exhausted { false };
    bool m_deferred_drain_scheduled { false };
    [[maybe_unused]] int m_signal_handle { -1 };
};

}
