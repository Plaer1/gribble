/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibSandbox/Sandbox.h>
#include <LibSandbox/Seccomp.h>
#include <UserCSSCompiler/Sandbox.h>

namespace UserCSSCompiler {

ErrorOr<void> apply_filesystem_sandbox()
{
    TRY(Sandbox::install_no_new_privileges());
    TRY(Sandbox::configure_runtime());
    TRY(Sandbox::restrict_filesystem_with_landlock());
    return {};
}

ErrorOr<void> apply_syscall_sandbox()
{
    Sandbox::SeccompPolicy policy;
    policy.deny_readonly_filesystem_probes();
    policy.allow_file_descriptor_operations();
    policy.allow_ipc();
    policy.allow_memory_without_executable_mappings();
    policy.allow_signals();
    policy.allow_clocks();
    policy.allow_common_runtime();
    TRY(policy.install());
    return {};
}

ErrorOr<void> apply_sandbox(StringView)
{
    TRY(apply_filesystem_sandbox());
    return apply_syscall_sandbox();
}

}
