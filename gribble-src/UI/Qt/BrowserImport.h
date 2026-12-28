/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QJsonObject>
#include <QString>

namespace Ladybird {

class BrowserWindow;

QString apply_browser_import(BrowserWindow&, QJsonObject const& data, QString const& source);

}
