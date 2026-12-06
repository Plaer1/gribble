/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibWebView/ContentBlocking/PickedFilter.h>

namespace WebView::ContentBlocking {

static constexpr size_t maximum_picked_filter_bytes = 2 * KiB;
static constexpr size_t maximum_personal_filter_bytes = 4 * MiB;

ErrorOr<String> append_picked_cosmetic_filter(StringView personal_filters, StringView filter, StringView page_host)
{
    if (filter.is_empty() || filter.length() > maximum_picked_filter_bytes)
        return Error::from_string_literal("Picked filter is empty or too long");
    for (auto byte : filter.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return Error::from_string_literal("Picked filter contains control characters");
    }
    if (page_host.is_empty())
        return Error::from_string_literal("The page has no host");

    auto separator = filter.find("##"sv);
    if (!separator.has_value())
        return Error::from_string_literal("Picked filter is not a cosmetic filter");
    auto host = filter.substring_view(0, *separator);
    auto selector = filter.substring_view(*separator + 2);
    if (host != page_host)
        return Error::from_string_literal("Picked filter is not scoped to the page's host");
    if (selector.trim_whitespace().is_empty() || selector.contains("##"sv) || selector.contains("#@#"sv) || selector.contains("#?#"sv)
        || selector.contains("#$#"sv) || selector.starts_with("+js("sv) || selector.starts_with('^') || selector.contains('{') || selector.contains('}'))
        return Error::from_string_literal("Picked filter has unsupported syntax");

    bool already_present = false;
    personal_filters.for_each_split_view('\n', SplitBehavior::Nothing, [&](StringView line) {
        if (line.trim_whitespace() == filter)
            already_present = true;
    });
    if (already_present)
        return String::from_utf8(personal_filters);

    StringBuilder builder;
    builder.append(personal_filters);
    if (!personal_filters.is_empty() && !personal_filters.ends_with('\n'))
        builder.append('\n');
    builder.append(filter);
    builder.append('\n');
    if (builder.length() > maximum_personal_filter_bytes)
        return Error::from_string_literal("Personal filters would exceed 4 MiB");
    return builder.to_string();
}

}
