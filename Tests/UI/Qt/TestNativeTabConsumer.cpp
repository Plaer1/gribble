/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Native UI consumer fixture. The integration patch registers this as a
 * manually invoked, temporary-profile browser check.
 */

#include <AK/Format.h>
#include <AK/Vector.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Tab.h>

#include <QCoreApplication>
#include <QTimer>

using namespace Ladybird;

static URL::URL parse_url(StringView text)
{
    auto parsed = URL::Parser::basic_parse(text);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

static void fail_fixture(StringView message)
{
    warnln("Native tab consumer fixture failed: {}", message);
    QCoreApplication::exit(1);
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Application::create(arguments));
    if (application->should_exit_after_profile_coordination())
        return Error::from_string_literal("Native tab consumer fixture profile unexpectedly coordinated to another process");

    auto base_url = ak_string_from_qstring(qEnvironmentVariable("NATIVE_TAB_FIXTURE_BASE"));
    if (base_url.is_empty())
        return Error::from_string_literal("NATIVE_TAB_FIXTURE_BASE is required");

    auto start_url = parse_url(MUST(String::formatted("{}/start", base_url)));
    auto ordinary_background_url = parse_url(MUST(String::formatted("{}/ordinary-background", base_url)));

    Vector<BookmarkItem::Bookmark> bookmarks;
    bookmarks.ensure_capacity(3000);
    for (size_t index = 0; index < 3000; ++index) {
        auto url = parse_url(MUST(String::formatted("{}/bulk/{}", base_url, index)));
        bookmarks.append({
            .url = move(url),
            .title = MUST(String::formatted("Bulk leaf {}", index)),
            .favicon_hash = {},
        });
    }

    auto folder_id = TRY(Application::bookmark_store().add_folder_with_bookmarks("Native stack scale fixture"_string, move(bookmarks)));

    ChromeStyle::install_application_style();
    SystemAppearance::the().apply_interface_theme(Application::settings().appearance().interface_theme);

    Vector<URL::URL> initial_urls;
    initial_urls.append(start_url);
    auto& window = application->new_window(initial_urls, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, ShowWindow::Yes);

    auto* timeout_timer = new QTimer(&window);
    timeout_timer->setSingleShot(true);
    QObject::connect(timeout_timer, &QTimer::timeout, &window, [] {
        fail_fixture("timed out waiting for actual normal and bulk tab operations");
    });
    timeout_timer->start(60000);

    auto* poll_timer = new QTimer(&window);
    poll_timer->setInterval(10);
    bool ordinary_tab_started = false;
    bool bulk_import_started = false;
    Tab* original_tab = nullptr;
    Tab* ordinary_background_tab = nullptr;
    WebView::TabModel* observed_model = nullptr;
    Optional<WebView::TabModel::ChangeObserverId> observer_id;
    size_t structural_delta_count = 0;
    size_t inserted_item_count = 0;
    size_t removed_item_count = 0;
    size_t moved_item_count = 0;

    QObject::connect(poll_timer, &QTimer::timeout, &window, [&] {
        if (!ordinary_tab_started) {
            original_tab = window.current_tab();
            if (!original_tab || !original_tab->is_loaded() || original_tab->view().is_loading()
                || original_tab->view().title().to_utf8() != "Native owner tab"sv)
                return;
            if (original_tab->url() != start_url)
                return;

            ordinary_background_tab = window.try_new_tab_from_url(ordinary_background_url, Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
            if (!ordinary_background_tab) {
                fail_fixture("the ordinary background tab request was refused");
                return;
            }
            ordinary_tab_started = true;
            return;
        }

        if (!bulk_import_started) {
            if (!ordinary_background_tab || !ordinary_background_tab->is_loaded() || ordinary_background_tab->view().is_loading()
                || ordinary_background_tab->view().title().to_utf8() != "Ordinary background tab"sv)
                return;
            if (window.current_tab() != original_tab) {
                fail_fixture("ordinary background navigation changed the active tab");
                return;
            }

            auto identity_result = window.session().logical_tab_identity(original_tab->logical_tab_id());
            if (identity_result.is_error() || !identity_result.value().has_value()) {
                fail_fixture("the selected native tab has no persisted logical identity");
                return;
            }
            auto identity = identity_result.value().value();

            auto& model = window.session().tab_model();
            observed_model = &model;
            auto observer_result = model.add_change_observer([&](WebView::TabModelDelta const& delta) {
                bool is_structural = !delta.inserted.is_empty() || !delta.removed.is_empty() || !delta.moved.is_empty();
                if (!is_structural)
                    return;
                ++structural_delta_count;
                inserted_item_count += delta.inserted.size();
                removed_item_count += delta.removed.size();
                moved_item_count += delta.moved.size();
            });
            if (observer_result.is_error()) {
                fail_fixture("could not observe the real session model publication");
                return;
            }
            observer_id = observer_result.release_value();

            bulk_import_started = true;
            auto import_result = window.open_bookmark_folder_as_stack_from_dashboard(identity, folder_id, false);
            if (import_result.is_error()) {
                model.remove_change_observer(observer_id.value());
                observer_id.clear();
                fail_fixture("the native bookmark-folder stack import failed");
                return;
            }

            size_t loaded_tab_hosts = 0;
            for (int index = 0; index < window.tab_count(); ++index) {
                auto* tab = window.tab_at(index);
                if (tab && tab->is_loaded())
                    ++loaded_tab_hosts;
            }

            auto counts = model.lifecycle_counts();
            auto window_id = window.session_window_id();
            if (!window_id.has_value()) {
                fail_fixture("the browser window has no native session identity");
                return;
            }
            auto active_tab = model.active_tab(window_id.value());
            auto selected_tab = model.selected_tab(window_id.value());

            bool valid = window.tab_count() == 3002
                && model.tab_count() == 3002
                && model.stack_count() == 1
                && counts.dormant_tab_count == 3000
                && loaded_tab_hosts == 2
                && window.current_tab() == original_tab
                && active_tab.has_value() && active_tab.value() == original_tab->logical_tab_id()
                && selected_tab.has_value() && selected_tab.value() == original_tab->logical_tab_id()
                && structural_delta_count == 1
                && inserted_item_count == 3001
                && removed_item_count == 0
                && moved_item_count == 0;

            if (!valid) {
                warnln("native-scale state: widgets={} rows={} stacks={} dormant={} loaded_hosts={} structural_deltas={} inserted={} removed={} moved={}",
                    window.tab_count(), model.tab_count(), model.stack_count(), counts.dormant_tab_count,
                    loaded_tab_hosts, structural_delta_count, inserted_item_count, removed_item_count, moved_item_count);
                fail_fixture("ordinary background behavior or the 3000-row dormant stack invariants did not hold");
                return;
            }

            poll_timer->stop();
            QTimer::singleShot(200, &window, [&] {
                size_t settled_loaded_tab_hosts = 0;
                for (int index = 0; index < window.tab_count(); ++index) {
                    auto* tab = window.tab_at(index);
                    if (tab && tab->is_loaded())
                        ++settled_loaded_tab_hosts;
                }

                auto settled_counts = observed_model->lifecycle_counts();
                auto settled_window_id = window.session_window_id();
                auto settled_active_tab = settled_window_id.has_value() ? observed_model->active_tab(settled_window_id.value()) : Optional<WebView::SessionTabId> {};
                auto settled_selected_tab = settled_window_id.has_value() ? observed_model->selected_tab(settled_window_id.value()) : Optional<WebView::SessionTabId> {};
                bool settled_valid = window.tab_count() == 3002
                    && observed_model->tab_count() == 3002
                    && observed_model->stack_count() == 1
                    && settled_counts.dormant_tab_count == 3000
                    && settled_loaded_tab_hosts == 2
                    && ordinary_background_tab && ordinary_background_tab->is_loaded()
                    && !ordinary_background_tab->view().is_loading()
                    && ordinary_background_tab->view().title().to_utf8() == "Ordinary background tab"sv
                    && window.current_tab() == original_tab
                    && settled_active_tab.has_value() && settled_active_tab.value() == original_tab->logical_tab_id()
                    && settled_selected_tab.has_value() && settled_selected_tab.value() == original_tab->logical_tab_id()
                    && structural_delta_count == 1
                    && inserted_item_count == 3001
                    && removed_item_count == 0
                    && moved_item_count == 0;

                if (observer_id.has_value()) {
                    observed_model->remove_change_observer(observer_id.value());
                    observer_id.clear();
                }
                timeout_timer->stop();
                if (!settled_valid) {
                    warnln("settled native-scale state: widgets={} rows={} stacks={} dormant={} loaded_hosts={} structural_deltas={} inserted={} removed={} moved={}",
                        window.tab_count(), observed_model->tab_count(), observed_model->stack_count(), settled_counts.dormant_tab_count,
                        settled_loaded_tab_hosts, structural_delta_count, inserted_item_count, removed_item_count, moved_item_count);
                    fail_fixture("a queued UI turn changed the ordinary hosts, selection, or dormant stack state");
                    return;
                }

                outln("PASS: ordinary background navigation loaded once; 3000-row stack stayed dormant through a bounded event-loop settle with two hosts and unchanged selection.");
                QCoreApplication::exit(0);
            });
        }
    });
    poll_timer->start();

    return application->execute();
}
