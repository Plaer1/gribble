/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Debug.h>
#include <AK/StackInfo.h>
#include <LibCore/ArgsParser.h>
#include <LibCore/CrashHandler.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibIPC/SingleServer.h>
#include <LibJS/Runtime/VM.h>
#include <LibMain/Main.h>
#include <UserCSSCompiler/Compiler.h>
#include <UserCSSCompiler/ConnectionFromClient.h>
#include <UserCSSCompiler/Sandbox.h>

#if defined(AK_OS_LINUX) || defined(AK_OS_MACOS)
#    include <sys/resource.h>
#endif

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    AK::set_rich_debug_enabled(true);

    int crash_report_fd = -1;
    StringView mach_server_name;
    StringView compiler_kind_name = "less"sv;
    bool wait_for_debugger = false;
    bool disable_sandbox = false;
    Core::ArgsParser args_parser;
    args_parser.add_option(crash_report_fd, "Descriptor for anonymous crash diagnostics", "crash-report-fd", 0, "fd");
    args_parser.add_option(mach_server_name, "Mach server name", "mach-server-name", 0, "mach_server_name");
    args_parser.add_option(compiler_kind_name, "Pinned compiler kind selected by the browser", "compiler-kind", 0, "kind");
    args_parser.add_option(wait_for_debugger, "Wait for debugger", "wait-for-debugger");
    args_parser.add_option(disable_sandbox, "Disable the launch sandbox (compiler restrictions always apply)", "disable-sandbox");
    args_parser.parse(arguments);
    auto compiler_kind = UserCSSCompiler::compiler_kind_from_name(compiler_kind_name);
    if (!compiler_kind.has_value())
        return Error::from_string_literal("Unknown user style compiler kind");

#if defined(AK_OS_WINDOWS)
    if (auto crash_report = Core::take_inherited_handle("crash-report"sv); !crash_report.is_error()) {
        if (auto result = Core::CrashHandler::initialize(crash_report.value()); result.is_error())
            warnln("Could not install compiler crash reporting: {}", result.error());
        (void)crash_report.release_value().release();
    }
#else
    if (crash_report_fd >= 0) {
        if (auto result = Core::CrashHandler::initialize(crash_report_fd); result.is_error())
            warnln("Could not install compiler crash reporting: {}", result.error());
    }
#endif
    if (wait_for_debugger)
        Core::Process::wait_for_debugger_and_break();

#if defined(AK_OS_LINUX) || defined(AK_OS_MACOS)
    // This is a one-job process. The parent also enforces a shorter wall-clock deadline and kills a timed-out child.
    TRY(Core::System::set_resource_limits(RLIMIT_CPU, 10));
#endif

    // This helper compiles untrusted styles in an interpreter-only VM. Never inherit a host setting that enables JIT
    // code generation, which would require executable mappings forbidden by its sandbox.
    TRY(Core::Environment::set("LIBJS_JIT"sv, "off"sv, Core::Environment::Overwrite::Yes));

#if defined(AK_OS_LINUX)
    // Landlock applies to the current thread and descendants, so establish filesystem confinement before either the
    // JS VM (whose GC may start a worker) or IPC transport (which starts threads). The only proc access needed after
    // this point is through these two preopened, read-only, CLOEXEC measurement descriptors.
    auto measurement_files = TRY(UserCSSCompiler::Compiler::open_resource_measurement_files());
    [[maybe_unused]] AK::StackInfo const main_thread_stack_info;
    TRY(UserCSSCompiler::apply_filesystem_sandbox());
    auto compiler = TRY(UserCSSCompiler::Compiler::create(move(measurement_files), *compiler_kind));
    TRY(UserCSSCompiler::apply_syscall_sandbox());
    auto& event_loop = Core::EventLoop::initialize_for_current_thread();
    auto client = TRY(IPC::take_over_accepted_client_from_system_server<UserCSSCompiler::ConnectionFromClient>(mach_server_name, *compiler));
#else
    auto& event_loop = Core::EventLoop::initialize_for_current_thread();
    auto compiler = TRY(UserCSSCompiler::Compiler::create(*compiler_kind));
    auto client = TRY(IPC::take_over_accepted_client_from_system_server<UserCSSCompiler::ConnectionFromClient>(mach_server_name, *compiler));
    TRY(UserCSSCompiler::apply_sandbox(mach_server_name));
#endif
    return event_loop.exec();
}
