/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <functional>

class QWidget;

namespace Ladybird {

class PairingClient final : public QObject {
public:
    using MayAct = std::function<bool()>;
    using Done = std::function<void(QJsonObject)>;
    // UI thread only. Recheck MayAct and target identity immediately before an
    // effect, then call Done with {state,result? or error?} exactly once.
    using Dispatch = std::function<void(QJsonObject const&, MayAct, Done)>;
    PairingClient(QObject* parent, QString profile_directory, QStringList capabilities, Dispatch, std::function<void()> clear_cursor);
    void show_dialog(QWidget* parent);

private:
    class State;
    State* m_state;
};

}
