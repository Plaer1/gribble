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
    auto search_page = TRY(manager->list_page(""sv, {}, static_cast<size_t>(offset), SITE_HOTLIST_PAGE_SIZE, {}, {}, WebView::Customization::SummarySortOrder::Name));
    WebView::Customization::SiteHotlistPage result {
        .request_id = request_id,
        .current_url = url.serialize(),
        .is_private = view.is_private() == WebView::IsPrivate::Yes,
        .scripts_globally_enabled = WebView::Application::settings().customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, *site),
        .styles_globally_enabled = WebView::Application::settings().customization_site_enabled_for_host(WebView::CustomizationSiteKind::UserStyles, *site),
        .rows = {},
        .offset = offset,
        .has_more = search_page.has_more,
        .error = {},
    };
    result.rows.ensure_capacity(search_page.items.size());
    for (auto const& summary : search_page.items) {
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
        };
        if (summary.kind == WebView::Customization::Kind::Script) {
            auto matches = manager->preview_script_match(summary.id, summary.installation_incarnation, summary.active_revision, url, false);
            if (matches.is_error())
                row.metadata_preview_unavailable = true;
            else
                row.metadata_matches = matches.release_value();
        } else {
            auto sections = manager->preview_user_style_sections(summary.id, summary.installation_incarnation, summary.active_revision, url);
            if (sections.is_error()) {
                row.metadata_preview_unavailable = true;
            } else {
                row.matching_style_sections = sections.value().matching_ranges;
                row.total_style_sections = sections.value().total_ranges;
                row.metadata_matches = sections.value().matching_ranges > 0;
            }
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
