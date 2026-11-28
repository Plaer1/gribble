/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/QuickSort.h>
#include <AK/StringBuilder.h>
#include <LibRegex/ECMAScriptRegex.h>
#include <LibURL/Parser.h>
#include <LibWebView/Identity/GoogleConfigurationImport.h>
#include <LibWebView/Identity/Policy.h>

namespace WebView {

static constexpr size_t maximum_label_bytes = 256;
static constexpr size_t maximum_group_bytes = 128;
static constexpr size_t maximum_badge_bytes = 128;
static constexpr size_t maximum_user_agent_bytes = 4096;
static constexpr size_t maximum_profile_id_bytes = 128;
static constexpr size_t maximum_google_selector_bytes = 16 * 1024;

static constexpr StringView known_google_user_agent_fields[] = {
    "title"sv,
    "ua_string"sv,
    "vendor"sv,
    "badge"sv,
    "append"sv,
    "append_to_default_ua"sv,
    "is_preset"sv,
    "group"sv,
    "is_managed"sv,
    "key"sv,
};

static constexpr StringView known_google_permanent_spoof_fields[] = {
    "domain"sv,
    "user_agent"sv,
    "group"sv,
    "is_managed"sv,
    "key"sv,
};

static bool contains_controls(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static bool valid_identifier(StringView value)
{
    if (value.is_empty() || value.bytes().size() > maximum_profile_id_bytes)
        return false;
    for (auto byte : value.bytes()) {
        if (!(byte >= 'a' && byte <= 'z') && !is_ascii_digit(byte) && byte != '-')
            return false;
    }
    return true;
}

static bool has_unknown_source_fields(GoogleIdentityUserAgent const& input)
{
    bool found_unknown_field = false;
    input.source_fields.for_each_member([&](String const& key, JsonValue const&) {
        if (!ReadonlySpan<StringView> { known_google_user_agent_fields }.contains_slow(key))
            found_unknown_field = true;
    });
    return found_unknown_field;
}

static bool has_unknown_source_fields(GooglePermanentSpoof const& input)
{
    bool found_unknown_field = false;
    input.source_fields.for_each_member([&](String const& key, JsonValue const&) {
        if (!ReadonlySpan<StringView> { known_google_permanent_spoof_fields }.contains_slow(key))
            found_unknown_field = true;
    });
    return found_unknown_field;
}

static ErrorOr<String> collision_safe_id(StringView base_id, HashTable<String>& used_ids)
{
    auto id = TRY(String::from_utf8(base_id));
    for (size_t collision = 2; used_ids.contains(id); ++collision) {
        id = TRY(String::formatted("{}-{}", base_id, collision));
        if (id.bytes().size() > maximum_profile_id_bytes)
            return Error::from_string_literal("Unable to generate a collision-free Google import profile ID");
    }
    if (!valid_identifier(id.bytes_as_string_view()))
        return Error::from_string_literal("Generated Google import profile ID is invalid");
    TRY(used_ids.try_set(id));
    return id;
}

static ErrorOr<String> user_agent_semantics_key(IdentityProfileMode mode, StringView user_agent, bool append_with_space)
{
    auto mode_name = mode == IdentityProfileMode::Append ? "append"sv : "replace"sv;
    auto separator_name = append_with_space ? "space"sv : "literal"sv;
    return String::formatted("{}:{}:{}", mode_name, separator_name, user_agent);
}

static bool has_same_user_agent_semantics(ReadonlySpan<IdentityProfile> existing_profiles, HashTable<String> const& imported_user_agents, IdentityProfileMode mode, String const& user_agent, bool append_with_space, String const& semantics_key)
{
    if (imported_user_agents.contains(semantics_key))
        return true;
    for (auto const& profile : existing_profiles) {
        if (profile.mode == mode && profile.user_agent.has_value()
            && !profile.user_agent->contains("${"sv)
            && !profile.navigator.has_value() && !profile.client_hints.has_value() && !profile.compatibility_mode.has_value()
            && profile.user_agent->bytes_as_string_view() == user_agent.bytes_as_string_view()
            && (mode != IdentityProfileMode::Append || profile.append_with_space == append_with_space))
            return true;
    }
    return false;
}

static Optional<String> find_same_user_agent_profile(ReadonlySpan<IdentityProfile> imported_profiles, ReadonlySpan<IdentityProfile> existing_profiles, IdentityProfileMode mode, StringView user_agent, bool append_with_space)
{
    auto matches = [&](IdentityProfile const& profile) {
        return profile.mode == mode && profile.user_agent.has_value()
            && !profile.user_agent->contains("${"sv)
            && !profile.navigator.has_value() && !profile.client_hints.has_value() && !profile.compatibility_mode.has_value()
            && profile.user_agent->bytes_as_string_view() == user_agent
            && (mode != IdentityProfileMode::Append || profile.append_with_space == append_with_space);
    };
    if (auto profile = imported_profiles.first_matching(matches); profile.has_value())
        return profile->id;
    if (auto profile = existing_profiles.first_matching(matches); profile.has_value())
        return profile->id;
    return {};
}

class DiagnosticBuilder {
public:
    ErrorOr<void> add(GoogleIdentityImportDiagnosticKind kind, StringView path, StringView message)
    {
        if (m_diagnostics.size() < GoogleConfigurationImport::maximum_diagnostics) {
            m_diagnostics.append({ kind, TRY(String::from_utf8(path)), TRY(String::from_utf8(message)), 0 });
        } else {
            ++m_omitted;
        }
        return {};
    }

    ErrorOr<Vector<GoogleIdentityImportDiagnostic>> finish()
    {
        if (m_omitted > 0) {
            if (m_diagnostics.size() == GoogleConfigurationImport::maximum_diagnostics) {
                m_diagnostics.take_last();
                ++m_omitted;
            }
            m_diagnostics.append({
                GoogleIdentityImportDiagnosticKind::DiagnosticsTruncated,
                ""_string,
                TRY(String::formatted("{} additional conversion diagnostic(s) omitted", m_omitted)),
                m_omitted,
            });
        }
        return move(m_diagnostics);
    }

private:
    Vector<GoogleIdentityImportDiagnostic> m_diagnostics;
    size_t m_omitted { 0 };
};

ErrorOr<GoogleIdentityImportPreview> GoogleConfigurationImport::preview(GoogleIdentityConfiguration const& source, ReadonlySpan<IdentityProfile> existing_profiles)
{
    if (existing_profiles.size() > maximum_preview_profiles)
        return Error::from_string_literal("Existing identity profile set exceeds its limit");

    HashTable<String> used_ids;
    for (auto const& profile : existing_profiles)
        TRY(used_ids.try_set(profile.id));
    HashTable<String> imported_user_agent_semantics;

    DiagnosticBuilder diagnostics;
    for (auto const& diagnostic : source.diagnostics())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::SourceDiagnostic, diagnostic.path, diagnostic.message));

