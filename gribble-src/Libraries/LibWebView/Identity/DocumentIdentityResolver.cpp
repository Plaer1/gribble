/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <LibWebView/Identity/DocumentIdentityResolver.h>
#include <LibWebView/Identity/NativeTemplate.h>

namespace WebView::Identity {

Optional<Web::NavigatorCompatibilityMode> navigator_compatibility_mode_for_user_agent(StringView user_agent)
{
    // The engine a User-Agent string claims decides the navigator flavour a site sees beside it, so that a spoofed
    // Firefox string never comes with Chrome's navigator.vendor.
    if (user_agent.contains("Firefox/"sv) || user_agent.contains("FxiOS/"sv) || (user_agent.contains("Gecko/"sv) && user_agent.contains("rv:"sv)))
        return Web::NavigatorCompatibilityMode::Gecko;
    if (user_agent.contains("Chrome/"sv) || user_agent.contains("Chromium/"sv) || user_agent.contains("CriOS/"sv) || user_agent.contains("Edg/"sv))
        return Web::NavigatorCompatibilityMode::Chrome;
    if (user_agent.contains("AppleWebKit/"sv) && (user_agent.contains("Safari/"sv) || user_agent.contains("Mobile/"sv)))
        return Web::NavigatorCompatibilityMode::WebKit;
    return {};
}

Optional<StringView> navigator_platform_for_user_agent(StringView user_agent)
{
    // The values major browsers report for navigator.platform on the platform the User-Agent string names.
    if (user_agent.contains("iPhone"sv))
        return "iPhone"sv;
    if (user_agent.contains("iPad"sv))
        return "iPad"sv;
    if (user_agent.contains("Android"sv))
        return user_agent.contains("x86_64"sv) ? "Linux x86_64"sv : "Linux armv81"sv;
    if (user_agent.contains("Windows"sv))
        return "Win32"sv;
    if (user_agent.contains("Macintosh"sv) || user_agent.contains("Mac OS X"sv))
        return "MacIntel"sv;
    if (user_agent.contains("CrOS"sv))
        return "Linux x86_64"sv;
    if (user_agent.contains("Linux"sv)) {
        if (user_agent.contains("aarch64"sv))
            return "Linux aarch64"sv;
        if (user_agent.contains("i686"sv))
            return "Linux i686"sv;
        return "Linux x86_64"sv;
    }
    if (user_agent.contains("FreeBSD"sv))
        return "FreeBSD amd64"sv;
    return {};
}

static bool has_navigator_override(Web::Identity::DocumentIdentity const& snapshot, Web::Identity::NavigatorScalarProperty property)
{
    for (auto const& override : snapshot.navigator_overrides) {
        if (override.property == property)
            return true;
    }
    return false;
}

static Vector<Web::Identity::ClientHintBrand> client_hint_brands(Optional<Vector<IdentityProfileBrand>> const& brands)
{
    Vector<Web::Identity::ClientHintBrand> result;
    if (!brands.has_value())
        return result;
    for (auto const& brand : *brands)
        result.append({ brand.name, brand.version });
    return result;
}

// Completes a resolved snapshot with the navigator flavour, platform and client hints its User-Agent string implies,
// leaving every value the profile states explicitly as it is.
static void complete_resolved_identity(Web::Identity::DocumentIdentity& snapshot, IdentityProfile const& profile)
{
    VERIFY(snapshot.mode == Web::Identity::DocumentIdentityMode::Resolved && snapshot.user_agent.has_value());
    auto user_agent = snapshot.user_agent->bytes_as_string_view();

    snapshot.compatibility_mode = profile.compatibility_mode.has_value() ? profile.compatibility_mode : navigator_compatibility_mode_for_user_agent(user_agent);

    if (!has_navigator_override(snapshot, Web::Identity::NavigatorScalarProperty::Platform)) {
        if (auto platform = navigator_platform_for_user_agent(user_agent); platform.has_value())
            snapshot.navigator_overrides.append({ Web::Identity::NavigatorScalarProperty::Platform, Web::Identity::NavigatorScalarAction::Set, MUST(String::from_utf8(*platform)) });
    }

    if (profile.client_hints.has_value()) {
        auto const& hints = *profile.client_hints;
        auto brands = client_hint_brands(hints.brands);
        // A profile that lists no brands describes a browser that sends no client hints at all.
        if (brands.is_empty()) {
            snapshot.client_hints.mode = Web::Identity::ClientHintsMode::Omit;
            return;
        }
        snapshot.client_hints = {
            .mode = Web::Identity::ClientHintsMode::Explicit,
            .brands = move(brands),
            .mobile = hints.mobile.value_or(user_agent.contains("Mobile"sv)),
            .platform = hints.platform.value_or({}),
            .full_version_list = client_hint_brands(hints.full_version_list),
            .platform_version = hints.platform_version.value_or({}),
            .architecture = hints.architecture.value_or({}),
            .bitness = hints.bitness.value_or({}),
            .model = hints.model.value_or({}),
            .wow64 = hints.wow64.value_or(false),
            .form_factors = hints.form_factors,
        };
        return;
    }

    // Only Chromium-based browsers send User-Agent Client Hints; an identity claiming any other engine has none.
    snapshot.client_hints.mode = snapshot.compatibility_mode == Web::NavigatorCompatibilityMode::Chrome && user_agent.contains("Chrome/"sv)
        ? Web::Identity::ClientHintsMode::Derive
        : Web::Identity::ClientHintsMode::Omit;
}

static ErrorOr<void> append_overrides(Web::Identity::DocumentIdentity& snapshot, IdentityNavigatorProperties const& navigator)
{
    auto append = [&](Web::Identity::NavigatorScalarProperty property, Optional<String> const& value) {
        if (value.has_value())
            snapshot.navigator_overrides.append({ property, Web::Identity::NavigatorScalarAction::Set, *value });
    };
    append(Web::Identity::NavigatorScalarProperty::AppVersion, navigator.app_version);
    append(Web::Identity::NavigatorScalarProperty::Platform, navigator.platform);
    append(Web::Identity::NavigatorScalarProperty::Vendor, navigator.vendor);
    append(Web::Identity::NavigatorScalarProperty::Product, navigator.product);
    append(Web::Identity::NavigatorScalarProperty::Oscpu, navigator.oscpu);
    append(Web::Identity::NavigatorScalarProperty::ProductSub, navigator.product_sub);
    append(Web::Identity::NavigatorScalarProperty::BuildID, navigator.build_id);
    append(Web::Identity::NavigatorScalarProperty::UserAgent, navigator.user_agent);
    auto common_property = [](IdentityNavigatorProperty property) {
        switch (property) {
        case IdentityNavigatorProperty::AppVersion: return Web::Identity::NavigatorScalarProperty::AppVersion;
        case IdentityNavigatorProperty::Platform: return Web::Identity::NavigatorScalarProperty::Platform;
        case IdentityNavigatorProperty::Vendor: return Web::Identity::NavigatorScalarProperty::Vendor;
        case IdentityNavigatorProperty::Product: return Web::Identity::NavigatorScalarProperty::Product;
        case IdentityNavigatorProperty::Oscpu: return Web::Identity::NavigatorScalarProperty::Oscpu;
        case IdentityNavigatorProperty::ProductSub: return Web::Identity::NavigatorScalarProperty::ProductSub;
        case IdentityNavigatorProperty::BuildID: return Web::Identity::NavigatorScalarProperty::BuildID;
        case IdentityNavigatorProperty::UserAgent: return Web::Identity::NavigatorScalarProperty::UserAgent;
        }
        VERIFY_NOT_REACHED();
    };
    for (auto property : navigator.deleted_properties)
        snapshot.navigator_overrides.append({ common_property(property), Web::Identity::NavigatorScalarAction::Delete, {} });
    snapshot.navigator_custom_properties = navigator.custom_properties;
    return {};
}

static bool has_navigator_overrides(IdentityNavigatorProperties const& navigator)
{
    return navigator.app_version.has_value() || navigator.platform.has_value() || navigator.vendor.has_value()
        || navigator.product.has_value() || navigator.oscpu.has_value() || navigator.product_sub.has_value()
        || navigator.build_id.has_value() || navigator.user_agent.has_value() || !navigator.deleted_properties.is_empty() || !navigator.custom_properties.is_empty();
}

static void set_empty_navigator(Web::Identity::DocumentIdentity& snapshot)
{
    snapshot.navigator_overrides.append({ Web::Identity::NavigatorScalarProperty::AppVersion, Web::Identity::NavigatorScalarAction::Set, ""_string });
    snapshot.navigator_overrides.append({ Web::Identity::NavigatorScalarProperty::Platform, Web::Identity::NavigatorScalarAction::Set, ""_string });
    snapshot.navigator_overrides.append({ Web::Identity::NavigatorScalarProperty::Vendor, Web::Identity::NavigatorScalarAction::Set, ""_string });
    snapshot.navigator_overrides.append({ Web::Identity::NavigatorScalarProperty::Product, Web::Identity::NavigatorScalarAction::Set, ""_string });
    snapshot.navigator_overrides.append({ Web::Identity::NavigatorScalarProperty::Oscpu, Web::Identity::NavigatorScalarAction::Set, ""_string });
}

static ErrorOr<NativeTemplateResult> expand_profile_user_agent(StringView value, Optional<String> const& native_user_agent, IdentityNavigatorProperties const& native_navigator)
{
    NativeTemplateProperties properties {
        .user_agent = native_user_agent,
        .navigator = native_navigator,
    };
    auto result = TRY(NativeTemplate::expand(value, properties));
    if (result.mode == NativeTemplateMode::Expanded && result.user_agent.bytes().size() > Web::Identity::DocumentIdentityCodec::maximum_user_agent_bytes)
        return Error::from_string_literal("Resolved identity user-agent exceeds 4096 bytes");
    return result;
}

static ErrorOr<void> apply_profile(Web::Identity::DocumentIdentity& snapshot, IdentityProfile const& profile, DocumentIdentityResolverInput const& input)
{
    switch (profile.mode) {
    case IdentityProfileMode::Native:
        if (profile.navigator.has_value() && has_navigator_overrides(*profile.navigator))
            return Error::from_string_literal("Native identity profile cannot carry navigator scalar overrides");
        snapshot.mode = Web::Identity::DocumentIdentityMode::Native;
        return {};
    case IdentityProfileMode::Empty:
        if (profile.navigator.has_value() && has_navigator_overrides(*profile.navigator))
            return Error::from_string_literal("Empty identity profile cannot carry navigator scalar overrides");
        snapshot.mode = Web::Identity::DocumentIdentityMode::Resolved;
        snapshot.user_agent = ""_string;
        set_empty_navigator(snapshot);
        snapshot.client_hints.mode = Web::Identity::ClientHintsMode::Omit;
        return {};
    case IdentityProfileMode::Replace: {
        if (!profile.user_agent.has_value())
            return Error::from_string_literal("Replace identity profile has no user-agent value");
        auto expanded = TRY(expand_profile_user_agent(profile.user_agent->bytes_as_string_view(), input.native_user_agent, input.native_navigator));
        snapshot.mode = Web::Identity::DocumentIdentityMode::Resolved;
        snapshot.user_agent = expanded.mode == NativeTemplateMode::Empty ? ""_string : move(expanded.user_agent);
        if (expanded.mode == NativeTemplateMode::Empty) {
            if (profile.navigator.has_value() && has_navigator_overrides(*profile.navigator))
                return Error::from_string_literal("The empty user-agent template cannot be combined with navigator overrides");
            set_empty_navigator(snapshot);
            snapshot.client_hints.mode = Web::Identity::ClientHintsMode::Omit;
            return {};
        }
        if (profile.navigator.has_value())
            TRY(append_overrides(snapshot, *profile.navigator));
        complete_resolved_identity(snapshot, profile);
        return {};
    }
    case IdentityProfileMode::Append: {
        if (!profile.user_agent.has_value() || !input.native_user_agent.has_value())
            return Error::from_string_literal("Append identity requires both a profile suffix and native user-agent");
        auto expanded = TRY(expand_profile_user_agent(profile.user_agent->bytes_as_string_view(), input.native_user_agent, input.native_navigator));
        auto suffix = move(expanded.user_agent);
        StringBuilder builder;
        auto native_size = input.native_user_agent->bytes().size();
        auto suffix_size = suffix.bytes().size();
        auto append_space = profile.append_with_space && native_size != 0 && suffix_size != 0;
        if (native_size > Web::Identity::DocumentIdentityCodec::maximum_user_agent_bytes)
            return Error::from_string_literal("Appended identity user-agent exceeds 4096 bytes");
        auto remaining_size = Web::Identity::DocumentIdentityCodec::maximum_user_agent_bytes - native_size;
        if ((append_space && remaining_size == 0) || suffix_size > remaining_size - (append_space ? 1 : 0))
            return Error::from_string_literal("Appended identity user-agent exceeds 4096 bytes");
        TRY(builder.try_append(input.native_user_agent->bytes_as_string_view()));
        if (append_space)
            TRY(builder.try_append(' '));
        TRY(builder.try_append(suffix.bytes_as_string_view()));
        snapshot.mode = Web::Identity::DocumentIdentityMode::Resolved;
        snapshot.user_agent = TRY(builder.to_string());
        if (profile.navigator.has_value())
            TRY(append_overrides(snapshot, *profile.navigator));
        complete_resolved_identity(snapshot, profile);
        return {};
    }
    }
    return Error::from_string_literal("Unknown identity profile mode");
}

ErrorOr<ResolvedDocumentIdentity> DocumentIdentityResolver::resolve(IdentityPolicy const& policy, DocumentIdentityResolverInput const& input)
{
    auto resolution = policy.resolve(input.url, input.window_id, input.tab_id);
    ResolvedDocumentIdentity result {
        .snapshot = {
            .policy_revision = resolution.revision,
            .mode = Web::Identity::DocumentIdentityMode::Native,
            .user_agent = {},
            .navigator_overrides = {},
            .compatibility_mode = {},
            .client_hints = {},
        },
        .provenance = resolution.provenance,
        .matched_rule_id = resolution.matched_rule_id,
        .diagnostic = resolution.diagnostic,
        .unresolved_site_compatibility_mode = input.site_compatibility_mode,
    };

    if (resolution.diagnostic.has_value())
        result.snapshot.mode = Web::Identity::DocumentIdentityMode::Fallback;
    else
        TRY(apply_profile(result.snapshot, resolution.profile, input));

    if (input.site_compatibility_mode.has_value() && result.snapshot.mode == Web::Identity::DocumentIdentityMode::Resolved) {
        auto message = "Existing site compatibility mode is carried separately and was not merged with the resolved identity"_string;
        result.diagnostic = move(message);
    }
    TRY(Web::Identity::DocumentIdentityCodec::validate(result.snapshot));
    return result;
}

}
