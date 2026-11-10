/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UserCSSCompiler/Sandbox.h>

namespace UserCSSCompiler {

ErrorOr<void> apply_filesystem_sandbox()
{
    return Error::from_string_literal("Less preprocessing is unavailable on this platform because process confinement is not implemented");
}

ErrorOr<void> apply_syscall_sandbox()
{
    return Error::from_string_literal("Less preprocessing is unavailable on this platform because process confinement is not implemented");
}

ErrorOr<void> apply_sandbox(StringView)
{
    return Error::from_string_literal("Less preprocessing is unavailable on this platform because process confinement is not implemented");
}

}
