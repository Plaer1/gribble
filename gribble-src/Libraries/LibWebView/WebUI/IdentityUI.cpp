/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/NumericLimits.h>
#include <LibCore/Timer.h>
#include <LibURL/Parser.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Application.h>
#include <LibWebView/Customization/NetworkFetch.h>
#include <LibWebView/Identity/GoogleConfiguration.h>
#include <LibWebView/Identity/GoogleConfigurationImport.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>
#include <LibWebView/Identity/RayConfigurationImport.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/IdentityUI.h>

namespace WebView {

struct IdentityUI::RemotePolicyState {
    AK_ALLOC_WITH_KMALLOC;

    ~RemotePolicyState()
    {
        if (timeout)
            timeout->stop();
        if (fetch)
            fetch->cancel();
    }

    RefPtr<Customization::NetworkFetch> fetch;
    RefPtr<Core::Timer> timeout;
    WeakPtr<BrowsingSession> session;
    String endpoint;
    String format;
    Optional<IdentityPolicyConfiguration> candidate;
    Vector<RayIdentityImportDiagnostic> diagnostics;
    size_t appended_profile_count { 0 };
    u64 request_id { 0 };
    u64 draft_generation { 0 };
    u64 expected_revision { 0 };
    u64 operation_serial { 0 };
    u64 preview_token { 0 };
    bool request_active { false };
};

NonnullRefPtr<IdentityUI> IdentityUI::create(WebContentClient& client, Web::PageId page_id, NonnullOwnPtr<IPC::Transport> transport, String host)
{
    return adopt_ref(*new IdentityUI(client, page_id, move(transport), move(host)));
}

IdentityUI::IdentityUI(WebContentClient& client, Web::PageId page_id, NonnullOwnPtr<IPC::Transport> transport, String host)
    : WebUI(client, page_id, move(transport), move(host))
{
}

IdentityUI::~IdentityUI() = default;

static constexpr size_t MAX_MESSAGE_TEXT_BYTES = 1024;
static constexpr size_t MAX_REMOTE_ENDPOINT_BYTES = 4096;
static constexpr u64 MAX_REMOTE_DRAFT_GENERATION = 9007199254740991ULL;

static StringView import_diagnostic_kind_name(GoogleIdentityImportDiagnosticKind kind)
{
    switch (kind) {
    case GoogleIdentityImportDiagnosticKind::SourceDiagnostic:
        return "source"sv;
    case GoogleIdentityImportDiagnosticKind::SkippedProfile:
        return "skipped-profile"sv;
    case GoogleIdentityImportDiagnosticKind::IgnoredMetadata:
        return "ignored-metadata"sv;
    case GoogleIdentityImportDiagnosticKind::UnsupportedSection:
        return "unsupported-section"sv;
    case GoogleIdentityImportDiagnosticKind::DiagnosticsTruncated:
        return "truncated"sv;
    }
    VERIFY_NOT_REACHED();
}

static ErrorOr<GoogleIdentityImportPreview> make_google_import_preview(StringView json, IdentityPolicyConfiguration const& current)
{
    if (json.bytes().size() > GoogleIdentityConfiguration::maximum_document_bytes)
        return Error::from_string_literal("Google configuration exceeds its 8 MiB limit");
    auto source = TRY(GoogleIdentityConfiguration::parse(json));
    return GoogleConfigurationImport::preview(source, current.profiles);
}

static ErrorOr<GoogleIdentitySelectorImportPreview> make_google_selector_import_preview(StringView json, IdentityPolicyConfiguration const& current)
{
    if (json.bytes().size() > GoogleIdentityConfiguration::maximum_document_bytes)
        return Error::from_string_literal("Google configuration exceeds its 8 MiB limit");
    auto source = TRY(GoogleIdentityConfiguration::parse(json));
    return GoogleConfigurationImport::preview_with_selectors(source, current);
}

static JsonObject google_import_preview_to_json(GoogleIdentityImportPreview const& preview)
{
    JsonArray profiles;
    for (auto const& profile : preview.profiles) {
        JsonObject object;
        object.set("id"sv, profile.id);
        object.set("label"sv, profile.label);
        object.set("group"sv, profile.group);
        switch (profile.mode) {
        case IdentityProfileMode::Replace:
            object.set("mode"sv, "replace"sv);
            break;
        case IdentityProfileMode::Append:
            object.set("mode"sv, "append"sv);
            if (profile.append_with_space)
                object.set("appendWithSpace"sv, true);
            break;
        case IdentityProfileMode::Native:
        case IdentityProfileMode::Empty:
            VERIFY_NOT_REACHED();
        }
        object.set("userAgent"sv, profile.user_agent.value_or(""_string));
        if (profile.badge.has_value())
            object.set("badge"sv, *profile.badge);
        profiles.must_append(move(object));
    }

    JsonArray diagnostics;
    for (auto const& diagnostic : preview.diagnostics) {
        JsonObject object;
        object.set("kind"sv, import_diagnostic_kind_name(diagnostic.kind));
        object.set("path"sv, diagnostic.path);
        object.set("message"sv, diagnostic.message);
        if (diagnostic.omitted_diagnostic_count > 0)
            object.set("omittedCount"sv, diagnostic.omitted_diagnostic_count);
        diagnostics.must_append(move(object));
    }

    JsonObject result;
    result.set("profiles"sv, move(profiles));
    result.set("diagnostics"sv, move(diagnostics));
    return result;
}

static JsonObject google_selector_import_preview_to_json(GoogleIdentitySelectorImportPreview const& preview)
{
    auto result = google_import_preview_to_json({ preview.profiles, preview.diagnostics, {} });
    JsonArray rules;
    for (auto const& rule : preview.site_rules) {
        JsonObject item;
        item.set("id"sv, rule.id);
        item.set("order"sv, rule.order);
        item.set("ordering"sv, "importedSourceOrder"sv);
        item.set("hostPattern"sv, rule.host_pattern);
        item.set("pathGlob"sv, rule.path_glob);
        item.set("profileId"sv, rule.profile_id.value_or(""_string));
        switch (rule.match_kind) {
        case IdentitySiteRuleMatchKind::HostAndPath:
            item.set("matchKind"sv, "hostPath"sv);
            break;
        case IdentitySiteRuleMatchKind::ExactURL:
            item.set("matchKind"sv, "exactUrl"sv);
            item.set("selector"sv, rule.selector.value_or(""_string));
            break;
        case IdentitySiteRuleMatchKind::RegularExpression:
            item.set("matchKind"sv, "regex"sv);
            item.set("selector"sv, rule.selector.value_or(""_string));
            break;
        }
        rules.must_append(move(item));
    }
    result.set("siteRules"sv, move(rules));
    if (preview.google_site_rules_override_context.has_value())
        result.set("googleSiteRulesOverrideContext"sv, *preview.google_site_rules_override_context);
    return result;
}

static Optional<u64> tab_id_from(JsonValue const& data)
{
    if (!data.is_object())
        return {};
    auto tab_id = data.as_object().get_integer<u64>("tabId"sv);
    if (!tab_id.has_value() || *tab_id == 0)
        return {};
    return tab_id;
}

static Optional<u64> request_id_from(JsonValue const& data)
{
    if (!data.is_object())
        return {};
    auto request_id = data.as_object().get_integer<u64>("requestId"sv);
    if (!request_id.has_value() || *request_id == 0)
        return {};
    return request_id;
}

void IdentityUI::register_interfaces()
{
    register_interface("loadIdentity"sv, [this](auto const& data) {
        load_identity(data);
    });
    register_interface("saveIdentityConfiguration"sv, [this](auto const& data) {
        save_configuration(data);
    });
    register_interface("setTabIdentity"sv, [this](auto const& data) {
        set_tab_identity(data);
    });
    register_interface("rotateIdentityPools"sv, [this](auto const& data) {
        rotate_custom_pools(data);
    });
    register_interface("clearAllTabIdentityOverrides"sv, [this](auto const& data) {
        clear_all_tab_identity_overrides(data);
    });
    register_interface("previewIdentity"sv, [this](auto const& data) {
        preview_identity(data);
    });
    register_interface("importIdentityConfiguration"sv, [this](auto const& data) {
        import_configuration(data);
    });
    register_interface("previewGoogleIdentityImport"sv, [this](auto const& data) {
        preview_google_import(data);
    });
    register_interface("applyGoogleIdentityImport"sv, [this](auto const& data) {
        apply_google_import(data);
    });
    register_interface("previewGoogleSelectorImport"sv, [this](auto const& data) {
        preview_google_selector_import(data);
    });
    register_interface("applyGoogleSelectorImport"sv, [this](auto const& data) {
        apply_google_selector_import(data);
    });
    register_interface("exportGoogleSupportedConfiguration"sv, [this](auto const& data) {
        export_google_supported_configuration(data);
    });
    register_interface("previewRayIdentityImport"sv, [this](auto const& data) {
        preview_ray_import(data);
    });
    register_interface("applyRayIdentityImport"sv, [this](auto const& data) {
        apply_ray_import(data);
    });
    register_interface("previewRayBackupSettings"sv, [this](auto const& data) { preview_ray_backup_settings(data); });
    register_interface("applyRayBackupSettings"sv, [this](auto const& data) { apply_ray_backup_settings(data); });
    register_interface("exportRaySupportedBackup"sv, [this](auto const& data) { export_ray_supported_backup(data); });
    register_interface("exportIdentityConfiguration"sv, [this](auto const& data) {
        export_configuration(data);
    });
    register_interface("fetchRemoteIdentityConfiguration"sv, [this](auto const& data) {
        fetch_remote_configuration(data);
    });
    register_interface("applyRemoteIdentityConfiguration"sv, [this](auto const& data) {
        apply_remote_configuration(data);
    });
    register_interface("cancelRemoteIdentityConfiguration"sv, [this](auto const& data) {
        cancel_remote_configuration(data);
    });
    register_interface("saveIdentityRemoteSourceSettings"sv, [this](auto const& data) {
        save_remote_source_settings(data);
    });
}

void IdentityUI::send_error(StringView operation, StringView message, Optional<u64> request_id, Optional<u64> current_revision)
{
    JsonObject error;
    error.set("operation"sv, MUST(String::from_utf8(operation)));
    if (request_id.has_value())
        error.set("requestId"sv, *request_id);
    if (current_revision.has_value())
        error.set("currentRevision"sv, *current_revision);
    auto bounded = message.substring_view(0, min(message.length(), MAX_MESSAGE_TEXT_BYTES));
    error.set("message"sv, String::from_utf8(bounded).value_or("Identity operation failed"_string));
    async_send_message("identityError"sv, error);
}

BrowsingSession* IdentityUI::browsing_session() const
{
    if (!has_client())
        return nullptr;
    auto* page = client().page(page_id());
    return page ? &page->view().session() : nullptr;
}

void IdentityUI::send_state(Optional<u64> tab_id, Optional<u64> request_id)
{
    auto* session = browsing_session();
    if (!session) {
        send_error("load"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    auto& service = session->identity_service();

    JsonObject state;
    auto encoded = IdentityPolicyConfigurationCodec::encode(service.configuration());
    if (encoded.is_error()) {
        send_error("load"sv, "The identity policy could not be encoded"sv, request_id);
        return;
    }
    state.set("configuration"sv, MUST(JsonValue::from_string(encoded.value())));
    state.set("revision"sv, service.revision());
    JsonObject remote_source;
    remote_source.set("endpoint"sv, service.remote_source_settings().endpoint);
    remote_source.set("format"sv, service.remote_source_settings().format == IdentityRemotePolicyFormat::RayPreferences ? "ray-preferences"sv : "native-policy"sv);
    remote_source.set("automaticRefresh"sv, service.remote_source_settings().automatic_refresh);
    remote_source.set("generation"sv, service.remote_source_settings().generation);
    remote_source.set("privateSession"sv, session->is_private() == IsPrivate::Yes);
    if (service.remote_source_load_error().has_value())
        remote_source.set("loadError"sv, *service.remote_source_load_error());
    if (service.automatic_remote_status().has_value())
        remote_source.set("status"sv, *service.automatic_remote_status());
    JsonArray automatic_diagnostics;
    for (auto const& diagnostic : service.automatic_remote_diagnostics()) {
        JsonObject item;
        item.set("path"sv, diagnostic.path);
        item.set("message"sv, diagnostic.message);
        automatic_diagnostics.must_append(move(item));
    }
    remote_source.set("diagnostics"sv, move(automatic_diagnostics));
    state.set("remoteSource"sv, move(remote_source));
    if (service.managed_configuration().has_value()) {
        auto managed_encoded = IdentityPolicyConfigurationCodec::encode(*service.managed_configuration());
        if (managed_encoded.is_error()) {
            send_error("load"sv, "The managed identity policy could not be encoded"sv, request_id);
            return;
        }
        JsonObject managed;
        managed.set("source"sv, service.managed_policy_source());
        managed.set("enforceDefault"sv, service.managed_default_is_enforced());
        managed.set("configuration"sv, MUST(JsonValue::from_string(managed_encoded.value())));
        state.set("managedPolicy"sv, move(managed));
    }
    JsonArray pool_choices;
    for (auto const& choice : service.custom_pool_choices()) {
        JsonObject item;
        item.set("poolId"sv, choice.pool_id);
        item.set("profileId"sv, choice.profile_id);
        pool_choices.must_append(move(item));
    }
    state.set("customPoolChoices"sv, move(pool_choices));
    if (request_id.has_value())
        state.set("requestId"sv, *request_id);

    // The tabs a user can switch, and the identity each presents for the page it shows.
    u64 own_tab_id = 0;
    if (has_client()) {
        if (auto* page = client().page(page_id()))
            own_tab_id = page->view().view_id();
    }
    JsonArray tabs;
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (!session || &view.session() != session)
            return IterationDecision::Continue;
        auto url = view.url();
        if (view.view_id() == own_tab_id || url.scheme() == "about"sv)
            return IterationDecision::Continue;
        JsonObject tab;
        tab.set("tabId"sv, view.view_id());
        tab.set("url"sv, url.serialize());
        tab.set("title"sv, view.title().to_utf8());
        if (auto override = service.tab_override(view.view_id()); override.has_value()) {
            tab.set("override"sv, override->action == IdentityPolicyAction::Profile ? "profile"sv : "native"sv);
            if (override->profile_id.has_value())
                tab.set("overrideProfileId"sv, *override->profile_id);
        }
        tabs.must_append(move(tab));
        return IterationDecision::Continue;
    });
    state.set("tabs"sv, move(tabs));

    if (tab_id.has_value() && session && service.view_belongs_to_session(*tab_id, *session)) {
        if (auto view = ViewImplementation::find_view_by_id(*tab_id); view.has_value())
            state.set("diagnostics"sv, service.diagnostics(*tab_id, view->url()));
    }
    async_send_message("identityState"sv, state);
}

void IdentityUI::load_identity(JsonValue const& data)
{
    send_state(tab_id_from(data), request_id_from(data));
}

void IdentityUI::save_configuration(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("save"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get("configuration"sv).has_value()) {
        send_error("save"sv, "No identity policy was given"sv, request_id);
        return;
    }
    auto expected_revision = data.as_object().get_integer<u64>("expectedRevision"sv);
    if (!expected_revision.has_value()) {
        send_error("save"sv, "The identity policy revision is missing; reload before saving"sv, request_id);
        return;
    }
    auto serialized = data.as_object().get("configuration"sv)->serialized();
    auto configuration = IdentityPolicyConfigurationCodec::decode(serialized);
    if (configuration.is_error()) {
        send_error("save"sv, configuration.error().string_literal(), request_id);
        return;
    }
    auto& service = session->identity_service();
    if (auto result = service.replace_configuration(configuration.release_value(), *expected_revision); result.is_error()) {
        auto is_stale = *expected_revision != service.revision();
        send_error("save"sv, result.error().string_literal(), request_id, is_stale ? Optional<u64> { service.revision() } : Optional<u64> {});
        return;
    }
    send_state(tab_id_from(data), request_id);
}

void IdentityUI::set_tab_identity(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto tab_id = tab_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("tab"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    auto& service = session->identity_service();
    if (!tab_id.has_value() || !session || !service.view_belongs_to_session(*tab_id, *session)) {
        send_error("tab"sv, "That tab is no longer open in this browsing session"sv, request_id);
        return;
    }
    auto const& object = data.as_object();
    auto action = object.get_string("action"sv).value_or({});

    Optional<IdentityOverride> override;
    if (action == "native"sv) {
        override = IdentityOverride { .context_id = 0, .action = IdentityPolicyAction::Native, .profile_id = {} };
    } else if (action == "profile"sv) {
        auto profile_id = object.get_string("profileId"sv);
        if (!profile_id.has_value()) {
            send_error("tab"sv, "No profile was chosen"sv, request_id);
            return;
        }
        override = IdentityOverride { .context_id = 0, .action = IdentityPolicyAction::Profile, .profile_id = *profile_id };
    } else if (action != "default"sv) {
        send_error("tab"sv, "Unknown tab identity action"sv, request_id);
        return;
    }

    if (auto result = service.set_tab_override(*tab_id, move(override)); result.is_error()) {
        send_error("tab"sv, result.error().string_literal(), request_id);
        return;
    }

    // Only the selected tab reloads, and only when asked to; every other tab keeps the identity it loaded with.
    if (object.get_bool("reload"sv).value_or(false)) {
        if (auto view = ViewImplementation::find_view_by_id(*tab_id); view.has_value())
            view->reload();
    }
    send_state(tab_id, request_id);
}

void IdentityUI::rotate_custom_pools(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("rotate"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (auto result = session->identity_service().rotate_custom_pool_choices(); result.is_error()) {
        send_error("rotate"sv, result.error().string_literal(), request_id);
        return;
    }
    JsonObject response;
    if (request_id.has_value())
        response.set("requestId"sv, *request_id);
    JsonArray choices;
    for (auto const& choice : session->identity_service().custom_pool_choices()) {
        JsonObject item;
        item.set("poolId"sv, choice.pool_id);
        item.set("profileId"sv, choice.profile_id);
        choices.must_append(move(item));
    }
    response.set("choices"sv, move(choices));
    async_send_message("identityPoolChoices"sv, response);
}

void IdentityUI::clear_all_tab_identity_overrides(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("clearTabOverrides"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (auto result = session->identity_service().clear_all_tab_overrides(); result.is_error()) {
        send_error("clearTabOverrides"sv, result.error().string_literal(), request_id);
        return;
    }
    JsonObject response;
    if (request_id.has_value())
        response.set("requestId"sv, *request_id);
    async_send_message("identityTabOverridesCleared"sv, response);
}

void IdentityUI::preview_identity(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("preview"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object()) {
        send_error("preview"sv, "No URL was given"sv, request_id);
        return;
    }
    auto url_text = data.as_object().get_string("url"sv).value_or({});
    auto url = URL::Parser::basic_parse(url_text);
    if (!url.has_value()) {
        send_error("preview"sv, "That is not a valid URL"sv, request_id);
        return;
    }
    auto tab_id = tab_id_from(data);
    auto& service = session->identity_service();
    if (tab_id.has_value()) {
        if (!service.view_belongs_to_session(*tab_id, *session)) {
            send_error("preview"sv, "That tab is not available in this browsing session"sv, request_id);
            return;
        }
    }
    auto diagnostics = service.diagnostics(tab_id, *url);
    if (request_id.has_value())
        diagnostics.set("requestId"sv, *request_id);
    async_send_message("identityPreview"sv, diagnostics);
}

void IdentityUI::import_configuration(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("import"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("import"sv, "No identity policy was given"sv, request_id);
        return;
    }
    auto expected_revision = data.as_object().get_integer<u64>("expectedRevision"sv);
    if (!expected_revision.has_value()) {
        send_error("import"sv, "The identity policy revision is missing; reload before importing"sv, request_id);
        return;
    }
    auto configuration = IdentityPolicyConfigurationCodec::decode(*data.as_object().get_string("json"sv));
    if (configuration.is_error()) {
        send_error("import"sv, configuration.error().string_literal(), request_id);
        return;
    }
    auto& service = session->identity_service();
    if (auto result = service.replace_configuration(configuration.release_value(), *expected_revision); result.is_error()) {
        auto is_stale = *expected_revision != service.revision();
        send_error("import"sv, result.error().string_literal(), request_id, is_stale ? Optional<u64> { service.revision() } : Optional<u64> {});
        return;
    }
    send_state(tab_id_from(data), request_id);
}

void IdentityUI::preview_google_import(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Google import preview"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Google import preview"sv, "No Google configuration JSON was given"sv, request_id);
        return;
    }

    auto preview = make_google_import_preview(*data.as_object().get_string("json"sv), session->identity_service().configuration());
    if (preview.is_error()) {
        send_error("Google import preview"sv, preview.error().string_literal(), request_id);
        return;
    }

    auto result = google_import_preview_to_json(preview.value());
    result.set("revision"sv, session->identity_service().revision());
    if (request_id.has_value())
        result.set("requestId"sv, *request_id);
    async_send_message("identityGoogleImportPreview"sv, result);
}

void IdentityUI::apply_google_import(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Google import"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Google import"sv, "No Google configuration JSON was given"sv, request_id);
        return;
    }
    auto expected_revision = data.as_object().get_integer<u64>("expectedRevision"sv);
    if (!expected_revision.has_value()) {
        send_error("Google import"sv, "The identity policy revision is missing; preview again before importing"sv, request_id);
        return;
    }

