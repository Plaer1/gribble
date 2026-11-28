/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/NumericLimits.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>
#include <LibWebCommon/Fetch/Infrastructure/DataURL.h>

namespace Web::Customization {

static constexpr size_t maximum_source_bytes = 2 * 1024 * 1024;
static constexpr size_t maximum_png_data_url_bytes = 512 * 1024;
static constexpr size_t maximum_decoded_png_bytes = 384 * 1024;
static constexpr size_t maximum_png_chunk_count = 4096;
static constexpr u32 maximum_png_dimension = 4096;
static constexpr u64 maximum_png_pixels = 4 * 1024 * 1024;

StringView user_css_resource_policy_violation_message(UserCSSResourcePolicyViolation violation)
{
    switch (violation) {
    case UserCSSResourcePolicyViolation::SourceTooLarge:
        return "User style exceeds 2 MiB"sv;
    case UserCSSResourcePolicyViolation::Import:
        return "@import is not supported in user styles"sv;
    case UserCSSResourcePolicyViolation::ExternalURL:
        return "url() must be a bounded, quoted base64 PNG data URL"sv;
    case UserCSSResourcePolicyViolation::ResourceFunction:
        return "Resource-loading CSS functions are not supported in user styles"sv;
    case UserCSSResourcePolicyViolation::UnresolvedVariable:
        return "var() substitution is not supported in user styles because inherited custom properties can contain resource URLs"sv;
    case UserCSSResourcePolicyViolation::EscapeOutsideString:
        return "CSS escapes outside strings are not supported in user styles"sv;
    case UserCSSResourcePolicyViolation::UnterminatedString:
        return "User style contains an unterminated string"sv;
    case UserCSSResourcePolicyViolation::UnterminatedComment:
        return "User style contains an unterminated comment"sv;
    case UserCSSResourcePolicyViolation::ResourceUsageOverflow:
        return "User style image resource accounting overflowed"sv;
    }
    VERIFY_NOT_REACHED();
}

static bool is_name_code_point(u8 byte)
{
    return is_ascii_alphanumeric(byte) || byte == '-' || byte == '_' || byte >= 0x80;
}

static bool is_name_start(u8 byte)
{
    return is_ascii_alpha(byte) || byte == '-' || byte == '_' || byte >= 0x80;
}

static ErrorOr<size_t, UserCSSResourcePolicyError> skip_string(ReadonlyBytes bytes, size_t index)
{
    auto quote = bytes[index];
    size_t start = index;
    ++index;
    while (index < bytes.size()) {
        auto byte = bytes[index];
        if (byte == '\\') {
            index += 2;
            continue;
        }
        if (byte == '\n' || byte == '\r' || byte == '\f')
            return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::UnterminatedString, start };
        if (byte == quote)
            return index + 1;
        ++index;
    }
    return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::UnterminatedString, start };
}

static u32 read_big_endian_u32(ReadonlyBytes bytes, size_t offset)
{
    VERIFY(offset + 4 <= bytes.size());
    return (static_cast<u32>(bytes[offset]) << 24)
        | (static_cast<u32>(bytes[offset + 1]) << 16)
        | (static_cast<u32>(bytes[offset + 2]) << 8)
        | static_cast<u32>(bytes[offset + 3]);
}

