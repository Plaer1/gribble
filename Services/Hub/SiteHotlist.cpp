/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <Hub/Application.h>
#include <Hub/SiteHotlist.h>
#include <Hub/View.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebView/Application.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/Runtime.h>

namespace Hub {

static constexpr size_t SITE_HOTLIST_PAGE_SIZE = 32;
static constexpr u64 MAX_SITE_HOTLIST_OFFSET = 4096;
static constexpr size_t MAX_SITE_HOTLIST_URL_BYTES = 8192;
static constexpr size_t MAX_SITE_HOTLIST_ID_BYTES = 128;

static ErrorOr<URL::URL> validate_expected_site_url(View const& view, StringView expected_url)
{
    if (expected_url.is_empty() || expected_url.bytes().size() > MAX_SITE_HOTLIST_URL_BYTES)
        return Error::from_string_literal("The site customization request URL is invalid");
    auto current_url = view.url();
    if (current_url.serialize() != expected_url)
        return Error::from_string_literal("The page changed before site customization settings were read");
    if (!current_url.scheme().is_one_of("http"sv, "https"sv) || current_url.includes_credentials() || !current_url.host().has_value() || current_url.host()->is_empty_host())
        return Error::from_string_literal("Site customization controls require an HTTP or HTTPS page");
    return current_url;
}

static ErrorOr<WebView::Customization::Manager*> manager_for_view(View& view)
{
    return view.session().ensure_customization_manager(WebView::Application::profile().paths().data);
}

ErrorOr<WebView::Customization::SiteHotlistPage> query_site_customization_hotlist(View& view, u64 request_id, StringView expected_url, u64 offset)
{
    if (offset > MAX_SITE_HOTLIST_OFFSET)
        return Error::from_string_literal("The site customization list offset is out of range");
    auto url = TRY(validate_expected_site_url(view, expected_url));
    auto site = Web::content_blocking_site(url);
    if (!site.has_value())
        return Error::from_string_literal("The page has no supported site scope");

    auto* manager = TRY(manager_for_view(view));
    WebView::Customization::SiteCustomizationActivitySnapshot activity;
    if (auto* runtime = manager->runtime_if_exists())
        activity = runtime->site_activity_for_view(view.view_id());

    HashTable<String> priority_ids;
    Vector<WebView::Customization::Summary> priority_items;
    auto append_priority = [&](StringView installation_id, StringView incarnation, u32 revision, bool is_style) -> ErrorOr<void> {
        auto active = TRY(manager->active(installation_id));
        if (!active.has_value() || !active->is_active || active->revision != revision
            || active->installation_incarnation != incarnation
            || (is_style != (active->installation.kind == WebView::Customization::Kind::Style)))
            return {};
        if (priority_ids.set(active->installation.id) != AK::HashSetResult::InsertedNewEntry)
            return {};
        auto const& installation = active->installation;
        priority_items.append({
            .id = installation.id,
            .kind = installation.kind,
            .name = installation.name,
            .version = installation.version,
            .order = installation.order,
            .enabled = installation.enabled,
            .has_local_edits = installation.has_local_edits,
            .active_revision = active->revision,
            .order_generation = 0,
            .installation_incarnation = active->installation_incarnation,
            .mutation_generation = active->mutation_generation,
        });
        return {};
    };
    for (auto const& script : activity.scripts)
        TRY(append_priority(script.installation_id, script.installation_incarnation, script.revision, false));
    for (auto const& style : activity.styles)
        TRY(append_priority(style.installation_id, style.installation_incarnation, style.revision, true));

    constexpr size_t maximum_generic_candidates_per_request = 256;
    u64 priority_count = priority_items.size();
    size_t priority_start = static_cast<size_t>(min(offset, priority_count));
    size_t priority_end = min(priority_items.size(), priority_start + SITE_HOTLIST_PAGE_SIZE);
    Vector<WebView::Customization::Summary> page_items;
    page_items.ensure_capacity(SITE_HOTLIST_PAGE_SIZE);
    for (size_t index = priority_start; index < priority_end; ++index)
        page_items.append(priority_items[index]);

    auto candidate_is_relevant = [&](WebView::Customization::Summary const& candidate) -> ErrorOr<bool> {
        auto active = TRY(manager->active(candidate.id));
        if (!active.has_value() || !active->is_active || active->revision != candidate.active_revision
            || active->installation_incarnation != candidate.installation_incarnation)
            return false;
        auto site_disabled = manager->is_site_disabled(candidate.id, url);
        if (site_disabled.is_error() || site_disabled.value())
            return true;
        if (candidate.kind == WebView::Customization::Kind::Script) {
            auto matches = manager->preview_script_match(candidate.id, candidate.installation_incarnation, candidate.active_revision, url, false);
            return matches.is_error() || matches.value();
        }
        auto sections = manager->preview_user_style_sections(candidate.id, candidate.installation_incarnation, candidate.active_revision, url);
        return sections.is_error() || sections.value().matching_ranges > 0;
    };

    // The cursor is an absolute candidate offset after the activity-priority block. Scan only
    // 256 name-sorted candidates per request and retain relevant/disabled/unknown rows first.
    u64 generic_cursor = offset > priority_count ? offset - priority_count : 0;
    size_t generic_candidates_examined = 0;
    auto remaining_offset_budget = static_cast<size_t>(MAX_SITE_HOTLIST_OFFSET - min(MAX_SITE_HOTLIST_OFFSET, priority_count + generic_cursor));
    auto generic_scan_budget = min(maximum_generic_candidates_per_request, remaining_offset_budget);
    bool generic_has_more = false;
    if (priority_end == priority_count) {
        while (generic_candidates_examined < generic_scan_budget) {
            auto limit = min(static_cast<size_t>(100), generic_scan_budget - generic_candidates_examined);
            auto search_page = TRY(manager->list_page(""sv, {}, static_cast<size_t>(generic_cursor), limit, {}, {}, WebView::Customization::SummarySortOrder::Name));
            if (search_page.items.is_empty()) {
                generic_has_more = search_page.has_more;
                break;
            }

            bool stop_scanning = false;
            for (size_t index = 0; index < search_page.items.size(); ++index) {
                auto& item = search_page.items[index];
                if (priority_ids.contains(item.id)) {
                    ++generic_cursor;
                    ++generic_candidates_examined;
                    continue;
                }
                bool relevant = TRY(candidate_is_relevant(item));
                if (relevant && page_items.size() >= SITE_HOTLIST_PAGE_SIZE) {
                    generic_has_more = true;
                    stop_scanning = true;
                    break;
                }
                ++generic_cursor;
                ++generic_candidates_examined;
                if (relevant)
                    page_items.append(move(item));
                if (page_items.size() >= SITE_HOTLIST_PAGE_SIZE) {
                    generic_has_more = index + 1 < search_page.items.size() || search_page.has_more;
                    stop_scanning = true;
                    break;
                }
            }
            if (stop_scanning)
                break;
            if (!search_page.has_more)
                break;
            if (generic_candidates_examined >= generic_scan_budget) {
                generic_has_more = generic_scan_budget == maximum_generic_candidates_per_request;
                break;
            }
        }
    }

    bool more_priority = priority_end < priority_count;
    u64 next_offset = more_priority ? priority_end : priority_count + generic_cursor;
    bool has_more = more_priority || generic_has_more;
    WebView::Customization::SiteHotlistPage result {
        .request_id = request_id,
        .current_url = url.serialize(),
        .is_private = view.is_private() == WebView::IsPrivate::Yes,
        .scripts_globally_enabled = WebView::Application::settings().customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, *site),
        .styles_globally_enabled = WebView::Application::settings().customization_site_enabled_for_host(WebView::CustomizationSiteKind::UserStyles, *site),
        .activity_revision = view.site_customization_activity_revision(),
        .executed_script_count = 0,
        .active_style_count = 0,
        .activity_complete = activity.complete && activity.script_activity_known && activity.style_activity_known,
        .rows = {},
        .offset = offset,
        .next_offset = next_offset,
        .has_more = has_more,
        .error = {},
    };
    HashTable<String> counted_scripts;
    for (auto const& script : activity.scripts) {
        if (script.state != "ran"sv)
            continue;
        auto active = TRY(manager->active(script.installation_id));
        if (!active.has_value() || !active->is_active || !active->installation.enabled || active->revision != script.revision
            || active->installation_incarnation != script.installation_incarnation)
            continue;
        auto document_site = Web::content_blocking_site(script.document_url);
        if (TRY(manager->is_site_disabled(script.installation_id, script.document_url)) || !document_site.has_value()
            || !WebView::Application::settings().customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, *document_site))
            continue;
        auto key = MUST(String::formatted("{}:{}:{}", script.installation_id, script.installation_incarnation, script.revision));
        if (counted_scripts.set(move(key)) == AK::HashSetResult::InsertedNewEntry)
            ++result.executed_script_count;
    }
    HashTable<String> counted_styles;
    for (auto const& style : activity.styles) {
        auto active = TRY(manager->active(style.installation_id));
        if (!active.has_value() || !active->is_active || !active->installation.enabled || active->revision != style.revision
            || active->installation_incarnation != style.installation_incarnation)
            continue;
        auto document_site = Web::content_blocking_site(style.document_url);
        if (TRY(manager->is_site_disabled(style.installation_id, style.document_url)) || !document_site.has_value()
            || !WebView::Application::settings().customization_site_enabled_for_host(WebView::CustomizationSiteKind::UserStyles, *document_site))
            continue;
        auto key = MUST(String::formatted("{}:{}:{}", style.installation_id, style.installation_incarnation, style.revision));
        if (counted_styles.set(move(key)) == AK::HashSetResult::InsertedNewEntry)
            ++result.active_style_count;
    }
    result.rows.ensure_capacity(page_items.size());
    for (auto const& summary : page_items) {
        auto active = TRY(manager->active(summary.id));
        if (!active.has_value() || active->installation_incarnation != summary.installation_incarnation || active->revision != summary.active_revision)
            continue;

        WebView::Customization::SiteHotlistRow row {
            .installation_id = summary.id,
            .installation_incarnation = summary.installation_incarnation,
            .active_revision = summary.active_revision,
            .is_style = summary.kind == WebView::Customization::Kind::Style,
            .name = summary.name,
            .enabled = summary.enabled,
            .site_disabled = TRY(manager->is_site_disabled(summary.id, url)),
            .metadata_matches = false,
            .metadata_preview_unavailable = false,
            .matching_style_sections = 0,
            .total_style_sections = 0,
            .script_activity = "pending"_string,
            .style_active_here = false,
            .style_activity_known = activity.style_activity_known,
        };
        if (summary.kind == WebView::Customization::Kind::Script) {
            auto matches = manager->preview_script_match(summary.id, summary.installation_incarnation, summary.active_revision, url, false);
            if (matches.is_error())
                row.metadata_preview_unavailable = true;
            else
                row.metadata_matches = matches.release_value();
            for (auto const& script : activity.scripts) {
                if (script.installation_id == row.installation_id
                    && script.installation_incarnation == row.installation_incarnation
                    && script.revision == row.active_revision) {
                    if (script.state == "ran"sv) {
                        row.script_activity = script.state;
                        break;
                    }
                    if (row.script_activity == "pending"sv)
                        row.script_activity = script.state;
                }
            }
            if (!row.metadata_preview_unavailable && !row.metadata_matches && row.script_activity == "pending"sv) {
                bool has_document_activity = activity.scripts.find_if([&](auto const& script) {
                    return script.installation_id == row.installation_id
                        && script.installation_incarnation == row.installation_incarnation
                        && script.revision == row.active_revision;
                }) != activity.scripts.end();
                if (!has_document_activity)
                    row.script_activity = "not-matched"_string;
            }
        } else {
            auto sections = manager->preview_user_style_sections(summary.id, summary.installation_incarnation, summary.active_revision, url);
            if (sections.is_error()) {
                row.metadata_preview_unavailable = true;
            } else {
                row.matching_style_sections = sections.value().matching_ranges;
                row.total_style_sections = sections.value().total_ranges;
                row.metadata_matches = sections.value().matching_ranges > 0;
            }
            row.style_active_here = activity.styles.find_if([&](auto const& style) {
                return style.installation_id == row.installation_id && style.installation_incarnation == row.installation_incarnation && style.revision == row.active_revision;
            }) != activity.styles.end();
        }
        result.rows.append(move(row));
    }
    return result;
}

ErrorOr<void> set_site_customization_disabled(View& view, StringView expected_url, StringView installation_id, StringView installation_incarnation, u32 active_revision, bool disabled)
{
    if (installation_id.is_empty() || installation_id.bytes().size() > MAX_SITE_HOTLIST_ID_BYTES
        || installation_incarnation.is_empty() || installation_incarnation.bytes().size() > MAX_SITE_HOTLIST_ID_BYTES)
        return Error::from_string_literal("The selected customization is invalid");
    auto url = TRY(validate_expected_site_url(view, expected_url));
    auto* manager = TRY(manager_for_view(view));
    auto active = TRY(manager->active(installation_id));
    if (!active.has_value()
        || active->installation_incarnation != installation_incarnation
        || active->revision != active_revision)
        return Error::from_string_literal("The selected customization changed; refresh the site list");
    return manager->set_site_disabled(installation_id, url, disabled);
}

}
