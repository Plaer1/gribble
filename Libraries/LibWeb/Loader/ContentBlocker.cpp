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

namespace Web {

static constexpr auto empty_resource_pack_json = R"({"version":1,"resources":[]})"sv;
static constexpr size_t maximum_content_blocker_resource_pack_size = 16 * MiB;

ContentBlocker& ContentBlocker::the()
{
    static ContentBlocker& blocker = *new ContentBlocker;
    return blocker;
}

ContentBlocker::ContentBlocker() = default;

ContentBlocker::~ContentBlocker()
{
    ContentBlocking::FFI::rust_content_blocker_free(m_engine);
}

ContentBlocker::StagedPolicy::StagedPolicy(StagedPolicy&& other)
    : engine(exchange(other.engine, nullptr))
    , has_cosmetic_rules(exchange(other.has_cosmetic_rules, false))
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
        if (!m_engine && m_dynamic_rules.rule_count() == 0)
            return {};
    }

    auto pack_bytes = m_resource_pack.is_empty() ? empty_resource_pack_json.bytes() : m_resource_pack.bytes();
    return set_rules_and_resource_pack_from_bytes(rules_bytes, pack_bytes);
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
    return set_policy_from_bytes(rules_bytes, resource_pack, {});
}

ErrorOr<ContentBlocker::StagedPolicy> ContentBlocker::stage_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes)
{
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

    auto* engine = ContentBlocking::FFI::rust_content_blocker_create_with_resource_pack(rules_bytes, resource_pack);
    if (!engine)
        return Error::from_string_literal("Failed to create content blocker or validate resource pack");

    auto has_cosmetic_rules = rules_contain_cosmetic_rules(rules_bytes);

    if (rules_bytes.is_empty()) {
        ContentBlocking::FFI::rust_content_blocker_free(engine);
        engine = nullptr;
        has_cosmetic_rules = false;
    }

    StagedPolicy staged_policy;
    staged_policy.engine = engine;
    staged_policy.has_cosmetic_rules = has_cosmetic_rules;
    staged_policy.resource_pack = move(staged_resource_pack);
    staged_policy.dynamic_rules = move(staged_dynamic_rules);
    return staged_policy;
}

ErrorOr<void> ContentBlocker::validate_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes) const
{
    auto staged_policy = TRY(stage_policy_from_bytes(rules_bytes, resource_pack, dynamic_rule_bytes));
    (void)staged_policy;
    return {};
}

ErrorOr<void> ContentBlocker::set_policy_from_bytes(ReadonlyBytes rules_bytes, ReadonlyBytes resource_pack, ReadonlyBytes dynamic_rule_bytes)
{
    auto staged_policy = TRY(stage_policy_from_bytes(rules_bytes, resource_pack, dynamic_rule_bytes));
    if (rules_bytes.is_empty() && !m_engine && m_dynamic_rules.rule_count() == 0 && staged_policy.dynamic_rules.rule_count() == 0 && !m_resource_pack.is_empty() && m_resource_pack.bytes() == resource_pack)
        return {};

    ContentBlocking::FFI::rust_content_blocker_free(m_engine);
    m_engine = staged_policy.take_engine();
    m_has_cosmetic_rules = staged_policy.has_cosmetic_rules;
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
    network_decision.redirect_data_url = copy_string(rust_decision.redirect);
    network_decision.rewritten_url = copy_string(rust_decision.rewritten_url);
    network_decision.matched_filter = copy_string(rust_decision.filter);
    network_decision.matched_exception = copy_string(rust_decision.exception);
    return network_decision;
}

String ContentBlocker::query_document_csp(URL::URL const& url, URL::URL const& source_url, StringView method, ResourceType resource_type) const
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
    auto rust_string = ContentBlocking::FFI::rust_content_blocker_get_csp_directives(
        m_engine,
        url_string.bytes(),
        source_url_string.bytes(),
        request_type.bytes(),
        method.bytes());
    if (!rust_string.data)
        return {};

    ArmedScopeGuard free_string = [&] {
        ContentBlocking::FFI::rust_content_blocker_free_string(rust_string.data, rust_string.length);
    };
    auto result = String::from_utf8({ reinterpret_cast<char const*>(rust_string.data), rust_string.length });
    if (result.is_error())
        return {};
    return result.release_value();
}

bool ContentBlocker::is_filtered(URL::URL const& url, URL::URL const& source_url, ResourceType resource_type, StringView method) const
{
    auto decision = query(url, source_url, resource_type, method);
    return decision.valid && decision.should_block;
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
