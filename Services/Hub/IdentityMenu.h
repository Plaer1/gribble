/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Types.h>
#include <AK/Vector.h>

namespace Hub {

struct IdentityProfileRow {
    String id;
    String label;
    String group;
};

struct IdentityMenuState {
    u64 revision { 0 };
    Vector<IdentityProfileRow> profiles;
    bool follows_settings { true };
    bool native_override { false };
    Optional<String> selected_profile_id;
    String error_message;
};

struct IdentityMenuApplyResult {
    bool applied { false };
    String error_message;
};

}