    if (source.permanent_spoofs().has_value())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "PermanentSpoofs"sv, "Permanent spoof selectors remain unapplied; eligible nested personas are imported only as standalone profiles"sv));
    if (source.other_settings().has_value())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "OtherSettings"sv, "Google hotlist and extension settings are preserved in source but not converted"sv));
    if (source.edit_rights().has_value())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "EditRights"sv, "Managed edit rights are metadata only and are never imported as native authority"sv));

    GoogleIdentityImportPreview preview;
    auto remaining_capacity = maximum_preview_profiles - existing_profiles.size();
    auto append_profile = [&](GoogleIdentityUserAgent const& input, StringView path, StringView base_id, Optional<String> fallback_group, bool owner_is_managed, Optional<String>* resolved_profile_id) -> ErrorOr<void> {
        auto skip = [&](StringView reason) -> ErrorOr<void> {
            return diagnostics.add(GoogleIdentityImportDiagnosticKind::SkippedProfile, path, reason);
        };

        if (owner_is_managed) {
            TRY(skip("Containing permanent spoof is explicitly managed; nested persona is not imported"sv));
            return {};
        }
        if (has_unknown_source_fields(input)) {
            TRY(skip("Row contains unrecognized source fields; retained but not converted"sv));
            return {};
        }
        if (input.is_managed.value_or(false)) {
            TRY(skip("Row is explicitly marked managed; it is not converted"sv));
            return {};
        }
        if (input.managed_schema_append.value_or(false)) {
            TRY(skip("Row requests schema-level append; append behavior is not imported"sv));
            return {};
        }
        auto append_with_space = input.append_to_default_ua.value_or(false);
        if (!input.title.has_value() || input.title->is_empty() || input.title->bytes().size() > maximum_label_bytes || contains_controls(input.title->bytes_as_string_view())) {
            TRY(skip("Missing or invalid title for a native profile label"sv));
            return {};
        }
        if (!input.user_agent.has_value() || input.user_agent->is_empty() || input.user_agent->bytes().size() > maximum_user_agent_bytes || contains_controls(input.user_agent->bytes_as_string_view())) {
            TRY(skip("Missing or invalid user-agent value for a native profile"sv));
            return {};
        }
        if (*input.user_agent == "empty"sv || input.user_agent->contains("${"sv)) {
            TRY(skip("Native empty/template syntax would change this source User-Agent; row remains in the retained source"sv));
            return {};
        }
        Optional<String> group = input.group;
        if (!group.has_value())
            group = fallback_group;
        if (group.has_value() && (group->is_empty() || group->bytes().size() > maximum_group_bytes || contains_controls(group->bytes_as_string_view()))) {
            TRY(skip("Invalid group metadata exceeds native profile limits"sv));
            return {};
        }
        if (input.badge.has_value() && (input.badge->bytes().size() > maximum_badge_bytes || contains_controls(input.badge->bytes_as_string_view()))) {
            TRY(skip("Invalid badge metadata exceeds native profile limits"sv));
            return {};
        }
        auto mode = append_with_space ? IdentityProfileMode::Append : IdentityProfileMode::Replace;
        auto semantics_key = TRY(user_agent_semantics_key(mode, input.user_agent->bytes_as_string_view(), append_with_space));
        if (has_same_user_agent_semantics(existing_profiles, imported_user_agent_semantics, mode, *input.user_agent, append_with_space, semantics_key)) {
            if (resolved_profile_id)
                *resolved_profile_id = find_same_user_agent_profile(preview.profiles.span(), existing_profiles, mode, input.user_agent->bytes_as_string_view(), append_with_space);
            TRY(skip("An equivalent profile with the same mode, User-Agent value, and separator behavior is already represented; duplicate row remains in the retained source"sv));
            return {};
        }
        if (preview.profiles.size() >= remaining_capacity) {
            TRY(skip("Native profile capacity reached; row remains in the retained source"sv));
            return {};
        }

        auto id = TRY(collision_safe_id(base_id, used_ids));
        auto resolved_id = id;
        IdentityProfile profile {
            .id = move(id),
            .label = *input.title,
            .group = group.value_or("Imported"_string),
            .badge = input.badge,
            .mode = mode,
            .user_agent = input.user_agent,
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
            .append_with_space = append_with_space,
        };
        TRY(imported_user_agent_semantics.try_set(move(semantics_key)));
        preview.profiles.append(move(profile));
        if (resolved_profile_id)
            *resolved_profile_id = move(resolved_id);

        if (input.vendor.has_value())
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, path, "Google vendor is display metadata in the source extension and is not applied to navigator.vendor"sv));
        if (input.managed_schema_append.has_value())
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, path, "Schema-level append metadata is preserved in source but does not change this imported profile"sv));
        if (input.is_preset.has_value())
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, path, "Preset classification is preserved in source but is not represented by native profiles"sv));
        if (input.key.has_value())
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, path, "Source key is retained in source; native ID is derived deterministically from row position"sv));
        return {};
    };

    if (source.user_agents().has_value()) {
        auto const& user_agents = *source.user_agents();
        preview.profiles.ensure_capacity(user_agents.size() < remaining_capacity ? user_agents.size() : remaining_capacity);

        for (size_t index = 0; index < user_agents.size(); ++index) {
            auto const& input = user_agents[index];
            auto path = TRY(String::formatted("UserAgents[{}]", index));
            auto base_id = TRY(String::formatted("google-import-{}", index));
            TRY(append_profile(input, path, base_id, {}, false, nullptr));
        }
    }

    if (source.permanent_spoofs().has_value()) {
        preview.permanent_spoof_profile_ids.ensure_capacity(source.permanent_spoofs()->size());
        for (size_t index = 0; index < source.permanent_spoofs()->size(); ++index) {
            auto const& spoof = source.permanent_spoofs()->at(index);
            auto path = TRY(String::formatted("PermanentSpoofs[{}].user_agent", index));
            auto selector_path = TRY(String::formatted("PermanentSpoofs[{}].domain", index));
            Optional<String> resolved_profile_id;
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "Selector is retained but not imported or applied; any nested persona is previewed as a standalone profile only"sv));
            if (has_unknown_source_fields(spoof)) {
                TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::SkippedProfile, path, "Containing row has unrecognized source fields; nested persona is retained but not converted"sv));
                preview.permanent_spoof_profile_ids.append({});
                continue;
            }
            if (!spoof.user_agent.has_value()) {
                TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::SkippedProfile, path, "No nested user-agent profile is present"sv));
                preview.permanent_spoof_profile_ids.append({});
                continue;
            }
            auto base_id = TRY(String::formatted("google-permanent-spoof-{}", index));
            TRY(append_profile(*spoof.user_agent, path, base_id, spoof.group, spoof.is_managed.value_or(false), &resolved_profile_id));
            preview.permanent_spoof_profile_ids.append(move(resolved_profile_id));
            if (spoof.key.has_value())
                TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, path, "Permanent spoof key is retained in source; its selector is not imported"sv));
        }
    }

    preview.diagnostics = TRY(diagnostics.finish());
    auto encoded_profiles = TRY(serialize_identity_profiles(preview.profiles));
    if (encoded_profiles.bytes().size() > GoogleIdentityConfiguration::maximum_document_bytes)
        return Error::from_string_literal("Converted Google profile preview exceeds output size limit");
    return preview;
}

