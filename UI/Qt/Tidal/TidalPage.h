/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QPointer>
#include <UI/Qt/WebUIPage.h>

class QJsonObject;

namespace Ladybird {

class RemoteView;
class TidalService;

class TidalPage final : public QObject, public WebUIPage {
public:
    TidalPage(u64 web_ui_id, WebView::IsPrivate, Optional<u64> owner_view_id);
    ~TidalPage() override;

    void received_message(String const& name, JsonValue const& data) override;

private:
    friend class TidalService;
    RemoteView* owner_view() const;
    void publish(String name, QJsonObject const&);
    void respond(qint64 request_id, QJsonObject const&);

    WebView::IsPrivate m_is_private;
    Optional<u64> m_owner_view_id;
    QPointer<TidalService> m_service;
};

}
