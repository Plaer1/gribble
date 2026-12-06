/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Process.h>
#include <LibWebView/ProcessManager.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace AK::TimeLiterals;

static bool pump_until(Core::EventLoop& event_loop, Function<bool()> condition, AK::Duration timeout = 3000_ms)
{
    auto deadline = MonotonicTime::now() + timeout;
    while (MonotonicTime::now() < deadline) {
        (void)event_loop.pump(Core::EventLoop::WaitMode::PollForEvents);
        if (condition())
            return true;
        (void)Core::System::sleep_ms(1);
    }
    return condition();
}

static ErrorOr<Core::Process> spawn_shell(StringView script)
{
    Vector<ByteString> arguments { "-c"sv, ByteString(script) };
    return Core::Process::spawn({
        .executable = "/bin/sh"sv,
        .die_with_parent = true,
        .arguments = move(arguments),
    });
}

static ErrorOr<Core::Process> spawn_shell_with_control_socket(StringView script, int& parent_socket)
{
    int sockets[2] {};
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0)
        return Error::from_errno(errno);
    auto parent_fd = sockets[0];
    auto child_fd = sockets[1];
    ScopeGuard close_parent = [&] {
        if (parent_fd >= 0)
            (void)::close(parent_fd);
    };
    ScopeGuard close_child = [&] {
        if (child_fd >= 0)
            (void)::close(child_fd);
    };

    constexpr int child_control_fd = 5;
    if (child_fd == child_control_fd) {
        auto duplicated_child_fd = ::fcntl(child_fd, F_DUPFD_CLOEXEC, child_control_fd + 1);
        if (duplicated_child_fd < 0)
            return Error::from_errno(errno);
        (void)::close(child_fd);
        child_fd = duplicated_child_fd;
    }

    Vector<ByteString> arguments { "-c"sv, ByteString(script) };
    Vector<Core::ProcessSpawnOptions::FileActionType> file_actions;
    file_actions.append(Core::FileAction::DupFd { child_fd, child_control_fd });
    if (parent_fd != child_control_fd)
        file_actions.append(Core::FileAction::CloseFile { parent_fd });
    file_actions.append(Core::FileAction::CloseFile { child_fd });
    auto child = TRY(Core::Process::spawn({
        .executable = "/bin/sh"sv,
        .die_with_parent = true,
        .arguments = arguments,
        .file_actions = move(file_actions),
    }));

    (void)::close(child_fd);
    child_fd = -1;
    parent_socket = parent_fd;
    parent_fd = -1;
    return child;
}

static void send_control_command(int socket, StringView command)
{
    auto amount = ::send(socket, command.characters_without_null_termination(), command.length(), MSG_NOSIGNAL);
    VERIFY(amount == static_cast<ssize_t>(command.length()));
}

static bool control_socket_has_data(int socket)
{
    char byte = 0;
    auto result = ::recv(socket, &byte, sizeof(byte), MSG_DONTWAIT);
    return result > 0;
}

static bool wait_for_exit_without_reaping(pid_t pid)
{
    auto deadline = MonotonicTime::now() + 3000_ms;
    while (MonotonicTime::now() < deadline) {
        siginfo_t info {};
        if (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid)
            return true;
        (void)Core::System::sleep_ms(1);
    }
    return false;
}

