/*
 * Copyright (c) 2021, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2025, Tim Ledbetter <tim.ledbetter@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Atomic.h>
#include <AK/ByteBuffer.h>
#include <AK/Error.h>
#include <AK/Mutex.h>
#include <AK/Noncopyable.h>
#include <AK/String.h>
#include <AK/Utf16FlyString.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibCore/ImmutableBytes.h>
#include <LibFetch/Export.h>
#include <LibFetch/Fetch/Infrastructure/HTTP/Requests.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebCommon/WebView/ContentBlockerSocialEmbedTags.h>

namespace Web {

class FETCH_API ContentBlocker {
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

    static ContentBlocker& the();

    bool has_rules() const { return m_engine.load(AK::MemoryOrder::memory_order_relaxed) != nullptr || m_has_dynamic_rules.load(AK::MemoryOrder::memory_order_relaxed); }
    bool has_cosmetic_rules() const { return m_has_cosmetic_rules.load(AK::MemoryOrder::memory_order_relaxed); }
    // Status of the accepted combined procedural snapshot; no per-list attribution is available.
    bool procedural_cosmetic_snapshot_incomplete() const;

    struct Result {
        bool blocked { false };
        Optional<URL::URL> rewritten_url;
        Optional<URL::URL> redirect;
    };

    Result check_request(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method) const;
    bool is_filtered(URL::URL const&) const;
    bool is_filtered(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method = {}) const;
    bool is_filtered(URL::URL const&, URL::URL const& source_url, Optional<Fetch::Infrastructure::Request::Destination> const&, Optional<Fetch::Infrastructure::Request::InitiatorType> const&, Fetch::Infrastructure::Request::Mode, StringView method = {}) const;
    NetworkDecision query(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method) const;
    // Evaluates only the static filter engine. Dynamic rules are intentionally omitted for popup matching.
    bool matches_static_filter(URL::URL const&, URL::URL const& source_url, ResourceType, StringView method) const;
    Vector<String> query_document_csp(URL::URL const&, URL::URL const& source_url, StringView method, ResourceType) const;
    u64 generation() const { return m_generation.load(AK::MemoryOrder::memory_order_relaxed); }
    bool debug_attribution_enabled() const { return m_debug_attribution_enabled.load(AK::MemoryOrder::memory_order_relaxed); }
    u8 active_social_embed_tag_mask() const { return m_active_social_embed_tag_mask.load(AK::MemoryOrder::memory_order_relaxed); }
    ErrorOr<void> set_patterns(ReadonlySpan<String>);
    ErrorOr<void> set_rules_from_bytes(ReadonlyBytes);
    ErrorOr<void> set_resource_pack_from_bytes(ReadonlyBytes);
    ErrorOr<void> set_rules_and_resource_pack_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack);
    // Replaces the static engine, redirect-resource pack, and dynamic rules as one snapshot.
    // Invalid input preserves the currently published snapshot and generation.
    ErrorOr<void> set_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution = false, u8 active_tag_mask = 0);
    ErrorOr<void> set_policy_from_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution = false, u8 active_tag_mask = 0, Core::ImmutableBytes shared_matcher = {});
    struct FETCH_API StagedPolicy {
        AK_MAKE_NONCOPYABLE(StagedPolicy);

    public:
        StagedPolicy(StagedPolicy&&);
        StagedPolicy& operator=(StagedPolicy&&);
        ~StagedPolicy();
        ErrorOr<ByteBuffer> serialize_matcher() const;

    private:
        friend class ContentBlocker;

        StagedPolicy() = default;
        void* take_engine();
        bool is_prepared { false };

        void* engine { nullptr };
        bool has_cosmetic_rules { false };
        bool debug_attribution { false };
        u8 active_tag_mask { 0 };
        ByteBuffer resource_pack;
        DynamicContentBlockingRules dynamic_rules;
    };

    // Preparing borrows the inputs only for this call. The returned snapshot owns its data
    // and may be transferred to the publishing thread. Check revision and session first.
    static ErrorOr<StagedPolicy> prepare_policy_from_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution = false, u8 active_tag_mask = 0, Core::ImmutableBytes shared_matcher = {});
    // The returned snapshot owns retired state. Destroy it after leaving the publishing lock.
    [[nodiscard]] StagedPolicy install_prepared_policy(StagedPolicy&&);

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

    // Compiling the rules is the expensive step. The browser process does it once, and every process that uses the rules
    // then reads the same compiled rules in place.
    static ErrorOr<ByteBuffer> compile_rules(ReadonlyBytes);
    ErrorOr<void> set_compiled_rules(Core::ImmutableBytes);

    Utf16String cosmetic_style_sheet_for_url(URL::URL const&) const;
    Utf16String cosmetic_style_sheet_for_url(URL::URL const&, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids, bool ignore_generic = false) const;
    bool has_generic_cosmetic_selectors_for_url(URL::URL const&, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const;

    static ResourceType resource_type_from_fetch_metadata(Optional<Fetch::Infrastructure::Request::Destination> const&, Optional<Fetch::Infrastructure::Request::InitiatorType> const&, Fetch::Infrastructure::Request::Mode);
    static URL::URL source_url_for_matching(URL::URL const&);
    // The type of a request as the webRequest API of extensions names it.
    static StringView web_request_type_from_fetch_metadata(Optional<Fetch::Infrastructure::Request::Destination> const&, Optional<Fetch::Infrastructure::Request::InitiatorType> const&, Fetch::Infrastructure::Request::Mode);

private:
    static ErrorOr<StagedPolicy> stage_policy_from_bytes(ReadonlyBytes rules, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rules, bool debug_attribution, u8 active_tag_mask, bool is_source_bundle, Core::ImmutableBytes shared_matcher = {});

    ContentBlocker();
    ~ContentBlocker();

    // Fetches may query this engine from multiple threads. Keep the upstream lock and atomic
    // no-rules fast path while protecting all non-atomic policy state with the same lock.
    mutable Mutex m_mutex;
    Atomic<bool> m_has_cosmetic_rules { false };
    Atomic<bool> m_has_dynamic_rules { false };
    Atomic<void*> m_engine { nullptr };
    Atomic<bool> m_debug_attribution_enabled { false };
    Atomic<u8> m_active_social_embed_tag_mask { 0 };
    Atomic<u64> m_generation { 0 };
    ByteBuffer m_resource_pack;
    DynamicContentBlockingRules m_dynamic_rules;
};

}
