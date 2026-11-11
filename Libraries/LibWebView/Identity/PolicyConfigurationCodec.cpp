/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>

namespace WebView {

static Error invalid_policy_document()
{
    return Error::from_string_literal("Invalid identity policy document");
}

static Optional<StringView> action_name(IdentityPolicyAction action)
{
    switch (action) {
    case IdentityPolicyAction::Native:
        return "native"sv;
    case IdentityPolicyAction::Exclude:
        return "exclude"sv;
    case IdentityPolicyAction::Profile:
        return "profile"sv;
    }
    return {};
}

static Optional<IdentityPolicyAction> parse_action(StringView action)
{
    if (action == "native"sv)
        return IdentityPolicyAction::Native;
    if (action == "exclude"sv)
        return IdentityPolicyAction::Exclude;
    if (action == "profile"sv)
        return IdentityPolicyAction::Profile;
    return {};
}

static Optional<StringView> site_rule_match_kind_name(IdentitySiteRuleMatchKind kind)
{
    switch (kind) {
    case IdentitySiteRuleMatchKind::HostAndPath:
        return "hostPath"sv;
    case IdentitySiteRuleMatchKind::ExactURL:
        return "exactUrl"sv;
    case IdentitySiteRuleMatchKind::RegularExpression:
        return "regex"sv;
    }
    return {};
}

static Optional<IdentitySiteRuleMatchKind> parse_site_rule_match_kind(StringView kind)
{
    if (kind == "hostPath"sv)
        return IdentitySiteRuleMatchKind::HostAndPath;
    if (kind == "exactUrl"sv)
        return IdentitySiteRuleMatchKind::ExactURL;
    if (kind == "regex"sv)
        return IdentitySiteRuleMatchKind::RegularExpression;
    return {};
}

static Optional<StringView> site_rule_ordering_name(IdentitySiteRuleOrdering ordering)
{
    switch (ordering) {
    case IdentitySiteRuleOrdering::NativeSpecificity:
        return "nativeSpecificity"sv;
    case IdentitySiteRuleOrdering::ImportedSourceOrder:
        return "importedSourceOrder"sv;
    }
    return {};
}

static Optional<IdentitySiteRuleOrdering> parse_site_rule_ordering(StringView ordering)
{
    if (ordering == "nativeSpecificity"sv)
        return IdentitySiteRuleOrdering::NativeSpecificity;
    if (ordering == "importedSourceOrder"sv)
        return IdentitySiteRuleOrdering::ImportedSourceOrder;
    return {};
}

static Optional<StringView> selector_mode_name(IdentitySelectorMode mode)
{
    switch (mode) {
    case IdentitySelectorMode::Structured:
        return "structured"sv;
    case IdentitySelectorMode::Blacklist:
        return "blacklist"sv;
    case IdentitySelectorMode::Whitelist:
        return "whitelist"sv;
    case IdentitySelectorMode::Custom:
        return "custom"sv;
    }
    return {};
}

static Optional<IdentitySelectorMode> parse_selector_mode(StringView mode)
{
    if (mode == "structured"sv)
        return IdentitySelectorMode::Structured;
    if (mode == "blacklist"sv)
        return IdentitySelectorMode::Blacklist;
    if (mode == "whitelist"sv)
        return IdentitySelectorMode::Whitelist;
    if (mode == "custom"sv)
        return IdentitySelectorMode::Custom;
    return {};
}

static ErrorOr<void> reject_unknown_fields(JsonObject const& object, ReadonlySpan<StringView> allowed)
{
    bool unknown = false;
    object.for_each_member([&](String const& key, JsonValue const&) {
        if (!allowed.contains_slow(key))
            unknown = true;
    });
    if (unknown)
        return invalid_policy_document();
    return {};
}

static ErrorOr<void> reject_duplicate_json_keys(StringView input)
{
    Vector<HashTable<String>> object_keys;
    size_t cursor = 0;
    while (cursor < input.bytes().size()) {
        if (input[cursor] == '"') {
            auto start = cursor++;
            bool escaped = false;
            while (cursor < input.bytes().size()) {
                auto byte = input[cursor++];
                if (escaped) {
                    escaped = false;
                    continue;
                }
                if (byte == '\\') {
                    escaped = true;
                    continue;
                }
                if (byte == '"')
                    break;
            }
            auto token_end = cursor;
            auto after = cursor;
            while (after < input.bytes().size() && (input[after] == ' ' || input[after] == '\n' || input[after] == '\r' || input[after] == '\t'))
                ++after;
            if (!object_keys.is_empty() && after < input.bytes().size() && input[after] == ':') {
                auto key_value = TRY(JsonValue::from_string(input.substring_view(start, token_end - start)));
                if (!key_value.is_string())
                    return invalid_policy_document();
                auto key = key_value.as_string();
                auto& current = object_keys.last();
                if (current.contains(key))
                    return invalid_policy_document();
                TRY(current.try_set(move(key)));
            }
            cursor = after;
            continue;
        }
        if (input[cursor] == '{') {
            if (object_keys.size() >= 32)
                return invalid_policy_document();
            object_keys.append(HashTable<String> {});
        } else if (input[cursor] == '}' && !object_keys.is_empty()) {
            object_keys.take_last();
        }
        ++cursor;
    }
    return {};
}

static ErrorOr<void> serialize_override(JsonArray& array, IdentityOverride const& override)
{
    JsonObject item;
    item.set("contextId"sv, override.context_id);
    item.set("action"sv, *action_name(override.action));
    if (override.profile_id.has_value())
        item.set("profileId"sv, *override.profile_id);
    TRY(array.append(move(item)));
    return {};
}

static ErrorOr<void> serialize_site_rule(JsonArray& array, IdentitySiteRule const& rule)
{
    JsonObject item;
    item.set("id"sv, rule.id);
    item.set("order"sv, rule.order);
    item.set("enabled"sv, rule.enabled);
    item.set("hostPattern"sv, rule.host_pattern);
    if (rule.scheme.has_value())
        item.set("scheme"sv, *rule.scheme);
    if (rule.port.has_value())
        item.set("port"sv, *rule.port);
    item.set("pathGlob"sv, rule.path_glob);
    item.set("action"sv, *action_name(rule.action));
    item.set("matchKind"sv, *site_rule_match_kind_name(rule.match_kind));
    if (rule.selector.has_value())
        item.set("selector"sv, *rule.selector);
    if (rule.ordering != IdentitySiteRuleOrdering::NativeSpecificity)
        item.set("ordering"sv, *site_rule_ordering_name(rule.ordering));
    if (rule.profile_id.has_value())
        item.set("profileId"sv, *rule.profile_id);
    TRY(array.append(move(item)));
    return {};
}

ErrorOr<String> IdentityPolicyConfigurationCodec::encode(IdentityPolicyConfiguration const& configuration)
{
    if (configuration.revision > 0x7fffffffffffffffULL)
        return invalid_policy_document();
    auto validated = TRY(IdentityPolicy::create(configuration));
    (void)validated;

    JsonObject root;
    root.set("version"sv, 2);
    root.set("revision"sv, static_cast<i64>(configuration.revision));
    auto profile_json = TRY(serialize_identity_profiles(configuration.profiles.span()));
    auto profile_document = TRY(JsonValue::from_string(profile_json.bytes_as_string_view()));
    if (!profile_document.is_object())
        return invalid_policy_document();
    auto profile_array = profile_document.as_object().get_array("profiles"sv);
    if (!profile_array.has_value())
        return invalid_policy_document();
    root.set("profiles"sv, *profile_array);
    if (configuration.default_profile_id.has_value())
        root.set("defaultProfileId"sv, *configuration.default_profile_id);
    root.set("googleSiteRulesOverrideContext"sv, configuration.google_site_rules_override_context);
    if (configuration.selector_mode != IdentitySelectorMode::Structured)
        root.set("selectorMode"sv, *selector_mode_name(configuration.selector_mode));
    auto serialize_strings = [](Vector<String> const& values) {
        JsonArray array;
        for (auto const& value : values)
            array.must_append(value);
        return array;
    };
    if (!configuration.blacklist_hosts.is_empty())
        root.set("blacklistHosts"sv, serialize_strings(configuration.blacklist_hosts));
    if (!configuration.whitelist_hosts.is_empty())
        root.set("whitelistHosts"sv, serialize_strings(configuration.whitelist_hosts));
    if (!configuration.custom_fallback_profile_ids.is_empty())
        root.set("customFallbackProfileIds"sv, serialize_strings(configuration.custom_fallback_profile_ids));
    root.set("protectedUrlKeywords"sv, serialize_strings(configuration.protected_url_keywords));
    if (!configuration.custom_pools.is_empty()) {
        JsonArray pools;
        for (auto const& pool : configuration.custom_pools) {
            JsonObject item;
            item.set("id"sv, pool.id);
            item.set("hosts"sv, serialize_strings(pool.host_patterns));
            item.set("profileIds"sv, serialize_strings(pool.profile_ids));
            pools.must_append(move(item));
        }
        root.set("customPools"sv, move(pools));
    }

    JsonArray window_overrides;
    for (auto const& override : configuration.window_overrides)
        TRY(serialize_override(window_overrides, override));
    root.set("windowOverrides"sv, move(window_overrides));
    JsonArray tab_overrides;
    for (auto const& override : configuration.tab_overrides)
        TRY(serialize_override(tab_overrides, override));
    root.set("tabOverrides"sv, move(tab_overrides));
    JsonArray site_rules;
    for (auto const& rule : configuration.site_rules)
        TRY(serialize_site_rule(site_rules, rule));
    root.set("siteRules"sv, move(site_rules));

    auto serialized = root.serialized();
    if (serialized.bytes().size() > maximum_document_bytes)
        return invalid_policy_document();
    return serialized;
}

static ErrorOr<Vector<IdentityOverride>> parse_overrides(JsonValue const& value)
{
    if (!value.is_array() || value.as_array().size() > IdentityPolicy::maximum_overrides_per_scope)
        return invalid_policy_document();
    Vector<IdentityOverride> overrides;
    overrides.ensure_capacity(value.as_array().size());
    for (auto const& row : value.as_array().values()) {
        if (!row.is_object())
            return invalid_policy_document();
        auto const& object = row.as_object();
        static constexpr StringView allowed[] { "contextId"sv, "action"sv, "profileId"sv };
        TRY(reject_unknown_fields(object, allowed));
        auto context_id = object.get_integer<i64>("contextId"sv);
        auto action_text = object.get_string("action"sv);
        auto action = action_text.has_value() ? parse_action(action_text->bytes_as_string_view()) : Optional<IdentityPolicyAction> {};
        Optional<String> profile_id;
        if (object.has("profileId"sv)) {
            auto profile = object.get_string("profileId"sv);
            if (!profile.has_value())
                return invalid_policy_document();
            profile_id = *profile;
        }
        if (!context_id.has_value() || !action.has_value())
            return invalid_policy_document();
        overrides.append({ *context_id, *action, move(profile_id) });
    }
    return overrides;
}

static ErrorOr<Vector<IdentitySiteRule>> parse_site_rules(JsonValue const& value, i64 version)
{
    if (!value.is_array() || value.as_array().size() > IdentityPolicy::maximum_site_rules)
        return invalid_policy_document();
    Vector<IdentitySiteRule> rules;
    rules.ensure_capacity(value.as_array().size());
    for (auto const& row : value.as_array().values()) {
        if (!row.is_object())
            return invalid_policy_document();
        auto const& object = row.as_object();
        static constexpr StringView allowed[] { "id"sv, "order"sv, "enabled"sv, "hostPattern"sv, "scheme"sv, "port"sv, "pathGlob"sv, "action"sv, "profileId"sv, "matchKind"sv, "selector"sv, "ordering"sv };
        TRY(reject_unknown_fields(object, allowed));
        if (version == 1 && (object.has("matchKind"sv) || object.has("selector"sv)))
            return invalid_policy_document();
        if (version == 1 && object.has("ordering"sv))
            return invalid_policy_document();
        auto id = object.get_string("id"sv);
        auto order = object.get_integer<u32>("order"sv);
        auto enabled = object.get_bool("enabled"sv);
        auto host = object.get_string("hostPattern"sv);
        auto path = object.get_string("pathGlob"sv);
        auto action_text = object.get_string("action"sv);
        auto action = action_text.has_value() ? parse_action(action_text->bytes_as_string_view()) : Optional<IdentityPolicyAction> {};
        if (!id.has_value() || !order.has_value() || !enabled.has_value() || !host.has_value() || !path.has_value() || !action.has_value())
            return invalid_policy_document();
        IdentitySiteRule rule;
        rule.id = *id;
        rule.order = *order;
        rule.enabled = *enabled;
        rule.host_pattern = *host;
        rule.path_glob = *path;
        rule.action = *action;
        if (object.has("matchKind"sv)) {
            auto match_kind_text = object.get_string("matchKind"sv);
            auto match_kind = match_kind_text.has_value() ? parse_site_rule_match_kind(match_kind_text->bytes_as_string_view()) : Optional<IdentitySiteRuleMatchKind> {};
            if (!match_kind.has_value())
                return invalid_policy_document();
            rule.match_kind = *match_kind;
        }
        if (object.has("selector"sv)) {
            auto selector = object.get_string("selector"sv);
            if (!selector.has_value())
                return invalid_policy_document();
            rule.selector = *selector;
        }
        if (object.has("ordering"sv)) {
            auto ordering_text = object.get_string("ordering"sv);
            auto ordering = ordering_text.has_value() ? parse_site_rule_ordering(ordering_text->bytes_as_string_view()) : Optional<IdentitySiteRuleOrdering> {};
            if (!ordering.has_value())
                return invalid_policy_document();
            rule.ordering = *ordering;
        }
        if (object.has("scheme"sv)) {
            auto scheme = object.get_string("scheme"sv);
            if (!scheme.has_value())
                return invalid_policy_document();
            rule.scheme = *scheme;
        }
        if (object.has("port"sv)) {
            auto port = object.get_integer<u16>("port"sv);
            if (!port.has_value())
                return invalid_policy_document();
            rule.port = *port;
        }
        if (object.has("profileId"sv)) {
            auto profile = object.get_string("profileId"sv);
            if (!profile.has_value())
                return invalid_policy_document();
            rule.profile_id = *profile;
        }
        rules.append(move(rule));
    }
    return rules;
}

ErrorOr<IdentityPolicyConfiguration> IdentityPolicyConfigurationCodec::decode(StringView serialized)
{
    if (serialized.is_empty() || serialized.bytes().size() > maximum_document_bytes)
        return invalid_policy_document();
    TRY(String::from_utf8(serialized));
    TRY(reject_duplicate_json_keys(serialized));
    auto parsed = TRY(JsonValue::from_string(serialized));
    if (!parsed.is_object())
        return invalid_policy_document();
    auto const& root = parsed.as_object();
    static constexpr StringView allowed[] { "version"sv, "revision"sv, "profiles"sv, "defaultProfileId"sv, "googleSiteRulesOverrideContext"sv, "windowOverrides"sv, "tabOverrides"sv, "siteRules"sv, "selectorMode"sv, "blacklistHosts"sv, "whitelistHosts"sv, "customPools"sv, "customFallbackProfileIds"sv, "protectedUrlKeywords"sv };
    TRY(reject_unknown_fields(root, allowed));
    auto version = root.get_integer<i64>("version"sv);
    auto revision = root.get_integer<i64>("revision"sv);
    auto profiles = root.get_array("profiles"sv);
    auto google_override = root.get_bool("googleSiteRulesOverrideContext"sv);
    auto window_value = root.get("windowOverrides"sv);
    auto tab_value = root.get("tabOverrides"sv);
    auto site_value = root.get("siteRules"sv);
    if (!version.has_value() || (version.value() != 1 && version.value() != 2) || !revision.has_value() || revision.value() < 0 || !profiles.has_value() || !google_override.has_value() || !window_value.has_value() || !tab_value.has_value() || !site_value.has_value())
        return invalid_policy_document();

    JsonObject profile_document;
    profile_document.set("version"sv, 1);
    profile_document.set("profiles"sv, *profiles);
    auto profiles_string = profile_document.serialized();
    auto parsed_profiles = TRY(parse_identity_profiles(profiles_string.bytes_as_string_view()));
    auto window_overrides = TRY(parse_overrides(*window_value));
    auto tab_overrides = TRY(parse_overrides(*tab_value));
    auto site_rules = TRY(parse_site_rules(*site_value, version.value()));

    IdentityPolicyConfiguration configuration;
    configuration.revision = static_cast<u64>(revision.value());
    configuration.profiles = move(parsed_profiles);
    configuration.google_site_rules_override_context = *google_override;
    configuration.window_overrides = move(window_overrides);
    configuration.tab_overrides = move(tab_overrides);
    configuration.site_rules = move(site_rules);
    auto parse_strings = [&](StringView key, Vector<String>& output, size_t maximum) -> ErrorOr<void> {
        if (!root.has(key))
            return {};
        auto value = root.get_array(key);
        if (!value.has_value() || value->size() > maximum)
            return invalid_policy_document();
        output.ensure_capacity(value->size());
        for (auto const& item : value->values()) {
            if (!item.is_string() || item.as_string().bytes().size() > IdentityPolicy::maximum_host_pattern_bytes)
                return invalid_policy_document();
            output.append(item.as_string());
        }
        return {};
    };
    if (root.has("selectorMode"sv)) {
        auto mode_text = root.get_string("selectorMode"sv);
        auto mode = mode_text.has_value() ? parse_selector_mode(mode_text->bytes_as_string_view()) : Optional<IdentitySelectorMode> {};
        if (!mode.has_value())
            return invalid_policy_document();
        configuration.selector_mode = *mode;
    }
    TRY(parse_strings("blacklistHosts"sv, configuration.blacklist_hosts, IdentityPolicy::maximum_selector_hosts));
    TRY(parse_strings("whitelistHosts"sv, configuration.whitelist_hosts, IdentityPolicy::maximum_selector_hosts));
    TRY(parse_strings("customFallbackProfileIds"sv, configuration.custom_fallback_profile_ids, IdentityPolicy::maximum_pool_profiles));
    if (root.has("protectedUrlKeywords"sv))
        TRY(parse_strings("protectedUrlKeywords"sv, configuration.protected_url_keywords, IdentityPolicy::maximum_protected_keywords));
    else
        configuration.protected_url_keywords = default_protected_url_keywords();
    size_t total_selector_hosts = configuration.blacklist_hosts.size() + configuration.whitelist_hosts.size();
    if (total_selector_hosts > IdentityPolicy::maximum_selector_hosts)
        return invalid_policy_document();
    if (root.has("customPools"sv)) {
        auto pools = root.get_array("customPools"sv);
        if (!pools.has_value() || pools->size() > IdentityPolicy::maximum_custom_pools)
            return invalid_policy_document();
        configuration.custom_pools.ensure_capacity(pools->size());
        for (auto const& row : pools->values()) {
            if (!row.is_object())
                return invalid_policy_document();
            auto const& object = row.as_object();
            static constexpr StringView pool_allowed[] { "id"sv, "hosts"sv, "profileIds"sv };
            TRY(reject_unknown_fields(object, pool_allowed));
            auto id = object.get_string("id"sv);
            auto hosts_value = object.get_array("hosts"sv);
            if (!id.has_value() || !hosts_value.has_value() || hosts_value->size() > IdentityPolicy::maximum_selector_hosts - total_selector_hosts)
                return invalid_policy_document();
            total_selector_hosts += hosts_value->size();
            IdentityCustomPool pool;
            pool.id = *id;
            // Parse pool-local arrays without accepting unrelated top-level data.
            auto parse_pool_strings = [&](StringView key, Vector<String>& output) -> ErrorOr<void> {
                auto value = object.get_array(key);
                if (!value.has_value() || value->size() > IdentityPolicy::maximum_pool_profiles)
                    return invalid_policy_document();
                output.ensure_capacity(value->size());
                for (auto const& item : value->values()) {
                    if (!item.is_string() || item.as_string().bytes().size() > IdentityPolicy::maximum_host_pattern_bytes)
                        return invalid_policy_document();
                    output.append(item.as_string());
                }
                return {};
            };
            TRY(parse_pool_strings("hosts"sv, pool.host_patterns));
            TRY(parse_pool_strings("profileIds"sv, pool.profile_ids));
            configuration.custom_pools.append(move(pool));
        }
    }
    if (root.has("defaultProfileId"sv)) {
        auto default_id = root.get_string("defaultProfileId"sv);
        if (!default_id.has_value())
            return invalid_policy_document();
        configuration.default_profile_id = *default_id;
    }
    (void)TRY(IdentityPolicy::create(configuration));
    return configuration;
}

}