static u32 png_crc32(ReadonlyBytes bytes)
{
    u32 crc = 0xffffffff;
    for (auto byte : bytes) {
        crc ^= byte;
        for (size_t bit = 0; bit < 8; ++bit) {
            auto mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return crc ^ 0xffffffff;
}

static bool has_bounded_png_chunk_stream(ReadonlyBytes body, u32& image_width, u32& image_height)
{
    static constexpr u8 png_signature[] { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    if (body.size() < sizeof(png_signature) || !body.starts_with(ReadonlyBytes { png_signature }))
        return false;

    size_t position = sizeof(png_signature);
    size_t chunk_count = 0;
    size_t idat_bytes = 0;
    bool has_ihdr = false;
    bool has_idat = false;

    while (position < body.size()) {
        if (++chunk_count > maximum_png_chunk_count || body.size() - position < 12)
            return false;

        auto chunk_length = static_cast<size_t>(read_big_endian_u32(body, position));
        auto remaining = body.size() - position;
        if (chunk_length > remaining - 12)
            return false;

        auto chunk_type = StringView { body.slice(position + 4, 4) };
        auto data_offset = position + 8;
        auto crc_offset = data_offset + chunk_length;
        auto chunk_crc_input = body.slice(position + 4, 4 + chunk_length);
        if (png_crc32(chunk_crc_input) != read_big_endian_u32(body, crc_offset))
            return false;

        if (!has_ihdr) {
            if (chunk_type != "IHDR"sv || chunk_length != 13)
                return false;
            has_ihdr = true;

            auto width = read_big_endian_u32(body, data_offset);
            auto height = read_big_endian_u32(body, data_offset + 4);
            image_width = width;
            image_height = height;
            auto bit_depth = body[data_offset + 8];
            auto color_type = body[data_offset + 9];
            auto compression_method = body[data_offset + 10];
            auto filter_method = body[data_offset + 11];
            auto interlace_method = body[data_offset + 12];

            bool valid_bit_depth = false;
            switch (color_type) {
            case 0: // Grayscale.
                valid_bit_depth = bit_depth == 1 || bit_depth == 2 || bit_depth == 4 || bit_depth == 8 || bit_depth == 16;
                break;
            case 2: // Truecolor.
            case 4: // Grayscale with alpha.
            case 6: // Truecolor with alpha.
                valid_bit_depth = bit_depth == 8 || bit_depth == 16;
                break;
            default:
                return false; // In particular, indexed images need a PLTE chunk, which this subset rejects.
            }

            if (!valid_bit_depth || compression_method != 0 || filter_method != 0 || interlace_method != 0
                || width == 0 || height == 0
                || width > maximum_png_dimension || height > maximum_png_dimension
                || static_cast<u64>(width) * static_cast<u64>(height) > maximum_png_pixels)
                return false;
        } else if (chunk_type == "IDAT"sv) {
            has_idat = true;
            if (idat_bytes > maximum_decoded_png_bytes || chunk_length > maximum_decoded_png_bytes - idat_bytes)
                return false;
            idat_bytes += chunk_length;
        } else if (chunk_type == "IEND"sv) {
            if (!has_idat || chunk_length != 0 || idat_bytes == 0)
                return false;
            auto end_offset = crc_offset + 4;
            return end_offset == body.size();
        } else {
            // This rejects ancillary, palette, animation and unknown chunks, including compressed text/profile
            // payloads that could have expansion behavior outside the image pixel budget.
            return false;
        }

        position = crc_offset + 4;
    }

    return false;
}

static bool checked_add(u64 left, u64 right, u64& result)
{
    if (right > NumericLimits<u64>::max() - left)
        return false;
    result = left + right;
    return true;
}

static bool is_base64_data_png(StringView value, UserCSSResourceUsage* usage, bool& usage_overflow)
{
    static constexpr auto prefix = "data:image/png;base64,"sv;
    if (value.bytes().size() > maximum_png_data_url_bytes
        || value.length() <= prefix.length()
        || !value.substring_view(0, prefix.length()).equals_ignoring_ascii_case(prefix))
        return false;

    auto encoded_body = value.substring_view(prefix.length());
    if (encoded_body.length() % 4 != 0)
        return false;

    size_t padding = 0;
    bool padding_started = false;
    for (size_t i = 0; i < encoded_body.length(); ++i) {
        auto ch = encoded_body[i];
        bool is_base64 = is_ascii_alphanumeric(ch) || ch == '+' || ch == '/';
        if (is_base64) {
            if (padding_started)
                return false;
            continue;
        }
        if (ch != '=' || i < encoded_body.length() - 2)
            return false;
        padding_started = true;
        ++padding;
    }
    if (padding > 2)
        return false;

    auto url = URL::Parser::basic_parse(value);
    if (!url.has_value() || url->scheme() != "data"sv)
        return false;

    auto processed = Fetch::Infrastructure::process_data_url(*url);
    if (processed.is_error())
        return false;
    auto const& data_url = processed.value();
    if (data_url.mime_type.essence() != "image/png"sv || !data_url.mime_type.parameters().is_empty()
        || data_url.body.size() > maximum_decoded_png_bytes)
        return false;

    u32 width = 0;
    u32 height = 0;
    if (!has_bounded_png_chunk_stream(data_url.body.bytes(), width, height))
        return false;
    if (usage) {
        u64 next_occurrences = 0;
        u64 next_file_bytes = 0;
        u64 next_expansion_bytes = 0;
        auto pixels = static_cast<u64>(width) * static_cast<u64>(height);
        if (pixels > NumericLimits<u64>::max() / 16
            || !checked_add(usage->png_occurrences, 1, next_occurrences)
            || !checked_add(usage->decoded_png_file_bytes, data_url.body.size(), next_file_bytes)
            || !checked_add(usage->estimated_expansion_bytes, pixels * 16, next_expansion_bytes)) {
            usage_overflow = true;
            return false;
        }
        usage->png_occurrences = next_occurrences;
        usage->decoded_png_file_bytes = next_file_bytes;
        usage->estimated_expansion_bytes = next_expansion_bytes;
    }
    return true;
}

static bool is_safe_quoted_png_url(ReadonlyBytes bytes, size_t open_parenthesis, size_t& end_index, UserCSSResourceUsage* usage, bool& usage_overflow)
{
    size_t cursor = open_parenthesis + 1;
    while (cursor < bytes.size() && is_ascii_space(bytes[cursor]))
        ++cursor;
    if (cursor >= bytes.size() || (bytes[cursor] != '"' && bytes[cursor] != '\''))
        return false;

    auto quote = bytes[cursor++];
    auto url_start = cursor;
    while (cursor < bytes.size() && bytes[cursor] != quote) {
        auto byte = bytes[cursor];
        // This deliberately accepts only a raw ASCII data URL. CSS string escapes, control bytes and non-ASCII
        // content would make the argument's effective URL differ from the bytes checked below.
        if (byte == '\\' || byte < 0x21 || byte > 0x7e)
            return false;
        ++cursor;
    }
    if (cursor >= bytes.size())
        return false;

    auto value = StringView { bytes.slice(url_start, cursor - url_start) };
    if (!is_base64_data_png(value, usage, usage_overflow))
        return false;

    ++cursor;
    while (cursor < bytes.size() && is_ascii_space(bytes[cursor]))
        ++cursor;
    if (cursor >= bytes.size() || bytes[cursor] != ')')
        return false;
    end_index = cursor + 1;
    return true;
}

static ErrorOr<UserCSSResourceUsage, UserCSSResourcePolicyError> scan_user_css_resource_policy(StringView css)
{
    auto bytes = css.bytes();
    if (bytes.size() > maximum_source_bytes)
        return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::SourceTooLarge, 0 };

    UserCSSResourceUsage usage;
    size_t index = 0;
    while (index < bytes.size()) {
        auto byte = bytes[index];

        if (byte == '/' && index + 1 < bytes.size() && bytes[index + 1] == '*') {
            auto end = css.find("*/"sv, index + 2);
            if (!end.has_value())
                return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::UnterminatedComment, index };
            index = *end + 2;
            continue;
        }
        if (byte == '"' || byte == '\'') {
            index = TRY(skip_string(bytes, index));
            continue;
        }
        if (byte == '\\')
            return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::EscapeOutsideString, index };
        if (byte == '@') {
            size_t name_start = index + 1;
            size_t name_end = name_start;
            while (name_end < bytes.size() && is_name_code_point(bytes[name_end]))
                ++name_end;
            if (StringView { bytes.slice(name_start, name_end - name_start) }.equals_ignoring_ascii_case("import"sv))
                return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::Import, index };
            index = max(name_end, index + 1);
            continue;
        }
        if (is_name_start(byte)) {
            size_t name_start = index;
            while (index < bytes.size() && is_name_code_point(bytes[index]))
                ++index;

            // Be conservative around comments/whitespace between an identifier and parenthesis. If a parser
            // removes a comment before tokenization, the resulting spelling could become a function token.
            auto function_open = index;
            while (function_open < bytes.size()) {
                if (is_ascii_space(bytes[function_open])) {
                    ++function_open;
                    continue;
                }
                if (bytes[function_open] == '/' && function_open + 1 < bytes.size() && bytes[function_open + 1] == '*') {
                    auto comment_end = css.find("*/"sv, function_open + 2);
                    if (!comment_end.has_value())
                        break;
                    function_open = *comment_end + 2;
                    continue;
                }
                break;
            }
            if (function_open >= bytes.size() || bytes[function_open] != '(')
                continue;
            auto name = StringView { bytes.slice(name_start, index - name_start) };
            if (name.equals_ignoring_ascii_case("var"sv))
                return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::UnresolvedVariable, name_start };
            if (name.equals_ignoring_ascii_case("url"sv)) {
                size_t end_index = 0;
                bool usage_overflow = false;
                if (!is_safe_quoted_png_url(bytes, function_open, end_index, &usage, usage_overflow)) {
                    if (usage_overflow)
                        return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::ResourceUsageOverflow, name_start };
                    return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::ExternalURL, name_start };
                }
                index = end_index;
                continue;
            }
            for (auto blocked : { "image-set"sv, "-webkit-image-set"sv, "image"sv, "cross-fade"sv, "-webkit-cross-fade"sv, "element"sv, "-moz-element"sv, "src"sv }) {
                if (name.equals_ignoring_ascii_case(blocked))
                    return UserCSSResourcePolicyError { UserCSSResourcePolicyViolation::ResourceFunction, name_start };
            }
            continue;
        }
        ++index;
    }
    return usage;
}