    auto& service = session->identity_service();
    if (*expected_revision != service.revision()) {
        send_error("Google import"sv, "The identity policy changed after preview; preview the Google configuration again"sv, request_id, service.revision());
        return;
    }

    auto preview = make_google_import_preview(*data.as_object().get_string("json"sv), service.configuration());
    if (preview.is_error()) {
        send_error("Google import"sv, preview.error().string_literal(), request_id);
        return;
    }
    auto converted = preview.release_value();
    if (converted.profiles.is_empty()) {
        send_error("Google import"sv, "No supported replacement profiles were found; the policy was not changed"sv, request_id);
        return;
    }

    auto candidate = service.configuration();
    for (auto& profile : converted.profiles)
        candidate.profiles.append(move(profile));

    if (auto result = service.replace_configuration(move(candidate), *expected_revision); result.is_error()) {
        auto is_stale = *expected_revision != service.revision();
        send_error("Google import"sv, result.error().string_literal(), request_id, is_stale ? Optional<u64> { service.revision() } : Optional<u64> {});
        return;
    }
    send_state(tab_id_from(data), request_id);
}

void IdentityUI::preview_google_selector_import(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Google selector preview"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Google selector preview"sv, "No Google configuration JSON was given"sv, request_id);
        return;
    }

    auto const& service = session->identity_service();
    auto preview = make_google_selector_import_preview(*data.as_object().get_string("json"sv), service.configuration());
    if (preview.is_error()) {
        send_error("Google selector preview"sv, preview.error().string_literal(), request_id);
        return;
    }
    auto result = google_selector_import_preview_to_json(preview.value());
    result.set("revision"sv, service.revision());
    if (request_id.has_value())
        result.set("requestId"sv, *request_id);
    async_send_message("identityGoogleSelectorImportPreview"sv, result);
}

