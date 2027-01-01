/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>
#include <LibURL/Forward.h>
#include <LibWebView/Forward.h>
#include <QString>

class QDropEvent;
class QWidget;

namespace Ladybird {

class BrowserWindow;

bool handle_torrent_drop(QWidget&, QDropEvent&);
QString torrent_source_from_user_url(URL::URL const&);

// Sources are user-entered magnet links or native file selections, never page-provided paths.
void open_torrent_picker(BrowserWindow&, u64 view_id, WebView::IsPrivate, QString source = {});

}
