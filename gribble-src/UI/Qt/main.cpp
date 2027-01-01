/*
 * Copyright (c) 2022, Andreas Kling <andreas@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Hub/LaunchArguments.h>
#include <LibCore/BrowserVersion.h>
#include <LibCore/Environment.h>
#include <LibCore/GeolocationProvider.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibMain/Main.h>
#include <LibWebView/Application.h>
#include <LibWebView/URL.h>
#include <LibWebView/Utilities.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/InputMethodModules.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Theme.h>
#include <UI/Qt/TorrentPicker.h>
#if defined(LADYBIRD_QT_HAVE_POSITIONING)
#    include <UI/Qt/GeolocationProviderQt.h>
#endif
#include <UI/Qt/WebContentView.h>

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QStyleHints>
#include <QTimer>
#include <QtGlobal>

#if defined(AK_OS_MACOS)
#    include <QColorSpace>
#    include <QSurfaceFormat>
#    include <UI/Qt/MacWindow.h>
#endif

#if defined(AK_OS_LINUX) || defined(AK_OS_FREEBSD)
#    include <LibWebView/GeolocationProviderPortal.h>
#endif

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>

static bool standard_stream_is_open(DWORD standard_handle)
{
    auto* handle = GetStdHandle(standard_handle);
    return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
}

static void open_console_as(FILE* stream, DWORD standard_handle)
{
    static constexpr auto write_mode_that_also_lets_the_console_mode_be_queried = "w+";
    if (freopen("CONOUT$", write_mode_that_also_lets_the_console_mode_be_queried, stream))
        SetStdHandle(standard_handle, reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stream))));
}

static void print_to_console_of_parent_process_if_asked_to()
{
    if (!Core::Environment::has("LADYBIRD_ATTACH_CONSOLE"sv))
        return;

    auto output_is_open = standard_stream_is_open(STD_OUTPUT_HANDLE);
    auto error_is_open = standard_stream_is_open(STD_ERROR_HANDLE);
    if (output_is_open && error_is_open)
        return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
        return;

    if (!output_is_open)
        open_console_as(stdout, STD_OUTPUT_HANDLE);
    if (!error_is_open)
        open_console_as(stderr, STD_ERROR_HANDLE);
    use_utf8_console_output();
}

static void hold_mutex_that_tells_installer_the_browser_is_running()
{
    (void)CreateMutexA(nullptr, FALSE, LADYBIRD_MUTEX_HELD_WHILE_RUNNING);
}

static BOOL WINAPI leave_console_interrupts_to_the_hub(DWORD event)
{
    return event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT;
}

static ErrorOr<int> run_hub_in_place_of_this_process(ByteString const& hub_path, ReadonlySpan<StringView> arguments, size_t options_end)
{
    Vector<ByteString> hub_arguments;
    for (auto argument : arguments)
        hub_arguments.append(argument);
    hub_arguments.insert(options_end, ByteString::formatted("--ui-pid={}", Core::System::getpid()));

    Core::ProcessSpawnOptions spawn_options {
        .name = "ladybird-hub"sv,
        .executable = hub_path,
        .arguments = hub_arguments,
    };
    // The console of the parent process is where the Hub is sent the Ctrl+C or Ctrl+Break that stops it.
    if (Core::Environment::has("LADYBIRD_ATTACH_CONSOLE"sv))
        AttachConsole(ATTACH_PARENT_PROCESS);

    // A console that has no window still delivers Ctrl+C and Ctrl+Break.
    spawn_options.without_console = GetConsoleCP() == 0;

    SetConsoleCtrlHandler(leave_console_interrupts_to_the_hub, TRUE);
    auto hub = TRY(Core::Process::spawn(spawn_options));
    return hub.wait_for_termination();
}
#endif

// Only native launch requests may select a local file. Defer the dialog until
// window creation/session restoration is finished and a view owns the preview.
static Vector<URL::URL> route_launch_downloads(ReadonlySpan<URL::URL> incoming, WebView::IsPrivate profile)
{
    Vector<URL::URL> pages;
    for (auto const& url : incoming) {
        auto source = Ladybird::torrent_source_from_user_url(url);
        if (source.isEmpty()) {
            pages.append(url);
            continue;
        }
        QTimer::singleShot(0, [source, profile] {
            auto& app = Ladybird::Application::the();
            auto* window = profile == WebView::IsPrivate::Yes ? app.active_window_if_any() : app.non_private_window_if_any();
            if (!window || window->is_private() != profile || !window->current_tab() || !window->current_tab()->is_loaded())
                window = &app.open_new_window(profile);
            window->bring_to_front();
            if (window->current_tab() && window->current_tab()->is_loaded())
                Ladybird::open_torrent_picker(*window, window->view().view_id(), profile, source);
        });
    }
    return pages;
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
#if defined(AK_OS_WINDOWS)
    print_to_console_of_parent_process_if_asked_to();
    hold_mutex_that_tells_installer_the_browser_is_running();
#else
    MUST(Core::System::signal(SIGPIPE, SIG_IGN));
#endif

    AK::set_rich_debug_enabled(true);

    // Headless mode has no use for a UI, so the Hub takes over this process.
    auto browser_arguments = arguments.strings.slice(1);
    auto launch = Hub::LaunchArguments::inspect(browser_arguments);
    if (launch.headless) {
        auto hub_path = TRY(Ladybird::Application::hub_executable_path());
#if defined(AK_OS_WINDOWS)
        return run_hub_in_place_of_this_process(hub_path, browser_arguments, launch.options_end);
#else
        execv(hub_path.characters(), arguments.argv);
        return Error::from_syscall("execv"sv, errno);
#endif
    }

#ifdef LADYBIRD_QT_PLUGINS_PATH
    // Qt ignores the path when it is absent, so the build tree still uses vcpkg's plugins.
    if (auto executable_path = Core::System::current_executable_path(); !executable_path.is_error()) {
        auto executable_dir = QFileInfo(QFile::decodeName(executable_path.value().characters())).absolutePath();
        QCoreApplication::addLibraryPath(executable_dir + QStringLiteral("/" LADYBIRD_QT_PLUGINS_PATH));
    }
#endif

#ifdef LADYBIRD_BUNDLED_QT
    // Fcitx 5 serves the IBus portal even without ibus-daemon, which Qt checks for outside portal mode.
    auto fallbacks = Ladybird::input_method_fallbacks(qgetenv("QT_IM_MODULE"), qEnvironmentVariableIsSet("QT_IM_MODULES"), qEnvironmentVariableIsSet("IBUS_USE_PORTAL"));
    if (!fallbacks.modules.isEmpty())
        qputenv("QT_IM_MODULES", fallbacks.modules);
    if (fallbacks.set_ibus_use_portal)
        qputenv("IBUS_USE_PORTAL", "1");
#endif

    // The web content view is presented in a native child window. Without this attribute, a widget
    // gaining a native window would force every other widget in the browser window to become native
    // as well.
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    if (auto dev_mode = Core::Environment::get("GRIBBLE_DEV_MODE"sv); dev_mode.has_value() && *dev_mode == "1"sv)
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);

#ifdef AK_OS_MACOS
    auto surface_format = QSurfaceFormat::defaultFormat();
    surface_format.setColorSpace(QColorSpace::SRgb);
    QSurfaceFormat::setDefaultFormat(surface_format);
#endif

#if defined(AK_OS_LINUX) || defined(AK_OS_FREEBSD)
    if (WebView::GeolocationProviderPortal::should_be_used())
        WebView::GeolocationProviderPortal::install();
#endif

#if defined(LADYBIRD_QT_HAVE_POSITIONING)
    // Only fall back to Qt on platforms that have no geolocation provider of their own.
    if (!Core::GeolocationProvider::is_available())
        Ladybird::install_qt_geolocation_provider();
#endif

    OwnPtr<Ladybird::Application> app = TRY(Ladybird::Application::create(arguments));
    if (auto exit_status = app->exit_status_if_done(); exit_status.has_value())
        return *exit_status;

    Ladybird::ChromeStyle::install_application_style();
    app->apply_browser_ui_appearance();

    if (auto const& browser_options = Ladybird::Application::browser_options(); !browser_options.headless_mode.has_value()) {
        Ladybird::Theme::set_chrome_roundness(Ladybird::Application::settings().appearance().effective_chrome_roundness());
        Ladybird::SystemAppearance::set_user_prefers_reduced_motion(Ladybird::Application::settings().appearance().low_motion);
        Ladybird::SystemAppearance::the().apply_interface_theme(Ladybird::Application::settings().appearance().interface_theme);
        Ladybird::SystemAppearance::the().apply_color_theme(Ladybird::Application::settings().appearance().color_theme);

        app->on_open_file = [&](auto const& file_url) {
            if (route_launch_downloads({ &file_url, 1 }, WebView::IsPrivate::No).is_empty())
                return;
            if (auto* window = app->non_private_window_if_any()) {
                auto* tab = window->try_new_tab_from_url(file_url, Web::HTML::ActivateTab::Yes, Ladybird::BrowserWindow::TabLocation::end());
                if (!tab) {
                    app->new_window({ file_url });
                    return;
                }
                tab->set_url_is_hidden(false);
                auto& view = tab->view();
#if defined(AK_OS_MACOS)
                Ladybird::make_appkit_window_first_responder(view);
#endif
                view.setFocus();
                window->show();
                window->bring_to_front();
                return;
            }
            app->new_window({ file_url });
        };

        // NB: A request for a regular tab can arrive while a private window is active.
        app->on_new_tab = [&](auto const& incoming) {
            auto urls = route_launch_downloads(incoming, WebView::IsPrivate::No);
            if (urls.is_empty() && !incoming.is_empty())
                return;
            auto* non_private_window = app->non_private_window_if_any();
            if (!non_private_window) {
                if (urls.is_empty())
                    app->open_new_window(WebView::IsPrivate::No);
                else
                    app->new_window(urls);
                return;
            }

            auto& window = *non_private_window;
            if (urls.is_empty())
                window.open_new_tab();
            for (size_t i = 0; i < urls.size(); ++i) {
                auto* tab = window.try_new_tab_from_url(urls[i], (i == 0) ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No, Ladybird::BrowserWindow::TabLocation::end());
                if (!tab) {
                    Vector<URL::URL> remaining_urls;
                    remaining_urls.ensure_capacity(urls.size() - i);
                    for (size_t remaining = i; remaining < urls.size(); ++remaining)
                        remaining_urls.append(urls[remaining]);
                    app->new_window(remaining_urls, app->configuration_for_new_window(), Ladybird::BrowserWindow::IsPopupWindow::No, window.is_private());
                    return;
                }
            }
            window.show();
            window.bring_to_front();
        };

        app->on_new_window = [&](auto const& incoming, WebView::IsPrivate is_private) {
            auto urls = route_launch_downloads(incoming, is_private);
            if (urls.is_empty() && !incoming.is_empty())
                return;
            if (urls.is_empty())
                app->open_new_window(is_private);
            else
                app->new_window(urls, app->configuration_for_new_window(), Ladybird::BrowserWindow::IsPopupWindow::No, is_private);
        };

        auto configuration = app->configuration_for_new_window();

        auto const& settings = Ladybird::Application::settings();
        auto const& startup = settings.startup_settings();
        // `browser_options.urls` is sanitized by LibWebView::Application::create(); when no raw
        // command-line URL is supplied, that vector contains the native new-tab fallback. It is
        // not an explicit URL and must not supplement a complete session restore.
        bool has_explicit_urls = !browser_options.raw_urls.is_empty();
        bool is_automation = browser_options.webdriver_browser_endpoint.has_value();
        bool should_show_first_run_welcome = !settings.first_run_complete()
            && !browser_options.headless_mode.has_value()
            && !is_automation;
        Vector<URL::URL> launch_urls;
        if (has_explicit_urls && !is_automation && browser_options.new_window != WebView::NewWindow::Private) {
            launch_urls = route_launch_downloads(browser_options.urls, WebView::IsPrivate::No);
        } else if (has_explicit_urls || should_show_first_run_welcome) {
            for (auto const& url : browser_options.urls)
                launch_urls.append(url);
        } else if (!is_automation) {
            switch (startup.mode) {
            case WebView::StartupMode::LastSession:
                break;
            case WebView::StartupMode::Homepage:
                launch_urls.append(startup.homepage_url);
                break;
            case WebView::StartupMode::StartPage:
                launch_urls.append(startup.start_page_url);
                break;
            case WebView::StartupMode::SpecificPages:
                for (auto const& url : startup.startup_urls)
                    launch_urls.append(url);
                break;
            }
        }

        // FIXME: On private launch, defer regular session recovery until the user opens a regular window.
        auto* restored_window = is_automation ? nullptr : app->restore_previous_session(configuration);

        if (browser_options.new_window == WebView::NewWindow::Private) {
            app->offer_to_restore_unexpectedly_closed_tabs();
            app->on_new_window(browser_options.urls, WebView::IsPrivate::Yes);
        } else if (restored_window) {
            // A whole restored session replaces the usual startup tab, so only the URLs the user passed open with it.
            // With only pinned tabs restored, the usual startup tabs open after them. A restart passes on the URLs
            // that the browser was started with, which are among the restored tabs already.
            auto follows_restart = Ladybird::Application::session_store(WebView::IsPrivate::No).follows_restart();
            auto restored_everything = app->launch_restore_policy() == Ladybird::SessionLaunchPolicy::Everything;
            if (!follows_restart && (!restored_everything || has_explicit_urls || should_show_first_run_welcome))
                app->open_startup_tabs(*restored_window, launch_urls);
            app->offer_to_restore_unexpectedly_closed_tabs();
        } else {
            if (launch_urls.is_empty()) {
                if (!is_automation && startup.mode == WebView::StartupMode::LastSession)
                    launch_urls.append(startup.start_page_url);
                else
                    launch_urls.append(settings.new_tab_page_url());
            }
            auto& window = app->new_window(launch_urls, configuration);
            window.setWindowTitle(BROWSER_PRODUCT_NAME);
            app->offer_to_restore_unexpectedly_closed_tabs();
        }
    }

    // NB: Messages to the Hub arrive in order, so this comes after whatever these windows have asked to show.
    if (auto* hub = Ladybird::HubConnection::the_if_connected())
        hub->async_ui_did_start();

    auto exit_status = TRY(app->execute());
    auto restart = app->take_restart_command();
    app = nullptr;
    if (restart.has_value())
        TRY(restart->run());
    return exit_status;
}
