/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/JsonValue.h>
#include <LibWebCommon/Export.h>

namespace Web::Appearance {

// Bounded, side-effect-free native appearance policy. Compatibility data is
// supplied by the browser service; this API never performs network or file I/O.
WEBCOMMON_API ErrorOr<AK::JsonValue> process(AK::JsonValue const& request);

}
