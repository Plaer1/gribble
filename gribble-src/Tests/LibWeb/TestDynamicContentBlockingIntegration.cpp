/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibFetch/Loader/ContentBlocker.h>

namespace Web {

static URL::URL integration_url(StringView text)
{
    auto parsed = URL::Parser::basic_parse(text);
    EXPECT(parsed.has_value());
    return parsed.release_value();
}

static constexpr auto empty_pack = R"({"version":1,"resources":[]})"sv;

static void set_policy(ContentBlocker& blocker, StringView static_rules, StringView dynamic_rules)
{
    MUST(blocker.set_policy_from_bytes(static_rules.bytes(), empty_pack.bytes(), dynamic_rules.bytes()));
}

TEST_CASE(dynamic_actions_combine_with_static_network_rules)
{
    auto& blocker = ContentBlocker::the();
    auto source = integration_url("https://page.example/"sv);
    auto destination = integration_url("https://ads.example/pixel.png"sv);

    set_policy(blocker, "||ads.example^$image"sv, "page.example * image allow"sv);
    auto allowed = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(allowed.valid);
    EXPECT(!allowed.should_block);
    EXPECT_EQ(allowed.dynamic_action, DynamicBlockingAction::Allow);
    EXPECT(allowed.matched_dynamic_rule.has_value());
    EXPECT(!blocker.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "GET"sv));

    set_policy(blocker, "||ads.example^$image"sv, "page.example * image noop"sv);
    auto noop = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(noop.valid);
    EXPECT(noop.should_block);
    EXPECT_EQ(noop.dynamic_action, DynamicBlockingAction::Noop);
    EXPECT(noop.matched_dynamic_rule.has_value());

    set_policy(blocker, "@@||ads.example^$image"sv, "* ads.example * block"sv);
    auto blocked = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(blocked.valid);
    EXPECT(blocked.should_block);
    EXPECT_EQ(blocked.dynamic_action, DynamicBlockingAction::Block);
    EXPECT(blocked.matched_dynamic_rule.has_value());
    EXPECT(blocker.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "GET"sv));
}

TEST_CASE(invalid_dynamic_policy_snapshot_preserves_rules_and_generation)
{
    auto& blocker = ContentBlocker::the();
    auto source = integration_url("https://page.example/"sv);
    auto destination = integration_url("https://ads.example/pixel.png"sv);
    set_policy(blocker, "||ads.example^$image"sv, "page.example * image allow"sv);

    auto previous_generation = blocker.generation();
    auto previous_decision = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT_EQ(previous_decision.dynamic_action, DynamicBlockingAction::Allow);

    auto invalid_dynamic_rules = "* * video block"sv;
    EXPECT(blocker.set_policy_from_bytes("@@||ads.example^$image"sv.bytes(), empty_pack.bytes(), invalid_dynamic_rules.bytes()).is_error());
    EXPECT_EQ(blocker.generation(), previous_generation);

    auto after_rejection = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT_EQ(after_rejection.generation, previous_generation);
    EXPECT_EQ(after_rejection.dynamic_action, DynamicBlockingAction::Allow);
    EXPECT(!after_rejection.should_block);
}

TEST_CASE(static_only_replacement_clears_dynamic_policy_and_advances_one_generation)
{
    auto& blocker = ContentBlocker::the();
    auto source = integration_url("https://page.example/"sv);
    auto destination = integration_url("https://ads.example/pixel.png"sv);
    set_policy(blocker, "||ads.example^$image"sv, "page.example * image allow"sv);
    auto before = blocker.generation();
    EXPECT_EQ(blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv).dynamic_action, DynamicBlockingAction::Allow);

    MUST(blocker.set_rules_and_resource_pack_from_bytes("||ads.example^$image"sv.bytes(), empty_pack.bytes()));
    EXPECT_EQ(blocker.generation(), before + 1);
    auto after = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT_EQ(after.generation, before + 1);
    EXPECT_EQ(after.dynamic_action, DynamicBlockingAction::Noop);
    EXPECT(after.should_block);
}

TEST_CASE(dynamic_allow_bypasses_static_document_csp)
{
    auto& blocker = ContentBlocker::the();
    auto source = integration_url("https://page.example/"sv);
    auto destination = integration_url("https://csp.example/page"sv);
    auto static_rules = "||csp.example^$csp=script-src 'none'"sv;

    set_policy(blocker, static_rules, "page.example csp.example * allow"sv);
    EXPECT(blocker.query_document_csp(destination, source, "GET"sv, ContentBlocker::ResourceType::Document).is_empty());

    set_policy(blocker, static_rules, "page.example csp.example * noop"sv);
    EXPECT(!blocker.query_document_csp(destination, source, "GET"sv, ContentBlocker::ResourceType::Document).is_empty());
    EXPECT(blocker.query_document_csp(destination, source, "GET"sv, ContentBlocker::ResourceType::Script).is_empty());

    set_policy(blocker, static_rules, "page.example csp.example * block"sv);
    EXPECT(blocker.query_document_csp(destination, source, "GET"sv, ContentBlocker::ResourceType::Document).is_empty());
}

TEST_CASE(dynamic_only_snapshot_counts_as_rules)
{
    auto& blocker = ContentBlocker::the();
    set_policy(blocker, {}, {});
    set_policy(blocker, {}, "page.example * image block"sv);
    EXPECT(blocker.has_rules());
    auto decision = blocker.query(
        integration_url("https://ads.example/pixel.png"sv),
        integration_url("https://page.example/"sv),
        ContentBlocker::ResourceType::Image,
        "GET"sv);
    EXPECT(decision.valid);
    EXPECT(decision.should_block);
    EXPECT_EQ(decision.dynamic_action, DynamicBlockingAction::Block);
}

TEST_CASE(dynamic_only_policy_replaces_an_empty_static_snapshot)
{
    auto& blocker = ContentBlocker::the();
    set_policy(blocker, {}, {});
    auto before = blocker.generation();
    set_policy(blocker, {}, "page.example * image allow"sv);

    EXPECT_EQ(blocker.generation(), before + 1);
    EXPECT(blocker.has_rules());
    auto decision = blocker.query(
        integration_url("https://ads.example/pixel.png"sv),
        integration_url("https://page.example/"sv),
        ContentBlocker::ResourceType::Image,
        "GET"sv);
    EXPECT(decision.valid);
    EXPECT(!decision.should_block);
    EXPECT_EQ(decision.dynamic_action, DynamicBlockingAction::Allow);
}

}
