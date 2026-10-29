/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWeb/ContentBlocking/SelectorCandidate.h>

using namespace Web::ContentBlocking;

static String string_from_ascii(StringView value)
{
    return MUST(String::from_utf8(value.bytes()));
}

static u64 next_test_element_id()
{
    static u64 next_id = 1;
    return next_id++;
}

static SelectorElementSnapshot make_element(StringView tag, Optional<StringView> id = {}, ReadonlySpan<StringView const> classes = {})
{
    SelectorElementSnapshot element {
        .element_id = next_test_element_id(),
        .tag_name = string_from_ascii(tag),
        .id = {},
        .class_names = {},
    };
    if (id.has_value())
        element.id = string_from_ascii(*id);
    for (auto class_name : classes)
        element.class_names.append(string_from_ascii(class_name));
    return element;
}

static SelectorPreviewSnapshot make_preview(u64 scope_id, Vector<SelectorElementSnapshot> const& elements, bool complete)
{
    return { .document_scope_id = scope_id, .elements = { elements.data(), elements.size() }, .is_complete = complete };
}

TEST_CASE(selector_candidates_count_matches_and_prove_uniqueness_only_for_complete_preview)
{
    StringView target_classes[] { "ad"sv, "sponsor"sv };
    auto target = make_element("div"sv, "ad-banner"sv, target_classes);
    Vector<SelectorElementSnapshot> elements;
    elements.append(target);
    StringView ad_class[] { "ad"sv };
    elements.append(make_element("aside"sv, {}, ad_class));
    elements.append(make_element("div"sv, "other"sv));

    auto preview = make_preview(41, elements, true);
    auto candidates = MUST(SelectorCandidateUtility::candidates(target, preview));
    auto id_candidate = candidates.first_matching([](auto const& candidate) { return candidate.selector == "#ad-banner"sv; });
    ASSERT(id_candidate.has_value());
    EXPECT_EQ(id_candidate->matching_elements, 1u);
    EXPECT(id_candidate->preview_is_complete);
    EXPECT_EQ(id_candidate->document_scope_id, 41u);
    EXPECT(id_candidate->uniquely_identifies_target);

    auto class_candidate = candidates.first_matching([](auto const& candidate) { return candidate.selector == ".ad"sv; });
    ASSERT(class_candidate.has_value());
    EXPECT_EQ(class_candidate->matching_elements, 2u);
    EXPECT(!class_candidate->uniquely_identifies_target);

    auto incomplete_preview = make_preview(41, elements, false);
    auto incomplete_candidates = MUST(SelectorCandidateUtility::candidates(target, incomplete_preview));
    auto incomplete_id = incomplete_candidates.first_matching([](auto const& candidate) { return candidate.selector == "#ad-banner"sv; });
    ASSERT(incomplete_id.has_value());
    EXPECT_EQ(incomplete_id->matching_elements, 1u);
    EXPECT(!incomplete_id->preview_is_complete);
    EXPECT(!incomplete_id->uniquely_identifies_target);
}

TEST_CASE(selector_target_identity_must_appear_exactly_once_in_preview)
{
    StringView classes[] { "ad"sv };
    auto target = make_element("div"sv, "same-metadata"sv, classes);
    auto metadata_clone = make_element("div"sv, "same-metadata"sv, classes);
    Vector<SelectorElementSnapshot> omitted_target_elements;
    omitted_target_elements.append(metadata_clone);
    auto omitted_target_preview = make_preview(12, omitted_target_elements, true);
    auto omitted_candidates = MUST(SelectorCandidateUtility::candidates(target, omitted_target_preview));
    auto omitted_id = omitted_candidates.first_matching([](auto const& candidate) { return candidate.selector == "#same-metadata"sv; });
    ASSERT(omitted_id.has_value());
    EXPECT(!omitted_id->preview_is_complete);
    EXPECT(!omitted_id->target_identity_is_valid);
    EXPECT(!omitted_id->uniquely_identifies_target);

    Vector<SelectorElementSnapshot> duplicate_identity_elements;
    duplicate_identity_elements.append(target);
    duplicate_identity_elements.append(target);
    auto duplicate_preview = make_preview(12, duplicate_identity_elements, true);
    auto duplicate_count = MUST(SelectorCandidateUtility::preview_match_count("#same-metadata"sv, duplicate_preview));
    EXPECT(!duplicate_count.preview_is_complete);
    auto duplicate_candidates = MUST(SelectorCandidateUtility::candidates(target, duplicate_preview));
    auto duplicate_id = duplicate_candidates.first_matching([](auto const& candidate) { return candidate.selector == "#same-metadata"sv; });
    ASSERT(duplicate_id.has_value());
    EXPECT(!duplicate_id->target_identity_is_valid);
    EXPECT(!duplicate_id->uniquely_identifies_target);

    auto zero_identity = target;
    zero_identity.element_id = 0;
    Vector<SelectorElementSnapshot> zero_identity_elements;
    zero_identity_elements.append(zero_identity);
    auto zero_preview = make_preview(12, zero_identity_elements, true);
    EXPECT(!MUST(SelectorCandidateUtility::preview_match_count("#same-metadata"sv, zero_preview)).preview_is_complete);
}

