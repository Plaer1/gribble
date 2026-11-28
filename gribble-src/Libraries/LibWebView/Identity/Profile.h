/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonValue.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Loader/NavigatorCompatibilityMode.h>
#include <LibWebView/Export.h>

namespace WebView {

enum class IdentityProfileMode : u8 {
    Native,
    Replace,
    Append,
    Empty,
};

enum class IdentityNavigatorProperty : u8 {
    AppVersion,
    Platform,
    Vendor,
    Product,
    Oscpu,
    ProductSub,
    BuildID,
    UserAgent,
};

struct WEBVIEW_API IdentityProfileBrand {
    String name;
    String version;
};

struct WEBVIEW_API IdentityClientHints {
    Optional<Vector<IdentityProfileBrand>> brands;
    Optional<Vector<IdentityProfileBrand>> full_version_list;
    Optional<bool> mobile;
    Optional<String> platform;
    Optional<String> platform_version;
    Optional<String> architecture;
    Optional<String> bitness;
    Optional<String> model;
    Optional<bool> wow64;
    // When absent, UAData uses its legacy Mobile/Desktop fallback. An explicitly empty list stays empty.
    Optional<Vector<String>> form_factors;
};

struct WEBVIEW_API IdentityNavigatorProperties {
    Optional<String> app_version;
    Optional<String> platform;
    Optional<String> vendor;
    Optional<String> product;
    Optional<String> oscpu;
    Optional<String> product_sub;
    Optional<String> build_id;
    Optional<String> user_agent;
    Vector<IdentityNavigatorProperty> deleted_properties;
    Vector<Web::Identity::NavigatorCustomPropertyOverride> custom_properties {};
};

struct WEBVIEW_API IdentityProfile {
    String id;
    String label;
    String group;
    Optional<String> badge;
    IdentityProfileMode mode { IdentityProfileMode::Native };
    // Present only for Replace and Append. Empty is valid for Replace and means an intentionally empty header.
    Optional<String> user_agent;
    Optional<IdentityNavigatorProperties> navigator;
    Optional<IdentityClientHints> client_hints;
    Optional<Web::NavigatorCompatibilityMode> compatibility_mode;
    // For Append, insert one ASCII space only when both the native UA and suffix are nonempty.
    bool append_with_space { false };
};

WEBVIEW_API Vector<IdentityProfile> seed_identity_profiles();
WEBVIEW_API ErrorOr<String> serialize_identity_profiles(ReadonlySpan<IdentityProfile>);
WEBVIEW_API ErrorOr<Vector<IdentityProfile>> parse_identity_profiles(StringView);

}
