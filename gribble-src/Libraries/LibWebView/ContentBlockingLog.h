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
#include <LibWebCommon/ContentBlockingLogTransport.h>
#include <LibWebView/Export.h>

namespace WebView {

using ContentBlockingLogAction = WebCommon::ContentBlockingLogAction;
using ContentBlockingLogRequestType = WebCommon::ContentBlockingLogRequestType;

struct ContentBlockingLogInput {
    ContentBlockingLogAction action { ContentBlockingLogAction::Noop };
    ContentBlockingLogRequestType request_type { ContentBlockingLogRequestType::Other };
    Optional<i64> tab_id;
    u64 generation { 0 };
    StringView destination_url;
    Optional<StringView> source_url;
    Optional<StringView> matched_rule;
    Optional<StringView> matched_list;
};

struct ContentBlockingLogEntry {
#if defined(AK_OS_ANDROID)
    i64 received_at_ms { 0 };
#endif
    u64 sequence { 0 };
    ContentBlockingLogAction action { ContentBlockingLogAction::Noop };
    ContentBlockingLogRequestType request_type { ContentBlockingLogRequestType::Other };
    Optional<i64> tab_id;
    u64 generation { 0 };
    String destination_url;
    Optional<String> source_url;
    Optional<String> matched_rule;
    Optional<String> matched_list;
};

struct ContentBlockingLogPage {
    Vector<ContentBlockingLogEntry> entries;
    Optional<u64> next_cursor;
    bool has_more { false };
    bool has_gap { false };
};

struct ContentBlockingLogTotals {
    u64 total { 0 };
    u64 dropped { 0 };
    u64 blocked { 0 };
    u64 redirected { 0 };
    u64 rewritten { 0 };
    u64 allowed { 0 };
    u64 noop { 0 };
    u64 documents { 0 };
    u64 subdocuments { 0 };
    u64 scripts { 0 };
    u64 images { 0 };
    u64 stylesheets { 0 };
    u64 fonts { 0 };
    u64 media { 0 };
    u64 xml_http_requests { 0 };
    u64 other { 0 };
};

// A per-session, in-memory request log. Counter totals are independent from retained rows.
class WEBVIEW_API ContentBlockingLog {
public:
    static constexpr size_t maximum_entries = 2000;
    static constexpr size_t maximum_retained_text_bytes = 2 * 1024 * 1024;
    static constexpr size_t maximum_url_bytes = 4 * 1024;
    static constexpr size_t maximum_attribution_bytes = 2 * 1024;
    static constexpr size_t maximum_page_size = 100;

    ContentBlockingLog() = default;
    ContentBlockingLog(ContentBlockingLog const&) = delete;
    ContentBlockingLog& operator=(ContentBlockingLog const&) = delete;

    bool enabled() const { return m_enabled; }
    void set_enabled(bool);

    // Counts a typed outcome without retaining URL or attribution text. This is safe to call while logging is disabled.
    ErrorOr<void> record_action(ContentBlockingLogAction, ContentBlockingLogRequestType);
    void record_dropped(u64);

    // Returns no sequence when disabled. Disabled appends return before parsing/copying any supplied strings.
    ErrorOr<Optional<u64>> append(ContentBlockingLogInput const&);
    ErrorOr<ContentBlockingLogPage> page_after(Optional<u64> cursor, size_t limit = maximum_page_size) const;
    Optional<ContentBlockingLogEntry> entry_for_sequence(u64) const;
    void clear();
#if defined(AK_OS_ANDROID)
    void clear_since(i64);
#endif

    ContentBlockingLogTotals const& totals() const { return m_totals; }
    size_t entry_count() const { return m_entries.size() - m_head_index; }
    size_t retained_text_bytes() const { return m_retained_text_bytes; }
    size_t storage_text_bytes() const;

private:
    static ErrorOr<String> sanitize_network_url(StringView);
    static ErrorOr<Optional<String>> copy_bounded_attribution(Optional<StringView>);
    static bool is_valid_action(ContentBlockingLogAction);
    static bool is_valid_request_type(ContentBlockingLogRequestType);
    void evict_oldest();

    Vector<ContentBlockingLogEntry> m_entries;
    size_t m_head_index { 0 };
    ContentBlockingLogTotals m_totals;
    size_t m_retained_text_bytes { 0 };
    u64 m_next_sequence { 1 };
    u64 m_last_sequence { 0 };
    bool m_sequence_exhausted { false };
    bool m_enabled { false };
};

}