TEST_CASE(process_manager_observes_stop_continue_and_exit_without_reaping_siblings)
{
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;

    auto monitored_child = MUST(spawn_shell("kill -STOP $$; exec sleep 30"sv));
    auto sibling = MUST(spawn_shell("exit 19"sv));
    auto monitored_pid = monitored_child.pid();
    auto sibling_pid = sibling.pid();

    Vector<WebView::ProcessManager::ProcessStateObservation> observations;
    bool monitored_child_exited = false;
    Optional<int> monitored_exit_status;
    manager.on_process_state_observed = [&](auto const& observation) {
        observations.append(observation);
    };
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int> status) {
        if (process.pid() == monitored_pid) {
            EXPECT(process.child_id() != 0);
            monitored_child_exited = true;
            monitored_exit_status = status;
        }
    };
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(monitored_child)));

    ScopeGuard cleanup = [&] {
        if (!monitored_child_exited) {
            (void)Core::System::kill(monitored_pid, SIGKILL);
            (void)pump_until(event_loop, [&] { return monitored_child_exited; });
        }
        // This status belongs to the test, not ProcessManager: exact-PID polling must leave it waitable.
        auto sibling_status = Core::System::waitpid(sibling_pid, WNOHANG);
        if (!sibling_status.is_error() && sibling_status.value().pid == 0)
            (void)Core::System::waitpid(sibling_pid);
    };

    EXPECT_EQ(identity.pid, monitored_pid);
    EXPECT(pump_until(event_loop, [&] { return !observations.is_empty(); }));
    EXPECT_EQ(observations.size(), 1u);
    if (observations.is_empty())
        return;
    EXPECT_EQ(observations[0].child.child_id, identity.child_id);
    EXPECT_EQ(observations[0].child.pid, identity.pid);
    EXPECT_EQ(observations[0].kind, WebView::ProcessManager::ProcessStateObservation::Kind::Stopped);
    EXPECT(WIFSTOPPED(observations[0].wait_status));
    EXPECT_EQ(WSTOPSIG(observations[0].wait_status), SIGSTOP);
    EXPECT(manager.find_child(identity.child_id).has_value());

    // If the monitor uses waitpid(-1), it can consume this unregistered sibling's terminal status.
    auto sibling_status = Core::System::waitpid(sibling_pid, 0);
    EXPECT(!sibling_status.is_error());
    if (!sibling_status.is_error())
        EXPECT(WIFEXITED(sibling_status.value().status) && WEXITSTATUS(sibling_status.value().status) == 19);

    MUST(Core::System::kill(monitored_pid, SIGCONT));
    EXPECT(pump_until(event_loop, [&] { return observations.size() >= 2; }));
    if (observations.size() >= 2) {
        EXPECT_EQ(observations[1].child.child_id, identity.child_id);
        EXPECT_EQ(observations[1].child.pid, identity.pid);
        EXPECT_EQ(observations[1].kind, WebView::ProcessManager::ProcessStateObservation::Kind::Continued);
        EXPECT(WIFCONTINUED(observations[1].wait_status));
        EXPECT(observations[0].sequence < observations[1].sequence);
    }

    MUST(Core::System::kill(monitored_pid, SIGTERM));
    EXPECT(pump_until(event_loop, [&] { return monitored_child_exited; }));
    EXPECT(monitored_child_exited);
    EXPECT(monitored_exit_status.has_value());
    if (monitored_exit_status.has_value()) {
        EXPECT(WIFSIGNALED(*monitored_exit_status));
        EXPECT_EQ(WTERMSIG(*monitored_exit_status), SIGTERM);
    }
    EXPECT(!manager.find_child(identity.child_id).has_value());
}

TEST_CASE(process_manager_deferred_drain_catches_exit_before_registration)
{
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    auto child = MUST(spawn_shell("exit 23"sv));
    auto pid = child.pid();
    EXPECT(wait_for_exit_without_reaping(pid));

    bool exited = false;
    Optional<int> exit_status;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int> status) {
        if (process.pid() == pid) {
            exited = true;
            exit_status = status;
        }
    };
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));
    EXPECT(pump_until(event_loop, [&] { return exited; }));
    EXPECT(exited);
    EXPECT(exit_status.has_value());
    if (exit_status.has_value())
        EXPECT(WIFEXITED(*exit_status) && WEXITSTATUS(*exit_status) == 23);
    EXPECT(!manager.find_child(identity.child_id).has_value());
}