ErrorOr<UserCSSResourceUsage, UserCSSResourcePolicyError> check_user_css_resource_policy_and_measure_usage(StringView css)
{
    return scan_user_css_resource_policy(css);
}

ErrorOr<void, UserCSSResourcePolicyError> check_user_css_resource_policy(StringView css)
{
    auto result = scan_user_css_resource_policy(css);
    if (result.is_error())
        return result.release_error();
    return {};
}

bool UserCSSResourceBudget::try_charge(UserCSSResourceUsage const& usage)
{
    auto within_limit = [](u64 current, u64 charge, u64 limit, u64& result) {
        if (charge > NumericLimits<u64>::max() - current)
            return false;
        result = current + charge;
        return result <= limit;
    };
    u64 next_occurrences = 0;
    u64 next_file_bytes = 0;
    u64 next_expansion_bytes = 0;
    if (!within_limit(png_occurrences, usage.png_occurrences, maximum_png_occurrences, next_occurrences)
        || !within_limit(decoded_png_file_bytes, usage.decoded_png_file_bytes, maximum_decoded_png_file_bytes, next_file_bytes)
        || !within_limit(estimated_expansion_bytes, usage.estimated_expansion_bytes, maximum_estimated_expansion_bytes, next_expansion_bytes))
        return false;
    png_occurrences = next_occurrences;
    decoded_png_file_bytes = next_file_bytes;
    estimated_expansion_bytes = next_expansion_bytes;
    return true;
}

bool is_safe_user_css_png_image_component_value(StringView value)
{
    auto bytes = value.trim_whitespace().bytes();
    if (bytes.size() < 5 || !StringView { bytes.slice(0, 3) }.equals_ignoring_ascii_case("url"sv) || bytes[3] != '(')
        return false;

    size_t end_index = 0;
    bool usage_overflow = false;
    if (!is_safe_quoted_png_url(bytes, 3, end_index, nullptr, usage_overflow))
        return false;
    return end_index == bytes.size();
}

}
