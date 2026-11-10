/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Vector.h>
#include <LibURL/Parser.h>
#include <LibWeb/ContentBlockerRustFFI.h>
#include <LibWeb/Loader/ContentBlocker.h>
#include <LibWeb/Loader/CspPolicyDecoder.h>
#include <LibWebCommon/Loader/ContentBlockingSourceBundle.h>

namespace Web {

static constexpr auto empty_resource_pack_json = R"({"version":1,"resources":[]})"sv;
static constexpr size_t maximum_content_blocker_resource_pack_size = 16 * MiB;

ContentBlocker& ContentBlocker::the()
{
    static ContentBlocker& blocker = *new ContentBlocker;
    return blocker;
}

bool ContentBlocker::procedural_cosmetic_snapshot_incomplete() const
{
    if (!m_engine)
        return false;
    return ContentBlocking::FFI::rust_content_blocker_procedural_snapshot_incomplete(m_engine);
}

ContentBlocker::ContentBlocker() = default;

ContentBlocker::~ContentBlocker()
{
    ContentBlocking::FFI::rust_content_blocker_free(m_engine);
}

ContentBlocker::BoundNetworkDecision::BoundNetworkDecision(NetworkDecision decision, URL::URL request_url, URL::URL source_url, URL::URL requesting_document_url, bool requesting_document_url_is_authoritative, u64 document_token, u64 document_epoch, ResourceType resource_type, String method, u64 generation, DecisionPurpose purpose, String alias_candidate_host)
    : m_decision(move(decision))
    , m_request_url(move(request_url))
    , m_source_url(move(source_url))
    , m_requesting_document_url(move(requesting_document_url))
    , m_requesting_document_url_is_authoritative(requesting_document_url_is_authoritative)
    , m_document_token(document_token)
    , m_document_epoch(document_epoch)
    , m_resource_type(resource_type)
    , m_method(move(method))
    , m_generation(generation)
    , m_purpose(purpose)
    , m_alias_candidate_host(move(alias_candidate_host))
{
}

ContentBlocker::StagedPolicy::StagedPolicy(StagedPolicy&& other)
    : engine(exchange(other.engine, nullptr))
    , has_cosmetic_rules(exchange(other.has_cosmetic_rules, false))
    , debug_attribution(exchange(other.debug_attribution, false))
    , active_tag_mask(exchange(other.active_tag_mask, 0))
    , resource_pack(move(other.resource_pack))
    , dynamic_rules(move(other.dynamic_rules))
{
}

ContentBlocker::StagedPolicy& ContentBlocker::StagedPolicy::operator=(StagedPolicy&& other)
{
    if (this == &other)
        return *this;
    ContentBlocking::FFI::rust_content_blocker_free(engine);
    engine = exchange(other.engine, nullptr);
    has_cosmetic_rules = exchange(other.has_cosmetic_rules, false);
    debug_attribution = exchange(other.debug_attribution, false);
    active_tag_mask = exchange(other.active_tag_mask, 0);
    resource_pack = move(other.resource_pack);
    dynamic_rules = move(other.dynamic_rules);
    return *this;
}

ContentBlocker::StagedPolicy::~StagedPolicy()
{
    ContentBlocking::FFI::rust_content_blocker_free(engine);
}

void* ContentBlocker::StagedPolicy::take_engine()
{
    return exchange(engine, nullptr);
}

static StringView resource_type_to_adblock_request_type(ContentBlocker::ResourceType type)
{
    switch (type) {
    case ContentBlocker::ResourceType::Document:
        return "document"sv;
    case ContentBlocker::ResourceType::Font:
        return "font"sv;
    case ContentBlocker::ResourceType::Image:
        return "image"sv;
    case ContentBlocker::ResourceType::Media:
        return "media"sv;
    case ContentBlocker::ResourceType::Object:
        return "object"sv;
    case ContentBlocker::ResourceType::Other:
        return "other"sv;
    case ContentBlocker::ResourceType::Popup:
        return "popup"sv;
    case ContentBlocker::ResourceType::Ping:
        return "ping"sv;
    case ContentBlocker::ResourceType::Script:
        return "script"sv;
    case ContentBlocker::ResourceType::Stylesheet:
        return "stylesheet"sv;
    case ContentBlocker::ResourceType::Subdocument:
        return "subdocument"sv;
    case ContentBlocker::ResourceType::WebSocket:
        return "websocket"sv;
    case ContentBlocker::ResourceType::XMLHttpRequest:
        return "xmlhttprequest"sv;
    }
    VERIFY_NOT_REACHED();
}

static ByteString serialized_url(URL::URL const& url)
{
    return url.serialize().to_byte_string();
}

static ByteString serialized_url_for_matching(URL::URL const& url)
{
    if (url.scheme() == "file"sv)
        return ByteString::formatted("http://local-file.invalid/{}", serialized_url(url));
    return serialized_url(url);
}

static StringView dynamic_request_type(ContentBlocker::ResourceType type)
{
    using ResourceType = ContentBlocker::ResourceType;
    switch (type) {
    case ResourceType::Document:
        return "document"sv;
    case ResourceType::Font:
        return "font"sv;
    case ResourceType::Image:
        return "image"sv;
    case ResourceType::Media:
        return "media"sv;
    case ResourceType::Object:
        return "object"sv;
    case ResourceType::Other:
        return "other"sv;
    case ResourceType::Popup:
        return "popup"sv;
    case ResourceType::Ping:
        return "ping"sv;
    case ResourceType::Script:
        return "script"sv;
    case ResourceType::Stylesheet:
        return "stylesheet"sv;
    case ResourceType::Subdocument:
        return "frame"sv;
    case ResourceType::WebSocket:
        return "websocket"sv;
    case ResourceType::XMLHttpRequest:
        return "xmlhttprequest"sv;
    }
    VERIFY_NOT_REACHED();
}

static Utf16String take_rust_utf16_string(ContentBlocking::FFI::ContentBlockerString rust_string)
{
    if (!rust_string.data)
        return {};

    ArmedScopeGuard free_string = [&] {
        ContentBlocking::FFI::rust_content_blocker_free_string(rust_string.data, rust_string.length);
    };

    auto maybe_string = Utf16String::try_from_utf8({ reinterpret_cast<char const*>(rust_string.data), rust_string.length });
    if (maybe_string.is_error())
        return {};
    return maybe_string.release_value();
}

static ErrorOr<String> join_lines(ReadonlySpan<Utf16FlyString> lines)
{
    StringBuilder builder;
    for (auto const& line : lines) {
        builder.append(TRY(line.view().to_utf8()));
        builder.append('\n');
    }
    return builder.to_string();
}

static bool line_looks_like_supported_cosmetic_rule(StringView line)
{
    auto trimmed_line = line.trim_whitespace();
    if (trimmed_line.is_empty() || trimmed_line.starts_with('!') || trimmed_line.starts_with('['))
        return false;

    auto sharp_index = trimmed_line.find('#');
    if (!sharp_index.has_value())
        return false;

    auto after_sharp_index = *sharp_index + 1;
    if (after_sharp_index >= trimmed_line.length())
        return false;

    auto second_sharp_index = trimmed_line.find('#', after_sharp_index);
    if (!second_sharp_index.has_value())
        return false;

    auto between_sharps = trimmed_line.substring_view(after_sharp_index, *second_sharp_index - after_sharp_index);
    if (between_sharps.starts_with('@')) {
        if (*sharp_index == 0)
            return false;
        between_sharps = between_sharps.substring_view(1);
    }
    if (between_sharps.starts_with('?'))
        between_sharps = between_sharps.substring_view(1);

    return between_sharps.is_empty();
}

static bool rules_contain_cosmetic_rules(ReadonlyBytes rules_bytes)
{
    bool has_cosmetic_rules = false;
    StringView { rules_bytes }.for_each_split_view('\n', SplitBehavior::Nothing, [&](StringView line) {
        if (line_looks_like_supported_cosmetic_rule(line))
            has_cosmetic_rules = true;
    });
    return has_cosmetic_rules;
}

ErrorOr<void> ContentBlocker::set_patterns(ReadonlySpan<String> patterns)
{
    StringBuilder builder;
    for (auto const& pattern : patterns) {
        if (pattern.is_empty())
            continue;
        builder.append(pattern);
        builder.append('\n');
    }

    auto patterns_string = TRY(builder.to_string());
    auto patterns_bytes = patterns_string.bytes_as_string_view().bytes();
    return set_rules_from_bytes(patterns_bytes);
}

ErrorOr<void> ContentBlocker::set_rules_from_bytes(ReadonlyBytes rules_bytes)
{
    // OPTIMIZATION: Building an engine costs the same tokenizing and flatbuffer work whether or not there are any
    //               rules to put in it, and every caller already treats a missing engine as "nothing is blocked".
    //               Drop the engine instead of rebuilding an empty one.
    if (rules_bytes.is_empty()) {
        if (!m_engine && m_dynamic_rules.rule_count() == 0 && !m_debug_attribution_enabled)
            return {};
    }

    auto pack_bytes = m_resource_pack.is_empty() ? empty_resource_pack_json.bytes() : m_resource_pack.bytes();
    return set_policy_from_bytes(rules_bytes, pack_bytes, {}, false);
}

ErrorOr<void> ContentBlocker::set_resource_pack_from_bytes(ReadonlyBytes resource_pack)
{
    if (resource_pack.size() > maximum_content_blocker_resource_pack_size)
        return Error::from_string_literal("Content blocker resource pack exceeds 16 MiB");
    auto staged_resource_pack = TRY(ByteBuffer::copy(resource_pack));
    if (!m_resource_pack.is_empty() && m_resource_pack.bytes() == resource_pack)
        return {};

    if (m_engine) {
        if (!ContentBlocking::FFI::rust_content_blocker_replace_resource_pack(m_engine, resource_pack))
            return Error::from_string_literal("Failed to validate content blocker resource pack");
    } else {
        auto* validation_engine = ContentBlocking::FFI::rust_content_blocker_create_with_resource_pack({}, resource_pack);
        if (!validation_engine)
            return Error::from_string_literal("Failed to validate content blocker resource pack");
        ContentBlocking::FFI::rust_content_blocker_free(validation_engine);
    }

    m_resource_pack = move(staged_resource_pack);
    ++m_generation;
    return {};
}

ErrorOr<void> ContentBlocker::set_rules_and_resource_pack_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack)
{
    // This legacy static-only update deliberately clears dynamic policy. Call set_policy_from_bytes()
    // when publishing a complete snapshot that includes dynamic rules.
    return set_policy_from_bytes(rules_bytes, resource_pack, {}, false);
}

