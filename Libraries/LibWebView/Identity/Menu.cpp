/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NeverDestroyed.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/Identity/Menu.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/ViewImplementation.h>

namespace WebView::Identity {

static void apply_to_active_tab(Optional<IdentityOverride> override)
{
    auto view = Application::the().active_web_view();
    if (!view.has_value())
        return;
    if (auto result = view->session().identity_service().set_tab_override(view->view_id(), move(override)); result.is_error()) {
        warnln("Unable to switch the tab's identity: {}", result.error());
        return;
    }
    view->reload();
}

static NonnullRefPtr<Menu> create_identity_menu()
{
    auto menu = Menu::create("Identity"sv);

    menu->add_action(Action::create("Identity Settings and Diagnostics..."sv, ActionID::OpenSettingsPage, [] {
        auto tab = Application::the().active_web_view();
        auto url = tab.has_value() ? MUST(String::formatted("about:identity?tab={}", tab->view_id())) : "about:identity"_string;
        if (auto parsed = URL::Parser::basic_parse(url); parsed.has_value())
            Application::the().open_url_in_new_tab(*parsed, Web::HTML::ActivateTab::Yes);
    }));
    menu->add_separator();

    menu->add_action(Action::create("This Tab: Follow Identity Settings"sv, ActionID::SpoofUserAgent, [] {
        apply_to_active_tab({});
    }));
    menu->add_action(Action::create("This Tab: Ladybird (Native)"sv, ActionID::SpoofUserAgent, [] {
        apply_to_active_tab(IdentityOverride { .context_id = 0, .action = IdentityPolicyAction::Native, .profile_id = {} });
    }));

    return menu;
}

Menu& identity_menu()
{
    static NeverDestroyed<NonnullRefPtr<Menu>> menu { create_identity_menu() };
    return **menu;
}

}
