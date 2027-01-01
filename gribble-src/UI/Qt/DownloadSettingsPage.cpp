/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/StandardPaths.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/DownloadCenterWindow.h>
#include <UI/Qt/DownloadSettingsPage.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/RemoteView.h>
#include <UI/Qt/StringUtils.h>
#include <QApplication>
#include <QDesktopServices>
#include <QFileDialog>
#include <QPointer>
#include <QStorageInfo>
#include <QUrl>
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#    pragma push_macro("signals")
#    undef signals
#    include <gio/gio.h>
#    pragma pop_macro("signals")
#endif

namespace Ladybird {

static String system_downloads_folder()
{
    auto path = Core::StandardPaths::downloads_directory();
    return String::from_utf8_with_replacement_character(path.view());
}

DownloadSettingsPage::DownloadSettingsPage(u64 id, WebView::IsPrivate is_private, u64 owner_view_id)
    : WebUIPage(id)
    , m_is_private(is_private)
    , m_view_id(owner_view_id)
{
    m_refresh.setSingleShot(true);
    m_refresh.setInterval(300);
    QObject::connect(&m_refresh, &QTimer::timeout, [this] { publish(false, true); });
}

DownloadSettingsPage::~DownloadSettingsPage()
{
    if (m_observer_id)
        RemoteDownloadCenter::the().remove_observer(m_observer_id);
}

JsonValue DownloadSettingsPage::request(JsonObject request) const
{
    request.set("viewId"sv, m_view_id);
    return RemoteDownloadCenter::the().request(request);
}

void DownloadSettingsPage::error(String const& message)
{
    send_message("downloadPreferencesError"_string, message);
}

void DownloadSettingsPage::publish(bool initial, bool unsolicited)
{
    JsonObject get;
    get.set("operation"sv, "getPreferences"sv);
    auto result = request(move(get));
    if (!result.is_object() || !result.as_object().get_object("preferences"sv).has_value()) {
        error("Download preferences are unavailable."_string);
        return;
    }
    auto const& preferences = result.as_object().get_object("preferences"sv).value();
    if (unsolicited && JsonValue { m_preferences }.equals(preferences))
        return;
    m_preferences = preferences;
    JsonObject response;
    response.set("preferences"sv, preferences);
    response.set("private"sv, m_is_private == WebView::IsPrivate::Yes);
    response.set("external"sv, unsolicited);
    response.set("defaultFolder"sv, system_downloads_folder());
    if (initial) {
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
        response.set("canCheckAssociations"sv, true);
#endif
        JsonObject catalog;
        catalog.set("operation"sv, "catalog"sv);
        JsonObject plan;
        plan.set("operation"sv, "plan"sv);
        plan.set("planner"sv, move(catalog));
        response.set("catalog"sv, request(move(plan)));
        if (!m_observer_id) {
            m_observer_id = RemoteDownloadCenter::the().add_observer([this] {
                auto event = RemoteDownloadCenter::the().last_change();
                if (!m_refresh.isActive() && event.is_object() && event.as_object().get_bool("isPrivate"sv) == (m_is_private == WebView::IsPrivate::Yes))
                    m_refresh.start();
            });
        }
    }
    send_message("downloadPreferences"_string, move(response));
}

void DownloadSettingsPage::received_message(String const& name, JsonValue const& data)
{
    if (name != "downloadPreferences"sv || !data.is_object())
        return;
    auto const& input = data.as_object();
    auto action = input.get_string("action"sv);
    if (action == "load"sv) {
        m_chosen_folders = {};
        publish(true);
        return;
    }
    if (!consume_user_activation()) {
        error("Click the control again to confirm this change."_string);
        return;
    }
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    if (action == "associations"sv) {
        auto handler_name = [](GAppInfo* handler) -> String {
            if (!handler)
                return {};
            auto const* display_name = g_app_info_get_display_name(handler);
            auto name = display_name ? String::from_utf8_with_replacement_character({ display_name, strlen(display_name) }) : String {};
            g_object_unref(handler);
            return name;
        };
        JsonObject handlers;
        handlers.set("magnet"sv, handler_name(g_app_info_get_default_for_uri_scheme("magnet")));
        handlers.set("torrent"sv, handler_name(g_app_info_get_default_for_type("application/x-bittorrent", false)));
        send_message("downloadAssociations"_string, move(handlers));
        return;
    }
#endif
    if (action == "apply"sv) {
        auto patch = input.get_object("preferences"sv);
        if (!patch.has_value())
            return;
        // Folder strings from page script are never a grant to write there.
        for (auto key : { "saveDirectory"sv, "torrentDirectory"sv, "directory"sv }) {
            if (auto path = patch->get_string(key); path.has_value() && !path->is_empty() && m_chosen_folders.get_string(key) != *path) {
                error("Choose a destination with the folder picker."_string);
                return;
            }
        }
        JsonObject update;
        update.set("operation"sv, "preferences"sv);
        update.set("preferences"sv, *patch);
        auto result = request(move(update));
        if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
            error(result.is_object() ? result.as_object().get_string("error"sv).value_or("Download settings could not be saved."_string) : "Download settings could not be saved."_string);
            return;
        }
        m_chosen_folders = {};
        publish(false);
        return;
    }

    auto* owner = RemoteView::find(m_view_id);
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = qobject_cast<BrowserWindow*>(widget);
        if (!owner || !window || window->is_private() != m_is_private || !window->tab_for_view(*owner))
            continue;
        // Native dialogs may spin the event loop and destroy the settings tab.
        QPointer<QTimer> alive(&m_refresh);
        if (action == "import"sv || action == "export"sv) {
            auto status = DownloadCenterWindow::transfer_preferences(*window, m_view_id, m_is_private, action == "import"sv);
            if (alive && !status.isEmpty()) {
                publish(false);
                send_message("downloadPreferencesStatus"_string, ak_string_from_qstring(status));
            }
            return;
        }
        auto key = input.get_string("key"sv);
        if (!key.has_value() || (*key != "saveDirectory"sv && *key != "torrentDirectory"sv && *key != "directory"sv))
            return;
        auto path = m_chosen_folders.get_string(*key).value_or(m_preferences.get_string(*key).value_or(String {}));
        if (input.get_bool("reset"sv).value_or(false))
            path = {};
        if (path.is_empty() && !input.get_bool("inherit"sv).value_or(false))
            path = m_chosen_folders.get_string("saveDirectory"sv).value_or(m_preferences.get_string("saveDirectory"sv).value_or(String {}));
        if (path.is_empty())
            path = system_downloads_folder();
        auto folder = qstring_from_ak_string(path);
        if (action == "open"sv) {
            if (!QFileInfo(folder).isDir() || !QDesktopServices::openUrl(QUrl::fromLocalFile(folder)))
                error("This folder is not available."_string);
            return;
        }
        if (action != "choose"sv)
            return;
        auto chosen = QFileDialog::getExistingDirectory(window, QObject::tr("Choose download folder"), folder);
        if (!alive || chosen.isEmpty())
            return;
        QFileInfo info(chosen);
        QStorageInfo storage(chosen);
        if (!info.isWritable() || !info.isDir() || storage.isReadOnly() || (storage.isReady() && storage.bytesAvailable() == 0)) {
            error("Choose a writable folder with free space."_string);
            return;
        }
        auto selected = ak_string_from_qstring(chosen);
        m_chosen_folders.set(*key, selected);
        JsonObject response;
        response.set("key"sv, *key);
        response.set("folder"sv, selected);
        send_message("downloadFolderChosen"_string, move(response));
        return;
    }
    error("The settings tab is no longer available."_string);
}

}
