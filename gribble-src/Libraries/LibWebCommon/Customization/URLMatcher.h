/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Noncopyable.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Export.h>

namespace Web::Customization {

struct WEBCOMMON_API URLMatcherPatterns {
    Vector<String> matches {};
    Vector<String> includes {};
    Vector<String> excludes {};
    Vector<String> exclude_matches {};
    bool noframes { false };
};

struct WEBCOMMON_API URLMatcherFrameContext {
    bool is_subframe { false };
    bool allow_inherited_about_match { false };
    Optional<URL::URL> trusted_initiator_url {};
};

class WEBCOMMON_API URLMatcher {
    AK_MAKE_NONCOPYABLE(URLMatcher);

public:
    static ErrorOr<URLMatcher, String> create(URLMatcherPatterns);

    URLMatcher(URLMatcher&&);
    ~URLMatcher();

    ErrorOr<bool> matches(URL::URL const&, URLMatcherFrameContext = {}) const;

private:
    struct Impl;
    explicit URLMatcher(OwnPtr<Impl>);

    OwnPtr<Impl> m_impl;
};

}
