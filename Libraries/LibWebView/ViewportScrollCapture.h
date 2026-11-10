/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/HTML/SessionHistoryEntryDescriptor.h>
#include <LibWebCommon/HTML/SessionHistoryEntryIdentity.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/Export.h>
#include <LibWebView/SessionStore.h>

namespace WebView {

struct CapturedViewportScrollState {
    Web::PageId page_id;
    Web::HTML::CrossProcessId navigable_id;
    Web::HTML::CrossProcessId document_id;
    Web::HTML::SessionHistoryEntryIdentity entry_identity;
    Web::HTML::SessionHistoryEntryScrollPositionData scroll_position_data;
};

class WEBVIEW_API ViewportScrollCaptureAccumulator {
public:
    struct Participant {
        Web::HTML::CrossProcessId navigable_id;
        Web::HTML::CrossProcessId document_id;
        Web::HTML::SessionHistoryEntryIdentity entry_identity;

        bool operator==(Participant const&) const = default;
    };

    struct Page {
        Web::PageId page_id;
        Vector<Participant> participants;
    };

    enum class ReplyStatus : u8 {
        IgnoredStale,
        Pending,
        Complete,
    };

    ViewportScrollCaptureAccumulator(SessionTabId, u64 host_generation, u64 caller_epoch, u64 operation_nonce, Vector<Page> expected_pages);

    ErrorOr<ReplyStatus> accept_reply(SessionTabId, u64 host_generation, u64 caller_epoch, u64 operation_nonce,
        Web::PageId page_id, bool captured,
        Vector<Web::HTML::CrossProcessId> navigable_ids,
        Vector<Web::HTML::CrossProcessId> document_ids,
        Vector<Web::HTML::SessionHistoryEntryPersistedState> persisted_states);

    ErrorOr<Vector<CapturedViewportScrollState>> finish(Vector<Page> const& current_pages);
    void fail_timeout();
    bool is_terminal() const { return m_is_terminal; }
    size_t replied_page_count() const;

private:
    struct ExpectedPage {
        Page page;
        bool has_replied { false };
    };

    SessionTabId m_tab_id { 0 };
    u64 m_host_generation { 0 };
    u64 m_caller_epoch { 0 };
    u64 m_operation_nonce { 0 };
    Vector<ExpectedPage> m_expected_pages;
    Vector<CapturedViewportScrollState> m_captured_states;
    bool m_all_replied { false };
    bool m_is_terminal { false };
};

}
