/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/String.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Downloads/DownloadPlanner.h>

TEST_CASE(download_planner_uses_numeric_view_ids_and_native_public_suffix_data)
{
    auto filter_request = MUST(JsonValue::from_string(R"({
        "operation":"filter",
        "candidates":[
            {"url":"https://www.example.co.uk/files/item.bin","viewId":101,"sourceUrl":"about:newtab"},
            {"url":"https://www.example.co.uk/files/item.bin","viewId":202,"sourceUrl":"https://other.example.co.uk/page"},
            {"url":"https://www.example.co.uk/files/item.bin","viewId":101,"sourceUrl":"https://www.example.co.uk/page"},
            {"url":"https://www.example.co.uk/files/item.bin","viewId":101,"sourceUrl":"https://www.example.co.uk/page"}
        ]
    })"sv));
    auto filtered = MUST(Web::Downloads::plan(filter_request));
    auto const& filtered_object = filtered.as_object();
    EXPECT_EQ(filtered_object.get_bool("ok"sv).value_or(false), true);
    EXPECT_EQ(filtered_object.get_u64("count"sv).value_or(0), 3u);
    auto candidates = filtered_object.get_array("candidates"sv);
    EXPECT(candidates.has_value());
    if (!candidates.has_value())
        return;
    EXPECT_EQ(candidates->at(0).as_object().get_u64("viewId"sv).value_or(0), 101u);
    EXPECT_EQ(candidates->at(1).as_object().get_u64("viewId"sv).value_or(0), 202u);
    EXPECT_EQ(candidates->at(2).as_object().get_u64("viewId"sv).value_or(0), 101u);
    EXPECT_EQ(candidates->at(0).as_object().get_string("sourceUrl"sv).value(), "about:newtab"_string);
    EXPECT_EQ(candidates->at(1).as_object().get_string("sourceUrl"sv).value(), "https://other.example.co.uk/page"_string);
    EXPECT_EQ(candidates->at(2).as_object().get_string("sourceUrl"sv).value(), "https://www.example.co.uk/page"_string);

    auto rename_request = MUST(JsonValue::from_string(R"({
        "operation":"rename",
        "candidates":[{
            "url":"https://www.example.co.uk/files/item.jpeg",
            "viewId":101,
            "sourceUrl":"https://www.example.co.uk/page",
            "referrer":"https://cdn.other.co.uk/path/ref-source.png"
        }],
        "mask":"*domain*_*refdomain*_*refname*.*refext*"
    })"sv));
    auto renamed = MUST(Web::Downloads::plan(rename_request));
    auto files = renamed.as_object().get_array("files"sv);
    EXPECT(files.has_value());
    if (files.has_value()) {
        auto const& file = files->at(0).as_object();
        EXPECT_EQ(file.get_string("relativePath"sv), "example.co.uk_other.co.uk_ref-source.png"_string);
        EXPECT_EQ(file.get_u64("viewId"sv).value_or(0), 101u);
        EXPECT_EQ(file.get_string("sourceUrl"sv).value(), "https://www.example.co.uk/page"_string);
        EXPECT_EQ(file.get_string("referrer"sv).value(), "https://cdn.other.co.uk/path/ref-source.png"_string);
    }
}

TEST_CASE(download_planner_reports_invalid_input_as_json_without_aborting)
{
    auto malformed_range = MUST(JsonValue::from_string(R"({"operation":"expand","text":"https://example.test/[a:z:-2147483648]"})"sv));
    auto range_result = MUST(Web::Downloads::plan(malformed_range));
    EXPECT_EQ(range_result.as_object().get_bool("ok"sv).value_or(true), false);
    EXPECT(range_result.as_object().get_string("error"sv).has_value());

    auto unsupported_operation = MUST(JsonValue::from_string(R"({"operation":"futureOperation"})"sv));
    auto unknown_result = MUST(Web::Downloads::plan(unsupported_operation));
    EXPECT_EQ(unknown_result.as_object().get_bool("ok"sv).value_or(true), false);

    JsonObject oversized_request;
    oversized_request.set("operation"sv, "importMetadata"sv);
    oversized_request.set("format"sv, "text"sv);
    oversized_request.set("data"sv, MUST(String::repeated('x', 8 * 1024 * 1024 + 1)));
    EXPECT(Web::Downloads::plan(JsonValue(move(oversized_request))).is_error());
}