TEST_CASE(process_manager_lost_wait_ownership_is_not_treated_as_terminal_or_signalable)
{
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    auto child = MUST(spawn_shell("exit 29"sv));
    auto pid = child.pid();
    EXPECT(wait_for_exit_without_reaping(pid));

    int raw_status = 0;
    EXPECT_EQ(::waitpid(pid, &raw_status, 0), pid);
    EXPECT(WIFEXITED(raw_status) && WEXITSTATUS(raw_status) == 29);

    bool observation_lost = false;
    bool terminal_callback = false;
    manager.on_process_observation_lost = [&](WebView::ChildIdentity identity, int error_code) {
        EXPECT_EQ(identity.pid, pid);
        EXPECT_EQ(error_code, ECHILD);
        observation_lost = true;
    };
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int>) {
        if (process.pid() == pid)
            terminal_callback = true;
    };
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));
    EXPECT(pump_until(event_loop, [&] { return observation_lost; }));
    EXPECT(observation_lost);
    EXPECT(!terminal_callback);
    EXPECT(manager.find_child(identity.child_id).has_value());
    EXPECT(manager.terminate_child(identity.child_id, Core::Process::TerminationMode::Forceful).is_error());
    EXPECT(!terminal_callback);
    EXPECT(manager.remove_process(identity.child_id).has_value());
}

TEST_CASE(process_manager_pins_exact_webcontent_identity_before_callback_and_retires_at_terminal)
{
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    auto child = MUST(spawn_shell("exec sleep 30"sv));
    auto pid = child.pid();
    Optional<WebView::ProcessManager::PinnedIdentityStatus> callback_refusal;
    manager.on_process_added = [&](WebView::Process& process) {
        if (process.pid() != pid)
            return;
        auto during_registration = manager.pinned_identity_for_child({ process.child_id(), process.pid() });
        EXPECT(!during_registration.identity.has_value());
        callback_refusal = during_registration.refusal;
    };

    auto registration_started = MonotonicTime::now();
    auto child_identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));
    auto registration_elapsed = (MonotonicTime::now() - registration_started).to_milliseconds();
    dbgln("Pinned WebContent identity registration took {} ms", registration_elapsed);

    VERIFY(callback_refusal.has_value());
    if (callback_refusal.has_value())
        EXPECT_EQ(*callback_refusal, WebView::ProcessManager::PinnedIdentityStatus::Unregistered);
    auto live = manager.pinned_identity_for_child(child_identity);
    EXPECT_EQ(live.refusal, WebView::ProcessManager::PinnedIdentityStatus::Available);
    VERIFY(live.identity.has_value());
    if (!live.identity.has_value())
        return;

    auto independent_handle = WebView::HibernationProcessHandle::capture(child_identity);
    VERIFY(!independent_handle.is_error());
    if (independent_handle.is_error())
        return;
    EXPECT(*live.identity == independent_handle.value().identity());
    auto repeated = manager.pinned_identity_for_child(child_identity);
    EXPECT(repeated.identity.has_value() && *repeated.identity == *live.identity);

    EXPECT_EQ(manager.pinned_identity_for_child({ 0, pid }).refusal, WebView::ProcessManager::PinnedIdentityStatus::InvalidChildIdentity);
    EXPECT_EQ(manager.pinned_identity_for_child({ child_identity.child_id, static_cast<pid_t>(pid + 1) }).refusal, WebView::ProcessManager::PinnedIdentityStatus::ChildMismatch);
    EXPECT_EQ(manager.pinned_identity_for_child({ child_identity.child_id + 1, pid }).refusal, WebView::ProcessManager::PinnedIdentityStatus::ChildMismatch);

    bool child_exited = false;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int>) {
        if (process.pid() == pid)
            child_exited = true;
    };
    ScopeGuard cleanup = [&] {
        if (!child_exited) {
            (void)Core::System::kill(pid, SIGKILL);
            (void)pump_until(event_loop, [&] { return child_exited; });
        }
    };

    MUST(Core::System::kill(pid, SIGTERM));
    EXPECT(wait_for_exit_without_reaping(pid));
    auto terminal = manager.pinned_identity_for_child(child_identity);
    EXPECT(!terminal.identity.has_value());
    EXPECT_EQ(terminal.refusal, WebView::ProcessManager::PinnedIdentityStatus::TerminalOrUnverifiable);
    EXPECT(pump_until(event_loop, [&] { return child_exited; }));
    EXPECT_EQ(manager.pinned_identity_for_child(child_identity).refusal, WebView::ProcessManager::PinnedIdentityStatus::Unregistered);
}