void IdentityUI::apply_google_selector_import(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Google selector import"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Google selector import"sv, "No Google configuration JSON was given"sv, request_id);
        return;
    }
    auto expected_revision = data.as_object().get_integer<u64>("expectedRevision"sv);
    if (!expected_revision.has_value()) {
        send_error("Google selector import"sv, "The identity policy revision is missing; preview again before applying"sv, request_id);
        return;
    }

    auto& service = session->identity_service();
    if (*expected_revision != service.revision()) {
        send_error("Google selector import"sv, "The identity policy changed after preview; preview the Google selector proposal again"sv, request_id, service.revision());
        return;
    }
    auto preview = make_google_selector_import_preview(*data.as_object().get_string("json"sv), service.configuration());
    if (preview.is_error()) {
        send_error("Google selector import"sv, preview.error().string_literal(), request_id);
        return;
    }
    auto converted = preview.release_value();
    if (converted.profiles.is_empty() && converted.site_rules.is_empty() && !converted.google_site_rules_override_context.has_value()) {
        send_error("Google selector import"sv, "No supported persona, permanent selector, or precedence setting was found; the policy was not changed"sv, request_id);
        return;
    }

    auto candidate = service.configuration();
    for (auto& profile : converted.profiles)
        candidate.profiles.append(move(profile));
    for (auto& rule : converted.site_rules)
        candidate.site_rules.append(move(rule));
    if (converted.google_site_rules_override_context.has_value())
        candidate.google_site_rules_override_context = *converted.google_site_rules_override_context;

    if (auto applied = service.replace_configuration(move(candidate), *expected_revision); applied.is_error()) {
        auto is_stale = *expected_revision != service.revision();
        send_error("Google selector import"sv, applied.error().string_literal(), request_id, is_stale ? Optional<u64> { service.revision() } : Optional<u64> {});
        return;
    }
    send_state(tab_id_from(data), request_id);
}

