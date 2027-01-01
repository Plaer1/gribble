/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <UI/Qt/WebUIPage.h>
#include <QTimer>

namespace Ladybird {

class DownloadSettingsPage final : public WebUIPage {
public:
    DownloadSettingsPage(u64 web_ui_id, WebView::IsPrivate, u64 owner_view_id);
    virtual ~DownloadSettingsPage() override;

private:
    virtual void received_message(String const&, JsonValue const&) override;
    JsonValue request(JsonObject) const;
    void publish(bool initial, bool unsolicited = false);
    void error(String const&);

    WebView::IsPrivate m_is_private;
    u64 m_view_id;
    u64 m_observer_id { 0 };
    QTimer m_refresh;
    JsonObject m_preferences;
    JsonObject m_chosen_folders;
};

}
