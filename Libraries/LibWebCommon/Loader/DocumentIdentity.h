/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>

namespace Web::Identity {

enum class DocumentIdentityMode : u8 {
    Native,
    Resolved,
    Fallback,
};

enum class NavigatorScalarProperty : u8 {
    AppVersion,
    Platform,
    Vendor,
    Product,
    Oscpu,
    ProductSub,
    BuildID,
};

enum class NavigatorScalarAction : u8 {
    Set,
    Delete,
};

struct WEBCOMMON_API NavigatorScalarOverride {
    NavigatorScalarProperty property;
    NavigatorScalarAction action;
    // Set preserves an explicitly empty value; Delete must carry an empty value.
    String value;
};

// Immutable per-navigation payload. This is data only; callers must authorize
// and bind it to a navigation before transport to a document or worker.
struct WEBCOMMON_API DocumentIdentity {
    u64 policy_revision { 0 };
    DocumentIdentityMode mode { DocumentIdentityMode::Native };
    // Absent means native fallback; present empty means an explicitly empty UA.
    Optional<String> user_agent;
    Vector<NavigatorScalarOverride> navigator_overrides;
};

class WEBCOMMON_API DocumentIdentityCodec {
public:
    static constexpr size_t maximum_document_bytes = 16 * 1024;
    static constexpr size_t maximum_user_agent_bytes = 4096;
    static constexpr size_t maximum_property_value_bytes = 1024;
    static constexpr size_t maximum_navigator_overrides = 7;

    static ErrorOr<void> validate(DocumentIdentity const&);
    static ErrorOr<String> encode(DocumentIdentity const&);
    static ErrorOr<DocumentIdentity> decode(StringView);
};

}