void IdentityUI::export_google_supported_configuration(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Google export"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }

    auto exported = GoogleConfigurationImport::export_supported_configuration(session->identity_service().configuration());
    if (exported.is_error()) {
        send_error("Google export"sv, exported.error().string_literal(), request_id);
        return;
    }
    auto const& export_data = exported.value();

    auto result = JsonObject {};
    result.set("json"sv, export_data.json);
    result.set("profileCount"sv, export_data.profile_count);
    result.set("selectorCount"sv, export_data.selector_count);
    JsonArray diagnostics;
    for (auto const& diagnostic : export_data.diagnostics) {
        JsonObject item;
        item.set("kind"sv, import_diagnostic_kind_name(diagnostic.kind));
        item.set("path"sv, diagnostic.path);
        item.set("message"sv, diagnostic.message);
        diagnostics.must_append(move(item));
    }
    result.set("diagnostics"sv, move(diagnostics));
    if (request_id.has_value())
        result.set("requestId"sv, *request_id);
    async_send_message("identityGoogleSupportedExport"sv, result);
}

static JsonObject ray_import_preview_to_json(RayIdentityImportPreview const& preview)
{
    JsonArray profiles;
    for (auto const& profile : preview.profiles) {
        JsonObject object;
        object.set("id"sv, profile.id);
        object.set("label"sv, profile.label);
        object.set("group"sv, profile.group);
        object.set("userAgent"sv, profile.user_agent.value_or(""_string));
        JsonObject navigator;
        if (profile.navigator.has_value()) {
            if (profile.navigator->app_version.has_value()) navigator.set("appVersion"sv, *profile.navigator->app_version);
            if (profile.navigator->platform.has_value()) navigator.set("platform"sv, *profile.navigator->platform);
            if (profile.navigator->vendor.has_value()) navigator.set("vendor"sv, *profile.navigator->vendor);
            if (profile.navigator->product.has_value()) navigator.set("product"sv, *profile.navigator->product);
            if (profile.navigator->oscpu.has_value()) navigator.set("oscpu"sv, *profile.navigator->oscpu);
        }
        object.set("navigator"sv, move(navigator));
        profiles.must_append(move(object));
    }
    JsonArray diagnostics;
    for (auto const& diagnostic : preview.diagnostics) {
        JsonObject item;
        item.set("path"sv, diagnostic.path);
        item.set("message"sv, diagnostic.message);
        diagnostics.must_append(move(item));
    }
    JsonObject result;
    result.set("profiles"sv, move(profiles));
    result.set("diagnostics"sv, move(diagnostics));
    return result;
}

