/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>

using namespace Web;

TEST_CASE(specificity_and_noop_attribution)
{
    DynamicContentBlockingRules rules;
    auto imported = MUST(rules.replace_rules("* * * block\nexample.com * 3p-script noop\n"sv));
    EXPECT(imported.diagnostics.is_empty());
    auto decision = rules.evaluate("https://example.com/"sv, "https://cdn.other.test/a.js"sv, "script"sv);
    EXPECT_EQ(decision.action, DynamicBlockingAction::Noop);
    EXPECT(decision.matched_rule.has_value());
    EXPECT_EQ(decision.matched_rule->source_host, "example.com"_string);
}

TEST_CASE(destination_rules_and_allow_decision)
{
    DynamicContentBlockingRules rules;
    MUST(rules.replace_rules("* * image block\nexample.com ads.test * allow\n"sv));
    auto destination_override = rules.evaluate("https://example.com/"sv, "https://ads.test/pixel"sv, "image"sv);
    EXPECT_EQ(destination_override.action, DynamicBlockingAction::Allow);
    auto generic = rules.evaluate("https://example.com/"sv, "https://img.test/pixel"sv, "image"sv);
    EXPECT_EQ(generic.action, DynamicBlockingAction::Block);
}

TEST_CASE(registrable_domain_party_and_ip_exactness)
{
    DynamicContentBlockingRules rules;
    MUST(rules.replace_rules("* * 3p block\n* * 1p-script allow\n"sv));
    EXPECT_EQ(rules.evaluate("https://a.example.co.uk/"sv, "https://b.example.co.uk/x"sv, "script"sv).action, DynamicBlockingAction::Allow);
    EXPECT_EQ(rules.evaluate("https://192.0.2.1/"sv, "https://192.0.2.2/"sv, "image"sv).action, DynamicBlockingAction::Block);
    MUST(rules.set_rule("192.0.2.1"sv, "*"sv, "3p"sv, DynamicBlockingAction::Allow));
    EXPECT_EQ(rules.evaluate("https://192.0.2.1/"sv, "https://192.0.2.2/"sv, "image"sv).action, DynamicBlockingAction::Allow);
}

TEST_CASE(localhost_party_fallback_and_websocket_destination)
{
    DynamicContentBlockingRules rules;
    MUST(rules.replace_rules("* * 3p block\n* * 1p-script allow\n* sockets.test * allow\n* * image noop\n"sv));
    EXPECT_EQ(rules.evaluate("http://localhost/"sv, "http://localhost/a"sv, "script"sv).action, DynamicBlockingAction::Allow);
    EXPECT_EQ(rules.evaluate("http://localhost/"sv, "http://other.localhost/a"sv, "script"sv).action, DynamicBlockingAction::Allow);
    EXPECT_EQ(rules.evaluate("http://localhost/"sv, "https://remote.test/a"sv, "image"sv).action, DynamicBlockingAction::Block);
    EXPECT_EQ(rules.evaluate(""sv, "wss://sockets.test/path"sv, "websocket"sv).action, DynamicBlockingAction::Allow);
    EXPECT_EQ(rules.evaluate(""sv, "https://ordinary.test/pixel"sv, "image"sv).action, DynamicBlockingAction::Noop);
}

TEST_CASE(websocket_type_specific_rules_are_parsed_exported_and_do_not_affect_other_types)
{
    DynamicContentBlockingRules rules;
    auto imported = MUST(rules.replace_rules("* * * allow\n* * websocket block\n"sv));
    EXPECT(imported.diagnostics.is_empty());
    EXPECT_EQ(rules.export_rules(), "* * * allow\n* * websocket block\n"_string);
    EXPECT_EQ(rules.evaluate("https://page.test/"sv, "wss://sockets.test/path"sv, "websocket"sv).action, DynamicBlockingAction::Block);
    EXPECT_EQ(rules.evaluate("https://page.test/"sv, "https://sockets.test/image.png"sv, "image"sv).action, DynamicBlockingAction::Allow);

    MUST(rules.set_rule("*"sv, "*"sv, "websocket"sv, DynamicBlockingAction::Allow));
    EXPECT_EQ(rules.evaluate("https://page.test/"sv, "ws://sockets.test/path"sv, "websocket"sv).action, DynamicBlockingAction::Allow);
    EXPECT_EQ(rules.evaluate("https://page.test/"sv, "https://sockets.test/image.png"sv, "image"sv).action, DynamicBlockingAction::Allow);

    MUST(rules.set_rule("*"sv, "*"sv, "websocket"sv, DynamicBlockingAction::Noop));
    auto noop = rules.evaluate("https://page.test/"sv, "wss://sockets.test/path"sv, "websocket"sv);
    EXPECT_EQ(noop.action, DynamicBlockingAction::Noop);
    EXPECT(noop.matched_rule.has_value());
    EXPECT_EQ(noop.matched_rule->type, "websocket"_string);
    EXPECT_EQ(rules.evaluate("https://page.test/"sv, "https://sockets.test/image.png"sv, "image"sv).action, DynamicBlockingAction::Allow);

    auto third_party_precedence = MUST(rules.replace_rules("* * * allow\n* * 3p block\n* * websocket noop\n"sv));
    EXPECT(third_party_precedence.diagnostics.is_empty());
    EXPECT_EQ(rules.evaluate("https://page.test/"sv, "wss://other.test/path"sv, "websocket"sv).action, DynamicBlockingAction::Block);
    EXPECT_EQ(rules.evaluate("https://page.test/"sv, "wss://page.test/path"sv, "websocket"sv).action, DynamicBlockingAction::Noop);
}

