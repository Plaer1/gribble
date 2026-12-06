/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibMain/Main.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Customization/UserCSSCompilerDispatcher.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/ProcessType.h>

#include <signal.h>

namespace {

class TestApplication final : public WebView::Application {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : WebView::Application(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
        web_content_options.force_cpu_painting = WebView::ForceCPUPainting::Yes;
    }

    virtual bool should_coordinate_browser_process() const override { return false; }
};

struct CompilerProcess {
    u64 child_id { 0 };
    pid_t pid { -1 };
};

static Vector<CompilerProcess> compiler_processes()
{
    Vector<CompilerProcess> children;
    WebView::Application::process_manager().for_each_process([&](auto& process) {
        if (process.type() == WebView::ProcessType::UserCSSCompiler)
            children.append({ process.child_id(), process.pid() });
    });
    return children;
}

static Optional<u32> process_status_number(pid_t pid, StringView field_name)
{
    auto status = Core::File::open(ByteString::formatted("/proc/{}/status", pid), Core::File::OpenMode::Read);
    if (status.is_error())
        return {};
    auto contents = status.release_value()->read_until_eof();
    if (contents.is_error())
        return {};
    for (auto line : StringView { contents.value().bytes() }.split_view('\n')) {
        if (!line.starts_with(field_name))
            continue;
        return line.substring_view(field_name.length()).trim_whitespace().to_number<u32>();
    }
    return {};
}

template<typename Predicate>
static bool wait_for(Predicate predicate, int timeout_ms = 30'000)
{
    bool timed_out = false;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(timeout_ms), [&] { timed_out = true; });
    timeout->start();
    Core::EventLoop::current().spin_until([&] { return predicate() || timed_out; });
    timeout->stop();
    return !timed_out && predicate();
}

static void pump_event_loop_for(int duration_ms)
{
    bool elapsed = false;
    auto timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(duration_ms), [&] { elapsed = true; });
    timer->start();
    Core::EventLoop::current().spin_until([&] { return elapsed; });
    timer->stop();
}

static Optional<CompilerProcess> wait_for_sandboxed_compiler()
{
    Optional<CompilerProcess> result;
    auto parent_filter_count = process_status_number(Core::System::getpid(), "Seccomp_filters:"sv);
    VERIFY(parent_filter_count.has_value());
    // Seccomp installation does not itself notify the parent, so tick the event loop while looking for the real
    // child status rather than treating PM registration alone as a started helper.
    auto poll = Core::Timer::create_repeating(AK::Duration::from_milliseconds(1), [] {});
    poll->start();
    bool found = wait_for([&] {
        auto children = compiler_processes();
        VERIFY(children.size() <= 1);
        if (children.is_empty())
            return false;
        auto seccomp_mode = process_status_number(children[0].pid, "Seccomp:"sv);
        auto filter_count = process_status_number(children[0].pid, "Seccomp_filters:"sv);
        // The test runner may itself inherit a filter from its environment. Require the helper's count to exceed the
        // parent baseline, so PM registration plus an inherited filter cannot masquerade as helper sandbox startup.
        if (!seccomp_mode.has_value() || *seccomp_mode != 2 || !filter_count.has_value() || *filter_count <= *parent_filter_count)
            return false;
        result = children[0];
        return true;
    });
    poll->stop();
    VERIFY(found);
    return result;
}

static String recursive_less_source()
{
    return ".recurse(@n) when (@n > 0) { .recurse(@n - 1); } .recurse(@n) when (@n = 0) {} .root { .recurse(100000); }"_string;
}