void IdentityUI::preview_ray_import(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Ray import preview"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Ray import preview"sv, "No Ray preferences backup was given"sv, request_id);
        return;
    }
    auto preview = RayConfigurationImport::preview(*data.as_object().get_string("json"sv), session->identity_service().configuration());
    if (preview.is_error()) {
        send_error("Ray import preview"sv, preview.error().string_literal(), request_id);
        return;
    }
    auto result = ray_import_preview_to_json(preview.value());
    result.set("revision"sv, session->identity_service().revision());
    if (request_id.has_value()) result.set("requestId"sv, *request_id);
    async_send_message("identityRayImportPreview"sv, result);
}

void IdentityUI::apply_ray_import(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Ray import"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Ray import"sv, "No Ray preferences backup was given"sv, request_id);
        return;
    }
    auto expected_revision = data.as_object().get_integer<u64>("expectedRevision"sv);
    if (!expected_revision.has_value()) {
        send_error("Ray import"sv, "The identity policy revision is missing; preview again before importing"sv, request_id);
        return;
    }
    auto& service = session->identity_service();
    if (*expected_revision != service.revision()) {
        send_error("Ray import"sv, "The identity policy changed after preview; preview the backup again"sv, request_id, service.revision());
        return;
    }
    auto preview = RayConfigurationImport::preview(*data.as_object().get_string("json"sv), service.configuration());
    if (preview.is_error()) {
        send_error("Ray import"sv, preview.error().string_literal(), request_id);
        return;
    }
    auto converted = preview.release_value();
    if (converted.profiles.is_empty()) {
        send_error("Ray import"sv, "No supported Ray personas were found; the policy was not changed"sv, request_id);
        return;
    }
    auto candidate = service.configuration();
    for (auto& profile : converted.profiles)
        candidate.profiles.append(move(profile));
    if (auto result = service.replace_configuration(move(candidate), *expected_revision); result.is_error()) {
        auto stale = *expected_revision != service.revision();
        send_error("Ray import"sv, result.error().string_literal(), request_id, stale ? Optional<u64> { service.revision() } : Optional<u64> {});
        return;
    }
    send_state(tab_id_from(data), request_id);
}

static StringView ray_selector_mode_name(IdentitySelectorMode mode)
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
    VERIFY_NOT_REACHED();
}