TEST_CASE(invalid_actions_hosts_and_diagnostic_count_are_bounded)
{
    DynamicContentBlockingRules rules;
    MUST(rules.replace_rules("* * image block\n"sv));
    EXPECT(rules.set_rule("*"sv, "*"sv, "image"sv, static_cast<DynamicBlockingAction>(99)).is_error());
    auto invalid_host = MUST(rules.replace_rules("bad*host * * block\n"sv));
    EXPECT_EQ(invalid_host.diagnostics.size(), 1u);
    EXPECT_EQ(rules.evaluate("https://a.test/"sv, "https://b.test/"sv, "image"sv).action, DynamicBlockingAction::Block);

    StringBuilder malformed;
    for (size_t i = 0; i < 600; ++i)
        malformed.append("invalid line\n"sv);
    auto rejected = MUST(rules.replace_rules(malformed.string_view()));
    EXPECT_EQ(rejected.diagnostics.size(), 512u);
    EXPECT(rejected.diagnostics.last().message.contains("truncated"sv));
    EXPECT_EQ(rules.rule_count(), 1u);
}

TEST_CASE(invalid_import_is_atomic_and_exports_stably)
{
    DynamicContentBlockingRules rules;
    MUST(rules.replace_rules("z.test * * allow\na.test * image block\n"sv));
    auto before = rules.export_rules();
    auto rejected = MUST(rules.replace_rules("a.test * image block\na.test ads.test image block\n"sv));
    EXPECT_EQ(rejected.diagnostics.size(), 1u);
    EXPECT_EQ(rules.export_rules(), before);
    EXPECT_EQ(before, "a.test * image block\nz.test * * allow\n"_string);
}

TEST_CASE(working_copy_commit_and_revert_never_fall_back)
{
    DynamicContentBlockingRules rules;
    MUST(rules.replace_rules("* * image block\n"sv));
    EXPECT(MUST(rules.remove_rule("*"sv, "*"sv, "image"sv)));
    EXPECT_EQ(rules.evaluate("https://a.test/"sv, "https://b.test/"sv, "image"sv).action, DynamicBlockingAction::Noop);
    MUST(rules.revert());
    EXPECT_EQ(rules.evaluate("https://a.test/"sv, "https://b.test/"sv, "image"sv).action, DynamicBlockingAction::Block);
    MUST(rules.set_rule("*"sv, "*"sv, "image"sv, DynamicBlockingAction::Allow));
    MUST(rules.commit());
    MUST(rules.revert());
    EXPECT_EQ(rules.evaluate("https://a.test/"sv, "https://b.test/"sv, "image"sv).action, DynamicBlockingAction::Allow);
}

TEST_CASE(last_duplicate_rule_wins_for_block_allow_and_noop)
{
    DynamicContentBlockingRules rules;
    auto imported = MUST(rules.replace_rules(
        "# preserved comment\n"
        "source.test destination.test * block\n"
        "source.test destination.test * allow\n"sv));
    EXPECT(imported.diagnostics.is_empty());
    EXPECT_EQ(rules.rule_count(), 1u);
    EXPECT_EQ(rules.evaluate("https://source.test/"sv, "https://destination.test/pixel"sv, "image"sv).action, DynamicBlockingAction::Allow);

    auto noop = MUST(rules.replace_rules(
        "# preserved comment\n"
        "source.test destination.test * allow\n"
        "source.test destination.test * noop\n"sv));
    EXPECT(noop.diagnostics.is_empty());
    EXPECT_EQ(rules.rule_count(), 1u);
    EXPECT_EQ(rules.evaluate("https://source.test/"sv, "https://destination.test/pixel"sv, "image"sv).action, DynamicBlockingAction::Noop);
}