TEST_CASE(process_manager_pinned_identity_rejects_non_webcontent_type_and_lost_wait_ownership)
{
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    auto non_webcontent_child = MUST(spawn_shell("exec sleep 30"sv));
    auto non_webcontent_pid = non_webcontent_child.pid();
    auto non_webcontent_identity = manager.add_process(WebView::Process(WebView::ProcessType::ImageDecoder, nullptr, move(non_webcontent_child)));
    EXPECT_EQ(manager.pinned_identity_for_child(non_webcontent_identity).refusal, WebView::ProcessManager::PinnedIdentityStatus::WrongProcessType);
    EXPECT(manager.reserve_hibernation_operation(non_webcontent_identity, 17).is_error());

    auto lost_child = MUST(spawn_shell("exit 29"sv));
    auto lost_pid = lost_child.pid();
    EXPECT(wait_for_exit_without_reaping(lost_pid));
    int raw_status = 0;
    EXPECT_EQ(::waitpid(lost_pid, &raw_status, 0), lost_pid);
    auto lost_identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(lost_child)));
    bool observation_lost = false;
    manager.on_process_observation_lost = [&](WebView::ChildIdentity observed, int error_code) {
        if (observed.child_id == lost_identity.child_id) {
            EXPECT_EQ(error_code, ECHILD);
            observation_lost = true;
        }
    };
    EXPECT(pump_until(event_loop, [&] { return observation_lost; }));
    EXPECT_EQ(manager.pinned_identity_for_child(lost_identity).refusal, WebView::ProcessManager::PinnedIdentityStatus::WaitOwnershipLost);
    EXPECT(manager.reserve_hibernation_operation(lost_identity, 19).is_error());

    bool non_webcontent_exited = false;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int>) {
        if (process.pid() == non_webcontent_pid)
            non_webcontent_exited = true;
    };
    ScopeGuard cleanup = [&] {
        if (!non_webcontent_exited) {
            (void)Core::System::kill(non_webcontent_pid, SIGKILL);
            (void)pump_until(event_loop, [&] { return non_webcontent_exited; });
        }
    };
    EXPECT(manager.remove_process(lost_identity.child_id).has_value());
}

TEST_CASE(process_manager_auxiliary_child_registration_is_terminal_only_and_rejects_duplicates)
{
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    auto child = MUST(spawn_shell("exec sleep 30"sv));
    auto pid = child.pid();
    bool callback_called = false;
    Optional<int> exit_status;

    ScopeGuard cleanup = [&] {
        if (callback_called)
            return;
        (void)Core::System::kill(pid, SIGKILL);
        (void)pump_until(event_loop, [&] { return callback_called; });
    };

    MUST(manager.register_auxiliary_child(child, [&](Optional<int> status) {
        callback_called = true;
        exit_status = status;
    }));
    EXPECT(manager.register_auxiliary_child(child, [](Optional<int>) { }).is_error());
    EXPECT(!manager.find_process(pid).has_value());
    MUST(Core::System::kill(pid, SIGTERM));
    EXPECT(pump_until(event_loop, [&] { return callback_called; }));
    EXPECT(callback_called);
    EXPECT(exit_status.has_value());
    if (exit_status.has_value())
        EXPECT(WIFSIGNALED(*exit_status) && WTERMSIG(*exit_status) == SIGTERM);
}

