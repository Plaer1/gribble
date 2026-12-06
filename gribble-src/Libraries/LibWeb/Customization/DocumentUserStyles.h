/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/NonnullRefPtr.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/RefCounted.h>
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
    String installation_incarnation {};
    u32 revision { 0 };
    i64 order { 0 };
    String source;
    Vector<UserStyleVariableBinding> variables {};
    // Browser-authored exact HTTP(S) hosts denied for this installation. Matching is performed
    // against each native Document URL so a cached page-wide style set remains frame-correct.
    Vector<String> disabled_hosts {};
};

struct WEB_API AppliedUserStyle {
    String installation_id;
    String installation_incarnation;
    u32 revision { 0 };
};

static constexpr size_t maximum_user_style_set_bytes = 24 * 1024 * 1024;

WEB_API ErrorOr<Vector<UserStyleRecord>> parse_user_style_set(StringView encoded);

// One policy snapshot per page. Only document-independent selectors and selected text can be shared.
class WEB_API PreparedUserStyleSet : public RefCounted<PreparedUserStyleSet> {
public:
    static ErrorOr<NonnullRefPtr<PreparedUserStyleSet>> create(Vector<UserStyleRecord>);
    ~PreparedUserStyleSet();

    void apply_to_document(DOM::Document&, Function<void(Vector<AppliedUserStyle>)> on_success = {});
    void apply_to_page(Page&, Function<void(DOM::Document&, Vector<AppliedUserStyle>)> on_document_applied = {});

private:
    struct Impl;
    explicit PreparedUserStyleSet(NonnullOwnPtr<Impl>);
    NonnullOwnPtr<Impl> m_impl;
};

}
