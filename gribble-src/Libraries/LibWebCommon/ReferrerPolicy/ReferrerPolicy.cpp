/*
 * Copyright (c) 2023, Sam Atkins <atkinssj@serenityos.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/CharacterTypes.h>
#include <LibURL/ExtensionScheme.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Fetch/Infrastructure/URL.h>
#include <LibWebCommon/ReferrerPolicy/ReferrerPolicy.h>
#include <LibWebCommon/SecureContexts/AbstractOperations.h>
#include <LibWebCommon/RustFFI.h>

namespace Web::ReferrerPolicy {

static_assert(to_underlying(ReferrerPolicy::UnsafeURL) == to_underlying(FFI::ReferrerPolicy::UnsafeUrl));

static bool equals_ignoring_ascii_case(Utf16View string, StringView ascii_string)
{
    if (string.length_in_code_units() != ascii_string.length())
        return false;

    for (size_t i = 0; i < string.length_in_code_units(); ++i) {
        if (AK::to_ascii_lowercase(string.code_unit_at(i)) != AK::to_ascii_lowercase(ascii_string[i]))
            return false;
    }

    return true;
}

StringView to_string(ReferrerPolicy referrer_policy)
{
    switch (referrer_policy) {
    case ReferrerPolicy::EmptyString:
        return ""sv;
    case ReferrerPolicy::NoReferrer:
        return "no-referrer"sv;
    case ReferrerPolicy::NoReferrerWhenDowngrade:
        return "no-referrer-when-downgrade"sv;
    case ReferrerPolicy::SameOrigin:
        return "same-origin"sv;
    case ReferrerPolicy::Origin:
        return "origin"sv;
    case ReferrerPolicy::StrictOrigin:
        return "strict-origin"sv;
    case ReferrerPolicy::OriginWhenCrossOrigin:
        return "origin-when-cross-origin"sv;
    case ReferrerPolicy::StrictOriginWhenCrossOrigin:
        return "strict-origin-when-cross-origin"sv;
    case ReferrerPolicy::UnsafeURL:
        return "unsafe-url"sv;
    }
    VERIFY_NOT_REACHED();
}

Optional<ReferrerPolicy> from_string(StringView string)
{
    if (string.is_empty())
        return ReferrerPolicy::EmptyString;
    if (string.equals_ignoring_ascii_case("no-referrer"sv))
        return ReferrerPolicy::NoReferrer;
    if (string.equals_ignoring_ascii_case("no-referrer-when-downgrade"sv))
        return ReferrerPolicy::NoReferrerWhenDowngrade;
    if (string.equals_ignoring_ascii_case("same-origin"sv))
        return ReferrerPolicy::SameOrigin;
    if (string.equals_ignoring_ascii_case("origin"sv))
        return ReferrerPolicy::Origin;
    if (string.equals_ignoring_ascii_case("strict-origin"sv))
        return ReferrerPolicy::StrictOrigin;
    if (string.equals_ignoring_ascii_case("origin-when-cross-origin"sv))
        return ReferrerPolicy::OriginWhenCrossOrigin;
    if (string.equals_ignoring_ascii_case("strict-origin-when-cross-origin"sv))
        return ReferrerPolicy::StrictOriginWhenCrossOrigin;
    if (string.equals_ignoring_ascii_case("unsafe-url"sv))
        return ReferrerPolicy::UnsafeURL;
    return {};
}

Optional<ReferrerPolicy> from_string(Utf16String const& string)
{
    return from_string(string.utf16_view());
}

Optional<ReferrerPolicy> from_string(Utf16View string)
{
    if (string.is_empty())
        return ReferrerPolicy::EmptyString;
    if (equals_ignoring_ascii_case(string, "no-referrer"sv))
        return ReferrerPolicy::NoReferrer;
    if (equals_ignoring_ascii_case(string, "no-referrer-when-downgrade"sv))
        return ReferrerPolicy::NoReferrerWhenDowngrade;
    if (equals_ignoring_ascii_case(string, "same-origin"sv))
        return ReferrerPolicy::SameOrigin;
    if (equals_ignoring_ascii_case(string, "origin"sv))
        return ReferrerPolicy::Origin;
    if (equals_ignoring_ascii_case(string, "strict-origin"sv))
        return ReferrerPolicy::StrictOrigin;
    if (equals_ignoring_ascii_case(string, "origin-when-cross-origin"sv))
        return ReferrerPolicy::OriginWhenCrossOrigin;
    if (equals_ignoring_ascii_case(string, "strict-origin-when-cross-origin"sv))
        return ReferrerPolicy::StrictOriginWhenCrossOrigin;
    if (equals_ignoring_ascii_case(string, "unsafe-url"sv))
        return ReferrerPolicy::UnsafeURL;
    return {};
}

// https://w3c.github.io/webappsec-referrer-policy/#strip-url
Optional<URL::URL> strip_url_for_use_as_referrer(Optional<URL::URL> url, OriginOnly origin_only)
{
    // Extension URLs include a profile-specific ID which must never leave the browser.
    if (!url.has_value() || Fetch::Infrastructure::is_local_url(*url) || URL::is_extension_scheme(url->scheme()))
        return {};

    url->set_username(""sv);
    url->set_password(""sv);
    url->set_fragment({});

    if (origin_only == OriginOnly::Yes) {
        url->set_path(Array { ""sv });
        url->set_query({});
    }

    return url;
}

// https://w3c.github.io/webappsec-referrer-policy/#determine-requests-referrer
Optional<URL::URL> determine_requests_referrer(Optional<URL::URL> referrer_source, URL::URL const& request_url, ReferrerPolicy policy)
{
    if (!referrer_source.has_value())
        return {};

    auto referrer_url = strip_url_for_use_as_referrer(referrer_source);
    auto referrer_origin = strip_url_for_use_as_referrer(referrer_source, OriginOnly::Yes);
    if (referrer_url.has_value()) {
        auto serialized_referrer_url = referrer_url->serialize();
        if (serialized_referrer_url.bytes().size() > 4096)
            referrer_url = referrer_origin;
    }

    VERIFY(policy != ReferrerPolicy::EmptyString);
    switch (policy) {
    case ReferrerPolicy::NoReferrer:
        return {};
    case ReferrerPolicy::Origin:
        return referrer_origin;
    case ReferrerPolicy::UnsafeURL:
        return referrer_url;
    case ReferrerPolicy::StrictOrigin:
        if (referrer_url.has_value()
            && SecureContexts::is_url_potentially_trustworthy(*referrer_url) == SecureContexts::Trustworthiness::PotentiallyTrustworthy
            && SecureContexts::is_url_potentially_trustworthy(request_url) == SecureContexts::Trustworthiness::NotTrustworthy)
            return {};
        return referrer_origin;
    case ReferrerPolicy::StrictOriginWhenCrossOrigin:
        if (referrer_url.has_value() && referrer_url->origin().is_same_origin(request_url.origin()))
            return referrer_url;
        if (referrer_url.has_value()
            && SecureContexts::is_url_potentially_trustworthy(*referrer_url) == SecureContexts::Trustworthiness::PotentiallyTrustworthy
            && SecureContexts::is_url_potentially_trustworthy(request_url) == SecureContexts::Trustworthiness::NotTrustworthy)
            return {};
        return referrer_origin;
    case ReferrerPolicy::SameOrigin:
        if (referrer_url.has_value() && referrer_url->origin().is_same_origin(request_url.origin()))
            return referrer_url;
        return {};
    case ReferrerPolicy::OriginWhenCrossOrigin:
        if (referrer_url.has_value() && referrer_url->origin().is_same_origin(request_url.origin()))
            return referrer_url;
        return referrer_origin;
    case ReferrerPolicy::NoReferrerWhenDowngrade:
        if (referrer_url.has_value()
            && SecureContexts::is_url_potentially_trustworthy(*referrer_url) == SecureContexts::Trustworthiness::PotentiallyTrustworthy
            && SecureContexts::is_url_potentially_trustworthy(request_url) == SecureContexts::Trustworthiness::NotTrustworthy)
            return {};
        return referrer_url;
    case ReferrerPolicy::EmptyString:
        VERIFY_NOT_REACHED();
    }
    VERIFY_NOT_REACHED();
}

}
