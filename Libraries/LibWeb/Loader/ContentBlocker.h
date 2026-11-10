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
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibURL/URL.h>
#include <LibWeb/Export.h>
#include <LibWeb/Fetch/Infrastructure/HTTP/Requests.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebCommon/WebView/ContentBlockerSocialEmbedTags.h>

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
        Popup,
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
        bool static_filter_matched { false };
        bool static_exception_matched { false };
        bool has_redirect_action { false };
        bool has_rewrite_action { false };
        DynamicBlockingAction dynamic_action { DynamicBlockingAction::Noop };
        Optional<DynamicBlockingRule> matched_dynamic_rule;
        String redirect_data_url {};
        String rewritten_url {};
        String matched_filter {};
        String matched_exception {};
        u64 generation { 0 };
    };

    enum class CnameAliasOutcome : u8 {
        CandidateReady,
        NotEligible,
        ContinueOriginal,
        Block,
        StaleGeneration,
        Unsupported,
    };

    struct CnameAliasDecision {
        CnameAliasOutcome outcome { CnameAliasOutcome::Unsupported };
        u64 generation { 0 };
        bool important { false };
        bool static_filter_matched { false };
        bool static_exception_matched { false };
        String matched_filter {};
    };

    enum class DecisionPurpose : u8 {
        Original,
        CnameAlias,
    };

    // Immutable result plus the exact query inputs. Construction is restricted
    // to ContentBlocker so callers cannot attach an unrelated decision later.
    class BoundNetworkDecision {
    public:
        BoundNetworkDecision(BoundNetworkDecision const&) = default;
        BoundNetworkDecision(BoundNetworkDecision&&) = default;

        NetworkDecision const& decision() const { return m_decision; }
        URL::URL const& request_url() const { return m_request_url; }
        URL::URL const& source_url() const { return m_source_url; }
        URL::URL const& requesting_document_url() const { return m_requesting_document_url; }
        bool requesting_document_url_is_authoritative() const { return m_requesting_document_url_is_authoritative; }
        u64 document_token() const { return m_document_token; }
        u64 document_epoch() const { return m_document_epoch; }
        ResourceType resource_type() const { return m_resource_type; }
        StringView method() const { return m_method; }
        u64 generation() const { return m_generation; }
        DecisionPurpose purpose() const { return m_purpose; }
        StringView alias_candidate_host() const { return m_alias_candidate_host; }

    private:
        friend class ContentBlocker;
        BoundNetworkDecision(NetworkDecision, URL::URL, URL::URL, URL::URL, bool requesting_document_url_is_authoritative, u64 document_token, u64 document_epoch, ResourceType, String, u64 generation, DecisionPurpose, String);

        NetworkDecision m_decision;
        URL::URL m_request_url;
        URL::URL m_source_url;
        URL::URL m_requesting_document_url;
        bool m_requesting_document_url_is_authoritative { false };
        u64 m_document_token { 0 };
        u64 m_document_epoch { 0 };
        ResourceType m_resource_type { ResourceType::Other };
        String m_method;
        u64 m_generation { 0 };
        DecisionPurpose m_purpose { DecisionPurpose::Original };
        String m_alias_candidate_host;
    };

    struct CnameAliasQueryResult {
        CnameAliasOutcome outcome { CnameAliasOutcome::Unsupported };
        Optional<BoundNetworkDecision> bound_decision;
    };

    static ContentBlocker& the();

    bool has_rules() const { return m_engine != nullptr || m_dynamic_rules.rule_count() > 0; }
    bool has_cosmetic_rules() const { return m_has_cosmetic_rules; }
    // Status of the accepted combined procedural snapshot; no per-list attribution is available.
    bool procedural_cosmetic_snapshot_incomplete() const;

    bool is_filtered(URL::URL const&) const;
    bool is_filtered(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method = {}) const;
    bool is_filtered(URL::URL const&, URL::URL const& source_url, Optional<Fetch::Infrastructure::Request::Destination> const&, Optional<Fetch::Infrastructure::Request::InitiatorType> const&, Fetch::Infrastructure::Request::Mode, StringView method = {}) const;
    NetworkDecision query(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method) const;
    // Evaluates only the static filter engine. Dynamic rules are intentionally omitted for popup matching.
    bool matches_static_filter(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method) const;
    // Returns whether an already-computed original request decision is a clean
    // no-match eligible for a future CNAME alias check. Does not perform lookup.
    static bool is_eligible_for_cname_alias_check(NetworkDecision const&);
    BoundNetworkDecision query_bound(URL::URL const& request_url, URL::URL const& source_url, URL::URL const& requesting_document_url, bool requesting_document_url_is_authoritative, u64 document_token, u64 document_epoch, ResourceType, StringView method) const;
    // Queries an alias derived internally by replacing only the original URL's
    // host. The resolver candidate and current document identity are explicit.
    CnameAliasQueryResult query_cname_alias(BoundNetworkDecision const& original, URL::Host const& candidate_host, size_t chain_member_count, bool chain_is_complete, u64 current_document_token, u64 current_document_epoch) const;
    // Composes two query-created decisions only when their full request bindings match.
    CnameAliasDecision decide_cname_alias(BoundNetworkDecision const& original, BoundNetworkDecision const& alias) const;
    // Checks only `$cname` exceptions against the original document URL. It
    // does not query or block a resolved alias.
    bool matches_cname_exception(URL::URL const& original_document_url) const;
    Vector<String> query_document_csp(URL::URL const&, URL::URL const& source_url, StringView method, ResourceType) const;
    u64 generation() const { return m_generation; }
    bool debug_attribution_enabled() const { return m_debug_attribution_enabled; }
    u8 active_social_embed_tag_mask() const { return m_active_social_embed_tag_mask; }
    ErrorOr<void> set_patterns(ReadonlySpan<String>);
    ErrorOr<void> set_rules_from_bytes(ReadonlyBytes);
    ErrorOr<void> set_resource_pack_from_bytes(ReadonlyBytes);
    ErrorOr<void> set_rules_and_resource_pack_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack);
    // Replaces the static engine, redirect-resource pack, and dynamic rules as one snapshot.
    // Invalid input preserves the currently published snapshot and generation.
    ErrorOr<void> set_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution = false, u8 active_tag_mask = 0);
    ErrorOr<void> set_policy_from_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution = false, u8 active_tag_mask = 0);
    // Constructs and validates the same candidate snapshot as set_policy_from_bytes(),
    // then releases it without changing the live policy or generation. This does not
    // promise diagnostics for unsupported individual static filter lines.
    ErrorOr<void> validate_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution = false, u8 active_tag_mask = 0) const;
    ErrorOr<void> validate_policy_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution = false, u8 active_tag_mask = 0) const;

    // Cosmetic work for one document that a style sheet cannot express.
    struct PageResources {
        // A JSON array of procedural filters for the in-page evaluator, or empty.
        String procedural_filters_json;
        // Composed scriptlet source from the packaged resource pack, or empty.
        String injected_script;
        // JSON array of literal `remove-node-text` include patterns applied before inline
        // script preparation. Incomplete snapshots are empty and marked explicitly.
        String pre_execution_script_text_filters_json;
        bool pre_execution_script_text_filters_incomplete { false };
    };
    PageResources page_resources_for_url(URL::URL const&) const;
    // Whether the text is one well-formed cosmetic filter line (for rules created by the element picker).
    static bool is_valid_cosmetic_filter(StringView);

    Utf16String cosmetic_style_sheet_for_url(URL::URL const&) const;
    Utf16String cosmetic_style_sheet_for_url(URL::URL const&, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const;
    bool has_generic_cosmetic_selectors_for_url(URL::URL const&, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const;

    static ResourceType resource_type_from_fetch_metadata(Optional<Fetch::Infrastructure::Request::Destination> const&, Optional<Fetch::Infrastructure::Request::InitiatorType> const&, Fetch::Infrastructure::Request::Mode);
    static URL::URL source_url_for_matching(URL::URL const&);

private:
    struct CnameAliasContext {
        URL::URL original_request_url;
        URL::URL alias_request_url;
        URL::URL requesting_document_url;
        size_t alias_chain_member_count { 0 };
        bool alias_chain_is_complete { false };
        bool requesting_document_url_is_authoritative { false };
    };

    // Lower-level pure combination is private; public callers must use bound
    // query results so they cannot pair decisions with unrelated context.
    CnameAliasDecision decide_cname_alias(NetworkDecision const& original, NetworkDecision const& alias, CnameAliasContext const&) const;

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
        bool debug_attribution { false };
        u8 active_tag_mask { 0 };
        ByteBuffer resource_pack;
        DynamicContentBlockingRules dynamic_rules;
    };

    static ErrorOr<StagedPolicy> stage_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution, u8 active_tag_mask, bool is_source_bundle);

    ContentBlocker();
    ~ContentBlocker();

    bool m_has_cosmetic_rules { false };
    void* m_engine { nullptr };
    bool m_debug_attribution_enabled { false };
    u8 m_active_social_embed_tag_mask { 0 };
    u64 m_generation { 0 };
    ByteBuffer m_resource_pack;
    DynamicContentBlockingRules m_dynamic_rules;
};

}