TEST_CASE(process_manager_abandons_only_an_unsubmitted_awaiting_stop_reservation_without_signaling)
{
#if !defined(AK_OS_LINUX)
    return;
#else
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    int control_socket = -1;
    auto child = MUST(spawn_shell_with_control_socket("printf R >&5; trap 'printf C >&5' CONT; IFS= read -r command <&5; [ \"$command\" = finish ] || exit 41; exit 43"sv, control_socket));
    ScopeGuard close_control = [&] { if (control_socket >= 0) (void)::close(control_socket); };
    auto child_pid = child.pid();
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));

    // The child is running and waiting on the control socket before the reservation is abandoned.
    EXPECT(pump_until(event_loop, [&] { return control_socket_has_data(control_socket); }));
    EXPECT_EQ(::kill(child_pid, 0), 0);

    size_t state_observations = 0;
    bool exited = false;
    Optional<int> exit_status;
    manager.on_process_state_observed = [&](auto const& observation) {
        if (observation.child.child_id == identity.child_id)
            ++state_observations;
    };
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int> status) {
        if (process.pid() == child_pid) {
            exited = true;
            exit_status = status;
        }
    };
    ArmedScopeGuard cleanup = [&] {
        if (!exited) {
            (void)manager.terminate_child(identity.child_id, Core::Process::TerminationMode::Forceful);
            (void)pump_until(event_loop, [&] { return exited; });
        }
    };

    auto ticket = MUST(manager.reserve_hibernation_operation(identity, 0x9217aab311ull));
    auto wrong_nonce = ticket;
    ++wrong_nonce.nonce;
    EXPECT(manager.abandon_unsubmitted_hibernation_reservation(wrong_nonce).is_error());
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::AwaitingStop);

    MUST(manager.abandon_unsubmitted_hibernation_reservation(ticket));
    EXPECT(!manager.hibernation_operation_phase(ticket).has_value());
    EXPECT(manager.reserve_hibernation_operation(identity, ticket.nonce + 1).is_error());
    EXPECT_EQ(manager.pinned_identity_for_child(identity).refusal, WebView::ProcessManager::PinnedIdentityStatus::Available);
    EXPECT_EQ(::kill(child_pid, 0), 0);
    EXPECT_EQ(state_observations, 0uz);
    EXPECT(!control_socket_has_data(control_socket)); // SIGCONT would write C from the child's trap.

    send_control_command(control_socket, "finish\n"sv);
    EXPECT(pump_until(event_loop, [&] { return exited; }));
    EXPECT(exit_status.has_value() && WIFEXITED(*exit_status) && WEXITSTATUS(*exit_status) == 43);
    EXPECT_EQ(state_observations, 0uz);
    EXPECT(!control_socket_has_data(control_socket));
    cleanup.disarm();
#endif
}