ErrorOr<ContentBlocker::StagedPolicy> ContentBlocker::stage_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask, bool is_source_bundle)
{
    if (active_tag_mask & ~WebView::all_content_blocker_social_embed_tags_mask)
        return Error::from_string_literal("Unknown social embed tag bit");
    if (resource_pack.size() > maximum_content_blocker_resource_pack_size)
        return Error::from_string_literal("Content blocker resource pack exceeds 16 MiB");
    if (dynamic_rule_bytes.size() > DynamicContentBlockingRules::maximum_import_bytes)
        return Error::from_string_literal("Dynamic content-blocking rules exceed 1 MiB");

    auto dynamic_rule_text = TRY(String::from_utf8(StringView { dynamic_rule_bytes }));
    DynamicContentBlockingRules staged_dynamic_rules;
    auto dynamic_import = TRY(staged_dynamic_rules.replace_rules(dynamic_rule_text));
    if (!dynamic_import.diagnostics.is_empty())
        return Error::from_string_literal("Invalid dynamic content-blocking rules");

    auto staged_resource_pack = TRY(ByteBuffer::copy(resource_pack));

    bool has_cosmetic_rules = false;
    if (is_source_bundle) {
        auto source_views = TRY(ContentBlocking::decode_source_bundle(rules_bytes));
        for (auto const& source : source_views) {
            if (rules_contain_cosmetic_rules(source.rules)) {
                has_cosmetic_rules = true;
                break;
            }
        }
    } else {
        has_cosmetic_rules = rules_contain_cosmetic_rules(rules_bytes);
    }
    auto* engine = is_source_bundle
        ? ContentBlocking::FFI::rust_content_blocker_create_from_source_bundle_with_resource_pack_debug_and_tags(rules_bytes, resource_pack, debug_attribution, active_tag_mask)
        : ContentBlocking::FFI::rust_content_blocker_create_with_resource_pack_debug_and_tags(rules_bytes, resource_pack, debug_attribution, active_tag_mask);
    if (!engine)
        return Error::from_string_literal("Failed to create content blocker or validate resource pack");

    if (rules_bytes.is_empty()) {
        ContentBlocking::FFI::rust_content_blocker_free(engine);
        engine = nullptr;
        has_cosmetic_rules = false;
    }

    StagedPolicy staged_policy;
    staged_policy.engine = engine;
    staged_policy.has_cosmetic_rules = has_cosmetic_rules;
    staged_policy.debug_attribution = debug_attribution;
    staged_policy.active_tag_mask = active_tag_mask;
    staged_policy.resource_pack = move(staged_resource_pack);
    staged_policy.dynamic_rules = move(staged_dynamic_rules);
    return staged_policy;
}

