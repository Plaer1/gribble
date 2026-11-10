/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibSandbox/Sandbox.h>
#include <UserCSSCompiler/Sandbox.h>

namespace UserCSSCompiler {

ErrorOr<void> apply_filesystem_sandbox()
{
    // macOS applies its filesystem and syscall policy as one operation after the IPC endpoint is available.
    return {};
}

ErrorOr<void> apply_syscall_sandbox()
{
    return {};
}

ErrorOr<void> apply_sandbox(StringView mach_server_name)
{
    TRY(Sandbox::configure_runtime());
    return Sandbox::apply_macos_sandbox({
        .mach_server_name = mach_server_name,
        .network_access = Sandbox::NetworkAccess::Denied,
    });
}

}
