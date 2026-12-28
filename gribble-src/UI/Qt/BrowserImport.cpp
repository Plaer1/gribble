/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <LibURL/Parser.h>
#include <LibWebView/HistoryStore.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BrowserImport.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/StringUtils.h>

#include <QElapsedTimer>
#include <QJsonArray>
#include <QStatusBar>
#include <QTimer>

namespace Ladybird {

static Optional<URL::URL> import_url(QJsonObject const& row)
{
    auto text = row.value("url").toString();
    if (text.isEmpty() || text.size() > 8192)
        return {};
    auto url = URL::Parser::basic_parse(ak_string_from_qstring(text));
    if (!url.has_value() || url->includes_credentials() || (url->scheme() != "https"sv && url->scheme() != "http"sv))
        return {};
    return url;
}

static String import_title(QJsonObject const& row)
{
    return ak_string_from_qstring(row.value("title").toString().left(1024));
}

static void collect_bookmarks(Vector<BookmarkItem> const& items, HashTable<String>& seen)
{
    for (auto const& item : items) {
        if (item.is_bookmark())
            seen.set(item.bookmark().url.serialize());
        else
            collect_bookmarks(item.folder().children, seen);
    }
}

struct BookmarkImport {
    HashTable<String> seen;
    int remaining { 10000 };
    int imported { 0 };
    qsizetype skipped { 0 };
    size_t budget { BookmarkStore::maximum_bulk_folder_serialized_bytes - 2048 };

    Vector<BookmarkItem> read(QJsonArray const& rows, int depth = 0)
    {
        Vector<BookmarkItem> items;
        auto now = UnixDateTime::now();
        for (qsizetype i = 0; i < rows.size(); ++i) {
            if (!remaining || depth >= 32) {
                skipped += rows.size() - i;
                break;
            }
            --remaining;
            auto row = rows.at(i).toObject();
            auto title = import_title(row);
            auto children = row.value("children").toArray();
            auto url = import_url(row);
            if (children.isEmpty() && (!url.has_value() || seen.contains(url->serialize()))) {
                ++skipped;
                continue;
            }
            if (children.isEmpty() && title.is_empty())
                title = url->serialize();
            auto bytes = 256 + 6 * (title.bytes().size() + (url.has_value() ? url->serialize().bytes().size() : 0));
            if (bytes > budget) {
                ++skipped;
                continue;
            }
            budget -= bytes;
            if (!children.isEmpty()) {
                auto nested = read(children, depth + 1);
                if (!nested.is_empty())
                    items.append({ generate_random_uuid(), now, now, BookmarkItem::Folder { AK::move(title), AK::move(nested) } });
                continue;
            }
            seen.set(url->serialize());
            items.append({ generate_random_uuid(), now, now, BookmarkItem::Bookmark { url.release_value(), AK::move(title), {} } });
            ++imported;
        }
        return items;
    }
};

// HistoryStore is owned by the UI thread. Yield regularly even on slow disks, and
// tie the timer to the destination window so no import outlives its owner.
static void queue_history(BrowserWindow& window, QJsonArray rows)
{
    auto* timer = new QTimer(&window);
    QObject::connect(timer, &QTimer::timeout, &window, [timer, &window, rows = AK::move(rows), index = 0, imported = 0, failed = 0]() mutable {
        auto& store = Application::history_store();
        QElapsedTimer elapsed;
        elapsed.start();
        auto limit = qMin<qsizetype>(rows.size(), 10000);
        while (index < limit && elapsed.elapsed() < 6) {
            auto row = rows.at(index++).toObject();
            auto url = import_url(row);
            auto time = row.value("time").toInteger();
            if (!url.has_value() || time <= 0 || time > UnixDateTime::now().seconds_since_epoch() || store.entry_for_url(*url).has_value())
                continue;
            store.record_visit(*url, import_title(row), UnixDateTime::from_seconds_since_epoch(time));
            if (store.entry_for_url(*url).has_value())
                ++imported;
            else
                ++failed;
        }
        if (index < limit)
            return;
        timer->stop();
        timer->deleteLater();
        window.statusBar()->showMessage(QObject::tr("History import finished. %1 added, %2 skipped, %3 failed.").arg(imported).arg(rows.size() - imported - failed).arg(failed), 15000);
    });
    timer->start(1);
}

QString apply_browser_import(BrowserWindow& window, QJsonObject const& data, QString const& source)
{
    if (window.is_private() == WebView::IsPrivate::Yes)
        return QObject::tr("Open a regular window to import browser data.");

    QStringList summary;
    auto bookmarks = data.value("bookmarks").toArray();
    if (!bookmarks.isEmpty()) {
        BookmarkImport batch;
        auto& store = Application::bookmark_store();
        collect_bookmarks(store.root_items(), batch.seen);
        auto items = batch.read(bookmarks);
        if (!items.is_empty() && store.add_imported_folder(ak_string_from_qstring(QObject::tr("Imported from %1").arg(source.left(128))), AK::move(items)).is_error())
            summary << QObject::tr("Could not save the imported bookmarks.");
        else
            summary << QObject::tr("Bookmarks added: %1. Skipped: %2.").arg(batch.imported).arg(batch.skipped);
    }

    auto tabs = data.value("tabs").toArray();
    if (!tabs.isEmpty() && (!window.session_window_id().has_value() || !window.tab_count())) {
        summary << QObject::tr("This window cannot add background tabs.");
    } else if (!tabs.isEmpty()) {
        HashTable<String> seen;
        HashMap<String, WebView::StackId> groups;
        for (int i = 0; i < window.tab_count(); ++i)
            seen.set(window.logical_tab_url_at(i).serialize());

        int imported = 0;
        int failed = 0;
        int lost_metadata = 0;
        auto batch = window.tab_widget().defer_expensive_tab_insert_updates();
        for (qsizetype i = 0; i < tabs.size() && i < 1000; ++i) {
            auto row = tabs.at(i).toObject();
            auto url = import_url(row);
            if (!url.has_value() || seen.contains(url->serialize()))
                continue;
            auto group = ak_string_from_qstring(row.value("group").toString().left(128));
            auto parent = groups.get(group);
            auto id = window.create_logical_tab_record(*url, import_title(row), false, false, {}, nullptr, parent);
            if (!id.has_value()) {
                ++failed;
                continue;
            }
            seen.set(url->serialize());
            auto& tab = window.materialize_tab(*id);
            if (!group.is_empty() && !parent.has_value()) {
                auto stack = window.create_stack_for_tab(*id, group);
                if (stack.is_error())
                    ++lost_metadata;
                else
                    groups.set(group, stack.release_value());
            }
            if (row.value("pinned").toBool()) {
                window.pin_tab(tab);
                if (!tab.is_pinned())
                    ++lost_metadata;
            }
            ++imported;
        }
        if (imported) {
            window.sync_session_tab_order();
            window.flush_tab_model_snapshot();
        }
        summary << QObject::tr("Background tabs added: %1. Skipped: %2. Failed: %3.").arg(imported).arg(tabs.size() - imported - failed).arg(failed);
        if (lost_metadata)
            summary << QObject::tr("Groups or pins that could not be restored: %1.").arg(lost_metadata);
    }

    auto history = data.value("history").toArray();
    if (!history.isEmpty()) {
        summary << QObject::tr("History entries queued: %1. Keep this window open until the import finishes.").arg(qMin<qsizetype>(history.size(), 10000));
        queue_history(window, AK::move(history));
    }
    return summary.isEmpty() ? QObject::tr("No data found to import.") : summary.join('\n');
}

}
