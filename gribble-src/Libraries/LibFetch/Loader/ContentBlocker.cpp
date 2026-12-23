/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Vector.h>
#include <LibFetch/ContentBlockerRustFFI.h>
#include <LibFetch/Loader/ContentBlocker.h>
#include <LibFetch/Loader/CspPolicyDecoder.h>
#include <LibURL/Host.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/ContentBlockingSourceBundle.h>

namespace Web {

static constexpr size_t maximum_content_blocker_resource_pack_size = 16 * MiB;

static bool resolve_registrable_domain_with_liburl(u8 const* host_bytes, size_t host_length, size_t* start, size_t* end)
{
    if (!host_bytes || !start || !end)
        return false;

    auto host = StringView { reinterpret_cast<char const*>(host_bytes), host_length };
    auto parsed_host = URL::Parser::parse_host(host);
    if (!parsed_host.has_value() || !parsed_host->is_domain())
        return false;

    auto registrable_domain = parsed_host->registrable_domain();
    if (!registrable_domain.has_value())
        return false;

    auto suffix = registrable_domain->bytes_as_string_view();
    if (suffix.length() > host.length())
        return false;
    auto suffix_start = host.length() - suffix.length();
    if (!host.substring_view(suffix_start).equals_ignoring_ascii_case(suffix))
        return false;

    *start = suffix_start;
    *end = host.length();
    return true;
}

ContentBlocker& ContentBlocker::the()
{
    static ContentBlocker& blocker = *new ContentBlocker;
    return blocker;
}

bool ContentBlocker::procedural_cosmetic_snapshot_incomplete() const
{
    MutexLocker locker(m_mutex);
    auto* engine = m_engine.load();
    if (!engine)
        return false;
    return ContentBlocking::FFI::rust_content_blocker_procedural_snapshot_incomplete(engine);
}

ContentBlocker::ContentBlocker()
{
    VERIFY(ContentBlocking::FFI::rust_content_blocker_set_native_domain_resolver(resolve_registrable_domain_with_liburl));
}

ContentBlocker::~ContentBlocker()
{
    ContentBlocking::FFI::rust_content_blocker_free(m_engine.load());
}

ContentBlocker::StagedPolicy::StagedPolicy(StagedPolicy&& other)
    : is_prepared(exchange(other.is_prepared, false))
    , engine(exchange(other.engine, nullptr))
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
    is_prepared = exchange(other.is_prepared, false);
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

ErrorOr<ByteBuffer> ContentBlocker::StagedPolicy::serialize_matcher() const
{
    if (!engine || debug_attribution)
        return ByteBuffer {};
    auto matcher = ContentBlocking::FFI::rust_content_blocker_serialize_matcher(engine);
    if (!matcher.data)
        return Error::from_string_literal("Unable to serialize content blocker matcher");
    ScopeGuard free_matcher = [&] { ContentBlocking::FFI::rust_content_blocker_free_string(matcher.data, matcher.length); };
    return ByteBuffer::copy(matcher.data, matcher.length);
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
    return set_compiled_rules(Core::ImmutableBytes::adopt(TRY(compile_rules(rules_bytes))));
}

ErrorOr<ByteBuffer> ContentBlocker::compile_rules(ReadonlyBytes rules_bytes)
{
    // OPTIMIZATION: Building an engine costs the same tokenizing and flatbuffer work whether or not there are any
    //               rules to put in it, and every caller already treats a missing engine as "nothing is blocked".
    //               Empty compiled rules stand for no engine.
    if (rules_bytes.is_empty())
        return ByteBuffer {};

    auto compiled_rules = ContentBlocking::FFI::rust_content_blocker_compile(rules_bytes);
    if (!compiled_rules.data)
        return Error::from_string_literal("Failed to compile content blocker rules");
    ScopeGuard free_compiled_rules = [&] {
        ContentBlocking::FFI::rust_content_blocker_free_string(compiled_rules.data, compiled_rules.length);
    };
    return ByteBuffer::copy(compiled_rules.data, compiled_rules.length);
}

ErrorOr<void> ContentBlocker::set_compiled_rules(Core::ImmutableBytes compiled_rules)
{
    bool has_cosmetic_rules = !compiled_rules.is_empty() && compiled_rules.bytes()[0] != 0;
    void* engine = nullptr;
    if (!compiled_rules.is_empty()) {
        // The engine keeps the compiled rules alive for as long as it reads them.
        auto* context = new Core::ImmutableBytes(move(compiled_rules));
        auto bytes = context->bytes();
        engine = ContentBlocking::FFI::rust_content_blocker_create(bytes.data(), bytes.size(), context, [](void* context) {
            delete static_cast<Core::ImmutableBytes*>(context);
        });
        if (!engine)
            return Error::from_string_literal("Failed to create content blocker");
    }
    StagedPolicy staged;
    staged.is_prepared = true;
    staged.engine = engine;
    staged.has_cosmetic_rules = has_cosmetic_rules;
    {
        MutexLocker locker(m_mutex);
        staged.resource_pack = TRY(ByteBuffer::copy(m_resource_pack.bytes()));
    }
    if (engine && !staged.resource_pack.is_empty() && !ContentBlocking::FFI::rust_content_blocker_replace_resource_pack(engine, staged.resource_pack.bytes()))
        return Error::from_string_literal("Failed to attach content blocker resource pack");
    (void)install_prepared_policy(move(staged));
    return {};
}

ContentBlocker::Result ContentBlocker::check_request(URL::URL const& url, URL::URL const& source_url, ResourceType resource_type, StringView method) const
{
    if (!has_rules() || url.scheme() == "data"sv)
        return {};
    auto decision = query(url, source_url, resource_type, method);
    Result result;
    result.blocked = decision.valid && decision.should_block;
    if (decision.valid && decision.has_rewrite_action)
        result.rewritten_url = URL::Parser::basic_parse(decision.rewritten_url.bytes_as_string_view());
    if (result.blocked && decision.has_redirect_action)
        result.redirect = URL::Parser::basic_parse(decision.redirect_data_url.bytes_as_string_view());
    return result;
}

ErrorOr<void> ContentBlocker::set_resource_pack_from_bytes(ReadonlyBytes resource_pack)
{
    if (resource_pack.size() > maximum_content_blocker_resource_pack_size)
        return Error::from_string_literal("Content blocker resource pack exceeds 16 MiB");
    auto staged_resource_pack = TRY(ByteBuffer::copy(resource_pack));
    MutexLocker locker(m_mutex);
    if (!m_resource_pack.is_empty() && m_resource_pack.bytes() == resource_pack)
        return {};

    auto* engine = m_engine.load();
    if (engine) {
        if (!ContentBlocking::FFI::rust_content_blocker_replace_resource_pack(engine, resource_pack))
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

ErrorOr<ContentBlocker::StagedPolicy> ContentBlocker::stage_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask, bool is_source_bundle, Core::ImmutableBytes shared_matcher)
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
    void* engine = nullptr;
    if (!shared_matcher.is_empty() && is_source_bundle && !debug_attribution) {
        auto* context = new Core::ImmutableBytes(move(shared_matcher));
        auto bytes = context->bytes();
        engine = ContentBlocking::FFI::rust_content_blocker_create_with_shared_matcher(rules_bytes, resource_pack, active_tag_mask, bytes.data(), bytes.size(), context, [](void* context) {
            delete static_cast<Core::ImmutableBytes*>(context);
        });
    }
    // A failed mapping or incompatible cached matcher must not disable blocking.
    if (!engine) {
        engine = is_source_bundle
            ? ContentBlocking::FFI::rust_content_blocker_create_from_source_bundle_with_resource_pack_debug_and_tags(rules_bytes, resource_pack, debug_attribution, active_tag_mask)
            : ContentBlocking::FFI::rust_content_blocker_create_with_resource_pack_debug_and_tags(rules_bytes, resource_pack, debug_attribution, active_tag_mask);
    }
    if (!engine)
        return Error::from_string_literal("Failed to create content blocker or validate resource pack");

    if (rules_bytes.is_empty()) {
        ContentBlocking::FFI::rust_content_blocker_free(engine);
        engine = nullptr;
        has_cosmetic_rules = false;
    }

    StagedPolicy staged_policy;
    staged_policy.is_prepared = true;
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

ErrorOr<ContentBlocker::StagedPolicy> ContentBlocker::prepare_policy_from_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask, Core::ImmutableBytes shared_matcher)
{
    // Ensure the native domain resolver is installed even for a first-use worker job.
    (void)the();
    return stage_policy_from_bytes(source_bundle, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask, true, move(shared_matcher));
}

ErrorOr<void> ContentBlocker::validate_policy_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask) const
{
    auto staged_policy = TRY(prepare_policy_from_source_bundle(source_bundle, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask));
    (void)staged_policy;
    return {};
}

