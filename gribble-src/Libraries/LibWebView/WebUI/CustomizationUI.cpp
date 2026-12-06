/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/JsonArray.h>
#include <AK/Checked.h>
#include <AK/HashTable.h>
#include <AK/LexicalPath.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibURL/Parser.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/NetworkFetch.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/Customization/UserscriptMetadata.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
#include <LibWebCommon/Customization/UserCSSVariables.h>
#include <LibWebView/Profile.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/CustomizationUI.h>

namespace WebView {

static constexpr size_t MAX_MANAGER_FRAME_BYTES = 13 * 1024 * 1024;
static constexpr size_t MAX_BACKUP_SERIALIZED_BYTES = 12 * 1024 * 1024;
static constexpr size_t MAX_BACKUP_SOURCE_AND_VALUE_BYTES = 10 * 1024 * 1024;
static constexpr size_t MAX_REQUEST_ID_BYTES = 64;
static constexpr size_t MAX_RESPONSE_ERROR_BYTES = 1024;
static constexpr size_t MAX_STORED_VALUE_KEY_PAGE = 10;
static constexpr size_t MAX_STORED_VALUE_REVEAL_BYTES = 32 * 1024;
static constexpr size_t MAX_BACKUP_VALUE_KEY_BYTES = 1024;
static constexpr size_t MAX_BACKUP_VALUE_BYTES = 1024 * 1024;
static constexpr size_t MAX_BACKUP_VALUE_COUNT = 10'000;
static constexpr size_t MAX_BACKUP_VALUE_TOTAL_BYTES = 16 * 1024 * 1024;
static constexpr size_t MAX_MATCH_PREVIEW_URL_BYTES = 8192;
static constexpr size_t MAX_SITE_OVERRIDE_URL_BYTES = 8192;

static Optional<Customization::Kind> kind_from_json(JsonValue const& value)
{
    if (!value.is_string())
        return {};
    if (value.as_string() == "script"sv)
        return Customization::Kind::Script;
    if (value.as_string() == "style"sv)
        return Customization::Kind::Style;
    return {};
}

static StringView kind_name(Customization::Kind kind)
{
    return kind == Customization::Kind::Script ? "script"sv : "style"sv;
}

static bool would_exceed_limit(size_t current, size_t addition, size_t limit)
{
    return addition > limit || current > limit - addition;
}

template<typename StringType>
static bool valid_request_id(Optional<StringType> const& request_id)
{
    if (!request_id.has_value() || request_id->is_empty() || request_id->bytes().size() > MAX_REQUEST_ID_BYTES)
        return false;
    for (auto ch : request_id->bytes()) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'))
            return false;
    }
    return true;
}

static Optional<i64> positive_decimal_string(JsonObject const& object, StringView key)
{
    auto text = object.get_string(key);
    if (!text.has_value() || text->is_empty() || text->bytes().size() > 19)
        return {};
    auto value = text->bytes_as_string_view().to_number<i64>();
    if (!value.has_value() || value.value() <= 0)
        return {};
    auto canonical = String::formatted("{}", value.value());
    if (canonical.is_error() || canonical.value() != text.value())
        return {};
    return value.value();
}

static String bounded_error_text(StringView operation, Error const& error)
{
    auto text = MUST(String::formatted("{}: {}", operation, error.string_literal()));
    auto length = min(text.bytes().size(), MAX_RESPONSE_ERROR_BYTES);
    while (length > 0) {
        auto bounded = String::from_utf8(text.bytes().slice(0, length));
        if (!bounded.is_error())
            return bounded.release_value();
        --length;
    }
    if (text.bytes().size() > MAX_RESPONSE_ERROR_BYTES)
        return "Customization operation failed"_string;
    return text;
}

static String bounded_message(StringView message)
{
    auto length = min(message.bytes().size(), MAX_RESPONSE_ERROR_BYTES);
    while (length > 0) {
        auto bounded = String::from_utf8(message.bytes().slice(0, length));
        if (!bounded.is_error())
            return bounded.release_value();
        --length;
    }
    return {};
}

static String user_style_update_success_message(StringView message)
{
    return bounded_message(MUST(String::formatted("{} Matching open pages update automatically.", message)));
}

static void append_preview(JsonObject& object, Customization::SourcePreview const& preview)
{
    object.set("kind"sv, kind_name(preview.kind));
    object.set("name"sv, preview.name);
    object.set("version"sv, preview.version);
    object.set("description"sv, preview.description);
    object.set("valid"sv, preview.valid);
    object.set("executionStatus"sv, preview.kind == Customization::Kind::Script ? "Runs on matching pages once saved and enabled"sv : "Applies to matching pages; successful edits also update open HTML documents without navigation"sv);

    JsonArray grants;
    for (auto const& grant : preview.requested_grants)
        grants.must_append(grant);
    object.set("requestedGrants"sv, move(grants));

    JsonArray dependencies;
    for (auto const& dependency : preview.dependencies)
        dependencies.must_append(dependency);
    object.set("dependencies"sv, move(dependencies));

    JsonArray resources;
    for (auto const& resource : preview.resources) {
        JsonObject entry;
        entry.set("name"sv, resource.name);
        entry.set("url"sv, resource.url);
        entry.set("line"sv, resource.line);
        resources.must_append(move(entry));
    }
    object.set("resources"sv, move(resources));
    object.set("resourceCount"sv, preview.total_resources);

    JsonArray unknown;
    for (auto const& directive : preview.unknown_metadata)
        unknown.must_append(directive);
    object.set("unknownMetadata"sv, move(unknown));

    JsonArray variables;
    for (auto const& variable : preview.variables)
        variables.must_append(variable);
    object.set("variables"sv, move(variables));

    JsonArray diagnostics;
    for (auto const& diagnostic : preview.diagnostics) {
        JsonObject entry;
        entry.set("code"sv, diagnostic.code);
        entry.set("message"sv, diagnostic.message);
        entry.set("line"sv, diagnostic.line);
        entry.set("severity"sv, diagnostic.is_error ? "error"sv : "warning"sv);
        diagnostics.must_append(move(entry));
    }
    object.set("diagnostics"sv, move(diagnostics));
}

static String execution_status_for(Customization::Kind kind, bool enabled, bool policy_lookup_failed, bool has_restrictions)
{
    if (!enabled)
        return "Disabled"_string;

    if (policy_lookup_failed)
        return "Omitted from new documents: site restriction state could not be checked safely"_string;
    if (has_restrictions)
        return kind == Customization::Kind::Script
            ? "Runs on matching browser-owned one-hop navigations except disabled hosts; other navigations are conservatively omitted"_string
            : "Applied on matching web documents except disabled hosts"_string;

    if (kind == Customization::Kind::Script)
        return "Runs on matching pages"_string;
    return "Applied on new matching documents; existing pages update on navigation"_string;
}

static void append_summary(JsonArray& summaries, Customization::Summary const& summary, String const& execution_status, Optional<bool> has_site_overrides)
{
    JsonObject object;
    object.set("id"sv, summary.id);
    object.set("kind"sv, kind_name(summary.kind));
    object.set("name"sv, summary.name);
    object.set("version"sv, summary.version);
    object.set("order"sv, summary.order);
    object.set("enabled"sv, summary.enabled);
    object.set("hasLocalEdits"sv, summary.has_local_edits);
    object.set("activeRevision"sv, summary.active_revision);
    object.set("orderGeneration"sv, summary.order_generation);
    object.set("installationIncarnation"sv, summary.installation_incarnation);
    object.set("mutationGeneration"sv, MUST(String::formatted("{}", summary.mutation_generation)));
    object.set("executionStatus"sv, execution_status);
    if (has_site_overrides.has_value())
        object.set("hasSiteOverrides"sv, *has_site_overrides);
    summaries.must_append(move(object));
}

OwnPtr<IPC::Message> CustomizationUI::try_parse_message(IPC::ReceivedMessageBytes const& received_bytes, Queue<IPC::Attachment>& attachments)
{
    if (received_bytes.bytes().size() > MAX_MANAGER_FRAME_BYTES || !attachments.is_empty()) {
        warnln("Rejected oversized or attachment-bearing customization WebUI message");
        return nullptr;
    }
    return WebUI::try_parse_message(received_bytes, attachments);
}

ErrorOr<Customization::Manager*> CustomizationUI::manager()
{
    if (!has_client())
        return Error::from_string_literal("Customization page is disconnected");
    auto* page = client().page(page_id());
    if (!page)
        return Error::from_string_literal("Customization page is no longer available");
    return page->view().session().ensure_customization_manager(Application::profile().paths().data);
}

HistoryStore* CustomizationUI::history_for_favicons()
{
    auto* page = client().page(page_id());
    if (!page || page->view().is_private() == IsPrivate::Yes || Application::browser_options().disable_sql_database == DisableSQLDatabase::Yes)
        return nullptr;
    if (m_favicon_history)
        return m_favicon_history.ptr();

    // Qt owns history writes. Read the existing profile database on a separate connection
    // without running migrations or creating a history database for headless sessions.
    auto const& directory = Application::profile().paths().data;
    if (!FileSystem::exists(LexicalPath::join(directory, "History.db"sv).string()))
        return nullptr;
    auto database = Database::Database::create(directory, "History"sv);
    if (database.is_error())
        return nullptr;
    auto history = HistoryStore::create(*database.value());
    if (!history.is_error())
        m_favicon_history = history.release_value();
    return m_favicon_history.ptr();
}

static String favicon_site(URL::URL const& url)
{
    if (url.port().has_value())
        return MUST(String::formatted("{}:{}", url.serialized_host(), *url.port()));
    return MUST(String::from_utf8(url.serialized_host()));
}

