/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Array.h>
#include <AK/String.h>

namespace Ladybird {

inline constexpr Array<u32, 5> open_clank_accents { 0xf6be48, 0x62c7e8, 0xa8de53, 0xff776e, 0xed6ab0 };

inline String open_clank_stack_color(i64 stack_id)
{
    VERIFY(stack_id > 0);
    auto palette_index = static_cast<u64>(stack_id - 1) % open_clank_accents.size();
    return MUST(String::formatted("#{:06x}", open_clank_accents[palette_index]));
}

}
