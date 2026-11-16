/*
 * Copyright (c) 2022, Andrew Kaster <akaster@serenityos.org>
 * Copyright (c) 2024, Jamie Mansfield <jmansfield@cadixdev.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/StringBuilder.h>
#include <AK/Utf16StringBuilder.h>
#include <LibWeb/Fetch/Infrastructure/HTTP.h>
#include <LibWeb/HTML/NavigatorID.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/Identity/RuntimeIdentity.h>
#include <LibWeb/Loader/LoaderConfig.h>
#include <LibWebCommon/Loader/UserAgent.h>

namespace Web::HTML {

using Identity::NavigatorScalarProperty;

// AD-HOC: The navigator reports the identity of its relevant settings object, which the user's identity policy chose
//         for the document or worker, so that it agrees with the `User-Agent` header of every request it makes.
static RefPtr<Identity::SharedDocumentIdentity const> navigator_identity(NavigatorIDMixin const& navigator)
{
    return Identity::identity_for_environment(navigator.navigator_id_settings_object());
}

static String user_agent_for_navigator(NavigatorIDMixin const& navigator, Identity::SharedDocumentIdentity const* identity)
{
    if (identity && identity->identity.user_agent.has_value())
        return *identity->identity.user_agent;
    return Fetch::Infrastructure::environment_default_user_agent_value(current_loader_config()->config, navigator.navigator_id_settings_object());
}

static Optional<Utf16String> identity_override(Identity::SharedDocumentIdentity const* identity, NavigatorScalarProperty property)
{
    if (!identity)
        return {};
    // The generated binding omits deleted members from the intended realm's prototype. Keep the getter's
    // defensive empty fallback for borrowed getter calls from another realm.
    if (identity->identity.deletes_navigator_property(property))
        return Utf16String {};
    if (auto value = identity->identity.navigator_override(property); value.has_value())
        return Utf16String::from_utf8(*value);
    return {};
}

// https://html.spec.whatwg.org/multipage/system-state.html#dom-navigator-appversion
Utf16String NavigatorIDMixin::app_version() const
{
    auto identity = navigator_identity(*this);
    if (auto value = identity_override(identity.ptr(), NavigatorScalarProperty::AppVersion); value.has_value())
        return value.release_value();

    // 1. Let userAgent be this's relevant settings object's environment default `User-Agent` value.
    auto user_agent = user_agent_for_navigator(*this, identity.ptr());

    // 2. If userAgent does not start with `Mozilla/5.0 (`, then return the empty string.
    if (!user_agent.starts_with_bytes("Mozilla/5.0 ("sv))
        return {};

    // 3. Let trail be the substring of userAgent, isomorphic decoded, that follows the "Mozilla/" prefix.
    auto trail = MUST(user_agent.substring_from_byte_offset("Mozilla/"sv.length()));

    // 4. -> If the navigator compatibility mode is Chrome or WebKit
    auto navigator_compatibility_mode = Identity::navigator_compatibility_mode(identity.ptr());

    if (navigator_compatibility_mode == NavigatorCompatibilityMode::Chrome || navigator_compatibility_mode == NavigatorCompatibilityMode::WebKit) {
        // Return trail.
        return Utf16String::from_ascii_without_validation(trail.bytes());
    }
    //    -> If the navigator compatibility mode is Gecko
    if (navigator_compatibility_mode == NavigatorCompatibilityMode::Gecko) {
        // If trail starts with "5.0 (Windows", then return "5.0 (Windows)".
        if (trail.starts_with_bytes("5.0 (Windows"sv))
            return "5.0 (Windows)"_utf16;

        // Otherwise, return the prefix of trail up to but not including the first U+003B (;), concatenated with the
        // character U+0029 RIGHT PARENTHESIS. For example, "5.0 (Macintosh)", "5.0 (Android 10)", or "5.0 (X11)".
        if (auto index = trail.find_byte_offset(';'); index.has_value()) {
            Utf16StringBuilder output;
            output.append_ascii(MUST(trail.substring_from_byte_offset(0, *index)));
            output.append_ascii(')');
            return output.to_string();
        }
        return Utf16String::from_ascii_without_validation(trail.bytes());
    }

    VERIFY_NOT_REACHED();
}

// https://html.spec.whatwg.org/multipage/system-state.html#dom-navigator-platform
Utf16String NavigatorIDMixin::platform() const
{
    // Must return a string representing the platform on which the browser is executing (e.g. "MacIntel", "Win32",
    // "Linux x86_64", "Linux armv81") or, for privacy and compatibility, a string that is commonly returned on another
    // platform.

    // NB: A spoofed identity carries the platform its User-Agent string names.
    if (auto value = identity_override(navigator_identity(*this).ptr(), NavigatorScalarProperty::Platform); value.has_value())
        return value.release_value();
    return Utf16String::from_ascii_without_validation(default_platform.bytes());

}

// https://html.spec.whatwg.org/multipage/system-state.html#dom-navigator-oscpu
Utf16String NavigatorIDMixin::oscpu() const
{
    // The oscpu attribute's getter must return either the empty string or a string representing the platform on which
    // the browser is executing, e.g. "Windows NT 10.0; Win64; x64", "Linux x86_64".
    // The platform tokens of the User-Agent string say what it claims to run on: the parenthesized list without the
    // "Macintosh" and "X11" markers and without the "rv:" version, so "Intel Mac OS X 10.15" or "Linux x86_64".
    auto identity = navigator_identity(*this);
    if (auto value = identity_override(identity.ptr(), NavigatorScalarProperty::Oscpu); value.has_value())
        return value.release_value();
    auto user_agent = user_agent_for_navigator(*this, identity.ptr());
    auto open = user_agent.find_byte_offset('(');
    auto close = user_agent.find_byte_offset(')');
    if (!open.has_value() || !close.has_value() || *close <= *open)
        return {};

    auto tokens = user_agent.bytes_as_string_view().substring_view(*open + 1, *close - *open - 1).split_view(';');
    StringBuilder builder;
    for (auto token : tokens) {
        token = token.trim_whitespace();
        if (token.is_empty() || token.is_one_of("Macintosh"sv, "X11"sv) || token.starts_with("rv:"sv))
            continue;
        if (!builder.is_empty())
            builder.append("; "sv);
        builder.append(token);
    }
    return Utf16String::from_utf8(builder.string_view());
}

// https://html.spec.whatwg.org/multipage/system-state.html#dom-navigator-productsub
Utf16FlyString NavigatorIDMixin::product_sub() const
{
    auto identity = navigator_identity(*this);
    if (auto value = identity_override(identity.ptr(), NavigatorScalarProperty::ProductSub); value.has_value())
        return Utf16FlyString::from_utf16(value->utf16_view());
    auto navigator_compatibility_mode = Identity::navigator_compatibility_mode(identity.ptr());


    // Must return the appropriate string from the following list:

    // If the navigator compatibility mode is Chrome or WebKit
    if (navigator_compatibility_mode == NavigatorCompatibilityMode::Chrome || navigator_compatibility_mode == NavigatorCompatibilityMode::WebKit) {
        // The string "20030107".
        return "20030107"_utf16_fly_string;
    }

    // If the navigator compatibility mode is Gecko
    if (navigator_compatibility_mode == NavigatorCompatibilityMode::Gecko) {
        // The string "20100101".
        return "20100101"_utf16_fly_string;
    }

    VERIFY_NOT_REACHED();
}

// https://html.spec.whatwg.org/multipage/system-state.html#dom-navigator-useragent
Utf16String NavigatorIDMixin::user_agent() const
{
    auto identity = navigator_identity(*this);
    if (auto value = identity_override(identity.ptr(), NavigatorScalarProperty::UserAgent); value.has_value())
        return value.release_value();
    // The HTTP User-Agent remains the default when no JS-only navigator.userAgent override is set.
    auto user_agent = user_agent_for_navigator(*this, identity.ptr());
    return Utf16String::from_ascii_without_validation(user_agent.bytes());
}

// https://html.spec.whatwg.org/multipage/system-state.html#dom-navigator-vendor
Utf16FlyString NavigatorIDMixin::vendor() const
{
    auto identity = navigator_identity(*this);
    if (auto value = identity_override(identity.ptr(), NavigatorScalarProperty::Vendor); value.has_value())
        return Utf16FlyString::from_utf16(value->utf16_view());
    auto navigator_compatibility_mode = Identity::navigator_compatibility_mode(identity.ptr());


    // Must return the appropriate string from the following list:

    // If the navigator compatibility mode is Chrome
    if (navigator_compatibility_mode == NavigatorCompatibilityMode::Chrome) {
        // The string "Google Inc.".
        return "Google Inc."_utf16_fly_string;
    }

    // If the navigator compatibility mode is Gecko
    if (navigator_compatibility_mode == NavigatorCompatibilityMode::Gecko) {
        // The empty string.
        return ""_utf16_fly_string;
    }

    // If the navigator compatibility mode is WebKit
    if (navigator_compatibility_mode == NavigatorCompatibilityMode::WebKit) {
        // The string "Apple Computer, Inc.".
        return "Apple Computer, Inc."_utf16_fly_string;
    }

    VERIFY_NOT_REACHED();
}

// https://html.spec.whatwg.org/multipage/system-state.html#dom-navigator-product
Utf16FlyString NavigatorIDMixin::product() const
{
    if (auto value = identity_override(navigator_identity(*this).ptr(), NavigatorScalarProperty::Product); value.has_value())
        return Utf16FlyString::from_utf16(value->utf16_view());
    return "Gecko"_utf16_fly_string;
}

Utf16FlyString NavigatorIDMixin::build_id() const
{
    // The build date every Gecko release reports since its build identifier was frozen.
    if (auto value = identity_override(navigator_identity(*this).ptr(), NavigatorScalarProperty::BuildID); value.has_value())
        return Utf16FlyString::from_utf16(value->utf16_view());
    return "20181001000000"_utf16_fly_string;
}

}