static ErrorOr<JsonObject> ray_backup_preview_to_json(RayIdentityBackupPreview const& preview)
{
    auto encoded = TRY(IdentityPolicyConfigurationCodec::encode(preview.proposed_configuration));
    auto configuration = TRY(JsonValue::from_string(encoded));

    JsonArray diagnostics;
    for (auto const& diagnostic : preview.diagnostics) {
        JsonObject item;
        item.set("path"sv, diagnostic.path);
        item.set("message"sv, diagnostic.message);
        diagnostics.must_append(move(item));
    }

    JsonObject result;
    result.set("selectorMode"sv, ray_selector_mode_name(preview.proposed_configuration.selector_mode));
    result.set("proposedConfiguration"sv, move(configuration));
    result.set("appendedProfileCount"sv, preview.appended_profile_count);
    result.set("hasChanges"sv, preview.has_changes);
    result.set("diagnostics"sv, move(diagnostics));
    return result;
}

void IdentityUI::preview_ray_backup_settings(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Ray settings preview"sv,
            "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Ray settings preview"sv, "No Ray backup JSON was given"sv,
            request_id);
        return;
    }
    auto& service = session->identity_service();
    auto preview = RayConfigurationImport::preview_backup(
        *data.as_object().get_string("json"sv), service.configuration());
    if (preview.is_error()) {
        send_error("Ray settings preview"sv, preview.error().string_literal(),
            request_id);
        return;
    }
    auto result = ray_backup_preview_to_json(preview.value());
    if (result.is_error()) {
        send_error("Ray settings preview"sv, "The complete proposed identity policy could not be encoded"sv, request_id);
        return;
    }
    auto preview_result = result.release_value();
    preview_result.set("revision"sv, service.revision());
    if (request_id.has_value())
        preview_result.set("requestId"sv, *request_id);
    async_send_message("identityRayBackupSettingsPreview"sv, preview_result);
}

void IdentityUI::apply_ray_backup_settings(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Ray settings apply"sv,
            "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object() || !data.as_object().get_string("json"sv).has_value()) {
        send_error("Ray settings apply"sv, "No Ray backup JSON was given"sv,
            request_id);
        return;
    }
    auto expected_revision = data.as_object().get_integer<u64>("expectedRevision"sv);
    if (!expected_revision.has_value()) {
        send_error(
            "Ray settings apply"sv,
            "The identity policy revision is missing; preview again before applying"sv,
            request_id);
        return;
    }
    auto& service = session->identity_service();
    if (*expected_revision != service.revision()) {
        send_error(
            "Ray settings apply"sv,
            "The identity policy changed after preview; preview the Ray backup again"sv,
            request_id, service.revision());
        return;
    }
    auto preview = RayConfigurationImport::preview_backup(
        *data.as_object().get_string("json"sv), service.configuration());
    if (preview.is_error()) {
        send_error("Ray settings apply"sv, preview.error().string_literal(),
            request_id);
        return;
    }
    auto converted = preview.release_value();
    if (!converted.has_changes) {
        send_error("Ray settings apply"sv, "The reviewed Ray backup makes no supported native policy changes"sv, request_id);
        return;
    }
    auto candidate = move(converted.proposed_configuration);
    if (auto applied = service.replace_configuration(move(candidate), *expected_revision);
        applied.is_error()) {
        auto stale = *expected_revision != service.revision();
        send_error("Ray settings apply"sv, applied.error().string_literal(),
            request_id,
            stale ? Optional<u64> { service.revision() } : Optional<u64> {});
        return;
    }
    send_state(tab_id_from(data), request_id);
}

void IdentityUI::export_ray_supported_backup(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("Ray export"sv, "The browsing session is no longer available"sv,
            request_id);
        return;
    }
    auto exported = RayConfigurationImport::export_supported_backup(
        session->identity_service().configuration());
    if (exported.is_error()) {
        send_error("Ray export"sv, exported.error().string_literal(), request_id);
        return;
    }
    auto const& value = exported.value();
    JsonObject result;
    result.set("json"sv, value.json);
    result.set("profileCount"sv, value.profile_count);
    result.set("selectorCount"sv, value.selector_count);
    JsonArray diagnostics;
    for (auto const& diagnostic : value.diagnostics) {
        JsonObject item;
        item.set("path"sv, diagnostic.path);
        item.set("message"sv, diagnostic.message);
        diagnostics.must_append(move(item));
    }
    result.set("diagnostics"sv, move(diagnostics));
    if (request_id.has_value())
        result.set("requestId"sv, *request_id);
    async_send_message("identityRaySupportedExport"sv, result);
}

void IdentityUI::export_configuration(JsonValue const& data)
{
    auto* session = browsing_session();
    if (!session) {
        send_error("export"sv, "The browsing session is no longer available"sv, request_id_from(data));
        return;
    }
    auto encoded = IdentityPolicyConfigurationCodec::encode(session->identity_service().configuration());
    if (encoded.is_error()) {
        send_error("export"sv, encoded.error().string_literal(), request_id_from(data));
        return;
    }
    JsonObject result;
    result.set("json"sv, encoded.release_value());
    if (auto request_id = request_id_from(data); request_id.has_value())
        result.set("requestId"sv, *request_id);
    async_send_message("identityExport"sv, result);
}

void IdentityUI::cancel_remote_configuration(JsonValue const&)
{
    if (!m_remote_policy_state)
        return;
    auto& state = *m_remote_policy_state;
    if (state.operation_serial != NumericLimits<u64>::max())
        ++state.operation_serial;
    state.candidate.clear();
    state.preview_token = 0;
    state.request_active = false;
    if (state.timeout) {
        state.timeout->stop();
        state.timeout.clear();
    }
    if (state.fetch) {
        state.fetch->cancel();
        state.fetch.clear();
    }
    state.session.clear();
    state.endpoint = {};
    state.format = {};
    state.diagnostics.clear();
    state.appended_profile_count = 0;
}