static Vector<String> favicon_sites_for_source(Customization::Installation const& installation)
{
    Vector<String> sites;
    auto add_pattern = [&](StringView pattern) {
        if (sites.size() == 4)
            return;
        auto scheme_end = pattern.find("://"sv);
        if (!scheme_end.has_value())
            return;
        auto scheme = pattern.substring_view(0, *scheme_end);
        if (!scheme.is_one_of("http"sv, "https"sv, "*"sv))
            return;
        auto authority = pattern.substring_view(*scheme_end + 3);
        for (auto delimiter : { '/', '?', '#' }) {
            if (auto end = authority.find(delimiter); end.has_value())
                authority = authority.substring_view(0, *end);
        }
        if (authority.starts_with("*."sv))
            authority = authority.substring_view(2);
        if (authority.ends_with(":*"sv))
            authority = authority.substring_view(0, authority.length() - 2);
        if (authority.is_empty() || authority.contains('*') || authority.contains('@'))
            return;
        auto origin = URL::Parser::basic_parse(MUST(String::formatted("{}://{}/", scheme == "*"sv ? "https"sv : scheme, authority)));
        if (!origin.has_value() || origin->serialized_host().is_empty())
            return;
        auto site = favicon_site(*origin);
        if (!sites.contains_slow(site))
            sites.append(move(site));
    };
    if (installation.kind == Customization::Kind::Script) {
        auto parsed = Customization::parse_userscript_metadata(installation.source);
        if (parsed.metadata.has_value()) {
            for (auto const& pattern : parsed.metadata->matches)
                add_pattern(pattern);
            for (auto const& pattern : parsed.metadata->includes)
                add_pattern(pattern);
        }
    } else {
        using Kind = Web::Customization::UserCSSSectionConditionKind;
        auto parsed = Web::Customization::UserCSSSectionSet::parse(installation.source);
        if (!parsed.is_error() && parsed.value().is_valid()) {
            for (auto const& section : parsed.value().sections()) {
                for (auto const& condition : section.conditions) {
                    if (condition.kind == Kind::Domain)
                        add_pattern(MUST(String::formatted("https://{}/", condition.value)));
                    else if (condition.kind == Kind::Url || condition.kind == Kind::UrlPrefix)
                        add_pattern(condition.value);
                }
            }
        }
    }
    return sites;
}

Optional<CustomizationUI::SiteFaviconAsset> CustomizationUI::site_favicon(Customization::Manager& manager, Customization::Summary const& item, HistoryStore& history)
{
    // Keep reparsing out of search and filter requests for the same revision.
    auto targets = m_icon_targets.find(item.installation_incarnation);
    if (targets == m_icon_targets.end() || targets->value.revision != item.active_revision) {
        auto active = manager.active(item.id);
        if (active.is_error() || !active.value().has_value() || active.value()->revision != item.active_revision || active.value()->installation_incarnation != item.installation_incarnation)
            return {};
        if (m_icon_targets.size() >= 256)
            m_icon_targets.clear();
        m_icon_targets.set(item.installation_incarnation, IconTargets { item.active_revision, favicon_sites_for_source(active.value()->installation) });
        targets = m_icon_targets.find(item.installation_incarnation);
    }
    for (auto const& site : targets->value.sites) {
        auto cached = manager.store().site_favicon(item, site);
        if (cached.is_error())
            continue;
        auto icon = move(cached.value().png_base64);
        if (cached.value().may_refresh) {
            // Use icons already obtained by ordinary browsing. Opening a library never
            // triggers requests to URLs derived from installed source.
            for (auto const& entry : history.list_entries(site, 0, 16)) {
                if (!entry.favicon_png.has_value() || entry.favicon_png->size() > Customization::Store::maximum_site_favicon_png_bytes)
                    continue;
                auto url = URL::Parser::basic_parse(entry.url);
                if (!url.has_value() || !url->scheme().is_one_of("http"sv, "https"sv) || favicon_site(*url) != site)
                    continue;
                auto encoded = encode_base64(entry.favicon_png->bytes());
                if (encoded.is_error())
                    continue;
                icon = encoded.release_value();
                break;
            }
            if (!icon.is_empty())
                (void)manager.store().cache_site_favicon(site, icon);
        }
        if (!icon.is_empty())
            return SiteFaviconAsset { site, move(icon) };
    }
    return {};
}

void CustomizationUI::register_interfaces()
{
    register_interface("listCustomizations"sv, [this](auto const& data) { list_customizations(data); });
    register_interface("getCustomization"sv, [this](auto const& data) { get_customization(data); });
    register_interface("previewCustomizationMatch"sv, [this](auto const& data) { preview_script_match(data); });
    register_interface("previewCustomizationUserStyleSections"sv, [this](auto const& data) { preview_user_style_sections(data); });
    register_interface("listCustomizationValueKeys"sv, [this](auto const& data) { list_stored_value_keys(data); });
    register_interface("revealCustomizationValue"sv, [this](auto const& data) { reveal_stored_value(data); });
    register_interface("deleteCustomizationValue"sv, [this](auto const& data) { delete_stored_value(data); });
    register_interface("previewCustomizationSource"sv, [this](auto const& data) { preview_source(data); });
    register_interface("stageCustomization"sv, [this](auto const& data) { stage_source(data); });
    register_interface("stageCustomizationImport"sv, [this](auto const& data) { stage_import(data); });
    register_interface("promoteCustomization"sv, [this](auto const& data) { promote(data); });
    register_interface("cancelCustomizationReview"sv, [this](auto const& data) { cancel_review(data); });
    register_interface("setCustomizationEnabled"sv, [this](auto const& data) { set_enabled(data); });
    register_interface("setCustomizationSiteDisabled"sv, [this](auto const& data) { set_site_disabled(data); });
    register_interface("moveCustomization"sv, [this](auto const& data) { move_customization(data); });
    register_interface("rollbackCustomization"sv, [this](auto const& data) { rollback(data); });
    register_interface("removeCustomization"sv, [this](auto const& data) { remove(data); });
    register_interface("installCustomizationFromUrl"sv, [this](auto const& data) { install_from_url(data); });
    register_interface("checkCustomizationUpdate"sv, [this](auto const& data) { check_update(data); });
    register_interface("listCustomizationMenuCommands"sv, [this](auto const& data) { list_menu_commands(data); });
    register_interface("invokeCustomizationMenuCommand"sv, [this](auto const& data) { invoke_menu_command(data); });
    register_interface("getCustomizationStyleVariables"sv, [this](auto const& data) { get_style_variables(data); });
    register_interface("setCustomizationStyleVariables"sv, [this](auto const& data) { set_style_variables(data); });
    register_interface("recompileCustomizationStyle"sv, [this](auto const& data) { recompile_style(data); });
    register_interface("validateCustomizationStyleVariableImport"sv, [this](auto const& data) { validate_style_variable_import(data); });
    register_interface("exportCustomizationBackup"sv, [this](auto const& data) { export_backup(data); });
    register_interface("getCustomizationRuntimeStatus"sv, [this](auto const& data) { runtime_status(data); });
}

void CustomizationUI::list_stored_value_keys(JsonValue const& request)
{
    auto response_name = "customizationValueKeysListed"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Value-key request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto offset = object.get_integer<size_t>("offset"sv);
    auto limit = object.get_integer<size_t>("limit"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !offset.has_value() || !limit.has_value() || *limit == 0 || *limit > MAX_STORED_VALUE_KEY_PAGE) {
        report_error(response_name, request, "Invalid value-key request"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, "Customization values are unavailable"sv);
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value() || active.value()->installation.kind != Customization::Kind::Script) {
        report_error(response_name, request, "Stored values are available only for an installed userscript"sv);
        return;
    }
    auto keys = manager_result.value()->store().list_value_keys(*id, *offset, *limit);
    if (keys.is_error()) {
        report_error(response_name, request, "Unable to list stored value keys"sv);
        return;
    }
    JsonArray key_array;
    for (auto const& key : keys.value().keys)
        key_array.must_append(key);
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("id"sv, *id);
    result.set("revision"sv, active.value()->revision);
    result.set("offset"sv, *offset);
    result.set("limit"sv, *limit);
    result.set("hasMore"sv, keys.value().has_more);
    result.set("keys"sv, move(key_array));
    auto serialized = result.serialized();
    if (serialized.bytes().size() > 128 * 1024) {
        report_error(response_name, request, "Value-key response exceeds its 128 KiB limit"sv);
        return;
    }
    async_send_message(response_name, move(result));
}