ErrorOr<void> ContentBlocker::validate_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask) const
{
    auto staged_policy = TRY(stage_policy_from_bytes(rules_bytes, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask, false));
    (void)staged_policy;
    return {};
}

ErrorOr<void> ContentBlocker::validate_policy_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask) const
{
    auto staged_policy = TRY(stage_policy_from_bytes(source_bundle, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask, true));
    (void)staged_policy;
    return {};
}

ErrorOr<void> ContentBlocker::set_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask)
{
    auto staged_policy = TRY(stage_policy_from_bytes(rules_bytes, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask, false));
    if (rules_bytes.is_empty() && !m_engine && m_dynamic_rules.rule_count() == 0 && staged_policy.dynamic_rules.rule_count() == 0 && !m_resource_pack.is_empty() && m_resource_pack.bytes() == resource_pack && m_debug_attribution_enabled == debug_attribution && m_active_social_embed_tag_mask == active_tag_mask)
        return {};

    ContentBlocking::FFI::rust_content_blocker_free(m_engine);
    m_engine = staged_policy.take_engine();
    m_has_cosmetic_rules = staged_policy.has_cosmetic_rules;
    m_debug_attribution_enabled = staged_policy.debug_attribution;
    m_active_social_embed_tag_mask = staged_policy.active_tag_mask;
    m_resource_pack = move(staged_policy.resource_pack);
    m_dynamic_rules = move(staged_policy.dynamic_rules);
    ++m_generation;
    return {};
}