TEST_CASE(process_manager_hibernation_reservation_recontinues_late_stop_only_after_ack_and_observation)
{
#if !defined(AK_OS_LINUX)
    return;
#else
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    int control_socket = -1;
    auto child = MUST(spawn_shell_with_control_socket("IFS= read -r command <&5; kill -STOP $$; printf 'continued\\n' >&5; IFS= read -r command <&5; kill -STOP $$; printf 'continued\\n' >&5; IFS= read -r command <&5; exit 37"sv, control_socket));
    ScopeGuard close_control = [&] { if (control_socket >= 0) (void)::close(control_socket); };
    auto child_pid = child.pid();
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));
    auto ticket = MUST(manager.reserve_hibernation_operation(identity, 0x1020304050607080ull));

    EXPECT(manager.reserve_hibernation_operation({ identity.child_id + 50, identity.pid + 50 }, ticket.nonce).is_error());
    EXPECT(manager.reserve_hibernation_operation(identity, ticket.nonce).is_error());
    auto wrong_nonce = ticket;
    ++wrong_nonce.nonce;
    EXPECT(manager.request_hibernation_abort(wrong_nonce).is_error());
    auto wrong_child = ticket;
    ++wrong_child.child.child_id;
    EXPECT(manager.request_hibernation_abort(wrong_child).is_error());
    auto wrong_identity = ticket;
    ++wrong_identity.identity.birth.start_time_ticks;
    EXPECT(manager.request_hibernation_abort(wrong_identity).is_error());
    EXPECT(manager.abandon_unsubmitted_hibernation_reservation(wrong_nonce).is_error());
    EXPECT(manager.abandon_unsubmitted_hibernation_reservation(wrong_identity).is_error());

    MUST(manager.request_hibernation_abort(ticket));
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::AbortPending);
    EXPECT(manager.abandon_unsubmitted_hibernation_reservation(ticket).is_error());
    MUST(manager.acknowledge_hibernation_resume(ticket));
    // The native resume ACK alone is not proof that the child has actually continued.
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::AbortPending);
    EXPECT(manager.rearm_hibernation_after_abort(ticket).is_error());
    EXPECT(manager.finish_hibernation_operation(ticket).is_error());
    send_control_command(control_socket, "stop\n"sv);

    EXPECT(pump_until(event_loop, [&] {
        auto phase = manager.hibernation_operation_phase(ticket);
        return phase.has_value() && phase.value() == WebView::HibernationOperationPhase::AbortResumed;
    }));
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::AbortResumed);
    EXPECT(manager.reserve_hibernation_operation(identity, ticket.nonce + 1).is_error());
    MUST(manager.request_hibernation_abort(ticket)); // resolved abort is idempotent
    MUST(manager.rearm_hibernation_after_abort(ticket));
    EXPECT(!manager.hibernation_operation_phase(ticket).has_value());
    EXPECT(manager.request_hibernation_abort(ticket).is_error()); // retired nonce cannot replay against the next attempt
    EXPECT(manager.reserve_hibernation_operation(identity, ticket.nonce).is_error());
    EXPECT(manager.reserve_hibernation_operation(identity, ticket.nonce - 1).is_error());
    auto second_ticket = MUST(manager.reserve_hibernation_operation(identity, ticket.nonce + 1));
    EXPECT(manager.reserve_hibernation_operation(identity, ticket.nonce + 1).is_error());
    auto stale_ticket = second_ticket;
    --stale_ticket.nonce;
    EXPECT(manager.rearm_hibernation_after_abort(stale_ticket).is_error());
    MUST(manager.request_hibernation_abort(second_ticket));
    MUST(manager.acknowledge_hibernation_resume(second_ticket));
    send_control_command(control_socket, "stop\n"sv);
    EXPECT(pump_until(event_loop, [&] {
        auto phase = manager.hibernation_operation_phase(second_ticket);
        return phase.has_value() && phase.value() == WebView::HibernationOperationPhase::AbortResumed;
    }));
    EXPECT_EQ(manager.hibernation_operation_phase(second_ticket).value(), WebView::HibernationOperationPhase::AbortResumed);
    MUST(manager.finish_hibernation_operation(second_ticket));
    bool exited = false;
    Optional<int> status;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int> exit_status) {
        if (process.pid() == child_pid) {
            exited = true;
            status = exit_status;
        }
    };
    ArmedScopeGuard cleanup = [&] {
        if (!exited) {
            (void)manager.terminate_child(identity.child_id, Core::Process::TerminationMode::Forceful);
            (void)pump_until(event_loop, [&] { return exited; });
        }
    };
    send_control_command(control_socket, "finish\n"sv);
    EXPECT(pump_until(event_loop, [&] { return exited; }));
    EXPECT(status.has_value() && WIFEXITED(status.value()) && WEXITSTATUS(status.value()) == 37);
    cleanup.disarm();
#endif
}

