/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>

namespace WebView {

enum class IdentityPolicyStoreMode : u8 {
    ProfileFile,
    PrivateMemory,
};

class WEBVIEW_API IdentityPolicyStore {
public:
    static ErrorOr<IdentityPolicyStore> create_profile_file(ByteString path, IdentityPolicyConfiguration initial_configuration);
    static ErrorOr<IdentityPolicyStore> create_private_memory(IdentityPolicyConfiguration initial_configuration);

    IdentityPolicyStore(IdentityPolicyStore&&) = default;
    IdentityPolicyStore& operator=(IdentityPolicyStore&&) = default;

    IdentityPolicyStoreMode mode() const { return m_mode; }
    IdentityPolicyConfiguration const& configuration() const { return m_configuration; }

    // Revision must be strictly newer. The active value changes only after the
    // validated candidate has been successfully replaced on disk (or in memory).
    ErrorOr<void> replace(IdentityPolicyConfiguration candidate);
    ErrorOr<void> replace_from_json(StringView);

private:
    IdentityPolicyStore(IdentityPolicyStoreMode mode, ByteString path, IdentityPolicyConfiguration configuration)
        : m_mode(mode)
        , m_path(move(path))
        , m_configuration(move(configuration))
    {
    }

    static ErrorOr<IdentityPolicyConfiguration> read_profile_file(StringView path);
    ErrorOr<void> write_profile_file(StringView contents);

    IdentityPolicyStoreMode m_mode;
    ByteString m_path;
    IdentityPolicyConfiguration m_configuration;
};

}