void IdentityUI::fetch_remote_configuration(JsonValue const& data)
{
    cancel_remote_configuration({});
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session) {
        send_error("remote policy preview"sv, "The browsing session is no longer available"sv, request_id);
        return;
    }
    if (!data.is_object()) {
        send_error("remote policy preview"sv, "The endpoint request is invalid"sv, request_id);
        return;
    }
    auto endpoint = data.as_object().get_string("endpoint"sv);
    auto format = data.as_object().get_string("format"sv);
    auto expected_revision = data.as_object().get_integer<u64>("expectedRevision"sv);
    auto draft_generation = data.as_object().get_integer<u64>("draftGeneration"sv);
    if (!request_id.has_value() || !endpoint.has_value() || !format.has_value() || (*format != "native-policy"sv && *format != "ray-preferences"sv)
        || !expected_revision.has_value() || !draft_generation.has_value()
        || *draft_generation > MAX_REMOTE_DRAFT_GENERATION || endpoint->bytes().is_empty() || endpoint->bytes().size() > MAX_REMOTE_ENDPOINT_BYTES) {
        send_error("remote policy preview"sv, "Choose a supported format, enter an HTTP(S) endpoint, and reload the policy before fetching"sv, request_id);
        return;
    }
    auto& service = session->identity_service();
    if (*expected_revision != service.revision()) {
        send_error("remote policy preview"sv, "The identity policy changed; reload it before fetching"sv, request_id, service.revision());
        return;
    }
    auto parsed_url = URL::Parser::basic_parse(endpoint->bytes_as_string_view());
    if (!parsed_url.has_value()) {
        send_error("remote policy preview"sv, "The endpoint URL is invalid"sv, request_id);
        return;
    }
    auto url = parsed_url.release_value();
    if ((url.scheme() != "http"sv && url.scheme() != "https"sv) || !url.username().is_empty() || !url.password().is_empty() || url.fragment().has_value()) {
        send_error("remote policy preview"sv, "Use an HTTP(S) URL without credentials or a fragment"sv, request_id);
        return;
    }

    if (!m_remote_policy_state)
        m_remote_policy_state = make<RemotePolicyState>();
    auto& state = *m_remote_policy_state;
    if (state.operation_serial == NumericLimits<u64>::max()) {
        send_error("remote policy preview"sv, "Reload this page before starting another remote review"sv, request_id);
        return;
    }
    auto serial = ++state.operation_serial;
    state.session = session->make_weak_ptr();
    state.endpoint = *endpoint;
    state.format = *format;
    state.request_id = *request_id;
    state.draft_generation = *draft_generation;
    state.expected_revision = *expected_revision;
    state.request_active = true;

    Customization::NetworkFetch::Request request;
    request.is_private = session->is_private();
    request.url = move(url);
    request.body_limit = IdentityPolicyConfigurationCodec::maximum_document_bytes;
    request.include_credentials = false;
    auto weak_this = Weakable<IdentityUI>::make_weak_ptr<IdentityUI>();
    auto fetch = Customization::NetworkFetch::start(move(request), {}, [weak_this, serial](auto result) mutable {
        auto self = weak_this.strong_ref();
        if (!self)
            return;
        auto& ui = *self;
        if (!ui.m_remote_policy_state)
            return;
        auto& state = *ui.m_remote_policy_state;
        if (!state.request_active || state.operation_serial != serial)
            return;
        state.request_active = false;
        if (state.timeout) {
            state.timeout->stop();
            state.timeout.clear();
        }
        state.fetch.clear();
        auto* session = ui.browsing_session();
        if (!session || !state.session || state.session.ptr() != session) {
            ui.cancel_remote_configuration({});
            return;
        }
        auto& service = session->identity_service();
        if (service.revision() != state.expected_revision) {
            auto request_id = state.request_id;
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, "The identity policy changed while the endpoint was loading; fetch again"sv, request_id, service.revision());
            return;
        }
        if (result.error.has_value()) {
            auto request_id = state.request_id;
            auto message = *result.error;
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, message, request_id);
            return;
        }
        if (result.is_redirect()) {
            auto request_id = state.request_id;
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, "The endpoint redirected; redirects are not followed for policy review"sv, request_id);
            return;
        }
        if (result.body_limit_exceeded || !result.status.has_value() || *result.status < 200 || *result.status >= 300) {
            auto request_id = state.request_id;
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, result.body_limit_exceeded ? "The endpoint response exceeds the 8 MiB policy limit"sv : "The endpoint did not return a successful HTTP response"sv, request_id);
            return;
        }
        auto body = String::from_utf8(StringView { result.body.bytes() });
        if (body.is_error()) {
            auto request_id = state.request_id;
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, "The endpoint response is not valid UTF-8"sv, request_id);
            return;
        }
        auto remote_format = state.format == "ray-preferences"sv ? IdentityRemotePolicyFormat::RayPreferences : IdentityRemotePolicyFormat::NativePolicy;
        auto converted = Identity::IdentityService::preview_remote_policy(remote_format, body.value(), service.configuration());
        if (converted.is_error()) {
            auto request_id = state.request_id;
            auto message = converted.error().string_literal();
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, message, request_id);
            return;
        }
        auto remote_preview = converted.release_value();
        auto accepted = move(remote_preview.proposed_configuration);
        state.diagnostics = move(remote_preview.diagnostics);
        state.appended_profile_count = remote_preview.appended_profile_count;
        auto has_changes = remote_preview.has_changes;
        auto encoded_candidate = IdentityPolicyConfigurationCodec::encode(accepted);
        if (encoded_candidate.is_error()) {
            auto request_id = state.request_id;
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, "The complete proposed identity policy could not be encoded"sv, request_id);
            return;
        }
        auto proposed_configuration = JsonValue::from_string(encoded_candidate.value());
        if (proposed_configuration.is_error()) {
            auto request_id = state.request_id;
            ui.cancel_remote_configuration({});
            ui.send_error("remote policy preview"sv, "The complete proposed identity policy could not be displayed"sv, request_id);
            return;
        }
        if (has_changes)
            state.preview_token = serial;
        JsonObject preview;
        preview.set("requestId"sv, state.request_id);
        preview.set("draftGeneration"sv, state.draft_generation);
        preview.set("revision"sv, state.expected_revision);
        preview.set("endpoint"sv, state.endpoint);
        preview.set("format"sv, state.format);
        if (has_changes)
            preview.set("token"sv, state.preview_token);
        preview.set("hasChanges"sv, has_changes);
        preview.set("profileCount"sv, accepted.profiles.size());
        preview.set("ruleCount"sv, accepted.site_rules.size());
        preview.set("proposedConfiguration"sv, proposed_configuration.release_value());
        StringView selector_mode = "structured"sv;
        switch (accepted.selector_mode) {
        case IdentitySelectorMode::Structured:
            selector_mode = "structured"sv;
            break;
        case IdentitySelectorMode::Blacklist:
            selector_mode = "blacklist"sv;
            break;
        case IdentitySelectorMode::Whitelist:
            selector_mode = "whitelist"sv;
            break;
        case IdentitySelectorMode::Custom:
            selector_mode = "custom"sv;
            break;
        }
        preview.set("selectorMode"sv, selector_mode);
        preview.set("customPoolCount"sv, accepted.custom_pools.size());
        preview.set("protectedKeywordCount"sv, accepted.protected_url_keywords.size());
        preview.set("appendedProfileCount"sv, state.appended_profile_count);
        JsonArray diagnostics;
        for (auto const& diagnostic : state.diagnostics) {
            JsonObject item;
            item.set("path"sv, diagnostic.path);
            item.set("message"sv, diagnostic.message);
            diagnostics.must_append(move(item));
        }
        preview.set("diagnostics"sv, move(diagnostics));
        String default_label = "Browser default (native identity)"_string;
        if (accepted.default_profile_id.has_value()) {
            if (auto profile = accepted.profiles.first_matching([&](auto const& item) { return item.id == *accepted.default_profile_id; }); profile.has_value())
                default_label = profile->label;
        }
        preview.set("defaultLabel"sv, default_label);
        if (has_changes)
            state.candidate = move(accepted);
        else
            ui.cancel_remote_configuration({});
        ui.async_send_message("identityRemotePreview"sv, preview);
    });
    if (fetch.is_error()) {
        auto current_request_id = state.request_id;
        cancel_remote_configuration({});
        send_error("remote policy preview"sv, fetch.error().string_literal(), current_request_id);
        return;
    }
    state.fetch = fetch.release_value();
    state.timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(30), [weak_this, serial] {
        auto self = weak_this.strong_ref();
        if (!self || !self->m_remote_policy_state)
            return;
        auto& ui = *self;
        auto& state = *ui.m_remote_policy_state;
        if (!state.request_active || state.operation_serial != serial)
            return;
        auto request_id = state.request_id;
        ui.cancel_remote_configuration({});
        ui.send_error("remote policy preview"sv, "The endpoint request timed out"sv, request_id);
    });
    state.timeout->start();
}

