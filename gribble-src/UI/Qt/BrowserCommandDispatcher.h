/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/StringView.h>
#include <LibURL/URL.h>

namespace Ladybird {

class Tab;

// Values are captured from the current native input event and are never deserialized from page script.
struct BrowserCommandInvocationContext {
    Optional<URL::URL> hovered_link;
};

class BrowserCommandDispatcher {
public:
    static bool dispatch(Tab&, StringView command_id, BrowserCommandInvocationContext const&);
    static bool dispatch_from_active_modal_owner(Tab&, StringView command_id);

private:
    static bool dispatch_impl(Tab&, StringView command_id, BrowserCommandInvocationContext const&, bool allow_active_modal_owner);
};

}
