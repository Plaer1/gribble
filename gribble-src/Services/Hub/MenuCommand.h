/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Types.h>
#include <AK/Vector.h>

namespace Hub {

struct MenuCommandRow {
    String token;
    String command_id;
    String script_name;
    String name;
};

struct MenuCommandList {
    Vector<MenuCommandRow> rows;
    u64 omitted_count { 0 };
};

struct MenuCommandInvokeResult {
    bool invoked { false };
    String error_message;
};

}
