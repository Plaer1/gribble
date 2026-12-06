/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/JsonValue.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/WebUI.h>

namespace WebView {

class WEBVIEW_API CustomizationUI final : public WebUI {
    WEB_UI(CustomizationUI);

protected:
    virtual OwnPtr<IPC::Message> try_parse_message(IPC::ReceivedMessageBytes const&, Queue<IPC::Attachment>&) override;

private:
    virtual void register_interfaces() override;

    ErrorOr<Customization::Manager*> manager();
    HistoryStore* history_for_favicons();
    struct SiteFaviconAsset {
        String site;
        String png;
    };
    Optional<SiteFaviconAsset> site_favicon(Customization::Manager&, Customization::Summary const&, HistoryStore&);
    void list_customizations(JsonValue const&);
    void get_customization(JsonValue const&);
    void preview_script_match(JsonValue const&);
    void preview_user_style_sections(JsonValue const&);
    void list_stored_value_keys(JsonValue const&);
    void reveal_stored_value(JsonValue const&);
    void delete_stored_value(JsonValue const&);
    void preview_source(JsonValue const&);
    void stage_source(JsonValue const&);
    void stage_import(JsonValue const&);
    void promote(JsonValue const&);
    void cancel_review(JsonValue const&);
    void set_enabled(JsonValue const&);
    void set_site_disabled(JsonValue const&);
    void move_customization(JsonValue const&);
    void rollback(JsonValue const&);
    void remove(JsonValue const&);
    void install_from_url(JsonValue const&);
    void check_update(JsonValue const&);
    void list_menu_commands(JsonValue const&);
    void invoke_menu_command(JsonValue const&);
    void get_style_variables(JsonValue const&);
    void set_style_variables(JsonValue const&);
    void recompile_style(JsonValue const&);
    void validate_style_variable_import(JsonValue const&);
    void export_backup(JsonValue const&);
    void runtime_status(JsonValue const&);
    ErrorOr<Customization::Runtime*> runtime();
    void finish_stage(String request_id, Customization::StagedReview, Customization::Kind, String source, Optional<String> note = {});
    void report_error(StringView response_name, JsonValue const& request, StringView message);

    struct IconTargets {
        u32 revision { 0 };
        Vector<String> sites;
    };
    HashMap<String, IconTargets> m_icon_targets;
    OwnPtr<HistoryStore> m_favicon_history;
};

}
