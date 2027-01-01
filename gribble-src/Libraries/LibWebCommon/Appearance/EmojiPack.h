/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Span.h>
#include <AK/Types.h>
#include <LibWebCommon/Export.h>

namespace Web::Appearance {

WEBCOMMON_API ReadonlyBytes emoji_pack_image(ReadonlyBytes pack, u32 seed);
WEBCOMMON_API u32 bundled_emoji_pack_count();
WEBCOMMON_API ReadonlyBytes bundled_emoji_pack_image(u32 seed);

}