ErrorOr<void> ContentBlocker::set_policy_from_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask)
{
    auto staged_policy = TRY(stage_policy_from_bytes(source_bundle, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask, true));
    if (source_bundle.is_empty() && !m_engine && m_dynamic_rules.rule_count() == 0 && staged_policy.dynamic_rules.rule_count() == 0 && !m_resource_pack.is_empty() && m_resource_pack.bytes() == resource_pack && m_debug_attribution_enabled == debug_attribution && m_active_social_embed_tag_mask == active_tag_mask)
        return {};

    ContentBlocking::FFI::rust_content_blocker_free(m_engine);
    m_engine = staged_policy.take_engine();
    m_has_cosmetic_rules = staged_policy.has_cosmetic_rules;
    m_debug_attribution_enabled = staged_policy.debug_attribution;
    m_active_social_embed_tag_mask = staged_policy.active_tag_mask;
    m_resource_pack = move(staged_policy.resource_pack);
    m_dynamic_rules = move(staged_policy.dynamic_rules);
    ++m_generation;
    return {};
}

bool ContentBlocker::is_filtered(URL::URL const& url) const
{
    return is_filtered(url, url, ResourceType::Other);
}

bool ContentBlocker::is_filtered(URL::URL const& url, URL::URL const& source_url, Optional<Fetch::Infrastructure::Request::Destination> const& destination, Optional<Fetch::Infrastructure::Request::InitiatorType> const& initiator_type, Fetch::Infrastructure::Request::Mode mode, StringView method) const
{
    return is_filtered(url, source_url_for_matching(source_url), resource_type_from_fetch_metadata(destination, initiator_type, mode), method);
}

ContentBlocker::NetworkDecision ContentBlocker::query(URL::URL const& url, URL::URL const& source_url, ResourceType resource_type, StringView method) const
{
    NetworkDecision network_decision;
    network_decision.generation = m_generation;

    auto normalized_source_url = source_url_for_matching(source_url);
    auto destination_string = serialized_url_for_matching(url);
    auto source_string = serialized_url_for_matching(normalized_source_url);
    auto dynamic_decision = m_dynamic_rules.evaluate(source_string, destination_string, dynamic_request_type(resource_type));
    network_decision.dynamic_action = dynamic_decision.action;
    network_decision.matched_dynamic_rule = dynamic_decision.matched_rule;

    if (dynamic_decision.action == DynamicBlockingAction::Allow) {
        network_decision.valid = true;
        return network_decision;
    }
    if (dynamic_decision.action == DynamicBlockingAction::Block) {
        network_decision.valid = true;
        network_decision.should_block = true;
        return network_decision;
    }

    if (url.scheme() == "data"sv)
        return { .valid = true, .dynamic_action = dynamic_decision.action, .matched_dynamic_rule = dynamic_decision.matched_rule, .generation = m_generation };

    if (!m_engine) {
        network_decision.valid = dynamic_decision.matched_rule.has_value();
        return network_decision;
    }

    auto url_string = serialized_url_for_matching(url);
    auto source_url_string = serialized_url_for_matching(normalized_source_url);
    auto request_type = resource_type_to_adblock_request_type(resource_type);
    auto rust_decision = ContentBlocking::FFI::rust_content_blocker_check(
        m_engine,
        url_string.bytes(),
        source_url_string.bytes(),
        request_type.bytes(),
        method.bytes());

    ArmedScopeGuard free_decision = [&] {
        ContentBlocking::FFI::rust_content_blocker_free_decision(rust_decision);
    };

    auto copy_string = [](ContentBlocking::FFI::ContentBlockerString const& rust_string) {
        if (!rust_string.data)
            return String {};
        return String::from_utf8_without_validation({ rust_string.data, rust_string.length });
    };

    network_decision.valid = rust_decision.valid != 0;
    network_decision.should_block = rust_decision.should_block != 0;
    network_decision.important = rust_decision.important != 0;
    network_decision.static_filter_matched = rust_decision.matched_filter != 0;
    network_decision.static_exception_matched = rust_decision.matched_exception != 0;
    network_decision.has_redirect_action = rust_decision.has_redirect != 0;
    network_decision.has_rewrite_action = rust_decision.has_rewrite != 0;
    network_decision.redirect_data_url = copy_string(rust_decision.redirect);
    network_decision.rewritten_url = copy_string(rust_decision.rewritten_url);
    network_decision.matched_filter = copy_string(rust_decision.filter);
    network_decision.matched_exception = copy_string(rust_decision.exception);
    return network_decision;
}

