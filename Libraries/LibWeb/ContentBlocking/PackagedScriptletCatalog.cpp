/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibWeb/ContentBlocking/PackagedScriptletCatalog.h>

namespace Web::ContentBlocking {

struct CompiledScriptletIdentity {
    StringView name;
    StringView mime_type;
    StringView sha256_hex;
    u8 required_permission_mask;
    u8 maximum_permission_mask;
};

// This initial allowlist deliberately contains only the empty JavaScript resource from
// Ladybird's inert redirect pack. It has no effect if invoked. Real scriptlet payloads
// require a separate review and an exact name/hash/permission entry here.
static constexpr CompiledScriptletIdentity compiled_scriptlet_identities[] {
    { "empty"sv, "application/javascript"sv, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"sv, 0, 0 },
};

static Optional<u8> maximum_source_permissions(ScriptletSourceAuthority authority)
{
    switch (authority) {
    case ScriptletSourceAuthority::Ordinary:
        return 0;
    case ScriptletSourceAuthority::VerifiedUBlockOrigin:
    case ScriptletSourceAuthority::VerifiedBrave:
        // The pinned adblock crate defines bits as resource capabilities, while Brave's
        // list_catalog.json uses its own source classifications. Ladybird currently has
        // no verified source-ID-to-capability binding, so neither source class grants
        // any scriptlet permissions here.
        return 0;
    }
    return {};
}

static String sha256_hex(ReadonlyBytes bytes)
{
    auto digest = Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, bytes);
    StringBuilder builder;
    constexpr char hex[] = "0123456789abcdef";
    for (size_t index = 0; index < Crypto::Hash::digest_size(Crypto::Hash::HashKind::SHA256); ++index) {
        auto byte = digest.data[index];
        builder.append(hex[byte >> 4]);
        builder.append(hex[byte & 0x0f]);
    }
    return builder.to_string_without_validation();
}

static ScriptletPayloadValidation reject(ScriptletPayloadRejection rejection)
{
    return { .canonical_name = {}, .required_permissions = 0, .source_permission_grant = 0, .rejection = rejection };
}

ScriptletPayloadValidation PackagedScriptletCatalog::validate(ScriptletPayloadCandidate const& candidate, ScriptletSourceAuthority authority, u8 source_permission_grant)
{
    if (candidate.body.size() > maximum_payload_bytes || candidate.aliases.size() > maximum_aliases || candidate.dependencies.size() > maximum_dependencies)
        return reject(ScriptletPayloadRejection::PayloadTooLarge);

    auto authority_permissions = maximum_source_permissions(authority);
    if (!authority_permissions.has_value() || (source_permission_grant & ~*authority_permissions) != 0)
        return reject(ScriptletPayloadRejection::InvalidSourceAuthority);

    for (auto const& identity : compiled_scriptlet_identities) {
        if (candidate.name != identity.name)
            continue;
        if (candidate.mime_type != identity.mime_type)
            return reject(ScriptletPayloadRejection::UnsupportedType);
        if (!candidate.aliases.is_empty())
            return reject(ScriptletPayloadRejection::AliasMismatch);
        if (!candidate.dependencies.is_empty())
            return reject(ScriptletPayloadRejection::DependenciesUnsupported);
        if (candidate.declared_permission_mask != identity.required_permission_mask
            || (candidate.declared_permission_mask & ~identity.maximum_permission_mask) != 0)
            return reject(ScriptletPayloadRejection::PermissionMismatch);
        if ((identity.required_permission_mask & source_permission_grant) != identity.required_permission_mask)
            return reject(ScriptletPayloadRejection::SourcePermissionDenied);
        if (sha256_hex(candidate.body) != identity.sha256_hex)
            return reject(ScriptletPayloadRejection::PayloadIdentityMismatch);

        return {
            .canonical_name = MUST(String::from_utf8(identity.name.bytes())),
            .required_permissions = identity.required_permission_mask,
            .source_permission_grant = source_permission_grant,
            .rejection = ScriptletPayloadRejection::None,
        };
    }

    return reject(ScriptletPayloadRejection::UnknownName);
}

}
