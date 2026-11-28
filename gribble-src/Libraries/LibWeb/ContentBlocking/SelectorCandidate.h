/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWeb/Export.h>

namespace Web::ContentBlocking {

struct SelectorElementSnapshot {
    u64 element_id { 0 };
    String tag_name;
    Optional<String> id;
    Vector<String> class_names;
};

struct SelectorCandidate {
    String selector;
    size_t matching_elements { 0 };
    u64 document_scope_id { 0 };
    bool preview_is_complete { false };
    bool target_identity_is_valid { false };
    bool uniquely_identifies_target { false };
};

struct SelectorPreviewSnapshot {
    u64 document_scope_id { 0 };
    ReadonlySpan<SelectorElementSnapshot const> elements;
    bool is_complete { false };
};

struct SelectorPreviewCount {
    size_t matching_elements { 0 };
    u64 document_scope_id { 0 };
    bool preview_is_complete { false };
};

enum class SelectorAction : u8 {
    ZapTemporarily,
    SavePersonalFilter,
};

struct SelectorActionRequest {
    SelectorAction action { SelectorAction::ZapTemporarily };
    String selector;
    u64 document_scope_id { 0 };
    // `##selector` suffix only. A caller must prepend an independently validated
    // site scope before it can be used as a persistent filter.
    Optional<String> unscoped_cosmetic_rule_suffix;
};

// A narrow selector language used only for picker previews. It accepts a single
// compound selector made from an ASCII tag, one id and bounded class names. No
// pseudo-classes, attributes, combinators, escapes or arbitrary selector syntax.
class WEB_API SelectorCandidateUtility {
public:
    static constexpr size_t maximum_selector_bytes = 512;
    static constexpr size_t maximum_identifier_bytes = 128;
    static constexpr size_t maximum_classes_per_element = 32;
    static constexpr size_t maximum_preview_elements = 5000;
    static constexpr size_t maximum_candidates = 16;

    static ErrorOr<Vector<SelectorCandidate>> candidates(SelectorElementSnapshot const& target, SelectorPreviewSnapshot const& preview);
    static ErrorOr<Vector<SelectorCandidate>> refine(StringView current_selector, SelectorElementSnapshot const& target, SelectorPreviewSnapshot const& preview);
    static ErrorOr<SelectorPreviewCount> preview_match_count(StringView selector, SelectorPreviewSnapshot const& preview);
    static ErrorOr<SelectorActionRequest> prepare_action(StringView selector, SelectorAction, u64 document_scope_id);
};

}
