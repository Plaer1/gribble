/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
#include <LibURL/Parser.h>
#include <LibWebView/ContentBlockingLog.h>

namespace WebView {

static void saturating_increment(u64& value)
{
    if (value < NumericLimits<u64>::max())
        ++value;
}

bool ContentBlockingLog::is_valid_action(ContentBlockingLogAction action)
{
    return action >= ContentBlockingLogAction::Block && action <= ContentBlockingLogAction::Noop;
}

bool ContentBlockingLog::is_valid_request_type(ContentBlockingLogRequestType type)
{
    return type >= ContentBlockingLogRequestType::Document && type <= ContentBlockingLogRequestType::Other;
}

ErrorOr<void> ContentBlockingLog::record_action(ContentBlockingLogAction action, ContentBlockingLogRequestType type)
{
    if (!is_valid_action(action) || !is_valid_request_type(type))
        return Error::from_string_literal("Invalid content-blocking log counter value");

    saturating_increment(m_totals.total);
    switch (action) {
    case ContentBlockingLogAction::Block:
        saturating_increment(m_totals.blocked);
        break;
    case ContentBlockingLogAction::Redirect:
        saturating_increment(m_totals.redirected);
        break;
    case ContentBlockingLogAction::Rewrite:
        saturating_increment(m_totals.rewritten);
        break;
    case ContentBlockingLogAction::Allow:
        saturating_increment(m_totals.allowed);
        break;
    case ContentBlockingLogAction::Noop:
        saturating_increment(m_totals.noop);
        break;
    }

    switch (type) {
    case ContentBlockingLogRequestType::Document:
        saturating_increment(m_totals.documents);
        break;
    case ContentBlockingLogRequestType::Subdocument:
        saturating_increment(m_totals.subdocuments);
        break;
    case ContentBlockingLogRequestType::Script:
        saturating_increment(m_totals.scripts);
        break;
    case ContentBlockingLogRequestType::Image:
        saturating_increment(m_totals.images);
        break;
    case ContentBlockingLogRequestType::Stylesheet:
        saturating_increment(m_totals.stylesheets);
        break;
    case ContentBlockingLogRequestType::Font:
        saturating_increment(m_totals.fonts);
        break;
    case ContentBlockingLogRequestType::Media:
        saturating_increment(m_totals.media);
        break;
    case ContentBlockingLogRequestType::XMLHttpRequest:
        saturating_increment(m_totals.xml_http_requests);
        break;
    case ContentBlockingLogRequestType::Other:
        saturating_increment(m_totals.other);
        break;
    }
    return {};
}

void ContentBlockingLog::record_dropped(u64 count)
{
    if (count > NumericLimits<u64>::max() - m_totals.dropped)
        m_totals.dropped = NumericLimits<u64>::max();
    else
        m_totals.dropped += count;
}

ErrorOr<String> ContentBlockingLog::sanitize_network_url(StringView input)
{
    if (input.is_empty() || input.bytes().size() > maximum_url_bytes)
        return Error::from_string_literal("Invalid or oversized content-blocking log URL");

    auto parsed = URL::Parser::basic_parse(input);
    if (!parsed.has_value())
        return Error::from_string_literal("Invalid content-blocking log URL");

    auto const& url = parsed.value();
    if (!url.scheme().is_one_of("http"sv, "https"sv, "ws"sv, "wss"sv) || url.serialized_host().is_empty())
        return Error::from_string_literal("Content-blocking log only retains network URLs");

#if defined(AK_OS_ANDROID)
    // Android retains only hosts, even when a sender supplies a full network URL.
    if (url.serialized_host().bytes().size() > 255)
        return Error::from_string_literal("Oversized network host");
    return String::from_utf8(url.serialized_host());
#else
    StringBuilder builder;
    builder.append(url.scheme());
    builder.append("://"sv);
    builder.append(url.serialized_host());
    if (url.port().has_value())
        builder.appendff(":{}", url.port().value());
    builder.append(url.serialize_path());
    auto sanitized = TRY(builder.to_string());
    if (sanitized.bytes().size() > maximum_url_bytes)
        return Error::from_string_literal("Sanitized content-blocking log URL exceeds 4 KiB");
    return sanitized;
#endif
}

ErrorOr<Optional<String>> ContentBlockingLog::copy_bounded_attribution(Optional<StringView> input)
{
    if (!input.has_value())
        return Optional<String> {};
    if (input->bytes().size() > maximum_attribution_bytes)
        return Error::from_string_literal("Content-blocking attribution exceeds 2 KiB");
    return Optional<String> { TRY(String::from_utf8(input->bytes())) };
}

void ContentBlockingLog::set_enabled(bool enabled)
{
    m_enabled = enabled;
    if (!enabled)
        clear();
}

ErrorOr<Optional<u64>> ContentBlockingLog::append(ContentBlockingLogInput const& input)
{
    if (!m_enabled)
        return Optional<u64> {};
    if (!is_valid_action(input.action) || !is_valid_request_type(input.request_type))
        return Error::from_string_literal("Invalid content-blocking log entry type");
    if (input.tab_id.has_value() && *input.tab_id <= 0)
        return Error::from_string_literal("Content-blocking log tab ID must be positive");
    if (m_sequence_exhausted)
        return Error::from_string_literal("Content-blocking log sequence is exhausted");

    auto destination = TRY(sanitize_network_url(input.destination_url));
    Optional<String> source;
    if (input.source_url.has_value())
        source = TRY(sanitize_network_url(*input.source_url));
#if defined(AK_OS_ANDROID)
    if (input.matched_rule.has_value() || input.matched_list.has_value())
        return Error::from_string_literal("Android request logs exclude attribution");
    if (entry_count() >= 200)
        evict_oldest();
#endif
    auto matched_rule = TRY(copy_bounded_attribution(input.matched_rule));
    auto matched_list = TRY(copy_bounded_attribution(input.matched_list));

    size_t row_text_bytes = destination.bytes().size();
    if (source.has_value())
        row_text_bytes += source->bytes().size();
    if (matched_rule.has_value())
        row_text_bytes += matched_rule->bytes().size();
    if (matched_list.has_value())
        row_text_bytes += matched_list->bytes().size();
    if (row_text_bytes > maximum_retained_text_bytes)
        return Error::from_string_literal("Content-blocking log entry exceeds retention budget");

    while (entry_count() > 0 && (entry_count() >= maximum_entries || m_retained_text_bytes > maximum_retained_text_bytes - row_text_bytes))
        evict_oldest();

    auto sequence = m_next_sequence;
    m_last_sequence = sequence;
    if (m_next_sequence == NumericLimits<u64>::max())
        m_sequence_exhausted = true;
    else
        ++m_next_sequence;

    m_retained_text_bytes += row_text_bytes;
    m_entries.append(ContentBlockingLogEntry {
#if defined(AK_OS_ANDROID)
        .received_at_ms = UnixDateTime::now().milliseconds_since_epoch(),
#endif
        .sequence = sequence,
        .action = input.action,
        .request_type = input.request_type,
        .tab_id = input.tab_id,
        .generation = input.generation,
        .destination_url = move(destination),
        .source_url = move(source),
        .matched_rule = move(matched_rule),
        .matched_list = move(matched_list),
    });
    return Optional<u64> { sequence };
}

ErrorOr<ContentBlockingLogPage> ContentBlockingLog::page_after(Optional<u64> cursor, size_t limit) const
{
    if (limit == 0 || limit > maximum_page_size)
        return Error::from_string_literal("Invalid content-blocking log page size");
    if (cursor.has_value() && *cursor > m_last_sequence)
        return Error::from_string_literal("Content-blocking log cursor is ahead of this session");

    ContentBlockingLogPage page;
    page.next_cursor = cursor;
    if (cursor.has_value()) {
        if (entry_count() > 0) {
            auto oldest_sequence = m_entries[m_head_index].sequence;
            page.has_gap = *cursor < oldest_sequence && oldest_sequence - *cursor > 1;
        } else {
            page.has_gap = *cursor < m_last_sequence;
        }
    }

    for (size_t index = m_head_index; index < m_entries.size(); ++index) {
        auto const& entry = m_entries[index];
        if (cursor.has_value() && entry.sequence <= *cursor)
            continue;
        if (page.entries.size() == limit) {
            page.has_more = true;
            break;
        }
        page.entries.append(entry);
        page.next_cursor = entry.sequence;
    }
    return page;
}

Optional<ContentBlockingLogEntry> ContentBlockingLog::entry_for_sequence(u64 sequence) const
{
    if (sequence == 0)
        return {};
    for (size_t index = m_head_index; index < m_entries.size(); ++index) {
        if (m_entries[index].sequence == sequence)
            return m_entries[index];
    }
    return {};
}

size_t ContentBlockingLog::storage_text_bytes() const
{
    size_t text_bytes = 0;
    for (auto const& entry : m_entries) {
        text_bytes += entry.destination_url.bytes().size();
        if (entry.source_url.has_value())
            text_bytes += entry.source_url->bytes().size();
        if (entry.matched_rule.has_value())
            text_bytes += entry.matched_rule->bytes().size();
        if (entry.matched_list.has_value())
            text_bytes += entry.matched_list->bytes().size();
    }
    return text_bytes;
}

void ContentBlockingLog::evict_oldest()
{
    VERIFY(entry_count() > 0);
    auto& entry = m_entries[m_head_index];
    m_retained_text_bytes -= entry.destination_url.bytes().size();
    if (entry.source_url.has_value())
        m_retained_text_bytes -= entry.source_url->bytes().size();
    if (entry.matched_rule.has_value())
        m_retained_text_bytes -= entry.matched_rule->bytes().size();
    if (entry.matched_list.has_value())
        m_retained_text_bytes -= entry.matched_list->bytes().size();
    entry = {};
    ++m_head_index;

    // Keep eviction amortized O(1): compact only after at least half of the
    // allocated vector is dead, and only after a useful prefix has accumulated.
    if (m_head_index >= 256 && m_head_index * 2 >= m_entries.size()) {
        Vector<ContentBlockingLogEntry> retained;
        retained.ensure_capacity(entry_count());
        for (size_t index = m_head_index; index < m_entries.size(); ++index)
            retained.append(move(m_entries[index]));
        m_entries = move(retained);
        m_head_index = 0;
    }
}

#if defined(AK_OS_ANDROID)
void ContentBlockingLog::clear_since(i64 since)
{
    m_entries.remove_all_matching([since](auto const& entry) {
        return !entry.sequence || entry.received_at_ms >= since;
    });
    m_head_index = 0;
    m_retained_text_bytes = storage_text_bytes();
    m_totals.dropped = 0;
}
#endif

void ContentBlockingLog::clear()
{
    m_entries.clear();
    m_head_index = 0;
    m_retained_text_bytes = 0;
    m_totals.dropped = 0;
}

}
