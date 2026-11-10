/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Array.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/NonnullRefPtr.h>
#include <AK/RefCounted.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebView/Export.h>

namespace WebView::Customization {

class WEBVIEW_API ExecutionOwner final : public RefCounted<ExecutionOwner> {
public:
    AK_ALLOC_WITH_KMALLOC;

    static NonnullRefPtr<ExecutionOwner> create();

private:
    ExecutionOwner() = default;
};

enum class Capability : u8 {
    ValueRead,
    ValueWrite,
    AddStyle,
    Menu,
    OpenTab,
    Clipboard,
    Notification,
    Network,
    Download,
    Resources,
    TabStorage,
};

struct ExecutionContext {
    i64 tab_id { 0 };
    Web::HTML::CrossProcessId frame_id;
    Web::HTML::CrossProcessId document_id;
    u64 generation { 0 };

    bool operator==(ExecutionContext const&) const = default;
};

struct CapabilityToken {
    Array<u8, 32> bytes {};

    bool operator==(CapabilityToken const&) const = default;
};

enum class IssueError : u8 {
    InvalidOwner,
    InvalidInstallationId,
    InvalidRevision,
    InvalidContext,
    UnknownCapability,
    DuplicateCapability,
    CapacityExceeded,
    TokenGenerationFailed,
};

enum class ValidationError : u8 {
    UnknownToken,
    WrongOwner,
    StaleContext,
    RevokedDuringValidation,
    MissingCapability,
};

struct Authorization {
    CapabilityToken token;
    String installation_id;
    u64 revision { 0 };
    ExecutionContext context;
    Capability capability { Capability::ValueRead };
};

// One registry instance belongs to exactly one profile. It is only the browser-side
// identity/grant foundation; it does not transport tokens to renderers or expose JS APIs.
class WEBVIEW_API ExecutionRegistry {
public:
    static constexpr size_t maximum_live_handles = 4096;
    static constexpr size_t maximum_installation_id_bytes = 128;

    explicit ExecutionRegistry(Function<bool(ExecutionContext const&)> is_context_current)
        : m_is_context_current(move(is_context_current))
    {
        VERIFY(m_is_context_current);
    }

    ErrorOr<CapabilityToken, IssueError> issue(NonnullRefPtr<ExecutionOwner>, String installation_id, u64 revision, ExecutionContext, ReadonlySpan<Capability> grants);

    ErrorOr<Authorization, ValidationError> validate(CapabilityToken const&, ExecutionOwner const&, Capability);

    void revoke(CapabilityToken const&);
    void revoke_document(Web::HTML::CrossProcessId const& document_id);
    void revoke_installation(StringView installation_id);
    void revoke_owner(ExecutionOwner const&);

    size_t live_handle_count() const { return m_records.size(); }

private:
    struct Record {
        CapabilityToken token;
        NonnullRefPtr<ExecutionOwner> owner;
        String installation_id;
        u64 revision { 0 };
        ExecutionContext context;
        Vector<Capability> grants;
    };

    static u64 token_key(CapabilityToken const&);
    static bool is_known_capability(Capability);
    static bool has_capability(ReadonlySpan<Capability>, Capability);
    bool still_matches(Record const&, CapabilityToken const&, ExecutionOwner const&, ExecutionContext const&, StringView installation_id, u64 revision) const;

    HashMap<u64, Record> m_records;
    Function<bool(ExecutionContext const&)> m_is_context_current;
};

}