bool ContentBlocker::matches_static_filter(URL::URL const& url, URL::URL const& source_url, ResourceType resource_type, StringView method) const
{
    if (!m_engine)
        return false;

    auto normalized_source_url = source_url_for_matching(source_url);
    auto destination_string = serialized_url_for_matching(url);
    auto source_string = serialized_url_for_matching(normalized_source_url);
    auto request_type = resource_type_to_adblock_request_type(resource_type);
    return ContentBlocking::FFI::rust_content_blocker_matches_with_method(
        m_engine,
        destination_string.bytes(),
        source_string.bytes(),
        request_type.bytes(),
        method.bytes());
}

bool ContentBlocker::is_eligible_for_cname_alias_check(NetworkDecision const& decision)
{
    return decision.valid
        && !decision.should_block
        && !decision.important
        && !decision.static_filter_matched
        && !decision.static_exception_matched
        && !decision.has_redirect_action
        && !decision.has_rewrite_action
        && decision.dynamic_action == DynamicBlockingAction::Noop;
}

static bool is_http_network_url(URL::URL const&);
static bool is_host_only_url_change(URL::URL const&, URL::URL const&);

ContentBlocker::BoundNetworkDecision ContentBlocker::query_bound(URL::URL const& request_url, URL::URL const& source_url, URL::URL const& requesting_document_url, bool requesting_document_url_is_authoritative, u64 document_token, u64 document_epoch, ResourceType resource_type, StringView method) const
{
    auto decision = query(request_url, source_url, resource_type, method);
    auto generation = decision.generation;
    return BoundNetworkDecision(move(decision), request_url, source_url, requesting_document_url, requesting_document_url_is_authoritative, document_token, document_epoch, resource_type, String::from_utf8_without_validation(method.bytes()), generation, DecisionPurpose::Original, {});
}

ContentBlocker::CnameAliasQueryResult ContentBlocker::query_cname_alias(BoundNetworkDecision const& original, URL::Host const& candidate_host, size_t chain_member_count, bool chain_is_complete, u64 current_document_token, u64 current_document_epoch) const
{
    CnameAliasQueryResult result;
    if (original.purpose() != DecisionPurpose::Original || !is_eligible_for_cname_alias_check(original.decision())) {
        result.outcome = CnameAliasOutcome::NotEligible;
        return result;
    }
    if (original.generation() != m_generation) {
        result.outcome = CnameAliasOutcome::StaleGeneration;
        return result;
    }
    if (original.document_token() != current_document_token || original.document_epoch() != current_document_epoch) {
        result.outcome = CnameAliasOutcome::StaleGeneration;
        return result;
    }
    if (chain_member_count != 1 || !chain_is_complete
        || original.document_token() == 0 || original.document_epoch() == 0
        || !original.requesting_document_url_is_authoritative()
        || !is_http_network_url(original.request_url())
        || !is_http_network_url(original.requesting_document_url())
        || original.request_url().includes_credentials()
        || original.requesting_document_url().includes_credentials()
        || candidate_host.is_empty_host()) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }

    auto alias_url = original.request_url();
    alias_url.set_host(candidate_host);
    if (!is_host_only_url_change(original.request_url(), alias_url)) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }

    auto candidate_host_string = candidate_host.serialize();
    auto alias_decision = query(alias_url, original.source_url(), original.resource_type(), original.method());
    if (!alias_decision.valid || alias_decision.generation != original.generation()) {
        result.outcome = CnameAliasOutcome::StaleGeneration;
        return result;
    }
    auto bound_alias = BoundNetworkDecision(move(alias_decision), move(alias_url), original.source_url(), original.requesting_document_url(), original.requesting_document_url_is_authoritative(), original.document_token(), original.document_epoch(), original.resource_type(), String::from_utf8_without_validation(original.method().bytes()), original.generation(), DecisionPurpose::CnameAlias, move(candidate_host_string));
    result.outcome = CnameAliasOutcome::CandidateReady;
    result.bound_decision = move(bound_alias);
    return result;
}

