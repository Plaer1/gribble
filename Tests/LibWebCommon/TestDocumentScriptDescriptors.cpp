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

    EXPECT(parse_wire_document_script_descriptors(R"({"version":1,"descriptors":[{"id":"x","revision":1,"source":"","stage":"future","order":0,"matches":[],"includes":[],"excludes":[],"excludeMatches":[],"noframes":false}]})"sv).is_error());
    EXPECT(parse_wire_document_script_descriptors(R"({"version":2,"descriptors":[]})"sv).is_error());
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
