/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWeb/ContentBlocking/PackagedScriptletCatalog.h>

using namespace Web::ContentBlocking;

static ScriptletPayloadCandidate empty_scriptlet_candidate()
{
    return {
        .name = "empty"_string,
        .mime_type = "application/javascript"_string,
        .body = ""sv.bytes(),
        .aliases = {},
        .dependencies = {},
        .declared_permission_mask = 0,
    };
}

TEST_CASE(packaged_scriptlet_catalog_admits_only_the_compiled_payload_identity)
{
    auto ordinary = PackagedScriptletCatalog::validate(empty_scriptlet_candidate(), ScriptletSourceAuthority::Ordinary, 0);
    EXPECT(ordinary.is_admitted());
    EXPECT_EQ(*ordinary.canonical_name, "empty"sv);
    EXPECT_EQ(ordinary.required_permissions, 0);

    auto trusted = PackagedScriptletCatalog::validate(empty_scriptlet_candidate(), ScriptletSourceAuthority::VerifiedUBlockOrigin, 0);
    EXPECT(trusted.is_admitted());
    EXPECT_EQ(trusted.source_permission_grant, 0);

    auto unknown = empty_scriptlet_candidate();
    unknown.name = "page-world.js"_string;
    // An unknown resource is still rejected, but source permission claims must be
    // zero before the catalog gets as far as resource-name classification.
    EXPECT_EQ(PackagedScriptletCatalog::validate(unknown, ScriptletSourceAuthority::VerifiedBrave, 0).rejection, ScriptletPayloadRejection::UnknownName);

    auto tampered = empty_scriptlet_candidate();
    tampered.body = "x"sv.bytes();
    EXPECT_EQ(PackagedScriptletCatalog::validate(tampered, ScriptletSourceAuthority::Ordinary, 0).rejection, ScriptletPayloadRejection::PayloadIdentityMismatch);
}

TEST_CASE(packaged_scriptlet_catalog_rejects_untrusted_metadata_expansions)
{
    auto alias = empty_scriptlet_candidate();
    alias.aliases.append("alternate"_string);
    EXPECT_EQ(PackagedScriptletCatalog::validate(alias, ScriptletSourceAuthority::Ordinary, 0).rejection, ScriptletPayloadRejection::AliasMismatch);

    auto dependency = empty_scriptlet_candidate();
    dependency.dependencies.append("helper.js"_string);
    EXPECT_EQ(PackagedScriptletCatalog::validate(dependency, ScriptletSourceAuthority::Ordinary, 0).rejection, ScriptletPayloadRejection::DependenciesUnsupported);

    auto permission = empty_scriptlet_candidate();
    permission.declared_permission_mask = 1;
    // Metadata claiming a capability the compiled entry does not require is
    // rejected independently of source authority.
    EXPECT_EQ(PackagedScriptletCatalog::validate(permission, ScriptletSourceAuthority::VerifiedUBlockOrigin, 0).rejection, ScriptletPayloadRejection::PermissionMismatch);

    auto wrong_type = empty_scriptlet_candidate();
    wrong_type.mime_type = "text/html"_string;
    EXPECT_EQ(PackagedScriptletCatalog::validate(wrong_type, ScriptletSourceAuthority::Ordinary, 0).rejection, ScriptletPayloadRejection::UnsupportedType);
}

TEST_CASE(packaged_scriptlet_catalog_derives_permission_authority_from_native_enum)
{
    auto candidate = empty_scriptlet_candidate();

    EXPECT_EQ(PackagedScriptletCatalog::validate(candidate, ScriptletSourceAuthority::Ordinary, 1).rejection, ScriptletPayloadRejection::InvalidSourceAuthority);
    EXPECT_EQ(PackagedScriptletCatalog::validate(candidate, ScriptletSourceAuthority::VerifiedUBlockOrigin, 1).rejection, ScriptletPayloadRejection::InvalidSourceAuthority);
    EXPECT_EQ(PackagedScriptletCatalog::validate(candidate, ScriptletSourceAuthority::VerifiedBrave, 1).rejection, ScriptletPayloadRejection::InvalidSourceAuthority);
    EXPECT_EQ(PackagedScriptletCatalog::validate(candidate, ScriptletSourceAuthority::VerifiedBrave, 3).rejection, ScriptletPayloadRejection::InvalidSourceAuthority);
    EXPECT_EQ(PackagedScriptletCatalog::validate(candidate, static_cast<ScriptletSourceAuthority>(255), 0).rejection, ScriptletPayloadRejection::InvalidSourceAuthority);
}

TEST_CASE(packaged_scriptlet_catalog_enforces_payload_bounds_before_hashing)
{
    auto candidate = empty_scriptlet_candidate();
    Vector<u8> oversized_bytes;
    oversized_bytes.resize(PackagedScriptletCatalog::maximum_payload_bytes + 1);
    candidate.body = oversized_bytes;
    EXPECT_EQ(PackagedScriptletCatalog::validate(candidate, ScriptletSourceAuthority::Ordinary, 0).rejection, ScriptletPayloadRejection::PayloadTooLarge);
}