TEST_CASE(process_manager_committed_hibernation_child_refuses_resume_and_finishes_only_on_terminal_observation)
{
#if !defined(AK_OS_LINUX)
    return;
#else
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;

    auto script = "IFS= read -r command <&5; kill -STOP $$; printf POSTSTOP >&5; IFS= read -r command <&5; exit 0"sv;
    int control_socket = -1;
    auto child = MUST(spawn_shell_with_control_socket(script, control_socket));
    ScopeGuard close_control = [&] { if (control_socket >= 0) (void)::close(control_socket); };
    auto child_pid = child.pid();
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));
    auto ticket = MUST(manager.reserve_hibernation_operation(identity, 0x8877665544332211ull));
    send_control_command(control_socket, "stop\n"sv);
    bool exited = false;
    Optional<int> exit_status;
    size_t process_exit_callbacks = 0;
    bool terminal_phase_visible_in_exit_callback = false;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int> status) {
        if (process.pid() == child_pid) {
            ++process_exit_callbacks;
            exited = true;
            exit_status = status;
            auto phase = manager.hibernation_operation_phase(ticket);
            terminal_phase_visible_in_exit_callback = phase.has_value() && phase.value() == WebView::HibernationOperationPhase::Terminal;
        }
    };
    ArmedScopeGuard cleanup = [&] {
        if (!exited) {
            (void)manager.terminate_committed_hibernation_child(ticket);
            (void)pump_until(event_loop, [&] { return exited; });
        }
    };

    EXPECT(pump_until(event_loop, [&] {
        auto phase = manager.hibernation_operation_phase(ticket);
        return phase.has_value() && phase.value() == WebView::HibernationOperationPhase::Stopped;
    }));
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::Stopped);
    EXPECT(manager.abandon_unsubmitted_hibernation_reservation(ticket).is_error());
    MUST(manager.commit_hibernation_operation(ticket));
    MUST(manager.commit_hibernation_operation(ticket)); // same-ticket commit is idempotent
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::Committed);
    EXPECT(manager.abandon_unsubmitted_hibernation_reservation(ticket).is_error());
    EXPECT(manager.request_hibernation_abort(ticket).is_error());
    EXPECT(manager.acknowledge_hibernation_resume(ticket).is_error());

    // The child writes POSTSTOP only after the stop. No byte before termination proves it never ran that code.
    EXPECT(!control_socket_has_data(control_socket));
    MUST(manager.terminate_committed_hibernation_child(ticket));
    EXPECT(pump_until(event_loop, [&] { return exited; }));
    EXPECT_EQ(process_exit_callbacks, 1u);
    EXPECT(exit_status.has_value() && WIFSIGNALED(exit_status.value()) && WTERMSIG(exit_status.value()) == SIGKILL);
    EXPECT(terminal_phase_visible_in_exit_callback);
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::Terminal);
    MUST(manager.finish_hibernation_operation(ticket));
    EXPECT(!manager.hibernation_operation_phase(ticket).has_value());
    EXPECT(!control_socket_has_data(control_socket));
    cleanup.disarm();
#endif
}