static void verify_single_compiler_child_at_observable_boundaries()
{
    VERIFY(compiler_processes().size() <= 1);
}

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    auto test_profile_root = ByteString::formatted("{}/Ladybird-TestUserCSSCompilerDispatcher-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
    TRY(Core::Directory::create(test_profile_root, Core::Directory::CreateDirectories::Yes));
    auto cleanup_test_config_directory = ScopeGuard([&] {
        MUST(FileSystem::remove(test_profile_root, FileSystem::RecursionMode::Allowed));
    });
    constexpr Array<StringView, 5> profile_variables {
        "XDG_CONFIG_HOME"sv,
        "XDG_DATA_HOME"sv,
        "XDG_CACHE_HOME"sv,
        "XDG_STATE_HOME"sv,
        "XDG_RUNTIME_DIR"sv,
    };
    constexpr Array<StringView, 5> profile_directories {
        "config"sv,
        "data"sv,
        "cache"sv,
        "state"sv,
        "runtime"sv,
    };
    for (size_t i = 0; i < profile_variables.size(); ++i) {
        auto variable = profile_variables[i];
        auto leaf = profile_directories[i];
        auto path = ByteString::formatted("{}/{}", test_profile_root, leaf);
        TRY(Core::Directory::create(path, Core::Directory::CreateDirectories::Yes));
        if (variable == "XDG_RUNTIME_DIR"sv)
            TRY(Core::System::chmod(path, 0700));
        TRY(Core::Environment::set(variable, path, Core::Environment::Overwrite::Yes));
    }

#if defined(LADYBIRD_BINARY_PATH)
    auto app = TRY(TestApplication::create(arguments, LADYBIRD_BINARY_PATH));
#else
    auto app = TRY(TestApplication::create(arguments, OptionalNone {}));
#endif

    auto& dispatcher = WebView::Customization::UserCSSCompilerDispatcher::the();
    auto session_id = WebView::Application::default_session().session_id();
    size_t observed_peak_children = 0;
    bool observed_overlap = false;
    auto process_watch = Core::Timer::create_repeating(AK::Duration::from_milliseconds(2), [&] {
        auto count = compiler_processes().size();
        observed_peak_children = max(observed_peak_children, count);
        observed_overlap |= count > 1;
    });
    process_watch->start();

    // Two independent real helper requests must both cross IPC and complete in submission order. At the second
    // result callback the first child must already have been removed by ProcessMonitor.
    Vector<int> completion_order;
    Optional<u64> first_child_id;
    bool first_success = false;
    bool second_success = false;
    bool reentrant_result_submit_accepted = false;
    auto first_submit = dispatcher.submit(session_id, "bootstrap-first"_string, "inc-1"_string,
        "@tone: red; .first { color: @tone; .nested { display: block; } }"_string, "{\"@tone\":\"green\"}"_string,
        [&](auto result) {
            verify_single_compiler_child_at_observable_boundaries();
            first_success = result.success && result.css.contains("color: green"sv) && result.css.contains("display: block"sv);
            for (auto const& process : compiler_processes())
                first_child_id = process.child_id;
            completion_order.append(1);
            auto reentrant_submit = dispatcher.submit(session_id, "bootstrap-second"_string, "inc-1"_string,
                ".second { color: blue; }"_string, "{}"_string,
                [&](auto second_result) {
                    verify_single_compiler_child_at_observable_boundaries();
                    second_success = second_result.success && second_result.css.contains("color: blue"sv);
                    if (first_child_id.has_value())
                        VERIFY(!WebView::Application::process_manager().find_child(*first_child_id).has_value());
                    completion_order.append(2);
                });
            reentrant_result_submit_accepted = !reentrant_submit.is_error();
        });
    VERIFY(!first_submit.is_error());
    VERIFY(wait_for([&] { return completion_order.size() == 2; }));
    VERIFY(first_success && second_success);
    VERIFY(reentrant_result_submit_accepted);
    VERIFY(completion_order[0] == 1 && completion_order[1] == 2);
    VERIFY(first_child_id.has_value());

    bool stylus_success = false;
    auto stylus_submit = dispatcher.submit(session_id, UserCSSCompiler::CompilerKind::Stylus,
        "stylus-bootstrap"_string, "inc-stylus-1"_string,
        ".card\n  color: accent\n  .label\n    font-weight: bold\n"_string,
        R"({"accent":"purple"})"_string,
        [&](auto result) {
            verify_single_compiler_child_at_observable_boundaries();
            stylus_success = result.success
                && result.compiler_identity == UserCSSCompiler::stylus_compiler_identity
                && result.css.contains("color: #800080"sv)
                && result.css.contains("font-weight: bold"sv);
        });
    VERIFY(!stylus_submit.is_error());
    VERIFY(wait_for([&] { return stylus_success && compiler_processes().is_empty(); }));

    // Supersede a recursive Less compile only after its real helper has installed seccomp. The old callback must
    // settle once and the replacement cannot launch until the old child has reached ProcessMonitor terminal state.
    size_t superseded_callbacks = 0;
    bool replacement_succeeded = false;
    auto supersede_submit = dispatcher.submit(session_id, "recursive-style"_string, "inc-1"_string,
        recursive_less_source(), "{}"_string,
        [&](auto result) {
            ++superseded_callbacks;
            VERIFY(!result.success);
            VERIFY(result.error_code == "superseded"sv);
        });
    VERIFY(!supersede_submit.is_error());
    auto old_recursive_child = wait_for_sandboxed_compiler();
    VERIFY(old_recursive_child.has_value());
    VERIFY(superseded_callbacks == 0);
    auto replacement_submit = dispatcher.submit(session_id, "recursive-style"_string, "inc-1"_string,
        ".replacement { color: purple; }"_string, "{}"_string,
        [&](auto result) {
            replacement_succeeded = result.success && result.css.contains("color: purple"sv);
            if (old_recursive_child.has_value())
                VERIFY(!WebView::Application::process_manager().find_child(old_recursive_child->child_id).has_value());
            verify_single_compiler_child_at_observable_boundaries();
        });
    VERIFY(!replacement_submit.is_error());
    VERIFY(wait_for([&] { return superseded_callbacks == 1 && replacement_succeeded; }));
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));
    VERIFY(superseded_callbacks == 1);

    // A true BrowsingSession close invokes cancel_session from the destructor. It drops the callback and kills only
    // that session's active child before the session's Manager/Store members are destroyed.
    size_t closed_session_callbacks = 0;
    Optional<CompilerProcess> closed_session_child;
    {
        auto private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        auto private_session_id = private_session->session_id();
        auto submit = dispatcher.submit(private_session_id, "private-close"_string, "inc-1"_string,
            recursive_less_source(), "{}"_string,
            [&](auto) { ++closed_session_callbacks; });
        VERIFY(!submit.is_error());
        closed_session_child = wait_for_sandboxed_compiler();
        VERIFY(closed_session_child.has_value());
        for (size_t i = 0; i < 2; ++i) {
            auto queued = dispatcher.submit(private_session_id, MUST(String::formatted("private-pending-{}", i)), "inc-1"_string,
                ".private-pending { color: green; }"_string, "{}"_string,
                [&](auto) { ++closed_session_callbacks; });
            VERIFY(!queued.is_error());
        }
        WebView::Application::the().reset_private_browsing_session();
    }
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));
    VERIFY(closed_session_callbacks == 0);

    // cancel_installation queues its failure asynchronously. Closing the owning session in the same turn must erase
    // that notification too, before a deferred completion can reach a destroyed session.
    size_t canceled_then_closed_callbacks = 0;
    {
        auto private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        auto private_session_id = private_session->session_id();
        auto submit = dispatcher.submit(private_session_id, "private-queued-cancel"_string, "inc-1"_string,
            ".private-queued-cancel { color: green; }"_string, "{}"_string,
            [&](auto) { ++canceled_then_closed_callbacks; });
        VERIFY(!submit.is_error());
        dispatcher.cancel_installation(private_session_id, "private-queued-cancel"sv, "inc-1"sv);
        WebView::Application::the().reset_private_browsing_session();
    }
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));
    pump_event_loop_for(20);
    VERIFY(canceled_then_closed_callbacks == 0);

    // Unexpected child death may be reported by IPC disconnect or terminal ProcessMonitor first. Either way there is
    // exactly one failure and no retry/extra child; terminate only the compiler PID registered for this request.
    size_t death_callbacks = 0;
    bool death_was_failure = false;
    auto death_submit = dispatcher.submit(session_id, "unexpected-death"_string, "inc-1"_string,
        recursive_less_source(), "{}"_string,
        [&](auto result) {
            ++death_callbacks;
            death_was_failure = !result.success;
        });
    VERIFY(!death_submit.is_error());
    auto doomed_child = wait_for_sandboxed_compiler();
    VERIFY(doomed_child.has_value());
    if (doomed_child.has_value())
        MUST(Core::System::kill(doomed_child->pid, SIGKILL));
    VERIFY(wait_for([&] { return death_callbacks == 1 && compiler_processes().is_empty(); }));
    VERIFY(death_was_failure);
    bool retry_wait_elapsed = false;
    auto retry_wait = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(200), [&] { retry_wait_elapsed = true; });
    retry_wait->start();
    Core::EventLoop::current().spin_until([&] { return retry_wait_elapsed; });
    retry_wait->stop();
    VERIFY(death_callbacks == 1);
    VERIFY(compiler_processes().is_empty());

    // Explicit cancellation delivers its callback asynchronously. That callback may reenter submit; the accepted
    // follow-up waits for the cancelled child's terminal ProcessMonitor event before launch.
    size_t cancel_callback_count = 0;
    bool cancel_followup_submit_accepted = false;
    bool cancel_followup_succeeded = false;
    auto cancel_reentrant = dispatcher.submit(session_id, "cancel-reentrant"_string, "inc-1"_string,
        recursive_less_source(), "{}"_string,
        [&](auto result) {
            ++cancel_callback_count;
            VERIFY(!result.success && result.error_code == "cancelled"sv);
            auto followup_submit = dispatcher.submit(session_id, "cancel-followup"_string, "inc-1"_string,
                ".cancel-followup { color: orange; }"_string, "{}"_string,
                [&](auto followup_result) {
                    cancel_followup_succeeded = followup_result.success && followup_result.css.contains("color: orange"sv);
                    verify_single_compiler_child_at_observable_boundaries();
                });
            cancel_followup_submit_accepted = !followup_submit.is_error();
        });
    VERIFY(!cancel_reentrant.is_error());
    auto cancel_reentrant_child = wait_for_sandboxed_compiler();
    VERIFY(cancel_reentrant_child.has_value());
    dispatcher.cancel_installation(session_id, "cancel-reentrant"sv, "inc-1"sv);
    VERIFY(wait_for([&] { return cancel_callback_count == 1 && cancel_followup_succeeded; }));
    VERIFY(cancel_followup_submit_accepted);
    if (cancel_reentrant_child.has_value())
        VERIFY(!WebView::Application::process_manager().find_child(cancel_reentrant_child->child_id).has_value());
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));

    // Queue saturation must reject only the excess request and preserve admitted jobs.
    size_t cancelled_callbacks = 0;
    Vector<size_t> queued_completion_order;
    auto queue_blocker = dispatcher.submit(session_id, "queue-blocker"_string, "inc-1"_string,
        recursive_less_source(), "{}"_string,
        [&](auto result) {
            ++cancelled_callbacks;
            VERIFY(!result.success && result.error_code == "cancelled"sv);
        });
    VERIFY(!queue_blocker.is_error());
    auto queue_blocker_child = wait_for_sandboxed_compiler();
    VERIFY(queue_blocker_child.has_value());
    for (size_t i = 0; i < 8; ++i) {
        auto submit = dispatcher.submit(session_id, MUST(String::formatted("queue-{}", i)), "inc-1"_string,
            ".queued { color: red; }"_string, "{}"_string,
            [&, i](auto result) {
                VERIFY(result.success);
                queued_completion_order.append(i);
            });
        VERIFY(!submit.is_error());
    }
    auto excess_queue = dispatcher.submit(session_id, "queue-excess"_string, "inc-1"_string, ".x{}"_string, "{}"_string, [](auto) {});
    VERIFY(excess_queue.is_error());
    dispatcher.cancel_installation(session_id, "queue-blocker"sv, "inc-1"sv);
    VERIFY(wait_for([&] { return cancelled_callbacks == 1 && queued_completion_order.size() == 8; }, 60'000));
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));
    for (size_t i = 0; i < queued_completion_order.size(); ++i)
        VERIFY(queued_completion_order[i] == i);

    // Aggregate source+variables admission reaches exactly 8 MiB with four jobs. A fifth request is refused while
    // all four previously admitted jobs remain queued and subsequently complete.
    cancelled_callbacks = 0;
    queued_completion_order.clear();
    auto large_blank_source = MUST(String::repeated(' ', 2 * 1024 * 1024 - 2));
    auto byte_blocker = dispatcher.submit(session_id, "byte-blocker"_string, "inc-1"_string,
        recursive_less_source(), "{}"_string,
        [&](auto result) {
            ++cancelled_callbacks;
            VERIFY(!result.success && result.error_code == "cancelled"sv);
        });
    VERIFY(!byte_blocker.is_error());
    auto byte_blocker_child = wait_for_sandboxed_compiler();
    VERIFY(byte_blocker_child.has_value());
    for (size_t i = 0; i < 4; ++i) {
        auto submit = dispatcher.submit(session_id, MUST(String::formatted("bytes-{}", i)), "inc-1"_string,
            large_blank_source, "{}"_string,
            [&, i](auto result) {
                VERIFY(result.success);
                queued_completion_order.append(i);
            });
        VERIFY(!submit.is_error());
    }
    auto excess_bytes = dispatcher.submit(session_id, "bytes-excess"_string, "inc-1"_string, ".x{}"_string, "{}"_string, [](auto) {});
    VERIFY(excess_bytes.is_error());
    dispatcher.cancel_installation(session_id, "byte-blocker"sv, "inc-1"sv);
    VERIFY(wait_for([&] { return cancelled_callbacks == 1 && queued_completion_order.size() == 4; }, 60'000));
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));
    for (size_t i = 0; i < queued_completion_order.size(); ++i)
        VERIFY(queued_completion_order[i] == i);

    // Exercise the real parent-enforced wall deadline. Stop only the registered, already sandboxed compiler child so
    // it cannot respond or exit itself; the queued successor must wait for that exact child's terminal PM event.
    size_t deadline_failure_callbacks = 0;
    bool deadline_failure_seen = false;
    bool deadline_successor_succeeded = false;
    auto deadline_submit = dispatcher.submit(session_id, "wall-deadline"_string, "inc-1"_string,
        recursive_less_source(), "{}"_string,
        [&](auto result) {
            ++deadline_failure_callbacks;
            deadline_failure_seen = !result.success;
        });
    VERIFY(!deadline_submit.is_error());
    auto deadline_child = wait_for_sandboxed_compiler();
    VERIFY(deadline_child.has_value());
    if (deadline_child.has_value()) {
        auto child_id = deadline_child->child_id;
        auto child_pid = deadline_child->pid;
        auto cleanup_stopped_child = ArmedScopeGuard([&] {
            if (WebView::Application::process_manager().find_child(child_id).has_value()) {
                (void)Core::System::kill(child_pid, SIGCONT);
                (void)Core::System::kill(child_pid, SIGKILL);
            }
        });
        MUST(Core::System::kill(child_pid, SIGSTOP));
        bool successor_submit_accepted = false;
        auto successor_submit = dispatcher.submit(session_id, "wall-deadline-successor"_string, "inc-1"_string,
            ".deadline-successor { color: purple; }"_string, "{}"_string,
            [&](auto result) {
                deadline_successor_succeeded = result.success && result.css.contains(".deadline-successor"sv);
                VERIFY(!WebView::Application::process_manager().find_child(child_id).has_value());
                verify_single_compiler_child_at_observable_boundaries();
            });
        successor_submit_accepted = !successor_submit.is_error();
        VERIFY(successor_submit_accepted);
        VERIFY(wait_for([&] { return deadline_failure_callbacks == 1 && deadline_successor_succeeded; }, 45'000));
        VERIFY(deadline_failure_seen);
        VERIFY(deadline_failure_callbacks == 1);
        VERIFY(!WebView::Application::process_manager().find_child(child_id).has_value());
        cleanup_stopped_child.disarm();
    }
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));

    // Same-turn coalescing can create deferred supersede notifications faster than the event loop can deliver them.
    // The registry admits at most 32 total callbacks, rejects the next request without disturbing the last admitted
    // job, then delivers each superseded callback exactly once.
    size_t coalesced_supersede_callbacks = 0;
    bool coalesced_latest_succeeded = false;
    for (size_t i = 0; i < 32; ++i) {
        auto coalesce_result = dispatcher.submit(session_id, "same-turn-coalesce"_string, "inc-1"_string,
            MUST(String::formatted(".coalesced-{} {{ color: red; }}", i)), "{}"_string,
            [&, i](auto result) {
                if (i == 31) {
                    coalesced_latest_succeeded = result.success && result.css.contains(".coalesced-31"sv);
                    return;
                }
                ++coalesced_supersede_callbacks;
                VERIFY(!result.success && result.error_code == "superseded"sv);
            });
        VERIFY(!coalesce_result.is_error());
    }
    auto registry_overflow = dispatcher.submit(session_id, "same-turn-coalesce"_string, "inc-1"_string,
        ".must-not-replace { color: black; }"_string, "{}"_string, [](auto) {});
    VERIFY(registry_overflow.is_error());
    VERIFY(wait_for([&] { return coalesced_supersede_callbacks == 31 && coalesced_latest_succeeded; }));
    VERIFY(coalesced_supersede_callbacks == 31);
    VERIFY(wait_for([] { return compiler_processes().is_empty(); }));

    // Shutdown is terminal. A queued supersede notification and its replacement job are both removed before their
    // deferred turns run, so neither callback can escape after application teardown begins.
    size_t shutdown_suppressed_callbacks = 0;
    auto shutdown_old = dispatcher.submit(session_id, "shutdown-coalesce"_string, "inc-1"_string,
        ".old { color: red; }"_string, "{}"_string, [&](auto) { ++shutdown_suppressed_callbacks; });
    VERIFY(!shutdown_old.is_error());
    auto shutdown_new = dispatcher.submit(session_id, "shutdown-coalesce"_string, "inc-1"_string,
        ".new { color: blue; }"_string, "{}"_string, [&](auto) { ++shutdown_suppressed_callbacks; });
    VERIFY(!shutdown_new.is_error());
    dispatcher.shutdown();
    pump_event_loop_for(20);
    VERIFY(compiler_processes().is_empty());
    VERIFY(shutdown_suppressed_callbacks == 0);

    process_watch->stop();
    VERIFY(!observed_overlap);
    VERIFY(observed_peak_children <= 1);
    return 0;
}
