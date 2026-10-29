/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/HashTable.h>
#include <LibWebView/ContentBlocking/ScriptletAdmission.h>

namespace WebView::ContentBlocking {

static Error invalid_scriptlet_catalog()
{
    return Error::from_string_literal("Invalid browser-approved scriptlet catalog");
}

static bool safe_resource_name(StringView name)
{
    if (name.is_empty() || name.bytes().size() > ScriptletAdmission::maximum_name_bytes)
        return false;
    for (auto byte : name.bytes()) {
        if (!(is_ascii_alphanumeric(byte) || byte == '.' || byte == '_' || byte == '-'))
            return false;
    }
    return true;
}

static u8 permissions_for_authority(ScriptletSubscriptionAuthority authority)
{
    switch (authority) {
    case ScriptletSubscriptionAuthority::Untrusted:
        return 0;
    case ScriptletSubscriptionAuthority::VerifiedUBlockOrigin:
        return 0x01;
    case ScriptletSubscriptionAuthority::VerifiedBrave:
        return 0x03;
    }
    return 0;
}

ErrorOr<ScriptletAdmission> ScriptletAdmission::create(ReadonlySpan<ApprovedScriptletResource> resources)
{
    if (resources.size() > maximum_resources)
        return invalid_scriptlet_catalog();

    ScriptletAdmission admission;
    admission.m_resources.ensure_capacity(resources.size());
    size_t index = 0;
    for (auto const& resource : resources) {
        if (!safe_resource_name(resource.name.bytes_as_string_view())
            || resource.aliases.size() > maximum_aliases_per_resource
            || (resource.required_permissions & ~0x03)
            || resource.minimum_arguments > resource.maximum_arguments
            || resource.maximum_arguments > maximum_arguments
            || resource.maximum_argument_bytes > maximum_argument_bytes)
            return invalid_scriptlet_catalog();

        auto register_name = [&](String const& name) -> ErrorOr<void> {
            if (!safe_resource_name(name.bytes_as_string_view()) || admission.m_name_to_resource.contains(name))
                return invalid_scriptlet_catalog();
            TRY(admission.m_name_to_resource.try_set(name, index));
            return {};
        };
        TRY(register_name(resource.name));
        for (auto const& alias : resource.aliases)
            TRY(register_name(alias));
        admission.m_resources.append(resource);
        ++index;
    }
    return admission;
}

ScriptletAdmissionDecision ScriptletAdmission::admit(StringView name, ReadonlySpan<String> arguments, ScriptletSubscriptionAuthority authority, u8 browser_granted_subscription_permissions, bool exception_matched) const
{
    if (exception_matched)
        return { .outcome = ScriptletAdmissionOutcome::SuppressedByException, .invocation = {}, .diagnostic = "Scriptlet was suppressed by a matching exception"_string };

    if (!safe_resource_name(name))
        return { .outcome = ScriptletAdmissionOutcome::UnapprovedResource, .invocation = {}, .diagnostic = "Scriptlet resource name is not in the approved name grammar"_string };
    auto index = m_name_to_resource.get(name);
    if (!index.has_value())
        return { .outcome = ScriptletAdmissionOutcome::UnapprovedResource, .invocation = {}, .diagnostic = "Scriptlet resource is not browser-approved"_string };

    auto const& resource = m_resources[*index];
    if (authority != ScriptletSubscriptionAuthority::Untrusted
        && authority != ScriptletSubscriptionAuthority::VerifiedUBlockOrigin
        && authority != ScriptletSubscriptionAuthority::VerifiedBrave)
        return { .outcome = ScriptletAdmissionOutcome::InvalidTrustMetadata, .invocation = {}, .diagnostic = "Unknown browser subscription authority"_string };
    auto authority_permissions = permissions_for_authority(authority);
    if ((browser_granted_subscription_permissions & ~authority_permissions) != 0)
        return { .outcome = ScriptletAdmissionOutcome::InvalidTrustMetadata, .invocation = {}, .diagnostic = "Subscription permission metadata exceeds browser-approved authority"_string };
    if ((resource.required_permissions & browser_granted_subscription_permissions) != resource.required_permissions)
        return { .outcome = ScriptletAdmissionOutcome::InsufficientTrust, .invocation = {}, .diagnostic = "Subscription authority does not grant this scriptlet's required permission"_string };
    if (arguments.size() < resource.minimum_arguments || arguments.size() > resource.maximum_arguments)
        return { .outcome = ScriptletAdmissionOutcome::InvalidArguments, .invocation = {}, .diagnostic = "Scriptlet argument count is outside the approved bounds"_string };

    size_t total_argument_bytes = 0;
    for (auto const& argument : arguments) {
        auto size = argument.bytes().size();
        if (size > resource.maximum_argument_bytes || size > maximum_total_argument_bytes - total_argument_bytes)
            return { .outcome = ScriptletAdmissionOutcome::InvalidArguments, .invocation = {}, .diagnostic = "Scriptlet arguments exceed the approved byte bounds"_string };
        total_argument_bytes += size;
        for (auto byte : argument.bytes()) {
            if (byte < 0x20 || byte == 0x7f)
                return { .outcome = ScriptletAdmissionOutcome::InvalidArguments, .invocation = {}, .diagnostic = "Scriptlet arguments contain a control byte"_string };
        }
    }

    ScriptletInvocation invocation {
        .canonical_resource_name = resource.name,
        .arguments = {},
    };
    invocation.arguments.ensure_capacity(arguments.size());
    for (auto const& argument : arguments)
        invocation.arguments.append(argument);
    return { .outcome = ScriptletAdmissionOutcome::Admitted, .invocation = move(invocation), .diagnostic = {} };
}

}