static bool starts_with_http_scheme(StringView value)
{
    return value.starts_with("http://"sv, CaseSensitivity::CaseInsensitive)
        || value.starts_with("https://"sv, CaseSensitivity::CaseInsensitive);
}

static Optional<String> canonical_exact_selector(StringView value)
{
    auto parsed = URL::Parser::basic_parse(value);
    if (!parsed.has_value() || (parsed->scheme() != "http"sv && parsed->scheme() != "https"sv)
        || !parsed->host().has_value() || parsed->host()->is_empty_host())
        return {};
    parsed->set_username(""sv);
    parsed->set_password(""sv);
    parsed->set_fragment({});
    return parsed->serialize(URL::ExcludeFragment::Yes);
}

enum class GoogleSelectorKind {
    Host,
    ExactURL,
    Regex,
};

struct ConvertedGoogleSelector {
    GoogleSelectorKind kind;
    String value;
    String host_pattern;
};

static Optional<ConvertedGoogleSelector> convert_google_selector(StringView value, StringView& reason)
{
    if (value.is_empty() || value.bytes().size() > maximum_google_selector_bytes || contains_controls(value)) {
        reason = "Selector is empty, contains controls, or exceeds the 16 KiB limit"sv;
        return {};
    }

    if (starts_with_http_scheme(value)) {
        auto canonical = canonical_exact_selector(value);
        if (!canonical.has_value()) {
            reason = "HTTP(S) exact URL selector is invalid"sv;
            return {};
        }
        return ConvertedGoogleSelector { GoogleSelectorKind::ExactURL, canonical.release_value(), "*"_string };
    }

    // Interpret only an unambiguous DNS/IP host as a hostname selector. In particular, regex syntax is
    // never treated as a hostname prefix; the native wildcard matcher enforces a dot boundary and includes apex.
    bool plain_host = true;
    for (auto byte : value.bytes()) {
        if (byte == '/' || byte == '?' || byte == '#' || byte == '@' || byte == ':' || byte == '[' || byte == ']'
            || byte == '*' || byte == '^' || byte == '$' || byte == '(' || byte == ')' || byte == '+' || byte == '?'
            || byte == '{' || byte == '}' || byte == '|' || byte == '\\') {
            plain_host = false;
            break;
        }
    }
    if (plain_host) {
        auto host = URL::Parser::parse_host(value);
        if (host.has_value() && !host->is_empty_host() && (host->is_domain() || host->has<IPv4Address>())) {
            auto canonical_host = host->serialize();
            String host_pattern = canonical_host;
            if (host->is_domain())
                host_pattern = MUST(String::formatted("*.{}", canonical_host));
            return ConvertedGoogleSelector { GoogleSelectorKind::Host, canonical_host, move(host_pattern) };
        }
    }

    if (value.bytes().size() > IdentityPolicy::maximum_regex_selector_bytes) {
        reason = "Regular expression selector exceeds the 512-byte native limit"sv;
        return {};
    }
    auto utf16_pattern = Utf16String::from_utf8(value);
    auto compiled = regex::ECMAScriptRegex::compile(utf16_pattern, { .ignore_case = true });
    if (compiled.is_error()) {
        reason = "Selector is not a valid bounded ECMAScript regular expression"sv;
        return {};
    }
    return ConvertedGoogleSelector { GoogleSelectorKind::Regex, MUST(String::from_utf8(value)), "*"_string };
}