TEST_CASE(selector_refinement_adds_only_target_identifiers_and_classes)
{
    StringView classes[] { "advertisement"sv, "sponsor"sv };
    auto target = make_element("div"sv, "promo-card"sv, classes);
    Vector<SelectorElementSnapshot> elements;
    elements.append(target);
    elements.append(make_element("div"sv, "other-card"sv, classes));
    auto preview = make_preview(9, elements, true);

    auto refined = MUST(SelectorCandidateUtility::refine("div.advertisement"sv, target, preview));
    auto id_refinement = refined.first_matching([](auto const& candidate) { return candidate.selector == "div.advertisement#promo-card"sv; });
    ASSERT(id_refinement.has_value());
    EXPECT_EQ(id_refinement->matching_elements, 1u);
    EXPECT(id_refinement->uniquely_identifies_target);
    auto class_refinement = refined.first_matching([](auto const& candidate) { return candidate.selector == "div.advertisement.sponsor"sv; });
    ASSERT(class_refinement.has_value());
    EXPECT_EQ(class_refinement->matching_elements, 2u);

    EXPECT(SelectorCandidateUtility::refine(".missing"sv, target, preview).is_error());
}

TEST_CASE(selector_preview_rejects_unsupported_syntax_and_oversized_snapshot)
{
    auto element = make_element("div"sv, {}, {});
    Vector<SelectorElementSnapshot> elements;
    elements.append(element);
    auto preview = make_preview(2, elements, true);
    for (auto selector : { ":has(.ad)"sv, "div > .ad"sv, "[class=ad]"sv, ".ad, .sponsor"sv, ".bad\\20 id"sv })
        EXPECT(SelectorCandidateUtility::preview_match_count(selector, preview).is_error());

    Vector<SelectorElementSnapshot> oversized;
    oversized.ensure_capacity(SelectorCandidateUtility::maximum_preview_elements + 1);
    for (size_t i = 0; i <= SelectorCandidateUtility::maximum_preview_elements; ++i)
        oversized.append(make_element("div"sv));
    EXPECT(SelectorCandidateUtility::preview_match_count("div"sv, make_preview(2, oversized, false)).is_error());
}

TEST_CASE(selector_utility_bounds_selector_and_target_metadata_size)
{
    auto target = make_element("div"sv);
    Vector<SelectorElementSnapshot> elements;
    elements.append(target);
    auto preview = make_preview(5, elements, true);

    StringBuilder long_selector_builder;
    long_selector_builder.append("div#"sv);
    long_selector_builder.append_repeated('a', SelectorCandidateUtility::maximum_selector_bytes);
    auto long_selector = MUST(long_selector_builder.to_string());
    EXPECT(SelectorCandidateUtility::preview_match_count(long_selector.bytes_as_string_view(), preview).is_error());
    EXPECT(SelectorCandidateUtility::prepare_action(long_selector.bytes_as_string_view(), SelectorAction::ZapTemporarily, 5).is_error());

    SelectorElementSnapshot too_many_classes {
        .element_id = next_test_element_id(),
        .tag_name = string_from_ascii("div"sv),
        .id = {},
        .class_names = {},
    };
    for (size_t i = 0; i <= SelectorCandidateUtility::maximum_classes_per_element; ++i)
        too_many_classes.class_names.append(string_from_ascii("ad"sv));
    EXPECT(SelectorCandidateUtility::candidates(too_many_classes, preview).is_error());
}

TEST_CASE(selector_zap_and_site_scoped_filter_suffix_actions_are_distinct_and_do_not_persist)
{
    auto zap = MUST(SelectorCandidateUtility::prepare_action(".ad"sv, SelectorAction::ZapTemporarily, 77));
    EXPECT_EQ(zap.action, SelectorAction::ZapTemporarily);
    EXPECT_EQ(zap.document_scope_id, 77u);
    EXPECT(!zap.unscoped_cosmetic_rule_suffix.has_value());

    auto save = MUST(SelectorCandidateUtility::prepare_action(".ad"sv, SelectorAction::SavePersonalFilter, 77));
    EXPECT_EQ(save.action, SelectorAction::SavePersonalFilter);
    EXPECT_EQ(save.document_scope_id, 77u);
    ASSERT(save.unscoped_cosmetic_rule_suffix.has_value());
    EXPECT_EQ(*save.unscoped_cosmetic_rule_suffix, "##.ad"sv);

    EXPECT(SelectorCandidateUtility::prepare_action(".ad:has(img)"sv, SelectorAction::SavePersonalFilter, 77).is_error());
    EXPECT(SelectorCandidateUtility::prepare_action(".ad"sv, static_cast<SelectorAction>(255), 77).is_error());
}
