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
    auto directives = blocker.query_document_csp(document, source, "GET"sv, ContentBlocker::ResourceType::Document);
    EXPECT(!directives.is_empty());
    EXPECT(blocker.query_document_csp(document, source, "GET"sv, ContentBlocker::ResourceType::Script).is_empty());
    EXPECT(blocker.query_document_csp(url("https://safe.csp.example/page"sv), source, "GET"sv, ContentBlocker::ResourceType::Document).is_empty());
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

}