ErrorOr<GoogleIdentitySelectorImportPreview> GoogleConfigurationImport::preview_with_selectors(GoogleIdentityConfiguration const& source, IdentityPolicyConfiguration const& current)
{
    auto persona_preview = TRY(preview(source, current.profiles));
    GoogleIdentitySelectorImportPreview result;
    DiagnosticBuilder selector_diagnostics;
    result.profiles = move(persona_preview.profiles);
    result.site_rules.ensure_capacity(source.permanent_spoofs().has_value() ? min(source.permanent_spoofs()->size(), maximum_preview_selectors) : 0);

    for (auto const& diagnostic : persona_preview.diagnostics) {
        if (diagnostic.kind == GoogleIdentityImportDiagnosticKind::UnsupportedSection
            && (diagnostic.path == "PermanentSpoofs"sv || diagnostic.path.bytes_as_string_view().starts_with("PermanentSpoofs["sv)))
            continue;
        if (diagnostic.kind == GoogleIdentityImportDiagnosticKind::UnsupportedSection && diagnostic.path == "OtherSettings"sv)
            continue;
        if (diagnostic.kind == GoogleIdentityImportDiagnosticKind::SourceDiagnostic && diagnostic.path == "PermanentSpoofs"sv
            && diagnostic.message.contains("selector(s) preserved verbatim"sv))
            continue;
        TRY(selector_diagnostics.add(diagnostic.kind, diagnostic.path, diagnostic.message));
    }

    if (source.other_settings().has_value()) {
        auto const& settings = *source.other_settings();
        result.google_site_rules_override_context = settings.spoof_override;
        if (settings.hotlist_enabled.has_value() || settings.spoof_per_tab.has_value() || settings.send_errors.has_value())
            TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "OtherSettings"sv, "Only spoof_override is mapped to native site-versus-context precedence; hotlist, per-tab mode, and error reporting remain unapplied"sv));
    }
    if (source.edit_rights().has_value())
        TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "EditRights"sv, "Managed edit rights remain metadata and never grant native policy authority"sv));

    HashTable<String> used_rule_ids;
    HashTable<u32> used_orders;
    u32 maximum_order = 0;
    bool has_existing_order = false;
    size_t regex_count = 0;
    for (auto const& rule : current.site_rules) {
        TRY(used_rule_ids.try_set(rule.id));
        TRY(used_orders.try_set(rule.order));
        if (!has_existing_order || rule.order > maximum_order) {
            maximum_order = rule.order;
            has_existing_order = true;
        }
        if (rule.match_kind == IdentitySiteRuleMatchKind::RegularExpression)
            ++regex_count;
    }

    size_t remaining_rule_capacity = current.site_rules.size() < IdentityPolicy::maximum_site_rules ? IdentityPolicy::maximum_site_rules - current.site_rules.size() : 0;
    size_t regex_limit = IdentityPolicy::maximum_regex_site_rules;
    u64 next_order = has_existing_order ? static_cast<u64>(maximum_order) + 1 : 0;
    if (source.permanent_spoofs().has_value()) {
        auto const& spoofs = *source.permanent_spoofs();
        for (size_t index = 0; index < spoofs.size(); ++index) {
            auto const& spoof = spoofs[index];
            auto path = TRY(String::formatted("PermanentSpoofs[{}]", index));
            auto profile_id = index < persona_preview.permanent_spoof_profile_ids.size() ? persona_preview.permanent_spoof_profile_ids[index] : Optional<String> {};
            auto selector_path = TRY(String::formatted("{}.domain", path));
            if (spoof.is_managed.value_or(false)) {
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::SkippedProfile, selector_path, "Permanent selector is explicitly marked managed and is never installed"sv));
                continue;
            }
            if (has_unknown_source_fields(spoof)) {
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "Permanent selector contains unrecognized metadata and remains unapplied"sv));
                continue;
            }
            if (!profile_id.has_value() || !spoof.domain_pattern.has_value()) {
                if (!profile_id.has_value())
                    TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::SkippedProfile, path, "No eligible nested persona is available for this permanent selector"sv));
                else
                    TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "Permanent selector has no domain value"sv));
                continue;
            }

            StringView reason;
            auto converted = convert_google_selector(spoof.domain_pattern->bytes_as_string_view(), reason);
            if (!converted.has_value()) {
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, reason));
                continue;
            }
            if (result.site_rules.size() >= maximum_preview_selectors || result.site_rules.size() >= remaining_rule_capacity) {
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "Native site-rule capacity reached; selector remains unapplied"sv));
                continue;
            }
            size_t new_regex_count = 0;
            for (auto const& added_rule : result.site_rules) {
                if (added_rule.match_kind == IdentitySiteRuleMatchKind::RegularExpression)
                    ++new_regex_count;
            }
            if (converted->kind == GoogleSelectorKind::Regex && regex_count + new_regex_count >= regex_limit) {
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "The policy already uses the maximum of 16 native regex selectors"sv));
                continue;
            }
            if (next_order > 0xffffffffULL) {
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "No later site-rule order is available; selector remains unapplied"sv));
                continue;
            }

            auto id = TRY(collision_safe_id(TRY(String::formatted("google-permanent-spoof-{}", index)), used_rule_ids));
            auto order = static_cast<u32>(next_order++);
            while (used_orders.contains(order)) {
                if (next_order > 0xffffffffULL) {
                    order = 0xffffffffU;
                    break;
                }
                order = static_cast<u32>(next_order++);
            }
            if (used_orders.contains(order)) {
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "No unused site-rule order is available; selector remains unapplied"sv));
                continue;
            }
            TRY(used_orders.try_set(order));

            IdentitySiteRule rule;
            rule.id = move(id);
            rule.order = order;
            rule.host_pattern = move(converted->host_pattern);
            rule.path_glob = "*"_string;
            rule.action = IdentityPolicyAction::Profile;
            rule.profile_id = move(profile_id);
            rule.ordering = IdentitySiteRuleOrdering::ImportedSourceOrder;
            switch (converted->kind) {
            case GoogleSelectorKind::Host:
                rule.match_kind = IdentitySiteRuleMatchKind::HostAndPath;
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, selector_path, "Hostname selectors match the apex and true subdomains at a dot boundary; native matching does not use prefix matching"sv));
                break;
            case GoogleSelectorKind::ExactURL:
                rule.match_kind = IdentitySiteRuleMatchKind::ExactURL;
                rule.selector = converted->value;
                {
                    auto message = TRY(String::formatted("Exact URL canonicalized to {}; credentials and fragment are ignored, path and query remain case-sensitive", converted->value));
                    TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, selector_path, message.bytes_as_string_view()));
                }
                break;
            case GoogleSelectorKind::Regex:
                rule.match_kind = IdentitySiteRuleMatchKind::RegularExpression;
                rule.selector = converted->value;
                TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, selector_path, "ECMAScript regex uses native ignore-case matching against the canonical HTTP(S) URL; at most 512 UTF-8 bytes and 16 regex selectors are supported"sv));
                break;
            }
            result.site_rules.append(move(rule));
        }
    }

    if (!result.site_rules.is_empty())
        TRY(selector_diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, "PermanentSpoofs"sv, "Imported selectors follow existing native-specificity rules and preserve Google first-match order within the imported group"sv));

    result.diagnostics = TRY(selector_diagnostics.finish());

    IdentityPolicyConfiguration candidate = current;
    for (auto const& profile : result.profiles)
        candidate.profiles.append(profile);
    for (auto const& rule : result.site_rules)
        candidate.site_rules.append(rule);
    if (result.google_site_rules_override_context.has_value())
        candidate.google_site_rules_override_context = *result.google_site_rules_override_context;
    auto validation = IdentityPolicy::create(move(candidate));
    if (validation.is_error())
        return Error::from_string_literal("The combined Google selector proposal is not a valid identity policy");

    return result;
}

