/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Vector.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/HTML/SessionHistoryEntryIdentity.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/Export.h>
#include <LibWebView/SessionStore.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>

namespace WebView {

// This value binds one claimed form-observation operation to a caller-provided
// session/window/tab, WebContent page, host generation, nonce, and ordered frame
// inventory. It is a pure contract: construction does not authenticate its caller.
class WEBVIEW_API TabFormCaptureTicket {
public:
    TabFormCaptureTicket(TabFormCaptureTicket const&) = delete;
    TabFormCaptureTicket& operator=(TabFormCaptureTicket const&) = delete;
    TabFormCaptureTicket(TabFormCaptureTicket&&);
    TabFormCaptureTicket& operator=(TabFormCaptureTicket&&);

    struct FrameBinding {
        Web::HTML::CrossProcessId navigable_id;
        Web::HTML::CrossProcessId document_id;
        Web::HTML::SessionHistoryEntryIdentity history_entry_identity;
        URL::URL document_url;
        URL::Origin document_origin { URL::Origin::create_opaque() };
        // Position in the full canonical traversable preorder. Tickets are page-local,
        // so ordinals preserve interleaving with participants hosted by other pages.
        u32 traversal_ordinal { 0 };

        bool operator==(FrameBinding const&) const = default;
    };

    struct Context {
        u64 session_scope_id { 0 };
        SessionWindowId window_id { 0 };
        SessionTabId tab_id { 0 };
        Web::PageId source_page_id;
        u64 host_generation { 0 };
        u64 operation_nonce { 0 };
        Vector<FrameBinding> frames {};
    };

    struct Limits {
        size_t max_frames { 4096 };
        size_t max_document_url_bytes { 16 * 1024 };
        size_t max_total_identity_bytes { 2 * 1024 * 1024 };
        size_t max_navigation_api_id_code_units { 8 * 1024 };
        size_t max_total_navigation_api_id_code_units { 2 * 1024 * 1024 };
    };

    enum class Rejection : u8 {
        None,
        InvalidContext,
        ForeignSession,
        ForeignWindow,
        ForeignTab,
        ForeignPage,
        StaleGeneration,
        StaleNonce,
        ChangedFrameBindings,
        Replayed,
    };

    enum class Disposition : u8 {
        Accepted,
        IgnoredStale,
        Rejected,
    };

    struct Result {
        Disposition disposition { Disposition::Rejected };
        Rejection rejection { Rejection::None };
    };

    static ErrorOr<TabFormCaptureTicket> create(Context claimed_context);
    static ErrorOr<TabFormCaptureTicket> create(Context claimed_context, Limits);

    Result accept_result(Context const& reply_claim, Vector<FrameBinding> const& current_inventory);

    Context const& claimed_context() const { return m_claimed_context; }
    bool is_terminal() const { return m_is_terminal; }
    bool was_accepted() const { return m_was_accepted; }

private:
    explicit TabFormCaptureTicket(Context context)
        : m_claimed_context(move(context))
    {
    }

    static bool valid_context(Context const&, Limits);

    Context m_claimed_context;
    bool m_is_terminal { false };
    bool m_was_accepted { false };
};

}
