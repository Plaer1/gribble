/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Span.h>
#include <LibWebCommon/Export.h>

namespace Web::Appearance {

WEBCOMMON_API bool dashboard_settings_valid(ReadonlyBytes serialized);

}
