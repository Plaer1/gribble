/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/StringView.h>

namespace UserCSSCompiler {
[[nodiscard]] ErrorOr<void> apply_sandbox(StringView mach_server_name);
[[nodiscard]] ErrorOr<void> apply_filesystem_sandbox();
[[nodiscard]] ErrorOr<void> apply_syscall_sandbox();
}