ContentBlocker::StagedPolicy ContentBlocker::install_prepared_policy(StagedPolicy&& staged_policy)
{
    VERIFY(exchange(staged_policy.is_prepared, false));
    StagedPolicy retired_policy;
    {
        MutexLocker locker(m_mutex);
        if (!staged_policy.engine && !m_engine.load() && m_dynamic_rules.rule_count() == 0 && staged_policy.dynamic_rules.rule_count() == 0 && !m_resource_pack.is_empty() && m_resource_pack.bytes() == staged_policy.resource_pack.bytes() && m_debug_attribution_enabled.load() == staged_policy.debug_attribution && m_active_social_embed_tag_mask.load() == staged_policy.active_tag_mask)
            return move(staged_policy);

        // All engine readers hold this mutex for the entire query. Once exchanged, no
        // reader can observe the retired engine, resource data or dynamic rules.
        retired_policy.engine = m_engine.exchange(staged_policy.take_engine());
        retired_policy.resource_pack = exchange(m_resource_pack, move(staged_policy.resource_pack));
        retired_policy.dynamic_rules = exchange(m_dynamic_rules, move(staged_policy.dynamic_rules));
        m_has_cosmetic_rules = staged_policy.has_cosmetic_rules;
        m_has_dynamic_rules = m_dynamic_rules.rule_count() > 0;
        m_debug_attribution_enabled = staged_policy.debug_attribution;
        m_active_social_embed_tag_mask = staged_policy.active_tag_mask;
        ++m_generation;
    }
    return retired_policy;
}

