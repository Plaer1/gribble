/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/Time.h>
#include <LibCore/Directory.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibWebView/BrowserProcess.h>
#include <LibWebView/SessionStoreLock.h>

#include <chrono>
#include <thread>

using namespace WebView;

static ByteString helper_executable_path()
{
    auto directory = LexicalPath::dirname(MUST(Core::System::current_executable_path()));
#if defined(AK_OS_WINDOWS)
    return LexicalPath::join(directory, "SessionStoreLockTestHelper.exe"sv).string();
#else
    return LexicalPath::join(directory, "SessionStoreLockTestHelper"sv).string();
#endif
}

static ByteString make_runtime_directory(StringView label)
{
    auto path = LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("session-store-lock-{}-{:016x}", label, get_random<u64>())).string();
    MUST(Core::Directory::create(path, Core::Directory::CreateDirectories::Yes));
    return path;
}

static ByteString helper_marker_path(StringView runtime, StringView name)
{
    return LexicalPath::join(runtime, name).string();
}

static bool wait_for_file(StringView path, AK::Duration timeout)
{
    auto deadline = AK::MonotonicTime::now() + timeout;
    while (AK::MonotonicTime::now() < deadline) {
        if (FileSystem::exists(path))
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return FileSystem::exists(path);
}

static Core::Process spawn_helper(Vector<ByteString> const& arguments)
{
    return MUST(Core::Process::spawn({
        .executable = helper_executable_path(),
        .arguments = arguments,
    }));
}

static void release_helper(ByteString const& release_path)
{
    auto file = MUST(Core::File::open(release_path, Core::File::OpenMode::Write));
    MUST(file->write_until_depleted("release\n"sv.bytes()));
}

TEST_CASE(exclusive_lock_blocks_another_process_until_release)
{
    auto runtime = make_runtime_directory("exclusion"sv);
    ScopeGuard cleanup = [&] { MUST(FileSystem::remove(runtime, FileSystem::RecursionMode::Allowed)); };
    auto ready = helper_marker_path(runtime, "ready"sv);
    auto release = helper_marker_path(runtime, "release"sv);
    auto acquired = helper_marker_path(runtime, "acquired"sv);

    auto holder = spawn_helper({ "hold"sv, runtime, ready, release });
    if (!wait_for_file(ready, AK::Duration::from_seconds(5))) {
        (void)Core::Process::terminate_process(holder.pid(), Core::Process::TerminationMode::Forceful);
        (void)holder.wait_for_termination();
        EXPECT(false);
        return;
    }

    auto contender = spawn_helper({ "acquire"sv, runtime, acquired });
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT(!FileSystem::exists(acquired));

    release_helper(release);
    EXPECT_EQ(MUST(contender.wait_for_termination()), 0);
    EXPECT_EQ(MUST(holder.wait_for_termination()), 0);
    EXPECT(FileSystem::exists(acquired));
    EXPECT(FileSystem::exists(LexicalPath::join(runtime, "session-store.lock"sv).string()));
}

TEST_CASE(kernel_releases_lock_after_process_death_without_removing_lock_file)
{
    auto runtime = make_runtime_directory("crash"sv);
    ScopeGuard cleanup = [&] { MUST(FileSystem::remove(runtime, FileSystem::RecursionMode::Allowed)); };
    auto ready = helper_marker_path(runtime, "ready"sv);
    auto release = helper_marker_path(runtime, "release"sv);

    auto holder = spawn_helper({ "hold"sv, runtime, ready, release });
    if (!wait_for_file(ready, AK::Duration::from_seconds(5))) {
        (void)Core::Process::terminate_process(holder.pid(), Core::Process::TerminationMode::Forceful);
        (void)holder.wait_for_termination();
        EXPECT(false);
        return;
    }

    auto lock_path = LexicalPath::join(runtime, "session-store.lock"sv).string();
    EXPECT(FileSystem::exists(lock_path));
    MUST(Core::Process::terminate_process(holder.pid(), Core::Process::TerminationMode::Forceful));
    (void)holder.wait_for_termination();

    auto acquired = helper_marker_path(runtime, "after-crash"sv);
    auto contender = spawn_helper({ "acquire"sv, runtime, acquired });
    EXPECT_EQ(MUST(contender.wait_for_termination()), 0);
    EXPECT(FileSystem::exists(acquired));
    EXPECT(FileSystem::exists(lock_path));
}

TEST_CASE(lock_is_profile_scoped_and_does_not_create_missing_runtime_directories)
{
    auto first_runtime = make_runtime_directory("first"sv);
    ScopeGuard first_cleanup = [&] { MUST(FileSystem::remove(first_runtime, FileSystem::RecursionMode::Allowed)); };
    auto second_runtime = make_runtime_directory("second"sv);
    ScopeGuard second_cleanup = [&] { MUST(FileSystem::remove(second_runtime, FileSystem::RecursionMode::Allowed)); };

    auto first_lock = MUST(SessionStoreLock::acquire(first_runtime));
    auto second_lock = MUST(SessionStoreLock::acquire(second_runtime));
    EXPECT(FileSystem::exists(LexicalPath::join(first_runtime, "session-store.lock"sv).string()));
    EXPECT(FileSystem::exists(LexicalPath::join(second_runtime, "session-store.lock"sv).string()));

    auto missing_runtime = LexicalPath::join(first_runtime, "missing"sv).string();
    EXPECT(SessionStoreLock::acquire(missing_runtime).is_error());
    EXPECT(!FileSystem::exists(missing_runtime));
}

#if defined(AK_OS_LINUX)
TEST_CASE(profile_forwarding_still_works_while_main_process_holds_session_store_lock)
{
    auto runtime = make_runtime_directory("forwarding"sv);
    ScopeGuard cleanup = [&] { MUST(FileSystem::remove(runtime, FileSystem::RecursionMode::Allowed)); };

    auto& event_loop = Core::EventLoop::initialize_for_current_thread();
    BrowserProcess server;
    auto disposition = MUST(server.connect({}, NewWindow::No, runtime, "lock-test-profile"sv));
    VERIFY(disposition == BrowserProcess::ProcessDisposition::ContinueMainProcess);

    auto session_store_lock = MUST(SessionStoreLock::acquire(runtime));
    bool received_forwarded_tab = false;
    server.on_new_tab = [&](auto const& urls) {
        received_forwarded_tab = urls.size() == 1 && urls[0].serialize() == "https://forwarded.example/"sv;
        event_loop.quit(0);
    };

    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(5), [&] { event_loop.quit(1); });
    timeout->start();
    auto client = spawn_helper({ "forward"sv, runtime });

    auto loop_status = event_loop.exec();
    timeout->stop();
    EXPECT_EQ(loop_status, 0);
    EXPECT(received_forwarded_tab);
    EXPECT_EQ(MUST(client.wait_for_termination()), 0);
}
#endif
