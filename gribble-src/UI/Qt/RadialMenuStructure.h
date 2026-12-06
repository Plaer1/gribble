/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/StringView.h>
#include <UI/Qt/RadialActionID.h>

namespace Ladybird {

enum class RadialHome : u8 {
    Navigation,
    Context,
    Page,
    TabsAndStacks,
    SiteControls,
    Tools,
    Shortcuts,
};

struct RadialHomeDescriptor {
    RadialHome id;
    StringView title;
    StringView icon;
};

size_t radial_home_count();
RadialHomeDescriptor const& radial_home_descriptor(size_t index);
RadialHomeDescriptor const& radial_home_descriptor(RadialHome);
RadialHome radial_home_for_native_action(ActionID);
Optional<RadialHome> radial_home_for_builtin_entry(StringView id, StringView command_id, bool is_command);
Optional<ActionID> radial_native_action_for_command(StringView command_id);
bool radial_builtin_alias_matches_native_action(
    StringView entry_id, StringView command_id, bool is_command, ActionID native_action);

} // namespace Ladybird