static Optional<StringView> google_export_profile_omission_reason(IdentityProfile const& profile)
{
    if (!valid_identifier(profile.id))
        return "Profile ID is not representable by the Google format"sv;
    if (profile.mode != IdentityProfileMode::Replace)
        return "Only literal replacement profiles have a supported Google equivalent"sv;
    if (!profile.user_agent.has_value() || profile.user_agent->is_empty() || profile.user_agent->bytes().size() > maximum_user_agent_bytes || contains_controls(profile.user_agent->bytes_as_string_view()))
        return "The User-Agent is empty, contains controls, or exceeds the 4096-byte export limit"sv;
    if (profile.user_agent->contains("${"sv))
        return "Native User-Agent templates are not expanded by the Google importer"sv;
    if (profile.label.is_empty() || profile.label.bytes().size() > maximum_label_bytes || contains_controls(profile.label.bytes_as_string_view()))
        return "The profile label is invalid or exceeds the Google limit"sv;
    if (profile.group.bytes().size() > maximum_group_bytes || contains_controls(profile.group.bytes_as_string_view()))
        return "The profile group is invalid or exceeds the Google limit"sv;
    if (profile.badge.has_value() && (profile.badge->bytes().size() > maximum_badge_bytes || contains_controls(profile.badge->bytes_as_string_view())))
        return "The profile badge is invalid or exceeds the Google limit"sv;
    if (profile.navigator.has_value() || profile.compatibility_mode.has_value() || profile.client_hints.has_value())
        return "Google profiles cannot preserve native navigator overrides, compatibility mode, or Client Hints"sv;
    return {};
}

