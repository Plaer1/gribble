/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/QuickSort.h>
#include <AK/StringBuilder.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
#include <LibWebCommon/Customization/UserStyleBundle.h>

namespace Web::Customization {

static constexpr size_t maximum_installations = 256;
static constexpr size_t maximum_installation_id_bytes = 128;
static constexpr size_t maximum_aggregate_source_bytes = 16 * 1024 * 1024;
static constexpr size_t maximum_bundle_output_bytes = 16 * 1024 * 1024;

static bool is_valid_installation_id(StringView id)
{
    if (id.is_empty() || id.bytes().size() > maximum_installation_id_bytes)
        return false;
    for (auto byte : id.bytes()) {
        if (!is_ascii_alphanumeric(byte) && byte != '-' && byte != '_')
            return false;
    }
    return true;
}

ErrorOr<String> select_user_style_sections(UserCSSSectionSet const& parsed_sections, URL::URL const& document_url, size_t maximum_bytes)
{
    if (!parsed_sections.is_valid())
        return Error::from_string_literal("Enabled UserStyle has invalid section syntax");

    StringBuilder css_builder;
    for (size_t section_index = 0; section_index < parsed_sections.sections().size(); ++section_index) {
        auto matches = TRY(parsed_sections.matches_section(section_index, document_url));
        if (!matches)
            continue;

        auto const& section = parsed_sections.sections()[section_index];
        auto range = section.source_range;
        auto source_length = parsed_sections.source().bytes_as_string_view().bytes().size();
        if (range.start > range.end || range.end > source_length)
            return Error::from_string_literal("UserStyle section range is invalid");
        auto section_bytes = range.end - range.start;
        auto output_size = css_builder.length();
        auto separator_bytes = output_size > 0 ? 1uz : 0uz;
        if (output_size > maximum_bytes || separator_bytes > maximum_bytes - output_size
            || section_bytes > maximum_bytes - output_size - separator_bytes)
            return Error::from_string_literal("UserStyle bundle output exceeds limit");
        if (separator_bytes)
            css_builder.append('\n');
        css_builder.append(parsed_sections.source().bytes_as_string_view().substring_view(range.start, section_bytes));
    }

    return css_builder.to_string();
}

ErrorOr<UserStyleBundle> build_user_style_bundle(ReadonlySpan<UserStyleBundleInput> inputs, URL::URL const& document_url)
{
    if (inputs.size() > maximum_installations)
        return Error::from_string_literal("UserStyle installation count exceeds limit");

    Vector<UserStyleBundleInput const*> ordered_inputs;
    ordered_inputs.ensure_capacity(inputs.size());
    for (auto const& input : inputs)
        ordered_inputs.append(&input);

    AK::quick_sort(ordered_inputs, [](auto const* left, auto const* right) {
        if (left->order != right->order)
            return left->order < right->order;
        return left->installation_id < right->installation_id;
    });

    for (size_t i = 0; i < ordered_inputs.size(); ++i) {
        auto const& input = *ordered_inputs[i];
        if (!is_valid_installation_id(input.installation_id.bytes_as_string_view()))
            return Error::from_string_literal("UserStyle installation ID is invalid");
        if (input.revision == 0)
            return Error::from_string_literal("UserStyle revision must be nonzero");
        if (input.enabled && !input.approved)
            return Error::from_string_literal("Enabled UserStyle has not been approved");
        for (size_t previous = 0; previous < i; ++previous) {
            if (ordered_inputs[previous]->installation_id == input.installation_id)
                return Error::from_string_literal("UserStyle installation IDs must be unique");
        }
    }

    UserStyleBundle bundle;
    size_t total_source_bytes = 0;
    size_t total_output_bytes = 0;
    for (auto const* input : ordered_inputs) {
        if (!input->enabled)
            continue;

        auto source_bytes = input->source.bytes_as_string_view().bytes().size();
        if (source_bytes > UserCSSSectionSet::maximum_source_bytes)
            return Error::from_string_literal("UserStyle source exceeds 2 MiB limit");
        if (source_bytes > maximum_aggregate_source_bytes - min(total_source_bytes, maximum_aggregate_source_bytes))
            return Error::from_string_literal("Aggregate UserStyle source exceeds limit");
        total_source_bytes += source_bytes;

        auto parsed_sections = TRY(UserCSSSectionSet::parse(input->source));
        auto css_text = TRY(select_user_style_sections(parsed_sections, document_url, maximum_bundle_output_bytes - total_output_bytes));
        auto css_bytes = css_text.bytes_as_string_view().bytes().size();
        if (css_text.is_empty())
            continue;
        if (css_bytes > maximum_bundle_output_bytes - min(total_output_bytes, maximum_bundle_output_bytes))
            return Error::from_string_literal("UserStyle bundle output exceeds limit");
        total_output_bytes += css_bytes;
        bundle.styles.append({
            .installation_id = input->installation_id,
            .revision = input->revision,
            .order = input->order,
            .css_text = move(css_text),
        });
    }
    return bundle;
}

}
