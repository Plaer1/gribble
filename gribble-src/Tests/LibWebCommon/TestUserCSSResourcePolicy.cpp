/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/NumericLimits.h>
#include <AK/StringBuilder.h>
#include <AK/Vector.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>

using namespace Web::Customization;

static constexpr auto png_data_url = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg=="sv;

static u32 crc32(ReadonlyBytes bytes)
{
    u32 crc = 0xffffffff;
    for (auto byte : bytes) {
        crc ^= byte;
        for (size_t bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xffffffff;
}

static void write_big_endian_u32(Vector<u8>& bytes, size_t offset, u32 value)
{
    bytes[offset] = static_cast<u8>(value >> 24);
    bytes[offset + 1] = static_cast<u8>(value >> 16);
    bytes[offset + 2] = static_cast<u8>(value >> 8);
    bytes[offset + 3] = static_cast<u8>(value);
}

TEST_CASE(measures_only_fully_validated_png_occurrences)
{
    auto css = MUST(String::formatted("a {{ background-image: url(\"{}\"), url(\"{}\"); }}"sv, png_data_url, png_data_url));
    auto usage = MUST(check_user_css_resource_policy_and_measure_usage(css));
    auto decoded_png = MUST(decode_base64(png_data_url.substring_view("data:image/png;base64,"sv.length())));
    EXPECT_EQ(usage.png_occurrences, 2u);
    EXPECT_EQ(usage.decoded_png_file_bytes, static_cast<u64>(decoded_png.size()) * 2);
    EXPECT_EQ(usage.estimated_expansion_bytes, 32u);
    EXPECT(!check_user_css_resource_policy(css).is_error());

    auto invalid_after_valid = MUST(String::formatted("a {{ background-image: url(\"{}\"); mask-image: url(https://example.test/leak.png); }}"sv, png_data_url));
    auto measured_error = check_user_css_resource_policy_and_measure_usage(invalid_after_valid);
    auto legacy_error = check_user_css_resource_policy(invalid_after_valid);
    EXPECT(measured_error.is_error());
    EXPECT(legacy_error.is_error());
    EXPECT_EQ(measured_error.error().violation, legacy_error.error().violation);
    EXPECT_EQ(measured_error.error().offset, legacy_error.error().offset);
}

TEST_CASE(resource_budget_exact_limits_and_failed_charge_are_atomic)
{
    UserCSSResourceBudget budget;
    EXPECT(budget.try_charge({ .png_occurrences = UserCSSResourceBudget::maximum_png_occurrences - 1,
        .decoded_png_file_bytes = UserCSSResourceBudget::maximum_decoded_png_file_bytes - 1,
        .estimated_expansion_bytes = UserCSSResourceBudget::maximum_estimated_expansion_bytes - 1 }));
    EXPECT(budget.try_charge({ .png_occurrences = 1, .decoded_png_file_bytes = 1, .estimated_expansion_bytes = 1 }));
    EXPECT_EQ(budget.png_occurrences, UserCSSResourceBudget::maximum_png_occurrences);
    EXPECT_EQ(budget.decoded_png_file_bytes, UserCSSResourceBudget::maximum_decoded_png_file_bytes);
    EXPECT_EQ(budget.estimated_expansion_bytes, UserCSSResourceBudget::maximum_estimated_expansion_bytes);

    auto before = budget;
    EXPECT(!budget.try_charge({ .png_occurrences = 1 }));
    EXPECT_EQ(budget.png_occurrences, before.png_occurrences);
    EXPECT_EQ(budget.decoded_png_file_bytes, before.decoded_png_file_bytes);
    EXPECT_EQ(budget.estimated_expansion_bytes, before.estimated_expansion_bytes);

    UserCSSResourceBudget file_budget;
    EXPECT(file_budget.try_charge({ .decoded_png_file_bytes = UserCSSResourceBudget::maximum_decoded_png_file_bytes }));
    auto file_before = file_budget;
    EXPECT(!file_budget.try_charge({ .decoded_png_file_bytes = 1 }));
    EXPECT_EQ(file_budget.png_occurrences, file_before.png_occurrences);
    EXPECT_EQ(file_budget.decoded_png_file_bytes, file_before.decoded_png_file_bytes);
    EXPECT_EQ(file_budget.estimated_expansion_bytes, file_before.estimated_expansion_bytes);

    UserCSSResourceBudget expansion_budget;
    EXPECT(expansion_budget.try_charge({ .estimated_expansion_bytes = UserCSSResourceBudget::maximum_estimated_expansion_bytes }));
    auto expansion_before = expansion_budget;
    EXPECT(!expansion_budget.try_charge({ .estimated_expansion_bytes = 1 }));
    EXPECT_EQ(expansion_budget.png_occurrences, expansion_before.png_occurrences);
    EXPECT_EQ(expansion_budget.decoded_png_file_bytes, expansion_before.decoded_png_file_bytes);
    EXPECT_EQ(expansion_budget.estimated_expansion_bytes, expansion_before.estimated_expansion_bytes);

    UserCSSResourceBudget overflow_budget { .png_occurrences = NumericLimits<u64>::max() };
    auto overflow_before = overflow_budget;
    EXPECT(!overflow_budget.try_charge({ .png_occurrences = 1 }));
    EXPECT_EQ(overflow_budget.png_occurrences, overflow_before.png_occurrences);
    EXPECT_EQ(overflow_budget.decoded_png_file_bytes, overflow_before.decoded_png_file_bytes);
    EXPECT_EQ(overflow_budget.estimated_expansion_bytes, overflow_before.estimated_expansion_bytes);
}

TEST_CASE(scanner_measures_maximum_valid_ihdr_expansion_without_pixel_allocation)
{
    auto original_png = MUST(decode_base64(png_data_url.substring_view("data:image/png;base64,"sv.length())));
    Vector<u8> png;
    for (auto byte : original_png.bytes())
        png.append(byte);

    // Keep the small valid chunk stream and IDAT payload, but give IHDR a legal 4 Mi-pixel
    // dimension. Resource accounting reads metadata only and must not allocate decoded pixels.
    write_big_endian_u32(png, 16, 4096);
    write_big_endian_u32(png, 20, 1024);
    write_big_endian_u32(png, 29, crc32(ReadonlyBytes { png.data() + 12, 17 }));
    auto encoded_png = MUST(encode_base64(ReadonlyBytes { png.data(), png.size() }));
    auto data_url = MUST(String::formatted("data:image/png;base64,{}"sv, encoded_png));
    auto css = MUST(String::formatted("a {{ background-image: url(\"{}\"); }}"sv, data_url));

    auto usage = MUST(check_user_css_resource_policy_and_measure_usage(css));
    EXPECT_EQ(usage.png_occurrences, 1u);
    EXPECT_EQ(usage.estimated_expansion_bytes, UserCSSResourceBudget::maximum_estimated_expansion_bytes);
    UserCSSResourceBudget budget;
    EXPECT(budget.try_charge(usage));
    EXPECT(!budget.try_charge(usage));
}
