/*
 * Copyright (c) 2025, Tim Ledbetter <tim.ledbetter@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWeb/Loader/ContentBlocker.h>
#include <LibWeb/Loader/CspPolicyDecoder.h>
#include <LibWebCommon/Loader/ContentBlockingSourceBundle.h>

namespace Web {

static ContentBlocker& make_blocker(Vector<String> rules)
{
    auto& blocker = ContentBlocker::the();
    MUST(blocker.set_patterns(rules));
    return blocker;
}

static URL::URL url(StringView string)
{
    auto result = URL::Parser::basic_parse(string);
    EXPECT(result.has_value());
    return result.release_value();
}

TEST_CASE(content_blocker_source_bundle_preserves_cross_source_precedence_and_last_good)
{
    using namespace ContentBlocking;

    auto& blocker = ContentBlocker::the();
    auto empty_pack = R"json({"version":1,"resources":[]})json"_string;
    auto empty_dynamic = ""_string;
    auto target = url("https://ads.example/pixel"sv);
    auto source = url("https://site.example/"sv);

    auto make_bundle = [](ReadonlySpan<SourceDescriptor> descriptors, ReadonlySpan<StringView> rules) -> Core::AnonymousBuffer {
        VERIFY(descriptors.size() == rules.size());
        auto writer = MUST(SourceBundleWriter::create(descriptors));
        for (size_t index = 0; index < rules.size(); ++index) {
            rules[index].bytes().copy_to(writer.writable_rules(index));
            MUST(writer.mark_source_written(index));
        }
        return MUST(writer.finish());
    };

    Array<SourceDescriptor, 2> descriptors;
    descriptors[0].id[0] = 1;
    descriptors[0].kind = SourceKind::CatalogList;
    descriptors[0].trust_tier = TrustTier::Ordinary;
    descriptors[0].rule_bytes = "||ads.example^"sv.bytes().size();
    descriptors[1].id[0] = 2;
    descriptors[1].kind = SourceKind::CustomRules;
    descriptors[1].trust_tier = TrustTier::Ordinary;
    descriptors[1].rule_bytes = "@@||ads.example^"sv.bytes().size();
    Array<StringView, 2> split_rules { "||ads.example^"sv, "@@||ads.example^"sv };
    auto bundle = make_bundle(descriptors, split_rules);
    MUST(blocker.set_policy_from_source_bundle(bundle.bytes(), empty_pack.bytes(), empty_dynamic.bytes()));
    EXPECT(!blocker.query(target, source, ContentBlocker::ResourceType::Image, "GET"sv).should_block);

    Array<SourceDescriptor, 1> blocking_descriptor;
    blocking_descriptor[0] = descriptors[0];
    Array<StringView, 1> blocking_rule { "||ads.example^"sv };
    auto blocking_bundle = make_bundle(blocking_descriptor, blocking_rule);
    MUST(blocker.set_policy_from_source_bundle(blocking_bundle.bytes(), empty_pack.bytes(), empty_dynamic.bytes()));
    EXPECT(blocker.query(target, source, ContentBlocker::ResourceType::Image, "GET"sv).should_block);
    auto accepted_generation = blocker.generation();

    auto malformed = MUST(ByteBuffer::copy(blocking_bundle.bytes()));
    malformed.bytes()[4]++;
    EXPECT(blocker.set_policy_from_source_bundle(malformed.bytes(), empty_pack.bytes(), empty_dynamic.bytes()).is_error());
    EXPECT_EQ(blocker.generation(), accepted_generation);
    EXPECT(blocker.query(target, source, ContentBlocker::ResourceType::Image, "GET"sv).should_block);

    auto empty_rules = ""_string;
    MUST(blocker.set_policy_from_bytes(empty_rules.bytes(), empty_pack.bytes(), empty_dynamic.bytes()));
}

static ContentBlocker::BoundNetworkDecision query_original_bound(ContentBlocker& blocker, URL::URL const& request_url, URL::URL const& source_url, URL::URL const& document_url, ContentBlocker::ResourceType type = ContentBlocker::ResourceType::Image, StringView method = "GET"sv, bool document_is_authoritative = true, u64 document_token = 1, u64 document_epoch = 1)
{
    return blocker.query_bound(request_url, source_url, document_url, document_is_authoritative, document_token, document_epoch, type, method);
}

static ContentBlocker::CnameAliasQueryResult query_alias_bound(ContentBlocker& blocker, ContentBlocker::BoundNetworkDecision const& original, URL::URL const& candidate_url, u64 current_document_token = 1, u64 current_document_epoch = 1, size_t chain_member_count = 1, bool chain_is_complete = true)
{
    auto candidate_host = candidate_url.host();
    if (!candidate_host.has_value())
        return {};
    return blocker.query_cname_alias(original, candidate_host.value(), chain_member_count, chain_is_complete, current_document_token, current_document_epoch);
}

TEST_CASE(procedural_snapshot_status_crosses_the_rust_ffi)
{
    auto& blocker = ContentBlocker::the();
    Vector<String> overflow_rules;
    for (size_t index = 0; index < 4097; ++index)
        overflow_rules.append("example.com#@?#.unmatched:has-text(x)"_string);

    MUST(blocker.set_patterns(overflow_rules));
    EXPECT(blocker.procedural_cosmetic_snapshot_incomplete());

    Vector<String> bounded_rules;
    bounded_rules.append("example.com#@?#.unmatched:has-text(x)"_string);
    MUST(blocker.set_patterns(bounded_rules));
    EXPECT(!blocker.procedural_cosmetic_snapshot_incomplete());

    Vector<String> empty_rules;
    MUST(blocker.set_patterns(empty_rules));
}

TEST_CASE(static_popup_rules_are_scoped_to_popup_requests_and_keep_exception_precedence)
{
    auto& blocker = ContentBlocker::the();
    auto empty_pack = R"json({"version":1,"resources":[]})json"_string;
    auto target = url("https://ads.example/opened"sv);
    auto source = url("https://site.example/page"sv);

    StringView static_rules = "||ads.example^$popup\n@@||ads.example^$popup"sv;
    auto dynamic_rules = "* * * block"_string;
    MUST(blocker.set_policy_from_bytes(static_rules.bytes(), empty_pack.bytes(), dynamic_rules.bytes(), false));
    EXPECT(!blocker.matches_static_filter(target, source, ContentBlocker::ResourceType::Popup, "GET"sv));
    EXPECT(blocker.query(target, source, ContentBlocker::ResourceType::Popup, "GET"sv).should_block);

    static_rules = "||ads.example^$popup"sv;
    dynamic_rules = ""_string;
    MUST(blocker.set_policy_from_bytes(static_rules.bytes(), empty_pack.bytes(), dynamic_rules.bytes(), false));
    EXPECT(blocker.matches_static_filter(target, source, ContentBlocker::ResourceType::Popup, "GET"sv));
    EXPECT(!blocker.matches_static_filter(target, source, ContentBlocker::ResourceType::Image, "GET"sv));

    static_rules = "||ads.example^$popup,important\n@@||ads.example^$popup"sv;
    MUST(blocker.set_policy_from_bytes(static_rules.bytes(), empty_pack.bytes(), dynamic_rules.bytes(), false));
    EXPECT(blocker.matches_static_filter(target, source, ContentBlocker::ResourceType::Popup, "GET"sv));
}

TEST_CASE(social_embed_tag_activation_is_reviewed_explicit_and_atomic)
{
    auto& blocker = ContentBlocker::the();
    auto empty_pack = R"json({"version":1,"resources":[]})json"_string;
    auto empty_dynamic = ""_string;
    auto rules = "||social.example^$image\n@@||social.example^$image,tag=fb-embeds"_string;
    auto target = url("https://social.example/embed"sv);
    auto source = url("https://page.example/"sv);
    constexpr u8 facebook = static_cast<u8>(WebView::ContentBlockerSocialEmbedTag::Facebook);

    MUST(blocker.set_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic.bytes(), false, 0));
    auto disabled_generation = blocker.generation();
    EXPECT(blocker.query(target, source, ContentBlocker::ResourceType::Image, "GET"sv).should_block);
    EXPECT_EQ(blocker.active_social_embed_tag_mask(), 0);
    MUST(blocker.validate_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic.bytes(), false, facebook));
    EXPECT_EQ(blocker.generation(), disabled_generation);
    EXPECT_EQ(blocker.active_social_embed_tag_mask(), 0);
    EXPECT(blocker.query(target, source, ContentBlocker::ResourceType::Image, "GET"sv).should_block);

    MUST(blocker.set_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic.bytes(), false, facebook));
    auto enabled_generation = blocker.generation();
    EXPECT(enabled_generation > disabled_generation);
    EXPECT(!blocker.query(target, source, ContentBlocker::ResourceType::Image, "GET"sv).should_block);
    EXPECT_EQ(blocker.active_social_embed_tag_mask(), facebook);

    EXPECT(blocker.set_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic.bytes(), false, 0b1000).is_error());
    EXPECT_EQ(blocker.generation(), enabled_generation);
    EXPECT_EQ(blocker.active_social_embed_tag_mask(), facebook);
    EXPECT(!blocker.query(target, source, ContentBlocker::ResourceType::Image, "GET"sv).should_block);

    auto empty_rules = ""_string;
    MUST(blocker.set_policy_from_bytes(empty_rules.bytes(), empty_pack.bytes(), empty_dynamic.bytes(), false, 0));
}

TEST_CASE(empty_pattern_list)
{
    auto& blocker = make_blocker({});

    EXPECT(!blocker.is_filtered(url("https://anything.com"sv)));
    EXPECT(!blocker.is_filtered(url("data:text/plain,hi"sv)));
}

TEST_CASE(basic_blocking)
{
    Vector<String> rules = {
        "||ads.example.com^"_string,
        "/banner.js"_string,
    };

    auto& blocker = make_blocker(move(rules));
    auto source_url = url("https://example.com/"sv);

    EXPECT(blocker.is_filtered(url("https://ads.example.com/script.js"sv), source_url, ContentBlocker::ResourceType::Script));
    EXPECT(blocker.is_filtered(url("https://static.example.com/banner.js"sv), source_url, ContentBlocker::ResourceType::Script));
    EXPECT(!blocker.is_filtered(url("https://example.com/page.html"sv), source_url, ContentBlocker::ResourceType::Document));
}

TEST_CASE(static_match_and_exception_metadata_is_typed)
{
    auto& blocker = make_blocker({
        "||ads.example^$script"_string,
        "@@||ads.example/ok.js^$script"_string,
    });
    auto source = url("https://page.example/"sv);
    auto blocked = blocker.query(url("https://ads.example/ad.js"sv), source, ContentBlocker::ResourceType::Script, "GET"sv);
    EXPECT(blocked.valid);
    EXPECT(blocked.should_block);
    EXPECT(blocked.static_filter_matched);
    EXPECT(!blocked.static_exception_matched);

    auto allowed = blocker.query(url("https://ads.example/ok.js"sv), source, ContentBlocker::ResourceType::Script, "GET"sv);
    EXPECT(allowed.valid);
    EXPECT(!allowed.should_block);
    EXPECT(allowed.static_filter_matched);
    EXPECT(allowed.static_exception_matched);

    String rules = "||ads.example^$script\n@@||ads.example/ok.js^$script"_string;
    String empty_pack = R"({"version":1,"resources":[]})"_string;
    String empty_dynamic = ""_string;
    MUST(blocker.set_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic.bytes(), true));
    auto debug_enabled = blocker.query(url("https://ads.example/ok.js"sv), source, ContentBlocker::ResourceType::Script, "GET"sv);
    EXPECT(debug_enabled.static_filter_matched);
    EXPECT(debug_enabled.static_exception_matched);
    EXPECT(debug_enabled.matched_filter.contains("||ads.example^"sv));
    EXPECT(debug_enabled.matched_exception.contains("@@||ads.example/ok.js^"sv));
}

TEST_CASE(static_denyallow_uses_destination_host_and_source_domain_scope)
{
    auto& blocker = make_blocker({
        "ad.js$domain=publisher.test,denyallow=trusted.test|cdn.publisher.test"_string,
    });
    auto source = url("https://publisher.test/page"sv);
    auto destination = url("https://ads.test/ad.js"sv);
    EXPECT(blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto child_source = url("https://sub.publisher.test/page"sv);
    EXPECT(blocker.query(destination, child_source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto unrelated_source = url("https://other.test/page"sv);
    EXPECT(!blocker.query(destination, unrelated_source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto allowed_destination = url("https://x.cdn.publisher.test/ad.js"sv);
    EXPECT(!blocker.query(allowed_destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto near_match_destination = url("https://nottrusted.test/ad.js"sv);
    EXPECT(blocker.query(near_match_destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(static_source_entity_domain_uses_psl_and_entity_suffix_matching)
{
    auto& blocker = make_blocker({
        "ad.js$domain=example.*"_string,
        "child.js$domain=www.example.*"_string,
        "excluded.js$domain=~example.*"_string,
        "uk.js$domain=b.*"_string,
        "ipv4.js$domain=127.*"_string,
    });
    auto destination = url("https://ads.test/ad.js"sv);
    EXPECT(blocker.query(destination, url("https://example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(destination, url("https://www.example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(destination, url("https://notexample.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(destination, url("https://other.test/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    EXPECT(!blocker.query(url("https://ads.test/child.js"sv), url("https://example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://ads.test/child.js"sv), url("https://a.www.example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://ads.test/child.js"sv), url("https://cdn.example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    EXPECT(!blocker.query(url("https://ads.test/excluded.js"sv), url("https://www.example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://ads.test/excluded.js"sv), url("https://other.test/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://ads.test/excluded.js"sv), url("about:blank"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    EXPECT(blocker.query(url("https://ads.test/uk.js"sv), url("https://a.b.co.uk/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://ads.test/uk.js"sv), url("https://a.co.uk/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://ads.test/ipv4.js"sv), url("https://127.0.0.1/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto& exception_precedence = make_blocker({
        "ad.js$domain=example.*"_string,
        "@@ad.js$domain=www.example.*"_string,
    });
    EXPECT(!exception_precedence.query(url("https://ads.test/ad.js"sv), url("https://www.example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(exception_precedence.query(url("https://ads.test/ad.js"sv), url("https://example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto& important_precedence = make_blocker({
        "ad.js$domain=example.*,important"_string,
        "@@ad.js$domain=www.example.*"_string,
    });
    EXPECT(important_precedence.query(url("https://ads.test/ad.js"sv), url("https://www.example.com/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(denyallow_composes_with_to)
{
    auto& blocker = make_blocker({
        "ad.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test"_string,
        "multi.js$domain=publisher.test,to=ads.test|trusted.test|blocked.test,denyallow=trusted.test|blocked.test"_string,
        "important.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test,important\n@@important.js"_string,
    });
    auto source = url("https://publisher.test/page"sv);
    EXPECT(blocker.query(url("https://ads.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://trusted.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://else.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://ads.test/ad.js"sv), url("https://other.test/page"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://ads.test/multi.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://sub.blocked.test/multi.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://ads.test/important.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://trusted.test/important.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(static_to_matches_destination_host_and_negated_entries)
{
    auto& blocker = make_blocker({
        "ad.js$to=ads.test|cdn.test"_string,
        "other.js$to=~trusted.test|~blocked.test"_string,
        "mixed.js$to=ads.test|~trusted.test"_string,
        "scoped.js$domain=publisher.test,to=ads.test"_string,
    });
    auto source = url("https://source.test/page"sv);
    EXPECT(blocker.query(url("https://sub.ads.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://cdn.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://notads.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    EXPECT(blocker.query(url("https://other.test/other.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://sub.trusted.test/other.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://nottrusted.test/other.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    EXPECT(blocker.query(url("https://sub.ads.test/mixed.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://trusted.test/mixed.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://else.test/mixed.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto publisher = url("https://sub.publisher.test/page"sv);
    EXPECT(blocker.query(url("https://ads.test/scoped.js"sv), publisher, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://other.test/scoped.js"sv), publisher, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://ads.test/scoped.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(static_to_idn_and_ip_hosts_are_canonical_and_ip_matches_are_exact)
{
    auto& blocker = make_blocker({ "ad.js$to=bücher.test|192.0.2.1|[2001:db8::1]"_string });
    auto source = url("https://source.test/page"sv);
    EXPECT(blocker.query(url("https://xn--bcher-kva.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://192.0.2.1/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://192.0.2.10/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://[2001:db8::1]/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://[2001:db8::10]/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(static_to_entity_uses_destination_public_suffix)
{
    auto& blocker = make_blocker({
        "entity.js$to=example.*|~cdn.example.com"_string,
        "ip-entity.js$to=127.*"_string,
        "exception.js$to=example.*"_string,
        "@@exception.js$to=example.*"_string,
        "important.js$to=example.*,important"_string,
        "@@important.js$to=example.*"_string,
    });
    auto source = url("https://source.test/page"sv);
    EXPECT(blocker.query(url("https://shop.example.co.uk/entity.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://cdn.example.com/entity.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://other.test/entity.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://127.0.0.1/ip-entity.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://192.0.2.1/ip-entity.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!blocker.query(url("https://shop.example.com/exception.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(blocker.query(url("https://shop.example.com/important.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(static_to_preserves_exception_and_important_precedence)
{
    auto& ordinary = make_blocker({
        "ad.js$to=ads.test"_string,
        "@@ad.js$to=ads.test"_string,
    });
    auto source = url("https://source.test/page"sv);
    EXPECT(!ordinary.query(url("https://ads.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!ordinary.query(url("https://else.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);

    auto& important = make_blocker({
        "ad.js$to=ads.test,important"_string,
        "@@ad.js$to=ads.test"_string,
    });
    EXPECT(important.query(url("https://ads.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
    EXPECT(!important.query(url("https://else.test/ad.js"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(static_to_rejects_unsupported_forms)
{
    auto& blocker = make_blocker({
        "one.js$~to=ads.test"_string,
        "two.js$to="_string,
        "three.js$to=ads.test|"_string,
        "four.js$to=.*"_string,
        "five.js$to=/ads\\.test/"_string,
        "six.js$to=.ads.test"_string,
        "seven.js$to=ads.test."_string,
        "eight.js$to=ads.test,to=cdn.test"_string,
    });
    auto source = url("https://source.test/page"sv);
    for (auto request : { "https://ads.test/one.js"sv, "https://ads.test/two.js"sv, "https://ads.test/three.js"sv, "https://ads.test/four.js"sv, "https://ads.test/five.js"sv, "https://ads.test/six.js"sv, "https://ads.test/seven.js"sv, "https://ads.test/eight.js"sv })
        EXPECT(!blocker.query(url(request), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).should_block);
}

TEST_CASE(cname_alias_eligibility_requires_a_valid_original_no_match)
{
    ContentBlocker::NetworkDecision original_no_match;
    original_no_match.valid = true;
    EXPECT(ContentBlocker::is_eligible_for_cname_alias_check(original_no_match));

    auto ineligible = original_no_match;
    ineligible.valid = false;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.should_block = true;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.important = true;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.static_filter_matched = true;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.static_exception_matched = true;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.has_redirect_action = true;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.has_rewrite_action = true;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.dynamic_action = DynamicBlockingAction::Allow;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));

    ineligible = original_no_match;
    ineligible.dynamic_action = DynamicBlockingAction::Block;
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(ineligible));
}

TEST_CASE(cname_alias_eligibility_uses_real_typed_decisions_with_debug_off)
{
    auto& blocker = ContentBlocker::the();
    auto source = url("https://page.example/"sv);
    auto empty_pack = R"({"version":1,"resources":[]})"sv;
    auto static_rules = "||ads.example^$image\n@@||ads.example/allowed.png^$image"sv;
    MUST(blocker.set_policy_from_bytes(static_rules.bytes(), empty_pack.bytes(), ""sv.bytes(), false));
    EXPECT(!blocker.debug_attribution_enabled());

    auto no_match = blocker.query(url("https://cdn.example/pixel.png"sv), source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(no_match.valid);
    EXPECT(!no_match.static_filter_matched);
    EXPECT(!no_match.static_exception_matched);
    EXPECT(no_match.matched_filter.is_empty());
    EXPECT(no_match.matched_exception.is_empty());
    EXPECT(ContentBlocker::is_eligible_for_cname_alias_check(no_match));

    auto static_block = blocker.query(url("https://ads.example/pixel.png"sv), source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(static_block.valid);
    EXPECT(static_block.should_block);
    EXPECT(static_block.static_filter_matched);
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(static_block));

    auto static_exception = blocker.query(url("https://ads.example/allowed.png"sv), source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(static_exception.valid);
    EXPECT(!static_exception.should_block);
    EXPECT(static_exception.static_filter_matched);
    EXPECT(static_exception.static_exception_matched);
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(static_exception));

    // The native dynamic-rule grammar requires destination-specific rules to use type '*'.
    auto dynamic_rules = "page.example allow.example * allow\npage.example block.example * block"sv;
    MUST(blocker.set_policy_from_bytes(static_rules.bytes(), empty_pack.bytes(), dynamic_rules.bytes(), false));
    auto dynamic_allow = blocker.query(url("https://allow.example/pixel.png"sv), source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(dynamic_allow.valid);
    EXPECT_EQ(dynamic_allow.dynamic_action, DynamicBlockingAction::Allow);
    EXPECT(!dynamic_allow.static_filter_matched);
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(dynamic_allow));

    auto dynamic_block = blocker.query(url("https://block.example/pixel.png"sv), source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(dynamic_block.valid);
    EXPECT_EQ(dynamic_block.dynamic_action, DynamicBlockingAction::Block);
    EXPECT(!dynamic_block.static_filter_matched);
    EXPECT(!ContentBlocker::is_eligible_for_cname_alias_check(dynamic_block));
}

TEST_CASE(cname_alias_bound_query_derives_one_authoritative_cross_party_candidate)
{
    auto& blocker = make_blocker({ "||tracker.other.com^$image"_string });
    auto source = url("https://publisher.net/article"sv);
    auto original_url = url("https://assets.example.com/pixel.png"sv);
    auto alias_url = url("https://tracker.other.com/pixel.png"sv);
    auto original = query_original_bound(blocker, original_url, source, source);
    auto alias_query = query_alias_bound(blocker, original, alias_url);
    EXPECT_EQ(alias_query.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    EXPECT(alias_query.bound_decision.has_value());
    if (!alias_query.bound_decision.has_value())
        return;
    auto const& alias = alias_query.bound_decision.value();
    EXPECT_EQ(alias.request_url(), alias_url);
    auto candidate_host_string = alias_url.host().value().serialize();
    EXPECT_EQ(alias.alias_candidate_host(), candidate_host_string.bytes_as_string_view());

    auto decision = blocker.decide_cname_alias(original, alias);
    EXPECT_EQ(decision.outcome, ContentBlocker::CnameAliasOutcome::Block);
    EXPECT_EQ(decision.generation, blocker.generation());
    EXPECT(decision.static_filter_matched);
    EXPECT(!decision.static_exception_matched);

    EXPECT_EQ(query_alias_bound(blocker, original, alias_url, 1, 1, 2, true).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);
    EXPECT_EQ(query_alias_bound(blocker, original, alias_url, 1, 1, 1, false).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);
    auto untrusted_document = query_original_bound(blocker, original_url, source, source, ContentBlocker::ResourceType::Image, "GET"sv, false);
    EXPECT_EQ(query_alias_bound(blocker, untrusted_document, alias_url).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);
}

TEST_CASE(cname_alias_composition_keeps_clean_no_match_and_ordinary_exception)
{
    auto& blocker = make_blocker({
        "||tracker.other.com^$image"_string,
        "@@||tracker.other.com/allowed.png^$image"_string,
    });
    auto source = url("https://publisher.net/article"sv);
    auto original_url = url("https://assets.example.com/pixel.png"sv);
    auto alias_url = url("https://tracker.other.com/pixel.png"sv);
    auto original = query_original_bound(blocker, original_url, source, source);
    EXPECT(!original.decision().static_filter_matched);
    auto no_match_query = query_alias_bound(blocker, original, url("https://safe.other.com/pixel.png"sv));
    EXPECT_EQ(no_match_query.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!no_match_query.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(original, no_match_query.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::ContinueOriginal);

    // A network exception on the alias cannot be injected as an arbitrary result;
    // this case is exercised by a separately query-created candidate below.
    auto exception_request = url("https://assets.example.com/allowed.png"sv);
    auto exception_original = query_original_bound(blocker, exception_request, source, source);
    auto exception_query = query_alias_bound(blocker, exception_original, url("https://tracker.other.com/allowed.png"sv));
    EXPECT_EQ(exception_query.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!exception_query.bound_decision.has_value())
        return;
    EXPECT(exception_query.bound_decision->decision().static_exception_matched);
    auto exception_decision = blocker.decide_cname_alias(exception_original, exception_query.bound_decision.value());
    EXPECT_EQ(exception_decision.outcome, ContentBlocker::CnameAliasOutcome::ContinueOriginal);
    EXPECT(exception_decision.static_exception_matched);
}

TEST_CASE(cname_exception_uses_requesting_frame_document_not_top_level_url)
{
    auto& blocker = make_blocker({
        "||tracker.other.com^$image"_string,
        "@@||publisher.net^$cname"_string,
    });
    auto original_url = url("https://assets.example.com/pixel.png"sv);
    auto alias_url = url("https://tracker.other.com/pixel.png"sv);
    auto top_level_url = url("https://publisher.net/page"sv);
    auto frame_document_url = url("https://frame.example.org/embed"sv);
    auto original = query_original_bound(blocker, original_url, top_level_url, frame_document_url);
    auto alias_query = query_alias_bound(blocker, original, alias_url);
    EXPECT_EQ(alias_query.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!alias_query.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(original, alias_query.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::Block);

    auto top_document_original = query_original_bound(blocker, original_url, top_level_url, top_level_url, ContentBlocker::ResourceType::Image, "GET"sv, true, 2, 1);
    auto top_document_alias = query_alias_bound(blocker, top_document_original, alias_url, 2, 1);
    EXPECT_EQ(top_document_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!top_document_alias.bound_decision.has_value())
        return;
    auto excepted = blocker.decide_cname_alias(top_document_original, top_document_alias.bound_decision.value());
    EXPECT_EQ(excepted.outcome, ContentBlocker::CnameAliasOutcome::ContinueOriginal);
}

TEST_CASE(cname_alias_composition_respects_important_and_stale_generation)
{
    auto& blocker = make_blocker({
        "||tracker.other.com^$image,important"_string,
        "@@||publisher.net^$cname"_string,
    });
    auto source = url("https://publisher.net/article"sv);
    auto original_url = url("https://assets.example.com/pixel.png"sv);
    auto alias_url = url("https://tracker.other.com/pixel.png"sv);
    auto original = query_original_bound(blocker, original_url, source, source);
    auto alias_query = query_alias_bound(blocker, original, alias_url);
    EXPECT_EQ(alias_query.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!alias_query.bound_decision.has_value())
        return;
    auto const& alias = alias_query.bound_decision.value();
    auto important = blocker.decide_cname_alias(original, alias);
    EXPECT_EQ(important.outcome, ContentBlocker::CnameAliasOutcome::Block);
    EXPECT(important.important);

    Vector<String> replacement_patterns { "||other.example^"_string };
    MUST(blocker.set_patterns(replacement_patterns));
    EXPECT_EQ(blocker.decide_cname_alias(original, alias).outcome, ContentBlocker::CnameAliasOutcome::StaleGeneration);
}

TEST_CASE(cname_alias_composition_rejects_same_party_root_and_unknown_host_context)
{
    auto& blocker = make_blocker({ "||tracker.example.com^$image"_string });
    auto source = url("https://publisher.net/article"sv);
    auto original_url = url("https://assets.example.com/pixel.png"sv);
    auto same_party_original = query_original_bound(blocker, original_url, source, source);
    auto same_party_alias = query_alias_bound(blocker, same_party_original, url("https://tracker.example.com/pixel.png"sv));
    EXPECT_EQ(same_party_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!same_party_alias.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(same_party_original, same_party_alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::NotEligible);

    auto root_original_url = url("https://publisher.net/pixel.png"sv);
    auto root_original = query_original_bound(blocker, root_original_url, source, source);
    auto root_alias = query_alias_bound(blocker, root_original, url("https://tracker.other.com/pixel.png"sv));
    EXPECT_EQ(root_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!root_alias.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(root_original, root_alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::NotEligible);

    auto unknown_original = query_original_bound(blocker, url("https://127.0.0.1/pixel.png"sv), source, source);
    auto unknown_alias = query_alias_bound(blocker, unknown_original, url("https://192.0.2.1/pixel.png"sv));
    EXPECT_EQ(unknown_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!unknown_alias.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(unknown_original, unknown_alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);
}

TEST_CASE(cname_alias_composition_only_accepts_host_only_url_changes)
{
    auto& blocker = make_blocker({ "||tracker.other.com^$image"_string });
    auto source = url("https://publisher.net/article"sv);
    auto original_url = url("https://assets.example.com:8443/a?x=1#part"sv);
    auto alias_url = url("https://tracker.other.com:8443/a?x=1#part"sv);
    auto original = query_original_bound(blocker, original_url, source, source);
    auto alias_query = query_alias_bound(blocker, original, alias_url);
    EXPECT_EQ(alias_query.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!alias_query.bound_decision.has_value())
        return;
    auto const& alias = alias_query.bound_decision.value();
    EXPECT_EQ(alias.request_url(), alias_url);
    EXPECT_EQ(alias.request_url().serialize_path(), original.request_url().serialize_path());
    EXPECT_EQ(alias.request_url().query(), original.request_url().query());
    EXPECT_EQ(alias.request_url().fragment(), original.request_url().fragment());
    EXPECT_EQ(alias.request_url().port(), original.request_url().port());
    EXPECT_EQ(blocker.decide_cname_alias(original, alias).outcome, ContentBlocker::CnameAliasOutcome::Block);
}

TEST_CASE(cname_alias_bound_decisions_reject_cross_request_method_type_and_document_pairs)
{
    auto& blocker = make_blocker({ "||tracker.other.com^$image"_string });
    auto source = url("https://publisher.net/article"sv);
    auto document = url("https://publisher.net/article"sv);
    auto original_url = url("https://assets.example.com/pixel.png"sv);
    auto candidate_url = url("https://tracker.other.com/pixel.png"sv);
    auto first_original = query_original_bound(blocker, original_url, source, document, ContentBlocker::ResourceType::Image, "GET"sv, true, 11, 4);
    auto first_alias = query_alias_bound(blocker, first_original, candidate_url, 11, 4);
    EXPECT_EQ(first_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!first_alias.bound_decision.has_value())
        return;

    auto other_url = url("https://assets.example.com/other.png"sv);
    auto other_original = query_original_bound(blocker, other_url, source, document, ContentBlocker::ResourceType::Image, "GET"sv, true, 11, 4);
    auto other_alias = query_alias_bound(blocker, other_original, url("https://tracker.other.com/other.png"sv), 11, 4);
    EXPECT_EQ(other_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!other_alias.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(first_original, other_alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);

    auto different_method = query_original_bound(blocker, original_url, source, document, ContentBlocker::ResourceType::Image, "POST"sv, true, 11, 4);
    auto different_method_alias = query_alias_bound(blocker, different_method, candidate_url, 11, 4);
    EXPECT_EQ(different_method_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!different_method_alias.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(first_original, different_method_alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);

    auto different_type = query_original_bound(blocker, original_url, source, document, ContentBlocker::ResourceType::Script, "GET"sv, true, 11, 4);
    auto different_type_alias = query_alias_bound(blocker, different_type, candidate_url, 11, 4);
    EXPECT_EQ(different_type_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!different_type_alias.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(first_original, different_type_alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);

    auto different_frame = query_original_bound(blocker, original_url, source, url("https://frame.other.net/embed"sv), ContentBlocker::ResourceType::Image, "GET"sv, true, 12, 1);
    auto different_frame_alias = query_alias_bound(blocker, different_frame, candidate_url, 12, 1);
    EXPECT_EQ(different_frame_alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!different_frame_alias.bound_decision.has_value())
        return;
    EXPECT_EQ(blocker.decide_cname_alias(first_original, different_frame_alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);
}

TEST_CASE(cname_alias_bound_query_rejects_document_replay_generation_and_bad_candidate)
{
    auto& blocker = make_blocker({ "||tracker.other.com^$image"_string });
    auto source = url("https://publisher.net/article"sv);
    auto original = query_original_bound(blocker, url("https://assets.example.com/pixel.png"sv), source, source, ContentBlocker::ResourceType::Image, "GET"sv, true, 21, 8);
    EXPECT_EQ(query_alias_bound(blocker, original, url("https://tracker.other.com/pixel.png"sv), 21, 9).outcome, ContentBlocker::CnameAliasOutcome::StaleGeneration);
    EXPECT_EQ(query_alias_bound(blocker, original, url("https://tracker.other.com/pixel.png"sv), 22, 8).outcome, ContentBlocker::CnameAliasOutcome::StaleGeneration);
    EXPECT_EQ(query_alias_bound(blocker, original, url("https://tracker.other.com/pixel.png"sv), 21, 8, 2, true).outcome, ContentBlocker::CnameAliasOutcome::Unsupported);

    auto alias = query_alias_bound(blocker, original, url("https://tracker.other.com/pixel.png"sv), 21, 8);
    EXPECT_EQ(alias.outcome, ContentBlocker::CnameAliasOutcome::CandidateReady);
    if (!alias.bound_decision.has_value())
        return;
    Vector<String> replacement { "||new.example^"_string };
    MUST(blocker.set_patterns(replacement));
    EXPECT_EQ(blocker.decide_cname_alias(original, alias.bound_decision.value()).outcome, ContentBlocker::CnameAliasOutcome::StaleGeneration);
}

TEST_CASE(data_urls_exempt)
{
    Vector<String> rules = {
        { "data:"_string },
        { "||evil.com^"_string }
    };

    auto& blocker = make_blocker(move(rules));
    auto source_url = url("https://example.com/"sv);

    EXPECT(!blocker.is_filtered(url("data:text/plain,hello"sv)));
    EXPECT(!blocker.is_filtered(url("data:image/png;base64,abc123"sv)));
    EXPECT(blocker.is_filtered(url("https://evil.com/script.js"sv), source_url, ContentBlocker::ResourceType::Script));
}

TEST_CASE(invalid_filter_bytes_keep_previous_rules)
{
    Vector<String> rules = {
        { "||ads.example.com^"_string },
    };

    auto& blocker = make_blocker(move(rules));
    auto source_url = url("https://example.com/"sv);

    EXPECT(blocker.is_filtered(url("https://ads.example.com/script.js"sv), source_url, ContentBlocker::ResourceType::Script));

    Array<u8, 1> invalid_utf8 { 0xff };
    auto result = blocker.set_rules_from_bytes(invalid_utf8.span());
    EXPECT(result.is_error());

    EXPECT(blocker.is_filtered(url("https://ads.example.com/script.js"sv), source_url, ContentBlocker::ResourceType::Script));
}

TEST_CASE(nonmutating_policy_validation_preserves_published_snapshot)
{
    auto& blocker = ContentBlocker::the();
    auto source = url("https://page.example/"sv);
    auto destination = url("https://ads.example/pixel.png"sv);
    auto empty_pack = R"({"version":1,"resources":[]})"sv;
    auto previous_rules = "||ads.example^$image"sv;
    auto previous_dynamic_rules = "page.example * image allow"sv;
    MUST(blocker.set_policy_from_bytes(previous_rules.bytes(), empty_pack.bytes(), previous_dynamic_rules.bytes()));

    auto generation = blocker.generation();
    auto before = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(before.valid);
    EXPECT(!before.should_block);
    EXPECT_EQ(before.dynamic_action, DynamicBlockingAction::Allow);

    auto candidate_rules = "@@||ads.example^$image"sv;
    auto candidate_dynamic_rules = "page.example * image block"sv;
    EXPECT(!blocker.validate_policy_from_bytes(candidate_rules.bytes(), empty_pack.bytes(), candidate_dynamic_rules.bytes()).is_error());
    EXPECT_EQ(blocker.generation(), generation);
    auto after_accept = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(after_accept.valid);
    EXPECT(!after_accept.should_block);
    EXPECT_EQ(after_accept.dynamic_action, DynamicBlockingAction::Allow);

    Array<u8, 1> invalid_utf8 { 0xff };
    EXPECT(blocker.validate_policy_from_bytes(invalid_utf8.span(), empty_pack.bytes(), candidate_dynamic_rules.bytes()).is_error());
    auto invalid_resource_pack = R"({"version":1,"resources":[{"name":"bad","kind":{"mime":"image/png"},"content":"!!!!"}]})"sv;
    EXPECT(blocker.validate_policy_from_bytes(candidate_rules.bytes(), invalid_resource_pack.bytes(), candidate_dynamic_rules.bytes()).is_error());
    EXPECT(blocker.validate_policy_from_bytes(candidate_rules.bytes(), empty_pack.bytes(), "* * video block"sv.bytes()).is_error());

    EXPECT_EQ(blocker.generation(), generation);
    auto after_rejections = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(after_rejections.valid);
    EXPECT(!after_rejections.should_block);
    EXPECT_EQ(after_rejections.dynamic_action, DynamicBlockingAction::Allow);
}

TEST_CASE(method_aware_decisions_match_the_fast_boolean_path)
{
    auto& blocker = make_blocker({ "||ads.example^$script,method=post"_string });
    auto destination = url("https://ads.example/ad.js"sv);
    auto source = url("https://page.example/"sv);

    auto post = blocker.query(destination, source, ContentBlocker::ResourceType::Script, "POST"sv);
    EXPECT(post.valid);
    EXPECT(post.should_block);
    EXPECT(post.matched_filter.is_empty()); // Attribution storage is opt-in.
    EXPECT(blocker.is_filtered(destination, source, ContentBlocker::ResourceType::Script, "POST"sv));
    EXPECT(!blocker.is_filtered(destination, source, ContentBlocker::ResourceType::Script, "GET"sv));
    EXPECT(!blocker.is_filtered(destination, source, ContentBlocker::ResourceType::Script));
    EXPECT_EQ(post.generation, blocker.generation());
}

TEST_CASE(method_filters_cover_all_standard_http_methods)
{
    auto destination = url("https://ads.example/pixel.png"sv);
    auto source = url("https://page.example/"sv);
    static constexpr Array methods {
        "CONNECT"sv, "DELETE"sv, "GET"sv, "HEAD"sv,
        "OPTIONS"sv, "PATCH"sv, "POST"sv, "PUT"sv,
    };

    auto& positive = make_blocker({ "||ads.example^$image,method=connect|delete|get|head|options|patch|post|put"_string });
    for (auto method : methods)
        EXPECT(positive.is_filtered(destination, source, ContentBlocker::ResourceType::Image, method));

    auto& negative = make_blocker({ "||ads.example^$image,method=~connect|~delete|~get|~head|~options|~patch|~post"_string });
    EXPECT(!negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "CONNECT"sv));
    EXPECT(!negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "DELETE"sv));
    EXPECT(!negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "GET"sv));
    EXPECT(!negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "HEAD"sv));
    EXPECT(!negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "OPTIONS"sv));
    EXPECT(!negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "PATCH"sv));
    EXPECT(!negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "POST"sv));
    EXPECT(negative.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "PUT"sv));

    auto& exception = make_blocker({
        "||ads.example^$image,method=put"_string,
        "@@||ads.example^$image,method=put"_string,
    });
    EXPECT(!exception.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "PUT"sv));

    auto& important = make_blocker({
        "||ads.example^$image,method=put"_string,
        "@@||ads.example^$image,method=put"_string,
        "||ads.example^$image,method=put,important"_string,
    });
    EXPECT(important.is_filtered(destination, source, ContentBlocker::ResourceType::Image, "PUT"sv));
}

TEST_CASE(static_filter_attribution_is_opt_in_and_failed_toggle_keeps_last_good_engine)
{
    auto& blocker = ContentBlocker::the();
    auto rules = "||ads.example^$image,important"sv;
    auto empty_pack = R"({"version":1,"resources":[]})"sv;
    auto empty_dynamic_rules = ""sv;
    auto destination = url("https://ads.example/pixel.png"sv);
    auto source = url("https://page.example/"sv);

    MUST(blocker.set_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic_rules.bytes(), false));
    auto without_attribution = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(without_attribution.valid);
    EXPECT(without_attribution.should_block);
    EXPECT(without_attribution.important);
    EXPECT(without_attribution.static_filter_matched);
    EXPECT(!without_attribution.static_exception_matched);
    EXPECT(!without_attribution.has_redirect_action);
    EXPECT(!without_attribution.has_rewrite_action);
    EXPECT(without_attribution.matched_filter.is_empty());
    auto generation = blocker.generation();

    MUST(blocker.set_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic_rules.bytes(), true));
    EXPECT_EQ(blocker.generation(), generation + 1);
    auto with_attribution = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(with_attribution.valid);
    EXPECT(with_attribution.should_block);
    EXPECT(with_attribution.important);
    EXPECT(with_attribution.static_filter_matched);
    EXPECT(!with_attribution.static_exception_matched);
    EXPECT(with_attribution.matched_filter.contains("||ads.example^"sv));
    EXPECT_EQ(with_attribution.redirect_data_url, without_attribution.redirect_data_url);
    EXPECT_EQ(with_attribution.rewritten_url, without_attribution.rewritten_url);
    generation = blocker.generation();

    auto invalid_pack = R"({"version":1,"resources":[{"name":"bad","kind":{"mime":"image/png"},"content":"!!!!"}]})"sv;
    EXPECT(blocker.set_policy_from_bytes(rules.bytes(), invalid_pack.bytes(), empty_dynamic_rules.bytes(), false).is_error());
    EXPECT_EQ(blocker.generation(), generation);
    auto after_failure = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(after_failure.should_block);
    EXPECT(after_failure.important);
    EXPECT(after_failure.matched_filter.contains("||ads.example^"sv));

    MUST(blocker.set_policy_from_bytes(rules.bytes(), empty_pack.bytes(), empty_dynamic_rules.bytes(), false));
    auto disabled = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(disabled.should_block);
    EXPECT(disabled.important);
    EXPECT(disabled.static_filter_matched);
    EXPECT(disabled.matched_filter.is_empty());
}

TEST_CASE(typed_rewrite_and_engine_generation_survive_rejected_updates)
{
    auto& blocker = make_blocker({ "||track.example^$removeparam=utm_source"_string });
    auto destination = url("https://track.example/p?utm_source=x&id=1"sv);
    auto source = url("https://page.example/"sv);
    auto generation = blocker.generation();

    auto decision = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(decision.valid);
    EXPECT(!decision.should_block);
    EXPECT_EQ(decision.rewritten_url, "https://track.example/p?id=1"sv);
    EXPECT(decision.static_filter_matched);
    EXPECT(decision.has_rewrite_action);
    EXPECT(!decision.has_redirect_action);

    auto key_only_destination = url("https://track.example/p?utm_source&id=1"sv);
    auto key_only_decision = blocker.query(key_only_destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(key_only_decision.valid);
    EXPECT_EQ(key_only_decision.rewritten_url, "https://track.example/p?id=1"sv);

    auto empty_value_destination = url("https://track.example/p?utm_source=&keep=2&flag#section"sv);
    auto empty_value_decision = blocker.query(empty_value_destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(empty_value_decision.valid);
    EXPECT_EQ(empty_value_decision.rewritten_url, "https://track.example/p?keep=2&flag#section"sv);

    auto unchanged_destination = url("https://track.example/p?source=x&keep=2&flag#section"sv);
    auto unchanged_decision = blocker.query(unchanged_destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(unchanged_decision.valid);
    EXPECT(unchanged_decision.rewritten_url.is_empty());

    Array<u8, 1> invalid_utf8 { 0xff };
    EXPECT(blocker.set_rules_from_bytes(invalid_utf8.span()).is_error());
    EXPECT_EQ(blocker.generation(), generation);
    EXPECT_EQ(blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).rewritten_url, decision.rewritten_url);

    MUST(blocker.set_patterns({}));
    EXPECT_EQ(blocker.generation(), generation + 1);
    MUST(blocker.set_patterns({}));
    EXPECT_EQ(blocker.generation(), generation + 1);
    EXPECT(!blocker.is_filtered(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv));
}

TEST_CASE(strict_party_uses_exact_hosts_and_conjoins_with_ordinary_party)
{
    auto& blocker = make_blocker({ "||cdn.example.com^$strict3p"_string });
    auto destination = url("https://cdn.example.com/ad"sv);
    EXPECT(blocker.is_filtered(destination, url("https://example.com/page"sv), ContentBlocker::ResourceType::Script));
    EXPECT(!blocker.is_filtered(destination, url("https://cdn.example.com:8080/page"sv), ContentBlocker::ResourceType::Script));

    Vector<String> strict_first_party { "||ads.example^$strict1p"_string };
    MUST(blocker.set_patterns(strict_first_party.span()));
    auto same_host_different_port = blocker.query(
        url("https://ads.example/ad"sv),
        url("http://ads.example:8080/page"sv),
        ContentBlocker::ResourceType::Script,
        "GET"sv);
    EXPECT(same_host_different_port.should_block);
    EXPECT(!blocker.is_filtered(url("https://ads.example/ad"sv), url("https://sub.ads.example/page"sv), ContentBlocker::ResourceType::Script));

    Vector<String> strict_party_conjunction { "||cdn.example.com^$first-party,strict3p"_string };
    MUST(blocker.set_patterns(strict_party_conjunction.span()));
    EXPECT(blocker.is_filtered(destination, url("https://example.com/page"sv), ContentBlocker::ResourceType::Script));
    EXPECT(!blocker.is_filtered(destination, url("https://other.test/page"sv), ContentBlocker::ResourceType::Script));

    Vector<String> canceled_strict_options { "||ads.example^$strict1p,strict3p"_string };
    MUST(blocker.set_patterns(canceled_strict_options.span()));
    EXPECT(blocker.is_filtered(url("https://ads.example/ad"sv), url("https://other.example/page"sv), ContentBlocker::ResourceType::Script));

    Vector<String> exception_rules {
        "||ads.example^$strict3p"_string,
        "@@||ads.example^$strict3p"_string,
    };
    MUST(blocker.set_patterns(exception_rules.span()));
    EXPECT(!blocker.is_filtered(url("https://ads.example/ad"sv), url("https://other.example/page"sv), ContentBlocker::ResourceType::Script));

    Vector<String> important_rules {
        "||ads.example^$strict3p,important"_string,
        "@@||ads.example^$strict3p"_string,
    };
    MUST(blocker.set_patterns(important_rules.span()));
    auto important = blocker.query(url("https://ads.example/ad"sv), url("https://other.example/page"sv), ContentBlocker::ResourceType::Script, "GET"sv);
    EXPECT(important.should_block);
    EXPECT(important.important);
}

TEST_CASE(removeparam_exceptions_are_modifier_scoped_and_important_wins)
{
    auto& blocker = make_blocker({
        "||track.example^$removeparam=utm_source"_string,
        "@@||track.example^$removeparam=utm_source"_string,
        "||track.example^$removeparam=fbclid"_string,
    });
    auto destination = url("https://track.example/p?utm_source=ad&fbclid=1&keep=2"sv);
    auto source = url("https://page.example/"sv);
    auto decision = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(decision.valid);
    EXPECT(!decision.should_block);
    EXPECT_EQ(decision.rewritten_url, "https://track.example/p?utm_source=ad&keep=2"sv);

    Vector<String> except_all_rules {
        "||track.example^$removeparam=utm_source"_string,
        "@@||track.example^$removeparam"_string,
    };
    MUST(blocker.set_patterns(except_all_rules.span()));
    auto except_all = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(except_all.valid);
    EXPECT(except_all.rewritten_url.is_empty());

    Vector<String> important_rules {
        "||track.example^$removeparam=utm_source,important"_string,
        "@@||track.example^$removeparam"_string,
    };
    MUST(blocker.set_patterns(important_rules.span()));
    auto important = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(important.valid);
    EXPECT_EQ(important.rewritten_url, "https://track.example/p?fbclid=1&keep=2"sv);
}

TEST_CASE(negated_literal_removeparam_preserves_only_raw_name_and_respects_precedence)
{
    auto& blocker = make_blocker({ "||track.example^$removeparam=~keep"_string });
    auto source = url("https://page.example/"sv);
    auto destination = url("https://track.example/p?keep=one&drop=two&keep=&%6beep=encoded&=empty#frag"sv);
    auto decision = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(decision.valid);
    EXPECT_EQ(decision.rewritten_url, "https://track.example/p?keep=one&keep=#frag"sv);

    Vector<String> empty_key_rules { "||track.example^$removeparam=~"_string };
    MUST(blocker.set_patterns(empty_key_rules.span()));
    auto empty_key = blocker.query(url("https://track.example/p?=empty&drop=one"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT_EQ(empty_key.rewritten_url, "https://track.example/p?=empty"sv);

    auto no_query = blocker.query(url("https://track.example/p#frag"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(!no_query.has_rewrite_action);

    Vector<String> exception_rules {
        "||track.example^$removeparam=~keep"_string,
        "@@||track.example^$removeparam=~keep"_string,
    };
    MUST(blocker.set_patterns(exception_rules.span()));
    EXPECT(!blocker.query(url("https://track.example/p?keep=1&drop=2"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).has_rewrite_action);

    Vector<String> empty_exception_rules {
        "||track.example^$removeparam=~keep"_string,
        "@@||track.example^$removeparam"_string,
    };
    MUST(blocker.set_patterns(empty_exception_rules.span()));
    EXPECT(!blocker.query(url("https://track.example/p?keep=1&drop=2"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).has_rewrite_action);

    Vector<String> important_rules {
        "||track.example^$removeparam=~keep,important"_string,
        "@@||track.example^$removeparam"_string,
    };
    MUST(blocker.set_patterns(important_rules.span()));
    auto important = blocker.query(url("https://track.example/p?keep=1&drop=2"sv), source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT_EQ(important.rewritten_url, "https://track.example/p?keep=1"sv);
}

TEST_CASE(removeparam_does_not_treat_question_mark_inside_fragment_as_query)
{
    auto& blocker = make_blocker({});
    auto source = url("https://page.example/"sv);
    auto destination = url("https://track.example/p#fragment?keep=1&drop=2"sv);
    auto expect_no_rewrite = [&](Vector<String> const& rules) {
        MUST(blocker.set_patterns(rules.span()));
        auto decision = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
        EXPECT(decision.valid);
        EXPECT(!decision.has_rewrite_action);
        EXPECT(decision.rewritten_url.is_empty());
    };

    Vector<String> named_rule { "||track.example^$removeparam=drop"_string };
    Vector<String> negated_rule { "||track.example^$removeparam=~keep"_string };
    Vector<String> remove_all_rule { "||track.example^$removeparam"_string };
    expect_no_rewrite(named_rule);
    expect_no_rewrite(negated_rule);
    expect_no_rewrite(remove_all_rule);
}

TEST_CASE(empty_removeparam_removes_all_query_pairs_and_preserves_scope_exceptions_and_fragments)
{
    auto& blocker = make_blocker({ "||track.example^$removeparam"_string });
    auto source = url("https://page.example/"sv);
    auto destination = url("https://track.example/p?a=1&flag&empty=#section"sv);
    auto remove_all = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(remove_all.valid);
    EXPECT(!remove_all.should_block);
    EXPECT(remove_all.has_rewrite_action);
    EXPECT_EQ(remove_all.rewritten_url, "https://track.example/p#section"sv);

    auto empty_query = url("https://track.example/p?#section"sv);
    EXPECT(!blocker.query(empty_query, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).has_rewrite_action);
    auto no_query = url("https://track.example/p#section"sv);
    EXPECT(!blocker.query(no_query, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).has_rewrite_action);

    Vector<String> scoped_rules {
        "||track.example^$removeparam,method=get,domain=site.example"_string,
    };
    MUST(blocker.set_patterns(scoped_rules.span()));
    EXPECT(!blocker.query(destination, url("https://outside.example/"sv), ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).has_rewrite_action);
    EXPECT(!blocker.query(destination, url("https://site.example/"sv), ContentBlocker::ResourceType::XMLHttpRequest, "POST"sv).has_rewrite_action);

    Vector<String> excepted_rules {
        "||track.example^$removeparam"_string,
        "@@||track.example^$removeparam"_string,
    };
    MUST(blocker.set_patterns(excepted_rules.span()));
    EXPECT(!blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv).has_rewrite_action);

    Vector<String> important_rules {
        "||track.example^$removeparam,important"_string,
        "@@||track.example^$removeparam"_string,
    };
    MUST(blocker.set_patterns(important_rules.span()));
    auto important = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(important.has_rewrite_action);
    EXPECT_EQ(important.rewritten_url, "https://track.example/p#section"sv);
}

TEST_CASE(bounded_removeparam_regex_uses_raw_key_decoded_value_and_preserves_retained_pairs)
{
    auto& blocker = make_blocker({ "||track.example^$removeparam=/^utm_[a-z]+=ad.offer$/i"_string });
    auto destination = url("https://track.example/p?UTM_SOURCE=ad%2Foffer&keep=&flag#section"sv);
    auto source = url("https://page.example/"sv);
    auto decision = blocker.query(destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(decision.valid);
    EXPECT(!decision.should_block);
    EXPECT_EQ(decision.rewritten_url, "https://track.example/p?keep=&flag#section"sv);

    auto raw_key_destination = url("https://track.example/p?%75tm_source=ad%2Foffer&keep=1"sv);
    auto raw_key_decision = blocker.query(raw_key_destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(raw_key_decision.valid);
    EXPECT(raw_key_decision.rewritten_url.is_empty());

    auto long_query = url("https://track.example/p?utm_source=ad&"sv);
    StringBuilder query_builder;
    query_builder.append(long_query.serialize());
    for (size_t i = 0; i < 17 * 1024; ++i)
        query_builder.append('x');
    auto oversized_destination = url(query_builder.string_view());
    auto oversized = blocker.query(oversized_destination, source, ContentBlocker::ResourceType::XMLHttpRequest, "GET"sv);
    EXPECT(oversized.valid);
    EXPECT(oversized.rewritten_url.is_empty());
}

TEST_CASE(negated_bounded_removeparam_regex_removes_only_nonmatching_parameters)
{
    auto& blocker = make_blocker({ "||track.example^$removeparam=~/^utm_source=ad.offer$/i"_string });
    auto source = url("https://page.example/"sv);
    auto matching = blocker.query(
        url("https://track.example/p?UTM_SOURCE=ad%2Foffer&tracking=1&keep=1"sv),
        source,
        ContentBlocker::ResourceType::XMLHttpRequest,
        "GET"sv);
    EXPECT(matching.valid);
    EXPECT_EQ(matching.rewritten_url, "https://track.example/p?UTM_SOURCE=ad%2Foffer"sv);

    auto nonmatching = blocker.query(
        url("https://track.example/p?utm_source=other&keep=1"sv),
        source,
        ContentBlocker::ResourceType::XMLHttpRequest,
        "POST"sv);
    EXPECT(nonmatching.valid);
    EXPECT_EQ(nonmatching.rewritten_url, "https://track.example/p"sv);

    Vector<String> positive_malformed_escape { "||track.example^$removeparam=/^k=ad%2Foffer%ZZ$/"_string };
    MUST(blocker.set_patterns(positive_malformed_escape.span()));
    auto positive = blocker.query(
        url("https://track.example/p?k=ad%2Foffer%ZZ&keep=1"sv),
        source,
        ContentBlocker::ResourceType::XMLHttpRequest,
        "GET"sv);
    EXPECT_EQ(positive.rewritten_url, "https://track.example/p?keep=1"sv);

    Vector<String> negated_malformed_escape { "||track.example^$removeparam=~/^k=ad%2Foffer%ZZ$/"_string };
    MUST(blocker.set_patterns(negated_malformed_escape.span()));
    auto negated = blocker.query(
        url("https://track.example/p?k=ad%2Foffer%ZZ&keep=1"sv),
        source,
        ContentBlocker::ResourceType::XMLHttpRequest,
        "GET"sv);
    EXPECT_EQ(negated.rewritten_url, "https://track.example/p?k=ad%2Foffer%ZZ"sv);
}

TEST_CASE(redirect_resource_pack_alias_replacement_and_rule_retention)
{
    auto& blocker = make_blocker({});
    auto initial_generation = blocker.generation();
    auto resource_pack = R"({"version":1,"resources":[{"name":"pixel.png","aliases":["tracking-pixel"],"kind":{"mime":"image/png"},"content":"aGVsbG8="}]})"sv;
    auto rules = "||ads.example^$image,redirect=tracking-pixel"sv;
    MUST(blocker.set_rules_and_resource_pack_from_bytes(rules.bytes(), resource_pack.bytes()));
    EXPECT_EQ(blocker.generation(), initial_generation + 1);

    auto destination = url("https://ads.example/pixel"sv);
    auto source = url("https://page.example/"sv);
    auto decision = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    EXPECT(decision.valid);
    EXPECT(decision.should_block);
    EXPECT_EQ(decision.redirect_data_url, "data:image/png;base64,aGVsbG8="_string);
    EXPECT(decision.static_filter_matched);
    EXPECT(decision.has_redirect_action);

    auto generation = blocker.generation();
    auto replacement_rules = "||ads.example^$image,redirect=tracking-pixel\n||other.example^$script"sv;
    MUST(blocker.set_rules_from_bytes(replacement_rules.bytes()));
    EXPECT_EQ(blocker.generation(), generation + 1);
    EXPECT_EQ(blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv).redirect_data_url, decision.redirect_data_url);

    Array<u8, 1> invalid_rule_bytes { 0xff };
    EXPECT(blocker.set_rules_from_bytes(invalid_rule_bytes.span()).is_error());
    EXPECT_EQ(blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv).redirect_data_url, decision.redirect_data_url);

    MUST(blocker.set_rules_from_bytes({}));
    MUST(blocker.set_rules_from_bytes(rules.bytes()));
    EXPECT_EQ(blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv).redirect_data_url, decision.redirect_data_url);
}

TEST_CASE(empty_modifier_uses_reviewed_packaged_resource_and_remains_source_scoped)
{
    auto& blocker = make_blocker({});
    auto empty_resource_pack = R"({"version":1,"resources":[{"name":"empty","aliases":[],"kind":{"mime":"application/javascript"},"content":"","dependencies":[],"permission":0}]})"sv;
    auto empty_rules = "||ads.example^$empty,domain=page.example"sv;
    MUST(blocker.set_rules_and_resource_pack_from_bytes(empty_rules.bytes(), empty_resource_pack.bytes()));

    auto destination = url("https://ads.example/resource"sv);
    auto source = url("https://page.example/"sv);
    for (auto resource_type : { ContentBlocker::ResourceType::Script, ContentBlocker::ResourceType::XMLHttpRequest }) {
        auto decision = blocker.query(destination, source, resource_type, "GET"sv);
        EXPECT(decision.valid);
        EXPECT(decision.should_block);
        EXPECT(decision.has_redirect_action);
        EXPECT_EQ(decision.redirect_data_url, "data:application/javascript;base64,"_string);
    }

    auto wrong_source = blocker.query(destination, url("https://other.example/"sv), ContentBlocker::ResourceType::Script, "GET"sv);
    EXPECT(wrong_source.valid);
    EXPECT(!wrong_source.should_block);
    EXPECT(!wrong_source.has_redirect_action);

    Vector<String> invalid_empty_rules {
        "||ads.example^$~empty"_string,
        "||ads.example^$empty="_string,
        "||ads.example^$empty,redirect=empty"_string,
        "||ads.example^$redirect=empty,empty"_string,
        "||ads.example^$empty,popup"_string,
        "||ads.example^$popup,empty"_string,
        "||ads.example^$empty,popunder"_string,
        "||ads.example^$popunder,empty"_string,
    };
    for (auto const& invalid_rule : invalid_empty_rules) {
        MUST(blocker.set_rules_from_bytes(invalid_rule.bytes_as_string_view().bytes()));
        auto invalid_decision = blocker.query(destination, source, ContentBlocker::ResourceType::Script, "GET"sv);
        EXPECT(invalid_decision.valid);
        EXPECT(!invalid_decision.should_block);
        EXPECT(!invalid_decision.has_redirect_action);
    }
}

TEST_CASE(empty_redirect_rule_exception_cancels_packaged_empty_redirect)
{
    auto& blocker = make_blocker({});
    auto pack = R"({"version":1,"resources":[{"name":"empty","aliases":[],"kind":{"mime":"application/javascript"},"content":"","dependencies":[],"permission":0}]})"sv;
    auto rules = "||ads.example^$empty\n@@||ads.example^$empty"sv;
    auto dynamic_rules = ""sv;
    MUST(blocker.set_policy_from_bytes(rules.bytes(), pack.bytes(), dynamic_rules.bytes(), true));

    auto decision = blocker.query(
        url("https://ads.example/resource"sv),
        url("https://page.example/"sv),
        ContentBlocker::ResourceType::Script,
        "GET"sv);
    EXPECT(decision.valid);
    EXPECT(!decision.should_block);
    EXPECT(!decision.has_redirect_action);
    EXPECT(decision.static_exception_matched);

    rules = "||ads.example^$empty,important\n@@||ads.example^$empty"sv;
    MUST(blocker.set_policy_from_bytes(rules.bytes(), pack.bytes(), dynamic_rules.bytes(), true));
    auto important_decision = blocker.query(
        url("https://ads.example/resource"sv),
        url("https://page.example/"sv),
        ContentBlocker::ResourceType::Script,
        "GET"sv);
    EXPECT(important_decision.valid);
    EXPECT(important_decision.important);
    EXPECT(important_decision.should_block);
    EXPECT(important_decision.has_redirect_action);
}

TEST_CASE(cname_exception_matches_original_document_context_only)
{
    auto& blocker = make_blocker({ "@@||document.example^$cname"_string });
    auto original_document = url("https://document.example/page"sv);
    auto alias = url("https://alias.example/page"sv);
    EXPECT(blocker.matches_cname_exception(original_document));
    EXPECT(!blocker.matches_cname_exception(alias));
    EXPECT(!blocker.is_filtered(original_document, original_document, ContentBlocker::ResourceType::Document));
}

TEST_CASE(invalid_resource_packs_preserve_engine_resources_and_generation)
{
    auto& blocker = make_blocker({});
    auto valid_pack = R"({"version":1,"resources":[{"name":"pixel.png","aliases":["tracking-pixel"],"kind":{"mime":"image/png"},"content":"aGVsbG8="}]})"sv;
    auto rules = "||ads.example^$image,redirect=tracking-pixel"sv;
    MUST(blocker.set_rules_and_resource_pack_from_bytes(rules.bytes(), valid_pack.bytes()));
    auto destination = url("https://ads.example/pixel"sv);
    auto source = url("https://page.example/"sv);
    auto before = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    auto generation = blocker.generation();

    auto replacement_pack = R"({"version":1,"resources":[{"name":"pixel.png","aliases":["tracking-pixel"],"kind":{"mime":"image/png"},"content":"d29ybGQ="}]})"sv;
    MUST(blocker.set_resource_pack_from_bytes(replacement_pack.bytes()));
    EXPECT_EQ(blocker.generation(), generation + 1);
    before = blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv);
    generation = blocker.generation();

    Vector<String> invalid_packs {
        R"({"version":1,"resources":[{"name":"pixel.png","aliases":["same"],"kind":{"mime":"image/png"},"content":"aGVsbG8="},{"name":"same","kind":{"mime":"image/png"},"content":"aGVsbG8="}]})"_string,
        R"({"version":1,"resources":[{"name":"pixel.png","kind":{"mime":"image/png"},"content":"!!!!"}]})"_string,
        R"({"version":1,"resources":[{"name":"pixel.png","kind":{"mime":"image/png"},"content":"aGVsbG8=","permission":1}]})"_string,
        R"({"version":1,"resources":[{"name":"function.js","kind":{"mime":"fn/javascript"},"content":"Y29uc3QgZm9vID0gMSA="}]})"_string,
        R"({"version":1,"resources":[{"name":"template.js","kind":"template","content":"dGVtcGxhdGU="}]})"_string,
    };
    StringBuilder oversized_pack;
    oversized_pack.append(R"({"version":1,"resources":[{"name":"pixel.png","kind":{"mime":"image/png"},"content":")"sv);
    for (size_t i = 0; i < 1'400'004; ++i)
        oversized_pack.append('A');
    oversized_pack.append(R"("}]})"sv);
    invalid_packs.append(MUST(oversized_pack.to_string()));

    for (auto const& invalid_pack : invalid_packs) {
        EXPECT(blocker.set_resource_pack_from_bytes(invalid_pack.bytes_as_string_view().bytes()).is_error());
        EXPECT_EQ(blocker.generation(), generation);
        EXPECT_EQ(blocker.query(destination, source, ContentBlocker::ResourceType::Image, "GET"sv).redirect_data_url, before.redirect_data_url);
    }
}

TEST_CASE(document_csp_accessor_is_document_scoped_and_honors_exception)
{
    auto& blocker = make_blocker({
        "||csp.example^$csp=script-src 'none'"_string,
        "@@||safe.csp.example^$csp"_string,
    });
    auto source = url("https://page.example/"sv);
    auto document = url("https://csp.example/page"sv);
    auto policies = blocker.query_document_csp(document, source, "GET"sv, ContentBlocker::ResourceType::Document);
    EXPECT_EQ(policies.size(), 1u);
    EXPECT_EQ(policies[0], "script-src 'none'"sv);
    EXPECT(blocker.query_document_csp(document, source, "GET"sv, ContentBlocker::ResourceType::Script).is_empty());
    EXPECT(blocker.query_document_csp(url("https://safe.csp.example/page"sv), source, "GET"sv, ContentBlocker::ResourceType::Document).is_empty());
}

TEST_CASE(inline_script_filter_adds_frame_own_intersecting_csp_policy)
{
    auto& blocker = make_blocker({
        "||child.example^$inline-script,domain=child.example"_string,
    });
    auto parent_source = url("https://parent.example/"sv);
    auto child_document = url("https://child.example/frame"sv);

    auto child_policies = blocker.query_document_csp(child_document, parent_source, "GET"sv, ContentBlocker::ResourceType::Subdocument);
    EXPECT_EQ(child_policies.size(), 1u);
    EXPECT_EQ(child_policies[0], "script-src 'unsafe-eval' * blob: data:"sv);

    auto external_script = blocker.query(child_document, child_document, ContentBlocker::ResourceType::Script, "GET"sv);
    EXPECT(!external_script.should_block);

    auto& parent_scoped_blocker = make_blocker({
        "||child.example^$inline-script,domain=parent.example"_string,
    });
    EXPECT(parent_scoped_blocker.query_document_csp(child_document, parent_source, "GET"sv, ContentBlocker::ResourceType::Subdocument).is_empty());
}

TEST_CASE(inline_script_exception_and_important_rules_keep_static_precedence)
{
    auto document = url("https://inline.example/page"sv);
    auto source = url("https://inline.example/page"sv);
    auto& excepted = make_blocker({
        "||inline.example^$inline-script"_string,
        "@@||inline.example^$inline-script"_string,
    });
    EXPECT(excepted.query_document_csp(document, source, "GET"sv, ContentBlocker::ResourceType::Document).is_empty());

    auto& important = make_blocker({
        "||inline.example^$inline-script,important"_string,
        "@@||inline.example^$inline-script"_string,
    });
    auto important_policies = important.query_document_csp(document, source, "GET"sv, ContentBlocker::ResourceType::Document);
    EXPECT_EQ(important_policies.size(), 1u);
    EXPECT_EQ(important_policies[0], "script-src 'unsafe-eval' * blob: data:"sv);
}

TEST_CASE(document_csp_keeps_same_name_policies_independent)
{
    auto document = url("https://inline.example/page"sv);
    auto source = url("https://inline.example/page"sv);
    auto& blocker = make_blocker({
        "||inline.example^$csp=script-src 'unsafe-inline'"_string,
        "||inline.example^$inline-script"_string,
        "||inline.example^$inline-font"_string,
    });

    auto policies = blocker.query_document_csp(document, source, "GET"sv, ContentBlocker::ResourceType::Document);
    EXPECT_EQ(policies.size(), 3u);
    EXPECT_EQ(policies[0], "script-src 'unsafe-inline'"sv);
    EXPECT_EQ(policies[1], "script-src 'unsafe-eval' * blob: data:"sv);
    EXPECT_EQ(policies[2], "font-src *"sv);
}

TEST_CASE(csp_policy_decoder_fails_closed_on_malformed_or_oversized_transport)
{
    auto expect_fail_closed = [](StringView encoded) {
        auto decoded = ContentBlockerDetail::decode_csp_policy_array(encoded);
        EXPECT_EQ(decoded.size(), 1u);
        if (decoded.size() == 1)
            EXPECT_EQ(decoded[0], "default-src 'none'"sv);
    };

    EXPECT(ContentBlockerDetail::decode_csp_policy_array("[]"sv).is_empty());
    auto valid = ContentBlockerDetail::decode_csp_policy_array("[\"script-src *\",\"font-src *\"]"sv);
    EXPECT_EQ(valid.size(), 2u);
    if (valid.size() == 2) {
        EXPECT_EQ(valid[0], "script-src *"sv);
        EXPECT_EQ(valid[1], "font-src *"sv);
    }

    expect_fail_closed("{"sv);
    expect_fail_closed("{}"sv);
    expect_fail_closed("[\"script-src *\",1]"sv);
    expect_fail_closed("[\"script-src *\\r\\nX-Test: injected\"]"sv);

    StringBuilder too_many_policies;
    too_many_policies.append('[');
    for (size_t i = 0; i <= ContentBlockerDetail::maximum_csp_policy_count; ++i) {
        if (i > 0)
            too_many_policies.append(',');
        too_many_policies.append("\"img-src *\""sv);
    }
    too_many_policies.append(']');
    auto too_many_policies_string = MUST(too_many_policies.to_string());
    expect_fail_closed(too_many_policies_string.bytes());

    StringBuilder oversized_policy;
    oversized_policy.append("[\""sv);
    for (size_t i = 0; i <= ContentBlockerDetail::maximum_csp_policy_bytes; ++i)
        oversized_policy.append('x');
    oversized_policy.append("\"]"sv);
    auto oversized_policy_string = MUST(oversized_policy.to_string());
    expect_fail_closed(oversized_policy_string.bytes());

    StringBuilder oversized_transport;
    oversized_transport.append('[');
    for (size_t i = 0; i < ContentBlockerDetail::maximum_csp_policy_transport_bytes; ++i)
        oversized_transport.append(' ');
    oversized_transport.append(']');
    auto oversized_transport_string = MUST(oversized_transport.to_string());
    expect_fail_closed(oversized_transport_string.bytes());
}

TEST_CASE(empty_rules_clear_previous_rules)
{
    Vector<String> rules = {
        { "||ads.example.com^"_string },
    };

    auto& blocker = make_blocker(move(rules));
    auto source_url = url("https://example.com/"sv);

    EXPECT(blocker.has_rules());
    EXPECT(blocker.is_filtered(url("https://ads.example.com/script.js"sv), source_url, ContentBlocker::ResourceType::Script));

    MUST(blocker.set_rules_from_bytes({}));

    EXPECT(!blocker.has_rules());
    EXPECT(!blocker.is_filtered(url("https://ads.example.com/script.js"sv), source_url, ContentBlocker::ResourceType::Script));
}

TEST_CASE(fetch_metadata_maps_to_resource_type)
{
    using Request = Fetch::Infrastructure::Request;
    using ResourceType = ContentBlocker::ResourceType;

    auto resource_type = [](Optional<Request::Destination> destination, Optional<Request::InitiatorType> initiator_type, Request::Mode mode = Request::Mode::NoCORS) {
        return ContentBlocker::resource_type_from_fetch_metadata(destination, initiator_type, mode);
    };

    EXPECT(resource_type(Request::Destination::Document, {}) == ResourceType::Document);
    EXPECT(resource_type(Request::Destination::Font, Request::InitiatorType::CSS) == ResourceType::Font);
    EXPECT(resource_type(Request::Destination::Image, Request::InitiatorType::CSS) == ResourceType::Image);
    EXPECT(resource_type(Request::Destination::Style, {}) == ResourceType::Stylesheet);
    EXPECT(resource_type(Request::Destination::IFrame, {}) == ResourceType::Subdocument);
    EXPECT(resource_type({}, Request::InitiatorType::Fetch) == ResourceType::XMLHttpRequest);
    EXPECT(resource_type({}, Request::InitiatorType::Ping) == ResourceType::Ping);
    EXPECT(resource_type({}, {}, Request::Mode::WebSocket) == ResourceType::WebSocket);
}

TEST_CASE(resource_type_options)
{
    using Request = Fetch::Infrastructure::Request;

    Vector<String> rules = {
        { "||example.com/ad^$image"_string },
        { "||example.com/font^$font"_string },
        { "||example.com/document^$document"_string },
        { "||example.com/fetch^$xmlhttprequest"_string },
    };

    auto& blocker = make_blocker(move(rules));
    auto source_url = url("https://example.com/"sv);

    EXPECT(blocker.is_filtered(url("https://example.com/ad"sv), source_url, ContentBlocker::ResourceType::Image));
    EXPECT(!blocker.is_filtered(url("https://example.com/ad"sv), source_url, ContentBlocker::ResourceType::Script));
    EXPECT(blocker.is_filtered(
        url("https://example.com/ad"sv),
        source_url,
        Request::Destination::Image,
        Request::InitiatorType::CSS,
        Request::Mode::NoCORS));
    EXPECT(blocker.is_filtered(
        url("https://example.com/font"sv),
        source_url,
        Request::Destination::Font,
        Request::InitiatorType::CSS,
        Request::Mode::NoCORS));
    EXPECT(blocker.is_filtered(
        url("https://example.com/document"sv),
        source_url,
        Request::Destination::Document,
        Optional<Request::InitiatorType> {},
        Request::Mode::Navigate));
    EXPECT(blocker.is_filtered(
        url("https://example.com/fetch"sv),
        source_url,
        Optional<Request::Destination> {},
        Request::InitiatorType::Fetch,
        Request::Mode::CORS));
}

TEST_CASE(file_scheme_fallback)
{
    Vector<String> rules = {
        { "secret"_string },
    };

    auto& blocker = make_blocker(move(rules));

    EXPECT(blocker.is_filtered(url("file:///home/user/secret.txt"sv)));
    EXPECT(!blocker.is_filtered(url("file:///home/user/public.txt"sv)));
}

TEST_CASE(third_party_option)
{
    Vector<String> rules = {
        { "||tracker.example^$third-party"_string },
    };

    auto& blocker = make_blocker(move(rules));

    EXPECT(blocker.is_filtered(url("https://tracker.example/pixel.gif"sv), url("https://site.example/"sv), ContentBlocker::ResourceType::Image));
    EXPECT(!blocker.is_filtered(url("https://tracker.example/pixel.gif"sv), url("https://www.tracker.example/"sv), ContentBlocker::ResourceType::Image));
}

TEST_CASE(blob_source_url_uses_embedded_url)
{
    Vector<String> rules = {
        { "||tracker.example/third-party.gif$third-party"_string },
        { "||tracker.example/first-party.gif$first-party"_string },
        { "||ads.example/domain.js$domain=www.tracker.example"_string },
    };

    auto& blocker = make_blocker(move(rules));
    auto same_site_blob_source = url("blob:https://www.tracker.example/4dd3d7ea-8bd7-4fe0-a121-79c18e2be4b2"sv);
    auto cross_site_blob_source = url("blob:https://site.example/4dd3d7ea-8bd7-4fe0-a121-79c18e2be4b2"sv);

    EXPECT(!blocker.is_filtered(url("https://tracker.example/third-party.gif"sv), same_site_blob_source, ContentBlocker::ResourceType::Image));
    EXPECT(blocker.is_filtered(url("https://tracker.example/first-party.gif"sv), same_site_blob_source, ContentBlocker::ResourceType::Image));
    EXPECT(blocker.is_filtered(url("https://tracker.example/third-party.gif"sv), cross_site_blob_source, ContentBlocker::ResourceType::Image));
    EXPECT(!blocker.is_filtered(url("https://tracker.example/first-party.gif"sv), cross_site_blob_source, ContentBlocker::ResourceType::Image));
    EXPECT(blocker.is_filtered(url("https://ads.example/domain.js"sv), same_site_blob_source, ContentBlocker::ResourceType::Script));
    EXPECT(!blocker.is_filtered(url("https://ads.example/domain.js"sv), cross_site_blob_source, ContentBlocker::ResourceType::Script));
}

TEST_CASE(document_navigation_is_first_party_to_itself)
{
    Vector<String> rules = {
        { "||localhost^$third-party,document"_string },
    };

    auto& blocker = make_blocker(move(rules));
    auto target_url = url("http://localhost:1234/content-blocker-target"sv);

    EXPECT(blocker.is_filtered(target_url, url("https://source.example/"sv), ContentBlocker::ResourceType::Document));
    EXPECT(!blocker.is_filtered(target_url, target_url, ContentBlocker::ResourceType::Document));
}

TEST_CASE(exception_rules)
{
    Vector<String> rules = {
        { "||ads.example.com^"_string },
        { "@@||ads.example.com/allowed.js"_string },
    };

    auto& blocker = make_blocker(move(rules));
    auto source_url = url("https://example.com/"sv);

    EXPECT(blocker.is_filtered(url("https://ads.example.com/blocked.js"sv), source_url, ContentBlocker::ResourceType::Script));
    EXPECT(!blocker.is_filtered(url("https://ads.example.com/allowed.js"sv), source_url, ContentBlocker::ResourceType::Script));
}

TEST_CASE(cosmetic_style_sheet)
{
    Vector<String> rules = {
        { "example.com##.ad-banner"_string },
        { "example.com###sponsor"_string },
        { "example.com##.styled-sponsor:style(visibility: hidden)"_string },
        { "##.generic-ad"_string },
        { "###generic-sponsor"_string },
    };

    auto& blocker = make_blocker(move(rules));
    Vector<Utf16FlyString> classes = { "generic-ad"_utf16_fly_string };
    Vector<Utf16FlyString> ids = { "generic-sponsor"_utf16_fly_string };

    auto style_sheet = blocker.cosmetic_style_sheet_for_url(url("https://example.com/"sv), classes, ids);

    EXPECT(style_sheet.contains(".ad-banner { display: none !important; }"sv));
    EXPECT(style_sheet.contains("#sponsor { display: none !important; }"sv));
    EXPECT(style_sheet.contains(".styled-sponsor { visibility: hidden; }"sv));
    EXPECT(style_sheet.contains(".generic-ad { display: none !important; }"sv));
    EXPECT(style_sheet.contains("#generic-sponsor { display: none !important; }"sv));
}

TEST_CASE(cosmetic_hide_exceptions_keep_generic_and_specific_rules_distinct)
{
    auto url = Web::url("https://example.com/page"sv);
    Vector<Utf16FlyString> classes = { "generic-ad"_utf16_fly_string };
    Vector<Utf16FlyString> no_ids;

    Vector<String> base_rules = {
        "##.generic-ad"_string,
        "example.com##.site-ad"_string,
        "example.com##.responsive:matches-media((max-width: 700px))"_string,
    };
    auto& blocker = make_blocker(move(base_rules));
    auto ordinary_css = blocker.cosmetic_style_sheet_for_url(url, classes, no_ids);
    auto ordinary_resources = blocker.page_resources_for_url(url);
    EXPECT(ordinary_css.contains(".generic-ad { display: none !important; }"sv));
    EXPECT(ordinary_css.contains(".site-ad { display: none !important; }"sv));
    EXPECT(ordinary_resources.procedural_filters_json.contains("matches-media"sv));

    Vector<String> generic_hide_rules = {
        "##.generic-ad"_string,
        "example.com##.site-ad"_string,
        "example.com##.responsive:matches-media((max-width: 700px))"_string,
        "@@||example.com^$generichide"_string,
    };
    MUST(blocker.set_patterns(generic_hide_rules));
    auto generic_disabled_css = blocker.cosmetic_style_sheet_for_url(url, classes, no_ids);
    auto generic_disabled_resources = blocker.page_resources_for_url(url);
    EXPECT(!generic_disabled_css.contains(".generic-ad {"sv));
    EXPECT(generic_disabled_css.contains(".site-ad { display: none !important; }"sv));
    EXPECT(generic_disabled_resources.procedural_filters_json.contains("matches-media"sv));

    Vector<String> specific_hide_rules = {
        "##.generic-ad"_string,
        "example.com##.site-ad"_string,
        "example.com##.responsive:matches-media((max-width: 700px))"_string,
        "@@||example.com^$specifichide"_string,
    };
    MUST(blocker.set_patterns(specific_hide_rules));
    auto specific_disabled_css = blocker.cosmetic_style_sheet_for_url(url, classes, no_ids);
    auto specific_disabled_resources = blocker.page_resources_for_url(url);
    EXPECT(specific_disabled_css.contains(".generic-ad { display: none !important; }"sv));
    EXPECT(!specific_disabled_css.contains(".site-ad {"sv));
    EXPECT(!specific_disabled_resources.procedural_filters_json.contains("matches-media"sv));

    Vector<String> elemhide_rules = {
        "##.generic-ad"_string,
        "example.com##.site-ad"_string,
        "example.com##.responsive:matches-media((max-width: 700px))"_string,
        "@@||example.com^$elemhide"_string,
    };
    MUST(blocker.set_patterns(elemhide_rules));
    auto all_disabled_css = blocker.cosmetic_style_sheet_for_url(url, classes, no_ids);
    auto all_disabled_resources = blocker.page_resources_for_url(url);
    EXPECT(!all_disabled_css.contains(".generic-ad {"sv));
    EXPECT(!all_disabled_css.contains(".site-ad {"sv));
    EXPECT(!all_disabled_resources.procedural_filters_json.contains("matches-media"sv));
}

TEST_CASE(generic_cosmetic_selector_lists_match_later_selectors)
{
    Vector<String> rules = {
        { "##.first-ad-class, .second-ad-class"_string },
        { "##.first-ad-id, #second-ad-id"_string },
        { "##.class-keyed-arm, [data-ad]"_string },
        { "##.class-keyed-arm, div.sponsor"_string },
    };

    auto& blocker = make_blocker(move(rules));
    Vector<Utf16FlyString> classes = { "second-ad-class"_utf16_fly_string };
    Vector<Utf16FlyString> ids = { "second-ad-id"_utf16_fly_string };
    Vector<Utf16FlyString> no_classes;
    Vector<Utf16FlyString> no_ids;

    auto style_sheet = blocker.cosmetic_style_sheet_for_url(url("https://example.com/"sv), classes, ids);
    auto style_sheet_without_class_or_id_hints = blocker.cosmetic_style_sheet_for_url(url("https://example.com/"sv), no_classes, no_ids);

    EXPECT(style_sheet.contains(".first-ad-class, .second-ad-class { display: none !important; }"sv));
    EXPECT(style_sheet.contains(".first-ad-id, #second-ad-id { display: none !important; }"sv));
    EXPECT(style_sheet_without_class_or_id_hints.contains(".class-keyed-arm, [data-ad] { display: none !important; }"sv));
    EXPECT(style_sheet_without_class_or_id_hints.contains(".class-keyed-arm, div.sponsor { display: none !important; }"sv));
}

TEST_CASE(cosmetic_rule_detection)
{
    auto& blocker_without_cosmetics = make_blocker({ "||example.com/ad^"_string });
    EXPECT(!blocker_without_cosmetics.has_cosmetic_rules());
    EXPECT(blocker_without_cosmetics.cosmetic_style_sheet_for_url(url("https://example.com/"sv), {}, {}).is_empty());

    auto& blocker_with_cosmetics = make_blocker({ "example.com##.ad-banner"_string });
    EXPECT(blocker_with_cosmetics.has_cosmetic_rules());
}

TEST_CASE(page_resources_carry_procedural_filters_and_packaged_scriptlets)
{
    auto rules = "example.com##.card:has-text(Sponsored):upward(1)\n"
                 "example.com##.gone:remove()\n"
                 "example.com##.plain\n"
                 "example.com##+js(aopw, ads.enabled)\n"
                 "safe.example.com#@#+js(aopw, ads.enabled)\n"sv;
    // This row is copied from the packaged scriptlet pack and must match the reviewed Rust manifest.
    auto pack = R"json({"version":1,"resources":[{"name":"abort-on-property-write.js","aliases":["aopw.js","aopw"],"kind":{"mime":"application/javascript"},"content":"ZnVuY3Rpb24gbGFkeWJpcmRBYm9ydE9uUHJvcGVydHlXcml0ZShwcm9wZXJ0eSkgewogICAgcHJvcGVydHkgPSBTdHJpbmcocHJvcGVydHkgPT09IHVuZGVmaW5lZCA/ICIiIDogcHJvcGVydHkpOwogICAgaWYgKHByb3BlcnR5ID09PSAiIiB8fCBwcm9wZXJ0eS5pbmNsdWRlcygiLiIpKQogICAgICAgIHJldHVybjsKICAgIGNvbnN0IGRlc2NyaXB0b3IgPSBPYmplY3QuZ2V0T3duUHJvcGVydHlEZXNjcmlwdG9yKHdpbmRvdywgcHJvcGVydHkpOwogICAgaWYgKGRlc2NyaXB0b3IgIT09IHVuZGVmaW5lZCAmJiBkZXNjcmlwdG9yLmNvbmZpZ3VyYWJsZSA9PT0gZmFsc2UpCiAgICAgICAgcmV0dXJuOwogICAgZGVsZXRlIHdpbmRvd1twcm9wZXJ0eV07CiAgICBPYmplY3QuZGVmaW5lUHJvcGVydHkod2luZG93LCBwcm9wZXJ0eSwgewogICAgICAgIGNvbmZpZ3VyYWJsZTogdHJ1ZSwKICAgICAgICBnZXQoKSB7IHJldHVybiB1bmRlZmluZWQ7IH0sCiAgICAgICAgc2V0KCkgeyB0aHJvdyBuZXcgUmVmZXJlbmNlRXJyb3IoIkJsb2NrZWQgYnkgTGFkeWJpcmQiKTsgfSwKICAgIH0pOwp9Cg==","dependencies":[]}]})json"sv;
    auto& blocker = ContentBlocker::the();
    MUST(blocker.set_rules_and_resource_pack_from_bytes(rules.bytes(), pack.bytes()));

    auto resources = blocker.page_resources_for_url(url("https://www.example.com/page"sv));
    EXPECT(resources.procedural_filters_json.contains("\"has-text\""sv));
    EXPECT(resources.procedural_filters_json.contains("\"upward\""sv));
    EXPECT(resources.procedural_filters_json.contains("\"remove\""sv));
    EXPECT(!resources.procedural_filters_json.contains("plain"sv));
    EXPECT(resources.injected_script.contains("function ladybirdAbortOnPropertyWrite(property)"sv));
    EXPECT(resources.injected_script.contains("ladybirdAbortOnPropertyWrite(\"ads.enabled\")"sv));

    auto excepted = blocker.page_resources_for_url(url("https://safe.example.com/"sv));
    EXPECT(excepted.injected_script.is_empty());
    EXPECT(blocker.page_resources_for_url(url("https://other.example/"sv)).procedural_filters_json.is_empty());
    EXPECT(blocker.page_resources_for_url(url("file:///tmp/example.com.html"sv)).injected_script.is_empty());
}

TEST_CASE(remove_node_text_pre_execution_policy_is_literal_inline_and_host_scoped)
{
    auto& blocker = make_blocker({
        "example.com##+js(remove-node-text, script, document.write)"_string,
        "example.com##+js(rmnt.js, script, popunder)"_string,
        "example.com##+js(remove-node-text, script, /decodeURIComponent|popundersPerIP/i)"_string,
        "example.com##+js(remove-node-text, div, document.write)"_string,
        "safe.example.com#@#+js(remove-node-text, script, document.write)"_string,
    });

    auto resources = blocker.page_resources_for_url(url("https://www.example.com/page"sv));
    EXPECT(resources.pre_execution_script_text_filters_json == R"(["document.write","popunder"])"sv);
    EXPECT(!resources.pre_execution_script_text_filters_incomplete);

    auto excepted = blocker.page_resources_for_url(url("https://safe.example.com/page"sv));
    EXPECT(excepted.pre_execution_script_text_filters_json == R"(["popunder"])"sv);
    EXPECT(!excepted.pre_execution_script_text_filters_incomplete);
    auto other_host = blocker.page_resources_for_url(url("https://other.test/page"sv));
    EXPECT(other_host.pre_execution_script_text_filters_json == "[]"sv);
    EXPECT(!other_host.pre_execution_script_text_filters_incomplete);
}

TEST_CASE(remove_node_text_pre_execution_policy_overflow_is_explicit_and_empty)
{
    Vector<String> rules;
    for (size_t index = 0; index < 33; ++index)
        rules.append(MUST(String::formatted("example.com##+js(remove-node-text, script, token-{})", index)));
    auto& blocker = make_blocker(move(rules));
    auto resources = blocker.page_resources_for_url(url("https://example.com/page"sv));
    EXPECT(resources.pre_execution_script_text_filters_json.is_empty());
    EXPECT(resources.pre_execution_script_text_filters_incomplete);
}

TEST_CASE(non_function_scriptlet_resources_are_rejected)
{
    auto& blocker = make_blocker({ "example.com##.a"_string });
    auto generation = blocker.generation();
    // A statement-form script would run at injection time merely by being named; only declarations are admitted.
    auto pack = R"({"version":1,"resources":[{"name":"bad.js","kind":{"mime":"application/javascript"},"content":"YWxlcnQoMSk="}]})"sv;
    EXPECT(blocker.set_resource_pack_from_bytes(pack.bytes()).is_error());
    EXPECT_EQ(blocker.generation(), generation);
}

TEST_CASE(picked_cosmetic_filter_validation)
{
    EXPECT(ContentBlocker::is_valid_cosmetic_filter("example.com##.ad"sv));
    EXPECT(ContentBlocker::is_valid_cosmetic_filter("example.com##div > .banner"sv));
    EXPECT(!ContentBlocker::is_valid_cosmetic_filter("||example.com^"sv));
    EXPECT(!ContentBlocker::is_valid_cosmetic_filter("example.com##.a\nexample.com##.b"sv));
}

}
