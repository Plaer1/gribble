/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonValue.h>
#include <LibWebView/WebUI.h>

namespace WebView {

class WEBVIEW_API CustomizationUI final : public WebUI {
    WEB_UI(CustomizationUI);

protected:
    virtual OwnPtr<IPC::Message> try_parse_message(ReadonlyBytes, Queue<IPC::Attachment>&) override;

private:
    virtual void register_interfaces() override;

    ErrorOr<Customization::Manager*> manager();
    void list_customizations(JsonValue const&);
    void get_customization(JsonValue const&);
    void preview_source(JsonValue const&);
    void stage_source(JsonValue const&);
    void stage_import(JsonValue const&);
    void promote(JsonValue const&);
    void cancel_review(JsonValue const&);
    void set_enabled(JsonValue const&);
    void rollback(JsonValue const&);
    void remove(JsonValue const&);
    void report_error(StringView response_name, JsonValue const& request, StringView message);
};

}
