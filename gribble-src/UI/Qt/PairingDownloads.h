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

class PairingTabs;
class Tab;

class PairingDownloads final : public QObject {
public:
    explicit PairingDownloads(PairingTabs& tabs)
        : m_tabs(tabs)
    {
    }
    QStringList capabilities() const;
    void dispatch(QJsonObject const&, std::function<bool()> may_act, std::function<void(QJsonObject)> done);

private:
    struct Transfer {
        QPointer<Tab> tab;
        QString job;
    };
    PairingTabs& m_tabs;
    QString m_binding;
    qint64 m_policy { 0 };
    QHash<QString, Transfer> m_transfers;
};

}