ContentBlocker::CnameAliasDecision ContentBlocker::decide_cname_alias(BoundNetworkDecision const& original, BoundNetworkDecision const& alias) const
{
    CnameAliasDecision result;
    result.generation = original.generation();
    if (original.purpose() != DecisionPurpose::Original || alias.purpose() != DecisionPurpose::CnameAlias) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }
    if (m_generation != original.generation() || original.generation() != alias.generation()) {
        result.outcome = CnameAliasOutcome::StaleGeneration;
        return result;
    }
    if (!is_eligible_for_cname_alias_check(original.decision())) {
        result.outcome = CnameAliasOutcome::NotEligible;
        return result;
    }
    if (original.request_url() != alias.request_url() && !is_host_only_url_change(original.request_url(), alias.request_url())) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }
    if (original.source_url() != alias.source_url()
        || original.requesting_document_url() != alias.requesting_document_url()
        || original.requesting_document_url_is_authoritative() != alias.requesting_document_url_is_authoritative()
        || original.document_token() != alias.document_token()
        || original.document_epoch() != alias.document_epoch()
        || original.resource_type() != alias.resource_type()
        || original.method() != alias.method()
        || alias.alias_candidate_host() != alias.request_url().host().value().serialize()) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }

    CnameAliasContext context {
        .original_request_url = original.request_url(),
        .alias_request_url = alias.request_url(),
        .requesting_document_url = original.requesting_document_url(),
        .alias_chain_member_count = 1,
        .alias_chain_is_complete = true,
        .requesting_document_url_is_authoritative = original.requesting_document_url_is_authoritative(),
    };
    return decide_cname_alias(original.decision(), alias.decision(), context);
}

static bool is_http_network_url(URL::URL const& url)
{
    return (url.scheme() == "http"sv || url.scheme() == "https"sv)
        && url.host().has_value()
        && !url.host()->is_empty_host();
}

static bool is_host_only_url_change(URL::URL const& original_url, URL::URL const& alias_url)
{
    if (!is_http_network_url(original_url) || !is_http_network_url(alias_url))
        return false;
    if (original_url.includes_credentials() || alias_url.includes_credentials())
        return false;
    if (original_url.scheme() != alias_url.scheme())
        return false;
    // Preserve whether the port was explicit as well as its value. Host-only
    // aliasing must not silently normalize or change request authority.
    if (original_url.port() != alias_url.port())
        return false;
    if (original_url.serialize_path() != alias_url.serialize_path())
        return false;
    if (original_url.query() != alias_url.query())
        return false;
    if (original_url.fragment() != alias_url.fragment())
        return false;
    auto original_host = original_url.host().value();
    auto alias_host = alias_url.host().value();
    return original_host != alias_host;
}

ContentBlocker::CnameAliasDecision ContentBlocker::decide_cname_alias(NetworkDecision const& original, NetworkDecision const& alias, CnameAliasContext const& context) const
{
    CnameAliasDecision result;

    if (!is_eligible_for_cname_alias_check(original)) {
        result.outcome = CnameAliasOutcome::NotEligible;
        result.generation = original.generation;
        return result;
    }

    result.generation = original.generation;
    if (original.generation != m_generation || alias.generation != original.generation) {
        result.outcome = CnameAliasOutcome::StaleGeneration;
        return result;
    }

    if (!context.requesting_document_url_is_authoritative
        || !context.alias_chain_is_complete
        || context.alias_chain_member_count != 1
        || !is_http_network_url(context.original_request_url)
        || !is_http_network_url(context.alias_request_url)
        || !is_http_network_url(context.requesting_document_url)
        || context.requesting_document_url.includes_credentials()
        || !is_host_only_url_change(context.original_request_url, context.alias_request_url)) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }

    auto original_host = context.original_request_url.host().value();
    auto alias_host = context.alias_request_url.host().value();
    auto document_host = context.requesting_document_url.host().value();

    // uBO's default root-document exclusion compares the original request host
    // with the requesting document host; ports and paths do not participate.
    if (original_host == document_host) {
        result.outcome = CnameAliasOutcome::NotEligible;
        return result;
    }

    // Apply the default first-party exclusion only when both hosts have a known
    // registrable domain. For IPs/local/unknown suffixes, equality is decidable;
    // otherwise the relationship is unknown and this helper refuses the case.
    auto original_domain = original_host.registrable_domain();
    auto alias_domain = alias_host.registrable_domain();
    if (!original_domain.has_value() || !alias_domain.has_value()) {
        if (original_host == alias_host) {
            result.outcome = CnameAliasOutcome::NotEligible;
            return result;
        }
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }
    if (original_domain == alias_domain) {
        result.outcome = CnameAliasOutcome::NotEligible;
        return result;
    }

    if (!alias.valid) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }
    if (alias.generation != m_generation) {
        result.outcome = CnameAliasOutcome::StaleGeneration;
        return result;
    }
    if (alias.dynamic_action != DynamicBlockingAction::Noop
        || alias.has_redirect_action
        || alias.has_rewrite_action) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }

    result.important = alias.important;
    result.static_filter_matched = alias.static_filter_matched;
    result.static_exception_matched = alias.static_exception_matched;
    result.matched_filter = alias.matched_filter;

    if (alias.important) {
        result.outcome = alias.should_block && alias.static_filter_matched
            ? CnameAliasOutcome::Block
            : CnameAliasOutcome::Unsupported;
        return result;
    }

    if (alias.static_exception_matched) {
        result.outcome = alias.should_block ? CnameAliasOutcome::Unsupported : CnameAliasOutcome::ContinueOriginal;
        return result;
    }

    if (alias.should_block) {
        if (!alias.static_filter_matched) {
            result.outcome = CnameAliasOutcome::Unsupported;
            return result;
        }
        result.outcome = matches_cname_exception(context.requesting_document_url)
            ? CnameAliasOutcome::ContinueOriginal
            : CnameAliasOutcome::Block;
        return result;
    }

    if (alias.static_filter_matched) {
        result.outcome = CnameAliasOutcome::Unsupported;
        return result;
    }
    result.outcome = CnameAliasOutcome::ContinueOriginal;
    return result;
}

