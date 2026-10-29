/*
 * Copyright (c) 2021, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2025, Tim Ledbetter <tim.ledbetter@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/Error.h>
#include <AK/Noncopyable.h>
#include <AK/String.h>
#include <AK/Utf16FlyString.h>
#include <AK/Utf16String.h>
#include <AK/kmalloc.h>
#include <LibURL/URL.h>
#include <LibWeb/Export.h>
#include <LibWeb/Fetch/Infrastructure/HTTP/Requests.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>

namespace Web {

class WEB_API ContentBlocker {
    AK_MAKE_NONCOPYABLE(ContentBlocker);
    AK_MAKE_NONMOVABLE(ContentBlocker);

public:
    AK_ALLOC_WITH_KMALLOC;

    enum class ResourceType : u8 {
        Document,
        Font,
        Image,
        Media,
        Object,
        Other,
        Ping,
        Script,
        Stylesheet,
        Subdocument,
        WebSocket,
        XMLHttpRequest,
    };

    struct NetworkDecision {
        bool valid { false };
        bool should_block { false };
        bool important { false };
        DynamicBlockingAction dynamic_action { DynamicBlockingAction::Noop };
        Optional<DynamicBlockingRule> matched_dynamic_rule;
        String redirect_data_url {};
        String rewritten_url {};
        String matched_filter {};
        String matched_exception {};
        u64 generation { 0 };
    };

    static ContentBlocker& the();

    bool has_rules() const { return m_engine != nullptr || m_dynamic_rules.rule_count() > 0; }
    bool has_cosmetic_rules() const { return m_has_cosmetic_rules; }

    bool is_filtered(URL::URL const&) const;
    bool is_filtered(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method = {}) const;
    bool is_filtered(URL::URL const&, URL::URL const& source_url, Optional<Fetch::Infrastructure::Request::Destination> const&, Optional<Fetch::Infrastructure::Request::InitiatorType> const&, Fetch::Infrastructure::Request::Mode, StringView method = {}) const;
    NetworkDecision query(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method) const;
    String query_document_csp(URL::URL const&, URL::URL const& source_url, StringView method, ResourceType) const;
    u64 generation() const { return m_generation; }
    ErrorOr<void> set_patterns(ReadonlySpan<String>);
    ErrorOr<void> set_rules_from_bytes(ReadonlyBytes);
    ErrorOr<void> set_resource_pack_from_bytes(ReadonlyBytes);
    ErrorOr<void> set_rules_and_resource_pack_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack);
    // Replaces the static engine, redirect-resource pack, and dynamic rules as one snapshot.
    // Invalid input preserves the currently published snapshot and generation.
    ErrorOr<void> set_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules);
    // Constructs and validates the same candidate snapshot as set_policy_from_bytes(),
    // then releases it without changing the live policy or generation. This does not
    // promise diagnostics for unsupported individual static filter lines.
    ErrorOr<void> validate_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules) const;

    Utf16String cosmetic_style_sheet_for_url(URL::URL const&) const;
    Utf16String cosmetic_style_sheet_for_url(URL::URL const&, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const;
    bool has_generic_cosmetic_selectors_for_url(URL::URL const&, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const;

    static ResourceType resource_type_from_fetch_metadata(Optional<Fetch::Infrastructure::Request::Destination> const&, Optional<Fetch::Infrastructure::Request::InitiatorType> const&, Fetch::Infrastructure::Request::Mode);
    static URL::URL source_url_for_matching(URL::URL const&);

private:
    struct StagedPolicy {
        AK_MAKE_NONCOPYABLE(StagedPolicy);

    public:
        StagedPolicy() = default;
        StagedPolicy(StagedPolicy&&);
        StagedPolicy& operator=(StagedPolicy&&);
        ~StagedPolicy();

        void* take_engine();

        void* engine { nullptr };
        bool has_cosmetic_rules { false };
        ByteBuffer resource_pack;
        DynamicContentBlockingRules dynamic_rules;
    };

    static ErrorOr<StagedPolicy> stage_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules);

    ContentBlocker();
    ~ContentBlocker();

    bool m_has_cosmetic_rules { false };
    void* m_engine { nullptr };
    u64 m_generation { 0 };
    ByteBuffer m_resource_pack;
    DynamicContentBlockingRules m_dynamic_rules;
};

}
