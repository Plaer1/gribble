/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>

namespace Web::Identity {

// https://wicg.github.io/ua-client-hints/#interface
struct WEBCOMMON_API UserAgentClientHintValues {
    // In the order a Chromium-based browser lists them, GREASE brand included.
    Vector<ClientHintBrand> brands;
    Vector<ClientHintBrand> full_version_list;
    bool mobile { false };
    String platform;
    String platform_version;
    String architecture;
    String bitness;
    String model;
    bool wow64 { false };
    Optional<Vector<String>> form_factors;
};

// The client hints an identity presents with the given User-Agent string, or none when it sends no hints.
WEBCOMMON_API Optional<UserAgentClientHintValues> user_agent_client_hints(SharedDocumentIdentity const*, StringView user_agent);
WEBCOMMON_API ByteString serialize_client_hint_brand_list(Vector<ClientHintBrand> const&);

}
