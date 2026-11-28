/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibTest/TestCase.h>
#include <LibWebView/HibernationProcessHandle.h>
#include <LibWebView/Process.h>
#include <LibWebView/ProcessManager.h>

using namespace AK::TimeLiterals;

static String stat_line(pid_t pid, StringView comm, u64 start_time)
{
    StringBuilder builder;
    builder.appendff("{} ({}) S", pid, comm);
    for (size_t field = 4; field < 22; ++field)
        builder.append(" 1"sv);
    builder.appendff(" {}\n", start_time);
    return MUST(builder.to_string());
}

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

static ErrorOr<Core::Process> spawn_sleeping_child()
{
    Vector<ByteString> arguments { "-c"sv, ByteString("exec sleep 30"sv) };
    return Core::Process::spawn({
        .executable = "/bin/sh"sv,
        .die_with_parent = true,
        .arguments = move(arguments),
    });
}

TEST_CASE(hibernation_process_stat_parser_handles_parenthesized_comm_and_bounds)
{
    auto unusual = stat_line(123, "worker (nested)\nname"sv, 998877);
    auto parsed = WebView::HibernationProcessHandle::parse_proc_stat(unusual.bytes_as_string_view());
    EXPECT(!parsed.is_error());
    if (!parsed.is_error()) {
        EXPECT_EQ(parsed.value().pid, 123);
        EXPECT_EQ(parsed.value().start_time_ticks, 998877u);
    }

    auto embedded_close_paren = stat_line(124, "spaces and ) parens"sv, 1);
    EXPECT(!WebView::HibernationProcessHandle::parse_proc_stat(embedded_close_paren.bytes_as_string_view()).is_error());
    EXPECT(WebView::HibernationProcessHandle::parse_proc_stat("123 (short) S 1 2 3"sv).is_error());
    EXPECT(WebView::HibernationProcessHandle::parse_proc_stat("999999999999999999999999 (overflow) S"sv).is_error());
    auto zero_start = stat_line(123, "zero"sv, 0);
    EXPECT(WebView::HibernationProcessHandle::parse_proc_stat(zero_start.bytes_as_string_view()).is_error());
    auto oversized = MUST(String::repeated('x', 4097));
    EXPECT(WebView::HibernationProcessHandle::parse_proc_stat(oversized.bytes_as_string_view()).is_error());
}

TEST_CASE(hibernation_process_handle_binds_pidfd_cookie_and_only_kills_exact_process)
{
#if defined(AK_OS_LINUX) && __SIZEOF_POINTER__ == 8
    Core::EventLoop event_loop;
    WebView::ProcessManager manager;
    auto first_process = MUST(spawn_sleeping_child());
    auto second_process = MUST(spawn_sleeping_child());
    auto first_pid = first_process.pid();
    auto second_pid = second_process.pid();

    HashTable<u64> exited_children;
    manager.on_process_exited = [&](WebView::Process&& process, Optional<int>) {
        exited_children.set(process.child_id());
    };
    auto first_child = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(first_process)));
    auto second_child = manager.add_process(WebView::Process(WebView::ProcessType::WebContent, nullptr, move(second_process)));
    Optional<WebView::HibernationProcessHandle> first_handle;
    Optional<WebView::HibernationProcessHandle> second_handle;
    ScopeGuard cleanup = [&] {
        for (auto child : { first_child, second_child }) {
            if (manager.find_child(child.child_id).has_value())
                (void)manager.terminate_child(child.child_id, Core::Process::TerminationMode::Forceful);
        }
        (void)pump_until(event_loop, [&] { return exited_children.size() == 2; });
    };

    first_handle = MUST(WebView::HibernationProcessHandle::capture(first_child));
    second_handle = MUST(WebView::HibernationProcessHandle::capture(second_child));
    EXPECT_EQ(first_handle->identity().birth.pid, first_pid);
    EXPECT_EQ(second_handle->identity().birth.pid, second_pid);
    EXPECT(first_handle->identity().pidfs_inode != 0);
    EXPECT(second_handle->identity().pidfs_inode != 0);
    EXPECT(first_handle->identity().pidfs_inode != second_handle->identity().pidfs_inode);
    EXPECT(MUST(first_handle->is_close_on_exec()));
    EXPECT(!MUST(first_handle->is_terminal()));

    auto reopened = MUST(WebView::HibernationProcessHandle::probe(first_handle->identity()));
    EXPECT(reopened.has_value());
    if (reopened.has_value())
        EXPECT(reopened->identity() == first_handle->identity());

    auto wrong_cookie = first_handle->identity();
    ++wrong_cookie.pidfs_inode;
    auto cookie_mismatch = MUST(WebView::HibernationProcessHandle::probe(wrong_cookie));
    EXPECT(!cookie_mismatch.has_value());
    EXPECT(!MUST(first_handle->is_terminal()));

    auto wrong_ticks = first_handle->identity();
    ++wrong_ticks.birth.start_time_ticks;
    auto tick_mismatch = WebView::HibernationProcessHandle::probe(wrong_ticks);
    EXPECT(tick_mismatch.is_error());
    EXPECT(!MUST(first_handle->is_terminal()));

    auto wrong_boot = first_handle->identity();
    auto boot_id = wrong_boot.birth.boot_id;
    auto boot_bytes = boot_id.bytes_as_string_view();
    auto altered_boot_id = MUST(String::formatted("{}{}", boot_bytes[0] == '0' ? "1"sv : "0"sv, boot_bytes.substring_view(1)));
    wrong_boot.birth.boot_id = move(altered_boot_id);
    EXPECT(!MUST(WebView::HibernationProcessHandle::probe(wrong_boot)).has_value());

    auto malformed_pid_other_boot = wrong_boot;
    malformed_pid_other_boot.birth.pid = NumericLimits<i64>::max();
    EXPECT(WebView::HibernationProcessHandle::probe(malformed_pid_other_boot).is_error());

    MUST(first_handle->request_forceful_termination());
    EXPECT(MUST(first_handle->wait_until_terminal(5'000)));
    EXPECT(pump_until(event_loop, [&] { return exited_children.contains(first_child.child_id); }));
    EXPECT(MUST(first_handle->is_terminal()));
    EXPECT(!MUST(WebView::HibernationProcessHandle::probe(first_handle->identity())).has_value());

    MUST(second_handle->request_forceful_termination());
    EXPECT(pump_until(event_loop, [&] { return exited_children.contains(second_child.child_id); }));
    EXPECT_EQ(exited_children.size(), 2u);
    EXPECT(!manager.find_child(first_child.child_id).has_value());
    EXPECT(!manager.find_child(second_child.child_id).has_value());
#else
    // This module deliberately refuses to fall back to PID/start-tick signaling on unsupported systems.
    EXPECT(true);
#endif
}