bool ContentBlocker::matches_cname_exception(URL::URL const& original_document_url) const
{
    if (!m_engine)
        return false;
    auto original_document_url_string = serialized_url_for_matching(original_document_url);
    return ContentBlocking::FFI::rust_content_blocker_check_cname_exception(m_engine, original_document_url_string.bytes());
}

static Vector<String> take_rust_csp_policies(ContentBlocking::FFI::ContentBlockerString rust_policies)
{
    ArmedScopeGuard free_policies = [&] {
        ContentBlocking::FFI::rust_content_blocker_free_string(rust_policies.data, rust_policies.length);
    };

    if (!rust_policies.data)
        return ContentBlockerDetail::fail_closed_csp_policy();
    return ContentBlockerDetail::decode_csp_policy_array(StringView { reinterpret_cast<char const*>(rust_policies.data), rust_policies.length });
}

Vector<String> ContentBlocker::query_document_csp(URL::URL const& url, URL::URL const& source_url, StringView method, ResourceType resource_type) const
{
    if (resource_type != ResourceType::Document && resource_type != ResourceType::Subdocument)
        return {};

    auto normalized_source_url = source_url_for_matching(source_url);
    auto dynamic_decision = m_dynamic_rules.evaluate(
        serialized_url_for_matching(normalized_source_url),
        serialized_url_for_matching(url),
        dynamic_request_type(resource_type));
    if (dynamic_decision.action != DynamicBlockingAction::Noop || !m_engine)
        return {};

    auto url_string = serialized_url_for_matching(url);
    auto source_url_string = serialized_url_for_matching(normalized_source_url);
    auto request_type = resource_type_to_adblock_request_type(resource_type);
    auto rust_policies = ContentBlocking::FFI::rust_content_blocker_get_csp_policies(
        m_engine,
        url_string.bytes(),
        source_url_string.bytes(),
        request_type.bytes(),
        method.bytes());
    return take_rust_csp_policies(rust_policies);
}

bool ContentBlocker::is_filtered(URL::URL const& url, URL::URL const& source_url, ResourceType resource_type, StringView method) const
{
    auto decision = query(url, source_url, resource_type, method);
    return decision.valid && decision.should_block;
}

static String take_rust_string(ContentBlocking::FFI::ContentBlockerString rust_string)
{
    if (!rust_string.data)
        return {};
    auto maybe_string = String::from_utf8({ reinterpret_cast<char const*>(rust_string.data), rust_string.length });
    if (maybe_string.is_error())
        return {};
    return maybe_string.release_value();
}

ContentBlocker::PageResources ContentBlocker::page_resources_for_url(URL::URL const& url) const
{
    if (!m_engine || !m_has_cosmetic_rules)
        return {};
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return {};

    auto url_string = serialized_url(url);
    auto resources = ContentBlocking::FFI::rust_content_blocker_page_resources(m_engine, url_string.bytes());
    ScopeGuard free_resources = [&] {
        ContentBlocking::FFI::rust_content_blocker_free_page_resources(resources);
    };
    return {
        .procedural_filters_json = take_rust_string(resources.procedural_filters),
        .injected_script = take_rust_string(resources.injected_script),
        .pre_execution_script_text_filters_json = take_rust_string(resources.pre_execution_script_text_filters),
        .pre_execution_script_text_filters_incomplete = resources.pre_execution_script_text_filters_incomplete != 0,
    };
}

bool ContentBlocker::is_valid_cosmetic_filter(StringView filter)
{
    if (!line_looks_like_supported_cosmetic_rule(filter))
        return false;
    return ContentBlocking::FFI::rust_content_blocker_is_valid_cosmetic_filter(filter.bytes());
}

Utf16String ContentBlocker::cosmetic_style_sheet_for_url(URL::URL const& url) const
{
    return cosmetic_style_sheet_for_url(url, {}, {});
}

