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

static Error unsupported_identity_profile()
{
    return Error::from_string_literal("Identity profile contains unsupported Client Hints or compatibility-mode fields");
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
    return {};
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
    if (profile.client_hints.has_value() || profile.compatibility_mode.has_value())
        return unsupported_identity_profile();

    switch (profile.mode) {
    case IdentityProfileMode::Native:
        if (profile.navigator.has_value()
            && (profile.navigator->app_version.has_value() || profile.navigator->platform.has_value() || profile.navigator->vendor.has_value() || profile.navigator->product.has_value() || profile.navigator->oscpu.has_value()))
            return Error::from_string_literal("Native identity profile cannot carry navigator scalar overrides");
        snapshot.mode = Web::Identity::DocumentIdentityMode::Native;
        return {};
    case IdentityProfileMode::Empty:
        snapshot.mode = Web::Identity::DocumentIdentityMode::Resolved;
        snapshot.user_agent = ""_string;
        set_empty_navigator(snapshot);
        return {};
    case IdentityProfileMode::Replace: {
        if (!profile.user_agent.has_value())
            return Error::from_string_literal("Replace identity profile has no user-agent value");
        auto expanded = TRY(expand_profile_user_agent(profile.user_agent->bytes_as_string_view(), input.native_user_agent, input.native_navigator));
        snapshot.mode = Web::Identity::DocumentIdentityMode::Resolved;
        snapshot.user_agent = expanded.mode == NativeTemplateMode::Empty ? ""_string : move(expanded.user_agent);
        if (expanded.mode == NativeTemplateMode::Empty)
            set_empty_navigator(snapshot);
        else if (profile.navigator.has_value())
            TRY(append_overrides(snapshot, *profile.navigator));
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
        if (native_size > Web::Identity::DocumentIdentityCodec::maximum_user_agent_bytes
            || suffix_size > Web::Identity::DocumentIdentityCodec::maximum_user_agent_bytes - native_size)
            return Error::from_string_literal("Appended identity user-agent exceeds 4096 bytes");
        TRY(builder.try_append(input.native_user_agent->bytes_as_string_view()));
        TRY(builder.try_append(suffix.bytes_as_string_view()));
        snapshot.mode = Web::Identity::DocumentIdentityMode::Resolved;
        snapshot.user_agent = TRY(builder.to_string());
        if (profile.navigator.has_value())
            TRY(append_overrides(snapshot, *profile.navigator));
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
