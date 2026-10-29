/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibWebView/Identity/NativeTemplate.h>

namespace WebView::Identity {

static bool contains_header_control(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static Optional<StringView> native_property_value(StringView property_name, NativeTemplateProperties const& properties)
{
    if (property_name == "userAgent"sv)
        return properties.user_agent.has_value() ? Optional<StringView> { properties.user_agent->bytes_as_string_view() } : Optional<StringView> {};
    if (property_name == "appVersion"sv)
        return properties.navigator.app_version.has_value() ? Optional<StringView> { properties.navigator.app_version->bytes_as_string_view() } : Optional<StringView> {};
    if (property_name == "platform"sv)
        return properties.navigator.platform.has_value() ? Optional<StringView> { properties.navigator.platform->bytes_as_string_view() } : Optional<StringView> {};
    if (property_name == "vendor"sv)
        return properties.navigator.vendor.has_value() ? Optional<StringView> { properties.navigator.vendor->bytes_as_string_view() } : Optional<StringView> {};
    if (property_name == "product"sv)
        return properties.navigator.product.has_value() ? Optional<StringView> { properties.navigator.product->bytes_as_string_view() } : Optional<StringView> {};
    if (property_name == "oscpu"sv)
        return properties.navigator.oscpu.has_value() ? Optional<StringView> { properties.navigator.oscpu->bytes_as_string_view() } : Optional<StringView> {};
    return {};
}

static ErrorOr<void> append_bounded(StringBuilder& builder, size_t& current_size, StringView value)
{
    if (value.bytes().size() > NativeTemplate::maximum_output_bytes - current_size)
        return Error::from_string_literal("Expanded user-agent template exceeds 64 KiB");
    TRY(builder.try_append(value));
    current_size += value.bytes().size();
    return {};
}

ErrorOr<NativeTemplateResult> NativeTemplate::expand(StringView input, NativeTemplateProperties const& properties)
{
    if (input.bytes().size() > maximum_template_bytes)
        return Error::from_string_literal("User-agent template exceeds 16 KiB");
    auto template_string = TRY(String::from_utf8(input));
    auto template_view = template_string.bytes_as_string_view();
    if (contains_header_control(template_view))
        return Error::from_string_literal("User-agent template contains a control character");

    if (template_view == "empty"sv)
        return NativeTemplateResult { .mode = NativeTemplateMode::Empty, .user_agent = String {} };

    StringBuilder output;
    size_t output_size = 0;
    size_t literal_start = 0;
    size_t placeholder_count = 0;
    size_t cursor = 0;
    while (cursor + 1 < template_view.bytes().size()) {
        if (template_view[cursor] != '$' || template_view[cursor + 1] != '{') {
            ++cursor;
            continue;
        }

        auto closing_brace = template_view.find('}', cursor + 2);
        if (!closing_brace.has_value())
            break; // Ray's `${...}` replacement leaves an unmatched opener literal.
        if (*closing_brace == cursor + 2) {
            cursor = *closing_brace + 1; // `${}` does not match Ray's non-empty placeholder pattern.
            continue;
        }

        TRY(append_bounded(output, output_size, template_view.substring_view(literal_start, cursor - literal_start)));
        if (++placeholder_count > maximum_placeholders)
            return Error::from_string_literal("User-agent template contains more than 256 placeholders");

        auto property_name = template_view.substring_view(cursor + 2, *closing_brace - cursor - 2);
        auto property_value = native_property_value(property_name, properties);
        if (!property_value.has_value())
            return Error::from_string_literal("User-agent template uses an unsupported or unavailable native property");
        if (property_value->bytes().size() > maximum_property_bytes || contains_header_control(*property_value))
            return Error::from_string_literal("Native navigator property is oversized or contains a control character");
        TRY(append_bounded(output, output_size, *property_value));

        cursor = *closing_brace + 1;
        literal_start = cursor;
    }

    TRY(append_bounded(output, output_size, template_view.substring_view(literal_start)));
    return NativeTemplateResult {
        .mode = NativeTemplateMode::Expanded,
        .user_agent = TRY(output.to_string()),
    };
}

}
