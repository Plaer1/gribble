/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <LibWebCommon/Appearance/OpenClankAccents.h>

namespace Ladybird {

inline String open_clank_stack_color(i64 stack_id)
{
    VERIFY(stack_id > 0);
    auto palette_index = static_cast<u64>(stack_id - 1) % open_clank_accents.size();
    return MUST(String::formatted("#{:06x}", open_clank_accents[palette_index]));
}

}
