/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Vector.h>
#include <LibTest/TestCase.h>
#include <LibWebView/ContentBlocking/ScriptletAdmission.h>

using namespace WebView::ContentBlocking;

static ApprovedScriptletResource ordinary_resource()
{
    return {
        .name = "example-empty"_string,
        .aliases = { "empty-example"_string },
        .required_permissions = 0,
        .minimum_arguments = 1,
        .maximum_arguments = 2,
        .maximum_argument_bytes = 64,
    };
}

TEST_CASE(scriptlet_admission_requires_a_browser_approved_name_and_preserves_exception)
{
    Vector<ApprovedScriptletResource> catalog;
    catalog.append(ordinary_resource());
    auto admission = MUST(ScriptletAdmission::create(catalog));
    String args[] { "arg"_string };

    auto alias = admission.admit("empty-example"sv, args, ScriptletSubscriptionAuthority::Untrusted);
    EXPECT_EQ(alias.outcome, ScriptletAdmissionOutcome::Admitted);
    EXPECT(alias.invocation.has_value());
    EXPECT_EQ(alias.invocation->canonical_resource_name, "example-empty"sv);

    auto unknown = admission.admit("alert(1)"sv, args, ScriptletSubscriptionAuthority::Untrusted);
    EXPECT_EQ(unknown.outcome, ScriptletAdmissionOutcome::UnapprovedResource);
    EXPECT(!unknown.invocation.has_value());

    auto excepted = admission.admit("empty-example"sv, args, ScriptletSubscriptionAuthority::Untrusted, 0, true);
    EXPECT_EQ(excepted.outcome, ScriptletAdmissionOutcome::SuppressedByException);
    EXPECT(!excepted.invocation.has_value());
}

TEST_CASE(scriptlet_admission_enforces_resource_permissions_against_browser_trust)
{
    Vector<ApprovedScriptletResource> catalog;
    auto ublock_trusted = ordinary_resource();
    ublock_trusted.name = "trusted-ubo"_string;
    ublock_trusted.aliases.clear();
    ublock_trusted.required_permissions = 0x01;
    catalog.append(move(ublock_trusted));
    auto brave_only = ordinary_resource();
    brave_only.name = "brave-only"_string;
    brave_only.aliases.clear();
    brave_only.required_permissions = 0x02;
    catalog.append(move(brave_only));
    auto admission = MUST(ScriptletAdmission::create(catalog));
    String args[] { "value"_string };

    EXPECT_EQ(admission.admit("trusted-ubo"sv, args, ScriptletSubscriptionAuthority::Untrusted, 0).outcome, ScriptletAdmissionOutcome::InsufficientTrust);
    EXPECT_EQ(admission.admit("trusted-ubo"sv, args, ScriptletSubscriptionAuthority::VerifiedUBlockOrigin, 0).outcome, ScriptletAdmissionOutcome::InsufficientTrust);
    EXPECT_EQ(admission.admit("trusted-ubo"sv, args, ScriptletSubscriptionAuthority::VerifiedUBlockOrigin, 0x01).outcome, ScriptletAdmissionOutcome::Admitted);
    EXPECT_EQ(admission.admit("brave-only"sv, args, ScriptletSubscriptionAuthority::VerifiedUBlockOrigin, 0x01).outcome, ScriptletAdmissionOutcome::InsufficientTrust);
    EXPECT_EQ(admission.admit("brave-only"sv, args, ScriptletSubscriptionAuthority::VerifiedBrave, 0x02).outcome, ScriptletAdmissionOutcome::Admitted);
    EXPECT_EQ(admission.admit("brave-only"sv, args, ScriptletSubscriptionAuthority::Untrusted, 0x02).outcome, ScriptletAdmissionOutcome::InvalidTrustMetadata);
}

TEST_CASE(scriptlet_admission_keeps_arguments_as_data_and_enforces_budgets)
{
    Vector<ApprovedScriptletResource> catalog;
    catalog.append(ordinary_resource());
    auto admission = MUST(ScriptletAdmission::create(catalog));
    String hostile_looking_data[] { "');globalThis.pwned=true;//"_string };
    auto decision = admission.admit("example-empty"sv, hostile_looking_data, ScriptletSubscriptionAuthority::Untrusted);
    EXPECT_EQ(decision.outcome, ScriptletAdmissionOutcome::Admitted);
    EXPECT_EQ(decision.invocation->arguments[0], hostile_looking_data[0]);

    String too_many[] { "a"_string, "b"_string, "c"_string };
    EXPECT_EQ(admission.admit("example-empty"sv, too_many, ScriptletSubscriptionAuthority::Untrusted).outcome, ScriptletAdmissionOutcome::InvalidArguments);
    String too_large[] { MUST(String::repeated('x', 65)) };
    EXPECT_EQ(admission.admit("example-empty"sv, too_large, ScriptletSubscriptionAuthority::Untrusted).outcome, ScriptletAdmissionOutcome::InvalidArguments);
    String nul_argument[] { MUST(String::from_utf8(StringView { "a\0b", 3 })) };
    EXPECT_EQ(admission.admit("example-empty"sv, nul_argument, ScriptletSubscriptionAuthority::Untrusted).outcome, ScriptletAdmissionOutcome::InvalidArguments);
}

TEST_CASE(scriptlet_admission_rejects_ambiguous_or_oversized_browser_catalog)
{
    Vector<ApprovedScriptletResource> duplicate_names;
    duplicate_names.append(ordinary_resource());
    auto duplicate = ordinary_resource();
    duplicate.name = "empty-example"_string;
    duplicate.aliases.clear();
    duplicate_names.append(move(duplicate));
    EXPECT(ScriptletAdmission::create(duplicate_names).is_error());

    Vector<ApprovedScriptletResource> invalid_permissions;
    auto resource = ordinary_resource();
    resource.required_permissions = 0x80;
    invalid_permissions.append(move(resource));
    EXPECT(ScriptletAdmission::create(invalid_permissions).is_error());

    Vector<ApprovedScriptletResource> invalid_name;
    auto unsafe = ordinary_resource();
    unsafe.name = "scriptlet{{1}}"_string;
    invalid_name.append(move(unsafe));
    EXPECT(ScriptletAdmission::create(invalid_name).is_error());
}
