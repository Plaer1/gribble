/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/TabFormCaptureTicket.h>

#include <AK/Checked.h>

namespace WebView {

TabFormCaptureTicket::TabFormCaptureTicket(TabFormCaptureTicket&& other)
    : m_claimed_context(move(other.m_claimed_context))
    , m_is_terminal(other.m_is_terminal)
    , m_was_accepted(other.m_was_accepted)
{
    other.m_is_terminal = true;
    other.m_was_accepted = false;
}

TabFormCaptureTicket& TabFormCaptureTicket::operator=(TabFormCaptureTicket&& other)
{
    if (this == &other)
        return *this;

    m_claimed_context = move(other.m_claimed_context);
    m_is_terminal = other.m_is_terminal;
    m_was_accepted = other.m_was_accepted;
    other.m_is_terminal = true;
    other.m_was_accepted = false;
    return *this;
}

static bool valid_cross_process_id(Web::HTML::CrossProcessId const& id)
{
    return id.namespace_id > 0 && id.local_id > 0;
}

bool TabFormCaptureTicket::valid_context(Context const& context, Limits limits)
{
    constexpr size_t maximum_frames = 4096;
    constexpr size_t maximum_document_url_bytes = 16 * 1024;
    constexpr size_t maximum_total_identity_bytes = 2 * 1024 * 1024;
    constexpr size_t maximum_navigation_api_id_code_units = 8 * 1024;
    constexpr size_t maximum_total_navigation_api_id_code_units = 2 * 1024 * 1024;
    if (context.session_scope_id == 0 || context.window_id <= 0 || context.tab_id <= 0
        || context.source_page_id.value() == 0 || context.host_generation == 0 || context.operation_nonce == 0
        || limits.max_frames == 0 || limits.max_frames > maximum_frames
        || limits.max_document_url_bytes == 0 || limits.max_document_url_bytes > maximum_document_url_bytes
        || limits.max_total_identity_bytes == 0 || limits.max_total_identity_bytes > maximum_total_identity_bytes
        || limits.max_navigation_api_id_code_units == 0 || limits.max_navigation_api_id_code_units > maximum_navigation_api_id_code_units
        || limits.max_total_navigation_api_id_code_units == 0 || limits.max_total_navigation_api_id_code_units > maximum_total_navigation_api_id_code_units
        || context.frames.is_empty() || context.frames.size() > limits.max_frames)
        return false;

    size_t total_navigation_api_id_code_units = 0;
    size_t total_identity_bytes = 0;
    for (size_t index = 0; index < context.frames.size(); ++index) {
        auto const& frame = context.frames[index];
        auto document_url = frame.document_url.serialize();
        auto document_origin = frame.document_origin.serialize();
        if (!valid_cross_process_id(frame.navigable_id)
            || !valid_cross_process_id(frame.document_id)
            || !valid_cross_process_id(frame.history_entry_identity.document_state_id)
            || document_url.is_empty() || document_url.bytes().size() > limits.max_document_url_bytes
            || frame.traversal_ordinal >= maximum_frames
            || (index > 0 && frame.traversal_ordinal <= context.frames[index - 1].traversal_ordinal))
            return false;

        auto navigation_api_id_length = frame.history_entry_identity.navigation_api_id.length_in_code_units();
        if (navigation_api_id_length > limits.max_navigation_api_id_code_units
            || navigation_api_id_length > limits.max_total_navigation_api_id_code_units - total_navigation_api_id_code_units)
            return false;
        total_navigation_api_id_code_units += navigation_api_id_length;

        auto navigation_api_id_bytes = Checked<size_t> { navigation_api_id_length } * Checked<size_t> { sizeof(char16_t) };
        if (navigation_api_id_bytes.has_overflow())
            return false;
        auto frame_identity_bytes = Checked<size_t> { document_url.bytes().size() }
            + Checked<size_t> { document_origin.bytes().size() }
            + navigation_api_id_bytes;
        auto total_with_frame = Checked<size_t> { total_identity_bytes } + frame_identity_bytes;
        if (frame_identity_bytes.has_overflow() || total_with_frame.has_overflow() || total_with_frame.value() > limits.max_total_identity_bytes)
            return false;
        total_identity_bytes = total_with_frame.value();

        for (size_t previous = 0; previous < index; ++previous) {
            auto const& earlier = context.frames[previous];
            if (earlier.navigable_id == frame.navigable_id || earlier.document_id == frame.document_id
                || earlier.history_entry_identity.document_state_id == frame.history_entry_identity.document_state_id)
                return false;
        }
    }
    return true;
}

ErrorOr<TabFormCaptureTicket> TabFormCaptureTicket::create(Context claimed_context)
{
    return create(move(claimed_context), {});
}

ErrorOr<TabFormCaptureTicket> TabFormCaptureTicket::create(Context claimed_context, Limits limits)
{
    if (!valid_context(claimed_context, limits))
        return Error::from_string_literal("Form capture ticket context is invalid or exceeds its bounds");
    return TabFormCaptureTicket(move(claimed_context));
}

TabFormCaptureTicket::Result TabFormCaptureTicket::accept_result(Context const& reply_claim, Vector<FrameBinding> const& current_inventory)
{
    if (m_is_terminal)
        return { .disposition = Disposition::Rejected, .rejection = Rejection::Replayed };

    if (reply_claim.session_scope_id != m_claimed_context.session_scope_id) {
        m_is_terminal = true;
        return { .disposition = Disposition::Rejected, .rejection = Rejection::ForeignSession };
    }
    if (reply_claim.window_id != m_claimed_context.window_id) {
        m_is_terminal = true;
        return { .disposition = Disposition::Rejected, .rejection = Rejection::ForeignWindow };
    }
    if (reply_claim.tab_id != m_claimed_context.tab_id) {
        m_is_terminal = true;
        return { .disposition = Disposition::Rejected, .rejection = Rejection::ForeignTab };
    }
    if (reply_claim.source_page_id != m_claimed_context.source_page_id) {
        m_is_terminal = true;
        return { .disposition = Disposition::Rejected, .rejection = Rejection::ForeignPage };
    }
    if (reply_claim.host_generation != m_claimed_context.host_generation)
        return { .disposition = Disposition::IgnoredStale, .rejection = Rejection::StaleGeneration };
    if (reply_claim.operation_nonce != m_claimed_context.operation_nonce)
        return { .disposition = Disposition::IgnoredStale, .rejection = Rejection::StaleNonce };

    if (!(reply_claim.frames == m_claimed_context.frames) || !(current_inventory == m_claimed_context.frames)) {
        m_is_terminal = true;
        return { .disposition = Disposition::Rejected, .rejection = Rejection::ChangedFrameBindings };
    }

    m_is_terminal = true;
    m_was_accepted = true;
    return { .disposition = Disposition::Accepted, .rejection = Rejection::None };
}

}
