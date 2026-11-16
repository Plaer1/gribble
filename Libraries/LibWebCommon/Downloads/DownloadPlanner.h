/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ErrorOr.h>
#include <AK/JsonValue.h>
#include <LibWebCommon/Export.h>

namespace Web::Downloads {

// Pure, bounded transformation API. It never performs network or filesystem I/O.
WEBCOMMON_API ErrorOr<AK::JsonValue> plan(AK::JsonValue const& request);

}