Utf16String ContentBlocker::cosmetic_style_sheet_for_url(URL::URL const& url, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const
{
    if (!m_engine || !m_has_cosmetic_rules)
        return {};

    auto url_string = serialized_url(url);
    auto classes_string = join_lines(classes);
    if (classes_string.is_error())
        return {};

    auto ids_string = join_lines(ids);
    if (ids_string.is_error())
        return {};

    auto classes_bytes = classes_string.value().bytes_as_string_view();
    auto ids_bytes = ids_string.value().bytes_as_string_view();

    return take_rust_utf16_string(ContentBlocking::FFI::rust_content_blocker_cosmetic_css(
        m_engine,
        url_string.bytes(),
        classes_bytes.bytes(),
        ids_bytes.bytes()));
}

bool ContentBlocker::has_generic_cosmetic_selectors_for_url(URL::URL const& url, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const
{
    if (!m_engine || !m_has_cosmetic_rules)
        return false;

    auto url_string = serialized_url(url);
    auto classes_string = join_lines(classes);
    if (classes_string.is_error())
        return false;

    auto ids_string = join_lines(ids);
    if (ids_string.is_error())
        return false;

    auto classes_bytes = classes_string.value().bytes_as_string_view();
    auto ids_bytes = ids_string.value().bytes_as_string_view();

    return ContentBlocking::FFI::rust_content_blocker_has_generic_cosmetic_selectors(
        m_engine,
        url_string.bytes(),
        classes_bytes.bytes(),
        ids_bytes.bytes());
}

ContentBlocker::ResourceType ContentBlocker::resource_type_from_fetch_metadata(Optional<Fetch::Infrastructure::Request::Destination> const& destination, Optional<Fetch::Infrastructure::Request::InitiatorType> const& initiator_type, Fetch::Infrastructure::Request::Mode mode)
{
    using Fetch::Infrastructure::Request;

    if (mode == Request::Mode::WebSocket)
        return ResourceType::WebSocket;

    if (destination.has_value()) {
        switch (*destination) {
        case Request::Destination::Audio:
        case Request::Destination::Track:
        case Request::Destination::Video:
            return ResourceType::Media;
        case Request::Destination::Document:
            return ResourceType::Document;
        case Request::Destination::Embed:
        case Request::Destination::Object:
            return ResourceType::Object;
        case Request::Destination::Font:
            return ResourceType::Font;
        case Request::Destination::Frame:
        case Request::Destination::IFrame:
            return ResourceType::Subdocument;
        case Request::Destination::Image:
            return ResourceType::Image;
        case Request::Destination::AudioWorklet:
        case Request::Destination::PaintWorklet:
        case Request::Destination::Script:
        case Request::Destination::ServiceWorker:
        case Request::Destination::SharedWorker:
        case Request::Destination::Worker:
            return ResourceType::Script;
        case Request::Destination::Style:
            return ResourceType::Stylesheet;
        case Request::Destination::Text:
            return ResourceType::Other;
        case Request::Destination::JSON:
        case Request::Destination::Manifest:
        case Request::Destination::Report:
        case Request::Destination::WebIdentity:
        case Request::Destination::XSLT:
            return ResourceType::Other;
        }
        VERIFY_NOT_REACHED();
    }

    if (initiator_type.has_value()) {
        switch (*initiator_type) {
        case Request::InitiatorType::Audio:
        case Request::InitiatorType::Video:
        case Request::InitiatorType::Track:
            return ResourceType::Media;
        case Request::InitiatorType::Beacon:
        case Request::InitiatorType::Ping:
            return ResourceType::Ping;
        case Request::InitiatorType::Embed:
        case Request::InitiatorType::Object:
            return ResourceType::Object;
        case Request::InitiatorType::Fetch:
        case Request::InitiatorType::XMLHttpRequest:
            return ResourceType::XMLHttpRequest;
        case Request::InitiatorType::Font:
            return ResourceType::Font;
        case Request::InitiatorType::Frame:
        case Request::InitiatorType::IFrame:
            return ResourceType::Subdocument;
        case Request::InitiatorType::Image:
        case Request::InitiatorType::IMG:
            return ResourceType::Image;
        case Request::InitiatorType::Script:
            return ResourceType::Script;
        case Request::InitiatorType::CSS:
            return ResourceType::Stylesheet;
        case Request::InitiatorType::EarlyHint:
        case Request::InitiatorType::Body:
        case Request::InitiatorType::Input:
        case Request::InitiatorType::Link:
        case Request::InitiatorType::Other:
            return ResourceType::Other;
        }
        VERIFY_NOT_REACHED();
    }

    return ResourceType::Other;
}

URL::URL ContentBlocker::source_url_for_matching(URL::URL const& source_url)
{
    if (source_url.scheme() != "blob"sv)
        return source_url;

    auto parsed_url = URL::Parser::basic_parse(source_url.serialize_path());
    if (!parsed_url.has_value())
        return source_url;

    return parsed_url.release_value();
}

}