void CustomizationUI::delete_stored_value(JsonValue const& request)
{
    auto response_name = "customizationValueDeleted"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Value deletion request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto key = object.get_string("key"sv);
    auto revision = object.get_integer<u32>("revision"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !key.has_value() || key->is_empty() || key->bytes().size() > 1024 || !revision.has_value()) {
        report_error(response_name, request, "Invalid value deletion request"sv);
        return;
    }
    auto runtime_result = runtime();
    if (runtime_result.is_error()) {
        report_error(response_name, request, "Stored values are unavailable"sv);
        return;
    }
    auto removed = runtime_result.value()->remove_value_from_manager(*id, *revision, *key);
    if (removed.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to delete stored value"sv, removed.error()));
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("id"sv, *id);
    result.set("revision"sv, *revision);
    async_send_message(response_name, move(result));
}

void CustomizationUI::reveal_stored_value(JsonValue const& request)
{
    auto response_name = "customizationValueRevealed"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Value reveal request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto key = object.get_string("key"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !key.has_value() || key->is_empty() || key->bytes().size() > 1024) {
        report_error(response_name, request, "Invalid value reveal request"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, "Customization values are unavailable"sv);
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value() || active.value()->installation.kind != Customization::Kind::Script) {
        report_error(response_name, request, "Stored values are available only for an installed userscript"sv);
        return;
    }
    auto value = manager_result.value()->store().get_value(*id, *key);
    if (value.is_error() || !value.value().has_value()) {
        report_error(response_name, request, "Stored value is unavailable"sv);
        return;
    }
    if (value.value()->data.bytes().size() > MAX_STORED_VALUE_REVEAL_BYTES) {
        report_error(response_name, request, "Stored value exceeds the 32 KiB reveal limit"sv);
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("id"sv, *id);
    result.set("key"sv, value.value()->key);
    result.set("value"sv, value.value()->data);
    result.set("revision"sv, value.value()->revision);
    async_send_message(response_name, move(result));
}

void CustomizationUI::report_error(StringView response_name, JsonValue const& request, StringView message)
{
    JsonObject result;
    if (request.is_object()) {
        if (auto request_id = request.as_object().get_string("requestId"sv); valid_request_id(request_id))
            result.set("requestId"sv, *request_id);
    }
    result.set("success"sv, false);
    result.set("message"sv, bounded_message(message));
    async_send_message(response_name, move(result));
}

void CustomizationUI::list_customizations(JsonValue const& request)
{
    auto response_name = "customizationsListed"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "List request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto offset = object.get_integer<size_t>("offset"sv);
    auto limit = object.get_integer<size_t>("limit"sv);
    auto query = object.get_string("query"sv);
    StringView query_view = query.has_value() ? query->bytes_as_string_view() : ""sv;
    auto kind_text = object.get_string("kind"sv);
    auto enabled_filter = object.get_bool("enabled"sv);
    auto scope_filter = object.get_bool("hasSiteOverrides"sv);
    auto sort_text = object.get_string("sortOrder"sv);
    Optional<Customization::Kind> kind;
    auto sort_order = Customization::SummarySortOrder::ExecutionOrder;
    bool invalid_sort_order = false;
    if (kind_text.has_value()) {
        if (*kind_text == "script"sv)
            kind = Customization::Kind::Script;
        else if (*kind_text == "style"sv)
            kind = Customization::Kind::Style;
    }
    if (sort_text.has_value()) {
        if (*sort_text == "name"sv)
            sort_order = Customization::SummarySortOrder::Name;
        else if (*sort_text != "execution"sv)
            invalid_sort_order = true;
    }
    if (!valid_request_id(request_id) || !offset.has_value() || !limit.has_value() || *limit == 0 || *limit > 100 || query_view.bytes().size() > 128 || String::from_utf8(query_view).is_error() || (kind_text.has_value() && !kind.has_value()) || (object.has("enabled"sv) && !enabled_filter.has_value()) || (object.has("hasSiteOverrides"sv) && !scope_filter.has_value()) || (object.has("sortOrder"sv) && !sort_text.has_value()) || invalid_sort_order) {
        report_error(response_name, request, "Invalid request ID or page bounds"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto summaries = manager_result.value()->list_page(query_view, kind, *offset, *limit, enabled_filter, scope_filter, sort_order);
    if (summaries.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to list customizations"sv, summaries.error()));
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("offset"sv, *offset);
    result.set("limit"sv, *limit);
    result.set("query"sv, query_view);
    result.set("kind"sv, kind.has_value() ? (*kind == Customization::Kind::Script ? "script"sv : "style"sv) : ""sv);
    result.set("hasMore"sv, summaries.value().has_more);
    JsonArray items;
    JsonObject favicon_sites;
    JsonObject favicon_items;
    size_t favicon_bytes = 0;
    auto* history = history_for_favicons();
    for (auto const& summary : summaries.value().items) {
        auto status = execution_status_for(summary.kind, summary.enabled, false, summary.has_site_overrides);
        append_summary(items, summary, status, summary.has_site_overrides);
        if (!history)
            continue;
        if (auto icon = site_favicon(*manager_result.value(), summary, *history); icon.has_value()) {
            auto existing = favicon_sites.get_string(icon->site);
            auto existing_bytes = existing.has_value() ? existing->bytes().size() : 0;
            auto new_bytes = icon->png.bytes().size();
            if (!would_exceed_limit(favicon_bytes - existing_bytes, new_bytes, 32 * KiB)) {
                favicon_bytes = favicon_bytes - existing_bytes + new_bytes;
                favicon_sites.set(icon->site, move(icon->png));
            }
            if (favicon_sites.has(icon->site))
                favicon_items.set(summary.id, move(icon->site));
        }
    }
    result.set("items"sv, move(items));
    JsonObject favicons;
    favicons.set("icons"sv, move(favicon_sites));
    favicons.set("items"sv, move(favicon_items));
    result.set("siteFavicons"sv, move(favicons));
    auto serialized = result.serialized();
    if (serialized.bytes().size() > 128 * 1024) {
        result.remove("siteFavicons"sv);
        serialized = result.serialized();
    }
    if (serialized.bytes().size() > 128 * 1024) {
        report_error(response_name, request, "Customization list response exceeds 128 KiB"sv);
        return;
    }
    async_send_message(response_name, move(result));
}

void CustomizationUI::get_customization(JsonValue const& request)
{
    auto response_name = "customizationLoaded"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Read request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    if (!valid_request_id(request_id) || !id.has_value()) {
        report_error(response_name, request, "Invalid request ID or installation ID"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto installation = manager_result.value()->active(*id);
    if (installation.is_error() || !installation.value().has_value()) {
        report_error(response_name, request, "Customization is unavailable"sv);
        return;
    }
    auto const& record = *installation.value();
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("id"sv, record.installation.id);
    result.set("kind"sv, kind_name(record.installation.kind));
    result.set("name"sv, record.installation.name);
    result.set("version"sv, record.installation.version);
    result.set("revision"sv, record.revision);
    result.set("activeRevision"sv, record.revision);
    result.set("installationIncarnation"sv, record.installation_incarnation);
    result.set("mutationGeneration"sv, MUST(String::formatted("{}", record.mutation_generation)));
    result.set("order"sv, record.installation.order);
    result.set("source"sv, record.installation.source);
    result.set("hasLocalEdits"sv, record.installation.has_local_edits);
    result.set("enabled"sv, record.installation.enabled);
    auto disabled_sites = manager_result.value()->disabled_sites(record.installation.id);
    if (disabled_sites.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to read site exclusions"sv, disabled_sites.error()));
        return;
    }
    JsonArray disabled_hosts;
    for (auto const& host : disabled_sites.value())
        disabled_hosts.must_append(host);
    result.set("disabledHosts"sv, move(disabled_hosts));
    Vector<String> installation_ids;
    if (record.installation.enabled)
        installation_ids.append(record.installation.id);
    auto restricted_installations = manager_result.value()->installations_with_site_overrides(installation_ids);
    result.set("executionStatus"sv, execution_status_for(record.installation.kind, record.installation.enabled, restricted_installations.is_error(),
        !restricted_installations.is_error() && restricted_installations.value().contains_slow(record.installation.id)));
    auto serialized = result.serialized();
    if (serialized.bytes().size() > MAX_MANAGER_FRAME_BYTES) {
        report_error(response_name, request, "Customization source response exceeds the 13 MiB frame limit"sv);
        return;
    }
    async_send_message(response_name, move(result));
}

void CustomizationUI::preview_script_match(JsonValue const& request)
{
    auto response_name = "customizationMatchPreview"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Match preview request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto incarnation = object.get_string("installationIncarnation"sv);
    auto revision = object.get_integer<u32>("activeRevision"sv);
    auto url_text = object.get_string("url"sv);
    auto is_subframe = object.get_bool("isSubframe"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !incarnation.has_value() || incarnation->is_empty() || !revision.has_value() || !url_text.has_value()
        || !is_subframe.has_value() || url_text->is_empty() || url_text->bytes().size() > MAX_MATCH_PREVIEW_URL_BYTES) {
        report_error(response_name, request, "Match preview requires an installation, revision, frame type, and URL up to 8192 bytes"sv);
        return;
    }
    auto url = URL::Parser::basic_parse(*url_text);
    if (!url.has_value()) {
        report_error(response_name, request, "Enter a valid absolute URL"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to preview userscript match"sv, manager_result.error()));
        return;
    }
    auto matched = manager_result.value()->preview_script_match(*id, *incarnation, *revision, *url, *is_subframe);
    if (matched.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to preview userscript match"sv, matched.error()));
        return;
    }

    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("id"sv, *id);
    result.set("installationIncarnation"sv, *incarnation);
    result.set("activeRevision"sv, *revision);
    result.set("isSubframe"sv, *is_subframe);
    result.set("matches"sv, matched.value());
    async_send_message(response_name, move(result));
}

void CustomizationUI::preview_user_style_sections(JsonValue const& request)
{
    auto response_name = "customizationUserStyleSectionPreview"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "UserCSS section preview request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto incarnation = object.get_string("installationIncarnation"sv);
    auto revision = object.get_integer<u32>("activeRevision"sv);
    auto url_text = object.get_string("url"sv);
    auto section_offset = object.get_integer<size_t>("sectionOffset"sv).value_or(0);
    if (!valid_request_id(request_id) || !id.has_value() || !incarnation.has_value() || incarnation->is_empty() || !revision.has_value()
        || !url_text.has_value() || url_text->is_empty() || url_text->bytes().size() > MAX_MATCH_PREVIEW_URL_BYTES
        || section_offset > Web::Customization::UserCSSSectionSet::maximum_sections) {
        report_error(response_name, request, "UserCSS section preview requires a saved style, revision, and URL up to 8192 bytes"sv);
        return;
    }
    auto url = URL::Parser::basic_parse(*url_text);
    if (!url.has_value()) {
        report_error(response_name, request, "Enter a valid absolute URL"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to preview UserCSS sections"sv, manager_result.error()));
        return;
    }
    auto preview = manager_result.value()->preview_user_style_sections(*id, *incarnation, *revision, *url, section_offset);
    if (preview.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to preview UserCSS sections"sv, preview.error()));
        return;
    }

    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("id"sv, *id);
    result.set("installationIncarnation"sv, *incarnation);
    result.set("activeRevision"sv, *revision);
    result.set("url"sv, *url_text);
    result.set("matchingRanges"sv, preview.value().matching_ranges);
    result.set("totalRanges"sv, preview.value().total_ranges);
    result.set("sectionOffset"sv, preview.value().offset);
    result.set("hasMoreSections"sv, preview.value().has_more);
    JsonArray section_entries;
    for (auto const& section : preview.value().sections) {
        JsonObject entry;
        entry.set("index"sv, section.index);
        entry.set("startLine"sv, section.start_line);
        entry.set("endLine"sv, section.end_line);
        entry.set("matches"sv, section.matches);
        entry.set("scope"sv, section.scope);
        section_entries.must_append(AK::move(entry));
    }
    result.set("sections"sv, move(section_entries));
    async_send_message(response_name, move(result));
}

void CustomizationUI::preview_source(JsonValue const& request)
{
    auto response_name = "customizationPreviewed"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Preview request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto kind_value = object.get("kind"sv);
    auto source = object.get_string("source"sv);
    if (!valid_request_id(request_id) || !kind_value.has_value() || !source.has_value()) {
        report_error(response_name, request, "Invalid preview request fields"sv);
        return;
    }
    auto kind = kind_from_json(*kind_value);
    if (!kind.has_value()) {
        report_error(response_name, request, "Unknown customization kind"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto preview = manager_result.value()->preview_source(*kind, *source);
    if (preview.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to preview source"sv, preview.error()));
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    append_preview(result, preview.value());
    async_send_message(response_name, move(result));
}

void CustomizationUI::stage_source(JsonValue const& request)
{
    auto response_name = "customizationStaged"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Stage request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto kind_value = object.get("kind"sv);
    auto source = object.get_string("source"sv);
    auto id = object.get_string("id"sv);
    auto incarnation = object.get_string("installationIncarnation"sv);
    Optional<i64> mutation_generation;
    if (object.has("mutationGeneration"sv))
        mutation_generation = positive_decimal_string(object, "mutationGeneration"sv);
    auto is_local_edit = object.get_bool("localEdit"sv).value_or(false);
    auto order = object.get_integer<i64>("order"sv).value_or(0);
    auto enabled = object.get_bool("enabled"sv).value_or(true);
    if (!valid_request_id(request_id) || !kind_value.has_value() || !source.has_value()) {
        report_error(response_name, request, "Invalid stage request fields"sv);
        return;
    }
    auto kind = kind_from_json(*kind_value);
    if (!kind.has_value()) {
        report_error(response_name, request, "Unknown customization kind"sv);
        return;
    }
    Optional<StringView> existing_id;
    if (id.has_value()) {
        if (!incarnation.has_value() || incarnation->bytes().size() != 32 || !mutation_generation.has_value()) {
            report_error(response_name, request, "Existing customization stage is missing its current revision token"sv);
            return;
        }
        existing_id = *id;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto staged = manager_result.value()->stage_source(existing_id, *kind, *source, is_local_edit, order, enabled, {}, incarnation.has_value() ? Optional<StringView>(*incarnation) : Optional<StringView> {}, mutation_generation);
    if (staged.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to stage customization"sv, staged.error()));
        return;
    }
    finish_stage(*request_id, staged.release_value(), *kind, *source);
}

void CustomizationUI::stage_import(JsonValue const& request)
{
    auto response_name = "customizationStaged"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Import request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto record_value = object.get("record"sv);
    if (!valid_request_id(request_id) || !record_value.has_value() || !record_value->is_object()) {
        report_error(response_name, request, "Invalid structured import request"sv);
        return;
    }
    auto const& record = record_value->as_object();
    auto kind_value = record.get("kind"sv);
    auto source = record.get_string("source"sv);
    if (!kind_value.has_value() || !source.has_value()) {
        report_error(response_name, request, "Imported record needs kind and source"sv);
        return;
    }
    auto kind = kind_from_json(*kind_value);
    if (!kind.has_value()) {
        report_error(response_name, request, "Unknown imported customization kind"sv);
        return;
    }
    Customization::Installation imported;
    imported.kind = *kind;
    imported.source = *source;
    imported.id = record.get_string("id"sv).value_or(String {});
    imported.order = record.get_integer<i64>("order"sv).value_or(0);
    imported.enabled = record.get_bool("enabled"sv).value_or(true);
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto staged = manager_result.value()->stage_import(imported);
    if (staged.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to stage import"sv, staged.error()));
        return;
    }
    finish_stage(*request_id, staged.release_value(), *kind, *source);
}

void CustomizationUI::promote(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Promotion request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto review_key = object.get_string("reviewKey"sv);
    auto acknowledged = object.get_array("acknowledgeAddedGrants"sv);
    auto overwrite_local_edits = object.get_bool("overwriteLocalEdits"sv).value_or(false);
    if (!valid_request_id(request_id) || !review_key.has_value() || !acknowledged.has_value()) {
        report_error(response_name, request, "Invalid promotion request fields"sv);
        return;
    }
    Vector<String> grants;
    for (size_t i = 0; i < acknowledged->size(); ++i) {
        auto const& item = acknowledged->at(i);
        if (!item.is_string()) {
            report_error(response_name, request, "Grant acknowledgements must be strings"sv);
            return;
        }
        grants.append(item.as_string());
    }
    Vector<Customization::Value> values_to_restore;
    bool restore_values = false;
    if (auto restore_value = object.get("restoreValues"sv); restore_value.has_value()) {
        restore_values = true;
        if (!restore_value->is_object()) {
            report_error(response_name, request, "Backup stored values must be an object; source and values were not changed"sv);
            return;
        }
        auto const& value_object = restore_value->as_object();
        if (value_object.size() > MAX_BACKUP_VALUE_COUNT) {
            report_error(response_name, request, "Backup stored-value count exceeds the supported limit; source and values were not changed"sv);
            return;
        }
        HashTable<String> seen_keys;
        Checked<size_t> total_bytes { 0 };
        bool invalid_values = false;
        value_object.for_each_member([&](String const& key, JsonValue const& value) {
            if (invalid_values)
                return;
            if (key.is_empty() || key.bytes().size() > MAX_BACKUP_VALUE_KEY_BYTES || !value.is_string() || value.as_string().bytes().size() > MAX_BACKUP_VALUE_BYTES || seen_keys.contains(key)) {
                invalid_values = true;
                return;
            }
            seen_keys.set(key);
            total_bytes += key.bytes().size();
            total_bytes += value.as_string().bytes().size();
            if (total_bytes.has_overflow() || total_bytes.value() > MAX_BACKUP_VALUE_TOTAL_BYTES) {
                invalid_values = true;
                return;
            }
            values_to_restore.append({ .key = key, .data = value.as_string(), .revision = 0 });
        });
        if (invalid_values) {
            report_error(response_name, request, "Backup stored values are invalid or exceed their quota; source and values were not changed"sv);
            return;
        }
    }
    Optional<String> restore_style_variables;
    if (auto restore_value = object.get("restoreStyleVariables"sv); restore_value.has_value()) {
        if (!restore_value->is_object() || restore_value->as_object().size() > 256) {
            report_error(response_name, request, "Backup style variables are invalid or exceed their quota; source and variables were not changed"sv);
            return;
        }
        auto serialized = restore_value->serialized();
        if (serialized.bytes().size() > 128 * 1024) {
            report_error(response_name, request, "Backup style variables are invalid or exceed their quota; source and variables were not changed"sv);
            return;
        }
        restore_style_variables = move(serialized);
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto* source_page = client().page(page_id());
    if (!source_page) {
        report_error(response_name, request, "Customization page is no longer available"sv);
        return;
    }
    auto weak_session = source_page->view().session().make_weak_ptr();
    NonnullRefPtr protect = *this;
    auto request_copy = request;
    auto request_id_copy = *request_id;
    auto restore_style_variables_sent = restore_style_variables.has_value();
    auto result = manager_result.value()->promote_with_compilation(*review_key, grants, overwrite_local_edits,
        restore_values ? Optional<ReadonlySpan<Customization::Value>> { values_to_restore } : Optional<ReadonlySpan<Customization::Value>> {},
        move(restore_style_variables), source_page->view().session().session_id(),
        [protect, weak_session, request_copy = move(request_copy), request_id_copy = move(request_id_copy), restore_values, restore_style_variables_sent](ErrorOr<void> promoted) mutable {
            if (!protect->has_client() || !weak_session.ptr())
                return;
            auto response_name = "customizationMutationResult"sv;
            if (promoted.is_error()) {
                protect->report_error(response_name, request_copy, bounded_error_text("Promotion was not applied"sv, promoted.error()));
                return;
            }
            JsonObject response;
            response.set("requestId"sv, request_id_copy);
            response.set("success"sv, true);
            if (restore_style_variables_sent)
                response.set("message"sv, user_style_update_success_message("Saved the reviewed style source and metadata-variable overrides atomically. Required preprocessor output was compiled before commit."sv));
            else if (restore_values)
                response.set("message"sv, "Saved the reviewed source and replaced all stored values atomically. New documents use the saved snapshot; running userscripts were stopped."sv);
            else
                response.set("message"sv, "Saved. New documents use the saved snapshot; running userscripts were stopped."sv);
            protect->async_send_message(response_name, move(response));
        });
    if (result.is_error())
        report_error(response_name, request, bounded_error_text("Promotion was not applied"sv, result.error()));
}

void CustomizationUI::cancel_review(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Review cancellation request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto review_key = object.get_string("reviewKey"sv);
    auto id = object.get_string("id"sv);
    if (!valid_request_id(request_id) || !review_key.has_value()) {
        report_error(response_name, request, "Invalid review cancellation fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto* source_page = client().page(page_id());
    if (!source_page) {
        report_error(response_name, request, "Customization page is no longer available"sv);
        return;
    }
    auto cancelled = manager_result.value()->cancel_review(*review_key, source_page->view().session().session_id());
    if (cancelled.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to cancel customization review"sv, cancelled.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Review cancelled. The staged source remains inactive."sv);
    auto active = id.has_value() ? manager_result.value()->active(*id) : ErrorOr<Optional<Customization::RevisionedInstallation>> { Optional<Customization::RevisionedInstallation> {} };
    if (!active.is_error() && active.value().has_value()) {
        response.set("id"sv, active.value()->installation.id);
        response.set("installationIncarnation"sv, active.value()->installation_incarnation);
        response.set("activeRevision"sv, active.value()->revision);
        response.set("mutationGeneration"sv, MUST(String::formatted("{}", active.value()->mutation_generation)));
    }
    async_send_message(response_name, move(response));
}

void CustomizationUI::set_enabled(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Enable request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto enabled = object.get_bool("enabled"sv);
    auto incarnation = object.get_string("installationIncarnation"sv);
    auto active_revision = object.get_integer<u32>("activeRevision"sv);
    auto mutation_generation = positive_decimal_string(object, "mutationGeneration"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !enabled.has_value() || !incarnation.has_value() || incarnation->bytes().size() != 32 || !active_revision.has_value() || *active_revision == 0 || !mutation_generation.has_value()) {
        report_error(response_name, request, "Invalid enable request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value()) {
        report_error(response_name, request, "Customization is no longer installed"sv);
        return;
    }
    auto is_user_style = active.value()->installation.kind == Customization::Kind::Style;
    auto result = manager_result.value()->set_enabled(*id, *incarnation, *active_revision, *mutation_generation, *enabled);
    if (result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to save enablement"sv, result.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("mutationGeneration"sv, MUST(String::formatted("{}", result.value())));
    if (is_user_style)
        response.set("message"sv, user_style_update_success_message("Enablement saved."sv));
    else
        response.set("message"sv, "Enablement saved. Running userscripts were stopped."sv);
    async_send_message(response_name, move(response));
}

void CustomizationUI::set_site_disabled(JsonValue const& request)
{
    auto response_name = "customizationSiteOverrideChanged"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Site exclusion request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto url_text = object.get_string("url"sv);
    auto disabled = object.get_bool("disabled"sv);
    if (!valid_request_id(request_id) || !id.has_value() || id->is_empty() || !url_text.has_value() || url_text->is_empty()
        || url_text->bytes().size() > MAX_SITE_OVERRIDE_URL_BYTES || !disabled.has_value()) {
        report_error(response_name, request, "Site exclusion requires an installation, HTTP(S) URL, and enabled state"sv);
        return;
    }
    auto parsed_url = URL::Parser::basic_parse(*url_text);
    if (!parsed_url.has_value() || !parsed_url->scheme().is_one_of("http"sv, "https"sv) || parsed_url->includes_credentials()) {
        report_error(response_name, request, "Site exclusions accept credential-free HTTP or HTTPS URLs only"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value()) {
        report_error(response_name, request, "Customization is no longer installed"sv);
        return;
    }
    auto updated = manager_result.value()->set_site_disabled(*id, parsed_url.value(), *disabled);
    if (updated.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to save site exclusion"sv, updated.error()));
        return;
    }
    auto current_hosts = manager_result.value()->disabled_sites(*id);
    if (current_hosts.is_error()) {
        report_error(response_name, request, bounded_error_text("Site exclusion was saved, but its state could not be read"sv, current_hosts.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("disabled"sv, *disabled);
    JsonArray disabled_hosts;
    for (auto const& host : current_hosts.value())
        disabled_hosts.must_append(host);
    response.set("disabledHosts"sv, move(disabled_hosts));
    if (active.value()->installation.kind == Customization::Kind::Script) {
        response.set("message"sv, *disabled
                ? "Hostname excluded. Matching userscripts are omitted on future loads; reload to apply. Existing script side effects are not undone."sv
                : "Hostname exclusion removed. Matching userscripts can run after a future navigation."sv);
    } else {
        response.set("message"sv, *disabled
                ? "Hostname excluded. UserCSS was updated for matching documents."sv
                : "Hostname exclusion removed. UserCSS was updated for matching documents."sv);
    }
    async_send_message(response_name, move(response));
}

void CustomizationUI::move_customization(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Ordering request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto revision = object.get_integer<u32>("activeRevision"sv);
    auto order = object.get_integer<i64>("order"sv);
    auto order_generation = object.get_integer<i64>("orderGeneration"sv);
    auto direction = object.get_string("direction"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !revision.has_value() || *revision == 0 || !order.has_value() || !order_generation.has_value() || *order_generation <= 0 || !direction.has_value() || (*direction != "up"sv && *direction != "down"sv)) {
        report_error(response_name, request, "Invalid ordering request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value()) {
        report_error(response_name, request, "Customization is no longer installed"sv);
        return;
    }
    auto is_user_style = active.value()->installation.kind == Customization::Kind::Style;
    auto result = manager_result.value()->move(*id, *revision, *order, *order_generation, *direction == "up"sv);
    if (result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to update order"sv, result.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("moved"sv, result.value().order.has_value());
    if (result.value().order.has_value()) {
        response.set("order"sv, *result.value().order);
        response.set("globalIndex"sv, result.value().global_index);
    }
    if (result.value().order.has_value()) {
        response.set("message"sv, is_user_style
                ? user_style_update_success_message("Order saved."sv)
                : "Order saved for newly loaded matching documents."_string);
    } else {
        response.set("message"sv, *direction == "up"sv ? "This item is already first among its kind."sv : "This item is already last among its kind."sv);
    }
    async_send_message(response_name, move(response));
}

void CustomizationUI::rollback(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Rollback request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto incarnation = object.get_string("installationIncarnation"sv);
    auto active_revision = object.get_integer<u32>("activeRevision"sv);
    auto mutation_generation = positive_decimal_string(object, "mutationGeneration"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !incarnation.has_value() || incarnation->bytes().size() != 32 || !active_revision.has_value() || *active_revision == 0 || !mutation_generation.has_value()) {
        report_error(response_name, request, "Invalid rollback request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value()) {
        report_error(response_name, request, "Customization is no longer installed"sv);
        return;
    }
    auto is_user_style = active.value()->installation.kind == Customization::Kind::Style;
    auto* source_page = client().page(page_id());
    if (!source_page) {
        report_error(response_name, request, "Customization page is no longer available"sv);
        return;
    }
    auto weak_session = source_page->view().session().make_weak_ptr();
    NonnullRefPtr protect = *this;
    auto request_copy = request;
    auto request_id_copy = *request_id;
    auto result = manager_result.value()->rollback_with_compilation(*id, *incarnation, *active_revision, *mutation_generation, source_page->view().session().session_id(), [protect, weak_session, request_copy = move(request_copy), request_id_copy = move(request_id_copy), is_user_style](ErrorOr<void> rolled_back) mutable {
        if (!protect->has_client() || !weak_session.ptr())
            return;
        auto response_name = "customizationMutationResult"sv;
        if (rolled_back.is_error()) {
            protect->report_error(response_name, request_copy, bounded_error_text("Unable to roll back customization"sv, rolled_back.error()));
            return;
        }
        JsonObject response;
        response.set("requestId"sv, request_id_copy);
        response.set("success"sv, true);
        response.set("message"sv, is_user_style
                ? user_style_update_success_message("Previous source revision restored."sv)
                : "Previous userscript source revision restored. Running instances were stopped; new matching pages use the restored source."_string);
        protect->async_send_message(response_name, move(response));
    });
    if (result.is_error())
        report_error(response_name, request, bounded_error_text("Unable to roll back customization"sv, result.error()));
}

void CustomizationUI::remove(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Removal request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto confirmation = object.get_string("confirmName"sv);
    auto incarnation = object.get_string("installationIncarnation"sv);
    auto active_revision = object.get_integer<u32>("activeRevision"sv);
    auto mutation_generation = positive_decimal_string(object, "mutationGeneration"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !confirmation.has_value() || !incarnation.has_value() || incarnation->bytes().size() != 32 || !active_revision.has_value() || *active_revision == 0 || !mutation_generation.has_value()) {
        report_error(response_name, request, "Invalid removal request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value() || active.value()->installation.name != *confirmation) {
        report_error(response_name, request, "Type the customization name exactly to confirm removal"sv);
        return;
    }
    auto* source_page = client().page(page_id());
    if (!source_page) {
        report_error(response_name, request, "Customization page is no longer available"sv);
        return;
    }
    auto result = manager_result.value()->remove(*id, *incarnation, *active_revision, *mutation_generation, source_page->view().session().session_id());
    if (result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to remove customization"sv, result.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, active.value()->installation.kind == Customization::Kind::Style
            ? user_style_update_success_message("Customization removed."sv)
            : "Customization removed. Running userscripts were stopped."_string);
    async_send_message(response_name, move(response));
}

ErrorOr<Customization::Runtime*> CustomizationUI::runtime()
{
    if (!has_client())
        return Error::from_string_literal("Customization page is disconnected");
    auto* page = client().page(page_id());
    if (!page)
        return Error::from_string_literal("Customization page is no longer available");
    auto& session = page->view().session();
    auto* manager = TRY(session.ensure_customization_manager(Application::profile().paths().data));
    return &manager->runtime(session);
}

static JsonObject staged_result(StringView request_id, Customization::StagedReview const& staged)
{
    JsonObject result;
    result.set("requestId"sv, request_id);
    result.set("success"sv, true);
    result.set("reviewKey"sv, staged.review_key);
    result.set("id"sv, staged.installation_id);
    result.set("installationIncarnation"sv, staged.installation_incarnation);
    result.set("candidateRevision"sv, staged.candidate_revision);
    if (staged.active_revision.has_value())
        result.set("activeRevision"sv, *staged.active_revision);
    result.set("mutationGeneration"sv, MUST(String::formatted("{}", staged.mutation_generation)));
    result.set("overwritesLocalEdits"sv, staged.overwrites_local_edits);
    JsonArray added_grants;
    for (auto const& grant : staged.added_grants)
        added_grants.must_append(grant);
    result.set("addedGrants"sv, move(added_grants));
    append_preview(result, staged.preview);
    return result;
}

void CustomizationUI::finish_stage(String request_id, Customization::StagedReview staged, Customization::Kind kind, String source, Optional<String> note)
{
    auto runtime_result = kind == Customization::Kind::Script ? runtime() : ErrorOr<Customization::Runtime*> { nullptr };
    if (runtime_result.is_error() || !runtime_result.value()) {
        auto result = staged_result(request_id, staged);
        if (note.has_value()) {
            result.set("note"sv, *note);
            result.set("source"sv, source);
        }
        async_send_message("customizationStaged"sv, move(result));
        return;
    }
    // Download @require/@resource bodies before the review is offered, so a saved script never
    // runs without its dependencies. A failed download leaves the review unconfirmable.
    NonnullRefPtr protect = *this;
    auto source_for_review = note.has_value() ? source : String {};
    runtime_result.value()->fetch_dependencies(move(source), false, [protect, request_id = move(request_id), staged = move(staged), note = move(note), source_for_review = move(source_for_review)](ErrorOr<Customization::DependencyFetchSummary> fetched) mutable {
        if (!protect->has_client())
            return;
        auto result = staged_result(request_id, staged);
        if (note.has_value()) {
            result.set("note"sv, *note);
            result.set("source"sv, source_for_review);
        }
        if (fetched.is_error()) {
            result.set("valid"sv, false);
            result.set("dependencyError"sv, bounded_error_text("Dependencies could not be downloaded"sv, fetched.error()));
        } else {
            result.set("dependenciesFetched"sv, fetched.value().downloaded_count);
            result.set("dependenciesReused"sv, fetched.value().reused_cached_count);
        }
        protect->async_send_message("customizationStaged"sv, move(result));
    });
}

void CustomizationUI::install_from_url(JsonValue const& request)
{
    auto response_name = "customizationStaged"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Install request must be an object"sv);
        return;
    }
    auto request_id = request.as_object().get_string("requestId"sv);
    auto url_text = request.as_object().get_string("url"sv);
    auto url = url_text.has_value() ? URL::Parser::basic_parse(*url_text) : Optional<URL::URL> {};
    if (!valid_request_id(request_id) || !url.has_value() || (url->scheme() != "http"sv && url->scheme() != "https"sv)) {
        report_error(response_name, request, "Install needs an HTTP(S) .user.js or .user.css URL"sv);
        return;
    }
    auto runtime_result = runtime();
    if (runtime_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, runtime_result.error()));
        return;
    }
    auto kind = url->serialize_path().ends_with(".user.css"sv, CaseSensitivity::CaseInsensitive) || url->serialize_path().ends_with(".css"sv, CaseSensitivity::CaseInsensitive) ? Customization::Kind::Style : Customization::Kind::Script;
    NonnullRefPtr protect = *this;
    auto request_copy = request;
    Customization::fetch_customization_source(runtime_result.value()->is_private(), *url, Customization::Manager::maximum_source_bytes, [protect, request_copy = move(request_copy), request_id = *request_id, url = *url, kind](ErrorOr<Customization::NetworkFetchResult> fetched) mutable {
        if (!protect->has_client())
            return;
        auto response_name = "customizationStaged"sv;
        if (fetched.is_error()) {
            protect->report_error(response_name, request_copy, bounded_error_text("Unable to download the customization"sv, fetched.error()));
            return;
        }
        auto source = String::from_utf8(StringView { fetched.value().body.bytes() });
        if (source.is_error()) {
            protect->report_error(response_name, request_copy, "The downloaded customization is not valid UTF-8"sv);
            return;
        }
        auto manager_result = protect->manager();
        if (manager_result.is_error()) {
            protect->report_error(response_name, request_copy, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
            return;
        }
        auto staged = manager_result.value()->stage_source({}, kind, source.value(), false, 0, true, url);
        if (staged.is_error()) {
            protect->report_error(response_name, request_copy, bounded_error_text("Unable to stage the downloaded customization"sv, staged.error()));
            return;
        }
        protect->finish_stage(request_id, staged.release_value(), kind, source.release_value(), MUST(String::formatted("Downloaded from {}", url.serialize())));
    });
}

void CustomizationUI::check_update(JsonValue const& request)
{
    auto response_name = "customizationUpdateChecked"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Update request must be an object"sv);
        return;
    }
    auto request_id = request.as_object().get_string("requestId"sv);
    auto id = request.as_object().get_string("id"sv);
    if (!valid_request_id(request_id) || !id.has_value()) {
        report_error(response_name, request, "Invalid update request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto pending = manager_result.value()->store().pending_installation(*id);
    if (pending.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to inspect the staged customization"sv, pending.error()));
        return;
    }
    if (pending.value().has_value()) {
        report_error(response_name, request, "A staged candidate is already awaiting review"sv);
        return;
    }

    auto runtime_result = runtime();
    if (runtime_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, runtime_result.error()));
        return;
    }
    auto* source_page = client().page(page_id());
    if (!source_page) {
        report_error(response_name, request, "Customization page is no longer available"sv);
        return;
    }
    auto weak_session = source_page->view().session().make_weak_ptr();
    NonnullRefPtr protect = *this;
    auto request_copy = request;
    runtime_result.value()->check_for_update(*id, [protect, weak_session, request_copy = move(request_copy), request_id = *request_id, id = *id](ErrorOr<Customization::UpdateCheckResult> checked) mutable {
        if (!protect->has_client())
            return;
        auto response_name = "customizationUpdateChecked"sv;
        if (checked.is_error()) {
            protect->report_error(response_name, request_copy, bounded_error_text("Update check failed"sv, checked.error()));
            return;
        }
        auto& update = checked.value();
        auto manager_result = protect->manager();
        if (manager_result.is_error()) {
            protect->report_error(response_name, request_copy, "Unable to open customizations"sv);
            return;
        }
        auto active = manager_result.value()->store().active_revisioned_installation(id);
        if (active.is_error() || !active.value().has_value()) {
            protect->report_error(response_name, request_copy, "The customization is no longer installed"sv);
            return;
        }
        if (active.value()->revision != update.installed_revision
            || active.value()->installation_incarnation != update.installed_incarnation
            || active.value()->mutation_generation != update.installed_mutation_generation
            || Customization::Runtime::source_digest(active.value()->installation.source.bytes_as_string_view()) != update.installed_source_digest) {
            protect->report_error(response_name, request_copy, "The active customization changed while its update was being checked"sv);
            return;
        }
        auto pending = manager_result.value()->store().pending_installation(id);
        if (pending.is_error() || pending.value().has_value()) {
            protect->report_error(response_name, request_copy, "A staged candidate changed while the update was being checked"sv);
            return;
        }
        JsonObject result;
        result.set("requestId"sv, request_id);
        result.set("success"sv, true);
        result.set("hasUpdate"sv, update.has_update);
        result.set("installedVersion"sv, update.installed_version);
        result.set("remoteVersion"sv, update.remote_version);
        result.set("sourceUrl"sv, update.source_url);
        if (!update.has_update || !update.source.has_value()) {
            protect->async_send_message(response_name, move(result));
            return;
        }
        // An update is staged for review like any other change; local edits and new grants still need
        // explicit acknowledgement, and the working revision stays active until promotion.
        auto const& installation = active.value()->installation;
        auto staged = manager_result.value()->stage_source(id, installation.kind, *update.source, false, installation.order, installation.enabled, {}, update.installed_incarnation, update.installed_mutation_generation);
        if (staged.is_error()) {
            protect->report_error(response_name, request_copy, bounded_error_text("The update could not be staged"sv, staged.error()));
            return;
        }
        auto staged_review = staged.release_value();
        auto source = *update.source;
        auto active_source = installation.source;
        auto candidate_source = *update.source;
        auto finish_update_review = [protect, weak_session, id, checked_revision = update.installed_revision, checked_digest = update.installed_source_digest, checked_incarnation = update.installed_incarnation, request_id, response_name, request_copy = move(request_copy), active_source = move(active_source), candidate_source = move(candidate_source), result = move(result), staged_review = move(staged_review)](ErrorOr<Customization::DependencyFetchSummary> fetched) mutable {
            auto* session = weak_session.ptr();
            auto* live_manager = session ? session->customization_manager_if_initialized() : nullptr;
            auto revoke_candidate = [&] {
                if (live_manager)
                    (void)live_manager->cancel_review(staged_review.review_key);
            };
            if (!protect->has_client() || !protect->client().page(protect->page_id())) {
                revoke_candidate();
                return;
            }
            auto review = staged_result(request_id, staged_review);
            if (fetched.is_error()) {
                revoke_candidate();
                review.set("valid"sv, false);
                review.set("dependencyError"sv, bounded_error_text("Update dependencies could not be downloaded"sv, fetched.error()));
            } else {
                bool still_current = false;
                if (live_manager) {
                    auto active = live_manager->store().active_revisioned_installation(id);
                    auto pending = live_manager->store().pending_installation(id);
                    still_current = !active.is_error() && active.value().has_value()
                        && active.value()->revision == checked_revision
                        && active.value()->installation_incarnation == checked_incarnation
                        && active.value()->mutation_generation == staged_review.mutation_generation
                        && active.value()->installation.source == active_source
                        && Customization::Runtime::source_digest(active.value()->installation.source.bytes_as_string_view()) == checked_digest
                        && !pending.is_error() && pending.value().has_value()
                        && pending.value()->revision == staged_review.candidate_revision
                        && pending.value()->installation_incarnation == checked_incarnation
                        && pending.value()->installation.source == candidate_source;
                }
                if (!still_current) {
                    revoke_candidate();
                    review.set("valid"sv, false);
                    review.set("dependencyError"sv, "The active version or staged candidate changed while dependencies were being downloaded. Check for updates again."sv);
                } else {
                    review.set("dependenciesFetched"sv, fetched.value().downloaded_count);
                    review.set("dependenciesReused"sv, fetched.value().reused_cached_count);
                    review.set("activeSource"sv, active_source);
                    review.set("candidateSource"sv, candidate_source);
                }
            }
            result.set("staged"sv, move(review));
            auto serialized = result.serialized();
            if (serialized.bytes().size() > MAX_MANAGER_FRAME_BYTES) {
                revoke_candidate();
                protect->report_error(response_name, request_copy, "The update source review exceeds the WebUI response limit"sv);
                return;
            }
            protect->async_send_message(response_name, move(result));
        };
        if (installation.kind != Customization::Kind::Script) {
            finish_update_review(Customization::DependencyFetchSummary {});
            return;
        }
        auto runtime_result = protect->runtime();
        if (runtime_result.is_error() || !runtime_result.value()) {
            finish_update_review(Error::from_string_literal("The customization runtime is unavailable"));
            return;
        }
        // Keep the active revision's cached dependency bodies pinned. Only missing URLs in the
        // candidate are fetched before review; changing the cache for an existing URL before
        // promotion would alter what an active revision can load in a later document.
        runtime_result.value()->fetch_dependencies(move(source), false, move(finish_update_review));
    });
}

void CustomizationUI::list_menu_commands(JsonValue const& request)
{
    auto response_name = "customizationMenuCommands"sv;
    auto request_id = request.is_object() ? request.as_object().get_string("requestId"sv) : Optional<String const&> {};
    if (!valid_request_id(request_id)) {
        report_error(response_name, request, "Invalid request ID"sv);
        return;
    }
    auto runtime_result = runtime();
    if (runtime_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, runtime_result.error()));
        return;
    }
    JsonArray commands;
    for (auto const& command : runtime_result.value()->menu_commands()) {
        JsonObject entry;
        entry.set("token"sv, command.token);
        entry.set("installationId"sv, command.installation_id);
        entry.set("scriptName"sv, command.script_name);
        entry.set("commandId"sv, command.command_id);
        entry.set("name"sv, command.name);
        entry.set("pageUrl"sv, command.page_url);
        entry.set("pageTitle"sv, command.page_title);
        commands.must_append(move(entry));
        if (commands.size() >= 512)
            break;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("commands"sv, move(commands));
    async_send_message(response_name, move(result));
}

void CustomizationUI::invoke_menu_command(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Menu request must be an object"sv);
        return;
    }
    auto request_id = request.as_object().get_string("requestId"sv);
    auto token = request.as_object().get_string("token"sv);
    auto command_id = request.as_object().get_string("commandId"sv);
    if (!valid_request_id(request_id) || !token.has_value() || !command_id.has_value()) {
        report_error(response_name, request, "Invalid menu command fields"sv);
        return;
    }
    auto runtime_result = runtime();
    if (runtime_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, runtime_result.error()));
        return;
    }
    auto invoked = runtime_result.value()->invoke_menu_command(*token, *command_id);
    if (invoked.is_error()) {
        report_error(response_name, request, bounded_error_text("Menu command failed"sv, invoked.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Menu command sent to its page."sv);
    async_send_message(response_name, move(response));
}

void CustomizationUI::get_style_variables(JsonValue const& request)
{
    auto response_name = "customizationStyleVariables"sv;
    auto request_id = request.is_object() ? request.as_object().get_string("requestId"sv) : Optional<String const&> {};
    auto id = request.is_object() ? request.as_object().get_string("id"sv) : Optional<String const&> {};
    if (!valid_request_id(request_id) || !id.has_value()) {
        report_error(response_name, request, "Invalid style variable request"sv);
        return;
    }
    auto runtime_result = runtime();
    if (runtime_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, runtime_result.error()));
        return;
    }
    auto variables = runtime_result.value()->style_variables(*id);
    if (variables.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to read style variables"sv, variables.error()));
        return;
    }
    JsonArray list;
    for (auto const& variable : variables.value()) {
        JsonObject entry;
        entry.set("name"sv, variable.name);
        entry.set("label"sv, variable.label);
        entry.set("type"sv, variable.type);
        entry.set("defaultValue"sv, variable.default_value);
        entry.set("value"sv, variable.current_value);
        JsonArray options;
        for (size_t i = 0; i < variable.option_names.size(); ++i) {
            JsonObject option;
            option.set("name"sv, variable.option_names[i]);
            option.set("label"sv, variable.option_labels[i]);
            options.must_append(move(option));
        }
        entry.set("options"sv, move(options));
        if (variable.minimum.has_value())
            entry.set("min"sv, *variable.minimum);
        if (variable.maximum.has_value())
            entry.set("max"sv, *variable.maximum);
        if (variable.step.has_value())
            entry.set("step"sv, *variable.step);
        if (variable.unit.has_value())
            entry.set("unit"sv, *variable.unit);
        list.must_append(move(entry));
    }
    JsonArray issues;
    for (auto const& issue : runtime_result.value()->style_set_issues())
        issues.must_append(issue);
    JsonArray script_issues;
    for (auto const& issue : runtime_result.value()->document_script_snapshot_issues()) {
        JsonObject entry;
        entry.set("installationId"sv, issue.installation_id);
        entry.set("revision"sv, issue.revision);
        entry.set("code"sv, issue.code);
        script_issues.must_append(move(entry));
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("variables"sv, move(list));
    result.set("styleIssues"sv, move(issues));
    result.set("scriptIssues"sv, move(script_issues));
    async_send_message(response_name, move(result));
}

static ErrorOr<void> validate_style_variable_overrides(StringView source, JsonObject const& values)
{
    if (source.bytes().size() > Customization::Manager::maximum_source_bytes || values.size() > 256)
        return Error::from_string_literal("Style source or variable count exceeds the supported import limit");

    Checked<size_t> serialized_bytes { 0 };
    Vector<Web::Customization::UserCSSVariableOverride> overrides;
    bool all_strings = true;
    values.for_each_member([&](String const& name, JsonValue const& value) {
        if (!value.is_string()) {
            all_strings = false;
            return;
        }
        serialized_bytes += name.bytes().size();
        serialized_bytes += value.as_string().bytes().size();
        if (serialized_bytes.has_overflow() || serialized_bytes.value() > 128 * 1024) {
            all_strings = false;
            return;
        }
        overrides.append({ name, value.as_string() });
    });
    if (!all_strings)
        return Error::from_string_literal("Style variable values must be strings within the supported size limit");

    auto metadata = Web::Customization::parse_usercss_metadata(source);
    if (!metadata.is_valid() || !metadata.metadata.has_value())
        return Error::from_string_literal("Style source has no valid UserCSS metadata");
    if (metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Uso) {
        if (Web::Customization::preprocess_usercss_uso(source, overrides).is_error())
            return Error::from_string_literal("USO values or cooked stylesheet violate the accepted policy");
        return {};
    }
    if (Web::Customization::resolve_usercss_variable_values(metadata.metadata->variables, overrides).is_error())
        return Error::from_string_literal("One or more variable values are invalid for this style");
    return {};
}

void CustomizationUI::recompile_style(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Recompile request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto incarnation = object.get_string("installationIncarnation"sv);
    auto revision = object.get_integer<u32>("expectedRevision"sv);
    auto generation = positive_decimal_string(object, "expectedMutationGeneration"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !incarnation.has_value() || incarnation->bytes().size() != 32 || !revision.has_value() || *revision == 0 || !generation.has_value()) {
        report_error(response_name, request, "Invalid recompile request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto* source_page = client().page(page_id());
    if (!source_page) {
        report_error(response_name, request, "Customization page is no longer available"sv);
        return;
    }
    auto weak_session = source_page->view().session().make_weak_ptr();
    NonnullRefPtr protect = *this;
    auto request_copy = request;
    auto request_id_copy = *request_id;
    auto result = manager_result.value()->recompile_active_style(*id, *incarnation, *revision, *generation, source_page->view().session().session_id(), [protect, weak_session, request_copy = move(request_copy), request_id_copy = move(request_id_copy)](ErrorOr<void> compiled) mutable {
        if (!protect->has_client() || !weak_session.ptr())
            return;
        auto response_name = "customizationMutationResult"sv;
        if (compiled.is_error()) {
            protect->report_error(response_name, request_copy, bounded_error_text("Style recompilation failed"sv, compiled.error()));
            return;
        }
        JsonObject response;
        response.set("requestId"sv, request_id_copy);
        response.set("success"sv, true);
        response.set("message"sv, user_style_update_success_message("Compiled output was refreshed for this saved revision."sv));
        protect->async_send_message(response_name, move(response));
    });
    if (result.is_error())
        report_error(response_name, request, bounded_error_text("Style recompilation failed"sv, result.error()));
}

void CustomizationUI::validate_style_variable_import(JsonValue const& request)
{
    auto response_name = "customizationStyleVariablesValidated"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Style variable preflight request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto source = object.get_string("source"sv);
    auto values = object.get_object("values"sv);
    if (!valid_request_id(request_id) || !source.has_value() || !values.has_value()) {
        report_error(response_name, request, "Invalid style variable preflight fields"sv);
        return;
    }
    auto validation = validate_style_variable_overrides(*source, *values);
    if (validation.is_error()) {
        report_error(response_name, request, bounded_error_text("Style variable backup was rejected before staging"sv, validation.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Style variable backup is valid for its source metadata"sv);
    async_send_message(response_name, move(response));
}

void CustomizationUI::set_style_variables(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Variable request must be an object"sv);
        return;
    }
    auto request_id = request.as_object().get_string("requestId"sv);
    auto id = request.as_object().get_string("id"sv);
    auto incarnation = request.as_object().get_string("installationIncarnation"sv);
    auto expected_revision = request.as_object().get_integer<u32>("expectedRevision"sv);
    auto expected_mutation_generation = positive_decimal_string(request.as_object(), "expectedMutationGeneration"sv);
    auto values = request.as_object().get_object("values"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !incarnation.has_value() || incarnation->bytes().size() != 32 || !expected_revision.has_value() || *expected_revision == 0 || !expected_mutation_generation.has_value() || !values.has_value() || values->size() > 256) {
        report_error(response_name, request, "Invalid style variable fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    // Validate against the style's metadata before saving: invalid values never reach pages.
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value()) {
        report_error(response_name, request, "The style is not installed"sv);
        return;
    }
    auto validation = validate_style_variable_overrides(active.value()->installation.source, *values);
    if (validation.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to save style variables"sv, validation.error()));
        return;
    }
    auto metadata = Web::Customization::parse_usercss_metadata(active.value()->installation.source);
    if (metadata.is_valid() && metadata.metadata.has_value() && (metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Less || metadata.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Stylus)) {
        auto* source_page = client().page(page_id());
        if (!source_page) {
            report_error(response_name, request, "Customization page is no longer available"sv);
            return;
        }
        auto weak_session = source_page->view().session().make_weak_ptr();
        NonnullRefPtr protect = *this;
        auto request_copy = request;
        auto request_id_copy = *request_id;
        auto started = manager_result.value()->compile_active_style_variables(*id, *incarnation, *expected_revision, *expected_mutation_generation, values->serialized(), source_page->view().session().session_id(), [protect, weak_session, request_copy = move(request_copy), request_id_copy = move(request_id_copy)](ErrorOr<void> compiled) mutable {
            if (!protect->has_client() || !weak_session.ptr())
                return;
            auto response_name = "customizationMutationResult"sv;
            if (compiled.is_error()) {
                protect->report_error(response_name, request_copy, bounded_error_text("Unable to compile style variables"sv, compiled.error()));
                return;
            }
            JsonObject response;
            response.set("requestId"sv, request_id_copy);
            response.set("success"sv, true);
            response.set("message"sv, user_style_update_success_message("Variable values and compiled output were saved atomically."sv));
            protect->async_send_message(response_name, move(response));
        });
        if (started.is_error())
            report_error(response_name, request, bounded_error_text("Unable to compile style variables"sv, started.error()));
        return;
    }
    auto saved = manager_result.value()->set_style_variable_overrides(*id, *incarnation, *expected_revision, *expected_mutation_generation, values->serialized());
    if (saved.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to save style variables"sv, saved.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, user_style_update_success_message("Variable values saved. Approved metadata variables are applied; unresolved or page-defined var() values and blocked resource values are not applied."sv));
    async_send_message(response_name, move(response));
}

void CustomizationUI::export_backup(JsonValue const& request)
{
    auto response_name = "customizationBackupExported"sv;
    auto request_id = request.is_object() ? request.as_object().get_string("requestId"sv) : Optional<String const&> {};
    auto include_values = request.is_object() ? request.as_object().get_bool("includeValues"sv).value_or(false) : false;
    if (!valid_request_id(request_id)) {
        report_error(response_name, request, "Invalid request ID"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto* manager = manager_result.value();
    JsonArray records;
    size_t total_source_and_value_bytes = 0;
    size_t estimated_compact_bytes = 64;
    for (size_t offset = 0; offset <= 10'000;) {
        auto summaries = manager->list(offset, 100);
        if (summaries.is_error()) {
            report_error(response_name, request, bounded_error_text("No backup was created because the customization list could not be read"sv, summaries.error()));
            return;
        }
        if (offset == 10'000 && !summaries.value().is_empty()) {
            report_error(response_name, request, "No backup was created because the customization list exceeded the supported export range."sv);
            return;
        }
        for (auto const& summary : summaries.value()) {
            auto active = manager->active(summary.id);
            if (active.is_error() || !active.value().has_value()) {
                auto message = active.is_error()
                    ? bounded_error_text("No backup was created because an active customization revision could not be read"sv, active.error())
                    : "No backup was created because a listed customization no longer has an active revision."_string;
                report_error(response_name, request, message);
                return;
            }
            auto const& installation = active.value()->installation;
            JsonObject record;
            record.set("id"sv, installation.id);
            record.set("kind"sv, kind_name(installation.kind));
            record.set("name"sv, installation.name);
            record.set("enabled"sv, installation.enabled);
            record.set("order"sv, installation.order);
            record.set("source"sv, installation.source);
            if (would_exceed_limit(total_source_and_value_bytes, installation.source.bytes().size(), MAX_BACKUP_SOURCE_AND_VALUE_BYTES)) {
                report_error(response_name, request, "No backup was created because source and value data exceed the 10 MiB export limit."sv);
                return;
            }
            total_source_and_value_bytes += installation.source.bytes().size();
            if (installation.kind == Customization::Kind::Style) {
                auto variables = manager->style_variable_overrides(installation.id);
                if (variables.is_error()) {
                    report_error(response_name, request, bounded_error_text("No backup was created because style variable values could not be read"sv, variables.error()));
                    return;
                }
                if (would_exceed_limit(total_source_and_value_bytes, variables.value().bytes().size(), MAX_BACKUP_SOURCE_AND_VALUE_BYTES)) {
                    report_error(response_name, request, "No backup was created because source and value data exceed the 10 MiB export limit."sv);
                    return;
                }
                total_source_and_value_bytes += variables.value().bytes().size();
                record.set("variables"sv, variables.release_value());
            } else if (include_values) {
                JsonObject values;
                auto stored = manager->store().values_for_snapshot(installation.id, 4 * 1024 * 1024);
                if (stored.is_error()) {
                    report_error(response_name, request, "No backup was created because stored values could not all be included within the per-script value limit. Retry without values."sv);
                    return;
                }
                for (auto const& value : stored.value()) {
                    if (would_exceed_limit(total_source_and_value_bytes, value.key.bytes().size(), MAX_BACKUP_SOURCE_AND_VALUE_BYTES)) {
                        report_error(response_name, request, "No backup was created because source and value data exceed the 10 MiB export limit."sv);
                        return;
                    }
                    auto after_key = total_source_and_value_bytes + value.key.bytes().size();
                    if (would_exceed_limit(after_key, value.data.bytes().size(), MAX_BACKUP_SOURCE_AND_VALUE_BYTES)) {
                        report_error(response_name, request, "No backup was created because source and value data exceed the 10 MiB export limit."sv);
                        return;
                    }
                    total_source_and_value_bytes = after_key + value.data.bytes().size();
                    values.set(value.key, value.data);
                }
                record.set("values"sv, move(values));
            }
            auto encoded_record = record.serialized();
            auto record_and_separator_bytes = encoded_record.bytes().size() + (records.is_empty() ? 0 : 1);
            if (would_exceed_limit(estimated_compact_bytes, record_and_separator_bytes, MAX_BACKUP_SERIALIZED_BYTES)) {
                report_error(response_name, request, "No backup was created because its JSON would exceed the 12 MiB import-safe export limit."sv);
                return;
            }
            estimated_compact_bytes += record_and_separator_bytes;
            records.must_append(move(record));
        }
        offset += summaries.value().size();
        if (summaries.value().size() < 100)
            break;
    }
    JsonObject backup;
    backup.set("format"sv, "ladybird-customizations"sv);
    backup.set("version"sv, 1);
    backup.set("customizations"sv, move(records));
    auto encoded_backup = backup.serialized();
    if (encoded_backup.bytes().size() > MAX_BACKUP_SERIALIZED_BYTES) {
        report_error(response_name, request, "No backup was created because its JSON would exceed the 12 MiB import-safe export limit."sv);
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("backup"sv, move(backup));
    async_send_message(response_name, move(result));
}

void CustomizationUI::runtime_status(JsonValue const& request)
{
    auto response_name = "customizationRuntimeStatus"sv;
    auto request_id = request.is_object() ? request.as_object().get_string("requestId"sv) : Optional<String const&> {};
    if (!valid_request_id(request_id)) {
        report_error(response_name, request, "Invalid request ID"sv);
        return;
    }
    auto runtime_result = runtime();
    if (runtime_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, runtime_result.error()));
        return;
    }
    (void)runtime_result.value()->user_style_set();
    JsonArray issues;
    for (auto const& issue : runtime_result.value()->style_set_issues())
        issues.must_append(issue);
    JsonArray script_issues;
    for (auto const& issue : runtime_result.value()->document_script_snapshot_issues()) {
        JsonObject entry;
        entry.set("installationId"sv, issue.installation_id);
        entry.set("revision"sv, issue.revision);
        entry.set("code"sv, issue.code);
        script_issues.must_append(move(entry));
    }
    JsonArray execution_diagnostics;
    for (auto const& diagnostic : runtime_result.value()->document_script_execution_diagnostics()) {
        JsonObject entry;
        entry.set("installationId"sv, diagnostic.installation_id);
        entry.set("displayName"sv, diagnostic.display_name);
        entry.set("revision"sv, diagnostic.revision);
        entry.set("stage"sv, diagnostic.stage);
        entry.set("code"sv, diagnostic.code);
        execution_diagnostics.must_append(move(entry));
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("styleIssues"sv, move(issues));
    result.set("scriptIssues"sv, move(script_issues));
    result.set("executionDiagnostics"sv, move(execution_diagnostics));
    async_send_message(response_name, move(result));
}

}
