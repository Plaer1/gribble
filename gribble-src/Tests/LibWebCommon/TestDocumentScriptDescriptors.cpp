/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>

using namespace Web::Customization;

static WireDocumentScriptDescriptor descriptor(StringView id, StringView source)
{
    return {
        .installation_id = MUST(String::from_utf8(id)),
        .revision = 3,
        .source = MUST(String::from_utf8(source)),
        .patterns = {
            .matches = { "https://*.example.test/*"_string },
            .includes = { "https://example.test/path?x=*"_string },
            .excludes = { "https://example.test/private*"_string },
            .exclude_matches = { "https://example.test/blocked/*"_string },
            .noframes = true,
        },
        .stage = WireDocumentScriptRunStage::Idle,
        .order = -5,
    };
}

TEST_CASE(wire_document_descriptors_round_trip_patterns_stage_and_source)
{
    Vector<WireDocumentScriptDescriptor> input;
    input.append(descriptor("install-1"sv, "source with unicode π and \"quotes\""sv));
    input.append(descriptor("install-2"sv, "second source"sv));
    input[1].stage = WireDocumentScriptRunStage::Start;
    input[1].order = 17;

    auto encoded = MUST(serialize_wire_document_script_descriptors(input));
    auto decoded = MUST(parse_wire_document_script_descriptors(encoded));
    EXPECT_EQ(decoded.size(), 2u);
    EXPECT_EQ(decoded[0].installation_id, "install-1"sv);
    EXPECT_EQ(decoded[0].revision, 3u);
    EXPECT_EQ(decoded[0].source, input[0].source);
    EXPECT_EQ(decoded[0].patterns.matches, input[0].patterns.matches);
    EXPECT_EQ(decoded[0].patterns.includes, input[0].patterns.includes);
    EXPECT_EQ(decoded[0].patterns.excludes, input[0].patterns.excludes);
    EXPECT_EQ(decoded[0].patterns.exclude_matches, input[0].patterns.exclude_matches);
    EXPECT(decoded[0].patterns.noframes);
    EXPECT_EQ(decoded[0].stage, WireDocumentScriptRunStage::Idle);
    EXPECT_EQ(decoded[1].stage, WireDocumentScriptRunStage::Start);
    EXPECT_EQ(decoded[1].order, 17);
}

TEST_CASE(wire_document_descriptors_reject_forged_or_unbounded_records)
{
    auto duplicate = descriptor("same"sv, "a"sv);
    Vector<WireDocumentScriptDescriptor> duplicate_ids { duplicate, duplicate };
    EXPECT(serialize_wire_document_script_descriptors(duplicate_ids).is_error());

    auto invalid_revision = descriptor("revision"sv, "a"sv);
    invalid_revision.revision = 0;
    Vector<WireDocumentScriptDescriptor> invalid_revisions;
    invalid_revisions.append(move(invalid_revision));
    EXPECT(serialize_wire_document_script_descriptors(invalid_revisions).is_error());

    EXPECT(parse_wire_document_script_descriptors(R"({"version":2,"descriptors":[{"id":"x","revision":1,"source":"","stage":"future","order":0,"matches":[],"includes":[],"excludes":[],"excludeMatches":[],"noframes":false}]})"sv).is_error());
    EXPECT(parse_wire_document_script_descriptors(R"({"version":1,"descriptors":[]})"sv).is_error());
    EXPECT(parse_wire_document_script_descriptors(R"({"version":3,"descriptors":[]})"sv).is_error());
    EXPECT(parse_wire_document_script_descriptors(R"({"version":1,"extra":true,"descriptors":[]})"sv).is_error());

    Vector<WireDocumentScriptDescriptor> too_many;
    for (size_t i = 0; i <= 256; ++i)
        too_many.append(descriptor(MUST(String::formatted("id-{}", i)), "x"sv));
    EXPECT(serialize_wire_document_script_descriptors(too_many).is_error());

    StringBuilder huge;
    huge.append_repeated('x', 2 * 1024 * 1024 + 1);
    auto huge_string = MUST(huge.to_string());
    Vector<WireDocumentScriptDescriptor> oversized;
    oversized.append(descriptor("huge"sv, huge_string.bytes_as_string_view()));
    EXPECT(serialize_wire_document_script_descriptors(oversized).is_error());
}

