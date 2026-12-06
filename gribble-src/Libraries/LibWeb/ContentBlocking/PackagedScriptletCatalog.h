/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWeb/Export.h>

namespace Web::ContentBlocking {

enum class ScriptletSourceAuthority : u8 {
    Ordinary,
    // These labels are classifications, not proof. Until a native source-ID trust
    // binding exists, validation grants both classes zero permission bits.
    VerifiedUBlockOrigin,
    VerifiedBrave,
};

struct WEB_API ScriptletPayloadCandidate {
    String name;
    String mime_type;
    ReadonlyBytes body;
    Vector<String> aliases;
    Vector<String> dependencies;
    u8 declared_permission_mask { 0 };
};

enum class ScriptletPayloadRejection : u8 {
    None,
    UnknownName,
    PayloadIdentityMismatch,
    UnsupportedType,
    AliasMismatch,
    DependenciesUnsupported,
    PermissionMismatch,
    InvalidSourceAuthority,
    SourcePermissionDenied,
    PayloadTooLarge,
};

struct WEB_API ScriptletPayloadValidation {
    Optional<String> canonical_name;
    u8 required_permissions { 0 };
    u8 source_permission_grant { 0 };
    ScriptletPayloadRejection rejection { ScriptletPayloadRejection::None };

    bool is_admitted() const { return rejection == ScriptletPayloadRejection::None && canonical_name.has_value(); }
};

// Validates resource identity against a compiled-in catalog. It returns metadata only:
// it does not produce executable source, admit a filter, or authorize document execution.
class WEB_API PackagedScriptletCatalog {
public:
    static constexpr size_t maximum_payload_bytes = 1024 * 1024;
    static constexpr size_t maximum_aliases = 64;
    static constexpr size_t maximum_dependencies = 16;

    static ScriptletPayloadValidation validate(ScriptletPayloadCandidate const&, ScriptletSourceAuthority, u8 source_permission_grant);
};

}
