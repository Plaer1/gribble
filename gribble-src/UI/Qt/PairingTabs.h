/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>

namespace Ladybird {

class BrowserWindow;
class Tab;

// Owned by the profile's PairingClient adapter. UI thread only.
class PairingTabs final : public QObject {
public:
    void clear_cursor();
    QStringList capabilities() const;
    void set_downloads_enabled(bool enabled) { m_downloads_enabled = enabled; }
    void dispatch(QJsonObject const& command, std::function<bool()> may_act, std::function<void(QJsonObject)> done);
    Tab* resolve_document(QJsonObject const& command) const;

private:
    class Cursor;
    QPointer<Cursor> m_cursor;
    struct Target;
    Target* resolve(QJsonObject const&) const;
    QJsonObject describe(Target const&) const;
    void set_scope(QJsonObject const&);
    QJsonObject list_tabs(QJsonObject const&);
    void navigate(QJsonObject const&, std::function<bool()>, std::function<void(QJsonObject)>);

    QString m_binding;
    qint64 m_policy { 0 };
    QHash<QString, Target*> m_targets;
    bool m_downloads_enabled { false };
};

}