TEST_CASE(wire_document_descriptors_reject_aggregate_pattern_budget_before_encoding)
{
    Vector<WireDocumentScriptDescriptor> descriptors;
    StringBuilder suffix_builder;
    suffix_builder.append_repeated('x', 4000);
    auto suffix = MUST(suffix_builder.to_string());
    auto long_pattern = MUST(String::formatted("https://pattern.example/{}", suffix));

    for (size_t descriptor_index = 0; descriptor_index < 6; ++descriptor_index) {
        auto entry = descriptor(MUST(String::formatted("patterns-{}", descriptor_index)), "x"sv);
        entry.patterns.matches.clear();
        entry.patterns.includes.clear();
        for (size_t pattern_index = 0; pattern_index < 200; ++pattern_index)
            entry.patterns.includes.append(long_pattern);
        descriptors.append(move(entry));
    }

    EXPECT(serialize_wire_document_script_descriptors(descriptors).is_error());
}

TEST_CASE(wire_document_descriptors_bound_worst_case_json_escaping_before_encoding)
{
    Vector<WireDocumentScriptDescriptor> descriptors;
    for (size_t index = 0; index < 3; ++index) {
        StringBuilder source_builder;
        source_builder.append_repeated('\x01', 2 * 1024 * 1024);
        auto source = MUST(source_builder.to_string());
        descriptors.append(descriptor(MUST(String::formatted("control-{}", index)), source.bytes_as_string_view()));
    }
    EXPECT(serialize_wire_document_script_descriptors(descriptors).is_error());
}

TEST_CASE(wire_document_script_value_sidecar_round_trips_exact_bytes_without_json_expansion)
{
    auto script = descriptor("values"sv, "source"sv);
    script.needs_values = true;
    script.gm = R"({"data":{}})"_string;
    Vector<WireDocumentScriptDescriptor> descriptors { script };
    auto exact_value = MUST(String::from_utf8("quotes=\" slash=\\ control=\x01 nul=\0"sv));
    WireDocumentScriptValueSet values {
        .installation_id = "values"_string,
        .revision = script.revision,
        .values = { { "key"_string, exact_value } },
    };
    Vector<WireDocumentScriptValueSet> sets { values };

    auto encoded = MUST(serialize_wire_document_script_values(sets, descriptors));
    EXPECT_EQ(encoded.size(), 8u + 4u + 12u + "values"sv.bytes().size() + 8u + "key"sv.bytes().size() + exact_value.bytes().size());
    auto decoded = MUST(parse_wire_document_script_values(encoded.bytes(), descriptors));
    EXPECT_EQ(decoded.value_sets.size(), 1u);
    EXPECT(decoded.rejected_installation_ids.is_empty());
    EXPECT_EQ(decoded.value_sets[0].installation_id, "values"sv);
    EXPECT_EQ(decoded.value_sets[0].revision, script.revision);
    EXPECT_EQ(decoded.value_sets[0].values.size(), 1u);
    EXPECT_EQ(decoded.value_sets[0].values[0].key, "key"sv);
    EXPECT_EQ(decoded.value_sets[0].values[0].serialized_value, exact_value);
}

TEST_CASE(wire_document_script_value_sidecar_preserves_values_above_four_mib_and_full_install_quota)
{
    auto script = descriptor("large-values"sv, "source"sv);
    script.needs_values = true;
    script.gm = R"({"data":{}})"_string;
    Vector<WireDocumentScriptDescriptor> descriptors { script };
    WireDocumentScriptValueSet values { .installation_id = "large-values"_string, .revision = script.revision, .values = {} };

    for (size_t index = 0; index < 5; ++index) {
        StringBuilder value_builder;
        value_builder.append_repeated('v', 1024 * 1024);
        values.values.append({ MUST(String::formatted("large-{}", index)), MUST(value_builder.to_string()) });
    }
    Vector<WireDocumentScriptValueSet> sets { values };
    auto above_four_mib = MUST(serialize_wire_document_script_values(sets, descriptors));
    auto above_four_mib_decoded = MUST(parse_wire_document_script_values(above_four_mib.bytes(), descriptors));
    EXPECT_EQ(above_four_mib_decoded.value_sets[0].values.size(), 5u);
    size_t above_four_mib_value_bytes = 0;
    for (auto const& entry : above_four_mib_decoded.value_sets[0].values)
        above_four_mib_value_bytes += entry.serialized_value.bytes().size();
    EXPECT_EQ(above_four_mib_value_bytes, 5u * 1024u * 1024u);

    values.values.clear();
    size_t key_bytes = 0;
    for (size_t index = 0; index < 16; ++index) {
        auto key = MUST(String::formatted("k{}", index));
        key_bytes += key.bytes().size();
        StringBuilder value_builder;
        value_builder.append_repeated('x', 1024 * 1024);
        values.values.append({ move(key), MUST(value_builder.to_string()) });
    }
    auto& final_value = values.values.last().serialized_value;
    auto final_value_length = 1024 * 1024 - key_bytes;
    auto truncated_final_value = MUST(String::from_utf8(final_value.bytes_as_string_view().substring_view(0, final_value_length)));
    values.values.last().serialized_value = move(truncated_final_value);

    sets = { values };
    auto at_limit = MUST(serialize_wire_document_script_values(sets, descriptors));
    auto at_limit_decoded = MUST(parse_wire_document_script_values(at_limit.bytes(), descriptors));
    EXPECT_EQ(at_limit_decoded.value_sets[0].values.size(), 16u);
    size_t total_entry_bytes = 0;
    for (auto const& entry : at_limit_decoded.value_sets[0].values)
        total_entry_bytes += entry.key.bytes().size() + entry.serialized_value.bytes().size();
    EXPECT_EQ(total_entry_bytes, 16u * 1024u * 1024u);
}