TEST_CASE(process_manager_abort_waits_for_resume_ack_when_continue_was_observed_first)
{
#if !defined(AK_OS_LINUX)
    return;
#else
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    int control_socket = -1;
    auto child = MUST(spawn_shell_with_control_socket("IFS= read -r command <&5; kill -STOP $$; printf 'continued\\n' >&5; IFS= read -r command <&5; exit 41"sv, control_socket));
    ScopeGuard close_control = [&] { if (control_socket >= 0) (void)::close(control_socket); };
    auto child_pid = child.pid();
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));
    auto ticket = MUST(manager.reserve_hibernation_operation(identity, 0x1122334455667788ull));
    bool continued_observed = false;
    manager.on_process_state_observed = [&](auto const& observation) {
        if (observation.child.child_id == identity.child_id && observation.kind == WebView::ProcessManager::ProcessStateObservation::Kind::Continued)
            continued_observed = true;
    };
    bool exited = false;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int>) {
        if (process.pid() == child_pid)
            exited = true;
    };
    ArmedScopeGuard cleanup = [&] {
        if (!exited) {
            (void)manager.terminate_child(identity.child_id, Core::Process::TerminationMode::Forceful);
            (void)pump_until(event_loop, [&] { return exited; });
        }
    };

    MUST(manager.request_hibernation_abort(ticket));
    send_control_command(control_socket, "stop\n"sv);
    EXPECT(pump_until(event_loop, [&] { return continued_observed; }));
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::AbortPending);
    MUST(manager.acknowledge_hibernation_resume(ticket));
    EXPECT_EQ(manager.hibernation_operation_phase(ticket).value(), WebView::HibernationOperationPhase::AbortResumed);
    MUST(manager.finish_hibernation_operation(ticket));
    send_control_command(control_socket, "finish\n"sv);
    EXPECT(pump_until(event_loop, [&] { return exited; }));
    cleanup.disarm();
#endif
}

TEST_CASE(process_manager_manual_remove_unverifies_and_retires_operation_before_reentrant_removal)
{
#if !defined(AK_OS_LINUX)
    return;
#else
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    auto child = MUST(spawn_shell("kill -STOP $$; exec sleep 30"sv));
    auto child_pid = child.pid();
    auto identity = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(child)));
    auto ticket = MUST(manager.reserve_hibernation_operation(identity, 0x1020304050607081ull));
    bool stopped_phase_visible = false;
    bool reentrant_remove_succeeded = false;
    manager.on_process_state_observed = [&](auto const& observation) {
        if (observation.child.child_id != identity.child_id || observation.kind != WebView::ProcessManager::ProcessStateObservation::Kind::Stopped)
            return;
        auto phase = manager.hibernation_operation_phase(ticket);
        stopped_phase_visible = phase.has_value() && phase.value() == WebView::HibernationOperationPhase::Stopped;
        reentrant_remove_succeeded = manager.remove_process(identity.child_id).has_value();
    };
    bool process_exit_callback = false;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int>) {
        if (process.pid() == child_pid)
            process_exit_callback = true;
    };
    ArmedScopeGuard cleanup = [&] {
        if (::kill(child_pid, 0) == 0) {
            (void)::kill(child_pid, SIGKILL);
            (void)pump_until(event_loop, [&] {
                errno = 0;
                return ::kill(child_pid, 0) < 0 && errno == ESRCH;
            });
        }
    };

    // The existing stop callback sees the phase already updated and may remove the child reentrantly.
    EXPECT(pump_until(event_loop, [&] { return reentrant_remove_succeeded; }));
    EXPECT(stopped_phase_visible);
    EXPECT(reentrant_remove_succeeded);
    EXPECT(!manager.hibernation_operation_phase(ticket).has_value());
    EXPECT(manager.request_hibernation_abort(ticket).is_error());
    EXPECT(manager.finish_hibernation_operation(ticket).is_error());
    EXPECT(!process_exit_callback);

    MUST(Core::System::kill(child_pid, SIGKILL));
    EXPECT(pump_until(event_loop, [&] {
        errno = 0;
        return ::kill(child_pid, 0) < 0 && errno == ESRCH;
    }));
    EXPECT(!process_exit_callback);
    cleanup.disarm();
#endif
}

TEST_CASE(unregistered_helper_scope_destruction_kills_and_reaps_owned_child)
{
    auto child = MUST(spawn_shell("exec sleep 30"sv));
    auto pid = child.pid();

    {
        WebView::Process unregistered_helper(WebView::ProcessType::WebContent, {}, move(child));
        EXPECT_EQ(unregistered_helper.child_id(), 0u);
    }

    int status = 0;
    errno = 0;
    auto wait_result = ::waitpid(pid, &status, WNOHANG);
    EXPECT_EQ(wait_result, -1);
    EXPECT_EQ(errno, ECHILD);
}
