/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Appearance/DashboardSettings.h>
#include <LibWebCommon/RustFFI.h>

namespace Web::Appearance {

bool dashboard_settings_valid(ReadonlyBytes serialized)
{
    return FFI::dashboard_settings_valid(serialized);
}

}
