/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/StringBuilder.h>
#include <LibWeb/ContentBlocking/SelectorCandidate.h>

namespace Web::ContentBlocking {

struct ParsedCompoundSelector {
    Optional<StringView> tag_name;
    Optional<StringView> id;
    Vector<StringView> classes;
};

static bool is_ascii_alpha(u8 ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

static bool is_ascii_identifier_start(u8 ch)
{
    return is_ascii_alpha(ch) || ch == '_';
}

static bool is_ascii_identifier_continue(u8 ch)
{
    return is_ascii_identifier_start(ch) || (ch >= '0' && ch <= '9') || ch == '-';
}

static bool is_valid_identifier(StringView identifier)
{
    if (identifier.is_empty() || identifier.bytes().size() > SelectorCandidateUtility::maximum_identifier_bytes || !is_ascii_identifier_start(static_cast<u8>(identifier[0])))
        return false;
    for (auto ch : identifier.bytes().slice(1)) {
        if (!is_ascii_identifier_continue(ch))
            return false;
    }
    return true;
}

static bool is_valid_tag(StringView tag_name)
{
    if (tag_name.is_empty() || tag_name.bytes().size() > SelectorCandidateUtility::maximum_identifier_bytes || !is_ascii_alpha(static_cast<u8>(tag_name[0])))
        return false;
    for (auto ch : tag_name.bytes().slice(1)) {
        if (!is_ascii_identifier_continue(ch))
            return false;
    }
    // Element tag names are serialized in HTML's lowercase form by this utility.
    for (auto ch : tag_name.bytes()) {
        if (ch >= 'A' && ch <= 'Z')
            return false;
    }
    return true;
}

static Optional<ParsedCompoundSelector> parse_compound_selector(StringView selector)
{
    if (selector.is_empty() || selector.bytes().size() > SelectorCandidateUtility::maximum_selector_bytes)
        return {};

    ParsedCompoundSelector parsed;
    size_t offset = 0;
    auto consume_identifier = [&](size_t& position) -> Optional<StringView> {
        auto start = position;
        if (position >= selector.bytes().size() || !is_ascii_identifier_start(static_cast<u8>(selector[position])))
            return {};
        ++position;
        while (position < selector.bytes().size() && is_ascii_identifier_continue(static_cast<u8>(selector[position])))
            ++position;
        auto identifier = selector.substring_view(start, position - start);
        if (identifier.bytes().size() > SelectorCandidateUtility::maximum_identifier_bytes)
            return {};
        return identifier;
    };

    if (is_ascii_alpha(static_cast<u8>(selector[0]))) {
        parsed.tag_name = consume_identifier(offset);
        if (!parsed.tag_name.has_value() || !is_valid_tag(*parsed.tag_name))
            return {};
    }

    while (offset < selector.bytes().size()) {
        auto marker = selector[offset++];
        auto identifier = consume_identifier(offset);
        if (!identifier.has_value() || !is_valid_identifier(*identifier))
            return {};
        if (marker == '#') {
            if (parsed.id.has_value())
                return {};
            parsed.id = *identifier;
        } else if (marker == '.') {
            if (parsed.classes.size() >= SelectorCandidateUtility::maximum_classes_per_element)
                return {};
            parsed.classes.append(*identifier);
        } else {
            return {};
        }
    }

    if (!parsed.tag_name.has_value() && !parsed.id.has_value() && parsed.classes.is_empty())
        return {};
    return parsed;
}

static bool snapshot_matches(ParsedCompoundSelector const& selector, SelectorElementSnapshot const& element)
{
    if (selector.tag_name.has_value() && !element.tag_name.bytes_as_string_view().equals_ignoring_ascii_case(*selector.tag_name))
        return false;
    if (selector.id.has_value() && (!element.id.has_value() || element.id->bytes_as_string_view() != *selector.id))
        return false;
    for (auto class_name : selector.classes) {
        bool has_class = false;
        for (auto const& element_class : element.class_names) {
            if (element_class.bytes_as_string_view() == class_name) {
                has_class = true;
                break;
            }
        }
        if (!has_class)
            return false;
    }
    return true;
}

static bool snapshots_equal(SelectorElementSnapshot const& a, SelectorElementSnapshot const& b)
{
    if (a.tag_name != b.tag_name || a.id != b.id || a.class_names.size() != b.class_names.size())
        return false;
    for (size_t i = 0; i < a.class_names.size(); ++i) {
        if (a.class_names[i] != b.class_names[i])
            return false;
    }
    return true;
}

static bool preview_has_valid_element_identities(SelectorPreviewSnapshot const& preview)
{
    if (preview.document_scope_id == 0)
        return false;

    HashTable<u64> identities;
    for (auto const& element : preview.elements) {
        if (element.element_id == 0 || identities.set(element.element_id) != AK::HashSetResult::InsertedNewEntry)
            return false;
    }
    return true;
}

static ErrorOr<SelectorCandidate> make_candidate(String selector, SelectorElementSnapshot const& target, SelectorPreviewSnapshot const& preview)
{
    auto match_count = TRY(SelectorCandidateUtility::preview_match_count(selector, preview));
    auto parsed = parse_compound_selector(selector.bytes_as_string_view());
    VERIFY(parsed.has_value());
    size_t target_identity_count = 0;
    bool target_metadata_matches = false;
    for (auto const& element : preview.elements) {
        if (element.element_id == target.element_id) {
            ++target_identity_count;
            target_metadata_matches = snapshots_equal(element, target);
        }
    }
    bool target_identity_is_valid = target.element_id != 0
        && target_identity_count == 1
        && target_metadata_matches
        && preview_has_valid_element_identities(preview);
    bool complete_preview = match_count.preview_is_complete && target_identity_is_valid;
    return SelectorCandidate {
        .selector = move(selector),
        .matching_elements = match_count.matching_elements,
        .document_scope_id = preview.document_scope_id,
        .preview_is_complete = complete_preview,
        .target_identity_is_valid = target_identity_is_valid,
        .uniquely_identifies_target = complete_preview && match_count.matching_elements == 1 && snapshot_matches(*parsed, target),
    };
}

static ErrorOr<void> append_candidate(Vector<SelectorCandidate>& candidates, String selector, SelectorElementSnapshot const& target, SelectorPreviewSnapshot const& preview)
{
    for (auto const& existing : candidates) {
        if (existing.selector == selector)
            return {};
    }
    if (candidates.size() >= SelectorCandidateUtility::maximum_candidates)
        return {};
    candidates.append(TRY(make_candidate(move(selector), target, preview)));
    return {};
}

static ErrorOr<String> selector_with(StringView base, char marker, StringView identifier)
{
    StringBuilder builder;
    builder.append(base);
    builder.append(marker);
    builder.append(identifier);
    auto selector = TRY(builder.to_string());
    if (selector.bytes().size() > SelectorCandidateUtility::maximum_selector_bytes)
        return Error::from_string_literal("Refined picker selector exceeds 512 bytes");
    return selector;
}

ErrorOr<SelectorPreviewCount> SelectorCandidateUtility::preview_match_count(StringView selector, SelectorPreviewSnapshot const& preview)
{
    if (preview.elements.size() > maximum_preview_elements)
        return Error::from_string_literal("Picker preview exceeds 5,000 element snapshots");
    auto parsed = parse_compound_selector(selector);
    if (!parsed.has_value())
        return Error::from_string_literal("Picker selector is outside the supported safe subset");

    size_t matches = 0;
    bool all_elements_valid = true;
    for (auto const& element : preview.elements) {
        if (!is_valid_tag(element.tag_name.bytes_as_string_view()) || element.class_names.size() > maximum_classes_per_element) {
            all_elements_valid = false;
            continue;
        }
        if (element.id.has_value() && !is_valid_identifier(element.id->bytes_as_string_view())) {
            all_elements_valid = false;
            continue;
        }
        bool classes_valid = true;
        for (auto const& class_name : element.class_names) {
            if (!is_valid_identifier(class_name.bytes_as_string_view())) {
                classes_valid = false;
                break;
            }
        }
        if (!classes_valid) {
            all_elements_valid = false;
            continue;
        }
        if (snapshot_matches(*parsed, element))
            ++matches;
    }
    return SelectorPreviewCount {
        .matching_elements = matches,
        .document_scope_id = preview.document_scope_id,
        .preview_is_complete = preview.is_complete && all_elements_valid && preview_has_valid_element_identities(preview),
    };
}

ErrorOr<Vector<SelectorCandidate>> SelectorCandidateUtility::candidates(SelectorElementSnapshot const& target, SelectorPreviewSnapshot const& preview)
{
    if (!is_valid_tag(target.tag_name.bytes_as_string_view()) || target.class_names.size() > maximum_classes_per_element)
        return Error::from_string_literal("Picker target has invalid or excessive element metadata");

    Vector<SelectorCandidate> result;
    auto tag = target.tag_name.bytes_as_string_view();
    bool valid_id = target.id.has_value() && is_valid_identifier(target.id->bytes_as_string_view());
    if (valid_id) {
        TRY(append_candidate(result, TRY(selector_with(""sv, '#', target.id->bytes_as_string_view())), target, preview));
        TRY(append_candidate(result, TRY(selector_with(tag, '#', target.id->bytes_as_string_view())), target, preview));
    }
    TRY(append_candidate(result, MUST(String::from_utf8(tag.bytes())), target, preview));

    for (auto const& class_name : target.class_names) {
        auto class_view = class_name.bytes_as_string_view();
        if (!is_valid_identifier(class_view))
            continue;
        TRY(append_candidate(result, TRY(selector_with(""sv, '.', class_view)), target, preview));
        TRY(append_candidate(result, TRY(selector_with(tag, '.', class_view)), target, preview));
        if (result.size() >= maximum_candidates)
            break;
    }
    return result;
}

ErrorOr<Vector<SelectorCandidate>> SelectorCandidateUtility::refine(StringView current_selector, SelectorElementSnapshot const& target, SelectorPreviewSnapshot const& preview)
{
    auto parsed = parse_compound_selector(current_selector);
    if (!parsed.has_value() || !is_valid_tag(target.tag_name.bytes_as_string_view()) || target.class_names.size() > maximum_classes_per_element || !snapshot_matches(*parsed, target))
        return Error::from_string_literal("Current picker selector is invalid or does not match the target");

    Vector<SelectorCandidate> result;
    TRY(append_candidate(result, MUST(String::from_utf8(current_selector.bytes())), target, preview));
    if (!parsed->id.has_value() && target.id.has_value() && is_valid_identifier(target.id->bytes_as_string_view()))
        TRY(append_candidate(result, TRY(selector_with(current_selector, '#', target.id->bytes_as_string_view())), target, preview));

    for (auto const& class_name : target.class_names) {
        auto class_view = class_name.bytes_as_string_view();
        if (!is_valid_identifier(class_view))
            continue;
        bool selector_already_has_class = false;
        for (auto existing : parsed->classes) {
            if (existing == class_view) {
                selector_already_has_class = true;
                break;
            }
        }
        if (selector_already_has_class)
            continue;
        TRY(append_candidate(result, TRY(selector_with(current_selector, '.', class_view)), target, preview));
        if (result.size() >= maximum_candidates)
            break;
    }
    return result;
}

ErrorOr<SelectorActionRequest> SelectorCandidateUtility::prepare_action(StringView selector, SelectorAction action, u64 document_scope_id)
{
    if (!parse_compound_selector(selector).has_value())
        return Error::from_string_literal("Picker action requires a valid selector from the safe subset");
    SelectorActionRequest request {
        .action = action,
        .selector = TRY(String::from_utf8(selector.bytes())),
        .document_scope_id = document_scope_id,
        .unscoped_cosmetic_rule_suffix = {},
    };
    switch (action) {
    case SelectorAction::ZapTemporarily:
        break;
    case SelectorAction::SavePersonalFilter: {
        StringBuilder builder;
        builder.append("##"sv);
        builder.append(selector);
        request.unscoped_cosmetic_rule_suffix = TRY(builder.to_string());
        break;
    }
    default:
        return Error::from_string_literal("Invalid picker action");
    }
    return request;
}

}