TEST_CASE(wire_document_script_value_sidecar_rejects_duplicate_keys_wrong_revision_and_truncation)
{
    auto script = descriptor("value-check"sv, "source"sv);
    script.needs_values = true;
    script.gm = R"({"data":{}})"_string;
    Vector<WireDocumentScriptDescriptor> descriptors { script };
    WireDocumentScriptValueSet values {
        .installation_id = "value-check"_string,
        .revision = script.revision,
        .values = { { "key"_string, "one"_string }, { "key"_string, "two"_string } },
    };
    Vector<WireDocumentScriptValueSet> sets { values };
    EXPECT(serialize_wire_document_script_values(sets, descriptors).is_error());

    values.values.remove(1);
    values.revision++;
    sets = { values };
    EXPECT(serialize_wire_document_script_values(sets, descriptors).is_error());
    values.revision = script.revision;
    sets = { values };
    auto encoded = MUST(serialize_wire_document_script_values(sets, descriptors));
    EXPECT(parse_wire_document_script_values(encoded.bytes().slice(0, encoded.size() - 1), descriptors).is_error());

    auto mismatched_descriptor = descriptor("value-check"sv, "source"sv);
    mismatched_descriptor.revision++;
    mismatched_descriptor.needs_values = true;
    Vector<WireDocumentScriptDescriptor> mismatched_descriptors { mismatched_descriptor };
    auto rejected = MUST(parse_wire_document_script_values(encoded.bytes(), mismatched_descriptors));
    EXPECT(rejected.value_sets.is_empty());
    EXPECT_EQ(rejected.rejected_installation_ids.size(), 1u);
}

TEST_CASE(wire_document_script_value_sidecar_allows_an_empty_record_and_isolates_bad_installations)
{
    auto with_values = descriptor("has-values"sv, "source"sv);
    with_values.needs_values = true;
    with_values.gm = R"({"data":{}})"_string;
    auto empty_values = descriptor("empty-values"sv, "source"sv);
    empty_values.needs_values = true;
    empty_values.gm = R"({"data":{}})"_string;
    auto no_values = descriptor("no-values"sv, "source"sv);
    Vector<WireDocumentScriptDescriptor> descriptors { with_values, empty_values, no_values };

    WireDocumentScriptValueSet populated { .installation_id = "has-values"_string, .revision = with_values.revision, .values = { { "key"_string, "\"value\""_string } } };
    WireDocumentScriptValueSet empty { .installation_id = "empty-values"_string, .revision = empty_values.revision, .values = {} };
    Vector<WireDocumentScriptValueSet> sets { populated, empty };
    auto encoded = MUST(serialize_wire_document_script_values(sets, descriptors));
    auto parsed = MUST(parse_wire_document_script_values(encoded.bytes(), descriptors));
    EXPECT_EQ(parsed.value_sets.size(), 2u);
    EXPECT_EQ(parsed.value_sets[1].values.size(), 0u);
    EXPECT(parsed.rejected_installation_ids.is_empty());

    auto missing = MUST(parse_wire_document_script_values({}, descriptors));
    EXPECT(missing.value_sets.is_empty());
    EXPECT_EQ(missing.rejected_installation_ids.size(), 2u);
}
