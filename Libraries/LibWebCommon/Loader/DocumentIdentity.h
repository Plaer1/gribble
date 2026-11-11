/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/AtomicRefCounted.h>
#include <AK/JsonValue.h>
#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/Loader/NavigatorCompatibilityMode.h>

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
    UserAgent,
};

enum class NavigatorScalarAction : u8 {
    Set,
    Delete,
};

enum class NavigatorCustomPropertyAction : u8 {
    Set,
    Empty,
    Delete,
};

struct WEBCOMMON_API NavigatorCustomPropertyOverride {
    String property;
    NavigatorCustomPropertyAction action;
    // Used only for Set; JSON null remains a valid explicit value.
    JsonValue value;
};

struct WEBCOMMON_API NavigatorScalarOverride {
    NavigatorScalarProperty property;
    NavigatorScalarAction action;
    // Set preserves an explicitly empty value; Delete must carry an empty value.
    String value;
};

// How a document's User-Agent Client Hints (the Sec-CH-UA* request headers and navigator.userAgentData) are formed.
enum class ClientHintsMode : u8 {
    // Derived from the User-Agent string, as a Chromium-based browser that sends it would report them.
    Derive,
    // Neither the request headers nor navigator.userAgentData exist, as in Gecko and WebKit.
    Omit,
    // The profile's own values.
    Explicit,
};

struct WEBCOMMON_API ClientHintBrand {
    String brand;
    String version;

    bool operator==(ClientHintBrand const&) const = default;
};

struct WEBCOMMON_API DocumentClientHints {
    ClientHintsMode mode { ClientHintsMode::Derive };
    // Explicit only. Low-entropy values.
    Vector<ClientHintBrand> brands;
    bool mobile { false };
    String platform;
    // Explicit only. High-entropy values, which only navigator.userAgentData.getHighEntropyValues() reveals.
    Vector<ClientHintBrand> full_version_list;
    String platform_version;
    String architecture;
    String bitness;
    String model;
    bool wow64 { false };
    // Explicit high-entropy value. Absent preserves the legacy Mobile/Desktop synthesis.
    Optional<Vector<String>> form_factors;

    bool operator==(DocumentClientHints const&) const = default;
};

// Immutable per-navigation payload. This is data only; callers must authorize
// and bind it to a navigation before transport to a document or worker.
struct WEBCOMMON_API DocumentIdentity {
    u64 policy_revision { 0 };
    DocumentIdentityMode mode { DocumentIdentityMode::Native };
    // Absent means native fallback; present empty means an explicitly empty UA.
    Optional<String> user_agent;
    Vector<NavigatorScalarOverride> navigator_overrides;
    Vector<NavigatorCustomPropertyOverride> navigator_custom_properties {};
    // Resolved only. The navigator flavour (vendor, productSub, oscpu, ...) the identity claims; absent keeps the
    // process default.
    Optional<NavigatorCompatibilityMode> compatibility_mode {};
    // Native and fallback identities always derive their hints from the native User-Agent string.
    DocumentClientHints client_hints {};

    Optional<String> navigator_override(NavigatorScalarProperty) const;
    bool deletes_navigator_property(NavigatorScalarProperty) const;
};

// A document identity shared by the fetches and navigator of the environment it was resolved for.
struct WEBCOMMON_API SharedDocumentIdentity final : public AtomicRefCounted<SharedDocumentIdentity> {
    explicit SharedDocumentIdentity(DocumentIdentity identity)
        : identity(move(identity))
    {
    }

    DocumentIdentity const identity;
};

class WEBCOMMON_API DocumentIdentityCodec {
public:
    static constexpr size_t maximum_document_bytes = 64 * 1024;
    static constexpr size_t maximum_custom_navigator_properties = 32;
    static constexpr size_t maximum_custom_navigator_property_name_bytes = 128;
    static constexpr size_t maximum_custom_navigator_properties_bytes = 32 * 1024;
    static constexpr size_t maximum_custom_navigator_json_depth = 8;
    static constexpr size_t maximum_user_agent_bytes = 4096;
    static constexpr size_t maximum_property_value_bytes = 1024;
    static constexpr size_t maximum_navigator_overrides = 8;
    static constexpr size_t maximum_client_hint_brands = 16;
    static constexpr size_t maximum_client_hint_value_bytes = 256;
    static constexpr size_t maximum_form_factors = 16;

    static ErrorOr<void> validate_custom_navigator_properties(ReadonlySpan<NavigatorCustomPropertyOverride>);
    static ErrorOr<void> validate(DocumentIdentity const&);
    static ErrorOr<String> encode(DocumentIdentity const&);
    static ErrorOr<DocumentIdentity> decode(StringView);
};

}
