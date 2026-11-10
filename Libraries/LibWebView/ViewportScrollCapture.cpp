/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Assertions.h>
#include <AK/Math.h>
#include <LibWebView/ViewportScrollCapture.h>

namespace WebView {

ViewportScrollCaptureAccumulator::ViewportScrollCaptureAccumulator(SessionTabId tab_id, u64 host_generation, u64 caller_epoch, u64 operation_nonce, Vector<Page> expected_pages)
    : m_tab_id(tab_id)
    , m_host_generation(host_generation)
    , m_caller_epoch(caller_epoch)
    , m_operation_nonce(operation_nonce)
{
    VERIFY(m_tab_id > 0);
    VERIFY(m_host_generation > 0);
    VERIFY(m_caller_epoch > 0);
    VERIFY(m_operation_nonce > 0);
    VERIFY(!expected_pages.is_empty());

    size_t participant_count = 0;
    for (auto& page : expected_pages) {
        VERIFY(page.page_id.value() > 0);
        VERIFY(!page.participants.is_empty());
        VERIFY(m_expected_pages.find_if([&](auto const& expected) { return expected.page.page_id == page.page_id; }) == m_expected_pages.end());
        participant_count += page.participants.size();
        VERIFY(participant_count <= 4096);
        for (size_t index = 0; index < page.participants.size(); ++index) {
            auto const& participant = page.participants[index];
            VERIFY(participant.navigable_id.namespace_id > 0 && participant.navigable_id.local_id > 0);
            VERIFY(participant.document_id.namespace_id > 0 && participant.document_id.local_id > 0);
            VERIFY(participant.entry_identity.document_state_id.namespace_id > 0 && participant.entry_identity.document_state_id.local_id > 0);
            for (size_t previous = 0; previous < index; ++previous)
                VERIFY(page.participants[previous].navigable_id != participant.navigable_id);
        }
        m_expected_pages.append({ .page = move(page), .has_replied = false });
    }
}

ErrorOr<ViewportScrollCaptureAccumulator::ReplyStatus> ViewportScrollCaptureAccumulator::accept_reply(SessionTabId tab_id, u64 host_generation, u64 caller_epoch, u64 operation_nonce,
    Web::PageId page_id, bool captured,
    Vector<Web::HTML::CrossProcessId> navigable_ids,
    Vector<Web::HTML::CrossProcessId> document_ids,
    Vector<Web::HTML::SessionHistoryEntryPersistedState> persisted_states)
{
    if (tab_id != m_tab_id || host_generation != m_host_generation || caller_epoch != m_caller_epoch || operation_nonce != m_operation_nonce)
        return ReplyStatus::IgnoredStale;
    if (m_is_terminal)
        return Error::from_string_literal("Viewport capture accumulator is already terminal");

    auto page = m_expected_pages.find_if([&](auto const& expected) { return expected.page.page_id == page_id; });
    if (page == m_expected_pages.end()) {
        m_is_terminal = true;
        return Error::from_string_literal("Unexpected page replied to viewport capture");
    }
    if (page->has_replied) {
        m_is_terminal = true;
        return Error::from_string_literal("Duplicate page reply during viewport capture");
    }

    auto const count = page->page.participants.size();
    if (!captured || navigable_ids.size() != count || document_ids.size() != count || persisted_states.size() != count) {
        m_is_terminal = true;
        return Error::from_string_literal("Viewport capture participant reply was incomplete");
    }

    for (size_t index = 0; index < count; ++index) {
        auto const& expected = page->page.participants[index];
        auto const& persisted = persisted_states[index];
        if (navigable_ids[index] != expected.navigable_id || document_ids[index] != expected.document_id
            || persisted.entry_identity != expected.entry_identity
            || !persisted.scroll_position_data.viewport_scroll_position.has_value()) {
            m_is_terminal = true;
            return Error::from_string_literal("Viewport capture reply identity or scroll state did not match its participant");
        }
        auto point = *persisted.scroll_position_data.viewport_scroll_position;
        if (!isfinite(point.x().to_double()) || !isfinite(point.y().to_double())) {
            m_is_terminal = true;
            return Error::from_string_literal("Viewport capture returned a non-finite scroll position");
        }
        m_captured_states.append({
            .page_id = page_id,
            .navigable_id = expected.navigable_id,
            .document_id = expected.document_id,
            .entry_identity = expected.entry_identity,
            .scroll_position_data = persisted.scroll_position_data,
        });
    }
    page->has_replied = true;
    m_all_replied = all_of(m_expected_pages, [](auto const& expected) { return expected.has_replied; });
    return m_all_replied ? ReplyStatus::Complete : ReplyStatus::Pending;
}

ErrorOr<Vector<CapturedViewportScrollState>> ViewportScrollCaptureAccumulator::finish(Vector<Page> const& current_pages)
{
    if (m_is_terminal)
        return Error::from_string_literal("Viewport capture accumulator is already terminal");
    if (!m_all_replied)
        return Error::from_string_literal("Cannot finish viewport capture before every page replies");
    if (current_pages.size() != m_expected_pages.size()) {
        m_is_terminal = true;
        return Error::from_string_literal("Viewport capture page inventory changed during capture");
    }

    for (size_t page_index = 0; page_index < current_pages.size(); ++page_index) {
        auto const& current = current_pages[page_index];
        auto const& expected = m_expected_pages[page_index].page;
        if (current.page_id != expected.page_id || current.participants.size() != expected.participants.size()) {
            m_is_terminal = true;
            return Error::from_string_literal("Viewport capture page inventory changed during capture");
        }
        for (size_t participant_index = 0; participant_index < current.participants.size(); ++participant_index) {
            if (current.participants[participant_index] != expected.participants[participant_index]) {
                m_is_terminal = true;
                return Error::from_string_literal("Viewport capture participant inventory changed during capture");
            }
        }
    }

    m_is_terminal = true;
    return move(m_captured_states);
}

void ViewportScrollCaptureAccumulator::fail_timeout()
{
    m_is_terminal = true;
}

size_t ViewportScrollCaptureAccumulator::replied_page_count() const
{
    size_t count = 0;
    for (auto const& expected : m_expected_pages) {
        if (expected.has_replied)
            ++count;
    }
    return count;
}

}