static JsonObject google_export_user_agent(IdentityProfile const& profile)
{
    JsonObject object;
    object.set("title"sv, profile.label);
    object.set("ua_string"sv, profile.user_agent.value());
    object.set("badge"sv, profile.badge.value_or("LB"_string));
    object.set("append_to_default_ua"sv, false);
    if (!profile.group.is_empty())
        object.set("group"sv, profile.group);
    return object;
}

ErrorOr<GoogleIdentityConfigurationExport> GoogleConfigurationImport::export_supported_configuration(IdentityPolicyConfiguration const& configuration)
{
    auto validation = IdentityPolicy::create(configuration);
    if (validation.is_error())
        return Error::from_string_literal("The current identity policy cannot be exported because it is invalid");

    constexpr size_t maximum_export_bytes = 4 * 1024 * 1024;
    size_t estimated_bytes = 128;
    auto account_serialized_member = [&](StringView serialized) {
        if (serialized.bytes().size() > maximum_export_bytes - min(estimated_bytes, maximum_export_bytes))
            return false;
        estimated_bytes += serialized.bytes().size() + 1;
        return estimated_bytes <= maximum_export_bytes;
    };

    GoogleIdentityConfigurationExport result;
    DiagnosticBuilder diagnostics;
    JsonArray user_agents;
    JsonArray permanent_spoofs;
    HashMap<String, IdentityProfile const*> profiles_by_id;
    TRY(profiles_by_id.try_ensure_capacity(configuration.profiles.size()));
    for (auto const& profile : configuration.profiles)
        TRY(profiles_by_id.try_set(profile.id, &profile));

    HashTable<String> seen_user_agents;
    for (size_t index = 0; index < configuration.profiles.size(); ++index) {
        auto const& profile = configuration.profiles[index];
        auto path = TRY(String::formatted("profiles[{}]", index));
        auto omission = google_export_profile_omission_reason(profile);
        if (omission.has_value()) {
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, path.bytes_as_string_view(), *omission));
            continue;
        }
        if (seen_user_agents.contains(*profile.user_agent)) {
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, path.bytes_as_string_view(), "Another exported row already has this literal User-Agent; Google import collapses duplicate values"sv));
            continue;
        }

        auto object = google_export_user_agent(profile);
        auto serialized = object.serialized();
        if (!account_serialized_member(serialized.bytes_as_string_view()))
            return Error::from_string_literal("Supported Google export exceeds the 4 MiB output limit");
        TRY(seen_user_agents.try_set(*profile.user_agent));
        TRY(user_agents.append(JsonValue(move(object))));
        ++result.profile_count;
    }

    Vector<IdentitySiteRule const*> imported_rules;
    TRY(imported_rules.try_ensure_capacity(configuration.site_rules.size()));
    for (auto const& rule : configuration.site_rules) {
        if (rule.ordering == IdentitySiteRuleOrdering::ImportedSourceOrder)
            imported_rules.append(&rule);
        else {
            auto path = TRY(String::formatted("siteRules.{}", rule.id));
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, path.bytes_as_string_view(), "Native-specificity rules are omitted because Google preserves array order rather than the browser's native specificity precedence"sv));
        }
    }
    AK::quick_sort(imported_rules, [](auto* left, auto* right) {
        if (left->order != right->order)
            return left->order < right->order;
        return left->id < right->id;
    });

    for (auto const* rule : imported_rules) {
        auto path = TRY(String::formatted("siteRules.{}", rule->id));
        auto skip = [&](StringView reason) -> ErrorOr<void> {
            return diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, path.bytes_as_string_view(), reason);
        };
        if (!rule->enabled) {
            TRY(skip("Disabled native rules are not emitted as active Google permanent selectors"sv));
            continue;
        }
        if (rule->action != IdentityPolicyAction::Profile || !rule->profile_id.has_value()) {
            TRY(skip("Only profile-targeting rules can be represented as Google permanent selectors"sv));
            continue;
        }
        auto profile_entry = profiles_by_id.get(*rule->profile_id);
        if (!profile_entry.has_value()) {
            TRY(skip("The referenced native profile is missing"sv));
            continue;
        }
        auto const& profile = **profile_entry;
        auto profile_omission = google_export_profile_omission_reason(profile);
        if (profile_omission.has_value()) {
            auto message = TRY(String::formatted("The referenced profile is not exportable: {}", *profile_omission));
            TRY(skip(message.bytes_as_string_view()));
            continue;
        }

        String selector;
        switch (rule->match_kind) {
        case IdentitySiteRuleMatchKind::HostAndPath: {
            if (rule->scheme.has_value() || rule->port.has_value() || rule->path_glob != "*"sv) {
                TRY(skip("Google permanent selectors cannot preserve this rule's scheme, port, or path-glob constraints"sv));
                continue;
            }
            auto host_pattern = rule->host_pattern.bytes_as_string_view();
            if (!host_pattern.starts_with("*."sv)) {
                TRY(skip("Exact-host and all-host native rules have no lossless Google hostname selector"sv));
                continue;
            }
            selector = MUST(String::from_utf8(host_pattern.substring_view(2)));
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::IgnoredMetadata, path.bytes_as_string_view(), "The native wildcard matches its apex and dot-boundary subdomains and is exported as the apex domain; verify the target extension's domain matching behavior"sv));
            break;
        }
        case IdentitySiteRuleMatchKind::ExactURL:
        case IdentitySiteRuleMatchKind::RegularExpression:
            if (!rule->selector.has_value()) {
                TRY(skip("Typed selector value is missing"sv));
                continue;
            }
            selector = *rule->selector;
            break;
        }

        auto user_agent = google_export_user_agent(profile);
        JsonObject spoof;
        spoof.set("domain"sv, selector);
        spoof.set("user_agent"sv, move(user_agent));
        if (!profile.group.is_empty())
            spoof.set("group"sv, profile.group);
        auto serialized = spoof.serialized();
        if (!account_serialized_member(serialized.bytes_as_string_view()))
            return Error::from_string_literal("Supported Google export exceeds the 4 MiB output limit");
        TRY(permanent_spoofs.append(JsonValue(move(spoof))));
        ++result.selector_count;
    }

    if (configuration.default_profile_id.has_value())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "defaultProfileId"sv, "Google import has no equivalent for the native default-profile selection"sv));
    if (!configuration.window_overrides.is_empty() || !configuration.tab_overrides.is_empty())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "contextOverrides"sv, "Window and tab overrides are not portable Google configuration fields"sv));
    if (configuration.selector_mode != IdentitySelectorMode::Structured || !configuration.blacklist_hosts.is_empty()
        || !configuration.whitelist_hosts.is_empty() || !configuration.custom_pools.is_empty() || !configuration.custom_fallback_profile_ids.is_empty())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "selectorConfiguration"sv, "Native selector modes, host pools, and fallback choices are not exported"sv));
    if (!configuration.protected_url_keywords.is_empty())
        TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, "protectedUrlKeywords"sv, "Protected-URL safety rules are browser-specific and are not exported"sv));
    JsonObject other_settings;
    other_settings.set("spoof_override"sv, configuration.google_site_rules_override_context);
    JsonObject root;
    root.set("UserAgents"sv, move(user_agents));
    root.set("PermanentSpoofs"sv, move(permanent_spoofs));
    root.set("OtherSettings"sv, move(other_settings));
    result.json = root.serialized();
    if (result.json.bytes().size() > maximum_export_bytes)
        return Error::from_string_literal("Supported Google export exceeds the 4 MiB output limit");
    result.diagnostics = TRY(diagnostics.finish());
    return result;
}

}
