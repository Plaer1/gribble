/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QApplication>
#include <QDrag>
#include <QFileInfo>
#include <QMimeData>
#include <QUrl>

namespace Ladybird {

// The popup can disappear and the manager can refresh during the native drag.
// Snapshot local file URLs first and keep the drag independent of either view.
inline void drag_download_files(QStringList const& paths)
{
    QList<QUrl> urls;
    for (auto const& path : paths) {
        auto file = QFileInfo(path);
        if (file.isAbsolute() && file.isFile())
            urls.append(QUrl::fromLocalFile(file.absoluteFilePath()));
    }
    if (urls.isEmpty())
        return;
    auto* mime = new QMimeData;
    mime->setUrls(urls);
    auto* drag = new QDrag(QApplication::instance());
    drag->setMimeData(mime);
    drag->exec(Qt::CopyAction);
}

}