ErrorOr<void> ContentBlocker::set_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask)
{
    auto staged_policy = TRY(stage_policy_from_bytes(rules_bytes, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask, false));
    auto retired_policy = install_prepared_policy(move(staged_policy));
    return {};
}

ErrorOr<void> ContentBlocker::set_policy_from_source_bundle(ReadonlyBytes source_bundle, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes, bool debug_attribution, u8 active_tag_mask, Core::ImmutableBytes shared_matcher)
{
    auto staged_policy = TRY(prepare_policy_from_source_bundle(source_bundle, resource_pack, dynamic_rule_bytes, debug_attribution, active_tag_mask, move(shared_matcher)));
    auto retired_policy = install_prepared_policy(move(staged_policy));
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
    MutexLocker locker(m_mutex);
    NetworkDecision network_decision;
    network_decision.generation = m_generation.load();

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
        return { .valid = true, .dynamic_action = dynamic_decision.action, .matched_dynamic_rule = dynamic_decision.matched_rule, .generation = m_generation.load() };

    auto* engine = m_engine.load();
    if (!engine) {
        network_decision.valid = dynamic_decision.matched_rule.has_value();
        return network_decision;
    }

    auto url_string = serialized_url_for_matching(url);
    auto source_url_string = serialized_url_for_matching(normalized_source_url);
    auto request_type = resource_type_to_adblock_request_type(resource_type);
    auto rust_decision = ContentBlocking::FFI::rust_content_blocker_check(
        engine,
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
    MutexLocker locker(m_mutex);
    if (!has_rules())
        return false;

    auto normalized_source_url = source_url_for_matching(source_url);
    auto destination_string = serialized_url_for_matching(url);
    auto source_string = serialized_url_for_matching(normalized_source_url);
    auto request_type = resource_type_to_adblock_request_type(resource_type);
    return ContentBlocking::FFI::rust_content_blocker_matches_with_method(
        m_engine.load(),
        destination_string.bytes(),
        source_string.bytes(),
        request_type.bytes(),
        method.bytes());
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
    MutexLocker locker(m_mutex);
    if (resource_type != ResourceType::Document && resource_type != ResourceType::Subdocument)
        return {};

    auto normalized_source_url = source_url_for_matching(source_url);
    auto dynamic_decision = m_dynamic_rules.evaluate(
        serialized_url_for_matching(normalized_source_url),
        serialized_url_for_matching(url),
        dynamic_request_type(resource_type));
    auto* engine = m_engine.load();
    if (dynamic_decision.action != DynamicBlockingAction::Noop || !engine)
        return {};

    auto url_string = serialized_url_for_matching(url);
    auto source_url_string = serialized_url_for_matching(normalized_source_url);
    auto request_type = resource_type_to_adblock_request_type(resource_type);
    auto rust_policies = ContentBlocking::FFI::rust_content_blocker_get_csp_policies(
        engine,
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
    MutexLocker locker(m_mutex);
    auto* engine = m_engine.load();
    if (!engine || !m_has_cosmetic_rules.load())
        return {};
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return {};

    auto url_string = serialized_url(url);
    auto resources = ContentBlocking::FFI::rust_content_blocker_page_resources(engine, url_string.bytes());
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

Utf16String ContentBlocker::cosmetic_style_sheet_for_url(URL::URL const& url, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids, bool ignore_generic) const
{
    if (!has_cosmetic_rules())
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

    MutexLocker locker(m_mutex);
    auto* engine = m_engine.load();
    if (!engine)
        return {};
    return take_rust_utf16_string(ContentBlocking::FFI::rust_content_blocker_cosmetic_css(
        engine,
        url_string.bytes(),
        classes_bytes.bytes(),
        ids_bytes.bytes(),
        ignore_generic));
}

bool ContentBlocker::has_generic_cosmetic_selectors_for_url(URL::URL const& url, ReadonlySpan<Utf16FlyString> classes, ReadonlySpan<Utf16FlyString> ids) const
{
    if (!has_cosmetic_rules())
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

    MutexLocker locker(m_mutex);
    auto* engine = m_engine.load();
    if (!engine)
        return false;
    return ContentBlocking::FFI::rust_content_blocker_has_generic_cosmetic_selectors(
        engine,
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

// https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/API/webRequest/ResourceType
StringView ContentBlocker::web_request_type_from_fetch_metadata(Optional<Fetch::Infrastructure::Request::Destination> const& destination, Optional<Fetch::Infrastructure::Request::InitiatorType> const& initiator_type, Fetch::Infrastructure::Request::Mode mode)
{
    using Fetch::Infrastructure::Request;
    // NB: The webRequest API tells apart some types that the content blocker does not.
    if (destination.has_value()) {
        switch (*destination) {
        case Request::Destination::Manifest:
            return "web_manifest"sv;
        case Request::Destination::Report:
            return "csp_report"sv;
        case Request::Destination::XSLT:
            return "xslt"sv;
        default:
            break;
        }
    } else if (initiator_type == Request::InitiatorType::Beacon) {
        return "beacon"sv;
    }

    auto type = resource_type_from_fetch_metadata(destination, initiator_type, mode);
    switch (type) {
    case ResourceType::Document:
        return "main_frame"sv;
    case ResourceType::Subdocument:
        return "sub_frame"sv;
    default:
        // NB: The other types have the names that the content blocker gives them.
        return resource_type_to_adblock_request_type(type);
    }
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
