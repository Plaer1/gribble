/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>

#include <AK/Array.h>
#include <AK/CharacterTypes.h>
#include <AK/QuickSort.h>
#include <AK/StringBuilder.h>
#include <AK/Utf8View.h>
#include <LibURL/Host.h>
#include <LibURL/Parser.h>

namespace Web {

static Optional<DynamicBlockingAction> parse_action(StringView text)
{
    if (text == "block"sv)
        return DynamicBlockingAction::Block;
    if (text == "allow"sv)
        return DynamicBlockingAction::Allow;
    if (text == "noop"sv)
        return DynamicBlockingAction::Noop;
    return {};
}

static StringView action_name(DynamicBlockingAction action)
{
    switch (action) {
    case DynamicBlockingAction::Block:
        return "block"sv;
    case DynamicBlockingAction::Allow:
        return "allow"sv;
    case DynamicBlockingAction::Noop:
        return "noop"sv;
    }
    VERIFY_NOT_REACHED();
}

static ErrorOr<String> canonicalize_host(StringView input, bool allow_wildcard)
{
    if (allow_wildcard && input == "*"sv)
        return "*"_string;
    if (input.is_empty() || input.length() > 253 || input.contains('/') || input.contains('@') || input.contains('?') || input.contains('#') || input.contains('*'))
        return Error::from_string_literal("Invalid dynamic rule hostname");
    for (auto byte : input.bytes()) {
        auto value = static_cast<u8>(byte);
        if (value <= 0x20 || value == 0x7f)
            return Error::from_string_literal("Invalid dynamic rule hostname");
    }

    auto parsed = URL::Parser::parse_host(input);
    if (!parsed.has_value() || parsed->is_empty_host() || (!parsed->is_domain() && !parsed->has<IPv4Address>() && !parsed->has<IPv6Address>()))
        return Error::from_string_literal("Invalid dynamic rule hostname");
    return parsed->serialize();
}

static ErrorOr<DynamicBlockingRule> make_rule(StringView source, StringView destination, StringView type, DynamicBlockingAction action)
{
    static constexpr Array valid_types {
        "*"sv,
        "3p"sv,
        "image"sv,
        "inline-script"sv,
        "websocket"sv,
        "1p-script"sv,
        "3p-script"sv,
        "3p-frame"sv,
    };
    if (!valid_types.contains_slow(type))
        return Error::from_string_literal("Unknown dynamic rule type");
    if (destination != "*"sv && type != "*"sv)
        return Error::from_string_literal("Destination-specific rules require type '*'");
    return DynamicBlockingRule { TRY(canonicalize_host(source, true)), TRY(canonicalize_host(destination, true)), TRY(String::from_utf8(type)), action };
}

static ErrorOr<String> rule_key(StringView source, StringView destination, StringView type)
{
    StringBuilder builder;
    TRY(builder.try_append(source));
    TRY(builder.try_append('\n'));
    TRY(builder.try_append(destination));
    TRY(builder.try_append('\n'));
    TRY(builder.try_append(type));
    return builder.to_string();
}

static ErrorOr<HashMap<String, DynamicBlockingRule>> make_index(Vector<DynamicBlockingRule> const& rules)
{
    HashMap<String, DynamicBlockingRule> index;
    TRY(index.try_ensure_capacity(rules.size()));
    for (auto const& rule : rules)
        TRY(index.try_set(TRY(rule_key(rule.source_host, rule.destination_host, rule.type)), rule));
    return index;
}

static ErrorOr<Vector<DynamicBlockingRule>> copy_rules(Vector<DynamicBlockingRule> const& rules)
{
    Vector<DynamicBlockingRule> copy;
    TRY(copy.try_ensure_capacity(rules.size()));
    for (auto const& rule : rules)
        TRY(copy.try_append(rule));
    return copy;
}

ErrorOr<DynamicBlockingImportResult> DynamicContentBlockingRules::replace_rules(StringView input)
{
    if (input.length() > maximum_import_bytes)
        return Error::from_string_literal("Dynamic rules import exceeds 1 MiB");

    Vector<DynamicBlockingRule> parsed_rules;
    HashMap<String, size_t> parsed_positions;
    DynamicBlockingImportResult result;
    size_t line_number = 0;
    size_t start = 0;
    bool diagnostics_truncated = false;
    while (start <= input.length()) {
        auto end = input.find('\n', start).value_or(input.length());
        auto line = input.substring_view(start, end - start).trim_whitespace();
        ++line_number;
        start = end + 1;
        if (line.is_empty() || line.starts_with("#"sv)) {
            if (end == input.length())
                break;
            continue;
        }

        Array<StringView, 4> columns;
        size_t column_count = 0;
        size_t offset = 0;
        while (offset < line.length()) {
            while (offset < line.length() && is_ascii_space(line[offset]))
                ++offset;
            if (offset == line.length())
                break;
            auto column_end = offset;
            while (column_end < line.length() && !is_ascii_space(line[column_end]))
                ++column_end;
            if (column_count < columns.size())
                columns[column_count] = line.substring_view(offset, column_end - offset);
            ++column_count;
            offset = column_end;
        }

        Optional<String> message;
        if (column_count != 4) {
            message = "Expected four whitespace-separated columns"_string;
        } else if (auto action = parse_action(columns[3]); !action.has_value()) {
            message = "Unknown dynamic rule action"_string;
        } else {
            auto rule = make_rule(columns[0], columns[1], columns[2], action.value());
            if (rule.is_error()) {
                message = "Invalid dynamic rule hostname or type"_string;
            } else {
                auto new_rule = rule.release_value();
                auto key = TRY(rule_key(new_rule.source_host, new_rule.destination_host, new_rule.type));
                auto duplicate = parsed_positions.find(key);
                if (duplicate != parsed_positions.end()) {
                    parsed_rules[duplicate->value] = move(new_rule);
                } else if (parsed_rules.size() == maximum_rules) {
                    message = "Dynamic rules import exceeds 10,000 rules"_string;
                } else {
                    auto index = parsed_rules.size();
                    TRY(parsed_rules.try_append(move(new_rule)));
                    TRY(parsed_positions.try_set(move(key), index));
                }
            }
        }
        if (message.has_value()) {
            if (result.diagnostics.size() < 512) {
                TRY(result.diagnostics.try_append({ line_number, message.release_value() }));
            } else if (!diagnostics_truncated) {
                diagnostics_truncated = true;
                result.diagnostics.last().message = "Diagnostics truncated after 512 invalid lines"_string;
                result.diagnostics.last().line_number = line_number;
            }
        }
        if (end == input.length())
            break;
    }

    result.imported_rule_count = parsed_rules.size();
    if (!result.diagnostics.is_empty())
        return result;
    auto permanent_rules = TRY(copy_rules(parsed_rules));
    auto permanent_index = TRY(make_index(permanent_rules));
    auto working_index = TRY(make_index(parsed_rules));
    m_permanent_rules = move(permanent_rules);
    m_working_rules = move(parsed_rules);
    m_permanent_index = move(permanent_index);
    m_working_index = move(working_index);
    return result;
}

ErrorOr<void> DynamicContentBlockingRules::set_rule(StringView source, StringView destination, StringView type, DynamicBlockingAction action)
{
    if (action != DynamicBlockingAction::Block && action != DynamicBlockingAction::Allow && action != DynamicBlockingAction::Noop)
        return Error::from_string_literal("Unknown dynamic rule action");
    auto rule = TRY(make_rule(source, destination, type, action));
    auto key = TRY(rule_key(rule.source_host, rule.destination_host, rule.type));
    auto existing = m_working_index.find(key);
    if (existing != m_working_index.end()) {
        existing->value = rule;
        auto vector_rule = m_working_rules.find_if([&](auto const& candidate) {
            return candidate.source_host == rule.source_host && candidate.destination_host == rule.destination_host && candidate.type == rule.type;
        });
        VERIFY(vector_rule != m_working_rules.end());
        *vector_rule = move(rule);
        return {};
    }
    if (m_working_rules.size() == maximum_rules)
        return Error::from_string_literal("Dynamic rules working set exceeds 10,000 rules");
    TRY(m_working_rules.try_append(move(rule)));
    auto const& appended_rule = m_working_rules.last();
    auto index_result = m_working_index.try_set(move(key), appended_rule);
    if (index_result.is_error()) {
        m_working_rules.take_last();
        return index_result.release_error();
    }
    return {};
}

ErrorOr<bool> DynamicContentBlockingRules::remove_rule(StringView source, StringView destination, StringView type)
{
    auto normalized_source = TRY(canonicalize_host(source, true));
    auto normalized_destination = TRY(canonicalize_host(destination, true));
    auto normalized_type = TRY(String::from_utf8(type));
    auto key = TRY(rule_key(normalized_source, normalized_destination, normalized_type));
    if (!m_working_index.remove(key))
        return false;
    for (size_t index = 0; index < m_working_rules.size(); ++index) {
        auto const& candidate = m_working_rules[index];
        if (candidate.source_host == normalized_source && candidate.destination_host == normalized_destination && candidate.type == normalized_type) {
            m_working_rules.remove(index);
            return true;
        }
    }
    VERIFY_NOT_REACHED();
}

ErrorOr<void> DynamicContentBlockingRules::commit()
{
    auto permanent_rules = TRY(copy_rules(m_working_rules));
    auto permanent_index = TRY(make_index(permanent_rules));
    m_permanent_rules = move(permanent_rules);
    m_permanent_index = move(permanent_index);
    return {};
}

ErrorOr<void> DynamicContentBlockingRules::revert()
{
    auto working_rules = TRY(copy_rules(m_permanent_rules));
    auto working_index = TRY(make_index(working_rules));
    m_working_rules = move(working_rules);
    m_working_index = move(working_index);
    return {};
}

struct ParsedRequestHost {
    String host;
    Optional<String> registrable_domain;
    bool is_ip { false };
};

static Optional<ParsedRequestHost> request_host(StringView input)
{
    auto url = URL::Parser::basic_parse(input);
    if (!url.has_value() || (url->scheme() != "http"sv && url->scheme() != "https"sv && url->scheme() != "ws"sv && url->scheme() != "wss"sv) || !url->host().has_value() || url->host()->is_empty_host())
        return {};
    auto const& host = url->host().value();
    auto is_ip = host.has<IPv4Address>() || host.has<IPv6Address>();
    return ParsedRequestHost { host.serialize(), host.registrable_domain(), is_ip };
}

static Vector<String> hostname_scopes(ParsedRequestHost const& host)
{
    Vector<String> scopes;
    if (host.is_ip) {
        scopes.append(host.host);
        scopes.append("*"_string);
        return scopes;
    }
    auto current = host.host.bytes_as_string_view();
    while (true) {
        scopes.append(MUST(String::from_utf8(current)));
        auto dot = current.find('.');
        if (!dot.has_value())
            break;
        current = current.substring_view(dot.value() + 1);
    }
    scopes.append("*"_string);
    return scopes;
}

static bool is_third_party(ParsedRequestHost const& source, ParsedRequestHost const& destination)
{
    StringView source_domain = source.registrable_domain.has_value() ? source.registrable_domain->bytes_as_string_view() : source.host.bytes_as_string_view();
    StringView destination_host = destination.host.bytes_as_string_view();
    if (source.is_ip || destination.is_ip)
        return source.host != destination.host;
    if (destination_host == source_domain)
        return false;
    if (destination_host.length() <= source_domain.length() || !destination_host.ends_with(source_domain))
        return true;
    return destination_host[destination_host.length() - source_domain.length() - 1] != '.';
}

DynamicBlockingDecision DynamicContentBlockingRules::evaluate(StringView source_url, StringView destination_url, StringView type) const
{
    auto source = request_host(source_url);
    auto destination = request_host(destination_url);
    if (!destination.has_value())
        return {};

    auto source_scopes = source.has_value() ? hostname_scopes(source.value()) : Vector<String> { "*"_string };
    auto destination_scopes = hostname_scopes(destination.value());
    auto lookup = [&](StringView source_scope, StringView destination_scope, StringView wanted_type) -> Optional<DynamicBlockingRule> {
        auto key = MUST(rule_key(source_scope, destination_scope, wanted_type));
        auto found = m_working_index.find(key);
        if (found == m_working_index.end())
            return {};
        return found->value;
    };

    // A destination-specific wildcard cell precedes all party/type wildcard cells.
    for (auto const& destination_scope : destination_scopes) {
        if (destination_scope == "*"sv)
            break;
        for (auto const& source_scope : source_scopes) {
            if (auto rule = lookup(source_scope, destination_scope, "*"sv); rule.has_value())
                return { rule->action, rule };
        }
    }

    Vector<StringView> types;
    auto third_party = source.has_value() ? Optional<bool> { is_third_party(source.value(), destination.value()) } : Optional<bool> {};
    if (third_party.has_value() && third_party.value()) {
        if (type == "script"sv)
            types.append("3p-script"sv);
        else if (type == "frame"sv)
            types.append("3p-frame"sv);
        types.append("3p"sv);
    } else if (third_party.has_value() && type == "script"sv) {
        types.append("1p-script"sv);
    }
    if (type == "image"sv || type == "inline-script"sv)
        types.append(type);
    if (type == "websocket"sv)
        types.append(type);
    types.append("*"sv);

    for (auto wanted_type : types) {
        for (auto const& source_scope : source_scopes) {
            if (auto rule = lookup(source_scope, "*"sv, wanted_type); rule.has_value())
                return { rule->action, rule };
        }
    }
    return {};
}

String DynamicContentBlockingRules::export_rules() const
{
    auto sorted = m_working_rules;
    AK::quick_sort(sorted, [](auto const& a, auto const& b) {
        if (a.source_host != b.source_host)
            return a.source_host < b.source_host;
        if (a.destination_host != b.destination_host)
            return a.destination_host < b.destination_host;
        return a.type < b.type;
    });
    StringBuilder builder;
    for (auto const& rule : sorted)
        builder.appendff("{} {} {} {}\n", rule.source_host, rule.destination_host, rule.type, action_name(rule.action));
    return MUST(builder.to_string());
}

}
