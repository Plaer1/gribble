/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::Customization {

struct WEB_API UserStyleVariableBinding {
    String name;
    String value;
    bool allows_safe_png_url { false };
};

// One enabled, browser-validated UserCSS installation. `source` is plain CSS (metadata comment
// removed) that may contain @-moz-document sections; `variables` are resolved browser-owned
// metadata bindings. They are substituted in the parsed CSS component tree before stylesheet
// construction and never read from document custom-property cascade.
struct WEB_API UserStyleRecord {
    String installation_id;
    u32 revision { 0 };
    i64 order { 0 };
    String source;
    Vector<UserStyleVariableBinding> variables {};
    // Browser-authored exact HTTP(S) hosts denied for this installation. Matching is performed
    // against each native Document URL so a cached page-wide style set remains frame-correct.
    Vector<String> disabled_hosts {};
};

static constexpr size_t maximum_user_style_set_bytes = 24 * 1024 * 1024;

WEB_API ErrorOr<Vector<UserStyleRecord>> parse_user_style_set(StringView encoded);

// Selects the sections that match the document URL and replaces only the document's
// customization-owned User-origin sheets. Page, user-agent and content-blocker sheets are untouched.
WEB_API void apply_user_styles_to_document(DOM::Document&, ReadonlySpan<UserStyleRecord>);

// Re-applies the set to every document hosted by the page (live update after edit/toggle/remove).
WEB_API void apply_user_styles_to_page(Page&, ReadonlySpan<UserStyleRecord>);

}
