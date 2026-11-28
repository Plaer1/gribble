/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/ByteBuffer.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <AK/NeverDestroyed.h>
#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <LibCore/File.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebView/Application.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>
#include <LibWebView/Profile.h>
#include <LibWebView/ViewImplementation.h>

namespace WebView::Identity {

static IdentityProfile persona(StringView id, StringView label, StringView group, StringView user_agent)
{
    return {
        .id = MUST(String::from_utf8(id)),
        .label = MUST(String::from_utf8(label)),
        .group = MUST(String::from_utf8(group)),
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = MUST(String::from_utf8(user_agent)),
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {},
    };
}

Vector<IdentityProfile> built_in_identity_profiles()
{
    auto profiles = seed_identity_profiles();

    // Windows personas, which the original presets do not cover. Their navigator values and client hints are derived
    // from the User-Agent string as the browser they name would report them.
    profiles.append(persona("chrome-windows-desktop"sv, "Chrome Windows Desktop"sv, "Chrome"sv,
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Safari/537.36"sv));
    profiles.append(persona("edge-windows-desktop"sv, "Edge Windows Desktop"sv, "Edge"sv,
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Safari/537.36 Edg/153.0.0.0"sv));
    profiles.append(persona("firefox-windows-desktop"sv, "Firefox Windows Desktop"sv, "Firefox"sv,
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:156.0) Gecko/20100101 Firefox/156.0"sv));
    profiles.append(persona("safari-ipad-tablet"sv, "Safari iPadOS Tablet"sv, "Safari"sv,
        "Mozilla/5.0 (iPad; CPU OS 27_2 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.2 Mobile/15E148 Safari/604.1"sv));

    // A Chrome Android persona that states its high-entropy client hints, as a phone model would report them.
    auto pixel = persona("chrome-android-pixel"sv, "Chrome Android Pixel 9"sv, "Chrome"sv,
        "Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36"sv);
    IdentityClientHints pixel_hints;
    pixel_hints.brands = Vector<IdentityProfileBrand> { { "Not)A;Brand"_string, "24"_string }, { "Chromium"_string, "153"_string }, { "Google Chrome"_string, "153"_string } };
    pixel_hints.full_version_list = Vector<IdentityProfileBrand> { { "Not)A;Brand"_string, "24.0.0.0"_string }, { "Chromium"_string, "153.0.7390.54"_string }, { "Google Chrome"_string, "153.0.7390.54"_string } };
    pixel_hints.mobile = true;
    pixel_hints.platform = "Android"_string;
    pixel_hints.platform_version = "16.0.0"_string;
    pixel_hints.architecture = ""_string;
    pixel_hints.bitness = ""_string;
    pixel_hints.model = "Pixel 9"_string;
    pixel_hints.wow64 = false;
    pixel.client_hints = move(pixel_hints);
    pixel.navigator = IdentityNavigatorProperties { .app_version = {}, .platform = "Linux armv81"_string, .vendor = {}, .product = {}, .oscpu = {}, .product_sub = {}, .build_id = {}, .user_agent = {}, .deleted_properties = {} };
    profiles.append(move(pixel));

    return profiles;
}

IdentityPolicyConfiguration initial_identity_policy_configuration()
{
    IdentityPolicyConfiguration configuration;
    configuration.profiles = built_in_identity_profiles();
    configuration.protected_url_keywords = default_protected_url_keywords();
    configuration.revision = 1;
    return configuration;
}

StringView identity_provenance_name(IdentityProvenance provenance)
{
    switch (provenance) {
    case IdentityProvenance::SiteExclusion:
        return "siteExclusion"sv;
    case IdentityProvenance::TabOverride:
        return "tabOverride"sv;
    case IdentityProvenance::WindowOverride:
        return "windowOverride"sv;
    case IdentityProvenance::SiteRule:
        return "siteRule"sv;
    case IdentityProvenance::ManagedPolicy:
        return "managedPolicy"sv;
    case IdentityProvenance::ProfileDefault:
        return "profileDefault"sv;
    case IdentityProvenance::NativeFallback:
        return "native"sv;
    case IdentityProvenance::EvaluationLimit:
        return "evaluationLimit"sv;
    case IdentityProvenance::ProtectedUrl:
        return "protectedUrl"sv;
    case IdentityProvenance::SelectorMode:
        return "selectorMode"sv;
    }
    VERIFY_NOT_REACHED();
}

struct ManagedIdentityPolicyDocument {
    IdentityPolicyConfiguration configuration;
    bool enforce_default { false };
    String source;
};

static constexpr size_t maximum_managed_identity_policy_bytes = IdentityPolicyConfigurationCodec::maximum_document_bytes + 64 * 1024;

static ErrorOr<void> validate_managed_identity_configuration(IdentityPolicyConfiguration& configuration, bool enforce_default)
{
    if (configuration.selector_mode != IdentitySelectorMode::Structured
        || !configuration.window_overrides.is_empty()
        || !configuration.tab_overrides.is_empty()
        || !configuration.blacklist_hosts.is_empty()
        || !configuration.whitelist_hosts.is_empty()
        || !configuration.custom_pools.is_empty()
        || !configuration.custom_fallback_profile_ids.is_empty()
        || configuration.google_site_rules_override_context)
        return Error::from_string_literal("Managed identity policy supports only structured URL rules and an optional enforced default");
    if (enforce_default && !configuration.default_profile_id.has_value())
        return Error::from_string_literal("An enforced managed default requires a default profile");

    // The managed layer cannot disable the browser's existing protected URL literals.
    for (auto const& keyword : default_protected_url_keywords()) {
        if (!configuration.protected_url_keywords.contains_slow(keyword))
            TRY(configuration.protected_url_keywords.try_append(keyword));
    }
    (void)TRY(IdentityPolicy::create(configuration));
    return {};
}

static ErrorOr<ManagedIdentityPolicyDocument> load_managed_identity_policy(StringView path)
{
    if (path.is_empty() || path.bytes().size() > 4096)
        return Error::from_string_literal("Managed identity policy path is empty or exceeds 4096 bytes");
    auto file_result = Core::File::open(path, Core::File::OpenMode::Read | Core::File::OpenMode::Nonblocking);
    if (file_result.is_error()) {
        warnln("Managed identity policy file '{}' could not be opened: {}", path, file_result.error());
        return file_result.release_error();
    }
    auto file = file_result.release_value();
    auto stat = TRY(file->stat());
    if (!S_ISREG(stat.st_mode))
        return Error::from_string_literal("Managed identity policy must be a regular file");
    if (stat.st_size < 0 || static_cast<u64>(stat.st_size) > maximum_managed_identity_policy_bytes)
        return Error::from_string_literal("Managed identity policy exceeds its bounded file size");

    auto buffer = TRY(ByteBuffer::create_uninitialized(maximum_managed_identity_policy_bytes + 1));
    size_t offset = 0;
    while (offset < buffer.size()) {
        auto chunk = TRY(file->read_some(buffer.bytes().slice(offset)));
        if (chunk.is_empty())
            break;
        offset += chunk.size();
    }
    if (offset > maximum_managed_identity_policy_bytes)
        return Error::from_string_literal("Managed identity policy exceeds its bounded file size");

    auto parsed_result = JsonValue::from_string(StringView { ReadonlyBytes { buffer.data(), offset } });
    if (parsed_result.is_error())
        return Error::from_string_literal("Managed identity policy is not valid JSON");
    auto parsed = parsed_result.release_value();
    if (!parsed.is_object())
        return Error::from_string_literal("Managed identity policy envelope must be an object");
    auto const& envelope = parsed.as_object();
    auto version = envelope.get_integer<u32>("version"sv);
    auto enforce_default = envelope.get_bool("enforceDefault"sv);
    auto configuration_value = envelope.get("configuration"sv);
    if (version != 1u || !enforce_default.has_value() || !configuration_value.has_value() || !configuration_value->is_object())
        return Error::from_string_literal("Managed identity policy envelope has invalid version or fields");
    bool has_unknown_field = false;
    envelope.for_each_member([&](String const& key, JsonValue const&) {
        if (key != "version"sv && key != "enforceDefault"sv && key != "configuration"sv)
            has_unknown_field = true;
    });
    if (has_unknown_field)
        return Error::from_string_literal("Managed identity policy envelope contains an unknown field");

    auto configuration_json = configuration_value->serialized();
    auto configuration = TRY(IdentityPolicyConfigurationCodec::decode(configuration_json.bytes_as_string_view()));
    TRY(validate_managed_identity_configuration(configuration, *enforce_default));
    return ManagedIdentityPolicyDocument { move(configuration), *enforce_default, TRY(String::from_utf8(path)) };
}

static ErrorOr<void> validate_identity_remote_source_settings(IdentityRemoteSourceSettings const& settings)
{
    if (settings.endpoint.bytes().size() > 4096 || (settings.automatic_refresh && settings.endpoint.is_empty()))
        return Error::from_string_literal("Automatic refresh requires an endpoint no longer than 4096 bytes");
    if (settings.endpoint.is_empty())
        return {};
    auto parsed = URL::Parser::basic_parse(settings.endpoint.bytes_as_string_view());
    if (!parsed.has_value())
        return Error::from_string_literal("Remote source URL is invalid");
    auto const& url = *parsed;
    if ((url.scheme() != "http"sv && url.scheme() != "https"sv) || !url.username().is_empty() || !url.password().is_empty() || url.fragment().has_value())
        return Error::from_string_literal("Use an HTTP(S) source without credentials or a fragment");
    return {};
}

ErrorOr<NonnullOwnPtr<IdentityService>> IdentityService::create_profile_backed(Optional<StringView> managed_policy_path)
{
    Optional<ManagedIdentityPolicyDocument> managed_policy;
    if (managed_policy_path.has_value())
        managed_policy = TRY(load_managed_identity_policy(*managed_policy_path));

    auto path = LexicalPath::join(Application::profile().paths().config, "Identity.json"sv).string();
    auto source_path = LexicalPath::join(Application::profile().paths().config, "IdentityRemoteSource.json"sv).string();
    auto remote_source = read_identity_remote_source_settings(source_path);
    auto store = IdentityPolicyStore::create_profile_file(path, initial_identity_policy_configuration());
    if (store.is_error()) {
        // Keep the historical user-policy fallback only when no administrator policy was explicitly requested.
        if (managed_policy.has_value())
            return store.release_error();
        warnln("Unable to load the identity policy at {}: {}; using the built-in policy for this session", path, store.error());
        auto service = TRY(create_with_store(TRY(IdentityPolicyStore::create_private_memory(initial_identity_policy_configuration()))));
        service->m_remote_source_path = TRY(String::from_byte_string(source_path));
        if (remote_source.is_error())
            service->m_remote_source_load_error = "Remote source settings could not be loaded; automatic refresh is disabled"_string;
        else {
            auto source_settings = remote_source.release_value();
            if (validate_identity_remote_source_settings(source_settings).is_error())
                service->m_remote_source_load_error = "Saved remote source settings are invalid; automatic refresh is disabled"_string;
            else
                service->m_remote_source_settings = move(source_settings);
        }
        return service;
    }

    auto service = !managed_policy.has_value()
        ? TRY(create_with_store(store.release_value()))
        : TRY(create_with_store(store.release_value(), Optional<IdentityPolicyConfiguration> { move(managed_policy->configuration) }, managed_policy->enforce_default, move(managed_policy->source)));
    service->m_remote_source_path = TRY(String::from_byte_string(source_path));
    if (remote_source.is_error())
        service->m_remote_source_load_error = "Remote source settings could not be loaded; automatic refresh is disabled"_string;
    else {
        auto source_settings = remote_source.release_value();
        if (validate_identity_remote_source_settings(source_settings).is_error())
            service->m_remote_source_load_error = "Saved remote source settings are invalid; automatic refresh is disabled"_string;
        else
            service->m_remote_source_settings = move(source_settings);
    }
    return service;
}

ErrorOr<NonnullOwnPtr<IdentityService>> IdentityService::create_private_copy(IdentityService const& normal_service)
{
    auto configuration = normal_service.configuration();
    configuration.window_overrides.clear();
    configuration.tab_overrides.clear();
    auto store = TRY(IdentityPolicyStore::create_private_memory(move(configuration)));
    return create_with_store(move(store), normal_service.m_managed_configuration, normal_service.m_enforce_managed_default, normal_service.m_managed_policy_source);
}

ErrorOr<NonnullOwnPtr<IdentityService>> IdentityService::create_with_store(IdentityPolicyStore store, Optional<IdentityPolicyConfiguration> managed_configuration, bool enforce_managed_default, String managed_policy_source)
{
    if (managed_configuration.has_value())
        TRY(validate_managed_identity_configuration(*managed_configuration, enforce_managed_default));
    else if (enforce_managed_default || !managed_policy_source.is_empty())
        return Error::from_string_literal("Managed identity metadata was supplied without a managed configuration");

    auto service = adopt_own(*new IdentityService(move(store)));
    service->m_managed_configuration = move(managed_configuration);
    service->m_enforce_managed_default = enforce_managed_default;
    service->m_managed_policy_source = move(managed_policy_source);
    if (service->m_managed_configuration.has_value())
        service->m_managed_policy = TRY(IdentityPolicy::create(*service->m_managed_configuration));
    TRY(service->rebuild_policy());
    return service;
}

ErrorOr<IdentityRemotePolicyPreview> IdentityService::preview_remote_policy(IdentityRemotePolicyFormat format, StringView body, IdentityPolicyConfiguration const& current)
{
    IdentityRemotePolicyPreview preview;
    if (body.bytes().size() > IdentityPolicyConfigurationCodec::maximum_document_bytes)
        return Error::from_string_literal("Remote identity policy exceeds its 8 MiB limit");
    if (format == IdentityRemotePolicyFormat::RayPreferences) {
        auto ray = TRY(RayConfigurationImport::preview_backup(body, current));
        preview.proposed_configuration = move(ray.proposed_configuration);
        preview.diagnostics = move(ray.diagnostics);
        preview.appended_profile_count = ray.appended_profile_count;
        preview.has_changes = ray.has_changes;
        return preview;
    }
    preview.proposed_configuration = TRY(IdentityPolicyConfigurationCodec::decode(body));
    if (!preview.proposed_configuration.window_overrides.is_empty() || !preview.proposed_configuration.tab_overrides.is_empty())
        return Error::from_string_literal("Remote policies cannot set live window or tab overrides");
    preview.proposed_configuration.revision = current.revision;
    auto current_json = TRY(IdentityPolicyConfigurationCodec::encode(current));
    auto proposed_json = TRY(IdentityPolicyConfigurationCodec::encode(preview.proposed_configuration));
    preview.has_changes = current_json != proposed_json;
    return preview;
}

ErrorOr<void> IdentityService::replace_remote_source_settings(IdentityRemoteSourceSettings settings, u64 expected_generation)
{
    if (expected_generation != m_remote_source_settings.generation)
        return Error::from_string_literal("Remote source settings changed; reload before saving");
    if (expected_generation >= IdentityRemoteSourceSettings::maximum_generation)
        return Error::from_string_literal("Remote source settings generation is exhausted");
    TRY(validate_identity_remote_source_settings(settings));
    if (!m_remote_source_load_error.has_value()
        && settings.endpoint == m_remote_source_settings.endpoint
        && settings.format == m_remote_source_settings.format
        && settings.automatic_refresh == m_remote_source_settings.automatic_refresh)
        return {};
    settings.generation = expected_generation + 1;
    if (m_remote_source_path.has_value())
        TRY(write_identity_remote_source_settings(m_remote_source_path->bytes_as_string_view(), settings));
    m_remote_source_settings = move(settings);
    m_remote_source_load_error.clear();
    m_automatic_remote_status.clear();
    m_automatic_remote_diagnostics.clear();
    return {};
}

IdentityService::IdentityService(IdentityPolicyStore store)
    : m_store(move(store))
    , m_pool_selection_seed(get_random<u64>())
    , m_policy_revision(max<u64>(1, m_store.configuration().revision))
{
    if (m_pool_selection_seed == 0)
        m_pool_selection_seed = 0x9e3779b97f4a7c15ULL;
}

size_t IdentityService::next_pool_choice_index(size_t exclusive_bound)
{
    VERIFY(exclusive_bound > 0);
    // SplitMix64 seeded once per browsing session. Choices then stay stable in
    // the service cache until an explicit rotation or a pool member is removed.
    auto value = (m_pool_selection_seed += 0x9e3779b97f4a7c15ULL);
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    value ^= value >> 31;
    return static_cast<size_t>(value % exclusive_bound);
}

ErrorOr<void> IdentityService::rebuild_policy()
{
    auto configuration = m_store.configuration();
    configuration.revision = m_policy_revision;
    Vector<IdentityPoolChoice> pool_choices;
    TRY(refresh_pool_choices(pool_choices));

    // Session overrides of tabs whose profile no longer exists are dropped rather than invalidating the policy.
    for (size_t index = 0; index < m_tab_overrides.size();) {
        auto const& override = m_tab_overrides[index].value;
        if (override.profile_id.has_value()
            && !configuration.profiles.first_matching([&](auto const& profile) { return profile.id == *override.profile_id; }).has_value()) {
            m_tab_overrides.remove(index);
            continue;
        }
        ++index;
    }
    configuration.tab_overrides.clear_with_capacity();
    for (auto const& entry : m_tab_overrides) {
        auto override = entry.value;
        override.context_id = entry.context_id;
        configuration.tab_overrides.append(move(override));
    }

    m_policy = TRY(IdentityPolicy::create(move(configuration), move(pool_choices)));
    if (on_policy_change)
        on_policy_change();
    return {};
}

ErrorOr<void> IdentityService::refresh_pool_choices(Vector<IdentityPoolChoice>& output)
{
    auto const& configuration = m_store.configuration();
    Vector<CachedPoolChoice> refreshed;
    TRY(refreshed.try_ensure_capacity(configuration.custom_pools.size() + (configuration.custom_fallback_profile_ids.is_empty() ? 0 : 1)));
    TRY(output.try_ensure_capacity(configuration.custom_pools.size() + 1));

    auto add_choice = [&](StringView pool_id, Vector<String> const& profile_ids) -> ErrorOr<void> {
        if (profile_ids.is_empty())
            return {};
        Optional<String> selected;
        for (auto const& old : m_pool_choices) {
            if (old.pool_id != pool_id)
                continue;
            if (profile_ids.contains_slow(old.selected_profile_id))
                selected = old.selected_profile_id;
            break;
        }
        if (!selected.has_value())
            selected = profile_ids[next_pool_choice_index(profile_ids.size())];
        CachedPoolChoice cached;
        cached.pool_id = MUST(String::from_utf8(pool_id));
        cached.profile_ids = profile_ids;
        cached.selected_profile_id = selected.release_value();
        TRY(refreshed.try_append(cached));
        output.append({ cached.pool_id, cached.selected_profile_id });
        return {};
    };

    for (auto const& pool : configuration.custom_pools)
        TRY(add_choice(pool.id, pool.profile_ids));
    TRY(add_choice(""sv, configuration.custom_fallback_profile_ids));
    m_pool_choices = move(refreshed);
    return {};
}

ErrorOr<void> IdentityService::rotate_custom_pool_choices()
{
    auto has_rotatable_pool = m_pool_choices.first_matching([](auto const& pool) { return pool.profile_ids.size() > 1; }).has_value();
    if (!has_rotatable_pool)
        return {};
    if (m_policy_revision == NumericLimits<u64>::max())
        return Error::from_string_literal("Identity policy revision space exhausted");

    bool changed = false;
    for (auto& pool : m_pool_choices) {
        if (pool.profile_ids.size() <= 1)
            continue;
        Optional<size_t> current_index;
        for (size_t index = 0; index < pool.profile_ids.size(); ++index) {
            if (pool.profile_ids[index] == pool.selected_profile_id) {
                current_index = index;
                break;
            }
        }
        if (!current_index.has_value())
            return Error::from_string_literal("Identity pool selection is no longer valid");
        auto offset = next_pool_choice_index(pool.profile_ids.size() - 1) + 1;
        auto next_index = (*current_index + offset) % pool.profile_ids.size();
        pool.selected_profile_id = pool.profile_ids[next_index];
        changed = true;
    }
    VERIFY(changed);
    ++m_policy_revision;
    TRY(rebuild_policy());
    return {};
}

Vector<IdentityPoolChoice> IdentityService::custom_pool_choices() const
{
    Vector<IdentityPoolChoice> choices;
    choices.ensure_capacity(m_pool_choices.size());
    for (auto const& pool : m_pool_choices)
        choices.append({ pool.pool_id, pool.selected_profile_id });
    return choices;
}

ErrorOr<void> IdentityService::clear_all_tab_overrides()
{
    if (m_tab_overrides.is_empty())
        return {};
    if (m_policy_revision == NumericLimits<u64>::max())
        return Error::from_string_literal("Identity policy revision space exhausted");
    m_tab_overrides.clear();
    ++m_policy_revision;
    return rebuild_policy();
}

ErrorOr<void> IdentityService::replace_configuration(IdentityPolicyConfiguration candidate, u64 expected_revision)
{
    if (expected_revision != m_policy_revision)
        return Error::from_string_literal("The identity policy changed in another editor; reload it before saving");

    // Tab overrides belong to this session; the persistent policy never carries them.
    candidate.tab_overrides.clear();
    candidate.revision = max(m_store.configuration().revision, m_policy_revision) + 1;
    TRY(IdentityPolicy::create(candidate));
    TRY(m_store.replace(move(candidate)));
    m_policy_revision = m_store.configuration().revision;
    m_pool_choices.clear();
    return rebuild_policy();
}

Optional<IdentityOverride> IdentityService::tab_override(u64 view_id) const
{
    auto key = tab_override_key_for_view(view_id);
    if (!key.has_value())
        return {};
    auto index = tab_override_index(*key);
    if (!index.has_value())
        return {};
    return m_tab_overrides[*index].value;
}

Optional<size_t> IdentityService::tab_override_index(TabOverrideKey const& key) const
{
    for (size_t index = 0; index < m_tab_overrides.size(); ++index) {
        if (m_tab_overrides[index].key == key)
            return index;
    }
    return {};
}

Optional<IdentityService::TabOverrideKey> IdentityService::tab_override_key_for_view(u64 view_id) const
{
    if (view_id == 0 || view_id > static_cast<u64>(NumericLimits<i64>::max()))
        return {};

    auto view = ViewImplementation::find_view_by_id(view_id);
    if (view.has_value()) {
        auto& session = view->session();
        if (session.identity_service_if_initialized() != this)
            return {};

        if (auto identity = view->logical_tab_identity(); identity.has_value() && identity->is_valid()) {
            TabOverrideKey logical_key { TabOverrideKey::Kind::LogicalTab, static_cast<u64>(identity->tab_id), identity->incarnation };
            TabOverrideKey view_key { TabOverrideKey::Kind::UntrackedView, view_id, {} };
            auto logical_index = tab_override_index(logical_key);
            auto view_index = tab_override_index(view_key);
            if (view_index.has_value()) {
                if (logical_index.has_value()) {
                    // A logical choice already exists; discard a stale alias instead of allowing it to
                    // reappear if this logical record is later closed.
                    m_tab_overrides.remove(*view_index);
                } else {
                    // A caller may set an override before the view is attached to its logical tab.
                    // Promote that entry in place so its resolver context remains stable.
                    m_tab_overrides[*view_index].key = logical_key;
                }
            }
            return logical_key;
        }
    }

    return TabOverrideKey { TabOverrideKey::Kind::UntrackedView, view_id, {} };
}

ErrorOr<void> IdentityService::set_tab_override(u64 view_id, Optional<IdentityOverride> override)
{
    if (view_id == 0 || view_id > static_cast<u64>(NumericLimits<i64>::max()))
        return Error::from_string_literal("Invalid tab for an identity override");

    // Validate before changing the session override map. rebuild_policy() intentionally drops overrides whose profile
    // disappeared after a whole-policy edit, but callers setting a new override must not receive success for a value
    // that is immediately discarded by that cleanup.
    if (override.has_value()) {
        switch (override->action) {
        case IdentityPolicyAction::Native:
            if (override->profile_id.has_value())
                return Error::from_string_literal("Native tab identity override cannot name a profile");
            break;
        case IdentityPolicyAction::Profile:
            if (!override->profile_id.has_value()
                || !m_store.configuration().profiles.first_matching([&](auto const& profile) { return profile.id == *override->profile_id; }).has_value())
                return Error::from_string_literal("Tab identity override references an unavailable profile");
            break;
        case IdentityPolicyAction::Exclude:
        default:
            return Error::from_string_literal("Unsupported tab identity override action");
        }
    }

    auto key = tab_override_key_for_view(view_id);
    if (!key.has_value())
        return Error::from_string_literal("Tab does not belong to this browsing session");
    auto index = tab_override_index(*key);
    Optional<TabOverrideEntry> previous;
    if (index.has_value())
        previous = m_tab_overrides[*index];

    if (override.has_value()) {
        i64 context_id;
        if (index.has_value()) {
            context_id = m_tab_overrides[*index].context_id;
        } else {
            if (m_next_tab_override_context_id <= 0)
                return Error::from_string_literal("Tab identity override context space exhausted");
            context_id = m_next_tab_override_context_id;
            if (m_next_tab_override_context_id == NumericLimits<i64>::max())
                m_next_tab_override_context_id = 0;
            else
                ++m_next_tab_override_context_id;
            m_tab_overrides.append({ *key, context_id, {} });
            index = m_tab_overrides.size() - 1;
        }
        override->context_id = context_id;
        m_tab_overrides[*index].value = *override;
    } else if (index.has_value()) {
        m_tab_overrides.remove(*index);
    }

    ++m_policy_revision;
    if (auto result = rebuild_policy(); result.is_error()) {
        if (previous.has_value()) {
            auto restored_index = tab_override_index(*key);
            if (restored_index.has_value())
                m_tab_overrides[*restored_index] = *previous;
            else
                m_tab_overrides.append(*previous);
        } else if (auto inserted_index = tab_override_index(*key); inserted_index.has_value()) {
            m_tab_overrides.remove(*inserted_index);
        }
        MUST(rebuild_policy());
        return result.release_error();
    }
    return {};
}

void IdentityService::forget_tab(u64 view_id)
{
    auto key = tab_override_key_for_view(view_id);
    if (!key.has_value() || key->kind == TabOverrideKey::Kind::LogicalTab)
        return;
    auto index = tab_override_index(*key);
    if (!index.has_value())
        return;
    m_tab_overrides.remove(*index);
    ++m_policy_revision;
    MUST(rebuild_policy());
}

void IdentityService::forget_logical_tabs(Vector<LogicalTabIdentity> const& identities)
{
    if (identities.is_empty())
        return;
    bool did_remove = false;
    for (size_t index = 0; index < m_tab_overrides.size();) {
        auto const& key = m_tab_overrides[index].key;
        if (key.kind == TabOverrideKey::Kind::LogicalTab
            && any_of(identities, [&](auto const& identity) {
                   return identity.tab_id == static_cast<i64>(key.value) && identity.incarnation == key.incarnation;
               })) {
            m_tab_overrides.remove(index);
            did_remove = true;
            continue;
        }
        ++index;
    }
    if (!did_remove)
        return;
    ++m_policy_revision;
    MUST(rebuild_policy());
}

bool IdentityService::view_belongs_to_session(u64 view_id, BrowsingSession const& session) const
{
    auto view = ViewImplementation::find_view_by_id(view_id);
    return view.has_value() && &view->session() == &session;
}

DocumentIdentityResolverInput IdentityService::resolver_input(Optional<u64> view_id, StringView url) const
{
    // The native identity is the one the browser presents without a profile, including the debug spoofing choice.
    auto native_user_agent = Application::is_initialized() ? Application::the().user_agent_string() : MUST(String::from_utf8(Web::default_user_agent));
    auto app_version = native_user_agent.bytes_as_string_view().starts_with("Mozilla/"sv)
        ? MUST(String::from_utf8(native_user_agent.bytes_as_string_view().substring_view("Mozilla/"sv.length())))
        : String {};

    Optional<i64> tab_id;
    if (view_id.has_value()) {
        auto key = tab_override_key_for_view(*view_id);
        if (key.has_value()) {
            auto index = tab_override_index(*key);
            if (index.has_value())
                tab_id = m_tab_overrides[*index].context_id;
        }
    }

    Optional<i64> window_id;
    if (view_id.has_value() && *view_id > 0 && *view_id <= static_cast<u64>(NumericLimits<i64>::max())) {
        if (auto view = ViewImplementation::find_view_by_id(*view_id); view.has_value()) {
            auto& session = view->session();
            if (session.identity_service_if_initialized() == this) {
                auto logical_identity = view->logical_tab_identity();
                if (logical_identity.has_value() && logical_identity->is_valid()) {
                    if (auto bound_window_id = view->logical_window_id(); bound_window_id.has_value() && *bound_window_id > 0)
                        window_id = *bound_window_id;
                }
            }
        }
    }

    return {
        .url = url,
        .window_id = window_id,
        .tab_id = tab_id,
        .native_user_agent = move(native_user_agent),
        .native_navigator = {
            .app_version = move(app_version),
            .platform = MUST(String::from_utf8(Web::default_platform)),
            .vendor = "Google Inc."_string,
            .product = "Gecko"_string,
            .oscpu = ""_string,
            .product_sub = {},
            .build_id = {},
            .user_agent = {},
            .deleted_properties = {},
        },
        .site_compatibility_mode = {},
    };
}

ErrorOr<ResolvedDocumentIdentity> IdentityService::resolve(Optional<u64> view_id, URL::URL const& url) const
{
    VERIFY(m_policy.has_value());
    auto serialized_url = url.serialize();
    if (serialized_url.bytes().size() > IdentityPolicy::maximum_resolution_url_bytes)
        return Error::from_string_literal("URL is too long to resolve an identity for");
    auto input = resolver_input(view_id, serialized_url);
    if (m_managed_policy.has_value()) {
        // Managed rules/defaults are evaluated without user tab/window overrides and win only for their governed URLs.
        auto managed_input = input;
        managed_input.window_id = {};
        managed_input.tab_id = {};
        auto managed = TRY(DocumentIdentityResolver::resolve(*m_managed_policy, managed_input));
        // Preserve protected-URL and evaluation-limit results from the managed evaluator. Falling through could let a
        // user tab/window rule govern a URL that the managed policy deliberately protected or could not safely match.
        if (managed.provenance == IdentityProvenance::ProtectedUrl || managed.provenance == IdentityProvenance::EvaluationLimit)
            return managed;
        bool matched_managed_rule = managed.matched_rule_id.has_value()
            && (managed.provenance == IdentityProvenance::SiteRule || managed.provenance == IdentityProvenance::SiteExclusion);
        bool matched_managed_default = m_enforce_managed_default && managed.provenance == IdentityProvenance::ProfileDefault;
        if (matched_managed_rule || matched_managed_default) {
            managed.provenance = IdentityProvenance::ManagedPolicy;
            return managed;
        }
    }
    return DocumentIdentityResolver::resolve(*m_policy, input);
}

String IdentityService::encoded_identity_for_view(Optional<u64> view_id, URL::URL const& url) const
{
    auto resolved = resolve(view_id, url);
    if (resolved.is_error()) {
        dbgln("Unable to resolve an identity for {}: {}", url, resolved.error());
        return {};
    }
    if (resolved.value().snapshot.mode != Web::Identity::DocumentIdentityMode::Resolved)
        return {};

    auto encoded = Web::Identity::DocumentIdentityCodec::encode(resolved.value().snapshot);
    if (encoded.is_error()) {
        dbgln("Unable to encode the identity for {}: {}", url, encoded.error());
        return {};
    }
    return encoded.release_value();
}

ErrorOr<String> IdentityService::encoded_document_identity_for_view(Optional<u64> view_id, URL::URL const& url) const
{
    auto resolved = resolve(view_id, url);
    Web::Identity::DocumentIdentity snapshot;
    if (resolved.is_error()) {
        // A browser-issued navigation snapshot always records that identity resolution happened. On invalid/oversized
        // input, fail closed to native behavior at the current revision instead of allowing the renderer to re-resolve.
        snapshot.policy_revision = m_policy_revision;
        snapshot.mode = Web::Identity::DocumentIdentityMode::Fallback;
    } else {
        snapshot = move(resolved.value().snapshot);
    }
    return Web::Identity::DocumentIdentityCodec::encode(snapshot);
}

static JsonArray brands_to_json(Vector<Web::Identity::ClientHintBrand> const& brands)
{
    JsonArray array;
    for (auto const& brand : brands) {
        JsonObject item;
        item.set("brand"sv, brand.brand);
        item.set("version"sv, brand.version);
        array.must_append(move(item));
    }
    return array;
}

static StringView compatibility_mode_name(Web::NavigatorCompatibilityMode mode)
{
    switch (mode) {
    case Web::NavigatorCompatibilityMode::Chrome:
        return "chrome"sv;
    case Web::NavigatorCompatibilityMode::Gecko:
        return "gecko"sv;
    case Web::NavigatorCompatibilityMode::WebKit:
        return "webkit"sv;
    }
    VERIFY_NOT_REACHED();
}

JsonObject IdentityService::diagnostics(Optional<u64> view_id, URL::URL const& url) const
{
    JsonObject result;
    result.set("url"sv, url.serialize());
    if (view_id.has_value())
        result.set("tabId"sv, *view_id);
    result.set("revision"sv, m_policy_revision);

    if (auto override = view_id.has_value() ? tab_override(*view_id) : Optional<IdentityOverride> {}; override.has_value()) {
        JsonObject tab;
        tab.set("action"sv, override->action == IdentityPolicyAction::Profile ? "profile"sv : "native"sv);
        if (override->profile_id.has_value())
            tab.set("profileId"sv, *override->profile_id);
        result.set("tabOverride"sv, move(tab));
    }

    auto resolved = resolve(view_id, url);
    if (resolved.is_error()) {
        result.set("error"sv, MUST(String::formatted("{}", resolved.error())));
        return result;
    }

    auto const& value = resolved.value();
    auto input = resolver_input(view_id, url.serialize());
    auto resolution = value.provenance == IdentityProvenance::ManagedPolicy && m_managed_policy.has_value()
        ? m_managed_policy->resolve(input.url)
        : m_policy->resolve(input.url, {}, input.tab_id);
    result.set("provenance"sv, identity_provenance_name(value.provenance));
    if (value.provenance == IdentityProvenance::ManagedPolicy)
        result.set("managedPolicySource"sv, m_managed_policy_source);
    if (value.matched_rule_id.has_value())
        result.set("matchedRuleId"sv, *value.matched_rule_id);
    if (value.diagnostic.has_value())
        result.set("diagnostic"sv, *value.diagnostic);
    if (resolution.provenance != IdentityProvenance::NativeFallback && resolution.provenance != IdentityProvenance::SiteExclusion && !resolution.profile.id.is_empty()) {
        result.set("profileId"sv, resolution.profile.id);
        result.set("profileLabel"sv, resolution.profile.label);
    }

    auto const& snapshot = value.snapshot;
    result.set("native"sv, snapshot.mode != Web::Identity::DocumentIdentityMode::Resolved);
    result.set("userAgent"sv, snapshot.user_agent.has_value() ? *snapshot.user_agent : *input.native_user_agent);
    result.set("httpUserAgent"sv, snapshot.user_agent.has_value() ? *snapshot.user_agent : *input.native_user_agent);

    JsonObject navigator;
    auto set_navigator = [&](StringView name, Web::Identity::NavigatorScalarProperty property) {
        if (snapshot.deletes_navigator_property(property))
            navigator.set(name, JsonValue {});
        else if (auto override = snapshot.navigator_override(property); override.has_value())
            navigator.set(name, *override);
    };
    set_navigator("appVersion"sv, Web::Identity::NavigatorScalarProperty::AppVersion);
    set_navigator("platform"sv, Web::Identity::NavigatorScalarProperty::Platform);
    set_navigator("vendor"sv, Web::Identity::NavigatorScalarProperty::Vendor);
    set_navigator("product"sv, Web::Identity::NavigatorScalarProperty::Product);
    set_navigator("oscpu"sv, Web::Identity::NavigatorScalarProperty::Oscpu);
    set_navigator("productSub"sv, Web::Identity::NavigatorScalarProperty::ProductSub);
    set_navigator("buildID"sv, Web::Identity::NavigatorScalarProperty::BuildID);
    set_navigator("userAgent"sv, Web::Identity::NavigatorScalarProperty::UserAgent);
    result.set("navigatorOverrides"sv, move(navigator));
    if (snapshot.compatibility_mode.has_value())
        result.set("compatibilityMode"sv, compatibility_mode_name(*snapshot.compatibility_mode));

    JsonObject client_hints;
    switch (snapshot.client_hints.mode) {
    case Web::Identity::ClientHintsMode::Derive:
        client_hints.set("mode"sv, "derive"sv);
        break;
    case Web::Identity::ClientHintsMode::Omit:
        client_hints.set("mode"sv, "omit"sv);
        break;
    case Web::Identity::ClientHintsMode::Explicit:
        client_hints.set("mode"sv, "explicit"sv);
        client_hints.set("brands"sv, brands_to_json(snapshot.client_hints.brands));
        client_hints.set("fullVersionList"sv, brands_to_json(snapshot.client_hints.full_version_list));
        client_hints.set("mobile"sv, snapshot.client_hints.mobile);
        client_hints.set("platform"sv, snapshot.client_hints.platform);
        client_hints.set("platformVersion"sv, snapshot.client_hints.platform_version);
        client_hints.set("model"sv, snapshot.client_hints.model);
        break;
    }
    result.set("clientHints"sv, move(client_hints));
    return result;
}

}
