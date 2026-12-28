/*
 * Copyright (c) 2025-2026, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/CharacterTypes.h>
#include <AK/JsonArray.h>
#include <AK/Platform.h>
#include <AK/StringBuilder.h>
#include <AK/Utf16String.h>
#include <cmath>
#include <LibCore/BrowserVersion.h>
#include <LibCore/EventLoop.h>
#include <LibCore/GeolocationProvider.h>
#include <LibCore/Promise.h>
#include <LibCore/TimeZone.h>
#include <LibRequests/RequestControlClient.h>
#include <LibURL/Parser.h>
#include <LibUnicode/TimeZone.h>
#include <LibWebCommon/Appearance/EmojiPack.h>
#include <LibWebCommon/Appearance/PageAppearance.h>
#include <LibWebCommon/HTML/AutoplayPolicy.h>
#include <LibWebCommon/Interaction/BrowserCommandCatalog.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/Application.h>
#include <LibWebView/AuthenticatorManager.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/ContentBlockingLog.h>
#include <LibWebView/CrashReport.h>
#include <LibWebView/CrashReportStore.h>
#include <LibWebView/DefaultBrowser.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/SearchEngine.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/SettingsUI.h>

namespace WebView {

static JsonValue merge_settings_group(JsonValue const& root_settings, StringView key, JsonValue const& changes)
{
    JsonObject merged;
    if (root_settings.is_object()) {
        if (auto current = root_settings.as_object().get_object(key); current.has_value())
            merged = current.value();
    }
    if (changes.is_object())
        changes.as_object().for_each_member([&](auto const& name, JsonValue const& value) { merged.set(name, value); });
    return JsonValue { move(merged) };
}


static JsonValue deep_merge_json_objects(JsonValue const& current, JsonValue const& changes, size_t depth = 0)
{
    if (!current.is_object() || !changes.is_object() || depth >= 16)
        return changes;

    JsonObject merged = current.as_object();
    changes.as_object().for_each_member([&](auto const& name, JsonValue const& value) {
        auto previous = merged.get(name);
        if (previous.has_value() && previous->is_object() && value.is_object())
            merged.set(name, deep_merge_json_objects(*previous, value, depth + 1));
        else
            merged.set(name, value);
    });
    return JsonValue { move(merged) };
}

static JsonObject force_dark_operation_request(StringView operation)
{
    JsonObject request;
    request.set("operation"sv, operation);
    return request;
}

static ErrorOr<JsonObject> force_dark_site_evaluation_request(JsonValue const& data)
{
    if (!data.is_object())
        return Error::from_string_literal("Invalid site appearance request");

    auto const& input = data.as_object();
    auto raw_url = input.get_string("url"sv);
    if (!raw_url.has_value() || raw_url->is_empty() || raw_url->bytes().size() > 8192)
        return Error::from_string_literal("Enter a valid HTTP or HTTPS site URL");
    auto target_url = URL::Parser::basic_parse(*raw_url);
    if (!target_url.has_value() || (target_url->scheme() != "http"sv && target_url->scheme() != "https"sv))
        return Error::from_string_literal("Enter a valid HTTP or HTTPS site URL");

    auto raw_top_url = input.get_string("topURL"sv).value_or(*raw_url);
    if (raw_top_url.is_empty() || raw_top_url.bytes().size() > 8192)
        return Error::from_string_literal("The top-level site URL is invalid");
    auto top_url = URL::Parser::basic_parse(raw_top_url);
    if (!top_url.has_value() || (top_url->scheme() != "http"sv && top_url->scheme() != "https"sv))
        return Error::from_string_literal("The top-level site URL is invalid");

    bool is_top_frame = true;
    if (input.has("isTopFrame"sv)) {
        auto requested_frame = input.get_bool("isTopFrame"sv);
        if (!requested_frame.has_value())
            return Error::from_string_literal("isTopFrame must be a boolean");
        is_top_frame = *requested_frame;
    }

    auto status = Application::the().force_dark_data_status();
    auto data_revision = status.get_string("dataRevision"sv);
    if (!data_revision.has_value() || data_revision->is_empty())
        return Error::from_string_literal("Force Dark compatibility data is not available");

    auto content = Application::settings().content_settings();
    auto host = host_for_settings(*top_url);
    auto host_override = content.force_dark_per_host.get(host);

    auto now = UnixDateTime::now();
    auto zone = Core::TimeZone::current_time_zone();
    auto offset = Unicode::time_zone_offset(zone.utf16_view(), now);
    i64 offset_minutes = offset.has_value() ? offset->offset.to_seconds() / 60 : 0;
    auto local_seconds = now.milliseconds_since_epoch() / 1000 + offset_minutes * 60;
    auto local_minutes = ((local_seconds / 60) % (24 * 60) + (24 * 60)) % (24 * 60);

    JsonObject request = force_dark_operation_request("evaluate"sv);
    request.set("dataId"sv, *data_revision);
    request.set("options"sv, content.force_dark_options);
    request.set("url"sv, *raw_url);
    request.set("topURL"sv, raw_top_url);
    request.set("isTopFrame"sv, is_top_frame);
    request.set("enabled"sv, content.enable_force_dark);
    request.set("hostOverride"sv, host_override.has_value() ? JsonValue { *host_override } : JsonValue {});
    request.set("systemDark"sv, Application::the().system_prefers_dark());
    request.set("localMinutes"sv, static_cast<u64>(local_minutes));
    request.set("utcMillis"sv, max<i64>(0, now.milliseconds_since_epoch()));
    request.set("timezoneOffsetMinutes"sv, offset_minutes);
    return request;
}

static ErrorOr<String> force_dark_standalone_stylesheet(JsonObject const& evaluation)
{
    auto stylesheet = evaluation.get_string("stylesheet"sv);
    auto filters = evaluation.get_array("svgFilters"sv);
    if (!stylesheet.has_value() || !filters.has_value())
        return Error::from_string_literal("The appearance policy returned an incomplete stylesheet");
    if (stylesheet->bytes().size() > 128 * KiB)
        return Error::from_string_literal("The generated stylesheet exceeds the size limit");
    if (filters->is_empty())
        return *stylesheet;
    if (filters->size() > 2)
        return Error::from_string_literal("The appearance policy returned too many SVG filters");

    StringBuilder svg;
    svg.append("<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\">"sv);
    Vector<String> filter_ids;
    for (auto const& filter_value : filters->values()) {
        if (!filter_value.is_object())
            return Error::from_string_literal("The appearance policy returned an invalid SVG filter");
        auto id = filter_value.as_object().get_string("id"sv);
        auto matrix = filter_value.as_object().get_array("matrix"sv);
        if (!id.has_value() || id->is_empty() || id->bytes().size() > 80 || !matrix.has_value() || matrix->size() != 20)
            return Error::from_string_literal("The appearance policy returned an invalid SVG filter");
        for (auto byte : id->bytes()) {
            if (!((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '-'))
                return Error::from_string_literal("The appearance policy returned an invalid SVG filter identifier");
        }
        svg.append("<filter id=\""sv);
        svg.append(*id);
        svg.append("\" color-interpolation-filters=\"sRGB\"><feColorMatrix type=\"matrix\" values=\""sv);
        bool first = true;
        for (auto const& coefficient : matrix->values()) {
            auto numeric_coefficient = coefficient.get_number_with_precision_loss<double>();
            if (!numeric_coefficient.has_value() || !std::isfinite(*numeric_coefficient) || *numeric_coefficient < -32 || *numeric_coefficient > 32)
                return Error::from_string_literal("The appearance policy returned an invalid SVG matrix");
            if (!first)
                svg.append(' ');
            svg.append(MUST(String::formatted("{}", *numeric_coefficient)));
            first = false;
        }
        svg.append("\"/></filter>"sv);
        filter_ids.append(*id);
    }
    svg.append("</svg>"sv);
    auto svg_text = TRY(svg.to_string());
    auto encoded_svg = TRY(encode_base64(svg_text.bytes()));
    auto data_uri = MUST(String::formatted("data:image/svg+xml;base64,{}", encoded_svg));

    String exported = *stylesheet;
    for (auto const& id : filter_ids) {
        auto old_reference = MUST(String::formatted("url(#{})", id));
        auto new_reference = MUST(String::formatted("url(\"{}#{}\")", data_uri, id));
        exported = TRY(exported.replace(old_reference, new_reference, ReplaceMode::All));
    }
    if (exported.bytes().size() > 256 * KiB)
        return Error::from_string_literal("The self-contained stylesheet exceeds the size limit");
    return exported;
}

static JsonObject normalize_force_dark_options_result(JsonObject const& options)
{
    auto request = force_dark_operation_request("normalize"sv);
    request.set("options"sv, options);
    auto result = Web::Appearance::process(JsonValue { move(request) });
    if (result.is_error() || !result.value().is_object()) {
        JsonObject error;
        error.set("ok"sv, false);
        error.set("error"sv, "The common appearance policy could not normalize these options"sv);
        return error;
    }
    return result.value().as_object();
}

static Optional<String> force_dark_request_id(JsonValue const& data)
{
    if (!data.is_object())
        return {};
    auto request_id = data.as_object().get_string("requestId"sv);
    if (!request_id.has_value() || request_id->is_empty() || request_id->bytes().size() > 128)
        return {};
    return *request_id;
}

static void set_force_dark_request_id(JsonObject& response, JsonValue const& data)
{
    if (auto request_id = force_dark_request_id(data); request_id.has_value())
        response.set("requestId"sv, *request_id);
}

static void set_force_dark_error(JsonObject& response, StringView message)
{
    response.set("ok"sv, false);
    response.set("error"sv, message);
}

static void copy_force_dark_validation_error(JsonObject& target, JsonObject const& validation)
{
    if (auto error = validation.get_string("error"sv); error.has_value())
        set_force_dark_error(target, error->bytes_as_string_view());
    else
        set_force_dark_error(target, "Invalid force-dark options"sv);
    if (auto diagnostics = validation.get_array("diagnostics"sv); diagnostics.has_value())
        target.set("diagnostics"sv, *diagnostics);
}

static StringView config_variable_type_to_string(JsonValue::Type type)
{
    switch (type) {
    case JsonValue::Type::Null:
        return "null"sv;
    case JsonValue::Type::Bool:
        return "boolean"sv;
    case JsonValue::Type::Number:
        return "number"sv;
    case JsonValue::Type::String:
        return "string"sv;
    case JsonValue::Type::Array:
        return "array"sv;
    case JsonValue::Type::Object:
        return "object"sv;
    }

    VERIFY_NOT_REACHED();
}

static bool should_show_config_variable(ConfigVariableID id)
{
#if !defined(AK_OS_ANDROID)
    // The Android Debug menu is optional. Also expose the switch in the full settings editor there.
    if (id == ConfigVariableID::ShowTabPerformanceMonitor)
        return false;
#endif
    if (id == ConfigVariableID::ShowFeedbackButton)
        return !BROWSER_IS_FINAL_RELEASE;
    if (id == ConfigVariableID::UseClientSideWindowDecorations)
        return Application::the().supports_client_side_window_decorations();
    if (id == ConfigVariableID::VerticalTabsHoverExpandDelay || id == ConfigVariableID::VerticalTabsHoverExpandAnimationDuration)
        return Application::the().supports_vertical_tabs();
    return true;
}

SettingsUISitePermissionsObserver::SettingsUISitePermissionsObserver(SettingsUI& settings_ui)
    : m_settings_ui(settings_ui)
    , m_manager(*Application::default_session().permission_manager)
{
    m_manager->register_observer(*this);
}

// The settings page can outlive the browsing session at shutdown.
SettingsUISitePermissionsObserver::~SettingsUISitePermissionsObserver()
{
    if (auto* manager = m_manager.ptr())
        manager->unregister_observer(*this);
}

void SettingsUISitePermissionsObserver::permissions_changed(PermissionManager const&)
{
    m_settings_ui.broadcast_settings_change();
}

void SettingsUI::register_interfaces()
{
    m_site_permissions_observer = make<SettingsUISitePermissionsObserver>(*this);

    if (host() == "settings"sv) {
        register_interface("importBrowserData"sv, [this](auto const&) {
            if (!has_client())
                return;
            auto page = client().page(page_id());
            if (page && page->view().is_private() == IsPrivate::No && page->view().on_request_browser_import)
                page->view().on_request_browser_import();
        });
    }

    register_interface("loadFeatures"sv, [this](auto const&) {
        load_features();
    });
    register_interface("loadCurrentSettings"sv, [this](auto const&) {
        load_current_settings();
    });
    register_interface("refreshSettings"sv, [this](auto const&) {
        broadcast_settings_change();
    });
    register_interface("loadAvailableEngines"sv, [this](auto const&) {
        load_available_engines();
    });
    register_interface("loadBrowserCommands"sv, [this](auto const&) {
        JsonArray commands;
        for (auto const& command : Web::Interaction::browser_command_catalog()) {
            JsonObject row;
            row.set("id"sv, command.id);
            row.set("label"sv, command.label);
            row.set("category"sv, command.category);
            row.set("description"sv, command.description);
            JsonArray contexts;
            auto add_context = [&](Web::Interaction::BrowserCommandContext bit, StringView name) {
                if (command.required_contexts & bit)
                    contexts.must_append(name);
            };
            add_context(Web::Interaction::BrowserCommandWindow, "window"sv);
            add_context(Web::Interaction::BrowserCommandActiveTab, "active-tab"sv);
            add_context(Web::Interaction::BrowserCommandHoveredLink, "hovered-link"sv);
            add_context(Web::Interaction::BrowserCommandSelectedText, "selected-text"sv);
            add_context(Web::Interaction::BrowserCommandSiteHost, "site-host"sv);
            add_context(Web::Interaction::BrowserCommandBookmarkItem, "bookmark-item"sv);
            add_context(Web::Interaction::BrowserCommandImage, "image"sv);
            add_context(Web::Interaction::BrowserCommandMedia, "media"sv);
            add_context(Web::Interaction::BrowserCommandDebugTools, "debug-tools"sv);
            add_context(Web::Interaction::BrowserCommandStack, "stack"sv);
            row.set("contexts"sv, move(contexts));
            commands.must_append(move(row));
        }
        JsonObject response;
        response.set("commands"sv, move(commands));
        async_send_message("browserCommands"sv, move(response));
    });

    register_interface("setTabSettings"sv, [this](auto const& data) {
        set_tab_settings(data);
    });
    register_interface("setStartupSettings"sv, [](auto const& data) {
        if (!data.is_object())
            return;
        auto& settings = Application::settings();
        auto current = settings.serialize_json();
        auto merged = merge_settings_group(current, "startup"sv, data);
        auto startup = Settings::parse_startup_settings(merged, settings.startup_settings());
        settings.set_startup_settings(move(startup));
    });
    register_interface("setGestureSettings"sv, [this](auto const& data) {
        set_gesture_settings(data);
    });
    register_interface("setMouseSettings"sv, [this](auto const& data) {
        set_mouse_settings(data);
    });
    register_interface("setSearchEngineSettings"sv, [this](auto const& data) {
        set_search_engine_settings(data);
    });
    register_interface("setContentBlockerEnabled"sv, [this](auto const& data) {
        set_content_blocker_enabled(data);
    });
    register_interface("setContentBlockerPreferences"sv, [this](auto const& data) {
        ErrorOr<void> result = data.is_object()
            ? Application::settings().set_content_blocker_preferences(data.as_object())
            : Error::from_string_literal("Content blocking preferences must be an object");
        JsonObject event;
        event.set("success"sv, !result.is_error());
        if (result.is_error()) {
            event.set("message"sv, MUST(String::formatted("Could not save protection settings: {}", result.error())));
            load_current_settings();
        } else {
            event.set("message"sv, "Protection settings saved. Reload open pages to apply all changes."sv);
        }
        async_send_message("contentBlockerPreferencesResult"sv, move(event));
    });
    register_interface("setContentBlockerSocialEmbedTag"sv, [this](auto const& data) {
        set_content_blocker_social_embed_tag(data);
    });
    register_interface("setContentBlockerEnabledForSite"sv, [this](auto const& data) {
        set_content_blocker_enabled_for_site(data);
    });
    register_interface("setContentBlockerListEnabled"sv, [this](auto const& data) {
        set_content_blocker_list_enabled(data);
    });
    register_interface("setFilterListUpdatesEnabled"sv, [this](auto const& data) {
        set_filter_list_updates_enabled(data);
    });
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    register_interface("setUpdateChecksEnabled"sv, [this](auto const& data) {
        set_update_checks_enabled(data);
    });
#endif
    register_interface("setAppearance"sv, [this](auto const& data) {
        set_appearance(data);
    });
    register_interface("makeDefaultBrowser"sv, [this](auto const& data) {
        make_default_browser(data);
    });

    if (host() == "welcome"sv) {
        register_interface("setWelcomeForceDark"sv, [](auto const& data) {
            if (!data.is_bool())
                return;
            auto& settings = Application::settings();
            auto content = settings.content_settings();
            content.enable_force_dark = data.as_bool();
            settings.set_content_settings(move(content));
        });
        register_interface("completeFirstRun"sv, [this](auto const& data) {
            complete_first_run(data);
        });
        return;
    }

    register_interface("loadCrashReportsWaiting"sv, [this](auto const&) {
        crash_reports_changed();
    });
    register_interface("showCrashReports"sv, [this](auto const&) {
        if (!CrashReport::is_supported()) {
            async_send_message("crashReportsStatus"sv, "Crash reporting is not available on this platform yet."_string);
            return;
        }
        auto result = CrashReportStore::the().show_directory();
        async_send_message("crashReportsStatus"sv, result.is_error() ? "Could not open the crash reports folder."_string : String {});
    });

    register_interface("setNewTabPageURL"sv, [this](auto const& data) {
        set_new_tab_page_url(data);
    });
    register_interface("setRestorePreviousSession"sv, [this](auto const& data) {
        set_restore_previous_session(data);
    });
    register_interface("setLanguages"sv, [this](auto const& data) {
        set_languages(data);
    });
    register_interface("resetHostSetting"sv, [this](auto const& data) {
        reset_host_setting(data);
    });
#if defined(AK_OS_ANDROID)
    // The Android editor runs in a temporary Hub. Update one host in its draft
    // without replacing other settings or importing a stale content snapshot.
    register_interface("setAndroidSiteAppearance"sv, [](JsonValue const& data) {
        if (!data.is_object())
            return;
        auto const& input = data.as_object();
        auto origin = input.get_string("origin"sv);
        if (!origin.has_value() || origin->bytes().size() > 512)
            return;
        auto url = URL::Parser::basic_parse(*origin);
        if (!url.has_value() || url->scheme() != "https"sv || url->includes_credentials()
            || url->query().has_value() || url->fragment().has_value() || url->serialize_path() != "/"sv)
            return;
        auto host = host_for_settings(*url);
        if (host.is_empty() || host.bytes().size() > 255)
            return;
        auto& settings = Application::settings();
        auto setting = input.get_string("setting"sv);
        if (setting == "force-dark"sv) {
            if (auto enabled = input.get_bool("enabled"sv); enabled.has_value())
                settings.set_force_dark_for_host(host, *enabled);
        } else if (setting == "zoom"sv) {
            auto percent = input.get_integer<i32>("percent"sv);
            if (percent.has_value() && *percent >= 50 && *percent <= 300)
                settings.set_zoom_for_host(host, *percent / 100.0);
        }
    });
#endif
    register_interface("setContentSettings"sv, [this](auto const& data) {
        set_content_settings(data);
    });
    register_interface("setForceDarkOptions"sv, [this](auto const& data) {
        set_force_dark_options(data);
    });
    register_interface("resetForceDarkOptions"sv, [this](auto const& data) {
        reset_force_dark_options(data);
    });
    register_interface("setForceDarkLocalFixes"sv, [this](auto const& data) {
        set_force_dark_local_fixes(data);
    });
    register_interface("importForceDarkSettings"sv, [this](auto const& data) {
        import_force_dark_settings(data);
    });
    register_interface("applyForceDarkImport"sv, [this](auto const& data) {
        apply_force_dark_import(data);
    });
    register_interface("exportForceDarkSettings"sv, [this](auto const& data) {
        export_force_dark_settings(data);
    });
    register_interface("evaluateForceDarkSite"sv, [this](auto const& data) {
        evaluate_force_dark_site(data);
    });
    register_interface("exportForceDarkStylesheet"sv, [this](auto const& data) {
        export_force_dark_stylesheet(data);
    });
    register_interface("updateForceDarkData"sv, [this](auto const& data) { update_force_dark_data(data); });
    register_interface("resetForceDarkData"sv, [this](auto const& data) { reset_force_dark_data(data); });
    register_interface("setBrowsingBehavior"sv, [this](auto const& data) {
        set_browsing_behavior(data);
    });
    register_interface("setConfigVariable"sv, [this](auto const& data) {
        set_config_variable(data);
    });

    register_interface("addCustomSearchEngine"sv, [this](auto const& data) {
        add_custom_search_engine(data);
    });
    register_interface("removeCustomSearchEngine"sv, [this](auto const& data) {
        remove_custom_search_engine(data);
    });
    register_interface("moveCustomSearchEngine"sv, [this](auto const& data) {
        move_custom_search_engine(data);
    });
    register_interface("updateCustomSearchEngine"sv, [this](auto const& data) {
        update_custom_search_engine(data);
    });
    register_interface("updateBuiltinSearchEngine"sv, [this](auto const& data) {
        update_builtin_search_engine(data);
    });
    register_interface("setBuiltinSearchEngineEnabled"sv, [this](auto const& data) {
        set_builtin_search_engine_enabled(data);
    });
    register_interface("removeBuiltinSearchEngine"sv, [this](auto const& data) {
        remove_builtin_search_engine(data);
    });
    register_interface("resetSearchEngines"sv, [this](auto const& data) {
        reset_search_engines(data);
    });

    register_interface("loadForciblyEnabledSiteSettings"sv, [this](auto const&) {
        load_forcibly_enabled_site_settings();
    });
    register_interface("setSiteSettingPolicy"sv, [this](auto const& data) {
        set_site_setting_policy(data);
    });
    register_interface("addSiteSettingFilter"sv, [this](auto const& data) {
        add_site_setting_filter(data);
    });
    register_interface("removeSiteSettingFilter"sv, [this](auto const& data) {
        remove_site_setting_filter(data);
    });
    register_interface("removeAllSiteSettingFilters"sv, [this](auto const& data) {
        remove_all_site_setting_filters(data);
    });

    register_interface("estimateBrowsingDataSizes"sv, [this](auto const& data) {
        estimate_browsing_data_sizes(data);
    });
    register_interface("clearBrowsingData"sv, [this](auto const& data) {
        clear_browsing_data(data);
    });
    register_interface("loadPasskeys"sv, [this](auto const&) {
        load_passkeys();
    });
    register_interface("removePasskey"sv, [this](auto const& data) {
        remove_passkey(data);
    });
    register_interface("setGlobalPrivacyControl"sv, [this](auto const& data) {
        set_global_privacy_control(data);
    });
    register_interface("setCrashReportSending"sv, [this](auto const& data) {
        set_crash_report_sending(data);
    });

    register_interface("setServicesNetworkAccessEnabled"sv, [this](auto const& data) {
        set_services_network_access_enabled(data);
    });
    register_interface("updateContentBlockerLists"sv, [this](auto const& data) {
        update_content_blocker_lists(data);
    });
    register_interface("addCustomContentBlockerSubscription"sv, [this](auto const& data) {
        add_custom_content_blocker_subscription(data);
    });
    register_interface("removeContentBlockerList"sv, [this](auto const& data) {
        remove_content_blocker_list(data);
    });
    register_interface("importLocalContentBlockerList"sv, [this](auto const& data) {
        import_local_content_blocker_list(data);
    });
    register_interface("setCustomContentBlockerFilters"sv, [this](auto const& data) {
        set_custom_content_blocker_filters(data);
    });
    register_interface("setDynamicContentBlockingRules"sv, [this](auto const& data) {
        set_dynamic_content_blocking_rules(data);
    });
    register_interface("loadContentBlockingLog"sv, [this](auto const& data) {
        load_content_blocking_log(data);
    });
    register_interface("previewDynamicRuleFromContentBlockingLog"sv, [this](auto const& data) {
        preview_dynamic_rule_from_content_blocking_log(data);
    });
    register_interface("createDynamicRuleFromContentBlockingLog"sv, [this](auto const& data) {
        create_dynamic_rule_from_content_blocking_log(data);
    });
    register_interface("revertTemporaryDynamicRule"sv, [this](auto const& data) {
        revert_temporary_dynamic_rule(data);
    });
    register_interface("setContentBlockingLogEnabled"sv, [this](auto const& data) {
        set_content_blocking_log_enabled(data);
    });
    register_interface("clearContentBlockingLog"sv, [this](auto const& data) {
        clear_content_blocking_log(data);
    });

    register_interface("setDNSSettings"sv, [this](auto const& data) {
        set_dns_settings(data);
    });
    register_interface("setDNSExceptions"sv, [](auto const& data) {
        Application::settings().set_dns_exceptions(Settings::parse_dns_exceptions(data));
    });
    register_interface("detectDNSServer"sv, [this](auto const& data) {
        detect_dns_server(data);
    });
}

void SettingsUI::load_features()
{
    auto& application = Application::the();

    JsonObject features;
    if (host() == "settings"sv && has_client()) {
        if (auto page = client().page(page_id()); page && page->view().is_private() == IsPrivate::No && page->view().on_request_browser_import)
            features.set("browserImport"sv, true);
    }
    features.set("menuBar"_string, application.supports_system_menu_bar());
    features.set("macWindowControlsByDefault"_string, Appearance::default_mac_window_controls);
    features.set("primaryPaste"_string, application.supports_clipboard_type(Application::ClipboardType::Selection));
    features.set("verticalTabs"_string, application.supports_vertical_tabs());
    features.set("geolocation"_string, Core::GeolocationProvider::is_available());
    if (host() == "welcome"sv)
        features.set("bundledEmojiPack"sv, !Web::Appearance::bundled_emoji_pack_image(0).is_empty());

    async_send_message("loadFeatures"sv, move(features));
}

JsonObject SettingsUI::serialize_settings() const
{
    auto settings_json = Application::settings().serialize_json();
    auto settings = move(settings_json.as_object());

    settings.set("defaultNewTabPageURL"sv, Settings::default_new_tab_page_url().serialize());
    settings.set("upscalingMask"sv, Application::the().upscaling_mask());
    settings.set("saveFailed"sv, Application::settings().last_save_failed());

    switch (Application::the().default_browser().status()) {
    case DefaultBrowserStatus::Unknown:
        break;
    case DefaultBrowserStatus::Unavailable:
        settings.set("defaultBrowser"sv, "unavailable"_string);
        break;
    case DefaultBrowserStatus::NotDefault:
        settings.set("defaultBrowser"sv, "not-default"_string);
        break;
    case DefaultBrowserStatus::Default:
        settings.set("defaultBrowser"sv, "default"_string);
        break;
    }

    // The sites the user allowed or blocked, for each permission.
    JsonObject site_settings;
    site_settings.set("autoplay"sv, settings.get("autoplay"sv).value());
    for (auto name : Web::Permissions::PERMISSION_NAMES) {
        JsonArray sites;
        for (auto const& site : Application::default_session().permission_manager->site_decisions(name)) {
            JsonObject entry;
            entry.set("filter"sv, site.origin.serialize());
            switch (site.decision) {
            case PermissionDecision::Allow:
                entry.set("policy"sv, "allow"_string);
                break;
            case PermissionDecision::AllowOnce:
                entry.set("policy"sv, "allow-once"_string);
                break;
            case PermissionDecision::Block:
                entry.set("policy"sv, "block"_string);
                break;
            }
            sites.must_append(move(entry));
        }

        JsonObject setting;
        setting.set("policy"sv, Application::settings().permission_policy(name) == PermissionPolicy::Block ? "block"sv : "ask"sv);
        setting.set("siteFilters"sv, move(sites));
        site_settings.set(Web::Permissions::to_string(name), move(setting));
    }

    settings.set("siteSettings"sv, move(site_settings));

    settings.set("forceDarkDataStatus"sv, Application::the().force_dark_data_status());

    // This is UI capability data for the font picker, not a persisted browser preference.
    JsonArray available_browser_font_families;
    for (auto const& family : Application::the().available_ui_font_families())
        available_browser_font_families.must_append(family);
    settings.set("availableBrowserFontFamilies"sv, move(available_browser_font_families));

    JsonArray config_variables;
    for (auto const& variable : config_variable_definitions()) {
        if (!should_show_config_variable(variable.id))
            continue;

        JsonObject variable_object;
        variable_object.set("name"sv, variable.name);
        variable_object.set("title"sv, variable.title);
        variable_object.set("description"sv, variable.description);
        variable_object.set("type"sv, config_variable_type_to_string(variable.default_value.type()));
        if (variable.array_element_type.has_value())
            variable_object.set("elementType"sv, config_variable_type_to_string(*variable.array_element_type));
        if (variable.depends_on.has_value())
            variable_object.set("dependsOn"sv, config_variable_definition(*variable.depends_on).name);
        variable_object.set("defaultValue"sv, variable.default_value);
        variable_object.set("value"sv, Application::settings().config_variable(variable.id));

        config_variables.must_append(move(variable_object));
    }

    settings.set("configVariableDefinitions"sv, move(config_variables));

    JsonArray lists;
    for (auto const& list : Application::settings().content_blocker_lists()) {
        JsonObject object;
        object.set("identifier"sv, list.identifier);
        object.set("name"sv, list.name);
        object.set("description"sv, list.description);
        object.set("url"sv, list.url.has_value() ? JsonValue(list.url->serialize()) : JsonValue {});
        object.set("builtIn"sv, list.built_in);
        object.set("languageSpecific"sv, list.language_specific);
        object.set("enabled"sv, list.enabled);
        JsonArray catalog_sources;
        for (auto const& source : list.catalog_sources)
            catalog_sources.must_append(source);
        object.set("catalogSources"sv, move(catalog_sources));
        object.set("recommendedByUpstream"sv, list.recommended_by_upstream);
        auto updated = Application::the().content_blocker_list_last_updated_at(list.identifier);
        object.set("lastUpdatedAt"sv, updated.has_value() ? JsonValue(updated->milliseconds_since_epoch()) : JsonValue {});
        auto update_error = Application::the().content_blocker_list_update_error(list.identifier);
        object.set("lastUpdateError"sv, update_error.has_value() ? JsonValue(update_error.value()) : JsonValue {});
        auto compatibility_warning = Application::the().content_blocker_list_compatibility_warning(list.identifier);
        object.set("compatibilityWarning"sv, compatibility_warning.has_value() ? JsonValue(compatibility_warning.value()) : JsonValue {});
        lists.must_append(move(object));
    }
    settings.set("contentBlockerLists"sv, move(lists));
    settings.set("contentBlockerListUpdateInProgress"sv, Application::the().content_blocker_list_update_in_progress());
    if (auto page = client().page(page_id())) {
        if (auto content_blockers = settings.get_object("contentBlockers"sv); content_blockers.has_value()) {
            content_blockers->set("requestLogEnabled"sv, page->view().session().content_blocking_log().enabled());
            auto procedural_status = Application::the().content_blocker_procedural_cosmetic_status(page->view().session());
            switch (procedural_status) {
            case ContentBlockerProceduralCosmeticStatus::Unknown:
                content_blockers->set("proceduralCosmeticsStatus"sv, "unknown"sv);
                break;
            case ContentBlockerProceduralCosmeticStatus::Updating:
                content_blockers->set("proceduralCosmeticsStatus"sv, "updating"sv);
                break;
            case ContentBlockerProceduralCosmeticStatus::Available:
                content_blockers->set("proceduralCosmeticsStatus"sv, "available"sv);
                break;
            case ContentBlockerProceduralCosmeticStatus::Unavailable:
                content_blockers->set("proceduralCosmeticsStatus"sv, "unavailable"sv);
                break;
            }
        }
    }

    return settings;
}

void SettingsUI::load_current_settings()
{
    m_current_settings = serialize_settings();
    async_send_message("loadSettings"sv, *m_current_settings);
    async_send_message("forceDarkDataStatus"sv, Application::the().force_dark_data_status());
}

void SettingsUI::broadcast_settings_change()
{
    if (!m_current_settings.has_value() || m_settings_change_scheduled)
        return;
    m_settings_change_scheduled = true;

    // Defer to allow the current handler to finish, including any downloads started after changing a setting.
    Core::deferred_invoke([weak_this = make_weak_ptr<SettingsUI>()] {
        auto* self = weak_this.ptr();
        if (!self)
            return;

        auto settings = self->serialize_settings();
        JsonObject changes;

        settings.for_each_member([&](auto const& name, auto const& value) {
            auto previous = self->m_current_settings->get(name);
            if (!previous.has_value() || !previous->equals(value))
                changes.set(name, value);
        });

        self->m_current_settings->for_each_member([&](auto const& name, auto const&) {
            if (!settings.has(name))
                changes.set(name, JsonValue {});
        });
        self->m_current_settings = move(settings);
        self->m_settings_change_scheduled = false;

        if (!changes.is_empty())
            self->async_send_message("loadSettings"sv, changes);
    });
}

void SettingsUI::complete_first_run(JsonValue const&)
{
    auto& settings = Application::settings();

    if (auto result = settings.complete_first_run(); result.is_error()) {
        async_send_message("firstRunError"sv, "Could not save your settings. Please try again."_string);
        return;
    }

    async_send_message("firstRunCompleted"sv, settings.new_tab_page_url().serialize());
}

void SettingsUI::make_default_browser(JsonValue const&)
{
    Application::the().default_browser().make_default([weak_this = make_weak_ptr<SettingsUI>()](MakeDefaultBrowserResult const& result) {
        auto self = weak_this.strong_ref();
        if (!self)
            return;

        if (!result.failed) {
            self->async_send_message("defaultBrowserResult"sv, JsonValue {});
            return;
        }

        auto failure = result.system_message.has_value()
            ? MUST(String::formatted("Could not make Ladybird the default browser. The system reported: {}", *result.system_message))
            : "Could not make Ladybird the default browser. Choose it in your system settings instead."_string;
        self->async_send_message("defaultBrowserResult"sv, move(failure));
    });
}

void SettingsUI::set_new_tab_page_url(JsonValue const& new_tab_page_url)
{
    if (!new_tab_page_url.is_string())
        return;

    auto parsed_new_tab_page_url = URL::Parser::basic_parse(new_tab_page_url.as_string());
    if (!parsed_new_tab_page_url.has_value())
        return;

    Application::settings().set_new_tab_page_url(parsed_new_tab_page_url.release_value());
}

void SettingsUI::set_restore_previous_session(JsonValue const& restore_previous_session)
{
    if (!restore_previous_session.is_bool())
        return;

    Application::settings().set_restore_previous_session(restore_previous_session.as_bool());
}

void SettingsUI::set_languages(JsonValue const& languages)
{
    auto parsed_languages = Settings::parse_json_languages(languages);
    Application::settings().set_languages(move(parsed_languages));
}

void SettingsUI::set_appearance(JsonValue const& appearance)
{
    if (!appearance.is_object())
        return;
    auto current = Application::settings().serialize_json();
    auto merged = merge_settings_group(current, "appearance"sv, appearance);
    auto parsed_appearance = Settings::parse_appearance(merged);
    Application::settings().set_appearance(parsed_appearance);
}

void SettingsUI::set_content_settings(JsonValue const& content_settings)
{
    auto& settings = Application::settings();
    auto parsed_content_settings = Settings::parse_content_settings(content_settings);
    auto const& current_content_settings = settings.content_settings();

    // Host choices change through their own controls, independently of edits to the default.
    parsed_content_settings.zoom_per_host = current_content_settings.zoom_per_host;
    parsed_content_settings.force_dark_per_host = current_content_settings.force_dark_per_host;
    parsed_content_settings.background_only_per_host = current_content_settings.background_only_per_host;
    parsed_content_settings.force_dark_options = current_content_settings.force_dark_options;

    Application::settings().set_content_settings(move(parsed_content_settings));
}

void SettingsUI::set_force_dark_options(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    if (!data.is_object()) {
        set_force_dark_error(response, "Invalid force-dark options request"sv);
        async_send_message("forceDarkOptionsResult"sv, move(response));
        return;
    }

    auto changes = data.as_object().get_object("options"sv);
    if (!changes.has_value()) {
        set_force_dark_error(response, "Force-dark options are missing"sv);
        async_send_message("forceDarkOptionsResult"sv, move(response));
        return;
    }

    auto const& current = Application::settings().content_settings().force_dark_options;
    auto merged = deep_merge_json_objects(JsonValue { current }, JsonValue { *changes });
    if (!merged.is_object()) {
        set_force_dark_error(response, "Invalid force-dark options"sv);
        async_send_message("forceDarkOptionsResult"sv, move(response));
        return;
    }
    auto validation = normalize_force_dark_options_result(merged.as_object());
    if (!validation.get_bool("ok"sv).value_or(false)) {
        copy_force_dark_validation_error(response, validation);
    } else if (auto validated_options = validation.get_object("options"sv); !validated_options.has_value()) {
        set_force_dark_error(response, "Common appearance policy returned no normalized options"sv);
    } else if (auto result = Application::settings().set_force_dark_options(*validated_options); result.is_error()) {
        set_force_dark_error(response, "The force-dark options could not be saved"sv);
    } else {
        response.set("ok"sv, true);
        response.set("options"sv, Application::settings().content_settings().force_dark_options);
    }
    async_send_message("forceDarkOptionsResult"sv, move(response));
}

void SettingsUI::reset_force_dark_options(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    auto request = force_dark_operation_request("defaults"sv);
    auto defaults = Web::Appearance::process(JsonValue { move(request) });
    if (defaults.is_error() || !defaults.value().is_object()) {
        set_force_dark_error(response, "Force-dark defaults are unavailable"sv);
    } else if (!defaults.value().as_object().get_bool("ok"sv).value_or(false) || !defaults.value().as_object().get_object("options"sv).has_value()) {
        set_force_dark_error(response, "Force-dark defaults are invalid"sv);
    } else {
        auto options = *defaults.value().as_object().get_object("options"sv);
        if (auto result = Application::settings().set_force_dark_options(options); result.is_error()) {
            set_force_dark_error(response, "The force-dark defaults could not be saved"sv);
        } else {
            response.set("ok"sv, true);
            response.set("options"sv, Application::settings().content_settings().force_dark_options);
        }
    }
    async_send_message("forceDarkOptionsResult"sv, move(response));
}

void SettingsUI::set_force_dark_local_fixes(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    if (!data.is_object()) {
        set_force_dark_error(response, "Invalid local compatibility settings"sv);
        async_send_message("forceDarkOptionsResult"sv, move(response));
        return;
    }
    auto fixes = data.as_object().get_object("fixes"sv);
    if (!fixes.has_value()) {
        set_force_dark_error(response, "Local compatibility settings are missing"sv);
        async_send_message("forceDarkOptionsResult"sv, move(response));
        return;
    }
    auto const& current = Application::settings().content_settings().force_dark_options;
    JsonObject current_fixes;
    if (auto existing = current.get_object("localFixes"sv); existing.has_value())
        current_fixes = *existing;
    auto merged_fixes = deep_merge_json_objects(JsonValue { current_fixes }, JsonValue { *fixes });
    JsonObject changes;
    changes.set("localFixes"sv, move(merged_fixes));
    JsonValue merged = deep_merge_json_objects(JsonValue { current }, JsonValue { changes });
    if (!merged.is_object()) {
        set_force_dark_error(response, "Invalid local compatibility settings"sv);
    } else if (auto result = Application::settings().set_force_dark_options(merged.as_object()); result.is_error()) {
        set_force_dark_error(response, "The local compatibility settings could not be saved"sv);
    } else {
        response.set("ok"sv, true);
        response.set("options"sv, Application::settings().content_settings().force_dark_options);
    }
    async_send_message("forceDarkOptionsResult"sv, move(response));
}

void SettingsUI::import_force_dark_settings(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    if (!data.is_object()) {
        set_force_dark_error(response, "Invalid import request"sv);
        async_send_message("forceDarkImportResult"sv, move(response));
        return;
    }
    auto text = data.as_object().get_string("text"sv);
    if (!text.has_value()) {
        set_force_dark_error(response, "Import data is missing"sv);
        async_send_message("forceDarkImportResult"sv, move(response));
        return;
    }
    auto request = force_dark_operation_request("import"sv);
    request.set("text"sv, *text);
    auto result = Web::Appearance::process(JsonValue { move(request) });
    if (result.is_error() || !result.value().is_object()) {
        set_force_dark_error(response, "The force-dark settings could not be imported"sv);
    } else {
        response = result.value().as_object();
        set_force_dark_request_id(response, data);
    }
    async_send_message("forceDarkImportResult"sv, move(response));
}

void SettingsUI::apply_force_dark_import(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    if (!data.is_object()) {
        set_force_dark_error(response, "Invalid import application"sv);
        async_send_message("forceDarkImportApplied"sv, move(response));
        return;
    }
    auto options = data.as_object().get_object("options"sv);
    if (!options.has_value()) {
        set_force_dark_error(response, "Imported options are missing"sv);
        async_send_message("forceDarkImportApplied"sv, move(response));
        return;
    }
    if (data.as_object().has("enabled"sv) && !data.as_object().get_bool("enabled"sv).has_value()) {
        set_force_dark_error(response, "Imported default enablement is invalid"sv);
        async_send_message("forceDarkImportApplied"sv, move(response));
        return;
    }
    if (data.as_object().has("siteOverrides"sv) && !data.as_object().get_object("siteOverrides"sv).has_value()) {
        set_force_dark_error(response, "Imported site choices are invalid"sv);
        async_send_message("forceDarkImportApplied"sv, move(response));
        return;
    }
    auto validation = normalize_force_dark_options_result(*options);
    if (!validation.get_bool("ok"sv).value_or(false)) {
        copy_force_dark_validation_error(response, validation);
        async_send_message("forceDarkImportApplied"sv, move(response));
        return;
    }
    auto normalized = validation.get_object("options"sv);
    if (!normalized.has_value()) {
        set_force_dark_error(response, "Imported options are invalid"sv);
        async_send_message("forceDarkImportApplied"sv, move(response));
        return;
    }

    auto content = Application::settings().content_settings();
    content.force_dark_options = *normalized;
    if (auto enabled = data.as_object().get_bool("enabled"sv); enabled.has_value())
        content.enable_force_dark = *enabled;

    if (auto site_overrides = data.as_object().get_object("siteOverrides"sv); site_overrides.has_value()) {
        if (site_overrides->size() > 1024) {
            set_force_dark_error(response, "Imported site choices exceed the limit"sv);
            async_send_message("forceDarkImportApplied"sv, move(response));
            return;
        }
        HashMap<String, bool> validated_overrides;
        bool valid = true;
        site_overrides->for_each_member([&](auto const& host, JsonValue const& enabled) {
            if (host.is_empty() || host.bytes().size() > 255 || !enabled.is_bool()) {
                valid = false;
                return;
            }
            validated_overrides.set(host, enabled.as_bool());
        });
        if (!valid) {
            set_force_dark_error(response, "Imported site choices are invalid"sv);
            async_send_message("forceDarkImportApplied"sv, move(response));
            return;
        }
        content.force_dark_per_host = move(validated_overrides);
        content.background_only_per_host.clear();
    }
    Application::settings().set_content_settings(move(content));
    response.set("ok"sv, true);
    async_send_message("forceDarkImportApplied"sv, move(response));
}

void SettingsUI::export_force_dark_settings(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    auto const& content = Application::settings().content_settings();
    auto request = force_dark_operation_request("export"sv);
    if (data.is_object()) {
        if (auto options = data.as_object().get_object("options"sv); options.has_value())
            request.set("options"sv, *options);
        else
            request.set("options"sv, content.force_dark_options);
        if (auto enabled = data.as_object().get_bool("enabled"sv); enabled.has_value())
            request.set("enabled"sv, *enabled);
        else
            request.set("enabled"sv, content.enable_force_dark);
        if (auto overrides = data.as_object().get_object("siteOverrides"sv); overrides.has_value())
            request.set("siteOverrides"sv, *overrides);
        else {
            JsonObject host_overrides;
            for (auto const& [host, enabled] : content.force_dark_per_host)
                host_overrides.set(host, enabled);
            request.set("siteOverrides"sv, move(host_overrides));
        }
    } else {
        request.set("options"sv, content.force_dark_options);
        request.set("enabled"sv, content.enable_force_dark);
        JsonObject host_overrides;
        for (auto const& [host, enabled] : content.force_dark_per_host)
            host_overrides.set(host, enabled);
        request.set("siteOverrides"sv, move(host_overrides));
    }
    auto result = Web::Appearance::process(JsonValue { move(request) });
    if (result.is_error() || !result.value().is_object() || !result.value().as_object().get_bool("ok"sv).value_or(false)) {
        set_force_dark_error(response, "The force-dark settings could not be exported"sv);
    } else {
        auto text = result.value().as_object().get_string("text"sv);
        if (!text.has_value())
            set_force_dark_error(response, "The force-dark export is invalid"sv);
        else {
            response.set("ok"sv, true);
            response.set("text"sv, *text);
        }
    }
    async_send_message("forceDarkSettingsExportResult"sv, move(response));
}

void SettingsUI::update_force_dark_data(JsonValue const& data)
{
    Application::the().update_force_dark_data({}, force_dark_request_id(data), [weak_this = make_weak_ptr<SettingsUI>()](JsonObject status) {
        if (auto* self = weak_this.ptr()) self->async_send_message("forceDarkDataStatus"sv, move(status));
    });
}

void SettingsUI::reset_force_dark_data(JsonValue const& data)
{
    Application::the().reset_force_dark_data({}, force_dark_request_id(data), [weak_this = make_weak_ptr<SettingsUI>()](JsonObject status) {
        if (auto* self = weak_this.ptr()) self->async_send_message("forceDarkDataStatus"sv, move(status));
    });
}


void SettingsUI::evaluate_force_dark_site(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    auto raw_url = data.is_object() ? data.as_object().get_string("url"sv) : Optional<String> {};
    if (raw_url.has_value())
        response.set("url"sv, *raw_url);

    auto request = force_dark_site_evaluation_request(data);
    if (request.is_error()) {
        response.set("enabled"sv, false);
        response.set("reason"sv, request.error().string_literal());
        response.set("theme"sv, JsonObject {});
        response.set("diagnostics"sv, JsonArray {});
        response.set("error"sv, request.error().string_literal());
        async_send_message("forceDarkSiteSummary"sv, move(response));
        return;
    }

#if defined(AK_OS_ANDROID)
    request.value().set("includeThemeSource"sv, true);
#endif
    auto evaluation = Web::Appearance::process(JsonValue { request.release_value() });
    if (evaluation.is_error() || !evaluation.value().is_object() || !evaluation.value().as_object().get_bool("ok"sv).value_or(false)) {
        response.set("enabled"sv, false);
        response.set("reason"sv, "policy-unavailable"sv);
        response.set("theme"sv, JsonObject {});
        response.set("diagnostics"sv, JsonArray {});
        response.set("error"sv, "The configured appearance policy could not be evaluated"sv);
        async_send_message("forceDarkSiteSummary"sv, move(response));
        return;
    }

    auto const& result = evaluation.value().as_object();
    response.set("enabled"sv, result.get_bool("enabled"sv).value_or(false));
    if (auto reason = result.get_string("reason"sv); reason.has_value())
        response.set("reason"sv, *reason);
    if (auto theme = result.get_object("theme"sv); theme.has_value())
        response.set("theme"sv, *theme);
#if defined(AK_OS_ANDROID)
    if (auto source = result.get_object("themeSource"sv); source.has_value())
        response.set("themeSource"sv, *source);
#endif
    if (auto diagnostics = result.get_array("diagnostics"sv); diagnostics.has_value())
        response.set("diagnostics"sv, *diagnostics);
    response.set("ok"sv, true);
    async_send_message("forceDarkSiteSummary"sv, move(response));
}

void SettingsUI::export_force_dark_stylesheet(JsonValue const& data)
{
    JsonObject response;
    set_force_dark_request_id(response, data);
    auto request = force_dark_site_evaluation_request(data);
    if (request.is_error()) {
        set_force_dark_error(response, request.error().string_literal());
        async_send_message("forceDarkStylesheetExportResult"sv, move(response));
        return;
    }

    auto evaluation = Web::Appearance::process(JsonValue { request.release_value() });
    if (evaluation.is_error() || !evaluation.value().is_object() || !evaluation.value().as_object().get_bool("ok"sv).value_or(false)) {
        set_force_dark_error(response, "The configured appearance policy could not generate a stylesheet"sv);
        async_send_message("forceDarkStylesheetExportResult"sv, move(response));
        return;
    }

    auto stylesheet = force_dark_standalone_stylesheet(evaluation.value().as_object());
    if (stylesheet.is_error()) {
        set_force_dark_error(response, "The generated compatibility stylesheet could not be exported"sv);
        async_send_message("forceDarkStylesheetExportResult"sv, move(response));
        return;
    }

    response.set("ok"sv, true);
    response.set("text"sv, stylesheet.release_value());
    if (auto engine = evaluation.value().as_object().get_string("engine"sv); engine.has_value())
        response.set("engine"sv, *engine);
    else
        response.set("engine"sv, "unknown"sv);
    response.set("note"sv, "Generated compatibility stylesheet. Native dynamic color painting is not serialized."sv);
    async_send_message("forceDarkStylesheetExportResult"sv, move(response));
}

void SettingsUI::reset_host_setting(JsonValue const& data)
{
    if (!data.is_object())
        return;

    auto setting = data.as_object().get_string("setting"sv);
    auto host = data.as_object().get_string("host"sv);
    if (data.as_object().has("host"sv) && !host.has_value())
        return;

    auto host_view = host.map([](auto const& value) { return value.bytes_as_string_view(); });

    if (setting == "zoom"sv)
        Application::settings().reset_host_setting(HostSetting::Zoom, host_view);
    else if (setting == "force-dark"sv)
        Application::settings().reset_host_setting(HostSetting::ForceDark, host_view);
}

void SettingsUI::set_tab_settings(JsonValue const& tab_settings)
{
    if (!tab_settings.is_object())
        return;
    auto& settings = Application::settings();
    auto current = settings.serialize_json();
    auto merged = merge_settings_group(current, "tabs"sv, tab_settings);
    auto parsed_tab_settings = Settings::parse_tab_settings(merged, settings.tab_settings());
    auto const& current_tab_settings = settings.tab_settings();

    // Collapsed/expanded vertical tabs and their width are not controlled by the settings UI. Don't overwrite them.
    parsed_tab_settings.vertical_tabs_expanded = current_tab_settings.vertical_tabs_expanded;
    parsed_tab_settings.vertical_tabs_expanded_width = current_tab_settings.vertical_tabs_expanded_width;
    parsed_tab_settings.extension_side_panel_width = current_tab_settings.extension_side_panel_width;

    // NB: A sidebar layout picked on the welcome page opens expanded, so the choice shows in the window at once.
    if (host() == "welcome"sv && parsed_tab_settings.vertical_tabs_enabled)
        parsed_tab_settings.vertical_tabs_expanded = true;

    settings.set_tab_settings(parsed_tab_settings);
}

void SettingsUI::set_gesture_settings(JsonValue const& payload)
{
    JsonValue revision;
    if (!payload.is_object()) {
        JsonObject result;
        result.set("revision"sv, move(revision));
        result.set("success"sv, false);
        result.set("message"sv, "Invalid gesture settings request."sv);
        async_send_message("gestureSettingsResult"sv, result);
        return;
    }

    auto const& object = payload.as_object();
    if (auto caller_revision = object.get("revision"sv); caller_revision.has_value())
        revision = *caller_revision;

    auto send_result = [&](bool success, StringView message) {
        JsonObject result;
        result.set("revision"sv, revision);
        result.set("success"sv, success);
        result.set("message"sv, message);
        async_send_message("gestureSettingsResult"sv, result);
    };

    if (!object.get_integer<i64>("revision"sv).has_value()) {
        send_result(false, "Invalid gesture settings revision."sv);
        return;
    }

    auto settings_value = object.get("settings"sv);
    if (!settings_value.has_value() || !settings_value->is_object()) {
        send_result(false, "Invalid gesture settings format."sv);
        return;
    }

    auto serialized_settings = settings_value->serialized();
    if (serialized_settings.byte_count() > 64 * KiB) {
        send_result(false, "Gesture settings exceed the 64 KiB limit."sv);
        return;
    }

    auto decoded_settings = Web::Interaction::decode_gesture_configuration(serialized_settings);
    if (decoded_settings.is_error()) {
        send_result(false, "Gesture settings are invalid. Check versions, bindings, and conflicts."sv);
        return;
    }

    if (auto result = Application::settings().set_gesture_settings(decoded_settings.release_value()); result.is_error()) {
        send_result(false, "Could not save gesture settings."sv);
        return;
    }
    send_result(true, "Gesture settings applied."sv);
}

void SettingsUI::set_mouse_settings(JsonValue const& payload)
{
    JsonValue revision;
    if (!payload.is_object()) {
        JsonObject result;
        result.set("revision"sv, move(revision));
        result.set("success"sv, false);
        result.set("message"sv, "Invalid mouse settings request."sv);
        async_send_message("mouseSettingsResult"sv, result);
        return;
    }

    auto const& object = payload.as_object();
    if (auto caller_revision = object.get("revision"sv); caller_revision.has_value())
        revision = *caller_revision;
    auto send_result = [&](bool success, StringView message) {
        JsonObject result;
        result.set("revision"sv, revision);
        result.set("success"sv, success);
        result.set("message"sv, message);
        async_send_message("mouseSettingsResult"sv, result);
    };

    if (!object.get_integer<i64>("revision"sv).has_value()) {
        send_result(false, "Invalid mouse settings revision."sv);
        return;
    }
    auto settings_value = object.get("settings"sv);
    if (!settings_value.has_value() || !settings_value->is_object()) {
        send_result(false, "Invalid mouse settings format."sv);
        return;
    }
    auto serialized_settings = settings_value->serialized();
    if (serialized_settings.byte_count() > Web::Interaction::MAX_MOUSE_CONFIGURATION_BYTES) {
        send_result(false, "Mouse settings exceed the 64 KiB limit."sv);
        return;
    }
    auto decoded_settings = Web::Interaction::decode_mouse_configuration(serialized_settings);
    if (decoded_settings.is_error()) {
        send_result(false, "Mouse settings are invalid. Check modes, entries, URLs, and layout bounds."sv);
        return;
    }
    if (auto result = Application::settings().set_mouse_settings(decoded_settings.release_value()); result.is_error()) {
        send_result(false, "Could not save mouse settings."sv);
        return;
    }
    send_result(true, "Mouse settings applied."sv);
}

void SettingsUI::set_browsing_behavior(JsonValue const& browsing_behavior)
{
    auto parsed_browsing_behavior = Settings::parse_browsing_behavior(browsing_behavior);
    Application::settings().set_browsing_behavior(parsed_browsing_behavior);
}

void SettingsUI::set_config_variable(JsonValue const& variable)
{
    if (!variable.is_object())
        return;

    auto name = variable.as_object().get_string("name"sv);
    auto value = variable.as_object().get("value"sv);
    if (!name.has_value() || !value.has_value())
        return;

    Application::settings().set_config_variable(*name, *value);
}

void SettingsUI::load_available_engines()
{
    JsonArray search_engines;
    auto serialize_parameters = [](ReadonlySpan<WebView::SearchParameter> parameters) {
        JsonArray serialized;
        for (auto const& parameter : parameters) {
            JsonObject field;
            field.set("name"sv, parameter.name);
            field.set("value"sv, parameter.value_template);
            serialized.must_append(move(field));
        }
        return serialized;
    };
    auto append_engine = [&](WebView::SearchEngine const& engine, bool builtin) {
        JsonObject object;
        object.set("id"sv, engine.id);
        object.set("name"sv, engine.name);
        object.set("nickname"sv, engine.nickname);
        object.set("supportsSuggestions"sv, engine.suggestions_url.has_value() || engine.suggestions.has_value());
        object.set("supportsImageSearch"sv, engine.image_search.has_value());
        object.set("builtin"sv, builtin);
        object.set("enabled"sv, engine.enabled);
        object.set("order"sv, engine.order);
        object.set("url"sv, engine.query_url);
        object.set("method"sv, engine.query_method == WebView::SearchRequestMethod::Get ? "get"sv : "post-form"sv);
        object.set("parameters"sv, serialize_parameters(engine.query_parameters));
        if (engine.suggestions.has_value()) {
            object.set("suggestionsUrl"sv, engine.suggestions->query_url);
            StringView format = "open-search"sv;
            if (engine.suggestions->response_format == WebView::SearchSuggestionsFormat::DuckDuckGo)
                format = "duckduckgo"sv;
            else if (engine.suggestions->response_format == WebView::SearchSuggestionsFormat::Yahoo)
                format = "yahoo"sv;
            object.set("suggestionsFormat"sv, format);
        } else if (engine.suggestions_url.has_value()) {
            object.set("suggestionsUrl"sv, *engine.suggestions_url);
            object.set("suggestionsFormat"sv, "open-search"sv);
        }
        if (engine.image_search.has_value()) {
            JsonObject image;
            image.set("url"sv, engine.image_search->action_url);
            image.set("method"sv, engine.image_search->method == WebView::SearchRequestMethod::Get ? "get"sv : "post-form"sv);
            image.set("parameters"sv, serialize_parameters(engine.image_search->parameters));
            object.set("imageSearch"sv, move(image));
        }
        search_engines.must_append(move(object));
    };
    for (auto const& engine : Application::settings().available_search_engines())
        append_engine(engine, WebView::find_builtin_search_engine_by_id(engine.id).has_value());

    JsonObject engines;
    engines.set("search"sv, move(search_engines));
    async_send_message("loadEngines"sv, move(engines));
}

void SettingsUI::set_search_engine_settings(JsonValue const& data)
{
    if (!data.is_object())
        return;

    auto& settings = Application::settings();
    auto search = settings.search_engine_settings();
    auto const& object = data.as_object();
    if (auto id = object.get("defaultEngineId"sv); id.has_value()) {
        if (id->is_null())
            search.engine.clear();
        else if (id->is_string()) {
            auto selected = settings.find_enabled_search_engine_by_id(id->as_string());
            if (!selected.has_value())
                return;
            search.engine = selected.release_value();
        } else {
            return;
        }
    } else if (auto engine = object.get("engine"sv); engine.has_value()) {
        if (engine->is_null())
            search.engine.clear();
        else if (engine->is_string())
            search.engine = settings.find_search_engine_by_name(engine->as_string());
        else
            return;
    }
    auto update_id = [&](StringView key, Optional<String>& target) -> bool {
        auto value = object.get(key);
        if (!value.has_value())
            return true;
        if (value->is_null()) {
            target.clear();
            return true;
        }
        if (!value->is_string() || !settings.find_enabled_search_engine_by_id(value->as_string()).has_value())
            return false;
        target = value->as_string();
        return true;
    };
    if (!update_id("privateEngineId"sv, search.private_engine_id))
        return;
    if (auto image_id = object.get("imageEngineId"sv); image_id.has_value()) {
        if (image_id->is_null())
            search.image_engine_id.clear();
        else if (!image_id->is_string())
            return;
        else {
            auto image_engine = settings.find_enabled_search_engine_by_id(image_id->as_string());
            if (!image_engine.has_value() || !image_engine->image_search.has_value())
                return;
            search.image_engine_id = image_engine->id;
        }
    }
    auto update_bool = [&](StringView key, bool& target) {
        if (auto value = object.get_bool(key); value.has_value())
            target = *value;
    };
    update_bool("addressSearchEnabled"sv, search.address_search_enabled);
    update_bool("addressSuggestionsEnabled"sv, search.address_suggestions_enabled);
    update_bool("directSiteSuggestionsEnabled"sv, search.direct_site_suggestions_enabled);
    search.suggestions = search.address_suggestions_enabled;
    update_bool("searchFieldSuggestionsEnabled"sv, search.search_field_suggestions_enabled);
    update_bool("suggestionsRequireNickname"sv, search.search_suggestions_require_nickname);
    update_bool("searchFieldEnabled"sv, search.search_field_enabled);
    update_bool("searchFieldIsButton"sv, search.search_field_is_button);
    update_bool("showEngineNickname"sv, search.show_engine_nickname);
    update_bool("alwaysSearchInNewTab"sv, search.always_search_in_new_tab);
    update_bool("showEngineIcon"sv, search.show_engine_icon);
    update_bool("searchFieldOnDashboard"sv, search.search_field_on_dashboard);
    update_bool("keepLastSelectedEngine"sv, search.keep_last_selected_engine);
    update_bool("retainTypedSearchText"sv, search.retain_typed_search_text);
    update_bool("searchSelectionInBackground"sv, search.search_selection_in_background);
    update_bool("bookmarksShortcutEnabled"sv, search.bookmarks_shortcut.enabled);
    update_bool("historyShortcutEnabled"sv, search.history_shortcut.enabled);
    update_bool("tabsShortcutEnabled"sv, search.tabs_shortcut.enabled);
    auto update_nickname = [&](StringView key, String& target) -> bool {
        auto value = object.get_string(key);
        if (!value.has_value())
            return true;
        auto nickname = value->to_ascii_lowercase();
        auto bytes = nickname.bytes_as_string_view();
        if (bytes.is_empty() || bytes.length() > 32)
            return false;
        for (auto character : bytes) {
            if (!(is_ascii_alphanumeric(character) || character == '.' || character == '_' || character == '-'))
                return false;
        }
        target = move(nickname);
        return true;
    };
    if (!update_nickname("bookmarksShortcutNickname"sv, search.bookmarks_shortcut.nickname)
        || !update_nickname("historyShortcutNickname"sv, search.history_shortcut.nickname)
        || !update_nickname("tabsShortcutNickname"sv, search.tabs_shortcut.nickname))
        return;
    auto local_nickname = [&](LocalSearchShortcutSettings const& shortcut, StringView fallback) -> StringView {
        return shortcut.nickname.is_empty() ? fallback : shortcut.nickname.bytes_as_string_view();
    };
    auto bookmarks_nickname = local_nickname(search.bookmarks_shortcut, "bookmarks"sv);
    auto history_nickname = local_nickname(search.history_shortcut, "history"sv);
    auto tabs_nickname = local_nickname(search.tabs_shortcut, "tabs"sv);
    if (bookmarks_nickname.equals_ignoring_ascii_case(history_nickname)
        || bookmarks_nickname.equals_ignoring_ascii_case(tabs_nickname)
        || history_nickname.equals_ignoring_ascii_case(tabs_nickname))
        return;
    auto conflicts_with_engine = [&](StringView nickname) {
        auto collides = [&](SearchEngine const& engine) {
            return engine.nickname.equals_ignoring_ascii_case(nickname) || engine.name.equals_ignoring_ascii_case(nickname);
        };
        auto engines = settings.available_search_engines();
        return any_of(engines, collides);
    };
    if (conflicts_with_engine(bookmarks_nickname) || conflicts_with_engine(history_nickname) || conflicts_with_engine(tabs_nickname))
        return;
    settings.set_search_engine_settings(move(search));
}

void SettingsUI::add_custom_search_engine(JsonValue const& engine)
{
    if (engine.is_object()) {
        auto nickname = engine.as_object().get("nickname"sv);
        if (nickname.has_value() && (!nickname->is_string() || (!nickname->as_string().is_empty() && !WebView::is_valid_search_engine_nickname(nickname->as_string())))) {
            JsonObject response;
            response.set("success"sv, false);
            response.set("message"sv, "Search engine nickname must contain 1 to 32 ASCII letters, numbers, dots, underscores, or hyphens"sv);
            async_send_message("searchEngineEditResult"sv, move(response));
            return;
        }
    }
    auto custom = Settings::parse_custom_search_engine(engine);
    if (!custom.has_value()) {
        async_send_message("searchEngineEditResult"sv, "Invalid search engine settings"sv);
        return;
    }
    auto result = Application::settings().add_custom_search_engine(custom.release_value());
    JsonObject response;
    response.set("success"sv, !result.is_error());
    response.set("message"sv, result.is_error() ? MUST(String::from_utf8(result.error().string_literal())) : "Search engine added"_string);
    async_send_message("searchEngineEditResult"sv, move(response));
}

void SettingsUI::update_custom_search_engine(JsonValue const& engine)
{
    if (engine.is_object()) {
        auto nickname = engine.as_object().get("nickname"sv);
        if (nickname.has_value() && (!nickname->is_string() || (!nickname->as_string().is_empty() && !WebView::is_valid_search_engine_nickname(nickname->as_string())))) {
            JsonObject response;
            response.set("success"sv, false);
            response.set("message"sv, "Search engine nickname must contain 1 to 32 ASCII letters, numbers, dots, underscores, or hyphens"sv);
            async_send_message("searchEngineEditResult"sv, move(response));
            return;
        }
    }
    auto custom = Settings::parse_custom_search_engine(engine);
    if (!custom.has_value()) {
        async_send_message("searchEngineEditResult"sv, "Invalid search engine settings"sv);
        return;
    }
    auto result = Application::settings().update_custom_search_engine(custom.release_value());
    JsonObject response;
    response.set("success"sv, !result.is_error());
    response.set("message"sv, result.is_error() ? MUST(String::from_utf8(result.error().string_literal())) : "Search engine updated"_string);
    async_send_message("searchEngineEditResult"sv, move(response));
}

void SettingsUI::update_builtin_search_engine(JsonValue const& value)
{
    auto engine = Settings::parse_custom_search_engine(value);
    if (!engine.has_value() || !engine->id.starts_with_bytes("builtin:"sv)) {
        JsonObject response;
        response.set("success"sv, false);
        response.set("message"sv, "Invalid built-in search engine settings"sv);
        async_send_message("searchEngineEditResult"sv, move(response));
        return;
    }
    auto result = Application::settings().update_builtin_search_engine(engine.release_value());
    JsonObject response;
    response.set("success"sv, !result.is_error());
    response.set("message"sv, result.is_error() ? MUST(String::from_utf8(result.error().string_literal())) : "Built-in search engine updated"_string);
    async_send_message("searchEngineEditResult"sv, move(response));
}

void SettingsUI::set_builtin_search_engine_enabled(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto id = value.as_object().get_string("id"sv);
    auto enabled = value.as_object().get_bool("enabled"sv);
    if (!id.has_value() || !enabled.has_value())
        return;
    auto result = Application::settings().set_builtin_search_engine_enabled(*id, *enabled);
    JsonObject response;
    response.set("success"sv, !result.is_error());
    response.set("message"sv, result.is_error() ? MUST(String::from_utf8(result.error().string_literal())) : "Built-in search engine updated"_string);
    async_send_message("searchEngineEditResult"sv, move(response));
}

void SettingsUI::remove_builtin_search_engine(JsonValue const& value)
{
    auto result = [&]() -> ErrorOr<void> {
        if (!value.is_object())
            return Error::from_string_literal("Invalid built-in search engine ID");
        auto id = value.as_object().get_string("id"sv);
        if (!id.has_value())
            return Error::from_string_literal("Invalid built-in search engine ID");
        return Application::settings().remove_builtin_search_engine(*id);
    }();
    JsonObject response;
    response.set("success"sv, !result.is_error());
    response.set("message"sv, result.is_error() ? MUST(String::from_utf8(result.error().string_literal())) : "Built-in search engine removed"_string);
    async_send_message("searchEngineEditResult"sv, move(response));
}

void SettingsUI::move_custom_search_engine(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto id = value.as_object().get_string("id"sv);
    auto offset = value.as_object().get_i32("offset"sv);
    if (!id.has_value() || !offset.has_value())
        return;
    auto result = Application::settings().move_custom_search_engine(*id, static_cast<i32>(*offset));
    if (result.is_error())
        async_send_message("searchEngineEditResult"sv, result.error().string_literal());
}

void SettingsUI::remove_custom_search_engine(JsonValue const& engine)
{
    if (!engine.is_object())
        return;
    auto id = engine.as_object().get_string("id"sv);
    if (!id.has_value())
        return;
    auto result = Application::settings().remove_custom_search_engine(*id);
    JsonObject response;
    response.set("success"sv, !result.is_error());
    response.set("message"sv, result.is_error() ? MUST(String::from_utf8(result.error().string_literal())) : "Search engine removed"_string);
    async_send_message("searchEngineEditResult"sv, move(response));
}

void SettingsUI::reset_search_engines(JsonValue const&)
{
    auto backup = Application::settings().reset_search_engines_with_profile_backup();
    JsonObject response;
    response.set("success"sv, !backup.is_error());
    if (backup.is_error()) {
        response.set("message"sv, MUST(String::from_utf8(backup.error().string_literal())));
    } else {
        response.set("message"sv, MUST(String::formatted("Built-in search defaults restored. Backup saved to {}", backup.value())));
    }
    async_send_message("searchEngineEditResult"sv, move(response));
}

void SettingsUI::load_forcibly_enabled_site_settings()
{
    JsonArray site_settings;

    if (Application::web_content_options().enable_autoplay == EnableAutoplay::Yes)
        site_settings.must_append("autoplay"sv);

    async_send_message("forciblyEnableSiteSettings"sv, move(site_settings));
}

void SettingsUI::set_site_setting_policy(JsonValue const& site_setting)
{
    if (!site_setting.is_object())
        return;

    auto setting = site_setting.as_object().get_string("setting"sv);
    auto policy = site_setting.as_object().get_string("policy"sv);
    if (!setting.has_value() || !policy.has_value() || !policy->is_ascii())
        return;

    if (*setting == "autoplay"sv) {
        auto policy_utf16 = Utf16View::from_ascii(*policy);
        if (auto parsed = Web::HTML::autoplay_policy_from_string(policy_utf16); parsed.has_value())
            Application::settings().set_autoplay_policy(*parsed);
    } else if (auto name = Web::Permissions::permission_name_from_string(*setting); name.has_value()) {
        if (*policy == "ask"sv)
            Application::settings().set_permission_policy(*name, PermissionPolicy::Ask);
        else if (*policy == "block"sv)
            Application::settings().set_permission_policy(*name, PermissionPolicy::Block);
    }
}

static Optional<URL::Origin> site_setting_origin(String const& filter)
{
    auto url = URL::Parser::basic_parse(filter.bytes_as_string_view().trim_whitespace());
    if (!url.has_value() || url->origin().is_opaque())
        return {};
    return url->origin();
}

void SettingsUI::add_site_setting_filter(JsonValue const& site_setting)
{
    if (!site_setting.is_object())
        return;

    auto setting = site_setting.as_object().get_string("setting"sv);
    auto filter = site_setting.as_object().get_string("filter"sv);
    auto policy = site_setting.as_object().get_string("policy"sv);
    if (!setting.has_value() || !filter.has_value() || !policy.has_value() || !policy->is_ascii())
        return;

    auto origin = site_setting_origin(*filter);
    if (!origin.has_value())
        return;

    if (*setting == "autoplay"sv) {
        auto policy_utf16 = Utf16String::from_utf8_without_validation(*policy);
        if (auto parsed = Web::HTML::autoplay_policy_from_string(policy_utf16.utf16_view()); parsed.has_value())
            Application::settings().add_autoplay_site_filter(origin->serialize(), *parsed);
    } else if (auto name = Web::Permissions::permission_name_from_string(*setting); name.has_value()) {
        PermissionDecision decision;
        if (*policy == "allow"sv)
            decision = PermissionDecision::Allow;
        else if (*policy == "block"sv)
            decision = PermissionDecision::Block;
        else
            return;

        Application::default_session().permission_manager->set_decision(*name, *origin, decision);
    }
}

void SettingsUI::remove_site_setting_filter(JsonValue const& site_setting)
{
    if (!site_setting.is_object())
        return;

    auto setting = site_setting.as_object().get_string("setting"sv);
    auto filter = site_setting.as_object().get_string("filter"sv);
    if (!setting.has_value() || !filter.has_value())
        return;

    auto origin = site_setting_origin(*filter);
    if (!origin.has_value())
        return;

    if (*setting == "autoplay"sv) {
        Application::settings().remove_autoplay_site_filter(origin->serialize());
    } else if (auto name = Web::Permissions::permission_name_from_string(*setting); name.has_value()) {
        Application::default_session().permission_manager->set_decision(*name, *origin, {});
    }
}

void SettingsUI::remove_all_site_setting_filters(JsonValue const& site_setting)
{
    if (!site_setting.is_object())
        return;

    auto setting = site_setting.as_object().get_string("setting"sv);
    if (!setting.has_value())
        return;

    if (*setting == "autoplay"sv) {
        Application::settings().remove_all_autoplay_site_filters();
    } else if (auto name = Web::Permissions::permission_name_from_string(*setting); name.has_value()) {
        auto& manager = *Application::default_session().permission_manager;

        for (auto const& site : manager.site_decisions(*name))
            manager.set_decision(*name, site.origin, {});
    }
}

void SettingsUI::estimate_browsing_data_sizes(JsonValue const& options)
{
    if (!options.is_object())
        return;

    auto& application = Application::the();

    auto since = [&]() {
        if (auto since = options.as_object().get_integer<i64>("since"sv); since.has_value())
            return UnixDateTime::from_milliseconds_since_epoch(*since);
        return UnixDateTime::earliest();
    }();

    application.estimate_browsing_data_size_accessed_since(since)
        ->when_resolved([weak_this = make_weak_ptr<SettingsUI>()](Application::BrowsingDataSizes const& sizes) {
            JsonObject result;

            result.set("cacheSizeSinceRequestedTime"sv, sizes.cache_size_since_requested_time);
            result.set("totalCacheSize"sv, sizes.total_cache_size);

            result.set("siteDataSizeSinceRequestedTime"sv, sizes.site_data_size_since_requested_time);
            result.set("totalSiteDataSize"sv, sizes.total_site_data_size);

            if (auto self = weak_this.strong_ref())
                self->async_send_message("estimatedBrowsingDataSizes"sv, move(result));
        })
        .when_rejected([](Error const& error) {
            dbgln("Failed to estimate browsing data sizes: {}", error);
        });
}

void SettingsUI::clear_browsing_data(JsonValue const& options)
{
    if (!options.is_object())
        return;

    Application::ClearBrowsingDataOptions clear_browsing_data_options;

    if (auto since = options.as_object().get_integer<i64>("since"sv); since.has_value())
        clear_browsing_data_options.since = UnixDateTime::from_milliseconds_since_epoch(*since);

    clear_browsing_data_options.delete_cached_files = options.as_object().get_bool("cachedFiles"sv).value_or(false)
        ? Application::ClearBrowsingDataOptions::Delete::Yes
        : Application::ClearBrowsingDataOptions::Delete::No;

    clear_browsing_data_options.delete_history = options.as_object().get_bool("history"sv).value_or(false)
        ? Application::ClearBrowsingDataOptions::Delete::Yes
        : Application::ClearBrowsingDataOptions::Delete::No;

    clear_browsing_data_options.delete_download_history = options.as_object().get_bool("downloadHistory"sv).value_or(false)
        ? Application::ClearBrowsingDataOptions::Delete::Yes
        : Application::ClearBrowsingDataOptions::Delete::No;

    clear_browsing_data_options.delete_site_data = options.as_object().get_bool("siteData"sv).value_or(false)
        ? Application::ClearBrowsingDataOptions::Delete::Yes
        : Application::ClearBrowsingDataOptions::Delete::No;

    auto& application = Application::the();

    application.clear_browsing_data(clear_browsing_data_options)
        ->when_resolved([weak_this = make_weak_ptr<SettingsUI>()](Empty) {
            if (auto self = weak_this.strong_ref())
                self->async_send_message("clearedBrowsingData"sv, {});
        })
        .when_rejected([weak_this = make_weak_ptr<SettingsUI>()](Error const& error) {
            dbgln("Failed to clear browser data: {}", error);
            if (auto self = weak_this.strong_ref())
                self->async_send_message("clearBrowsingDataFailed"sv, {});
        });
}

void SettingsUI::set_global_privacy_control(JsonValue const& global_privacy_control)
{
    if (!global_privacy_control.is_bool())
        return;

    Application::settings().set_global_privacy_control(global_privacy_control.as_bool() ? GlobalPrivacyControl::Yes : GlobalPrivacyControl::No);
}

void SettingsUI::load_passkeys()
{
    // NB: The user opened the settings to see the passkeys, so the platform can ask them to open what keeps them.
    AuthenticatorManager::the().open_platform_passkeys([weak_this = make_weak_ptr<SettingsUI>()] {
        if (auto self = weak_this.strong_ref())
            self->send_passkeys();
    });
}

void SettingsUI::platform_passkeys_did_change(Badge<AuthenticatorManager>)
{
    if (m_shows_passkeys)
        send_passkeys();
}

void SettingsUI::send_passkeys()
{
    auto& manager = AuthenticatorManager::the();
    JsonArray passkeys;
    // NB: A first read of the passkeys tells the pages that show them that they changed. This page gets them below.
    m_shows_passkeys = false;
    auto stored_passkeys = manager.platform_passkeys();
    m_shows_passkeys = true;
    for (auto const& passkey : stored_passkeys.has_value() ? stored_passkeys->span() : ReadonlySpan<AuthenticatorManager::StoredPasskey> {}) {
        JsonObject entry;
        entry.set("id"sv, passkey.id);
        entry.set("site"sv, passkey.rp_id);
        entry.set("account"sv, passkey.account.to_utf8());
        // NB: Milliseconds since the epoch, as a JS Date takes them.
        if (passkey.creation_time.has_value())
            entry.set("created"sv, passkey.creation_time->milliseconds_since_epoch());
        if (passkey.last_used_time.has_value())
            entry.set("lastUsed"sv, passkey.last_used_time->milliseconds_since_epoch());
        passkeys.must_append(move(entry));
    }
    JsonObject data;
    data.set("available"sv, manager.has_platform_passkeys());
    data.set("failed"sv, !stored_passkeys.has_value());
    data.set("passkeys"sv, move(passkeys));
    async_send_message("loadPasskeys"sv, move(data));
}

void SettingsUI::remove_passkey(JsonValue const& id)
{
    if (!id.is_string())
        return;
    // NB: The user asked to remove the passkey, so the platform can ask them to open what keeps it. The platform
    //     removes nothing while that is not open.
    AuthenticatorManager::the().open_platform_passkeys([weak_this = make_weak_ptr<SettingsUI>(), id = id.as_string()] {
        auto self = weak_this.strong_ref();
        if (!self)
            return;
        // NB: A removal that passes sends the passkeys to each page that shows them, and this is one.
        if (!AuthenticatorManager::the().remove_platform_passkey(id)) {
            self->async_send_message("passkeyRemovalFailed"sv, JsonValue {});
            self->send_passkeys();
        }
    });
}

void SettingsUI::crash_reports_changed()
{
    if (has_client())
        async_send_message("crashReportsWaiting"sv, CrashReportOutbox::the().waiting_report_count());
}

void SettingsUI::set_crash_report_sending(JsonValue const& crash_report_sending)
{
    if (!crash_report_sending.is_string())
        return;

    auto sending = crash_report_sending_from_string(crash_report_sending.as_string());
    Application::settings().set_crash_report_sending(sending);

    if (sending == CrashReportSending::NeverSend)
        CrashReportOutbox::the().discard_all();
}

void SettingsUI::set_services_network_access_enabled(JsonValue const& enabled)
{
    if (!enabled.is_bool())
        return;

    Application::settings().set_background_networking_enabled(enabled.as_bool());
}

void SettingsUI::set_filter_list_updates_enabled(JsonValue const& enabled)
{
    if (!enabled.is_bool())
        return;

    Application::settings().set_filter_list_updates_enabled(enabled.as_bool());
}

#if defined(LADYBIRD_HAS_UPDATE_CHECK)
void SettingsUI::set_update_checks_enabled(JsonValue const& enabled)
{
    if (!enabled.is_bool())
        return;

    Application::settings().set_update_checks_enabled(enabled.as_bool());
}
#endif

void SettingsUI::update_content_blocker_lists(JsonValue const& data)
{
    Optional<StringView> identifier;
    if (!data.is_null()) {
        if (!data.is_object())
            return;
        auto list_identifier = data.as_object().get_string("identifier"sv);
        if (!list_identifier.has_value())
            return;
        auto list = Application::settings().content_blocker_list(*list_identifier);
        if (!list.has_value() || !list->enabled || !list->url.has_value())
            return;
        identifier = list->identifier.bytes_as_string_view();
    }
    Application::the().update_content_blocker_lists({}, identifier);
    broadcast_settings_change();
}

void SettingsUI::set_content_blocker_enabled(JsonValue const& enabled)
{
    if (!enabled.is_bool())
        return;

    Application::settings().set_content_blocker_enabled(enabled.as_bool());

    if (enabled.as_bool()) {
        for (auto const& list : Application::settings().content_blocker_lists()) {
            if (list.enabled)
                Application::the().download_content_blocker_list_if_needed({}, list.identifier);
        }
    }
}

void SettingsUI::set_content_blocker_social_embed_tag(JsonValue const& value)
{
    auto send_result = [&](bool accepted, String message) {
        JsonObject result;
        result.set("accepted"sv, accepted);
        result.set("message"sv, move(message));
        async_send_message("contentBlockerSocialEmbedTagResult"sv, move(result));
    };

    if (!value.is_object()) {
        send_result(false, "Invalid social embed filter setting."_string);
        return;
    }
    auto tag_name = value.as_object().get_string("tag"sv);
    auto enabled = value.as_object().get_bool("enabled"sv);
    if (!tag_name.has_value() || !enabled.has_value()) {
        send_result(false, "Invalid social embed filter setting."_string);
        return;
    }
    auto tag = parse_content_blocker_social_embed_tag(*tag_name);
    if (!tag.has_value()) {
        send_result(false, "This filter-list tag is not approved for activation."_string);
        return;
    }

    Application::settings().set_content_blocker_social_embed_tag_enabled(*tag, *enabled);
    broadcast_settings_change();
    send_result(true, "Applied to regular and private windows. Existing worker requests may continue under the previous rules until the worker accepts the update."_string);
}

void SettingsUI::set_content_blocker_enabled_for_site(JsonValue const& value)
{
    if (!value.is_object())
        return;

    auto site = value.as_object().get_string("site"sv);
    auto enabled = value.as_object().get_bool("enabled"sv);
    if (!site.has_value() || !enabled.has_value())
        return;

    if (auto result = Application::settings().set_content_blocker_enabled_for_site(*site, *enabled); result.is_error())
        dbgln("Unable to change content blocking for {}: {}", *site, result.error());
}

void SettingsUI::set_content_blocker_list_enabled(JsonValue const& value)
{
    if (!value.is_object())
        return;

    auto identifier = value.as_object().get_string("identifier"sv);
    auto enabled = value.as_object().get_bool("enabled"sv);
    if (!identifier.has_value() || !enabled.has_value())
        return;

    Application::settings().set_content_blocker_list_enabled(*identifier, *enabled);
    if (*enabled && Application::settings().content_blocker_enabled())
        Application::the().download_content_blocker_list_if_needed({}, *identifier);
}

void SettingsUI::add_custom_content_blocker_subscription(JsonValue const& value)
{
    if (!value.is_string())
        return;

    auto url = URL::Parser::basic_parse(value.as_string());
    if (!url.has_value() || !url->scheme().is_one_of("http"sv, "https"sv)) {
        report_content_blocker_result("subscription"_string, "Enter an HTTP or HTTPS URL."_string);
        return;
    }

    for (auto const& subscription : Application::settings().content_blocker_lists()) {
        if (!subscription.built_in && subscription.url == url) {
            report_content_blocker_result("subscription"_string, "Subscription already added."_string);
            return;
        }
    }

    auto identifier = Application::settings().add_content_blocker_list(url->serialize(), url);
    Application::the().download_content_blocker_list_if_needed({}, identifier);
    report_content_blocker_result("subscription"_string, "Subscription added."_string);
}

void SettingsUI::remove_content_blocker_list(JsonValue const& value)
{
    if (!value.is_string())
        return;

    Application::the().remove_content_blocker_list({}, value.as_string());
}

void SettingsUI::import_local_content_blocker_list(JsonValue const& value)
{
    if (!value.is_object())
        return;

    auto name = value.as_object().get_string("name"sv);
    auto contents = value.as_object().get_string("contents"sv);
    if (!name.has_value() || name->is_empty() || !contents.has_value())
        return;

    auto weak_this = make_weak_ptr<SettingsUI>();
    Application::the().import_local_content_blocker_list(*name, *contents, [weak_this, name = *name](Optional<String> identifier, Optional<String> error) mutable {
        auto* settings_ui = weak_this.ptr();
        if (!settings_ui)
            return;
        if (error.has_value()) {
            settings_ui->report_content_blocker_result("import"_string, MUST(String::formatted("Unable to import list: {}", *error)));
            return;
        }
        VERIFY(identifier.has_value());
        auto warning = Application::the().content_blocker_list_compatibility_warning(*identifier);
        auto message = warning.has_value()
            ? MUST(String::formatted("{} imported. Compatibility: {}.", name, warning.value()))
            : MUST(String::formatted("{} imported.", name));
        settings_ui->report_content_blocker_result("import"_string, move(message));
    });
}

void SettingsUI::set_custom_content_blocker_filters(JsonValue const& value)
{
    // Keep accepting the original string payload for older settings pages.
    if (value.is_string()) {
        if (value.as_string().bytes().size() <= 4 * MiB)
            Application::settings().set_custom_content_blocker_filters(value.as_string());
        return;
    }

    if (!value.is_object())
        return;

    auto request_id = value.as_object().get_u64("requestId"sv);
    if (!request_id.has_value() || *request_id == 0 || *request_id > 9007199254740991ull)
        return;

    auto send_result = [&](bool success, String message) {
        JsonObject result;
        result.set("requestId"sv, *request_id);
        result.set("success"sv, success);
        result.set("message"sv, move(message));
        async_send_message("customContentBlockerFiltersResult"sv, move(result));
    };

    auto filters = value.as_object().get_string("filters"sv);
    if (!filters.has_value()) {
        send_result(false, "Invalid custom filter update."_string);
        return;
    }
    if (filters->bytes().size() > 4 * MiB) {
        send_result(false, "Custom filters must be 4 MiB or smaller."_string);
        return;
    }

    Application::settings().set_custom_content_blocker_filters(*filters);
    send_result(true, "Filters updated; reload pages to apply."_string);
}

void SettingsUI::set_dynamic_content_blocking_rules(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto request_id = value.as_object().get_u64("requestId"sv);
    auto rules = value.as_object().get_string("rules"sv);
    if (!request_id.has_value() || !rules.has_value())
        return;
    auto const& submitted_rules = *rules;
    auto send_result = [&](bool success, String message) {
        JsonObject result;
        result.set("requestId"sv, *request_id);
        result.set("rules"sv, submitted_rules);
        result.set("success"sv, success);
        result.set("message"sv, move(message));
        async_send_message("dynamicContentBlockingRulesResult"sv, result);
    };

    if (submitted_rules.bytes().size() > Web::DynamicContentBlockingRules::maximum_import_bytes) {
        send_result(false, "Dynamic rules must be 1 MiB or smaller."_string);
        return;
    }

    Web::DynamicContentBlockingRules validator;
    auto imported = validator.replace_rules(submitted_rules);
    if (imported.is_error() || !imported.value().diagnostics.is_empty()) {
        if (!imported.is_error()) {
            auto const& diagnostic = imported.value().diagnostics.first();
            send_result(false, MUST(String::formatted("Line {}: {}", diagnostic.line_number, diagnostic.message)));
        } else {
            send_result(false, "Could not parse dynamic rules."_string);
        }
        return;
    }

    auto update = Application::the().set_dynamic_content_blocking_rules(submitted_rules);
    send_result(!update.is_error(), update.is_error() ? "Could not save dynamic rules."_string : "Dynamic rules saved."_string);
}

static Optional<BrowsingSession&> settings_ui_session(WebContentClient& client, Web::PageId page_id)
{
    auto page = client.page(page_id);
    if (!page)
        return {};
    return page->view().session();
}

static void broadcast_log_capture_state(BrowsingSession& session)
{
    // Rule attribution requires adblock-rust's opt-in debug map. Rebuild only the
    // WebContent engines that need it, before enabling per-page log capture.
    Application::the().refresh_content_blocker_debug_attribution(session);
    auto enabled = Application::the().content_blocking_enabled();
    auto disabled_sites = Application::settings().content_blocker_disabled_sites().values();
    WebContentClient::for_each_client([&](WebContentClient& client) {
        client.for_each_page([&](WebContentPage& page) {
            if (&page.view().session() == &session)
                client.async_set_content_blocking_policy(page.id(), enabled, disabled_sites, Application::settings().content_blocker_request_protections(), session.content_blocking_log().enabled(), session.content_blocking_log_capture_epoch(), session.content_blocking_statistics_epoch());
            return IterationDecision::Continue;
        });
        return IterationDecision::Continue;
    });
}

static StringView content_blocking_log_action_name(ContentBlockingLogAction action)
{
    switch (action) {
    case ContentBlockingLogAction::Block:
        return "Block"sv;
    case ContentBlockingLogAction::Redirect:
        return "Redirect"sv;
    case ContentBlockingLogAction::Rewrite:
        return "Rewrite"sv;
    case ContentBlockingLogAction::Allow:
        return "Allow"sv;
    case ContentBlockingLogAction::Noop:
        return "Noop"sv;
    }
    VERIFY_NOT_REACHED();
}

static StringView content_blocking_log_request_type_name(ContentBlockingLogRequestType type)
{
    switch (type) {
    case ContentBlockingLogRequestType::Document:
        return "Document"sv;
    case ContentBlockingLogRequestType::Subdocument:
        return "Subdocument"sv;
    case ContentBlockingLogRequestType::Script:
        return "Script"sv;
    case ContentBlockingLogRequestType::Image:
        return "Image"sv;
    case ContentBlockingLogRequestType::Stylesheet:
        return "Stylesheet"sv;
    case ContentBlockingLogRequestType::Font:
        return "Font"sv;
    case ContentBlockingLogRequestType::Media:
        return "Media"sv;
    case ContentBlockingLogRequestType::XMLHttpRequest:
        return "Request"sv;
    case ContentBlockingLogRequestType::Other:
        return "Other"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<String> content_blocking_log_rule_host(StringView serialized_url)
{
    auto parsed = URL::Parser::basic_parse(serialized_url);
    if (!parsed.has_value() || !parsed->scheme().is_one_of("http"sv, "https"sv, "ws"sv, "wss"sv) || parsed->serialized_host().is_empty())
        return {};
    auto host = String::from_utf8(parsed->serialized_host().bytes());
    if (host.is_error())
        return {};
    return host.release_value();
}

static Optional<Web::DynamicBlockingAction> parse_dynamic_blocking_action(StringView action)
{
    if (action == "block"sv)
        return Web::DynamicBlockingAction::Block;
    if (action == "allow"sv)
        return Web::DynamicBlockingAction::Allow;
    if (action == "noop"sv)
        return Web::DynamicBlockingAction::Noop;
    return {};
}

static StringView dynamic_blocking_action_name(Web::DynamicBlockingAction action)
{
    switch (action) {
    case Web::DynamicBlockingAction::Block:
        return "block"sv;
    case Web::DynamicBlockingAction::Allow:
        return "allow"sv;
    case Web::DynamicBlockingAction::Noop:
        return "noop"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<ContentBlockingLogEntry> resolve_content_blocking_log_rule_entry(BrowsingSession& session, StringView handle)
{
    return session.content_blocking_log_entry_for_action_handle(handle);
}

static JsonArray temporary_dynamic_rule_json(BrowsingSession const& session)
{
    JsonArray rules;
    for (auto const& temporary : session.temporary_dynamic_blocking_rules()) {
        JsonObject rule;
        rule.set("handle"sv, temporary.handle);
        rule.set("sourceHost"sv, temporary.rule.source_host);
        rule.set("destinationHost"sv, temporary.rule.destination_host);
        rule.set("type"sv, temporary.rule.type);
        rule.set("action"sv, dynamic_blocking_action_name(temporary.rule.action));
        rules.must_append(move(rule));
    }
    return rules;
}

void SettingsUI::load_content_blocking_log(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto request_id = value.as_object().get_u64("requestId"sv);
    auto cursor = value.as_object().get_u64("cursor"sv);
    auto requested_limit = value.as_object().get_u64("limit"sv).value_or(100);
    if (!request_id.has_value() || requested_limit == 0 || requested_limit > ContentBlockingLog::maximum_page_size)
        return;

    JsonObject result;
    result.set("requestId"sv, *request_id);
    auto session = settings_ui_session(client(), page_id());
    if (!session.has_value()) {
        result.set("success"sv, false);
        result.set("message"sv, "Settings page session is unavailable."sv);
        async_send_message("contentBlockingLogPage"sv, move(result));
        return;
    }

    auto page = session->content_blocking_log().page_after(cursor, requested_limit);
    if (page.is_error()) {
        result.set("success"sv, false);
        result.set("message"sv, MUST(String::formatted("Unable to read request log: {}", page.error())));
        async_send_message("contentBlockingLogPage"sv, move(result));
        return;
    }

    JsonArray entries;
    for (auto const& entry : page.value().entries) {
        JsonObject item;
        item.set("sequence"sv, entry.sequence);
        item.set("action"sv, content_blocking_log_action_name(entry.action));
        item.set("type"sv, content_blocking_log_request_type_name(entry.request_type));
        if (entry.tab_id.has_value())
            item.set("tabId"sv, *entry.tab_id);
        item.set("generation"sv, entry.generation);
        item.set("actionHandle"sv, MUST(session->content_blocking_log_action_handle(entry.sequence)));
        item.set("destination"sv, entry.destination_url);
        if (entry.source_url.has_value())
            item.set("source"sv, *entry.source_url);
        if (entry.matched_rule.has_value())
            item.set("filter"sv, *entry.matched_rule);
        entries.must_append(move(item));
    }
    result.set("success"sv, true);
    result.set("entries"sv, move(entries));
    result.set("nextCursor"sv, page.value().next_cursor.has_value() ? JsonValue(*page.value().next_cursor) : JsonValue {});
    result.set("hasMore"sv, page.value().has_more);
    result.set("hasGap"sv, page.value().has_gap);
    auto logging_enabled = session->content_blocking_log().enabled();
    result.set("enabled"sv, logging_enabled);
    result.set("canCreateDynamicRule"sv, true);
    result.set("canCreatePermanentDynamicRule"sv, session->is_private() == IsPrivate::No);
    result.set("temporaryDynamicRules"sv, temporary_dynamic_rule_json(session.value()));
    if (logging_enabled) {
        switch (Application::the().content_blocker_snapshot_sync_state(session.value())) {
        case ContentBlockerSnapshotSyncState::Current:
            result.set("policySyncState"sv, "current"sv);
            break;
        case ContentBlockerSnapshotSyncState::Updating:
            result.set("policySyncState"sv, "updating"sv);
            break;
        case ContentBlockerSnapshotSyncState::Degraded:
            result.set("policySyncState"sv, "degraded"sv);
            break;
        }
    }
    result.set("dropped"sv, session->content_blocking_log().totals().dropped);
    result.set("entryCount"sv, static_cast<u64>(session->content_blocking_log().entry_count()));
    result.set("retainedTextBytes"sv, static_cast<u64>(session->content_blocking_log().retained_text_bytes()));
    async_send_message("contentBlockingLogPage"sv, move(result));
}

void SettingsUI::preview_dynamic_rule_from_content_blocking_log(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto request_id = value.as_object().get_u64("requestId"sv);
    auto handle = value.as_object().get_string("entryHandle"sv);
    if (!request_id.has_value() || *request_id == 0 || !handle.has_value() || handle->bytes().size() > 100)
        return;

    JsonObject result;
    result.set("requestId"sv, *request_id);
    auto send_failure = [&](String message) {
        result.set("success"sv, false);
        result.set("message"sv, move(message));
        async_send_message("dynamicRuleFromLogPreview"sv, move(result));
    };

    auto session = settings_ui_session(client(), page_id());
    if (!session.has_value()) {
        send_failure("This settings page has no active browsing session."_string);
        return;
    }
    auto entry = resolve_content_blocking_log_rule_entry(session.value(), handle->bytes_as_string_view());
    if (!entry.has_value()) {
        send_failure("This request log entry is stale, cleared, evicted, or belongs to another session. Refresh the log and try again."_string);
        return;
    }
    if (!entry->source_url.has_value()) {
        send_failure("This log entry has no usable source host."_string);
        return;
    }
    auto source_host = content_blocking_log_rule_host(entry->source_url->bytes_as_string_view());
    auto destination_host = content_blocking_log_rule_host(entry->destination_url.bytes_as_string_view());
    if (!source_host.has_value() || !destination_host.has_value()) {
        send_failure("This log entry does not contain supported HTTP(S) or WebSocket hosts."_string);
        return;
    }

    result.set("success"sv, true);
    result.set("sourceHost"sv, source_host.release_value());
    result.set("destinationHost"sv, destination_host.release_value());
    result.set("message"sv, "Review the host-pair scope before applying this rule."sv);
    async_send_message("dynamicRuleFromLogPreview"sv, move(result));
}

void SettingsUI::create_dynamic_rule_from_content_blocking_log(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto request_id = value.as_object().get_u64("requestId"sv);
    auto handle = value.as_object().get_string("entryHandle"sv);
    auto action_text = value.as_object().get_string("action"sv);
    auto lifetime = value.as_object().get_string("lifetime"sv).value_or("permanent"_string);
    if (!request_id.has_value() || *request_id == 0 || !handle.has_value() || handle->bytes().size() > 100 || !action_text.has_value())
        return;

    JsonObject result;
    result.set("requestId"sv, *request_id);
    auto send_failure = [&](String message) {
        result.set("success"sv, false);
        result.set("message"sv, move(message));
        async_send_message("dynamicRuleFromLogResult"sv, move(result));
    };

    auto action = parse_dynamic_blocking_action(action_text->bytes_as_string_view());
    if (!action.has_value()) {
        send_failure("Choose Block, Allow, or Noop for this rule."_string);
        return;
    }

    auto session = settings_ui_session(client(), page_id());
    if (!session.has_value()) {
        send_failure("This settings page has no active browsing session."_string);
        return;
    }
    if (lifetime != "temporary"sv && lifetime != "permanent"sv) {
        send_failure("Choose a temporary session rule or a permanent profile rule."_string);
        return;
    }
    if (lifetime == "permanent"sv && session->is_private() == IsPrivate::Yes) {
        send_failure("Private sessions can create temporary rules only; permanent rules require a normal browsing session."_string);
        return;
    }

    auto entry = resolve_content_blocking_log_rule_entry(session.value(), handle->bytes_as_string_view());
    if (!entry.has_value()) {
        send_failure("This request log entry is stale, cleared, evicted, or belongs to another session. Refresh the log and try again."_string);
        return;
    }
    if (!entry->source_url.has_value()) {
        send_failure("This log entry has no usable source host."_string);
        return;
    }
    auto source_host = content_blocking_log_rule_host(entry->source_url->bytes_as_string_view());
    auto destination_host = content_blocking_log_rule_host(entry->destination_url.bytes_as_string_view());
    if (!source_host.has_value() || !destination_host.has_value()) {
        send_failure("This log entry does not contain supported HTTP(S) or WebSocket hosts."_string);
        return;
    }

    if (lifetime == "temporary"sv) {
        auto prepared = session->prepare_temporary_dynamic_blocking_rule(source_host->bytes_as_string_view(), destination_host->bytes_as_string_view(), "*"sv, action.value(), Application::settings().dynamic_content_blocking_rules());
        if (prepared.is_error()) {
            send_failure(MUST(String::formatted("Unable to prepare a session rule: {}", prepared.error())));
            return;
        }
        auto action_handle = prepared.value().action_handle;
        bool replaced_temporary_cell = prepared.value().replaced_temporary_cell;
        bool overrode_permanent_cell = prepared.value().overrides_permanent_cell;
        auto apply = Application::the().apply_temporary_dynamic_blocking_rule_change(session.value(), prepared.release_value());
        if (apply.is_error()) {
            send_failure(MUST(String::formatted("Unable to apply a session rule: {}", apply.error())));
            return;
        }
        result.set("success"sv, true);
        result.set("lifetime"sv, "temporary"sv);
        result.set("temporaryHandle"sv, action_handle);
        result.set("temporaryRules"sv, temporary_dynamic_rule_json(session.value()));
        result.set("replacedExistingCell"sv, replaced_temporary_cell);
        result.set("overrodePermanentCell"sv, overrode_permanent_cell);
        switch (Application::the().content_blocker_snapshot_sync_state(session.value())) {
        case ContentBlockerSnapshotSyncState::Current:
            result.set("policySyncState"sv, "current"sv);
            break;
        case ContentBlockerSnapshotSyncState::Updating:
            result.set("policySyncState"sv, "updating"sv);
            break;
        case ContentBlockerSnapshotSyncState::Degraded:
            result.set("policySyncState"sv, "degraded"sv);
            break;
        }
        result.set("message"sv, replaced_temporary_cell ? "Updated this session's temporary host-pair rule."sv : "Applied a temporary host-pair rule to this browsing session."sv);
        async_send_message("dynamicRuleFromLogResult"sv, move(result));
        return;
    }

    auto& settings = Application::settings();
    Web::DynamicContentBlockingRules rules;
    auto imported = rules.replace_rules(settings.dynamic_content_blocking_rules());
    if (imported.is_error() || !imported.value().diagnostics.is_empty()) {
        send_failure("Saved dynamic rules could not be parsed; no rule was changed."_string);
        return;
    }
    auto previous_rule_count = rules.rule_count();
    if (auto set = rules.set_rule(source_host->bytes_as_string_view(), destination_host->bytes_as_string_view(), "*"sv, action.value()); set.is_error()) {
        send_failure("The selected host pair cannot be represented as a dynamic rule."_string);
        return;
    }
    bool replaced_existing_cell = rules.rule_count() == previous_rule_count;

    auto rule_line = String::formatted("{} {} * {}\n", source_host.value(), destination_host.value(), dynamic_blocking_action_name(action.value()));
    if (rule_line.is_error()) {
        send_failure("Unable to format the dynamic rule."_string);
        return;
    }
    auto current_rules = settings.dynamic_content_blocking_rules();
    auto needs_separator = !current_rules.is_empty() && !current_rules.ends_with('\n');
    auto extra_bytes = rule_line.value().bytes().size() + (needs_separator ? 1 : 0);
    if (extra_bytes > Web::DynamicContentBlockingRules::maximum_import_bytes
        || current_rules.bytes().size() > Web::DynamicContentBlockingRules::maximum_import_bytes - extra_bytes) {
        send_failure("Dynamic rules reached the 1 MiB size limit; no rule was changed."_string);
        return;
    }
    StringBuilder builder;
    if (builder.try_append(current_rules.bytes()).is_error()
        || (needs_separator && builder.try_append('\n').is_error())
        || builder.try_append(rule_line.value().bytes()).is_error()) {
        send_failure("Unable to build the dynamic rule update."_string);
        return;
    }
    auto updated_rules = builder.to_string();
    if (updated_rules.is_error()) {
        send_failure("Unable to build the dynamic rule update."_string);
        return;
    }
    auto update = Application::the().set_dynamic_content_blocking_rules(updated_rules.release_value());
    if (update.is_error()) {
        send_failure("Unable to persist the profile dynamic rules; no rule was saved."_string);
        return;
    }

    auto saved_rules = settings.dynamic_content_blocking_rules();
    result.set("success"sv, true);
    result.set("rules"sv, saved_rules);
    result.set("replacedExistingCell"sv, replaced_existing_cell);
    switch (Application::the().content_blocker_snapshot_sync_state(session.value())) {
    case ContentBlockerSnapshotSyncState::Current:
        result.set("policySyncState"sv, "current"sv);
        break;
    case ContentBlockerSnapshotSyncState::Updating:
        result.set("policySyncState"sv, "updating"sv);
        break;
    case ContentBlockerSnapshotSyncState::Degraded:
        result.set("policySyncState"sv, "degraded"sv);
        break;
    }
    result.set("message"sv, replaced_existing_cell ? "Saved; an existing host-pair rule was updated."sv : "Saved a new host-pair rule to the profile."sv);
    async_send_message("dynamicRuleFromLogResult"sv, move(result));
}

void SettingsUI::revert_temporary_dynamic_rule(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto request_id = value.as_object().get_u64("requestId"sv);
    auto handle = value.as_object().get_string("temporaryHandle"sv);
    if (!request_id.has_value() || *request_id == 0 || !handle.has_value() || handle->bytes().size() > 128)
        return;

    JsonObject result;
    result.set("requestId"sv, *request_id);
    auto session = settings_ui_session(client(), page_id());
    auto send_failure = [&](String message) {
        result.set("success"sv, false);
        result.set("message"sv, move(message));
        async_send_message("temporaryDynamicRuleResult"sv, move(result));
    };
    if (!session.has_value()) {
        send_failure("Settings page session is unavailable."_string);
        return;
    }
    auto prepared = session->prepare_revert_temporary_dynamic_blocking_rule(handle->bytes_as_string_view(), Application::settings().dynamic_content_blocking_rules());
    if (prepared.is_error()) {
        send_failure(MUST(String::formatted("Unable to prepare the revert: {}", prepared.error())));
        return;
    }
    auto apply = Application::the().apply_temporary_dynamic_blocking_rule_change(session.value(), prepared.release_value());
    if (apply.is_error()) {
        send_failure(MUST(String::formatted("Unable to revert the temporary rule: {}", apply.error())));
        return;
    }
    result.set("success"sv, true);
    result.set("temporaryRules"sv, temporary_dynamic_rule_json(session.value()));
    switch (Application::the().content_blocker_snapshot_sync_state(session.value())) {
    case ContentBlockerSnapshotSyncState::Current:
        result.set("policySyncState"sv, "current"sv);
        break;
    case ContentBlockerSnapshotSyncState::Updating:
        result.set("policySyncState"sv, "updating"sv);
        break;
    case ContentBlockerSnapshotSyncState::Degraded:
        result.set("policySyncState"sv, "degraded"sv);
        break;
    }
    result.set("message"sv, "Temporary rule reverted; the current permanent rule is active again."sv);
    async_send_message("temporaryDynamicRuleResult"sv, move(result));
}

void SettingsUI::set_content_blocking_log_enabled(JsonValue const& value)
{
    if (!value.is_object())
        return;
    auto request_id = value.as_object().get_u64("requestId"sv);
    auto enabled = value.as_object().get_bool("enabled"sv);
    if (!request_id.has_value() || !enabled.has_value())
        return;

    JsonObject result;
    result.set("requestId"sv, *request_id);
    auto session = settings_ui_session(client(), page_id());
    if (!session.has_value()) {
        result.set("success"sv, false);
        result.set("message"sv, "Settings page session is unavailable."sv);
    } else {
        auto update = session->set_content_blocking_log_enabled(*enabled);
        result.set("success"sv, !update.is_error());
        result.set("message"sv, update.is_error() ? MUST(String::formatted("Unable to change logging state: {}", update.error())) : "Request log state updated."_string);
        if (!update.is_error()) {
            broadcast_log_capture_state(*session);
            result.set("enabled"sv, session->content_blocking_log().enabled());
            result.set("dropped"sv, session->content_blocking_log().totals().dropped);
        }
    }
    async_send_message("contentBlockingLogResult"sv, move(result));
}

void SettingsUI::clear_content_blocking_log(JsonValue const& value)
{
    auto request_id = value.is_object() ? value.as_object().get_u64("requestId"sv) : Optional<u64> {};
    if (!request_id.has_value())
        return;

    JsonObject result;
    result.set("requestId"sv, *request_id);
    auto session = settings_ui_session(client(), page_id());
    if (!session.has_value()) {
        result.set("success"sv, false);
        result.set("message"sv, "Settings page session is unavailable."sv);
    } else {
        auto update = session->clear_content_blocking_log();
        result.set("success"sv, !update.is_error());
        result.set("message"sv, update.is_error() ? MUST(String::formatted("Unable to clear request log: {}", update.error())) : "Request log cleared."_string);
        if (!update.is_error()) {
            broadcast_log_capture_state(*session);
            result.set("enabled"sv, session->content_blocking_log().enabled());
            result.set("dropped"sv, session->content_blocking_log().totals().dropped);
        }
    }
    async_send_message("contentBlockingLogResult"sv, move(result));
}

void SettingsUI::report_content_blocker_result(String operation, String message)
{
    JsonObject result;
    result.set("operation"sv, move(operation));
    result.set("message"sv, move(message));
    async_send_message("contentBlockerResult"sv, result);
}

void SettingsUI::set_dns_settings(JsonValue const& dns_settings)
{
    auto is_automatic = dns_settings.is_object() && dns_settings.as_object().get_bool("auto"sv).value_or(false);
    Application::settings().set_dns_settings(Settings::parse_dns_settings(dns_settings), false, is_automatic);
}

// Finds the preferred way to ask the DNS server that the page names, { server: string, port: u16 } where a port of 0
// means the default one, and tells the page what it is, if any:
// { asked: { server, port }, detected?: { type: "udp" | "tls" | "https", server: string, port: u16, path?: string } }
void SettingsUI::detect_dns_server(JsonValue const& data)
{
    if (!data.is_object())
        return;

    // The page waits for an answer, so it gets one whatever happens.
    auto report_nothing_detected = [this, &data] {
        JsonObject result;
        result.set("asked"sv, data);
        async_send_message("loadDetectedDNSServer"sv, move(result));
    };

    auto server = data.as_object().get_string("server"sv);
    auto port = data.as_object().get_u16("port"sv);
    if (!server.has_value() || !port.has_value()) {
        report_nothing_detected();
        return;
    }

    auto instance = Application::request_server_manager().browser_instance(Application::default_session());
    if (instance.is_error()) {
        dbgln("Failed to detect the DNS server: {}", instance.error());
        report_nothing_detected();
        return;
    }

    auto& control_client = instance.value()->control_client();
    control_client.detect_dns_server(server->to_byte_string(), *port)
        ->when_resolved([weak_this = make_weak_ptr<SettingsUI>(), asked = data.as_object()](ByteString const& detected) mutable {
            JsonObject result;
            result.set("asked"sv, move(asked));

            if (auto url = URL::Parser::basic_parse(detected); url.has_value() && url->scheme().is_one_of("udp"sv, "tls"sv, "https"sv)) {
                auto host = url->serialized_host().to_byte_string();
                if (host.starts_with('[') && host.ends_with(']'))
                    host = host.substring(1, host.length() - 2);

                JsonObject server;
                server.set("type"sv, url->scheme());
                server.set("server"sv, MUST(String::from_byte_string(host)));
                server.set("port"sv, url->port_or_default());
                if (url->scheme() == "https"sv)
                    server.set("path"sv, url->serialize_path());
                result.set("detected"sv, move(server));
            }

            if (auto self = weak_this.strong_ref())
                self->async_send_message("loadDetectedDNSServer"sv, move(result));
        })
        .when_rejected([weak_this = make_weak_ptr<SettingsUI>(), asked = data.as_object()](Error const& error) mutable {
            dbgln("Failed to detect the DNS server: {}", error);

            JsonObject result;
            result.set("asked"sv, move(asked));

            if (auto self = weak_this.strong_ref())
                self->async_send_message("loadDetectedDNSServer"sv, move(result));
        });
}

}