void IdentityUI::save_remote_source_settings(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session || !data.is_object()) {
        send_error("save remote source"sv, "The remote source settings request is invalid"sv, request_id);
        return;
    }
    auto const& object = data.as_object();
    auto endpoint = object.get_string("endpoint"sv);
    auto format = object.get_string("format"sv);
    auto automatic = object.get_bool("automaticRefresh"sv);
    auto generation = object.get_integer<u64>("generation"sv);
    if (!request_id.has_value() || !endpoint.has_value() || !format.has_value() || !automatic.has_value() || !generation.has_value()) {
        send_error("save remote source"sv, "The remote source settings are incomplete"sv, request_id);
        return;
    }
    IdentityRemoteSourceSettings settings;
    settings.endpoint = endpoint.release_value();
    if (*format == "native-policy"sv)
        settings.format = IdentityRemotePolicyFormat::NativePolicy;
    else if (*format == "ray-preferences"sv)
        settings.format = IdentityRemotePolicyFormat::RayPreferences;
    else {
        send_error("save remote source"sv, "Choose a supported remote source format"sv, request_id);
        return;
    }
    settings.automatic_refresh = *automatic;
    if (auto result = Application::the().save_identity_remote_source_settings(*session, move(settings), *generation); result.is_error()) {
        auto message = MUST(String::formatted("Unable to save remote source settings: {}", result.error()));
        send_error("save remote source"sv, message, request_id);
        return;
    }
    send_state(tab_id_from(data), request_id);
}

void IdentityUI::apply_remote_configuration(JsonValue const& data)
{
    auto request_id = request_id_from(data);
    auto* session = browsing_session();
    if (!session || !m_remote_policy_state || !m_remote_policy_state->candidate.has_value()) {
        send_error("remote policy apply"sv, "Fetch and review a policy before applying it"sv, request_id);
        return;
    }
    if (!data.is_object()) {
        send_error("remote policy apply"sv, "The review request is invalid"sv, request_id);
        return;
    }
    auto& state = *m_remote_policy_state;
    auto const& object = data.as_object();
    auto token = object.get_integer<u64>("token"sv);
    auto expected_revision = object.get_integer<u64>("expectedRevision"sv);
    auto draft_generation = object.get_integer<u64>("draftGeneration"sv);
    auto endpoint = object.get_string("endpoint"sv);
    auto format = object.get_string("format"sv);
    if (!request_id.has_value() || !token.has_value() || !expected_revision.has_value() || !draft_generation.has_value() || !endpoint.has_value() || !format.has_value()
        || *token != state.preview_token || *expected_revision != state.expected_revision || *draft_generation != state.draft_generation
        || *endpoint != state.endpoint || *format != state.format || !state.session || state.session.ptr() != session) {
        send_error("remote policy apply"sv, "This remote review is stale; fetch the policy again"sv, request_id);
        return;
    }
    auto& service = session->identity_service();
    if (service.revision() != state.expected_revision) {
        auto current_revision = service.revision();
        cancel_remote_configuration({});
        send_error("remote policy apply"sv, "The identity policy changed after preview; fetch it again"sv, request_id, current_revision);
        return;
    }
    auto candidate = state.candidate.release_value();
    cancel_remote_configuration({});
    if (auto result = service.replace_configuration(move(candidate), *expected_revision); result.is_error()) {
        auto is_stale = *expected_revision != service.revision();
        send_error("remote policy apply"sv, result.error().string_literal(), request_id, is_stale ? Optional<u64> { service.revision() } : Optional<u64> {});
        return;
    }
    send_state(tab_id_from(data), request_id);
}

}
