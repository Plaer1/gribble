/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/HashTable.h>
#include <AK/StringBuilder.h>
#include <LibWebView/Identity/GoogleConfigurationImport.h>
#include <LibWebView/Identity/Policy.h>

namespace WebView {

static constexpr size_t maximum_label_bytes = 256;
static constexpr size_t maximum_group_bytes = 128;
static constexpr size_t maximum_badge_bytes = 128;
static constexpr size_t maximum_user_agent_bytes = 4096;
static constexpr size_t maximum_profile_id_bytes = 128;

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
    auto append_profile = [&](GoogleIdentityUserAgent const& input, StringView path, StringView base_id, Optional<String> fallback_group, bool owner_is_managed) -> ErrorOr<void> {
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
            TRY(skip("An equivalent profile with the same mode, User-Agent value, and separator behavior is already represented; duplicate row remains in the retained source"sv));
            return {};
        }
        if (preview.profiles.size() >= remaining_capacity) {
            TRY(skip("Native profile capacity reached; row remains in the retained source"sv));
            return {};
        }

        auto id = TRY(collision_safe_id(base_id, used_ids));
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
            TRY(append_profile(input, path, base_id, {}, false));
        }
    }

    if (source.permanent_spoofs().has_value()) {
        for (size_t index = 0; index < source.permanent_spoofs()->size(); ++index) {
            auto const& spoof = source.permanent_spoofs()->at(index);
            auto path = TRY(String::formatted("PermanentSpoofs[{}].user_agent", index));
            auto selector_path = TRY(String::formatted("PermanentSpoofs[{}].domain", index));
            TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::UnsupportedSection, selector_path, "Selector is retained but not imported or applied; any nested persona is previewed as a standalone profile only"sv));
            if (has_unknown_source_fields(spoof)) {
                TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::SkippedProfile, path, "Containing row has unrecognized source fields; nested persona is retained but not converted"sv));
                continue;
            }
            if (!spoof.user_agent.has_value()) {
                TRY(diagnostics.add(GoogleIdentityImportDiagnosticKind::SkippedProfile, path, "No nested user-agent profile is present"sv));
                continue;
            }
            auto base_id = TRY(String::formatted("google-permanent-spoof-{}", index));
            TRY(append_profile(*spoof.user_agent, path, base_id, spoof.group, spoof.is_managed.value_or(false)));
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

}
