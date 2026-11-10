/*
 * Copyright (c) 2024, Andrew Kaster <akaster@serenityos.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/Checked.h>
#include <AK/Debug.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/Math.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
#include <AK/Utf8View.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/ArgsParser.h>
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/File.h>
#include <LibCore/Resource.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/StatsLog.h>
#include <LibCore/System.h>
#include <LibCore/TimeZoneWatcher.h>
#include <LibCore/Timer.h>
#include <LibDatabase/Database.h>
#include <LibCrypto/Hash/SHA2.h>
#include <LibDevTools/DevToolsServer.h>
#include <LibDevTools/FirefoxClient.h>
#include <LibDevTools/StorageHelpers.h>
#include <LibFileSystem/FileSystem.h>
#include <LibGfx/SystemTheme.h>
#include <LibHTTP/Cache/CacheMode.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibHTTP/HeaderList.h>
#include <LibIPC/TransportHandle.h>
#include <LibRequests/NetworkError.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibRequests/RequestControlClient.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/CSS/PropertyList.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/Statuses.h>
#include <LibWebCommon/Loader/DownloadFilename.h>
#include <LibWebCommon/Loader/ContentBlockingSourceBundle.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/WebDriver/TimeoutsConfiguration.h>
#include <LibWebCommon/WebView/SiteIsolation.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContentBlockingListDiagnostics.h>
#include <LibWebView/ContentBlocking/ResourcePack.h>
#include <LibWebView/Customization/UserCSSCompilerDispatcher.h>
#include <LibWebView/AutocompleteService.h>
#include <LibWebView/BlobURLStore.h>
#include <LibWebView/CompositorClient.h>
#include <LibWebView/CompositorPresentationClient.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/CrashReportStore.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/FontService.h>
#include <LibWebView/FontServiceHost.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/HibernationCoordinator.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/HelperProcess.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/Menu.h>
#include <LibWebView/PictureInPictureWindow.h>
#include <LibWebView/ProcessType.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/SiteCompatibility.h>
#include <LibWebView/SpellChecker.h>
#include <LibWebView/StorageAreaRegistry.h>
#include <LibWebView/TabPerformanceMonitor.h>
#include <LibWebView/URL.h>
#include <LibWebView/UserAgent.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebDriverBiDi.h>
#include <LibWebView/WebDriverBrowserConnection.h>
#include <LibWebView/WebWorkerClient.h>
#include <LibWebView/WorkerProcessManager.h>

#if defined(AK_OS_MACOS)
#    include <LibIPC/MachBootstrapListener.h>
#    include <LibIPC/Transport.h>
#    include <LibIPC/TransportBootstrapMach.h>
#endif

#if defined(AK_OS_WINDOWS)
#    include <LibIPC/HandleBrokerServer.h>
#endif

#ifdef USE_DIRECTX
#    include <LibGfx/Direct3DContext.h>
#endif

#if !defined(AK_OS_WINDOWS)
#    include <signal.h>
#    include <sys/wait.h>
#endif

namespace WebView {

static constexpr size_t maximum_content_blocker_list_size = 64 * MiB;

static ErrorOr<Core::AnonymousBuffer> create_dynamic_content_blocking_rules_buffer(StringView rules)
{
    if (rules.bytes().size() > Web::DynamicContentBlockingRules::maximum_import_bytes)
        return Error::from_string_literal("Dynamic content blocking rules exceed 1 MiB");
    auto buffer = TRY(Core::AnonymousBuffer::create_with_size(rules.bytes().size()));
    rules.bytes().copy_to(Bytes { buffer.data<u8>(), buffer.size() });
    return buffer;
}
static constexpr size_t maximum_content_blocker_list_update_attempts = 8;

Application* Application::s_the = nullptr;

static constexpr double default_display_refresh_rate = 60.0;

static double sanitized_display_refresh_rate(double refresh_rate)
{
    if (refresh_rate != refresh_rate || refresh_rate <= 0 || refresh_rate >= AK::Infinity<double>)
        return default_display_refresh_rate;
    return refresh_rate;
}

struct ApplicationSettingsObserver final : public SettingsObserver {
    AK_ALLOC_WITH_KMALLOC;

    virtual void appearance_changed() override
    {
        Application::the().appearance_changed({});
    }

    virtual void tab_settings_changed() override
    {
        Application::the().tab_settings_changed({});
    }

    virtual void languages_changed() override
    {
        Application::the().languages_changed({});
    }

    virtual void browsing_data_settings_changed() override
    {
        Application::request_server_manager().disk_cache_settings_changed();
    }

    virtual void dns_settings_changed() override
    {
        Application::request_server_manager().dns_settings_changed();
    }

    virtual void config_variable_changed(ConfigVariableID variable) override
    {
        if (variable == ConfigVariableID::ShowAdvancedDebugMenu) {
            auto enabled = Application::settings().config_variable_as_bool(ConfigVariableID::ShowAdvancedDebugMenu);
            Application::the().debug_menu().set_visible(enabled);
        }
    }

    virtual void background_networking_settings_changed() override
    {
        Application::the().background_networking_settings_changed({});
    }

    virtual void content_blocker_settings_changed() override
    {
        Application::the().content_blocker_settings_changed({});
    }
};

struct ApplicationBookmarkStoreObserver final : public BookmarkStoreObserver {
    AK_ALLOC_WITH_KMALLOC;

    virtual void bookmarks_changed() override
    {
        Application::the().bookmarks_changed({});
    }
};

static void append_autocomplete_bookmarks(Vector<AutocompleteBookmark>& bookmarks, ReadonlySpan<BookmarkItem> items, Optional<String> const& parent_folder)
{
    for (auto const& item : items) {
        if (item.is_bookmark()) {
            auto const& bookmark = item.bookmark();
            bookmarks.append({
                .url = bookmark.url.serialize(URL::ExcludeFragment::Yes),
                .title = bookmark.title,
                .folder = parent_folder,
                .favicon_png = bookmark.favicon_hash.has_value()
                    ? Application::default_session().favicon_store->favicon_png(*bookmark.favicon_hash)
                    : OptionalNone {},
            });
            continue;
        }

        auto folder = parent_folder;
        if (item.folder().title.has_value() && !item.folder().title->is_empty()) {
            folder = parent_folder.has_value()
                ? MUST(String::formatted("{} / {}", *parent_folder, *item.folder().title))
                : *item.folder().title;
        }
        append_autocomplete_bookmarks(bookmarks, item.folder().children, folder);
    }
}

static Vector<AutocompleteBookmark> autocomplete_bookmark_snapshot(BookmarkStore const& bookmark_store)
{
    Vector<AutocompleteBookmark> bookmarks;
    append_autocomplete_bookmarks(bookmarks, bookmark_store.root_items(), {});
    return bookmarks;
}

Application::Application(Optional<ByteString> ladybird_binary_path)
    : m_site_compatibility_data(JsonArray {})
{
    VERIFY(!s_the);
    s_the = this;
    m_ui_process_cross_process_id_allocator = allocate_cross_process_id_allocator();

    platform_init(move(ladybird_binary_path));
}

Application::~Application()
{
    // The coordinator owns exact stopped-child cleanup and must run while ProcessManager and the event loop are alive.
    if (m_hibernation_coordinator)
        m_hibernation_coordinator->shutdown();

    // Compiler jobs can hold callbacks into session-owned Managers. Stop the one-shot dispatcher while its process
    // manager and event loop are still live, before teardown destroys process clients or sessions.
    Customization::UserCSSCompilerDispatcher::the().shutdown();

#if !defined(AK_OS_WINDOWS)
    // No event loop runs the handlers during teardown, so a signal from here on takes its default action again.
    for (auto handler : m_session_signal_handlers)
        Core::EventLoop::unregister_signal(handler);
#endif

#if defined(AK_OS_MACOS)
    // Stop bootstrap callbacks before destroying the state they use.
    m_mach_port_server.clear();
#endif

    m_autocomplete_service.clear();

    if (m_compositor_client)
        m_compositor_client->on_death = nullptr;
    if (m_compositor_presentation_client)
        m_compositor_presentation_client->on_death = nullptr;

    if (m_cpu_profiler_process.has_value()) {
#if !defined(AK_OS_WINDOWS)
        for (auto handler : m_cpu_profiler_signal_handlers)
            Core::EventLoop::unregister_signal(handler);
        auto wait_result = Core::System::waitpid(m_cpu_profiler_process->pid(), WNOHANG);
        while (wait_result.is_error() && wait_result.error().code() == EINTR)
            wait_result = Core::System::waitpid(m_cpu_profiler_process->pid(), WNOHANG);
        if (!wait_result.is_error() && wait_result.value().pid == 0) {
            if (auto result = Core::System::kill(m_cpu_profiler_process->pid(), SIGINT); result.is_error())
                warnln("Unable to stop CPU profiler: {}", result.error());
            if (auto result = m_cpu_profiler_process->wait_for_termination(); result.is_error())
                warnln("Unable to wait for CPU profiler: {}", result.error());
        } else if (wait_result.is_error() && wait_result.error().code() != ECHILD) {
            warnln("Unable to query CPU profiler: {}", wait_result.error());
        }
#endif
        m_cpu_profiler_process.clear();
        m_cpu_profiler_control_socket.clear();
    }

    m_spare_web_content_process = nullptr;

    // Connection die() handlers use the process manager, so destroy the processes while it is still reachable.
    if (m_process_manager)
        m_process_manager->remove_all_processes();
    m_process_manager = nullptr;
    m_hibernation_coordinator = nullptr;
    m_expected_hibernation_source_deaths.clear();
    m_browser_process = nullptr;

    // Only a normal exit gets this far, and only after every teardown step above, so a crash never records a clean one.
    if (m_default_session && m_default_session->session_store) {
        m_default_session->session_store->flush_dirty_state();
        m_default_session->session_store->mark_clean_exit();
        // Destroy the persistent SessionStore and close its database before
        // releasing the cross-process session lock. A new GUI may have removed
        // the profile PID/socket already and be waiting on this lock.
        m_default_session->session_store = nullptr;
    }
    m_session_store_lock = nullptr;

    s_the = nullptr;
}

SessionLaunchPolicy Application::launch_restore_policy() const
{
    return SessionLaunchPolicy::None;
}

bool Application::claim_cpu_profiler(ProcessType process_type)
{
    if (m_cpu_profiler_claimed || m_browser_options.profile_tool != ProfileTool::CPU || m_browser_options.profile_helper_process != process_type)
        return false;
    m_cpu_profiler_claimed = true;
    return true;
}

void Application::set_cpu_profiler_process(Core::Process process, OwnPtr<Core::File> control_socket)
{
    VERIFY(!m_cpu_profiler_process.has_value());
    m_cpu_profiler_process = move(process);
    m_cpu_profiler_control_socket = move(control_socket);
#if !defined(AK_OS_WINDOWS)
    m_cpu_profiler_signal_handlers.append(Core::EventLoop::register_signal(SIGINT, [this](int) { m_event_loop->quit(0); }));
    m_cpu_profiler_signal_handlers.append(Core::EventLoop::register_signal(SIGTERM, [this](int) { m_event_loop->quit(0); }));
#endif
}

ErrorOr<NonnullRefPtr<Requests::RequestClient>> Application::request_server_client(IsPrivate is_private)
{
    auto instance = TRY(request_server_manager().browser_instance(session_for_new_view(is_private)));
    return instance->ui_client();
}

Requests::RequestControlClient& Application::request_server_control_client()
{
    auto instance = request_server_manager().browser_instance(default_session());
    if (instance.is_error()) {
        warnln("\033[31;1mUnable to launch RequestServer: {}\033[0m", instance.error());
        VERIFY_NOT_REACHED();
    }
    return instance.value()->control_client();
}

ErrorOr<void> Application::initialize(Main::Arguments const& arguments)
{
    TRY(handle_attached_debugger());
    if (auto result = reload_site_compatibility_data(); result.is_error())
        warnln("\033[31;1mUnable to load site compatibility data:\033[0m {}", result.error());
    m_arguments = arguments;

    Vector<ByteString> raw_urls;
    Vector<ByteString> certificates;
    Optional<HeadlessMode> headless_mode;
    Optional<int> window_width;
    Optional<int> window_height;
    Optional<u32> screenshot_delay;
    Optional<StringView> screenshot_path;
    bool new_window = false;
    bool force_new_process = false;
    StringView stats_log_directory;
    Optional<StringView> profile_name;
    Optional<StringView> profile_path;
    bool temporary_profile = false;
    bool allow_popups = false;
    bool disable_scripting = false;
    bool disable_sql_database = false;
    Optional<u16> devtools_port;
    Vector<StringView> debug_processes;
    Optional<StringView> profile_process;
    Optional<StringView> profile_tool;
    Optional<StringView> profile_output;
    Optional<StringView> webdriver_browser_endpoint;
    Optional<StringView> user_agent_preset;
    Optional<StringView> dns_server_address;
    Optional<StringView> default_time_zone;
    Optional<StringView> proxy_autoconfig_url;
    Optional<u16> dns_server_port;
    bool use_dns_over_tls = false;
    bool enable_test_mode = false;
    bool validate_dnssec_locally = false;
    bool log_all_js_exceptions = false;
    auto site_isolation_mode = default_site_isolation_mode();
    Optional<size_t> maximum_site_request_servers;
    bool disable_http_memory_cache = false;
    bool disable_http_disk_cache = false;
    bool disable_content_blocker = false;
    bool disable_sandbox = false;
    bool force_video_decoder_server = false;
    Vector<ByteString> content_blocker_list_paths;
    Optional<StringView> resource_substitution_map_path;
    bool enable_autoplay = false;
    bool expose_experimental_interfaces = false;
    bool expose_internals_object = false;
    bool force_cpu_painting = false;
    bool force_fontconfig = false;
    bool collect_garbage_on_every_allocation = false;
    bool disable_scrollbar_painting = false;
    bool file_scheme_urls_have_tuple_origins = false;

    Core::ArgsParser args_parser;
    args_parser.set_general_help("The Gribble web browser :^)");
    args_parser.add_positional_argument(raw_urls, "URLs to open", "url", Core::ArgsParser::Required::No);

    args_parser.add_option(Core::ArgsParser::Option {
        .argument_mode = Core::ArgsParser::OptionArgumentMode::Optional,
        .help_string = "Run Gribble without a browser window. Mode may be 'screenshot' (default), 'layout-tree', 'text', or 'manual'.",
        .long_name = "headless",
        .value_name = "mode",
        .accept_value = [&](StringView value) {
            if (headless_mode.has_value())
                return false;

            if (value.is_empty() || value.equals_ignoring_ascii_case("screenshot"sv))
                headless_mode = HeadlessMode::Screenshot;
            else if (value.equals_ignoring_ascii_case("layout-tree"sv))
                headless_mode = HeadlessMode::LayoutTree;
            else if (value.equals_ignoring_ascii_case("text"sv))
                headless_mode = HeadlessMode::Text;
            else if (value.equals_ignoring_ascii_case("manual"sv))
                headless_mode = HeadlessMode::Manual;

            return headless_mode.has_value();
        },
    });

    args_parser.add_option(screenshot_delay, "Set the number of seconds to wait before taking a screenshot (only supported for headless screenshot mode)", "screenshot-delay", 0, "seconds");
    args_parser.add_option(screenshot_path, "Save screenshots to the given location (only supported for headless screenshot mode)", "screenshot-path", 0, "path");
    args_parser.add_option(window_width, "Set viewport width in pixels (default: 800) (currently only supported for headless mode)", "window-width", 0, "pixels");
    args_parser.add_option(window_height, "Set viewport height in pixels (default: 600) (currently only supported for headless mode)", "window-height", 0, "pixels");
    args_parser.add_option(certificates, "Path to a certificate file", "certificate", 'C', "certificate");
    args_parser.add_option(Core::ArgsParser::Option {
        .argument_mode = Core::ArgsParser::OptionArgumentMode::Required,
        .help_string = "URL of a PAC file (not supported yet, requests fail)",
        .long_name = "proxy-autoconfig-url",
        .value_name = "url",
        .accept_value = [&](StringView value) {
            if (!URL::Parser::basic_parse(value).has_value())
                return false;
            proxy_autoconfig_url = value;
            return true;
        },
        .hide_mode = Core::ArgsParser::OptionHideMode::CommandLineAndMarkdown,
    });
    args_parser.add_option(new_window, "Force opening in a new window", "new-window", 'n');
#if !defined(AK_OS_ANDROID)
    args_parser.add_option(force_new_process, "Force creation of a new browser process", "force-new-process");
    args_parser.add_option(stats_log_directory, "Directory for process statistics (JSON lines)", "stats-log-dir", 0, "path");
    args_parser.add_option(profile_name, "Select or create a named profile", "profile", 0, "name");
    args_parser.add_option(profile_path, "Use a self-contained profile at an absolute path", "profile-path", 0, "path");
    args_parser.add_option(temporary_profile, "Use a temporary profile that is removed on clean shutdown", "temporary-profile");
#endif
    args_parser.add_option(allow_popups, "Disable popup blocking by default", "allow-popups");
    args_parser.add_option(disable_scripting, "Disable scripting by default", "disable-scripting");
    args_parser.add_option(disable_sql_database, "Disable SQL database", "disable-sql-database");
    args_parser.add_option(file_scheme_urls_have_tuple_origins, "Treat file:// URLs as having tuple origins", "tuple-file-origins");
    args_parser.add_option(Core::ArgsParser::Option {
        .argument_mode = Core::ArgsParser::OptionArgumentMode::Required,
        .help_string = "Wait for a debugger to attach to the given process name (WebContent, RequestServer, etc.)",
        .long_name = "debug-process",
        .value_name = "process-name",
        .accept_value = [&](StringView value) {
            if (value.is_empty())
                return false;

            debug_processes.append(value);
            return true;
        } });
    args_parser.add_option(profile_process, "Profile the given process name (WebContent, RequestServer, etc.)", "profile-process", 0, "process-name");
    args_parser.add_option(profile_tool, "Select the profiler to use: 'callgrind' (default) or 'cpu'", "profile-tool", 0, "tool");
    args_parser.add_option(profile_output, "Write CPU profiler output to the given path", "profile-output", 0, "path");
#if defined(AK_OS_MACOS)
    args_parser.add_option(webdriver_browser_endpoint, "Mach server name for the browser's WebDriver IPC", "webdriver-browser-mach-server-name", 0, "name", Core::ArgsParser::OptionHideMode::CommandLineAndMarkdown);
#else
    args_parser.add_option(webdriver_browser_endpoint, "Path to WebDriver IPC for the browser", "webdriver-browser-path", 0, "path", Core::ArgsParser::OptionHideMode::CommandLineAndMarkdown);
#endif
    args_parser.add_option(enable_test_mode, "Enable test mode", "test-mode");
    args_parser.add_option(log_all_js_exceptions, "Log all JavaScript exceptions", "log-all-js-exceptions");
    args_parser.add_option(Core::ArgsParser::Option {
        .argument_mode = Core::ArgsParser::OptionArgumentMode::Required,
        .help_string = "Set site isolation mode. Mode may be 'disable', 'top-level', or 'iframe'.",
        .long_name = "site-isolation",
        .value_name = "mode",
        .accept_value = [&](StringView value) {
            auto parsed_mode = site_isolation_mode_from_string(value);
            if (!parsed_mode.has_value())
                return false;

            site_isolation_mode = *parsed_mode;
            return true;
        },
    });
    args_parser.add_option(disable_http_memory_cache, "Disable HTTP memory cache", "disable-http-memory-cache");
    args_parser.add_option(disable_http_disk_cache, "Disable HTTP disk cache", "disable-http-disk-cache");
    args_parser.add_option(maximum_site_request_servers, "How many RequestServers a session may have for the sites it visits, 0 to share one", "max-site-request-servers", 0, "count");
    args_parser.add_option(disable_content_blocker, "Disable content blocker", "disable-content-blocker");
    args_parser.add_option(disable_sandbox, "Disable helper process sandboxing", "disable-sandbox");
    args_parser.add_option(force_video_decoder_server, "Also decode video that has no hardware decoder in the VideoDecoderServer", "force-video-decoder-server");
    args_parser.add_option(Core::ArgsParser::Option {
        .argument_mode = Core::ArgsParser::OptionArgumentMode::Required,
        .help_string = "Path to a content blocker list. May be specified multiple times.",
        .long_name = "content-blocker-list",
        .value_name = "path",
        .accept_value = [&](ByteString value) {
            if (value.is_empty())
                return false;

            content_blocker_list_paths.append(move(value));
            return true;
        },
    });
    args_parser.add_option(enable_autoplay, "Enable multimedia autoplay", "enable-autoplay");
    args_parser.add_option(expose_experimental_interfaces, "Expose experimental IDL interfaces", "expose-experimental-interfaces");
    args_parser.add_option(expose_internals_object, "Expose internals object", "expose-internals-object");
    args_parser.add_option(force_cpu_painting, "Force CPU painting", "force-cpu-painting");
    args_parser.add_option(force_fontconfig, "Force using fontconfig for font loading", "force-fontconfig");
    args_parser.add_option(collect_garbage_on_every_allocation, "Collect garbage after every JS heap allocation", "collect-garbage-on-every-allocation", 'g');
    args_parser.add_option(disable_scrollbar_painting, "Don't paint horizontal or vertical scrollbars on the main viewport", "disable-scrollbar-painting");
    args_parser.add_option(dns_server_address, "Set the DNS server address", "dns-server", 0, "host|address");
    args_parser.add_option(dns_server_port, "Set the DNS server port", "dns-port", 0, "port (default: 53 or 853 if --dot)");
    args_parser.add_option(use_dns_over_tls, "Use DNS over TLS", "dot");
    args_parser.add_option(validate_dnssec_locally, "Validate DNSSEC locally", "dnssec");
    args_parser.add_option(default_time_zone, "Default time zone", "default-time-zone", 0, "time-zone-id");
    args_parser.add_option(resource_substitution_map_path, "Path to JSON file mapping URLs to local files", "resource-map", 0, "path");
    args_parser.add_option(Core::ArgsParser::Option {
        .argument_mode = Core::ArgsParser::OptionArgumentMode::Optional,
        .help_string = "Enable the Firefox DevTools server, with an optional port",
        .long_name = "devtools",
        .value_name = "port",
        .accept_value = [&](StringView value) {
            if (value.is_empty())
                devtools_port = WebView::default_devtools_port;
            else
                devtools_port = value.to_number<u16>();

            return devtools_port.has_value();
        },
    });

    args_parser.add_option(Core::ArgsParser::Option {
        .argument_mode = Core::ArgsParser::OptionArgumentMode::Required,
        .help_string = "Name of the User-Agent preset to use in place of the default User-Agent",
        .long_name = "user-agent-preset",
        .value_name = "name",
        .accept_value = [&](StringView value) {
            user_agent_preset = normalize_user_agent_name(value);
            return user_agent_preset.has_value();
        },
    });

    create_platform_arguments(args_parser);
    args_parser.parse(m_arguments);

    m_stats_log = TRY(Core::StatsLog::create(stats_log_directory, "Ladybird"sv));

    if (!dns_server_port.has_value())
        dns_server_port = use_dns_over_tls ? 853 : 53;

    Vector<ProcessType> debug_process_types;
    Optional<ProcessType> profile_process_type;
    auto selected_profile_tool = ProfileTool::Callgrind;

    for (auto& process_name : debug_processes) {
        auto type = process_type_from_name(process_name);
        debug_process_types.append(type);
    }
    if (profile_process.has_value())
        profile_process_type = process_type_from_name(*profile_process);
    if (profile_tool.has_value()) {
        if (*profile_tool == "callgrind"sv)
            selected_profile_tool = ProfileTool::Callgrind;
        else if (*profile_tool == "cpu"sv)
            selected_profile_tool = ProfileTool::CPU;
        else
            return Error::from_string_literal("--profile-tool must be 'callgrind' or 'cpu'");
    }
    if (profile_tool.has_value() && !profile_process.has_value())
        return Error::from_string_literal("--profile-tool requires --profile-process");
    if (profile_output.has_value() && selected_profile_tool != ProfileTool::CPU)
        return Error::from_string_literal("--profile-output requires --profile-tool cpu");

    m_explicit_content_blocker_list_paths = move(content_blocker_list_paths);

    // Disable site isolation when debugging WebContent. Otherwise, the process swap may interfere with the gdb session.
    if (debug_process_types.contains_slow(ProcessType::WebContent))
        site_isolation_mode = SiteIsolationMode::Disabled;

    m_browser_options = {
        .urls = {},
        .raw_urls = move(raw_urls),
        .headless_mode = headless_mode,
        .new_window = new_window ? NewWindow::Yes : NewWindow::No,
        .allow_popups = allow_popups ? AllowPopups::Yes : AllowPopups::No,
        .disable_scripting = disable_scripting ? DisableScripting::Yes : DisableScripting::No,
        .disable_sql_database = disable_sql_database ? DisableSQLDatabase::Yes : DisableSQLDatabase::No,
        .debug_helper_processes = move(debug_process_types),
        .profile_helper_process = move(profile_process_type),
        .profile_tool = selected_profile_tool,
        .profile_output = profile_output.has_value() ? Optional<ByteString> { *profile_output } : OptionalNone {},
        .dns_settings = (dns_server_address.has_value()
                ? Optional<DNSSettings> { use_dns_over_tls
                          ? DNSSettings(DNSOverTLS(dns_server_address.release_value(), *dns_server_port, validate_dnssec_locally))
                          : DNSSettings(DNSOverUDP(dns_server_address.release_value(), *dns_server_port, validate_dnssec_locally)) }
                : OptionalNone()),
        .devtools_port = devtools_port,
        .enable_content_blocker = disable_content_blocker ? EnableContentBlocker::No : EnableContentBlocker::Yes,
        .disable_sandbox = disable_sandbox ? DisableSandbox::Yes : DisableSandbox::No,
        .force_video_decoder_server = force_video_decoder_server ? ForceVideoDecoderServer::Yes : ForceVideoDecoderServer::No,
    };

    if (screenshot_delay.has_value())
        m_browser_options.screenshot_delay = *screenshot_delay;
    if (screenshot_path.has_value())
        m_browser_options.screenshot_path = *screenshot_path;
    if (window_width.has_value())
        m_browser_options.window_width = *window_width;
    if (window_height.has_value())
        m_browser_options.window_height = *window_height;

    if (webdriver_browser_endpoint.has_value())
        m_browser_options.webdriver_browser_endpoint = *webdriver_browser_endpoint;

    auto http_disk_cache_mode = HTTPDiskCacheMode::Enabled;
    if (disable_http_disk_cache)
        http_disk_cache_mode = HTTPDiskCacheMode::Disabled;

    m_request_server_options = {
        .certificates = move(certificates),
        .cache_path = {},
        .http_disk_cache_mode = http_disk_cache_mode,
        .resource_substitution_map_path = resource_substitution_map_path.has_value() ? Optional<ByteString> { *resource_substitution_map_path } : OptionalNone {},
        .proxy_configuration = HTTP::ProxyConfiguration::from_environment(),
        .maximum_site_request_servers = maximum_site_request_servers.value_or(RequestServerOptions {}.maximum_site_request_servers),
    };

    m_web_content_options = {
        .user_agent_preset = move(user_agent_preset),
        .is_test_mode = enable_test_mode ? IsTestMode::Yes : IsTestMode::No,
        .log_all_js_exceptions = log_all_js_exceptions ? LogAllJSExceptions::Yes : LogAllJSExceptions::No,
        .site_isolation_mode = site_isolation_mode,
        .enable_http_memory_cache = disable_http_memory_cache ? EnableMemoryHTTPCache::No : EnableMemoryHTTPCache::Yes,
        .expose_experimental_interfaces = expose_experimental_interfaces ? ExposeExperimentalInterfaces::Yes : ExposeExperimentalInterfaces::No,
        .expose_internals_object = expose_internals_object ? ExposeInternalsObject::Yes : ExposeInternalsObject::No,
        .force_cpu_painting = force_cpu_painting ? ForceCPUPainting::Yes : ForceCPUPainting::No,
        .force_fontconfig = force_fontconfig ? ForceFontconfig::Yes : ForceFontconfig::No,
        .enable_autoplay = enable_autoplay ? EnableAutoplay::Yes : EnableAutoplay::No,
        .collect_garbage_on_every_allocation = collect_garbage_on_every_allocation ? CollectGarbageOnEveryAllocation::Yes : CollectGarbageOnEveryAllocation::No,
        .paint_viewport_scrollbars = disable_scrollbar_painting ? PaintViewportScrollbars::No : PaintViewportScrollbars::Yes,
        .file_scheme_urls_have_tuple_origins = file_scheme_urls_have_tuple_origins ? FileSchemeUrlsHaveTupleOrigins::Yes : FileSchemeUrlsHaveTupleOrigins::No,
        .default_time_zone = default_time_zone,
        .proxy_autoconfig_url = proxy_autoconfig_url.map([](auto value) { return value.to_byte_string(); }),
    };

    create_platform_options(m_browser_options, m_request_server_options, m_web_content_options);
    TRY(create_profile(profile_name, profile_path, force_new_process, temporary_profile));

    // Browsers launched by WebDriver are driven directly and must never join an existing browser process. A browser
    // that logs process statistics must not join one either, since that browser would not sample them.
    bool coordinate_browser_process = !headless_mode.has_value() && !webdriver_browser_endpoint.has_value() && !m_stats_log && should_coordinate_browser_process();

    // Synchronous IPC used to forward URLs to an existing browser process requires an event loop.
    if (coordinate_browser_process)
        m_event_loop = &create_platform_event_loop();

    auto profile_identity = Profile::routing_identifier(profile().paths().identity);
    create_mach_port_server(profile_identity);

    m_browser_process = make<BrowserProcess>();
    if (coordinate_browser_process) {
        auto disposition = TRY(m_browser_process->connect(m_browser_options.raw_urls, m_browser_options.new_window, profile().paths().runtime, profile_identity));
        if (disposition == BrowserProcess::ProcessDisposition::ExitProcess) {
            m_should_exit_after_profile_coordination = true;
            return {};
        }
    }

    // Test results must not depend on the languages of the machine running the tests.
    auto platform_languages = m_web_content_options.is_test_mode == IsTestMode::Yes ? Vector<String> {} : platform_preferred_languages();

    m_settings = make<Settings>(Settings::create(LexicalPath::join(profile().paths().config, "Settings.json"sv).string(), move(platform_languages)));
    m_bookmark_store = make<BookmarkStore>(BookmarkStore::create(LexicalPath::join(profile().paths().config, "Bookmarks.json"sv).string()));

    if (m_web_content_options.is_test_mode == IsTestMode::Yes) {
        TRY(m_settings->complete_first_run());
        m_settings->set_background_networking_enabled(false);
        m_settings->set_content_blocker_enabled(true);
    }

    m_browser_options.urls = sanitize_urls(m_browser_options.raw_urls);
    m_request_server_options.cache_path = profile().paths().cache;
    m_web_content_options.cache_path = profile().paths().cache;

    m_content_blocker_lists_directory = LexicalPath::join(profile().paths().data, "ContentBlocking/Lists"sv).string();
    rebuild_content_blocker_list_paths();

    if (!m_settings->first_run_complete() && !m_browser_options.headless_mode.has_value()
        && !m_browser_options.webdriver_browser_endpoint.has_value()) {
        if (m_browser_options.raw_urls.is_empty())
            m_browser_options.urls = { URL::about_welcome() };
        else if (!m_browser_options.urls.contains_slow(URL::about_welcome()))
            m_browser_options.urls.prepend(URL::about_welcome());
    }

    m_font_service = FontService::create(m_browser_options.additional_font_directories);

    // Test mode implies experimental interfaces and internals object are exposed and the Skia CPU backend is used.
    if (m_web_content_options.is_test_mode == IsTestMode::Yes) {
        m_web_content_options.expose_experimental_interfaces = ExposeExperimentalInterfaces::Yes;
        m_web_content_options.expose_internals_object = ExposeInternalsObject::Yes;
        m_web_content_options.force_cpu_painting = ForceCPUPainting::Yes;
    }

    if (m_web_content_options.file_scheme_urls_have_tuple_origins == FileSchemeUrlsHaveTupleOrigins::Yes)
        URL::set_file_scheme_urls_have_tuple_origins();

    set_site_isolation_mode(m_web_content_options.site_isolation_mode);

    // Retain the packaged redirect resource pack after platform_init has installed the resource root.
    // A missing or oversized pack is non-fatal: the empty v1 pack keeps ordinary rule matching available.
    static constexpr auto empty_resource_pack = R"({"version":1,"resources":[]})"sv;
    auto resource = Core::Resource::load_from_uri("resource://ladybird/content-blocking/redirect-resources.json"sv);
    ReadonlyBytes resource_bytes = empty_resource_pack.bytes();
    if (resource.is_error()) {
        warnln("Unable to load packaged content blocker redirect resources; using an empty pack: {}", resource.error());
    } else if (!resource.value()->is_file()) {
        warnln("Packaged content blocker redirect resource is not a file; using an empty pack");
    } else if (resource.value()->data().size() > 16 * MiB) {
        warnln("Packaged content blocker redirect resources exceed 16 MiB; using an empty pack");
    } else {
        resource_bytes = resource.value()->data();
    }
    // Packaged scriptlet implementations join the same pack; a missing or malformed scriptlet pack keeps redirects.
    Optional<ByteBuffer> merged_resource_pack;
    if (auto scriptlets = Core::Resource::load_from_uri("resource://ladybird/content-blocking/scriptlet-resources.json"sv); !scriptlets.is_error() && scriptlets.value()->is_file()) {
        if (auto merged = ContentBlocking::merge_resource_packs(resource_bytes, scriptlets.value()->data()); !merged.is_error())
            merged_resource_pack = merged.release_value();
        else
            warnln("Unable to merge packaged content blocker scriptlet resources: {}", merged.error());
    }
    if (merged_resource_pack.has_value())
        resource_bytes = merged_resource_pack->bytes();
    auto resource_pack_buffer = TRY(Core::AnonymousBuffer::create_with_size(resource_bytes.size()));
    resource_bytes.copy_to(Bytes { resource_pack_buffer.data<u8>(), resource_pack_buffer.size() });
    m_content_blocker_resource_pack_buffer = move(resource_pack_buffer);

    if (auto result = load_content_blocker_lists(); result.is_error()) {
        warnln("\033[31;1mUnable to load all content blocker lists:\033[0m {}", result.error());
        warnln("    Configured lists: {}", m_browser_options.content_blocker_list_paths);
    }
    if (!m_content_blocker_list_buffer.has_value())
        m_content_blocker_list_buffer = TRY(Core::AnonymousBuffer::create_with_size(0));
    m_dynamic_content_blocking_rules_buffer = TRY(create_dynamic_content_blocking_rules_buffer(m_settings->dynamic_content_blocking_rules()));

    if (!m_event_loop)
        m_event_loop = &create_platform_event_loop();

    // NB: The host's thread makes an event loop, which would install the default event loop manager if the platform
    //     one were not installed yet.
    m_font_service_host = FontServiceHost::create(*m_font_service);
    if (m_stats_log)
        m_stats_log->start_sampling();
    TRY(launch_services());

    if (m_browser_options.enable_content_blocker == EnableContentBlocker::Yes) {
        m_content_blocker_list_update_timer = Core::Timer::create_repeating(AK::Duration::from_seconds(24 * 60 * 60), [this] {
            start_content_blocker_list_update(ContentBlockerListUpdateTrigger::Automatic);
        });
        m_content_blocker_list_update_timer->start();
        start_content_blocker_list_update(ContentBlockerListUpdateTrigger::Automatic);
    }

    initialize_actions();

    return {};
}

ErrorOr<void> Application::create_profile([[maybe_unused]] Optional<StringView> profile_name, [[maybe_unused]] Optional<StringView> profile_path, [[maybe_unused]] bool force_new_process, [[maybe_unused]] bool temporary_profile)
{
#if !defined(AK_OS_ANDROID)
    ProfileSelection profile_selection { .temporary = temporary_profile };

    if (force_new_process) {
        if (profile_name.has_value() || profile_path.has_value() || temporary_profile)
            return Error::from_string_literal("--force-new-process cannot be combined with another profile selector");
        warnln("--force-new-process is deprecated; using --temporary-profile");
        profile_selection.temporary = true;
    }

    if (profile_name.has_value())
        profile_selection.name = profile_name->to_byte_string();
    if (profile_path.has_value())
        profile_selection.path = profile_path->to_byte_string();

    if (m_web_content_options.is_test_mode == IsTestMode::Yes) {
        if (profile_name.has_value() || profile_path.has_value())
            return Error::from_string_literal("Test mode cannot be combined with a persistent profile selector");
        profile_selection.temporary = true;
    }
#endif

    ProfileRoots profile_roots {
        .config = Core::StandardPaths::config_directory(),
        .data = Core::StandardPaths::user_data_directory(),
        .cache = Core::StandardPaths::cache_directory(),
        .runtime = TRY(Core::StandardPaths::runtime_directory()),
        .temporary = Core::StandardPaths::tempfile_directory(),
    };
#if defined(AK_OS_WINDOWS)
    // These StandardPaths values already contain "Ladybird" on Windows. Use their parents as the platform roots for profile layouts.
    profile_roots.data = LexicalPath { profile_roots.data }.parent().string();
    profile_roots.cache = LexicalPath { profile_roots.cache }.parent().string();
#endif

#if defined(AK_OS_ANDROID)
    m_profile = TRY(Profile::create_legacy(profile_roots));
#else
    m_profile = TRY(Profile::create(profile_selection, profile_roots));
#endif

    return {};
}

void Application::create_mach_port_server([[maybe_unused]] ByteString const& profile_identity)
{
#if defined(AK_OS_MACOS)
    auto mach_process_name = ByteString::formatted("Ladybird-{}", profile_identity);
    m_mach_port_server = make<IPC::MachBootstrapListener>(mach_server_name_for_process(mach_process_name, Core::System::getpid()));
    set_mach_server_name(m_mach_port_server->server_port_name());

    m_mach_port_server->on_bootstrap_request = [this](IPC::MachBootstrapListener::BootstrapRequest request) {
        auto result = m_transport_bootstrap_server.handle_bootstrap_request(request.pid, move(request.reply_port));
        if (result.is_error()) {
            dbgln("Unable to bootstrap helper process {}: {}", request.pid, result.error());
            return;
        }
        result.release_value().visit(
            [this, pid = request.pid, task_name_port = move(request.task_name_port)](IPC::TransportBootstrapMachServer::ChildTransportHandled) mutable {
                // The child sends its task name port before Process::spawn() returns, so it cannot be added to the process
                // manager yet. Install the port once control returns to the browser event loop.
                VERIFY(m_event_loop);
                m_event_loop->deferred_invoke([this, pid, task_name_port = move(task_name_port)]() mutable {
                    set_process_task_name_port(pid, move(task_name_port));
                });
            },
            [this](IPC::TransportBootstrapMachServer::OnDemandTransport& transport) {
                if (!m_on_browser_process_transport)
                    return;

                VERIFY(m_event_loop);
                m_event_loop->deferred_invoke([this, transport = move(transport.ports)]() mutable {
                    if (!m_on_browser_process_transport)
                        return;
                    m_on_browser_process_transport(make<IPC::Transport>(move(transport.receive_right), move(transport.send_right)));
                });
            });
    };
#endif
}

ByteString Application::content_blocker_list_path(StringView identifier) const
{
    return LexicalPath::join(m_content_blocker_lists_directory, ByteString::formatted("{}.txt", identifier)).string();
}

Optional<UnixDateTime> Application::content_blocker_list_last_updated_at(StringView identifier) const
{
    if (auto file_status = Core::File::stat(content_blocker_list_path(identifier)); !file_status.is_error())
        return UnixDateTime::from_seconds_since_epoch(file_status.value().st_mtime);
    return {};
}

Optional<String> Application::content_blocker_list_update_error(StringView identifier) const
{
    auto it = m_content_blocker_list_update_errors.find(identifier);
    if (it == m_content_blocker_list_update_errors.end())
        return {};
    return it->value;
}

Optional<String> Application::content_blocker_list_compatibility_warning(StringView identifier) const
{
    auto it = m_content_blocker_list_compatibility_warnings.find(identifier);
    if (it == m_content_blocker_list_compatibility_warnings.end())
        return {};
    return it->value;
}

void Application::update_content_blocker_list_compatibility_warning(StringView identifier, ReadonlyBytes contents)
{
    auto diagnostics = analyze_content_blocking_list_options(contents);
    if (!diagnostics.input_within_limit) {
        m_content_blocker_list_compatibility_warnings.set(MUST(String::from_utf8(identifier)),
            "Compatibility scan unavailable: list exceeds 64 MiB; no filter-line validation was performed"_string);
        return;
    }

    if (diagnostics.analysis_complete && diagnostics.unsupported_pattern_lines == 0 && diagnostics.remove_node_text_scriptlet_lines == 0) {
        m_content_blocker_list_compatibility_warnings.remove(identifier);
        return;
    }

    StringBuilder message;
    if (diagnostics.unsupported_pattern_lines != 0 && diagnostics.analysis_complete)
        message.appendff("Recognized unsupported-pattern sightings: {} line(s)"sv, diagnostics.unsupported_pattern_lines);
    else if (diagnostics.unsupported_pattern_lines != 0)
        message.appendff("Compatibility scan stopped at its work limit; at least {} line(s) contain recognized unsupported-pattern tokens"sv, diagnostics.unsupported_pattern_lines);
    else if (!diagnostics.analysis_complete)
        message.append("Compatibility scan stopped at its work limit; no unsupported-pattern sightings were counted before the stop."sv);

    bool has_family = false;
    auto append_family = [&](StringView label, u32 count) {
        if (count == 0)
            return;
        message.append(has_family ? ", "sv : " ("sv);
        message.appendff("{}: {}"sv, label, count);
        has_family = true;
    };
    append_family("HTML-filter syntax ##^"sv, diagnostics.unsupported_html_filter_lines);
    append_family("XPath operator :xpath("sv, diagnostics.unsupported_xpath_lines);
    append_family("slash-style procedural arguments"sv, diagnostics.unsupported_slash_procedural_lines);
    append_family("trusted scriptlet names"sv, diagnostics.unsupported_trusted_scriptlet_lines);
    append_family("replace= option tokens (response rewriting unavailable)"sv, diagnostics.replace_modifier_sighting_lines);
    if (has_family)
        message.append(')');
    if (diagnostics.unsupported_pattern_lines != 0)
        message.append(". Token sightings only; this scan does not parse or validate filter lines."sv);
    if (diagnostics.remove_node_text_scriptlet_lines != 0) {
        if (!message.is_empty())
            message.append(' ');
        message.appendff("Recognized remove-node-text token sightings: {} line(s). Only literal includes on inline script elements are applied; regex, non-script and extra-option forms are unavailable. If a document reaches its scan limit, filtering stops for later scripts and earlier matches may already have been removed."sv, diagnostics.remove_node_text_scriptlet_lines);
        if (!diagnostics.analysis_complete)
            message.append(" The count is a lower bound."sv);
    }
    if (diagnostics.counts_saturated)
        message.append(" A count saturated."sv);
    auto message_string = MUST(message.to_string());
    m_content_blocker_list_compatibility_warnings.set(MUST(String::from_utf8(identifier)), move(message_string));
}

void Application::load_content_blocker_list_compatibility_warnings()
{
    if (m_content_blocker_list_compatibility_warnings_loaded)
        return;
    m_content_blocker_list_compatibility_warnings_loaded = true;

    for (auto const& list : m_settings->content_blocker_lists()) {
        auto path = content_blocker_list_path(list.identifier);
        auto file = Core::File::open(path, Core::File::OpenMode::Read);
        if (file.is_error())
            continue;
        auto file_size = file.value()->size();
        if (file_size.is_error() || file_size.value() > 64 * MiB) {
            m_content_blocker_list_compatibility_warnings.set(list.identifier, "Compatibility analysis unavailable for this list"_string);
            continue;
        }
        auto contents = Core::AnonymousBuffer::create_with_size(file_size.value());
        if (contents.is_error()) {
            m_content_blocker_list_compatibility_warnings.set(list.identifier, "Compatibility analysis unavailable for this list"_string);
            continue;
        }
        auto writable_bytes = Bytes { contents.value().data<u8>(), contents.value().size() };
        auto read_result = file.value()->read_until_filled(writable_bytes);
        if (read_result.is_error()) {
            m_content_blocker_list_compatibility_warnings.set(list.identifier, "Compatibility analysis unavailable for this list"_string);
            continue;
        }
        update_content_blocker_list_compatibility_warning(list.identifier, writable_bytes);
    }
}

void Application::rebuild_content_blocker_list_paths()
{
    m_browser_options.content_blocker_list_paths = m_explicit_content_blocker_list_paths;

    for (auto const& list : m_settings->content_blocker_lists()) {
        auto path = content_blocker_list_path(list.identifier);
        if (list.enabled && FileSystem::is_regular_file(path))
            m_browser_options.content_blocker_list_paths.append(move(path));
    }
}

static void write_content_blocker_u64_be(Bytes bytes, size_t offset, u64 value)
{
    for (size_t byte = 0; byte < sizeof(value); ++byte)
        bytes[offset + byte] = static_cast<u8>(value >> ((sizeof(value) - byte - 1) * 8));
}

static ErrorOr<Array<u8, 32>> content_blocker_source_id(Web::ContentBlocking::SourceKind kind, StringView identity, u64 occurrence)
{
    constexpr auto domain = "Ladybird.ContentBlocking.Source.v1"sv;
    Checked<size_t> framed_size = domain.bytes().size();
    framed_size += 1 + sizeof(u64) + identity.bytes().size() + sizeof(u64);
    if (framed_size.has_overflow())
        return Error::from_string_literal("Content blocker source identity is too large");
    auto frame = TRY(ByteBuffer::create_uninitialized(framed_size.value()));
    auto bytes = frame.bytes();
    size_t offset = 0;
    domain.bytes().copy_to(bytes);
    offset += domain.bytes().size();
    bytes[offset++] = static_cast<u8>(kind);
    write_content_blocker_u64_be(bytes, offset, identity.bytes().size());
    offset += sizeof(u64);
    identity.bytes().copy_to(bytes.slice(offset));
    offset += identity.bytes().size();
    write_content_blocker_u64_be(bytes, offset, occurrence);
    auto digest = Crypto::Hash::SHA256::hash(frame.bytes());
    Array<u8, 32> id;
    digest.bytes().copy_to(Bytes { id.data(), id.size() });
    return id;
}

ErrorOr<Core::AnonymousBuffer> Application::create_content_blocker_source_bundle(Optional<StringView> replacement_identifier, ReadonlyBytes replacement, bool allow_new_list) const
{
    using Web::ContentBlocking::SourceDescriptor;
    using Web::ContentBlocking::SourceKind;
    using Web::ContentBlocking::TrustTier;

    struct PlannedSource {
        enum class Storage : u8 { ExplicitFile, CatalogFile, Replacement, CustomRules } storage;
        StringView key;
        SourceDescriptor descriptor;
    };

    Optional<ByteString> replacement_path;
    bool replacement_is_enabled_catalog = false;
    if (replacement_identifier.has_value()) {
        replacement_path = content_blocker_list_path(*replacement_identifier);
        for (auto const& list : m_settings->content_blocker_lists()) {
            if (list.identifier == *replacement_identifier && list.enabled)
                replacement_is_enabled_catalog = true;
        }
        if (!replacement_is_enabled_catalog && (!allow_new_list || m_settings->content_blocker_list(*replacement_identifier).has_value()))
            return Error::from_string_literal("Content blocker list is no longer enabled");
    }

    size_t source_count = m_explicit_content_blocker_list_paths.size();
    if (source_count > Web::ContentBlocking::maximum_source_count)
        return Error::from_string_literal("Active content blocker source count exceeds 65536");
    for (auto const& list : m_settings->content_blocker_lists()) {
        if (!list.enabled)
            continue;
        auto path = content_blocker_list_path(list.identifier);
        if (FileSystem::is_regular_file(path) || (replacement_identifier.has_value() && list.identifier == *replacement_identifier)) {
            ++source_count;
            if (source_count > Web::ContentBlocking::maximum_source_count)
                return Error::from_string_literal("Active content blocker source count exceeds 65536");
        }
    }
    bool const add_new_catalog = replacement_identifier.has_value() && !replacement_is_enabled_catalog;
    if (add_new_catalog) {
        ++source_count;
        if (source_count > Web::ContentBlocking::maximum_source_count)
            return Error::from_string_literal("Active content blocker source count exceeds 65536");
    }
    bool const has_custom_rules = !m_settings->custom_content_blocker_filters().is_empty();
    if (has_custom_rules) {
        ++source_count;
        if (source_count > Web::ContentBlocking::maximum_source_count)
            return Error::from_string_literal("Active content blocker source count exceeds 65536");
    }
    if (source_count > Web::ContentBlocking::maximum_source_count)
        return Error::from_string_literal("Active content blocker source count exceeds 65536");

    Checked<size_t> total_rule_bytes = 0;
    auto add_rule_size = [&](ByteString const& path, bool is_replacement) -> ErrorOr<void> {
        if (is_replacement) {
            total_rule_bytes += replacement.size();
        } else {
            auto file = TRY(Core::File::open(path, Core::File::OpenMode::Read));
            total_rule_bytes += TRY(file->size());
        }
        if (total_rule_bytes.has_overflow() || total_rule_bytes.value() > Web::ContentBlocking::maximum_source_rule_bytes)
            return Error::from_string_literal("Combined content blocker lists are too large");
        return {};
    };
    for (auto const& path : m_explicit_content_blocker_list_paths) {
        bool const is_replacement = replacement_path.has_value() && path == *replacement_path;
        TRY(add_rule_size(path, is_replacement));
    }
    for (auto const& list : m_settings->content_blocker_lists()) {
        if (!list.enabled)
            continue;
        auto path = content_blocker_list_path(list.identifier);
        bool const is_replacement = replacement_identifier.has_value() && list.identifier == *replacement_identifier;
        if (is_replacement || FileSystem::is_regular_file(path))
            TRY(add_rule_size(path, is_replacement));
    }
    if (add_new_catalog)
        TRY(add_rule_size({}, true));
    if (has_custom_rules) {
        total_rule_bytes += m_settings->custom_content_blocker_filters().bytes().size();
        if (total_rule_bytes.has_overflow() || total_rule_bytes.value() > Web::ContentBlocking::maximum_source_rule_bytes)
            return Error::from_string_literal("Combined content blocker lists are too large");
    }

    Vector<PlannedSource> plans;
    Vector<SourceDescriptor> descriptors;
    TRY(plans.try_ensure_capacity(source_count));
    TRY(descriptors.try_ensure_capacity(source_count));

    auto append_plan = [&](PlannedSource::Storage storage, StringView key, SourceKind source_kind, StringView identity, u64 occurrence, size_t rule_bytes) -> ErrorOr<void> {
        if (plans.size() >= Web::ContentBlocking::maximum_source_count)
            return Error::from_string_literal("Active content blocker source count exceeds 65536");
        SourceDescriptor descriptor;
        descriptor.id = TRY(content_blocker_source_id(source_kind, identity, occurrence));
        descriptor.kind = source_kind;
        descriptor.trust_tier = TrustTier::Ordinary;
        descriptor.rule_bytes = rule_bytes;
        descriptors.append(descriptor);
        plans.append({ storage, key, descriptor });
        return {};
    };

    auto add_file_source = [&](StringView key, ByteString const& path, PlannedSource::Storage storage, SourceKind source_kind, StringView identity, u64 occurrence, bool is_replacement) -> ErrorOr<void> {
        size_t size = replacement.size();
        if (!is_replacement) {
            auto file = TRY(Core::File::open(path, Core::File::OpenMode::Read));
            size = TRY(file->size());
        }
        return append_plan(is_replacement ? PlannedSource::Storage::Replacement : storage, key, source_kind, identity, occurrence, size);
    };

    HashMap<ByteString, u64> explicit_path_occurrences;
    TRY(explicit_path_occurrences.try_ensure_capacity(m_explicit_content_blocker_list_paths.size()));
    for (auto const& path : m_explicit_content_blocker_list_paths) {
        LexicalPath normalized_path { path };
        auto occurrence = explicit_path_occurrences.get(normalized_path.string()).value_or(0);
        TRY(explicit_path_occurrences.try_set(ByteString { normalized_path.string() }, occurrence + 1));
        bool const is_replacement = replacement_path.has_value() && path == *replacement_path;
        TRY(add_file_source(path, path, PlannedSource::Storage::ExplicitFile, SourceKind::ExplicitFile, normalized_path.string(), occurrence, is_replacement));
    }

    for (auto const& list : m_settings->content_blocker_lists()) {
        if (!list.enabled)
            continue;
        auto path = content_blocker_list_path(list.identifier);
        bool const is_replacement = replacement_identifier.has_value() && list.identifier == *replacement_identifier;
        if (!is_replacement && !FileSystem::is_regular_file(path))
            continue;
        TRY(add_file_source(list.identifier, path, PlannedSource::Storage::CatalogFile, SourceKind::CatalogList, list.identifier, 0, is_replacement));
    }

    if (add_new_catalog) {
        auto const identifier = *replacement_identifier;
        TRY(append_plan(PlannedSource::Storage::Replacement, identifier, SourceKind::CatalogList, identifier, 0, replacement.size()));
    }

    auto const& custom_filters = m_settings->custom_content_blocker_filters();
    if (has_custom_rules)
        TRY(append_plan(PlannedSource::Storage::CustomRules, "custom-rules"sv, SourceKind::CustomRules, "custom-rules"sv, 0, custom_filters.bytes().size()));
    VERIFY(plans.size() == source_count);

    auto writer = TRY(Web::ContentBlocking::SourceBundleWriter::create(descriptors));
    for (size_t index = 0; index < plans.size(); ++index) {
        auto destination = writer.writable_rules(index);
        auto const& plan = plans[index];
        switch (plan.storage) {
        case PlannedSource::Storage::ExplicitFile:
        case PlannedSource::Storage::CatalogFile: {
            ByteString path = plan.storage == PlannedSource::Storage::ExplicitFile
                ? ByteString { plan.key }
                : content_blocker_list_path(plan.key);
            auto file = TRY(Core::File::open(path, Core::File::OpenMode::Read));
            auto current_size = TRY(file->size());
            if (current_size != destination.size())
                return Error::from_string_literal("Content blocker list changed while building its source bundle");
            TRY(file->read_until_filled(destination));
            break;
        }
        case PlannedSource::Storage::Replacement:
            if (replacement.size() != destination.size())
                return Error::from_string_literal("Content blocker replacement changed while building its source bundle");
            replacement.copy_to(destination);
            break;
        case PlannedSource::Storage::CustomRules:
            if (custom_filters.bytes().size() != destination.size())
                return Error::from_string_literal("Custom content blocker rules changed while building their source bundle");
            custom_filters.bytes().copy_to(destination);
            break;
        }
        TRY(writer.mark_source_written(index));
    }
    return writer.finish();
}

ErrorOr<bool> Application::load_content_blocker_lists()
{
    load_content_blocker_list_compatibility_warnings();
    auto blocker_list_buffer = TRY(create_content_blocker_source_bundle());
    if (m_content_blocker_list_buffer.has_value() && m_content_blocker_list_buffer->bytes() == blocker_list_buffer.bytes())
        return false;
    m_content_blocker_list_buffer = move(blocker_list_buffer);
    return true;
}

void Application::clear_content_blocker_list_candidate_validation()
{
    if (!m_pending_content_blocker_list_candidate.has_value())
        return;
    if (m_pending_content_blocker_list_candidate->timeout)
        m_pending_content_blocker_list_candidate->timeout->stop();
    m_pending_content_blocker_list_candidate.clear();
}

void Application::begin_content_blocker_list_candidate_validation(u64 generation, ReadonlyBytes payload)
{
    if (!is_current_content_blocker_list_update_attempt(generation) || !m_active_content_blocker_list_update.has_value())
        return;
    if (m_pending_content_blocker_list_candidate.has_value())
        return;
    if (!m_content_blocker_list_buffer.has_value() || !m_content_blocker_resource_pack_buffer.has_value() || !m_dynamic_content_blocking_rules_buffer.has_value()) {
        auto identifier = m_active_content_blocker_list_update->identifier;
        m_content_blocker_list_update_errors.set(identifier, "Current content blocker policy snapshot is unavailable"_string);
        finish_current_content_blocker_list_update(generation);
        return;
    }

    auto candidate_rules = create_content_blocker_source_bundle(m_active_content_blocker_list_update->identifier, payload);
    if (candidate_rules.is_error()) {
        auto identifier = m_active_content_blocker_list_update->identifier;
        m_content_blocker_list_update_errors.set(identifier, MUST(String::formatted("Unable to compose candidate policy: {}", candidate_rules.error())));
        finish_current_content_blocker_list_update(generation);
        return;
    }

    Optional<WebContentClient&> validator;
    WebContentClient::for_each_client([&](WebContentClient& client) {
        if (!client.is_open())
            return IterationDecision::Continue;
        if (!validator.has_value() || client.has_enabled_content_blocking_log())
            validator = client;
        return client.has_enabled_content_blocking_log() ? IterationDecision::Break : IterationDecision::Continue;
    });
    if (!validator.has_value()) {
        auto identifier = m_active_content_blocker_list_update->identifier;
        m_content_blocker_list_update_errors.set(identifier, "No live WebContent validator is available; cached list was retained"_string);
        finish_current_content_blocker_list_update(generation);
        return;
    }

    VERIFY(m_next_content_blocker_validation_request_id < NumericLimits<u64>::max());
    auto request_id = ++m_next_content_blocker_validation_request_id;
    auto payload_copy = ByteBuffer::copy(payload);
    if (payload_copy.is_error()) {
        auto identifier = m_active_content_blocker_list_update->identifier;
        m_content_blocker_list_update_errors.set(identifier, MUST(String::formatted("Unable to retain candidate list: {}", payload_copy.error())));
        finish_current_content_blocker_list_update(generation);
        return;
    }

    PendingContentBlockerListCandidate candidate {
        .request_id = request_id,
        .update_generation = generation,
        .policy_revision = m_content_blocker_policy_revision,
        .active_tag_mask = m_settings->content_blocker_social_embed_tag_mask(),
        .validator_child_id = validator->child_id(),
        .identifier = m_active_content_blocker_list_update->identifier,
        .local_name = {},
        .local_import = false,
        .local_import_completion = {},
        .path = m_active_content_blocker_list_update->path,
        .payload = payload_copy.release_value(),
        .base_rules = *m_content_blocker_list_buffer,
        .candidate_rules = candidate_rules.release_value(),
        .resource_pack = *m_content_blocker_resource_pack_buffer,
        .dynamic_rules = *m_dynamic_content_blocking_rules_buffer,
        .timeout = {},
    };
    candidate.timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(30), [this, request_id, generation] {
        fail_content_blocker_list_candidate_validation(request_id, generation, "WebContent candidate validation timed out"_string, false);
    });
    auto timeout = candidate.timeout;
    m_pending_content_blocker_list_candidate = move(candidate);
    timeout->start();

    validator->async_validate_content_blockers(request_id,
        m_pending_content_blocker_list_candidate->candidate_rules,
        m_pending_content_blocker_list_candidate->resource_pack,
        m_pending_content_blocker_list_candidate->dynamic_rules,
        m_pending_content_blocker_list_candidate->active_tag_mask);
}

void Application::begin_local_content_blocker_list_import_validation(String name, String contents, Function<void(Optional<String>, Optional<String>)> completion)
{
    auto fail = [&](String error) {
        completion({}, move(error));
    };

    if (content_blocker_list_update_in_progress() || m_pending_content_blocker_list_candidate.has_value()) {
        fail("A content blocker list update is already in progress; try importing again after it finishes"_string);
        return;
    }
    if (!m_content_blocker_list_buffer.has_value() || !m_content_blocker_resource_pack_buffer.has_value() || !m_dynamic_content_blocking_rules_buffer.has_value()) {
        fail("Current content blocker policy snapshot is unavailable"_string);
        return;
    }

    String identifier;
    ByteString path;
    do {
        identifier = m_settings->generate_content_blocker_list_identifier();
        path = content_blocker_list_path(identifier);
    } while (FileSystem::exists(path) || any_of(m_explicit_content_blocker_list_paths, [&](auto const& explicit_path) { return explicit_path == path; }));

    auto candidate_rules = create_content_blocker_source_bundle(identifier, contents.bytes(), true);
    if (candidate_rules.is_error()) {
        fail(MUST(String::formatted("Unable to compose candidate policy: {}", candidate_rules.error())));
        return;
    }

    Optional<WebContentClient&> validator;
    WebContentClient::for_each_client([&](WebContentClient& client) {
        if (!client.is_open())
            return IterationDecision::Continue;
        if (!validator.has_value() || client.has_enabled_content_blocking_log())
            validator = client;
        return client.has_enabled_content_blocking_log() ? IterationDecision::Break : IterationDecision::Continue;
    });
    if (!validator.has_value()) {
        fail("No live WebContent validator is available"_string);
        return;
    }

    auto payload_copy = ByteBuffer::copy(contents.bytes());
    if (payload_copy.is_error()) {
        fail(MUST(String::formatted("Unable to retain candidate list: {}", payload_copy.error())));
        return;
    }
    VERIFY(m_next_content_blocker_validation_request_id < NumericLimits<u64>::max());
    auto request_id = ++m_next_content_blocker_validation_request_id;
    PendingContentBlockerListCandidate candidate {
        .request_id = request_id,
        .policy_revision = m_content_blocker_policy_revision,
        .active_tag_mask = m_settings->content_blocker_social_embed_tag_mask(),
        .validator_child_id = validator->child_id(),
        .identifier = identifier,
        .local_name = move(name),
        .local_import = true,
        .local_import_completion = move(completion),
        .path = move(path),
        .payload = payload_copy.release_value(),
        .base_rules = *m_content_blocker_list_buffer,
        .candidate_rules = candidate_rules.release_value(),
        .resource_pack = *m_content_blocker_resource_pack_buffer,
        .dynamic_rules = *m_dynamic_content_blocking_rules_buffer,
        .timeout = {},
    };
    candidate.timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(30), [this, request_id] {
        fail_content_blocker_list_candidate_validation(request_id, 0, "WebContent candidate validation timed out"_string, false);
    });
    auto timeout = candidate.timeout;
    m_pending_content_blocker_list_candidate = move(candidate);
    timeout->start();

    validator->async_validate_content_blockers(request_id,
        m_pending_content_blocker_list_candidate->candidate_rules,
        m_pending_content_blocker_list_candidate->resource_pack,
        m_pending_content_blocker_list_candidate->dynamic_rules,
        m_pending_content_blocker_list_candidate->active_tag_mask);
}

void Application::fail_content_blocker_list_candidate_validation(u64 request_id, u64 generation, String error, bool retry_mirror)
{
    if (!m_pending_content_blocker_list_candidate.has_value()
        || m_pending_content_blocker_list_candidate->request_id != request_id
        || m_pending_content_blocker_list_candidate->update_generation != generation)
        return;
    if (m_pending_content_blocker_list_candidate->local_import) {
        if (generation != 0)
            return;
        auto completion = move(m_pending_content_blocker_list_candidate->local_import_completion);
        clear_content_blocker_list_candidate_validation();
        completion({}, move(error));
        start_next_content_blocker_list_update();
        return;
    }
    if (!is_current_content_blocker_list_update_attempt(generation))
        return;
    auto identifier = m_pending_content_blocker_list_candidate->identifier;
    clear_content_blocker_list_candidate_validation();
    if (retry_mirror) {
        retry_content_blocker_list_update_attempt(generation, move(error));
        return;
    }
    m_content_blocker_list_update_errors.set(identifier, move(error));
    finish_current_content_blocker_list_update(generation);
}

void Application::content_blocker_validator_did_lose(WebContentClient const& client)
{
    if (!m_pending_content_blocker_list_candidate.has_value()
        || m_pending_content_blocker_list_candidate->validator_child_id != client.child_id())
        return;

    // Finish after the disconnect/process-exit stack removes the dead client from
    // the validator registry. Otherwise a remote update retry could select that
    // same client again. The request and child IDs make this harmless if a timeout
    // or a queued acknowledgement wins before the deferred callback runs.
    auto request_id = m_pending_content_blocker_list_candidate->request_id;
    auto generation = m_pending_content_blocker_list_candidate->update_generation;
    bool const local_import = m_pending_content_blocker_list_candidate->local_import;
    Core::deferred_invoke([this, request_id, generation, local_import] {
        if (!m_pending_content_blocker_list_candidate.has_value()
            || m_pending_content_blocker_list_candidate->request_id != request_id
            || m_pending_content_blocker_list_candidate->update_generation != generation
            || m_pending_content_blocker_list_candidate->local_import != local_import)
            return;
        fail_content_blocker_list_candidate_validation(
            request_id,
            generation,
            "WebContent validator exited before validating the candidate policy"_string,
            !local_import);
    });
}

void Application::did_validate_content_blocker_list_candidate(WebContentClient& client, u64 request_id, bool accepted, String error)
{
    if (!m_pending_content_blocker_list_candidate.has_value())
        return;
    auto& candidate = m_pending_content_blocker_list_candidate.value();
    if (candidate.request_id != request_id || candidate.validator_child_id != client.child_id())
        return;
    auto generation = candidate.update_generation;
    bool const is_local_import = candidate.local_import;
    if (!is_local_import && !is_current_content_blocker_list_update_attempt(generation)) {
        clear_content_blocker_list_candidate_validation();
        return;
    }
    if (!accepted) {
        fail_content_blocker_list_candidate_validation(request_id, generation,
            error.is_empty() ? "WebContent rejected candidate content blocker policy"_string : move(error), !is_local_import);
        return;
    }

    auto configured_list = m_settings->content_blocker_list(candidate.identifier);
    bool policy_inputs_unchanged = candidate.policy_revision == m_content_blocker_policy_revision
        && candidate.active_tag_mask == m_settings->content_blocker_social_embed_tag_mask()
        && (is_local_import ? !configured_list.has_value() : (configured_list.has_value() && configured_list->enabled))
        && m_content_blocker_list_buffer.has_value() && m_content_blocker_list_buffer->bytes() == candidate.base_rules.bytes()
        && m_content_blocker_resource_pack_buffer.has_value() && m_content_blocker_resource_pack_buffer->bytes() == candidate.resource_pack.bytes()
        && m_dynamic_content_blocking_rules_buffer.has_value() && m_dynamic_content_blocking_rules_buffer->bytes() == candidate.dynamic_rules.bytes();
    if (!policy_inputs_unchanged) {
        fail_content_blocker_list_candidate_validation(request_id, generation, "Content blocker settings changed during candidate validation; cached list was retained"_string, false);
        return;
    }

    auto saved = save_content_blocker_list(candidate.path, candidate.payload.bytes());
    if (saved.is_error()) {
        fail_content_blocker_list_candidate_validation(request_id, generation, MUST(String::formatted("Unable to save validated content blocker list: {}", saved.error())), false);
        return;
    }

    if (is_local_import) {
        update_content_blocker_list_compatibility_warning(candidate.identifier, candidate.payload.bytes());
        m_committing_content_blocker_list_candidate = true;
        auto inserted = m_settings->add_content_blocker_list_checked(candidate.identifier, candidate.local_name);
        m_committing_content_blocker_list_candidate = false;
        if (inserted.is_error()) {
            m_content_blocker_list_compatibility_warnings.remove(candidate.identifier);
            auto cleanup = FileSystem::remove(candidate.path, FileSystem::RecursionMode::Disallowed);
            auto error = MUST(String::formatted("Unable to persist imported list settings: {}", inserted.error()));
            if (cleanup.is_error())
                error = MUST(String::formatted("{}; unable to remove staged cache file: {}", error, cleanup.error()));
            fail_content_blocker_list_candidate_validation(request_id, generation, move(error), false);
            return;
        }
    }

    auto identifier = candidate.identifier;
    auto local_import_completion = move(candidate.local_import_completion);
    auto local_import_identifier = candidate.identifier;
    if (!is_local_import)
        update_content_blocker_list_compatibility_warning(identifier, candidate.payload.bytes());
    auto rules = candidate.candidate_rules;
    auto resource_pack = candidate.resource_pack;
    auto dynamic_rules = candidate.dynamic_rules;
    auto active_tag_mask = candidate.active_tag_mask;
    clear_content_blocker_list_candidate_validation();
    VERIFY(m_content_blocker_policy_revision < NumericLimits<u64>::max());
    ++m_content_blocker_policy_revision;
    advance_content_blocker_snapshot_revisions_for_all_sessions();
    m_content_blocker_list_buffer = rules;
    m_content_blocker_resource_pack_buffer = resource_pack;
    m_dynamic_content_blocking_rules_buffer = dynamic_rules;
    m_content_blocker_list_update_errors.remove(identifier);
    if (!is_local_import)
        m_content_blocker_list_update_had_success = true;

    // The candidate is now both validated and atomically saved, and the exact
    // accepted buffers/revision are installed above. Send that committed snapshot
    // to live workers now; the later batch-wide settings reload compares against
    // these already-installed buffers and therefore cannot infer that workers
    // still need the rule buffers.
    WorkerProcessManager::the().update_content_blocking_policy(true, m_content_blocker_policy_revision);
    m_last_content_blocker_tag_mask_sent_to_workers = active_tag_mask;

    WebContentClient::for_each_client([&](WebContentClient& current_client) {
        send_content_blocker_snapshot(current_client, true);
        return IterationDecision::Continue;
    });
    if (is_local_import) {
        local_import_completion(move(local_import_identifier), {});
        start_next_content_blocker_list_update();
    } else {
        finish_current_content_blocker_list_update(generation);
    }
}

void Application::start_content_blocker_list_update(ContentBlockerListUpdateTrigger trigger, Optional<StringView> requested_identifier)
{
    if (trigger == ContentBlockerListUpdateTrigger::Automatic && !m_settings->automatic_filter_list_updates_allowed())
        return;
    if (content_blocker_list_update_in_progress() && !requested_identifier.has_value())
        return;

    for (auto const& list : m_settings->content_blocker_lists()) {
        if (!list.enabled || !list.url.has_value() || (requested_identifier.has_value() && list.identifier != *requested_identifier))
            continue;
        if (m_active_content_blocker_list_update.has_value() && m_active_content_blocker_list_update->identifier == list.identifier)
            continue;
        if (any_of(m_pending_content_blocker_list_updates, [&](auto const& update) { return update.identifier == list.identifier; }))
            continue;
        auto updated_at = content_blocker_list_last_updated_at(list.identifier);
        if (trigger == ContentBlockerListUpdateTrigger::Automatic && updated_at.has_value() && UnixDateTime::now() - *updated_at < AK::Duration::from_seconds(24 * 60 * 60))
            continue;

        Vector<URL::URL> candidate_urls;
        auto add_candidate = [&](URL::URL const& url) {
            if ((url.scheme() != "http"sv && url.scheme() != "https"sv) || !url.username().is_empty() || !url.password().is_empty())
                return;
            if (list.url->scheme() == "https"sv && url.scheme() != "https"sv)
                return;
            if (any_of(candidate_urls, [&](auto const& candidate) { return candidate.equals(url, URL::ExcludeFragment::Yes); }))
                return;
            if (candidate_urls.size() < maximum_content_blocker_list_update_attempts)
                candidate_urls.append(url);
        };
        add_candidate(*list.url);
        for (auto const& mirror : list.mirrors)
            add_candidate(mirror);
        if (candidate_urls.is_empty()) {
            m_content_blocker_list_update_errors.set(list.identifier, "No safe HTTP(S) list URL is available"_string);
            continue;
        }
        auto primary_url = *list.url;
        auto initial_url = candidate_urls.first();
        m_pending_content_blocker_list_updates.append({
            .identifier = list.identifier,
            .name = list.name,
            .primary_url = primary_url,
            .candidate_urls = move(candidate_urls),
            .url = move(initial_url),
            .path = content_blocker_list_path(list.identifier),
            .trigger = trigger,
            .redirect_count = 0,
            .generation = 0,
            .last_error = {},
            .finishing = false,
        });
    }

    if (!m_active_content_blocker_list_update.has_value())
        start_next_content_blocker_list_update();
}

void Application::start_next_content_blocker_list_update()
{
    if (m_pending_content_blocker_list_candidate.has_value() && m_pending_content_blocker_list_candidate->local_import)
        return;
    m_pending_content_blocker_list_updates.remove_all_matching([&](auto const& update) {
        auto list = m_settings->content_blocker_list(update.identifier);
        return !list.has_value() || !list->enabled;
    });
    if (m_pending_content_blocker_list_updates.is_empty()) {
        if (exchange(m_content_blocker_list_update_had_success, false))
            apply_content_blocker_settings();
        return;
    }

    m_active_content_blocker_list_update = m_pending_content_blocker_list_updates.take_first();
    start_content_blocker_list_update_attempt();
}

bool Application::is_current_content_blocker_list_update_attempt(u64 generation) const
{
    return m_active_content_blocker_list_update.has_value()
        && !m_active_content_blocker_list_update->finishing
        && m_active_content_blocker_list_update->generation == generation
        && m_content_blocker_list_update_generation == generation;
}

void Application::start_content_blocker_list_update_attempt()
{
    VERIFY(m_active_content_blocker_list_update.has_value());
    VERIFY(m_content_blocker_list_update_generation < NumericLimits<u64>::max());
    auto& update = *m_active_content_blocker_list_update;
    update.generation = ++m_content_blocker_list_update_generation;
    update.finishing = false;
    auto generation = update.generation;
    m_content_blocker_list_update_payload.clear();
    m_content_blocker_list_update_response_ok = false;
    m_content_blocker_list_update_is_html = false;

    auto request_headers = HTTP::HeaderList::create();
    request_headers->set({ "User-Agent"sv, Web::default_user_agent });

    auto client = request_server_client();
    if (client.is_error()) {
        retry_content_blocker_list_update_attempt(generation, MUST(String::formatted("Unable to launch RequestServer: {}", client.error())));
        return;
    }
    m_content_blocker_list_update_request = client.value()->start_request(
        "GET"sv, update.url, *request_headers, {}, HTTP::CacheMode::NoStore,
        HTTP::Cookie::IncludeCredentials::No);
    if (!m_content_blocker_list_update_request) {
        retry_content_blocker_list_update_attempt(generation, MUST(String::formatted("Unable to start update request for {}", update.name)));
        return;
    }

    auto timeout_ms = []() {
        if (auto value = Core::Environment::get("LADYBIRD_CONTENT_BLOCKER_LIST_UPDATE_TIMEOUT_MS"sv); value.has_value()) {
            if (auto parsed = value->to_number<int>(); parsed.has_value() && *parsed > 0)
                return *parsed;
        }

        return 30 * 1000;
    }();

    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(timeout_ms), [this, generation] {
        retry_content_blocker_list_update_attempt(generation, "Content blocker list download timed out"_string);
    });
    m_content_blocker_list_update_request->set_stop_callback([this, timeout, generation] {
        if (!is_current_content_blocker_list_update_attempt(generation)) {
            timeout->stop();
            return;
        }
        timeout->stop();
    });
    timeout->start();

    m_content_blocker_list_update_request->set_unbuffered_request_callbacks(
        [this, generation](NonnullRefPtr<HTTP::HeaderList> headers, Optional<u32> response_code, Optional<String> const& reason_phrase, Optional<Core::ImmutableBytes>, Optional<u64>, Requests::CacheState) {
            if (!is_current_content_blocker_list_update_attempt(generation))
                return;
            if (response_code.has_value() && Web::Fetch::Infrastructure::is_redirect_status(*response_code)) {
                auto update = *m_active_content_blocker_list_update;
                auto location = headers->get("Location"sv);
                auto url = location.has_value() ? URL::Parser::basic_parse(*location, update.url) : Optional<URL::URL> {};
                if (url.has_value() && url->username().is_empty() && url->password().is_empty()
                    && (url->scheme() == "https"sv || (url->scheme() == "http"sv && update.url.scheme() == "http"sv && update.primary_url.scheme() != "https"sv))
                    && update.redirect_count < 20) {
                    update.url = url.release_value();
                    ++update.redirect_count;
                    m_active_content_blocker_list_update = move(update);
                    auto request = m_content_blocker_list_update_request;
                    VERIFY(m_content_blocker_list_update_generation < NumericLimits<u64>::max());
                    m_active_content_blocker_list_update->generation = ++m_content_blocker_list_update_generation;
                    request->stop();
                    m_content_blocker_list_update_request = nullptr;
                    start_content_blocker_list_update_attempt();
                    return;
                }
                retry_content_blocker_list_update_attempt(generation, "Content blocker list redirect was unsafe or exceeded the limit"_string);
                return;
            }
            // This is a full GET, so a partial response must not replace a complete cached list.
            m_content_blocker_list_update_response_ok = response_code == 200u;
            if (!m_content_blocker_list_update_response_ok) {
                retry_content_blocker_list_update_attempt(generation, MUST(String::formatted("HTTP status {} {}", response_code.value_or(0), reason_phrase.value_or(String {}))));
                return;
            }
            if (auto content_type = headers->get("Content-Type"sv); content_type.has_value()) {
                auto essence = content_type->view().trim_whitespace();
                if (auto semicolon = essence.find(';'); semicolon.has_value())
                    essence = essence.substring_view(0, semicolon.value()).trim_whitespace();
                m_content_blocker_list_update_is_html = essence.equals_ignoring_ascii_case("text/html"sv);
            }
        },
        [this, generation](Requests::ResponseData data) {
            did_receive_content_blocker_list_update_data(generation, data.bytes());
        },
        [this, generation](Core::ImmutableBytes data) {
            did_receive_content_blocker_list_update_data(generation, data.bytes());
        },
        [this, timeout, generation](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> network_error) {
            if (!is_current_content_blocker_list_update_attempt(generation))
                return;
            timeout->stop();
            if (network_error.has_value()) {
                retry_content_blocker_list_update_attempt(generation, MUST(String::formatted("Network error: {}", Requests::network_error_to_string(*network_error))));
            } else if (m_content_blocker_list_update_response_ok) {
                auto payload = m_content_blocker_list_update_payload.bytes();
                Optional<String> validation_error;
                if (payload.is_empty()) {
                    validation_error = "Downloaded list is empty"_string;
                } else if (m_content_blocker_list_update_is_html) {
                    validation_error = "Downloaded list has an HTML content type"_string;
                } else {
                    StringView content { reinterpret_cast<char const*>(payload.data()), payload.size() };
                    if (any_of(payload, [](u8 byte) { return byte == 0; }))
                        validation_error = "Downloaded list contains NUL bytes"_string;
                    else if (!Utf8View(content).validate(AllowLonelySurrogates::No))
                        validation_error = "Downloaded list is not valid UTF-8"_string;
                    else {
                        if (content.starts_with("\xef\xbb\xbf"sv))
                            content = content.substring_view(3);
                        content = content.trim_whitespace();
                        if (content.starts_with("<!doctype html"sv, CaseSensitivity::CaseInsensitive) || content.starts_with("<html"sv, CaseSensitivity::CaseInsensitive))
                            validation_error = "Downloaded list looks like an HTML document"_string;
                    }
                }
                if (validation_error.has_value()) {
                    retry_content_blocker_list_update_attempt(generation, validation_error.release_value());
                    return;
                }
                begin_content_blocker_list_candidate_validation(generation, payload);
            } else {
                retry_content_blocker_list_update_attempt(generation, "Download completed without a successful response"_string);
            }
        });
}

void Application::did_receive_content_blocker_list_update_data(u64 generation, ReadonlyBytes data)
{
    if (!is_current_content_blocker_list_update_attempt(generation))
        return;

    VERIFY(m_content_blocker_list_update_payload.size() <= maximum_content_blocker_list_size);
    if (data.size() > maximum_content_blocker_list_size - m_content_blocker_list_update_payload.size()) {
        retry_content_blocker_list_update_attempt(generation, "Downloaded list exceeds 64 MiB"_string);
        return;
    }

    if (auto result = m_content_blocker_list_update_payload.try_append(data); result.is_error()) {
        retry_content_blocker_list_update_attempt(generation, MUST(String::formatted("Unable to buffer downloaded list: {}", result.error())));
    }
}

void Application::retry_content_blocker_list_update_attempt(u64 generation, String reason)
{
    if (!is_current_content_blocker_list_update_attempt(generation))
        return;
    VERIFY(m_active_content_blocker_list_update.has_value());
    auto& update = *m_active_content_blocker_list_update;
    update.last_error = move(reason);
    VERIFY(m_content_blocker_list_update_generation < NumericLimits<u64>::max());
    update.generation = ++m_content_blocker_list_update_generation;
    if (m_content_blocker_list_update_request) {
        auto request = m_content_blocker_list_update_request;
        m_content_blocker_list_update_request = nullptr;
        request->stop();
    }
    auto configured_list = m_settings->content_blocker_list(update.identifier);
    if (!configured_list.has_value() || !configured_list->enabled) {
        finish_current_content_blocker_list_update(update.generation);
        return;
    }
    if (update.candidate_index + 1 < update.candidate_urls.size()) {
        ++update.candidate_index;
        update.url = update.candidate_urls[update.candidate_index];
        update.redirect_count = 0;
        start_content_blocker_list_update_attempt();
        return;
    }
    m_content_blocker_list_update_errors.set(update.identifier, update.last_error);
    finish_current_content_blocker_list_update(update.generation);
}

void Application::cancel_current_content_blocker_list_update()
{
    if (!m_active_content_blocker_list_update.has_value() || m_active_content_blocker_list_update->finishing)
        return;
    auto request = m_content_blocker_list_update_request;
    VERIFY(m_content_blocker_list_update_generation < NumericLimits<u64>::max());
    auto cancellation_generation = ++m_content_blocker_list_update_generation;
    m_active_content_blocker_list_update->generation = cancellation_generation;
    m_active_content_blocker_list_update->finishing = true;
    clear_content_blocker_list_candidate_validation();
    m_content_blocker_list_update_request = nullptr;
    if (request)
        request->stop();
    Core::deferred_invoke([this, cancellation_generation] {
        if (!m_active_content_blocker_list_update.has_value()
            || m_active_content_blocker_list_update->generation != cancellation_generation
            || m_content_blocker_list_update_generation != cancellation_generation
            || !m_active_content_blocker_list_update->finishing)
            return;
        m_content_blocker_list_update_request = nullptr;
        m_active_content_blocker_list_update.clear();
        m_content_blocker_list_update_payload.clear();
        m_content_blocker_list_update_response_ok = false;
        m_content_blocker_list_update_is_html = false;
        start_next_content_blocker_list_update();
    });
}

void Application::finish_current_content_blocker_list_update(u64 generation)
{
    if (!is_current_content_blocker_list_update_attempt(generation))
        return;
    m_active_content_blocker_list_update->finishing = true;
    if (m_pending_content_blocker_list_candidate.has_value() && m_pending_content_blocker_list_candidate->update_generation == generation)
        clear_content_blocker_list_candidate_validation();
    auto request = m_content_blocker_list_update_request;
    Core::deferred_invoke([this, generation, request] {
        if (!m_active_content_blocker_list_update.has_value()
            || m_active_content_blocker_list_update->generation != generation
            || m_content_blocker_list_update_generation != generation
            || !m_active_content_blocker_list_update->finishing
            || m_content_blocker_list_update_request != request)
            return;
        m_content_blocker_list_update_request = nullptr;
        m_active_content_blocker_list_update.clear();
        m_content_blocker_list_update_payload.clear();
        m_content_blocker_list_update_response_ok = false;
        m_content_blocker_list_update_is_html = false;
        start_next_content_blocker_list_update();
    });
}

ErrorOr<void> Application::save_content_blocker_list(ByteString const& path, ReadonlyBytes contents)
{
    TRY(Core::Directory::create(m_content_blocker_lists_directory, Core::Directory::CreateDirectories::Yes));
    auto temporary_path = ByteString::formatted("{}.tmp", path);
    ArmedScopeGuard remove_temporary = [&] {
        (void)FileSystem::remove(temporary_path, FileSystem::RecursionMode::Disallowed);
    };
    {
        auto file = TRY(Core::File::open(temporary_path, Core::File::OpenMode::Write));
        TRY(file->write_until_depleted(contents));
    }
#if defined(AK_OS_WINDOWS)
    return Error::from_string_literal("Atomic content blocker list replacement is unavailable on this platform");
#else
    // Same-directory POSIX rename atomically replaces the cached list and has no
    // copy fallback that could truncate the last-good file.
    TRY(Core::System::rename(temporary_path, path));
    remove_temporary.disarm();
    return {};
#endif
}

void Application::import_local_content_blocker_list(String name, String contents, Function<void(Optional<String>, Optional<String>)> completion)
{
    if (name.is_empty() || name.bytes().size() > maximum_content_blocker_list_name_size) {
        completion({}, MUST(String::formatted("Content blocker list name must be between 1 and {} UTF-8 bytes", maximum_content_blocker_list_name_size)));
        return;
    }
    if (contents.bytes().size() > maximum_content_blocker_list_size) {
        completion({}, "Content blocker list exceeds 64 MiB"_string);
        return;
    }
    begin_local_content_blocker_list_import_validation(move(name), move(contents), move(completion));
}

void Application::remove_content_blocker_list(Badge<SettingsUI>, StringView identifier)
{
    if (!m_settings->remove_content_blocker_list(identifier))
        return;
    m_pending_content_blocker_list_updates.remove_all_matching([&](auto const& update) { return update.identifier == identifier; });
    if (m_active_content_blocker_list_update.has_value() && m_active_content_blocker_list_update->identifier == identifier)
        cancel_current_content_blocker_list_update();
    m_content_blocker_list_update_errors.remove(identifier);
    m_content_blocker_list_compatibility_warnings.remove(identifier);
    (void)FileSystem::remove(content_blocker_list_path(identifier), FileSystem::RecursionMode::Disallowed);
}

void Application::open_url_in_new_tab(URL::URL const& url, Web::HTML::ActivateTab activate_tab) const
{
    if (auto view = open_blank_new_tab(activate_tab); view.has_value())
        view->load(url);
}

void Application::activate_or_open_tab_with_url(URL::URL const& url) const
{
    if (auto view = activate_tab_with_url(url, URL::ExcludeFragment::Yes); view.has_value())
        view->load(url);
    else
        open_url_in_new_tab(url, Web::HTML::ActivateTab::Yes);
}

void Application::open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor navigation, Web::HTML::ActivateTab activate_tab) const
{
    if (auto view = open_blank_new_tab(activate_tab); view.has_value())
        view->load(move(navigation));
}

void Application::open_urls_in_new_tabs(ReadonlySpan<URL::URL> urls) const
{
    for (auto const& url : urls)
        open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
}

void Application::open_bookmark_in_new_tab(String const& bookmark_id, Web::HTML::ActivateTab activate_tab) const
{
    auto bookmark = m_bookmark_store->find_item_by_id(bookmark_id);
    if (!bookmark.has_value() || !bookmark->is_bookmark())
        return;

    if (auto view = active_web_view(); view.has_value())
        view->open_url_in_new_tab(bookmark->bookmark().url, activate_tab);
    else
        open_url_in_new_tab(bookmark->bookmark().url, activate_tab);
}

static void collect_bookmark_urls(BookmarkItem::Folder const& folder, Vector<URL::URL>& urls)
{
    for (auto const& child : folder.children) {
        child.data.visit(
            [&](BookmarkItem::Bookmark const& bookmark) {
                urls.append(bookmark.url);
            },
            [&](BookmarkItem::Folder const& child_folder) {
                collect_bookmark_urls(child_folder, urls);
            });
    }
}

void Application::open_bookmark_folder_in_new_tabs(String const& folder_id) const
{
    auto folder = m_bookmark_store->find_item_by_id(folder_id);
    if (!folder.has_value() || !folder->is_folder())
        return;

    Vector<URL::URL> urls;
    collect_bookmark_urls(folder->folder(), urls);

    Vector<URL::URL> internal_urls;
    auto active_view = active_web_view();
    for (auto const& url : urls) {
        if (active_view.has_value() && !is_url_handled_internally(url))
            active_view->open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
        else
            internal_urls.append(url);
    }

    open_urls_in_new_tabs(internal_urls);
}

void Application::open_bookmark_in_new_window(String const& bookmark_id, IsPrivate is_private)
{
    auto bookmark = m_bookmark_store->find_item_by_id(bookmark_id);
    if (!bookmark.has_value() || !bookmark->is_bookmark())
        return;

    if (auto view = active_web_view(); view.has_value())
        view->open_url_in_new_window(bookmark->bookmark().url, is_private);
    else
        open_url_in_new_window(bookmark->bookmark().url, is_private);
}

ErrorOr<NonnullRefPtr<WebContentClient>> Application::create_web_content_client(NonnullRefPtr<BrowsingSession> session, Web::PageId initial_page_id, Optional<Web::HTML::CrossProcessId> navigable_to_adopt, Optional<Web::HTML::CrossProcessId> initial_document_state_id, Vector<Web::HTML::RemoteNavigableDescriptor> remote_navigables, Optional<Web::HTML::SessionHistoryEntryDescriptor> canonical_initial_history_entry, Web::HTML::VisibilityState system_visibility_state)
{
    auto image_decoder = TRY(launch_image_decoder_process());

    auto cross_process_id_allocator = allocate_cross_process_id_allocator();
    auto root_navigable_id = navigable_to_adopt.has_value() ? *navigable_to_adopt : cross_process_id_allocator.allocate();
    if (!initial_document_state_id.has_value())
        initial_document_state_id = cross_process_id_allocator.allocate();
    auto initial_document_id = cross_process_id_allocator.allocate();

    auto client = TRY(WebView::launch_web_content_process(session, initial_page_id, root_navigable_id));
    TRY(Application::the().connect_web_content_to_compositor(*client));

    // A tab's first process creates its traversable from this entry. A process hosting a navigable of an existing tab
    // stands in for the canonical current entry.
    auto initial_history_entry = [&] {
        if (canonical_initial_history_entry.has_value())
            return canonical_initial_history_entry.release_value();
        // The UI process determines the origin of the traversable's first document, which has no creator, before the
        // process creates it.
        auto entry = Web::HTML::create_initial_session_history_entry_descriptor(*initial_document_state_id, {}, {});
        entry.document_state.origin = URL::Origin::create_opaque();
        return entry;
    }();
    client->async_initialize(initial_page_id, move(remote_navigables), root_navigable_id, cross_process_id_allocator, initial_history_entry, initial_document_id, system_visibility_state);

    if (!navigable_to_adopt.has_value())
        client->set_initial_top_level_history_entry({}, move(initial_history_entry), initial_document_id);

    TRY(client->request_server_site_bindings().connect(session));
    client->async_set_site_compatibility_data(m_site_compatibility_data);
    connect_to_image_decoder(*client, move(image_decoder));

    // NB: A WebDriver BiDi session gives its state to every process hosting web content when it changes.
    if (auto* webdriver_bidi = WebDriverBiDi::the(); webdriver_bidi && webdriver_bidi->session_state().is_active)
        webdriver_bidi->push_session_state_for_client(*client);

    send_content_blocker_snapshot(*client, true);

    m_web_content_clients.set(client);
    return client;
}

ErrorOr<void> Application::reload_site_compatibility_data()
{
    auto data = TRY(load_site_compatibility_data());
    m_site_compatibility_data = move(data);

    WebContentClient::for_each_client([&](auto& client) {
        client.async_set_site_compatibility_data(m_site_compatibility_data);
        return IterationDecision::Continue;
    });
    WorkerProcessManager::the().update_site_compatibility_data(m_site_compatibility_data);
    return {};
}

Web::PageId Application::allocate_page_id()
{
    VERIFY(m_next_page_or_compositor_context_id > 0);
    return Web::PageId { m_next_page_or_compositor_context_id++ };
}

Web::HTML::CrossProcessIdAllocator Application::allocate_cross_process_id_allocator()
{
    VERIFY(m_next_cross_process_id_namespace > 0);
    return Web::HTML::CrossProcessIdAllocator { .namespace_id = m_next_cross_process_id_namespace++ };
}

Web::HTML::CrossProcessId Application::allocate_ui_process_cross_process_id()
{
    return m_ui_process_cross_process_id_allocator.allocate();
}

NonnullRefPtr<BrowsingSession> Application::session_for_new_view(IsPrivate is_private)
{
    if (is_private == IsPrivate::No)
        return *the().m_default_session;

    if (auto session = the().m_private_session.strong_ref())
        return *session;

    auto session = BrowsingSession::create(IsPrivate::Yes);
    session->set_identity_service(MUST(Identity::IdentityService::create_private_copy(the().m_default_session->identity_service())));
    the().m_private_session = session;
    return session;
}

void Application::did_connect_request_server_client(int client_id, BrowsingSession& session, RequestServer::SiteBinding site_binding)
{
    m_request_server_client_sessions.set(client_id, session.make_weak_ptr());
    if (site_binding == RequestServer::SiteBinding::Unrestricted)
        m_unrestricted_request_server_clients.set(client_id);
}

void Application::did_disconnect_request_server_client(int client_id)
{
    m_request_server_client_sessions.remove(client_id);
    m_unrestricted_request_server_clients.remove(client_id);
}

bool Application::request_server_client_may_use_cookies_in(int client_id, URL::URL const& url, Optional<HTTP::Cookie::PartitionContext> const& context) const
{
    if (m_unrestricted_request_server_clients.contains(client_id))
        return true;

    // NB: A bound client makes a request without a context for a document under a top-level document with an opaque
    //     origin. That is a third-party context of no site, which has no cookies.
    if (!context.has_value())
        return false;

    bool may_use_cookies = false;
    auto check_bindings = [&](RequestServerSiteBindings& bindings) {
        if (!bindings.has_client(client_id))
            return IterationDecision::Continue;
        may_use_cookies = bindings.may_use_cookies_under(client_id, context->top_level_site, url);
        return IterationDecision::Break;
    };
    WebContentClient::for_each_client([&](WebContentClient& client) { return check_bindings(client.request_server_site_bindings()); });
    WorkerProcessManager::the().for_each_request_server_site_bindings([&](RequestServerSiteBindings& bindings) { return check_bindings(bindings); });
    return may_use_cookies;
}

Vector<int> Application::request_server_client_ids_for_testing(BrowsingSession const& session) const
{
    Vector<int> client_ids;
    for (auto const& [client_id, client_session] : m_request_server_client_sessions) {
        if (client_session.ptr() == &session)
            client_ids.append(client_id);
    }
    return client_ids;
}

HibernationCoordinator& Application::hibernation_coordinator()
{
    VERIFY(m_hibernation_coordinator);
    return *m_hibernation_coordinator;
}

ErrorOr<void> Application::mark_expected_hibernation_source_death(HibernationCandidateTicket const& ticket)
{
    if (!m_hibernation_coordinator || !m_hibernation_coordinator->matches_committed_source_ticket(ticket))
        return Error::from_string_literal("Expected hibernation exit does not match the active committed source operation");
    auto child_id = ticket.source_process.birth.child_id;
    if (m_expected_hibernation_source_deaths.contains(child_id))
        return Error::from_string_literal("An expected hibernation exit is already registered for this child");
    m_expected_hibernation_source_deaths.set(child_id, ticket);
    return {};
}

bool Application::is_expected_hibernation_source_death(WebContentClient const& client) const
{
    auto ticket = m_expected_hibernation_source_deaths.get(client.child_id());
    return ticket.has_value() && ticket->source_process.birth.pid == client.pid()
        && ticket->source_process.birth.child_id == client.child_id();
}

RefPtr<BrowsingSession> Application::session_for_request_server_client(int client_id) const
{
    if (auto it = m_request_server_client_sessions.find(client_id); it != m_request_server_client_sessions.end())
        return it->value.strong_ref();
    return {};
}

RefPtr<BrowsingSession> Application::existing_session(IsPrivate is_private)
{
    return is_private == IsPrivate::Yes ? the().m_private_session.strong_ref() : the().m_default_session;
}

SessionStore* Application::session_store(IsPrivate is_private)
{
    auto session = existing_session(is_private);
    return session ? session->session_store.ptr() : nullptr;
}

WebDriverBrowserConnection* Application::webdriver_browser_connection()
{
    if (!m_browser_options.webdriver_browser_endpoint.has_value() || m_webdriver_browser_connection_failed)
        return nullptr;

    if (!m_webdriver_browser_connection) {
        auto connection = WebDriverBrowserConnection::connect(*m_browser_options.webdriver_browser_endpoint);
        if (connection.is_error()) {
            warnln("Unable to connect the browser to WebDriver: {}", connection.error());
            m_webdriver_browser_connection_failed = true;
            return nullptr;
        }
        m_webdriver_browser_connection = connection.release_value();
    }

    return m_webdriver_browser_connection.ptr();
}

void Application::notify_webdriver_window_created(String const& handle)
{
    if (auto* connection = webdriver_browser_connection())
        connection->async_did_create_window(handle);
}

void Application::notify_webdriver_window_closed(String const& handle)
{
    if (auto* connection = webdriver_browser_connection())
        connection->async_did_close_window(handle);
}

void Application::webdriver_browser_connection_died(Badge<WebDriverBrowserConnection>)
{
    m_webdriver_browser_connection = nullptr;
    m_webdriver_browser_connection_failed = true;
}

void Application::push_webdriver_session_config(ViewImplementation& view)
{
    view.traversable().for_each_hosting_page([&](WebContentPage& page) {
        push_webdriver_session_config(page);
    });
}

void Application::push_webdriver_session_config(WebContentPage& page)
{
    auto const& config = m_webdriver_session_config;
    page.async_set_webdriver_session_config(config.user_prompt_handler, config.page_load_strategy, config.strict_file_interactability, config.timeouts);
}

void Application::update_webdriver_session_config(Badge<WebDriverBrowserConnection>, Function<void(WebDriverSessionConfig&)> update)
{
    update(m_webdriver_session_config);

    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        push_webdriver_session_config(view);
        return IterationDecision::Continue;
    });
}

Optional<u64> Application::webdriver_page_load_timeout() const
{
    Web::WebDriver::TimeoutsConfiguration timeouts;
    (void)Web::WebDriver::json_deserialize_as_a_timeouts_configuration_into(m_webdriver_session_config.timeouts, timeouts);
    return timeouts.page_load_timeout;
}

void Application::complete_webdriver_content_command(u64 command_id, Web::WebDriver::Response response)
{
    if (auto* webdriver_bidi = WebDriverBiDi::the(); webdriver_bidi && webdriver_bidi->did_complete_content_command(command_id, response))
        return;

    if (m_webdriver_browser_connection)
        m_webdriver_browser_connection->async_command_complete(command_id, move(response));
}

void Application::reset_private_browsing_session()
{
    m_file_downloader.discard_private_downloads();

    // RequestServer answers our own private client with the cookies of the session it was created for, so the next
    // private request made by the UI process needs a client of the new session.

    // Views pending deferred deletion may still push updates, and the replacement store reuses their ids.
    ViewImplementation::for_each_view([](ViewImplementation& view) {
        if (view.is_private() == IsPrivate::Yes)
            view.clear_session_tab_id();
        return IterationDecision::Continue;
    });

    // NB: Those views own the session until they are deleted, so let go of it here. The private window opened next
    //     starts a new one rather than picking up what this was asked to clear.
    m_private_session.clear();
}

Web::CompositorContextId Application::allocate_compositor_context_id()
{
    VERIFY(m_next_page_or_compositor_context_id > 0);
    return Web::CompositorContextId { m_next_page_or_compositor_context_id++ };
}

template<typename Client>
static bool can_send_compositor_process_ipc(RefPtr<Client> const& compositor_client)
{
    if (!compositor_client)
        return false;
    return compositor_client->is_open();
}

ErrorOr<void> Application::connect_web_content_to_compositor(WebContentClient& web_content_client)
{
    if (web_content_client.compositor_connection_id({}).has_value())
        return {};

    if (!m_compositor_client)
        return Error::from_string_literal("Compositor process is not available");

    auto response_or_error = m_compositor_client->try_connect_web_content();
    if (response_or_error.is_error())
        return Error::from_string_literal("Compositor process disconnected while connecting WebContent");
    auto response = response_or_error.release_value();

    // The render clock channel is made here, so neither process is handed an end of the other's choosing.
    auto render_clock_channel = TRY(IPC::TransportHandle::create_pair());

    web_content_client.set_compositor_connection_id({}, response.web_content_connection_id());
    m_compositor_client->async_connect_render_clock(response.web_content_connection_id(), move(render_clock_channel.first));
    web_content_client.async_connect_to_compositor_process(response.take_handle(), move(render_clock_channel.second));
    return {};
}

bool Application::connect_video_presentation_to_compositor(WebContentClient& web_content_client, IPC::TransportHandle compositor_end)
{
    auto compositor_connection_id = web_content_client.compositor_connection_id({});
    if (!compositor_connection_id.has_value() || !can_send_compositor_process_ipc(m_compositor_client))
        return false;
    m_compositor_client->async_connect_video_presentation(*compositor_connection_id, move(compositor_end));
    return true;
}

ErrorOr<IPC::TransportHandle> Application::connect_new_compositor_canvas_client()
{
    if (!m_compositor_client)
        return Error::from_string_literal("Compositor process is not available");

    // The Compositor treats every renderer-side connection uniformly; canvas-only
    // clients (worker processes) simply never register navigable contexts, so the
    // returned connection id is not needed.
    auto response_or_error = m_compositor_client->try_connect_web_content();
    if (response_or_error.is_error())
        return Error::from_string_literal("Compositor process disconnected while connecting a canvas client");
    return response_or_error.release_value().take_handle();
}

void Application::register_compositor_context(WebContentClient& web_content_client, Web::CompositorContextId context_id, Optional<Web::PageId> page_id)
{
    if (!can_send_compositor_process_ipc(m_compositor_client))
        return;

    if (auto result = try_register_compositor_context(web_content_client, context_id, page_id); result.is_error())
        dbgln("Unable to register Compositor context: {}", result.error());
}

ErrorOr<void> Application::try_register_compositor_context(WebContentClient& web_content_client, Web::CompositorContextId context_id, Optional<Web::PageId> page_id)
{
    if (!m_compositor_client)
        return Error::from_string_literal("Compositor process is not available");
    if (!web_content_client.is_open())
        return {};

    auto web_content_connection_id = web_content_client.compositor_connection_id({});
    if (!web_content_connection_id.has_value()) {
        TRY(connect_web_content_to_compositor(web_content_client));
        web_content_connection_id = web_content_client.compositor_connection_id({});
    }
    VERIFY(web_content_connection_id.has_value());

    auto compositor_page_id = page_id.map([](Web::PageId id) { return id.value(); });
    auto result = m_compositor_client->try_create_context(context_id, compositor_page_id, *web_content_connection_id);
    if (result.is_error())
        return Error::from_string_literal("Compositor process disconnected while creating context");

    // A page's context presents its frames to us, and takes its input from us, through our presentation connection.
    if (page_id.has_value() && m_compositor_presentation_client) {
        if (m_compositor_client->try_bind_presentation(context_id, m_compositor_presentation_id).is_error())
            return Error::from_string_literal("Compositor process disconnected while binding context");
    }

    return {};
}

void Application::update_compositor_viewport(Web::CompositorContextId context_id, Gfx::IntSize viewport_size, double device_pixel_ratio, Compositing::WindowResizingInProgress window_resize_in_progress)
{
    if (!can_send_compositor_process_ipc(m_compositor_client))
        return;
    VERIFY(m_compositor_client);

    m_compositor_client->async_viewport_size_updated(context_id, viewport_size, device_pixel_ratio, window_resize_in_progress);
}

void Application::update_compositor_ui_overlays(Web::CompositorContextId context_id, Compositing::UIOverlays const& overlays)
{
    if (!can_send_compositor_process_ipc(m_compositor_client))
        return;
    VERIFY(m_compositor_client);

    m_compositor_client->async_set_ui_overlays(context_id, overlays);
}

void Application::update_compositor_display_metadata(Web::CompositorContextId context_id, Optional<u64> display_id, double refresh_rate)
{
    if (!can_send_compositor_process_ipc(m_compositor_client))
        return;
    VERIFY(m_compositor_client);

    m_compositor_client->async_set_display_metadata(context_id, display_id, sanitized_display_refresh_rate(refresh_rate));
}

void Application::update_compositor_context_visibility(Web::CompositorContextId context_id, Web::HTML::VisibilityState visibility_state)
{
    if (!can_send_compositor_process_ipc(m_compositor_client))
        return;
    VERIFY(m_compositor_client);

    auto context_visibility = visibility_state == Web::HTML::VisibilityState::Visible
        ? Compositing::ContextVisibility::Visible
        : Compositing::ContextVisibility::Hidden;
    m_compositor_client->async_set_context_visibility(context_id, context_visibility);
}

bool Application::handle_and_dispatch_key_event_in_compositor(Web::CompositorContextId context_id, Web::KeyEvent const& event, bool allow_keyboard_scroll)
{
    if (!can_send_compositor_process_ipc(m_compositor_presentation_client))
        return false;
    VERIFY(m_compositor_presentation_client);

    m_compositor_presentation_client->async_handle_and_dispatch_key_event(context_id, event.clone_without_browser_data(), allow_keyboard_scroll);
    return true;
}

bool Application::handle_and_dispatch_pinch_event_in_compositor(Web::CompositorContextId context_id, Web::PinchEvent const& event)
{
    if (!can_send_compositor_process_ipc(m_compositor_presentation_client))
        return false;
    VERIFY(m_compositor_presentation_client);

    m_compositor_presentation_client->async_handle_and_dispatch_pinch_event(context_id, event);
    return true;
}

bool Application::handle_and_dispatch_mouse_event_in_compositor(Web::CompositorContextId context_id, Web::MouseEvent const& event)
{
    if (!can_send_compositor_process_ipc(m_compositor_presentation_client))
        return false;
    VERIFY(m_compositor_presentation_client);

    m_compositor_presentation_client->async_handle_and_dispatch_mouse_event(context_id, event.clone_without_browser_data());
    return true;
}

void Application::notify_compositor_presented_bitmap_ready_to_paint(Web::CompositorContextId context_id, i32 bitmap_id)
{
    if (!can_send_compositor_process_ipc(m_compositor_presentation_client))
        return;
    VERIFY(m_compositor_presentation_client);

    m_compositor_presentation_client->async_presented_bitmap_ready_to_paint(context_id, bitmap_id);
}

void Application::crash_compositor_process()
{
    if (!can_send_compositor_process_ipc(m_compositor_client)) {
        warnln("Unable to crash Compositor process: process is not available");
        return;
    }
    VERIFY(m_compositor_client);

    m_compositor_client->async_crash();
}

ErrorOr<NonnullRefPtr<WebContentPage>> Application::open_page_for_new_tab(IsPrivate is_private, Optional<NonnullOwnPtr<StorageJar>> initial_session_storage)
{
    RefPtr<WebContentClient> web_content_client;
    if (is_private == IsPrivate::Yes) {
        web_content_client = TRY(create_web_content_client(session_for_new_view(is_private), allocate_page_id()));
    } else if (m_spare_web_content_process) {
        web_content_client = m_spare_web_content_process.release_nonnull();
        launch_spare_web_content_process();
    } else {
        launch_spare_web_content_process();
        web_content_client = TRY(create_web_content_client(session_for_new_view(is_private), allocate_page_id()));
    }
    return web_content_client->open_initial_page_for_new_top_level_traversable(move(initial_session_storage));
}

ErrorOr<Application::ChildFrameWebContentProcess> Application::launch_child_frame_web_content_process(NonnullRefPtr<BrowsingSession> session, Vector<Web::HTML::RemoteNavigableDescriptor> remote_navigables, Web::HTML::CrossProcessId root_navigable_id, Web::HTML::SessionHistoryEntryDescriptor initial_history_entry, Web::HTML::VisibilityState system_visibility_state)
{
    auto page_id = allocate_page_id();
    auto initial_document_state_id = initial_history_entry.document_state.id;
    auto client = TRY(create_web_content_client(move(session), page_id, root_navigable_id, initial_document_state_id, move(remote_navigables), move(initial_history_entry), system_visibility_state));
    return ChildFrameWebContentProcess {
        .client = move(client),
        .page_id = page_id,
    };
}

void Application::launch_spare_web_content_process()
{
    // Spare WebContent processes inherit the active WebDriver endpoint, but they are not part of the
    // session and can race browser shutdown while bootstrapping.
    if (browser_options().webdriver_browser_endpoint.has_value())
        return;

    // Disable spare processes when debugging WebContent. Otherwise, it breaks running `gdb attach -p $(pidof WebContent)`.
    if (browser_options().debug_helper_processes.contains_slow(ProcessType::WebContent))
        return;
    // Disable spare processes when profiling WebContent. This reduces callgrind logging we are not interested in.
    if (browser_options().profile_helper_process == ProcessType::WebContent)
        return;

    if (m_spare_web_content_process || m_has_queued_task_to_launch_spare_web_content_process)
        return;
    m_has_queued_task_to_launch_spare_web_content_process = true;

    Core::deferred_invoke([this]() {
        m_has_queued_task_to_launch_spare_web_content_process = false;

        auto web_content_client = create_web_content_client(session_for_new_view(IsPrivate::No), allocate_page_id());
        if (web_content_client.is_error()) {
            dbgln("Unable to create spare web content client: {}", web_content_client.error());
            return;
        }

        m_spare_web_content_process = web_content_client.release_value();
        if (auto process = m_process_manager->find_child(m_spare_web_content_process->child_id()); process.has_value())
            process->set_title("(spare)"_utf16);
    });
}

// DevTools hears of every change to a jar, whoever made it. Each tab whose page keeps its storage in the changed
// bottle hears of it under that tab's own storage host: the host DevTools shows for a page and the key the browser
// keeps the page's storage under are two namings of one origin, and the tab's is the one its storage panel knows.
static void notify_devtools_of_storage_change(StorageJar& jar, StorageChange const& change)
{
    DevTools::DevToolsDelegate::StorageChange::Type type;
    switch (change.type) {
    case StorageChange::Type::Set:
        type = change.old_value.has_value() ? DevTools::DevToolsDelegate::StorageChange::Type::Changed : DevTools::DevToolsDelegate::StorageChange::Type::Added;
        break;
    case StorageChange::Type::Removed:
        type = DevTools::DevToolsDelegate::StorageChange::Type::Deleted;
        break;
    case StorageChange::Type::Cleared:
    case StorageChange::Type::Reset:
        type = DevTools::DevToolsDelegate::StorageChange::Type::Cleared;
        break;
    }

    Vector<DevTools::DevToolsDelegate::StorageChange> devtools_changes;
    devtools_changes.append({
        .storage_endpoint = change.storage_endpoint,
        .host = {},
        .type = type,
        .key = change.key.map([](auto const& key) { return key.to_utf8(); }),
    });

    // A reset says only that the bottle changed, not how; DevTools can't be told that, so it hears the bottle emptied
    // and then every item still in it added back.
    if (change.type == StorageChange::Type::Reset) {
        for (auto const& item : jar.get_all_items(change.storage_endpoint, change.storage_key)) {
            devtools_changes.append({
                .storage_endpoint = change.storage_endpoint,
                .host = {},
                .type = DevTools::DevToolsDelegate::StorageChange::Type::Added,
                .key = item.key.to_utf8(),
            });
        }
    }

    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        bool owns_jar = view.session().storage_jar.ptr() == &jar || (view.has_traversable() && &view.traversable().session_storage() == &jar);
        if (!owns_jar)
            return IterationDecision::Continue;
        auto host = DevTools::storage_host_for_url(view.url());
        if (!host.has_value() || DevTools::storage_key_for_host(*host) != change.storage_key)
            return IterationDecision::Continue;
        for (auto devtools_change : devtools_changes) {
            devtools_change.host = *host;
            view.notify_storage_changed(move(devtools_change));
        }
        return IterationDecision::Continue;
    });
}

ErrorOr<void> Application::launch_services()
{
    m_default_session = BrowsingSession::create(IsPrivate::No);
    m_default_session->set_identity_service(TRY(Identity::IdentityService::create_profile_backed()));
    m_hibernation_coordinator = HibernationCoordinator::create(*m_default_session);
    StorageAreaRegistry::the().on_change_for_devtools = [this](StorageJar& jar, WebView::StorageChange const& change) {
        // Only an attached DevTools has anyone to tell, and the lookup below isn't free on a page's write path.
        if (m_devtools)
            notify_devtools_of_storage_change(jar, change);
    };

    m_settings_observer = make<ApplicationSettingsObserver>();
    m_bookmark_store_observer = make<ApplicationBookmarkStoreObserver>();

#if defined(AK_OS_WINDOWS)
    m_handle_broker_server = IPC::HandleBrokerServer::create();
#endif
    m_process_manager = make<ProcessManager>();
    m_process_manager->on_process_exited = [this](Process&& process, Optional<int> exit_status) {
        process_did_exit(move(process), exit_status);
    };
    m_process_manager->on_process_state_observed = [this](ProcessManager::ProcessStateObservation const& observation) {
        if (m_hibernation_coordinator)
            m_hibernation_coordinator->process_state_observed(observation);
    };
    m_process_manager->on_process_observation_lost = [this](ChildIdentity child, int error_code) {
        if (m_hibernation_coordinator)
            m_hibernation_coordinator->process_observation_lost(child, error_code);
    };

    Optional<ByteString> history_database_directory;
    bool should_remove_unreferenced_favicons = false;

    if (m_browser_options.disable_sql_database == DisableSQLDatabase::No) {
        auto database_path = profile().paths().data;
        history_database_directory = database_path;

        auto database = TRY(Database::Database::create(database_path, "Ladybird"sv));
        auto history_database = TRY(Database::Database::create(database_path, "History"sv));

        if (auto history_database_path = history_database->database_path(); history_database_path.has_value())
            dbgln_if(WEBVIEW_HISTORY_DEBUG, "[History] SQL history is enabled, using {}", history_database_path->string());

        // The browsing database is shared by several stores, so the decision to fall back is
        // made for the file as a whole: if any store's schema is too new, none of them may
        // modify the file. The check-only preflight never writes, so the file is untouched
        // if any store then has to veto.
        auto cookies_outcome = TRY(CookieJar::migrate_schema(database, Database::MigrationMode::CheckOnly));
        auto hsts_outcome = TRY(HSTSStore::migrate_schema(database, Database::MigrationMode::CheckOnly));
        auto storage_outcome = TRY(StorageJar::migrate_schema(database, Database::MigrationMode::CheckOnly));
        auto downloads_outcome = TRY(DownloadStore::migrate_schema(database, Database::MigrationMode::CheckOnly));

        if (cookies_outcome == Database::MigrationOutcome::Success && hsts_outcome == Database::MigrationOutcome::Success && storage_outcome == Database::MigrationOutcome::Success && downloads_outcome == Database::MigrationOutcome::Success) {
            // Apply in order, stopping at the first store that finds the database too new
            // (a concurrent process may have migrated it since the preflight).
            cookies_outcome = TRY(CookieJar::migrate_schema(database));
            hsts_outcome = cookies_outcome == Database::MigrationOutcome::Success
                ? TRY(HSTSStore::migrate_schema(database))
                : Database::MigrationOutcome::DatabaseTooNew;
            storage_outcome = hsts_outcome == Database::MigrationOutcome::Success
                ? TRY(StorageJar::migrate_schema(database))
                : Database::MigrationOutcome::DatabaseTooNew;
            downloads_outcome = storage_outcome == Database::MigrationOutcome::Success
                ? TRY(DownloadStore::migrate_schema(database))
                : Database::MigrationOutcome::DatabaseTooNew;
        }

        // If any store finds the shared file too new, including a concurrent process migrating it
        // between the preflight and an apply above, none of them may persist this session, even if
        // an earlier store already migrated. Otherwise, we would keep writing to a vetoed database.
        if (cookies_outcome != Database::MigrationOutcome::Success || hsts_outcome != Database::MigrationOutcome::Success || storage_outcome != Database::MigrationOutcome::Success || downloads_outcome != Database::MigrationOutcome::Success) {
            warnln("Browsing database was created by a newer Ladybird version; cookies, web storage, HSTS policies and unfinished downloads will not be persisted this session");
            cookies_outcome = Database::MigrationOutcome::DatabaseTooNew;
            hsts_outcome = Database::MigrationOutcome::DatabaseTooNew;
            storage_outcome = Database::MigrationOutcome::DatabaseTooNew;
            downloads_outcome = Database::MigrationOutcome::DatabaseTooNew;
        }

        if (cookies_outcome == Database::MigrationOutcome::Success)
            m_default_session->cookie_jar = TRY(CookieJar::create(database));
        else
            m_default_session->cookie_jar = CookieJar::create();

        if (hsts_outcome == Database::MigrationOutcome::Success)
            m_default_session->hsts_store = TRY(HSTSStore::create(database));
        else
            m_default_session->hsts_store = HSTSStore::create();

        if (storage_outcome == Database::MigrationOutcome::Success)
            m_default_session->storage_jar = TRY(StorageJar::create(database));
        else
            m_default_session->storage_jar = StorageJar::create();

        if (downloads_outcome == Database::MigrationOutcome::Success)
            m_download_store = TRY(DownloadStore::create(database));
        else
            m_download_store = DownloadStore::create_disabled();

        // The History database is shared by the favicon and history stores. Preflight both before applying either
        // migration so a database that is too new remains untouched.
        auto favicons_outcome = TRY(FaviconStore::migrate_schema(history_database, Database::MigrationMode::CheckOnly));
        auto history_outcome = TRY(HistoryStore::migrate_schema(history_database, Database::MigrationMode::CheckOnly));

        if (favicons_outcome == Database::MigrationOutcome::Success && history_outcome == Database::MigrationOutcome::Success) {
            favicons_outcome = TRY(FaviconStore::migrate_schema(history_database));
            history_outcome = favicons_outcome == Database::MigrationOutcome::Success
                ? TRY(HistoryStore::migrate_schema(history_database))
                : Database::MigrationOutcome::DatabaseTooNew;
        }

        if (favicons_outcome == Database::MigrationOutcome::Success && history_outcome == Database::MigrationOutcome::Success) {
            m_default_session->favicon_store = TRY(FaviconStore::create(history_database));
            m_default_session->history_store = TRY(HistoryStore::create(history_database));
            should_remove_unreferenced_favicons = true;
        } else {
            dbgln("History database was created by a newer Ladybird version; favicons and history will not be persisted this session");
            history_database_directory = {};
            m_default_session->favicon_store = FaviconStore::create();
            m_default_session->history_store = HistoryStore::create(*m_default_session->favicon_store);
        }

        // Fall back without modifying the existing Sessions database.
        bool hibernation_recovery_must_succeed = false;
        auto session_store = [&]() -> ErrorOr<NonnullOwnPtr<SessionStore>> {
            // A headless run, a browser that WebDriver drives, and one that logs process statistics never join a browser
            // already running on their profile. Yet startup recovery would still rewrite the saved session, reset the
            // unclean-exit count, and demote the open windows of a browser running on this profile. So each gets a
            // transient store instead, leaving the Sessions database as the last run left it.
            if (m_browser_options.headless_mode.has_value() || m_browser_options.webdriver_browser_endpoint.has_value() || m_stats_log)
                return SessionStore::create();

            // BrowserProcess coordination has already forwarded/exited any
            // secondary normal GUI before this point. Keep this separate lock
            // for the entire persistent SessionStore lifetime, including final
            // shutdown flush and database close.
            m_session_store_lock = TRY(SessionStoreLock::acquire(profile().paths().runtime));

            auto session_database = TRY(Database::Database::create(database_path, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
            if (TRY(SessionStore::migrate_schema(session_database)) != Database::MigrationOutcome::Success)
                return Error::from_string_literal("Sessions database was created by a newer Ladybird version");

            // Candidate presence must be checked while the persistent profile lock is held. If the query fails, or
            // recovery of a present candidate fails, do not silently open a transient empty session instead.
            hibernation_recovery_must_succeed = true;
            auto has_hibernation_candidates = TRY(SessionStore::has_persisted_hibernation_candidates(session_database));
            if (!has_hibernation_candidates) {
                hibernation_recovery_must_succeed = false;
                return SessionStore::create(session_database, launch_restore_policy());
            }

            return SessionStore::create(session_database, launch_restore_policy(), HibernationStartupRecoveryMode::RecoverCandidates);
        }();
        if (session_store.is_error()) {
            if (hibernation_recovery_must_succeed) {
                display_error_dialog(MUST(String::formatted("The saved session checkpoint could not be recovered; no empty session was opened. Details: {}", session_store.error())));
                return session_store.release_error();
            }
            m_session_store_fallback_due_to_error = true;
            dbgln("Sessions will not be persisted this session: {}", session_store.error());
            m_default_session->session_store = SessionStore::create();
        } else {
            m_default_session->session_store = session_store.release_value();
        }
    } else {
        dbgln_if(WEBVIEW_HISTORY_DEBUG, "[History] SQL history is disabled, disabling browsing history");

        m_default_session->cookie_jar = CookieJar::create();
        m_default_session->favicon_store = FaviconStore::create();
        m_default_session->history_store = HistoryStore::create_disabled();
        m_default_session->hsts_store = HSTSStore::create();
        m_default_session->storage_jar = StorageJar::create();
        m_download_store = DownloadStore::create_disabled();
        m_default_session->session_store = SessionStore::create();
    }

    m_default_session->blob_url_store = make<BlobURLStore>();

    if (should_remove_unreferenced_favicons) {
        auto referenced_hashes = m_bookmark_store->favicon_hashes();
        for (auto& hash : m_default_session->history_store->referenced_favicon_hashes())
            referenced_hashes.set(move(hash));
        m_default_session->favicon_store->remove_unreferenced_favicons(referenced_hashes);
    }

    m_file_downloader.adopt_download_store({}, *m_download_store);

    m_default_session->session_store->on_closed_units_changed = [this] {
        on_recently_closed_entries_changed();
    };

#if !defined(AK_OS_WINDOWS)
    // A run stopped by SIGINT or SIGTERM ends like a quit, rather than like a crash: It saves the session, leaves its
    // windows for the next launch to recover, and records a clean exit.
    if (m_default_session->session_store->is_persistent()) {
        for (auto signal_number : { SIGINT, SIGTERM }) {
            m_session_signal_handlers.append(Core::EventLoop::register_signal(signal_number, [this](int) {
                m_default_session->session_store->application_quitting();
                m_event_loop->quit(0);
            }));
        }
    }
#endif

    VERIFY(m_event_loop);
    m_autocomplete_service = make<AutocompleteService>(*m_event_loop, move(history_database_directory));
    m_autocomplete_service->update_bookmarks(autocomplete_bookmark_snapshot(*m_bookmark_store));

    // No need to monitor the system time zone if the TZ environment variable is set, as it overrides system preferences.
    if (!Core::Environment::has("TZ"sv)) {
        if (auto time_zone_watcher = Core::TimeZoneWatcher::create(); time_zone_watcher.is_error()) {
            warnln("Unable to monitor system time zone: {}", time_zone_watcher.error());
        } else {
            m_time_zone_watcher = time_zone_watcher.release_value();

            m_time_zone_watcher->on_time_zone_changed = [] {
                WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
                    client.async_system_time_zone_changed();
                    return IterationDecision::Continue;
                });
            };
        }
    }

    TRY(launch_request_server());
    TRY(launch_compositor_process());

    if (m_browser_options.devtools_port.has_value()) {
        // Defer launching devtools until the entire application is initialized.
        Core::deferred_invoke([this]() {
            if (auto result = launch_devtools_server(); result.is_error())
                warnln("Unable to launch devtools server: {}", result.error());
        });
    }

    return {};
}

ErrorOr<void> Application::launch_compositor_process()
{
    VERIFY(!m_compositor_client);
    m_compositor_client = TRY(WebView::launch_compositor_process());
    m_compositor_client->on_death = [this]() {
        handle_compositor_process_death();
    };
    m_compositor_client->on_gpu_device_identity_reported = [this](Optional<Gfx::GpuDeviceIdentity> identity) {
        compositor_reported_gpu_device_identity(move(identity));
    };

    Optional<u64> gpu_presentation_adapter_luid;
#ifdef USE_DIRECTX
    m_reported_compositor_gpu_presentation_unavailable = false;
    gpu_presentation_adapter_luid = Gfx::default_dxgi_adapter_luid();
#endif
    auto presentation_or_error = m_compositor_client->try_create_presentation_connection(!platform_reports_scroll_momentum(), platform_scrolls_elastically(), gpu_presentation_adapter_luid);
    if (presentation_or_error.is_error())
        return Error::from_string_literal("Compositor process disconnected while creating presentation connection");
    auto presentation = presentation_or_error.release_value();
    auto transport = TRY(presentation.take_handle().create_transport());
    m_compositor_presentation_client = adopt_ref(*new CompositorPresentationClient(move(transport)));
    m_compositor_presentation_id = presentation.presentation_id();
    m_compositor_presentation_client->async_set_scrollbar_track_press_jumps(platform_scrollbar_track_press_jumps());
    m_compositor_presentation_client->on_death = [this, presentation_client = m_compositor_presentation_client->make_weak_ptr<CompositorPresentationClient>()] {
        // NB: This runs on a later turn, by which time a new Compositor can have replaced the one this belonged to.
        if (!presentation_client || presentation_client.ptr() != m_compositor_presentation_client.ptr())
            return;
        // NB: Our pages can neither show frames nor take input through the Compositor without this connection, so
        //     losing it is a Compositor failure. Closing the management connection ends the Compositor, and we
        //     restart it and rebind our pages as after a crash.
        if (m_compositor_client)
            m_compositor_client->shutdown();
    };

    return {};
}

void Application::compositor_reported_gpu_device_identity(Optional<Gfx::GpuDeviceIdentity> identity)
{
    auto previous_identity = exchange(m_compositor_gpu_device_identity, identity);

    // Frames decoded on another GPU cannot be displayed by this Compositor, so decoding starts over on its own. Each
    // MediaServer relaunches its server when it next asks for one.
    if (previous_identity.has_value() && *previous_identity != identity)
        shut_down_video_decoder_servers();

    auto callbacks = move(m_callbacks_awaiting_compositor_gpu_device_identity);
    for (auto& callback : callbacks)
        callback(identity);
}

void Application::when_compositor_gpu_device_identity_is_known(CompositorGpuDeviceIdentityCallback callback)
{
    if (m_compositor_gpu_device_identity.has_value()) {
        callback(*m_compositor_gpu_device_identity);
        return;
    }
    m_callbacks_awaiting_compositor_gpu_device_identity.append(move(callback));
}

void Application::platform_scrollbar_track_press_behavior_changed()
{
    if (m_compositor_presentation_client)
        m_compositor_presentation_client->async_set_scrollbar_track_press_jumps(platform_scrollbar_track_press_jumps());
}

void Application::notify_compositor_gpu_presentation_unavailable()
{
    if (m_reported_compositor_gpu_presentation_unavailable)
        return;
    m_reported_compositor_gpu_presentation_unavailable = true;
    if (m_compositor_presentation_client)
        m_compositor_presentation_client->async_set_client_gpu_presentation_capability(false, 0);
}

void Application::handle_compositor_process_death()
{
    m_compositor_client = nullptr;
    if (m_compositor_presentation_client)
        m_compositor_presentation_client->on_death = nullptr;
    m_compositor_presentation_client = nullptr;

    // Nothing will forward or hand back the input events the dead compositor still held.
    WebContentClient::for_each_client([](WebContentClient& client) {
        client.for_each_page([](WebContentPage& page) {
            if (page.displays_tab())
                page.view().discard_input_events_routed_through_lost_compositor({});
            return IterationDecision::Continue;
        });
        return IterationDecision::Continue;
    });

    if (Core::EventLoop::current().was_exit_requested())
        return;
    switch (m_compositor_recovery_state) {
    case CompositorRecoveryState::Idle:
        break;
    case CompositorRecoveryState::Queued:
        return;
    case CompositorRecoveryState::Recovering:
        warnln("Compositor process died while recovering, crashing Browser");
        VERIFY_NOT_REACHED();
    }

    m_compositor_recovery_state = CompositorRecoveryState::Queued;
    Core::deferred_invoke([this] {
        VERIFY(m_compositor_recovery_state == CompositorRecoveryState::Queued);
        m_compositor_recovery_state = CompositorRecoveryState::Idle;
        recover_compositor_process();
    });

    if (on_compositor_process_death)
        on_compositor_process_death();
}

void Application::recover_compositor_process()
{
    if (Core::EventLoop::current().was_exit_requested())
        return;

    constexpr size_t max_compositor_restart_count = 3;
    if (m_compositor_restart_count >= max_compositor_restart_count) {
        warnln("Compositor process crashed repeatedly, crashing Browser");
        VERIFY_NOT_REACHED();
    }

    ++m_compositor_restart_count;
    dbgln("Compositor process died, restarting ({}/{})", m_compositor_restart_count, max_compositor_restart_count);

    VERIFY(m_compositor_recovery_state == CompositorRecoveryState::Idle);
    m_compositor_recovery_state = CompositorRecoveryState::Recovering;
    ScopeGuard clear_recovery_flag = [this] {
        m_compositor_recovery_state = CompositorRecoveryState::Idle;
    };

    if (auto result = launch_compositor_process(); result.is_error()) {
        warnln("Unable to restart Compositor process: {}", result.error());
        VERIFY_NOT_REACHED();
    }

    Vector<NonnullRefPtr<WebContentClient>> clients;
    WebContentClient::for_each_client([&](WebContentClient& client) {
        if (client.is_open())
            clients.append(NonnullRefPtr { client });
        return IterationDecision::Continue;
    });

    for (auto& client : clients) {
        if (auto result = client->reconnect_to_compositor_process({}); result.is_error()) {
            warnln("Unable to reconnect WebContent process {} to Compositor: {}", client->pid(), result.error());
            VERIFY_NOT_REACHED();
        }
    }
    for (auto& client : clients) {
        if (auto result = client->recreate_compositor_contexts({}); result.is_error()) {
            warnln("Unable to recreate Compositor contexts for WebContent process {}: {}", client->pid(), result.error());
            VERIFY_NOT_REACHED();
        }
    }
    for (auto& client : clients)
        client->replay_compositor_view_state_after_reconnect({});
    for (auto& client : clients)
        client->notify_compositor_process_reconnected({});
}

ErrorOr<void> Application::launch_request_server()
{
    m_request_server_manager = make<RequestServerManager>();
    (void)TRY(m_request_server_manager->browser_instance(*m_default_session));

    if (m_browser_options.dns_settings.has_value())
        m_settings->set_dns_settings(m_browser_options.dns_settings.value(), true);

    return {};
}

void Application::configure_request_server_control_client(Requests::RequestControlClient& control_client)
{
    control_client.on_store_response_cookies_and_hsts_policy = [](int client_id, URL::URL const& url, Optional<HTTP::Cookie::PartitionContext> const& partition_context, Vector<HTTP::Cookie::ParsedCookie> const& cookies, Optional<HTTP::HSTS::ParsedHSTSPolicy> const& hsts_policy) {
        auto session = the().session_for_request_server_client(client_id);
        if (!session)
            return;

        if (the().request_server_client_may_use_cookies_in(client_id, url, partition_context)) {
            for (auto const& cookie : cookies)
                session->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, partition_context);
        }

        if (hsts_policy.has_value() && url.host().has_value() && url.host()->is_domain())
            session->hsts_store->store_policy(url.host()->get<String>(), *hsts_policy);
    };

    control_client.on_retrieve_http_cookie = [](int client_id, URL::URL const& url, Optional<HTTP::Cookie::PartitionContext> const& partition_context) -> String {
        auto session = the().session_for_request_server_client(client_id);
        if (!session)
            return {};
        if (!the().request_server_client_may_use_cookies_in(client_id, url, partition_context))
            return {};
        auto& cookie_jar = *session->cookie_jar;
        if constexpr (!REQUESTSERVER_WIRE_DEBUG)
            return cookie_jar.get_cookie(url, HTTP::Cookie::Source::Http, partition_context);
        auto started_at = MonotonicTime::now();
        auto cookie = cookie_jar.get_cookie(url, HTTP::Cookie::Source::Http, partition_context);
        auto elapsed_ms = (MonotonicTime::now() - started_at).to_milliseconds();
        if (elapsed_ms > 5) {
            dbgln("UI wire-cookie: get_cookie({}) took {} ms ({} bytes returned)",
                url, elapsed_ms, cookie.bytes().size());
        }
        return cookie;
    };

    TabPerformanceMonitor::configure(control_client);
}

void Application::set_image_decoder_exit_handler(u64 child_id, Function<void()> handler)
{
    m_image_decoder_exit_handlers.set(child_id, move(handler));
}

ErrorOr<void> Application::launch_devtools_server()
{
    VERIFY(!m_devtools);

    if (!m_browser_options.devtools_port.has_value())
        m_browser_options.devtools_port = WebView::default_devtools_port;

    m_devtools = TRY(DevTools::DevToolsServer::create(*this, *m_browser_options.devtools_port));
    on_devtools_enabled();

    return {};
}

ErrorOr<void> Application::launch_devtools_client()
{
    if (!m_devtools || !m_browser_options.devtools_port.has_value())
        return Error::from_string_literal("DevTools is not currently enabled");

    if (m_devtools->has_active_connection())
        return Error::from_string_literal("A DevTools client is already connected");

    auto view = active_web_view();
    if (!view.has_value())
        return Error::from_string_literal("No active tab is available for DevTools");

    if (!m_devtools_client) {
        m_devtools_client = DevTools::FirefoxClient::create();
#if defined(AK_OS_LINUX)
        auto weak_client = m_devtools_client->make_weak_ptr();
        m_devtools_client->on_process_spawned = [weak_client](pid_t pid) {
            auto registration = Application::process_manager().register_auxiliary_child(pid, [weak_client, pid](Optional<int>) {
                if (auto* client = weak_client.ptr())
                    client->notify_process_exited(pid);
            });
            if (registration.is_error())
                warnln("Could not register DevTools client process for exit observation: {}", registration.error());
        };
#endif
    }

    return m_devtools_client->ensure_running(*m_browser_options.devtools_port, view->view_id());
}

static NonnullRefPtr<Core::Timer> load_page_for_screenshot_and_exit(Core::EventLoop& event_loop, HeadlessWebView& view, URL::URL const& url, u32 screenshot_timeout)
{
    outln("Taking screenshot after {} seconds", screenshot_timeout);

    auto timer = Core::Timer::create_single_shot(
        AK::Duration::from_seconds(screenshot_timeout),
        [&]() {
            view.take_screenshot(ViewImplementation::ScreenshotType::Full)
                ->when_resolved([&event_loop](auto const& path) {
                    outln("Saved screenshot to: {}", path);
                    event_loop.quit(0);
                })
                .when_rejected([&event_loop](auto const& error) {
                    warnln("Unable to take screenshot: {}", error);
                    event_loop.quit(0);
                });
        });

    view.load(url);
    timer->start();

    return timer;
}

static void load_page_for_info_and_exit(Core::EventLoop& event_loop, HeadlessWebView& view, URL::URL const& url, WebView::PageInfoType type)
{
    view.on_load_finish = [&view, &event_loop, url, type](auto const& loaded_url) {
        if (!url.equals(loaded_url, URL::ExcludeFragment::Yes))
            return;

        view.request_internal_page_info(type)
            ->when_resolved([&event_loop](auto const& text) {
                outln("{}", text);
                event_loop.quit(0);
            })
            .when_rejected([&event_loop](auto const& error) {
                warnln("Unable to get page info: {}", error);
                event_loop.quit(1);
            });
    };

    view.load(url);
}

static void load_page_and_exit_on_close(Core::EventLoop& event_loop, HeadlessWebView& view, URL::URL const& url)
{
    view.on_close = [&event_loop]() {
        event_loop.quit(0);
    };

    view.load(url);
}

ErrorOr<int> Application::execute()
{
    OwnPtr<HeadlessWebView> view;
    RefPtr<Core::Timer> screenshot_timer;

    if (m_browser_options.headless_mode.has_value()) {
        auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
        auto theme = TRY(Gfx::load_system_theme(theme_path.string()));

        view = HeadlessWebView::create(move(theme), { m_browser_options.window_width, m_browser_options.window_height });

        if (!m_browser_options.webdriver_browser_endpoint.has_value()) {
            if (m_browser_options.urls.size() != 1)
                return Error::from_string_literal("Headless mode currently only supports exactly one URL");

            switch (*m_browser_options.headless_mode) {
            case HeadlessMode::Screenshot:
                screenshot_timer = load_page_for_screenshot_and_exit(*m_event_loop, *view, m_browser_options.urls.first(), m_browser_options.screenshot_delay);
                break;
            case HeadlessMode::LayoutTree:
                load_page_for_info_and_exit(*m_event_loop, *view, m_browser_options.urls.first(), WebView::PageInfoType::LayoutTree);
                break;
            case HeadlessMode::Text:
                load_page_for_info_and_exit(*m_event_loop, *view, m_browser_options.urls.first(), WebView::PageInfoType::Text);
                break;
            case HeadlessMode::Manual:
                load_page_and_exit_on_close(*m_event_loop, *view, m_browser_options.urls.first());
                break;
            case HeadlessMode::Test:
                VERIFY_NOT_REACHED();
            }
        }
    }

    return m_event_loop->exec();
}

Core::EventLoop& Application::create_platform_event_loop()
{
    return Core::EventLoop::initialize_for_current_thread();
}

ChildIdentity Application::add_child_process(WebView::Process&& process)
{
    return m_process_manager->add_process(move(process));
}

#if defined(AK_OS_MACH)
void Application::set_process_task_name_port(pid_t pid, Core::MachPort&& port)
{
    m_process_manager->set_process_task_name_port(pid, move(port));
}
#endif

#if defined(AK_OS_MACOS)
void Application::set_browser_process_transport_handler(Function<void(NonnullOwnPtr<IPC::Transport>)> handler)
{
    m_on_browser_process_transport = move(handler);
}
#endif

Optional<Process&> Application::find_process(pid_t pid)
{
    return m_process_manager->find_process(pid);
}

void Application::process_did_exit(Process&& process, Optional<int> exit_status)
{
#if defined(AK_OS_MACOS)
    // A helper that exits before it fetches its transport leaves its ports registered. Holding them would keep the
    // other end of the transport from noticing that the helper is gone.
    m_transport_bootstrap_server.unregister_child_transport(process.pid());
#endif

    if (m_event_loop->was_exit_requested())
        return;

    dbgln_if(WEBVIEW_PROCESS_DEBUG, "Process {} died, type: {}", process.pid(), process_name_from_type(process.type()));

    auto const& report_name = process.saved_crash_report_name();
    auto crash_is_shown_in_tab = false;
    bool expected_hibernation_death = false;

    switch (process.type()) {
    case ProcessType::Compositor:
        if (auto client = process.client<CompositorClient>()) {
            if (auto on_death = move(client->on_death))
                on_death();
        }
        break;
    case ProcessType::ImageDecoder:
        if (auto handler = m_image_decoder_exit_handlers.take(process.child_id()); handler.has_value())
            (*handler)();
        break;
    case ProcessType::MediaServer:
        // The connection's holder launches a new MediaServer when it next connects a client.
        break;
    case ProcessType::AudioServer:
        // The connection's holder launches a new AudioServer when it next connects a client; the streams of the old
        // one report their loss and reopen.
        break;
    case ProcessType::VideoDecoderServer:
        // The MediaServer it served asks for a new one once its decoders notice the loss.
        break;
    case ProcessType::RequestServer:
        if (auto client = process.client<Requests::RequestControlClient>()) {
            dbgln_if(WEBVIEW_PROCESS_DEBUG, "Restart request server");
            if (auto on_request_server_died = move(client->on_request_server_died))
                on_request_server_died();
        }
        break;
    case ProcessType::WebContent:
        if (auto expected = m_expected_hibernation_source_deaths.get(process.child_id()); expected.has_value()
            && expected->source_process.birth.pid == process.pid() && expected->source_process.birth.child_id == process.child_id()) {
            expected_hibernation_death = true;
            m_expected_hibernation_source_deaths.remove(process.child_id());
        }
        if (m_hibernation_coordinator)
            m_hibernation_coordinator->process_exited({ process.child_id(), process.pid() }, exit_status);
        if (auto client = process.client<WebContentClient>()) {
            client->did_lose_process(expected_hibernation_death);
            if (!report_name.is_empty() && !expected_hibernation_death) {
                client->did_save_crash_report(report_name);
                crash_is_shown_in_tab = client->has_crashed_views();
            }
            m_web_content_clients.remove(client.release_nonnull());
        }
        break;
    case ProcessType::WebWorker:
        dbgln_if(WEBVIEW_PROCESS_DEBUG, "WebWorker {} died, not sure what to do.", process.pid());
        break;
    case ProcessType::UserCSSCompiler:
        Customization::UserCSSCompilerDispatcher::the().process_did_exit(process.child_id());
        break;
    case ProcessType::Browser:
        dbgln("Invalid process type to be dying: Browser");
        VERIFY_NOT_REACHED();
    }

    if (report_name.is_empty() || expected_hibernation_death)
        return;

    // The tab's crash screen is this report's one automatic prompt, so it is not offered again. Every other crash is
    // hidden from the user, so its report is offered right away.
    if (!crash_is_shown_in_tab) {
        offer_crash_report(report_name);
    } else if (!browser_options().headless_mode.has_value()) {
        if (auto result = CrashReportStore::the().mark_seen(report_name); result.is_error())
            warnln("Could not mark crash report as seen: {}", result.error());
    }
}

void Application::offer_newest_pending_crash_report()
{
    if (auto names = CrashReportStore::the().pending_report_names(); !names.is_error() && !names.value().is_empty())
        offer_crash_report(names.value().first());
}

void Application::offer_crash_report(ByteString const& report_name)
{
    if (browser_options().headless_mode.has_value() || browser_options().webdriver_browser_endpoint.has_value())
        return;
    display_crash_report_notification(report_name);
}

static bool download_path_is_available(LexicalPath const& path)
{
    if (FileSystem::exists(path.string()))
        return false;

    for (auto const& download : Application::the().file_downloader().downloads()) {
        if (FileDownloader::status_is_active(download.status) && download.destination.string() == path.string())
            return false;
    }

    return true;
}

static LexicalPath unique_download_path(ByteString const& downloads_directory, ByteString const& file)
{
    auto destination = LexicalPath::join(downloads_directory, file.view());
    if (download_path_is_available(destination))
        return destination;

    for (u64 index = 1;; ++index) {
        auto candidate_filename = Web::numbered_download_filename(file, index);
        auto candidate = LexicalPath::join(downloads_directory, candidate_filename.view());
        if (download_path_is_available(candidate))
            return candidate;
    }
}

ErrorOr<LexicalPath> Application::default_path_for_downloaded_file(ByteString const& file) const
{
    auto downloads_directory = Core::StandardPaths::downloads_directory();

    if (!FileSystem::is_directory(downloads_directory)) {
        dbgln("Unable to find download folder, please ensure {} is a directory or use the XDG_DOWNLOAD_DIR environment variable to set a new download directory", downloads_directory);
        return Error::from_errno(ENOENT);
    }

    return unique_download_path(downloads_directory, Web::sanitize_suggested_download_filename(file));
}

ErrorOr<LexicalPath> Application::path_for_downloaded_file(ByteString const& file) const
{
    if (browser_options().headless_mode.has_value())
        return default_path_for_downloaded_file(file);

    auto download_path = ask_user_for_download_path(Web::sanitize_suggested_download_filename(file));
    if (!download_path.has_value())
        return Error::from_errno(ECANCELED);

    return LexicalPath { download_path.release_value() };
}

void Application::display_download_confirmation_dialog(StringView download_name, LexicalPath const& path) const
{
    outln("{} saved to: {}", download_name, path);
}

void Application::display_error_dialog(StringView error_message) const
{
    warnln("{}", error_message);
}

static ErrorOr<String> download_path_for_frontend_action(LexicalPath const& path)
{
    return String::from_utf8(path.string().view());
}

ErrorOr<String> Application::download_file_path_for_frontend_action(FileDownloader::Download const& download) const
{
    return download_path_for_frontend_action(download.destination);
}

ErrorOr<String> Application::download_directory_path_for_frontend_action(FileDownloader::Download const& download) const
{
    return download_path_for_frontend_action(LexicalPath { download.destination.dirname() });
}

void Application::open_download(FileDownloader::Download const& download) const
{
    outln("Open downloaded file: {}", download.destination);
}

void Application::show_download_in_folder(FileDownloader::Download const& download) const
{
    outln("Show downloaded file in folder: {}", download.destination);
}

bool Application::supports_clipboard_type(ClipboardType type) const
{
    return type == ClipboardType::Text;
}

bool Application::supports_picture_in_picture() const
{
    return browser_options().headless_mode.has_value();
}

OwnPtr<PictureInPictureWindow> Application::create_picture_in_picture_window(WebContentPage& requesting_page, CanonicalTraversable& traversable, Gfx::IntSize video_size)
{
    if (!browser_options().headless_mode.has_value())
        return {};

    // Every view in a headless browser is a HeadlessWebView.
    auto& requesting_view = static_cast<HeadlessWebView&>(requesting_page.view());
    return HeadlessWebView::create_picture_in_picture_window(requesting_view, traversable, video_size);
}

Utf16String Application::clipboard_text(ClipboardType) const
{
    for (auto const& representation : m_clipboard.system_clipboard_representations) {
        if (representation.name == "text/plain"sv) {
            if (auto const* data = representation.data.get_pointer<ByteString>())
                return Utf16String::from_utf8(*data);
        }
    }
    return {};
}

void Application::set_clipboard_text(String text, ClipboardType)
{
    m_clipboard = Web::Clipboard::SystemClipboardItem {
        .system_clipboard_representations = {
            {
                .name = "text/plain"_string,
                .data = text.to_byte_string(),
            },
        },
    };
}

void Application::insert_clipboard_entry(Web::Clipboard::SystemClipboardRepresentation entry)
{
    insert_clipboard_item({ { move(entry) } });
}

NonnullRefPtr<Core::Promise<Application::BrowsingDataSizes>> Application::estimate_browsing_data_size_accessed_since(UnixDateTime since)
{
    auto promise = Core::Promise<BrowsingDataSizes>::construct();

    m_request_server_manager->estimate_cache_size_accessed_since(since)
        ->when_resolved([this, promise, since](Requests::CacheSizes cache_sizes) {
            auto cookie_sizes = m_default_session->cookie_jar->estimate_storage_size_accessed_since(since);
            auto storage_sizes = m_default_session->storage_jar->estimate_storage_size_accessed_since(since);

            BrowsingDataSizes sizes;

            sizes.cache_size_since_requested_time = cache_sizes.since_requested_time;
            sizes.total_cache_size = cache_sizes.total;

            sizes.site_data_size_since_requested_time = cookie_sizes.since_requested_time + storage_sizes.since_requested_time;
            sizes.total_site_data_size = cookie_sizes.total + storage_sizes.total;

            promise->resolve(sizes);
        })
        .when_rejected([promise](Error& error) {
            promise->reject(move(error));
        });

    return promise;
}

NonnullRefPtr<Core::Promise<Empty>> Application::clear_browsing_data(ClearBrowsingDataOptions const& options)
{
    RefPtr<Core::Promise<Empty>> promise;
    bool did_change_history = false;

    if (options.delete_site_data == ClearBrowsingDataOptions::Delete::Yes) {
        auto reject_clear = [](Error error) {
            auto rejected = Core::Promise<Empty>::construct();
            rejected->reject(move(error));
            return rejected;
        };

        if (session_store_fallback_due_to_error()) {
            auto error = Error::from_string_literal("Cannot completely clear site data because the persistent session store is unavailable");
            dbgln("Unable to clear site data while the persistent session store is unavailable");
            return reject_clear(move(error));
        }

        auto default_candidate_clear = m_default_session->session_store->clear_hibernation_candidate_storage_since(options.since);
        if (default_candidate_clear.is_error()) {
            dbgln("Unable to clear retained default session storage: {}", default_candidate_clear.error());
            return reject_clear(default_candidate_clear.release_error());
        }
        if (auto private_session = m_private_session.strong_ref()) {
            auto private_candidate_clear = private_session->session_store->clear_hibernation_candidate_storage_since(options.since);
            if (private_candidate_clear.is_error()) {
                dbgln("Unable to clear retained private session storage: {}", private_candidate_clear.error());
                return reject_clear(private_candidate_clear.release_error());
            }
        }

        // Candidate storage is durable, so clear it before changing any live or other selected data.
        CanonicalTraversable::clear_session_storage_items_accessed_since(options.since);
    }

    if (options.delete_cached_files == ClearBrowsingDataOptions::Delete::Yes) {
        promise = m_request_server_manager->clear_cache(options.since);

        // FIXME: Maybe we should forward the "since" parameter to the WebContent process, but the in-memory cache is
        //        transient anyways, so just assuming they were all accessed in the last hour is fine for now.
        ViewImplementation::for_each_view([](ViewImplementation& view) {
            // FIXME: This should be promoted from a debug request to a proper endpoint.
            view.debug_request("clear-cache"sv);
            return IterationDecision::Continue;
        });
    }

    if (options.delete_history == ClearBrowsingDataOptions::Delete::Yes) {
        m_default_session->history_store->remove_entries_accessed_since(options.since);
        if (auto result = m_default_session->session_store->remove_entries_accessed_since(options.since); result.is_error())
            dbgln("Unable to remove closed session entries: {}", result.error());
        if (auto private_session = m_private_session.strong_ref()) {
            if (auto result = private_session->session_store->remove_entries_accessed_since(options.since); result.is_error())
                dbgln("Unable to remove closed private session entries: {}", result.error());
        }
        did_change_history = true;
    }

    if (options.delete_download_history == ClearBrowsingDataOptions::Delete::Yes)
        m_file_downloader.remove_inactive_downloads_created_since(options.since);

    if (options.delete_site_data == ClearBrowsingDataOptions::Delete::Yes) {
        m_default_session->cookie_jar->expire_cookies_accessed_since(options.since);
        m_default_session->storage_jar->remove_items_accessed_since(options.since);
        m_default_session->hsts_store->remove_policies_observed_since(options.since);

        if (auto private_session = m_private_session.strong_ref()) {
            private_session->cookie_jar->expire_cookies_accessed_since(options.since);
            private_session->storage_jar->remove_items_accessed_since(options.since);
            private_session->hsts_store->remove_policies_observed_since(options.since);
        }
    }

    if (did_change_history)
        on_recently_closed_entries_changed();

    if (!promise) {
        promise = Core::Promise<Empty>::construct();

        Core::deferred_invoke([promise]() {
            promise->resolve({});
        });
    }

    return promise.release_nonnull();
}

void Application::initialize_actions()
{
    auto debug_request = [this](auto request) {
        return [this, request]() {
            if (auto view = active_web_view(); view.has_value())
                view->debug_request(request);
        };
    };

    auto check = [](auto& action, auto request) {
        return [&action, request]() {
            ViewImplementation::for_each_view([checked = action->checked(), request](ViewImplementation& view) {
                view.debug_request(request, checked ? "on"sv : "off"sv);
                return IterationDecision::Continue;
            });
        };
    };

    auto add_spoofed_value = [](auto& menu, auto name, auto value, auto& cached_value, auto request, auto notify_workers) {
        auto action = Action::create_checkable(name, ActionID::SpoofUserAgent, [value, &cached_value, request, notify_workers]() {
            cached_value = value;
            // Workers take no debug requests; the worker process manager hands the new value to every live worker.
            notify_workers();

            ViewImplementation::for_each_view([&](ViewImplementation& view) {
                view.debug_request(request, cached_value);
                view.debug_request("clear-cache"sv); // Clear the cache to ensure requests are re-done with the new value.
                return IterationDecision::Continue;
            });
        });

        action->set_checked(value == cached_value);
        menu->add_action(move(action));
    };

    m_reload_action = Action::create("Reload"sv, ActionID::Reload, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->reload();
    });
    m_reload_bypassing_cache_action = Action::create("Reload Without Cache"sv, ActionID::ReloadBypassingCache, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->reload(BypassCache::Yes);
    });

    m_undo_action = Action::create("Undo"sv, ActionID::Undo, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->undo();
    });
    m_redo_action = Action::create("Redo"sv, ActionID::Redo, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->redo();
    });
    update_editing_history_actions();
    m_copy_selection_action = Action::create("Copy"sv, ActionID::CopySelection, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->selected_text()->when_resolved([this](auto& text) {
                if (!text.is_empty())
                    insert_clipboard_entry({ "text/plain"_string, text });
            });
    });
    m_cut_selection_action = Action::create("Cut"sv, ActionID::CutSelection, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->cut_selected_text()->when_resolved([this](auto& text) {
                if (!text.is_empty())
                    insert_clipboard_entry({ "text/plain"_string, text });
            });
    });
    m_paste_action = Action::create("Paste"sv, ActionID::Paste, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->paste_from_clipboard();
    });
    m_select_all_action = Action::create("Select All"sv, ActionID::SelectAll, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->select_all();
    });

    m_open_about_page_action = Action::create("About Gribble"sv, ActionID::OpenAboutPage, [this]() {
        activate_or_open_tab_with_url(URL::about_version());
    });
    m_open_downloads_page_action = Action::create("Downloads"sv, ActionID::ViewDownloads, [this]() {
        activate_or_open_tab_with_url(URL::about_downloads());
    });
    m_open_settings_page_action = Action::create("Settings"sv, ActionID::OpenSettingsPage, [this]() {
        activate_or_open_tab_with_url(URL::about_settings());
    });

    m_zoom_in_action = Action::create("Zoom In"sv, ActionID::ZoomIn, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->zoom_in();
    });
    m_zoom_out_action = Action::create("Zoom Out"sv, ActionID::ZoomOut, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->zoom_out();
    });
    m_reset_zoom_action = Action::create("Reset Zoom"sv, ActionID::ResetZoom, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->reset_zoom();
    });

    m_zoom_menu = Menu::create_group("Zoom"sv);
    m_zoom_menu->add_action(zoom_in_action());
    m_zoom_menu->add_action(zoom_out_action());
    m_zoom_menu->add_action(reset_zoom_action());

    auto set_website_color_scheme = [this](auto color_scheme) {
        return [this, color_scheme]() {
            auto appearance = m_settings->appearance();
            appearance.website_color_scheme = color_scheme;
            m_settings->set_appearance(appearance);
        };
    };

    m_color_scheme_menu = Menu::create_group("Color Scheme"sv);
    m_color_scheme_menu->add_action(Action::create_checkable("Auto"sv, ActionID::PreferredColorScheme, set_website_color_scheme(ThemePreference::System)));
    m_color_scheme_menu->add_action(Action::create_checkable("Dark"sv, ActionID::PreferredColorScheme, set_website_color_scheme(ThemePreference::Dark)));
    m_color_scheme_menu->add_action(Action::create_checkable("Light"sv, ActionID::PreferredColorScheme, set_website_color_scheme(ThemePreference::Light)));
    update_website_color_scheme();

    auto set_contrast = [this](auto contrast) {
        return [this, contrast]() {
            m_contrast = contrast;

            ViewImplementation::for_each_view([&](ViewImplementation& view) {
                view.set_preferred_contrast(m_contrast);
                return IterationDecision::Continue;
            });
        };
    };

    m_contrast_menu = Menu::create_group("Contrast"sv);
    m_contrast_menu->add_action(Action::create_checkable("Auto"sv, ActionID::PreferredContrast, set_contrast(Web::CSS::PreferredContrast::Auto)));
    m_contrast_menu->add_action(Action::create_checkable("Less"sv, ActionID::PreferredContrast, set_contrast(Web::CSS::PreferredContrast::Less)));
    m_contrast_menu->add_action(Action::create_checkable("More"sv, ActionID::PreferredContrast, set_contrast(Web::CSS::PreferredContrast::More)));
    m_contrast_menu->add_action(Action::create_checkable("No Preference"sv, ActionID::PreferredContrast, set_contrast(Web::CSS::PreferredContrast::NoPreference)));
    m_contrast_menu->items().first().get<NonnullRefPtr<Action>>()->set_checked(true);

    auto set_motion = [this](auto motion) {
        return [this, motion]() {
            m_motion = motion;

            ViewImplementation::for_each_view([&](ViewImplementation& view) {
                view.set_preferred_motion(m_motion);
                return IterationDecision::Continue;
            });
        };
    };

    m_motion_menu = Menu::create_group("Motion"sv);
    m_motion_menu->add_action(Action::create_checkable("Auto"sv, ActionID::PreferredMotion, set_motion(Web::CSS::PreferredMotion::Auto)));
    m_motion_menu->add_action(Action::create_checkable("Reduce"sv, ActionID::PreferredMotion, set_motion(Web::CSS::PreferredMotion::Reduce)));
    m_motion_menu->add_action(Action::create_checkable("No Preference"sv, ActionID::PreferredMotion, set_motion(Web::CSS::PreferredMotion::NoPreference)));
    m_motion_menu->items().first().get<NonnullRefPtr<Action>>()->set_checked(true);

    m_toggle_vertical_tabs_expanded_action = Action::create("Toggle Vertical Tabs Expanded"sv, ActionID::ToggleVerticalTabsExpanded, [this]() {
        auto tab_settings = m_settings->tab_settings();
        tab_settings.vertical_tabs_expanded = !tab_settings.vertical_tabs_expanded;
        m_settings->set_tab_settings(tab_settings);
    });
    update_vertical_tabs_action();

    m_toggle_menu_bar_action = Action::create_checkable("Show Menu Bar"sv, ActionID::ToggleMenuBar, [this]() {
        auto appearance = m_settings->appearance();
        appearance.show_menu_bar = !appearance.show_menu_bar;
        m_settings->set_appearance(appearance);
    });
    m_toggle_menu_bar_action->set_checked(m_settings->appearance().show_menu_bar);

    m_bookmarks_menu = Menu::create("Bookmarks"sv);
    m_bookmarks_menu->add_action(Action::create("Manage Bookmarks"sv, ActionID::ManageBookmarks, [this]() {
        activate_or_open_tab_with_url(URL::about_bookmarks());
    }));

    auto add_show_bookmarks_bar_option = [&](auto name, auto value) {
        auto action = Action::create_checkable(name, ActionID::ShowBookmarksBar, [this, value]() {
            auto appearance = m_settings->appearance();
            appearance.show_bookmarks_bar = value;
            m_settings->set_appearance(appearance);
        });

        action->set_checked(m_settings->appearance().show_bookmarks_bar == value);
        m_show_bookmarks_bar_menu->add_action(action);
        return action;
    };

    m_show_bookmarks_bar_menu = Menu::create_group("Show Bookmarks Bar"sv);
    m_show_bookmarks_bar_always_action = add_show_bookmarks_bar_option("Always"sv, ShowBookmarksBar::Always);
    m_show_bookmarks_bar_never_action = add_show_bookmarks_bar_option("Never"sv, ShowBookmarksBar::Never);
    m_show_bookmarks_bar_on_hover_action = add_show_bookmarks_bar_option("Only When Hovering the Navigation Toolbar"sv, ShowBookmarksBar::OnHover);
    m_bookmarks_menu->add_submenu(*m_show_bookmarks_bar_menu);
    m_bookmarks_menu->add_separator();

    m_toggle_bookmark_action = Action::create("Toggle Bookmark"sv, ActionID::ToggleBookmark, [this]() {
        auto view = active_web_view();
        if (!view.has_value())
            return;

        toggle_bookmark_for_view(*view);
    });
    m_bookmarks_menu->add_action(*m_toggle_bookmark_action);
    update_bookmark_action_for_current_web_view();

    m_bookmarks_menu->add_action(Action::create("Bookmark All Tabs…"sv, ActionID::AddBookmarkAllTabs, [this]() {
        auto bookmarks = bookmarks_for_all_tabs_in_current_window();
        if (bookmarks.is_empty())
            return;

        auto default_title = MUST(UnixDateTime::now().to_string("Saved Tabs %Y-%m-%d"sv));
        display_add_bookmark_folder_dialog(default_title)
            ->when_resolved([this, bookmarks = move(bookmarks)](BookmarkDialogResult result) mutable {
                auto& folder = result.data.get<BookmarkItem::Folder>();
                auto folder_id = m_bookmark_store->add_folder(move(folder.title), result.target_folder_id);

                for (auto& bookmark : bookmarks)
                    m_bookmark_store->add_bookmark(move(bookmark.url), move(bookmark.title), move(bookmark.favicon_hash), folder_id);
            });
    }));

    m_toggle_bookmark_bar_action = Action::create_checkable("Show Bookmarks Bar"sv, ActionID::ToggleBookmarksBar, [this]() {
        auto appearance = m_settings->appearance();
        appearance.show_bookmarks_bar = appearance.show_bookmarks_bar == WebView::ShowBookmarksBar::Always
            ? WebView::ShowBookmarksBar::Never
            : WebView::ShowBookmarksBar::Always;
        m_settings->set_appearance(appearance);
    });
    m_toggle_bookmark_bar_action->set_checked(m_settings->appearance().show_bookmarks_bar == ShowBookmarksBar::Always);

    m_bookmarks_menu->add_separator();
    m_bookmarks_menu_static_size = m_bookmarks_menu->size();
    create_bookmark_menu_items();

    m_history_menu = Menu::create("History"sv);
    m_history_menu->add_action(Action::create("View History"sv, ActionID::ViewHistory, [this]() {
        activate_or_open_tab_with_url(URL::about_history());
    }));
    m_history_menu->add_separator();
    m_history_menu->add_action(Action::create("Clear Browsing Data"sv, ActionID::ClearBrowsingData, [this]() {
        auto url = URL::about_settings();
        url.set_fragment("clearBrowsingData"sv);
        activate_or_open_tab_with_url(url);
    }));

    m_inspect_menu = Menu::create("Inspect"sv);

    m_view_source_action = Action::create("View Page Source"sv, ActionID::ViewSource, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->get_source();
    });
    m_inspect_menu->add_action(*m_view_source_action);

    m_toggle_devtools_action = Action::create("Enable DevTools"sv, ActionID::ToggleDevTools, [this]() {
        if (auto result = toggle_devtools_enabled(); result.is_error())
            display_error_dialog(MUST(String::formatted("Unable to start DevTools: {}", result.error())));
    });
    m_inspect_menu->add_action(*m_toggle_devtools_action);

    m_report_website_issue_action = Action::create("Report Website Issue…"sv, ActionID::ReportWebsiteIssue, [this]() {
        if (auto view = active_web_view(); view.has_value())
            view->report_website_issue();
    });
    m_report_website_issue_action->set_enabled(false);

    m_debug_menu = Menu::create("Debug"sv);
    m_debug_menu->set_visible(m_settings->config_variable_as_bool(ConfigVariableID::ShowAdvancedDebugMenu));
    m_debug_menu->add_action(Action::create("Dump Session History Tree"sv, ActionID::DumpSessionHistoryTree, debug_request("dump-session-history"sv)));
    m_debug_menu->add_action(Action::create("Dump DOM Tree"sv, ActionID::DumpDOMTree, debug_request("dump-dom-tree"sv)));
    m_debug_menu->add_action(Action::create("Dump Layout Tree"sv, ActionID::DumpLayoutTree, debug_request("dump-layout-tree"sv)));
    m_debug_menu->add_action(Action::create("Dump Stacking Context Tree"sv, ActionID::DumpStackingContextTree, debug_request("dump-stacking-context-tree"sv)));
    m_debug_menu->add_action(Action::create("Dump Site Isolation Process Tree"sv, ActionID::DumpSiteIsolationProcessTree, debug_request("dump-site-isolation-process-tree"sv)));
    m_debug_menu->add_action(Action::create("Dump Display List"sv, ActionID::DumpDisplayList, debug_request("dump-display-list"sv)));
    m_debug_menu->add_action(Action::create("Dump Style Sheets"sv, ActionID::DumpStyleSheets, debug_request("dump-style-sheets"sv)));
    m_debug_menu->add_action(Action::create("Dump All Resolved Styles"sv, ActionID::DumpStyles, debug_request("dump-all-resolved-styles"sv)));
    m_debug_menu->add_action(Action::create("Dump CSS Errors"sv, ActionID::DumpCSSErrors, debug_request("dump-all-css-errors"sv)));
    m_debug_menu->add_action(Action::create("Dump Cookies"sv, ActionID::DumpCookies, [this]() { m_default_session->cookie_jar->dump_cookies(); }));
    m_debug_menu->add_action(Action::create("Dump Local Storage"sv, ActionID::DumpLocalStorage, debug_request("dump-local-storage"sv)));
    m_debug_menu->add_action(Action::create("Dump Session Storage"sv, ActionID::DumpSessionStorage, debug_request("dump-session-storage"sv)));
    m_debug_menu->add_action(Action::create("Dump GC Graph"sv, ActionID::DumpGCGraph, [this]() {
        if (auto view = active_web_view(); view.has_value()) {
            auto gc_graph_path = view->dump_gc_graph();
            if (gc_graph_path.is_error()) {
                warnln("\033[31;1mFailed to dump GC graph: {}\033[0m", gc_graph_path.error());
            } else {
                warnln("\033[33;1mDumped GC graph into {}\033[0m", gc_graph_path.value());
                if (auto source_dir = Core::Environment::get("LADYBIRD_SOURCE_DIR"sv); source_dir.has_value())
                    warnln("\033[33;1mGC graph explorer: file://{}/Meta/gc-heap-explorer.html?script=file://{}\033[0m", *source_dir, gc_graph_path.value());
            }
        }
    }));
    m_debug_menu->add_separator();

    m_show_line_box_borders_action = Action::create_checkable("Show Line Box Borders"sv, ActionID::ShowLineBoxBorders, check(m_show_line_box_borders_action, "set-line-box-borders"sv));
    m_debug_menu->add_action(*m_show_line_box_borders_action);

    m_show_caret_hit_test_debug_overlay_action = Action::create_checkable("Show Caret Hit Test Debug Overlay"sv, ActionID::ShowCaretHitTestDebugOverlay, check(m_show_caret_hit_test_debug_overlay_action, "set-caret-hit-test-debug-overlay"sv));
    m_debug_menu->add_action(*m_show_caret_hit_test_debug_overlay_action);
    m_debug_menu->add_separator();

    m_debug_menu->add_action(Action::create("Collect Garbage"sv, ActionID::CollectGarbage, debug_request("collect-garbage"sv)));
    m_debug_menu->add_action(Action::create("Crash Current Page"sv, ActionID::CrashCurrentPage, debug_request("crash-current-page"sv)));
    m_debug_menu->add_action(Action::create("Crash Compositor Process"sv, ActionID::CrashCompositorProcess, [this]() { crash_compositor_process(); }));
    m_debug_menu->add_separator();

    auto spoof_user_agent_menu = Menu::create_group("Spoof User Agent"sv);
    m_user_agent_string = m_web_content_options.user_agent_preset.has_value()
        ? *WebView::user_agents.get(*m_web_content_options.user_agent_preset)
        : Web::default_user_agent;

    auto notify_workers_of_user_agent = [this] { WorkerProcessManager::the().update_user_agent(user_agent_string()); };
    add_spoofed_value(spoof_user_agent_menu, "Disabled"sv, Web::default_user_agent, m_user_agent_string, "spoof-user-agent"sv, notify_workers_of_user_agent);
    for (auto const& user_agent : WebView::user_agents) {
        add_spoofed_value(spoof_user_agent_menu, user_agent.key, user_agent.value, m_user_agent_string, "spoof-user-agent"sv, notify_workers_of_user_agent);
    }

    auto navigator_compatibility_mode_menu = Menu::create_group("Navigator Compatibility Mode"sv);
    m_navigator_compatibility_mode = navigator_compatibility_mode_to_string(Web::default_navigator_compatibility_mode);

    auto notify_workers_of_navigator_compatibility_mode = [this] { WorkerProcessManager::the().update_navigator_compatibility_mode(navigator_compatibility_mode()); };
    auto add_navigator_compatibility_mode = [&](StringView name, Web::NavigatorCompatibilityMode mode) {
        add_spoofed_value(navigator_compatibility_mode_menu, name, navigator_compatibility_mode_to_string(mode), m_navigator_compatibility_mode, "navigator-compatibility-mode"sv, notify_workers_of_navigator_compatibility_mode);
    };
    add_navigator_compatibility_mode("Chrome"sv, Web::NavigatorCompatibilityMode::Chrome);
    add_navigator_compatibility_mode("Gecko"sv, Web::NavigatorCompatibilityMode::Gecko);
    add_navigator_compatibility_mode("WebKit"sv, Web::NavigatorCompatibilityMode::WebKit);

    m_debug_menu->add_submenu(move(spoof_user_agent_menu));
    m_debug_menu->add_submenu(move(navigator_compatibility_mode_menu));
    m_debug_menu->add_separator();

    m_enable_scripting_action = Action::create_checkable("Enable Scripting"sv, ActionID::EnableScripting, check(m_enable_scripting_action, "scripting"sv));
    m_enable_scripting_action->set_checked(m_browser_options.disable_scripting == WebView::DisableScripting::No);
    m_debug_menu->add_action(*m_enable_scripting_action);

    m_block_pop_ups_action = Action::create_checkable("Block Pop-ups"sv, ActionID::BlockPopUps, check(m_block_pop_ups_action, "block-pop-ups"sv));
    m_block_pop_ups_action->set_checked(m_browser_options.allow_popups == AllowPopups::No);
    m_debug_menu->add_action(*m_block_pop_ups_action);

    create_platform_actions();
}

bool Application::blocks_pop_ups() const
{
    return m_block_pop_ups_action->checked();
}

// The options every page hosting the tab's document runs with.
void Application::apply_view_options(Badge<ViewImplementation>, ViewImplementation& view, WebContentPage& page)
{
    view.set_preferred_color_scheme(m_color_scheme);
    view.set_preferred_contrast(m_contrast);
    view.set_preferred_motion(m_motion);

    apply_content_blocking_policy(page);

    page.async_debug_request("set-line-box-borders"sv, m_show_line_box_borders_action->checked() ? "on"sv : "off"sv);
    page.async_debug_request("set-caret-hit-test-debug-overlay"sv, m_show_caret_hit_test_debug_overlay_action->checked() ? "on"sv : "off"sv);
    page.async_debug_request("scripting"sv, m_enable_scripting_action->checked() ? "on"sv : "off"sv);
    page.async_debug_request("block-pop-ups"sv, m_block_pop_ups_action->checked() ? "on"sv : "off"sv);
    page.async_debug_request("spoof-user-agent"sv, m_user_agent_string);
    page.async_debug_request("navigator-compatibility-mode"sv, m_navigator_compatibility_mode);
}

void Application::languages_changed(Badge<ApplicationSettingsObserver>)
{
    WorkerProcessManager::the().update_preferred_languages(m_settings->languages());
}

String Application::user_agent_string() const
{
    return MUST(String::from_utf8(m_user_agent_string));
}

Web::NavigatorCompatibilityMode Application::navigator_compatibility_mode() const
{
    return navigator_compatibility_mode_from_string(m_navigator_compatibility_mode).value_or(Web::default_navigator_compatibility_mode);
}

void Application::update_vertical_tabs_action()
{
    auto const& settings = m_settings->tab_settings();
    m_toggle_vertical_tabs_expanded_action->set_visible(settings.vertical_tabs_enabled);
    m_toggle_vertical_tabs_expanded_action->set_engaged(settings.vertical_tabs_expanded);
    m_toggle_vertical_tabs_expanded_action->set_tooltip(settings.vertical_tabs_expanded ? "Hide Sidebar"sv : "Show Sidebar"sv);
}

static Web::CSS::PreferredColorScheme preferred_color_scheme_for(ThemePreference preference)
{
    switch (preference) {
    case ThemePreference::System:
        return Web::CSS::PreferredColorScheme::Auto;
    case ThemePreference::Light:
        return Web::CSS::PreferredColorScheme::Light;
    case ThemePreference::Dark:
        return Web::CSS::PreferredColorScheme::Dark;
    }
    VERIFY_NOT_REACHED();
}

Web::CSS::PreferredColorScheme Application::interface_color_scheme() const
{
    return preferred_color_scheme_for(m_settings->appearance().interface_theme);
}

void Application::update_website_color_scheme()
{
    auto preference = m_settings->appearance().website_color_scheme;
    auto actions = m_color_scheme_menu->items();
    auto action_index = preference == ThemePreference::System ? 0 : preference == ThemePreference::Dark ? 1
                                                                                                        : 2;
    actions[action_index].get<NonnullRefPtr<Action>>()->set_checked(true);

    auto color_scheme = preferred_color_scheme_for(preference);
    if (color_scheme == m_color_scheme)
        return;
    m_color_scheme = color_scheme;

    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        view.set_preferred_color_scheme(m_color_scheme);
        return IterationDecision::Continue;
    });
}

void Application::appearance_changed(Badge<ApplicationSettingsObserver>)
{
    m_toggle_menu_bar_action->set_checked(m_settings->appearance().show_menu_bar);
    m_toggle_bookmark_bar_action->set_checked(m_settings->appearance().show_bookmarks_bar == ShowBookmarksBar::Always);
    update_website_color_scheme();

    switch (m_settings->appearance().show_bookmarks_bar) {
    case ShowBookmarksBar::Always:
        m_show_bookmarks_bar_always_action->set_checked(true);
        break;
    case ShowBookmarksBar::Never:
        m_show_bookmarks_bar_never_action->set_checked(true);
        break;
    case ShowBookmarksBar::OnHover:
        m_show_bookmarks_bar_on_hover_action->set_checked(true);
        break;
    }
}

void Application::tab_settings_changed(Badge<ApplicationSettingsObserver>)
{
    update_vertical_tabs_action();
    update_tabs_display();
}

void Application::background_networking_settings_changed(Badge<ApplicationSettingsObserver>)
{
    if (!m_settings->automatic_filter_list_updates_allowed()) {
        m_pending_content_blocker_list_updates.remove_all_matching([](auto const& update) { return update.trigger == ContentBlockerListUpdateTrigger::Automatic; });
        if (m_active_content_blocker_list_update.has_value() && m_active_content_blocker_list_update->trigger == ContentBlockerListUpdateTrigger::Automatic)
            cancel_current_content_blocker_list_update();
        return;
    }

    start_content_blocker_list_update(ContentBlockerListUpdateTrigger::Automatic);
}

bool Application::content_blocking_enabled() const
{
    return m_browser_options.enable_content_blocker == EnableContentBlocker::Yes && m_settings->content_blocker_enabled();
}

bool Application::has_content_blocking_rules() const
{
    return (m_content_blocker_list_buffer.has_value() && m_content_blocker_list_buffer->size() > 0)
        || (m_dynamic_content_blocking_rules_buffer.has_value() && m_dynamic_content_blocking_rules_buffer->size() > 0);
}

bool Application::has_content_blocking_rules(BrowsingSession const& session) const
{
    auto const& effective_dynamic_rules = session.effective_dynamic_blocking_rules_buffer();
    return has_content_blocking_rules()
        || (effective_dynamic_rules.has_value() && effective_dynamic_rules->size() > 0);
}

u64 Application::allocate_content_blocker_snapshot_revision()
{
    VERIFY(m_next_content_blocker_snapshot_revision < NumericLimits<u64>::max());
    return ++m_next_content_blocker_snapshot_revision;
}

u64 Application::ensure_content_blocker_snapshot_revision(BrowsingSession& session)
{
    if (session.content_blocking_policy_revision() == 0)
        session.set_content_blocking_policy_revision(allocate_content_blocker_snapshot_revision());
    return session.content_blocking_policy_revision();
}

Vector<RefPtr<BrowsingSession>> Application::active_browsing_sessions()
{
    Vector<RefPtr<BrowsingSession>> sessions;
    if (m_default_session)
        sessions.append(m_default_session);
    if (auto private_session = m_private_session.strong_ref(); private_session && (!m_default_session || private_session.ptr() != m_default_session.ptr()))
        sessions.append(move(private_session));
    return sessions;
}

void Application::advance_content_blocker_snapshot_revisions_for_all_sessions()
{
    for (auto& session : active_browsing_sessions())
        session->set_content_blocking_policy_revision(allocate_content_blocker_snapshot_revision());
}

void Application::install_pending_dynamic_rule_rebase()
{
    if (!m_pending_session_dynamic_rule_rebase.has_value())
        return;
    for (auto& prepared : *m_pending_session_dynamic_rule_rebase)
        prepared.session->commit_effective_dynamic_blocking_rules_buffer(move(prepared.effective_buffer), allocate_content_blocker_snapshot_revision());
    m_pending_session_dynamic_rule_rebase.clear();
}

Core::AnonymousBuffer const& Application::dynamic_content_blocking_rules_buffer_for_session(BrowsingSession const& session) const
{
    if (session.effective_dynamic_blocking_rules_buffer().has_value())
        return *session.effective_dynamic_blocking_rules_buffer();
    VERIFY(m_dynamic_content_blocking_rules_buffer.has_value());
    return *m_dynamic_content_blocking_rules_buffer;
}

ErrorOr<void> Application::set_dynamic_content_blocking_rules(String rules)
{
    if (rules == m_settings->dynamic_content_blocking_rules())
        return {};

    Web::DynamicContentBlockingRules validator;
    auto imported = TRY(validator.replace_rules(rules));
    if (!imported.diagnostics.is_empty())
        return Error::from_string_literal("Dynamic rules contain an invalid line");
    auto staged_base_buffer = TRY(create_dynamic_content_blocking_rules_buffer(rules));

    Vector<PreparedSessionDynamicRuleRebase> prepared_sessions;
    for (auto& session : active_browsing_sessions()) {
        Optional<Core::AnonymousBuffer> effective_buffer;
        if (!session->temporary_dynamic_blocking_rules().is_empty()) {
            auto effective_rules = TRY(session->effective_dynamic_blocking_rules(rules));
            auto buffer = TRY(create_dynamic_content_blocking_rules_buffer(effective_rules));
            effective_buffer = move(buffer);
        }
        TRY(prepared_sessions.try_append({
            .session = NonnullRefPtr<BrowsingSession>(*session),
            .effective_buffer = move(effective_buffer),
        }));
    }

    m_pending_session_dynamic_rule_rebase = move(prepared_sessions);
    m_pending_dynamic_rule_base_buffer = move(staged_base_buffer);
    auto update = m_settings->set_dynamic_content_blocking_rules(move(rules));
    if (update.is_error()) {
        m_pending_session_dynamic_rule_rebase.clear();
        m_pending_dynamic_rule_base_buffer.clear();
        return update.release_error();
    }
    VERIFY(!m_pending_session_dynamic_rule_rebase.has_value());
    return {};
}

ErrorOr<void> Application::apply_temporary_dynamic_blocking_rule_change(BrowsingSession& session, BrowsingSession::PreparedTemporaryDynamicBlockingRuleChange&& prepared)
{
    if (prepared.session_id != session.session_id())
        return Error::from_string_literal("Temporary dynamic rule change belongs to another session");
    if (!prepared.did_change)
        return session.commit_temporary_dynamic_blocking_rule_change(move(prepared), {}, session.content_blocking_policy_revision());

    Core::AnonymousBuffer effective_buffer;
    if (!prepared.rules.is_empty())
        effective_buffer = TRY(create_dynamic_content_blocking_rules_buffer(prepared.effective_rules));
    auto revision = allocate_content_blocker_snapshot_revision();
    TRY(session.commit_temporary_dynamic_blocking_rule_change(move(prepared), move(effective_buffer), revision));

    WebContentClient::for_each_client([&](WebContentClient& client) {
        if (&client.session() == &session)
            send_content_blocker_snapshot(client, true);
        return IterationDecision::Continue;
    });
    WorkerProcessManager::the().update_content_blocking_policy(session, true);
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (&view.session() == &session)
            view.notify_content_blocking_changed();
        return IterationDecision::Continue;
    });
    return {};
}

ContentBlockerSnapshotSyncState Application::content_blocker_snapshot_sync_state(BrowsingSession& session) const
{
    auto aggregate = ContentBlockerSnapshotSyncState::Current;
    WebContentClient::for_each_client([&](WebContentClient& client) {
        bool hosts_session = false;
        client.for_each_page([&](WebContentPage& page) {
            if (&page.view().session() == &session)
                hosts_session = true;
            return IterationDecision::Continue;
        });
        if (!hosts_session)
            return IterationDecision::Continue;

        auto child_state = client.content_blocker_snapshot_tracker().sync_state(session.content_blocking_policy_revision(), client.has_enabled_content_blocking_log(), m_settings->content_blocker_social_embed_tag_mask());
        if (child_state == ContentBlockerSnapshotSyncState::Degraded) {
            aggregate = child_state;
            return IterationDecision::Break;
        }
        if (child_state == ContentBlockerSnapshotSyncState::Updating)
            aggregate = child_state;
        return IterationDecision::Continue;
    });
    auto worker_state = WorkerProcessManager::the().content_blocking_policy_sync_state(session);
    if (worker_state == ContentBlockerSnapshotSyncState::Degraded)
        return worker_state;
    if (worker_state == ContentBlockerSnapshotSyncState::Updating)
        aggregate = worker_state;
    return aggregate;
}

ContentBlockerProceduralCosmeticStatus Application::content_blocker_procedural_cosmetic_status(BrowsingSession& session) const
{
    bool found_client = false;
    bool has_unknown = false;
    bool has_updating = false;
    bool has_unavailable = false;

    WebContentClient::for_each_client([&](WebContentClient& client) {
        bool hosts_session = false;
        client.for_each_page([&](WebContentPage& page) {
            if (&page.view().session() == &session)
                hosts_session = true;
            return IterationDecision::Continue;
        });
        if (!hosts_session)
            return IterationDecision::Continue;

        found_client = true;
        switch (client.content_blocker_snapshot_tracker().procedural_cosmetic_status(session.content_blocking_policy_revision())) {
        case ContentBlockerProceduralCosmeticStatus::Unknown:
            has_unknown = true;
            break;
        case ContentBlockerProceduralCosmeticStatus::Updating:
            has_updating = true;
            break;
        case ContentBlockerProceduralCosmeticStatus::Unavailable:
            has_unavailable = true;
            break;
        case ContentBlockerProceduralCosmeticStatus::Available:
            break;
        }
        return IterationDecision::Continue;
    });

    if (!found_client)
        return ContentBlockerProceduralCosmeticStatus::Unknown;
    if (has_updating)
        return ContentBlockerProceduralCosmeticStatus::Updating;
    if (has_unknown)
        return ContentBlockerProceduralCosmeticStatus::Unknown;
    if (has_unavailable)
        return ContentBlockerProceduralCosmeticStatus::Unavailable;
    return ContentBlockerProceduralCosmeticStatus::Available;
}

void Application::apply_content_blocking_policy(WebContentPage& page)
{
    auto disabled_sites = m_settings->content_blocker_disabled_sites().values();
    auto& session = page.view().session();
    refresh_content_blocker_debug_attribution(page.client());
    page.async_set_content_blocking_policy(content_blocking_enabled(), disabled_sites, session.content_blocking_log().enabled(), session.content_blocking_log_capture_epoch(), session.content_blocking_statistics_epoch());
}

void Application::send_content_blocker_snapshot(WebContentClient& client, bool force)
{
    if (!m_content_blocker_list_buffer.has_value() || !m_content_blocker_resource_pack_buffer.has_value() || !m_dynamic_content_blocking_rules_buffer.has_value())
        return;

    auto debug_attribution = client.has_enabled_content_blocking_log();
    auto active_tag_mask = m_settings->content_blocker_social_embed_tag_mask();
    auto& session = client.session();
    auto policy_revision = ensure_content_blocker_snapshot_revision(session);
    auto snapshot = client.begin_content_blocker_snapshot(policy_revision, debug_attribution, active_tag_mask, force);
    if (!snapshot.has_value())
        return;

    client.async_set_content_blockers(snapshot->request_id, snapshot->policy_revision, *m_content_blocker_list_buffer, *m_content_blocker_resource_pack_buffer, dynamic_content_blocking_rules_buffer_for_session(session), snapshot->debug_attribution, snapshot->active_tag_mask);
}

void Application::did_set_content_blocker_snapshot(WebContentClient& client, ContentBlockerSnapshotAcknowledgement acknowledgement, u64, u64, bool accepted, u64 applied_revision, bool applied_debug_attribution, u64, u8 applied_tag_mask, String error)
{
    if (acknowledgement == ContentBlockerSnapshotTracker::Acknowledgement::Superseded) {
        send_content_blocker_snapshot(client, true);
        return;
    }

    if (acknowledgement == ContentBlockerSnapshotTracker::Acknowledgement::Applied
        && accepted && applied_revision == client.session().content_blocking_policy_revision()
        && applied_debug_attribution == client.has_enabled_content_blocking_log()
        && applied_tag_mask == m_settings->content_blocker_social_embed_tag_mask())
        return;

    if (client.reserve_content_blocker_snapshot_retry()) {
        client.schedule_content_blocker_snapshot_retry();
        return;
    }
    if (error.is_empty())
        warnln("Unable to synchronize content blocker policy with WebContent child {} after bounded retries", client.child_id());
    else
        warnln("Unable to synchronize content blocker policy with WebContent child {} after bounded retries: {}", client.child_id(), error);
}

void Application::content_blocker_snapshot_timed_out(WebContentClient& client, u64 request_id)
{
    if (!client.expire_content_blocker_snapshot(request_id))
        return;
    if (client.reserve_content_blocker_snapshot_retry()) {
        client.schedule_content_blocker_snapshot_retry();
        return;
    }
    warnln("Timed out synchronizing content blocker policy with WebContent child {} after bounded retries", client.child_id());
}

void Application::retry_content_blocker_snapshot(WebContentClient& client)
{
    send_content_blocker_snapshot(client, true);
}

void Application::refresh_content_blocker_debug_attribution(WebContentClient& client)
{
    send_content_blocker_snapshot(client, false);
}

void Application::refresh_content_blocker_debug_attribution(BrowsingSession& session)
{
    WebContentClient::for_each_client([&](WebContentClient& client) {
        bool hosts_session = &client.session() == &session;
        client.for_each_page([&](WebContentPage& page) {
            if (&page.view().session() == &session)
                hosts_session = true;
            return IterationDecision::Continue;
        });
        if (hosts_session)
            refresh_content_blocker_debug_attribution(client);
        return IterationDecision::Continue;
    });
}

void Application::content_blocker_settings_changed(Badge<ApplicationSettingsObserver>)
{
    if (m_committing_content_blocker_list_candidate)
        return;
    VERIFY(m_content_blocker_policy_revision < NumericLimits<u64>::max());
    ++m_content_blocker_policy_revision;
    advance_content_blocker_snapshot_revisions_for_all_sessions();
    if (m_active_content_blocker_list_update.has_value()) {
        auto list = m_settings->content_blocker_list(m_active_content_blocker_list_update->identifier);
        if (!list.has_value() || !list->enabled)
            cancel_current_content_blocker_list_update();
    }
    m_pending_content_blocker_list_updates.remove_all_matching([&](auto const& update) {
        auto list = m_settings->content_blocker_list(update.identifier);
        return !list.has_value() || !list->enabled;
    });
    apply_content_blocker_settings();
}

void Application::apply_content_blocker_settings()
{
    rebuild_content_blocker_list_paths();
    bool rules_changed = false;

    if (auto result = load_content_blocker_lists(); result.is_error())
        warnln("Unable to apply content blocker settings: {}", result.error());
    else
        rules_changed = result.release_value();

    bool dynamic_rules_changed = false;
    if (m_pending_dynamic_rule_base_buffer.has_value()) {
        auto buffer = m_pending_dynamic_rule_base_buffer.release_value();
        dynamic_rules_changed = !m_dynamic_content_blocking_rules_buffer.has_value() || m_dynamic_content_blocking_rules_buffer->bytes() != buffer.bytes();
        m_dynamic_content_blocking_rules_buffer = move(buffer);
    } else {
        if (auto updated_buffer = create_dynamic_content_blocking_rules_buffer(m_settings->dynamic_content_blocking_rules()); updated_buffer.is_error()) {
            warnln("Unable to apply dynamic content blocking rules: {}", updated_buffer.error());
        } else {
            auto buffer = updated_buffer.release_value();
            dynamic_rules_changed = !m_dynamic_content_blocking_rules_buffer.has_value() || m_dynamic_content_blocking_rules_buffer->bytes() != buffer.bytes();
            if (dynamic_rules_changed)
                m_dynamic_content_blocking_rules_buffer = move(buffer);
        }
    }

    if (m_pending_session_dynamic_rule_rebase.has_value()) {
        install_pending_dynamic_rule_rebase();
        m_pending_dynamic_rule_base_buffer.clear();
    } else {
        for (auto& session : active_browsing_sessions()) {
            if (dynamic_rules_changed && !session->temporary_dynamic_blocking_rules().is_empty()) {
                auto effective_rules = session->effective_dynamic_blocking_rules(m_settings->dynamic_content_blocking_rules());
                if (effective_rules.is_error()) {
                    warnln("Unable to rebase temporary dynamic rules for browsing session {}: {}", session->session_id(), effective_rules.error());
                    session->mark_content_blocking_policy_degraded(session->content_blocking_policy_revision());
                } else if (auto buffer = create_dynamic_content_blocking_rules_buffer(effective_rules.value()); buffer.is_error()) {
                    warnln("Unable to allocate rebased temporary dynamic rule policy for browsing session {}: {}", session->session_id(), buffer.error());
                    session->mark_content_blocking_policy_degraded(session->content_blocking_policy_revision());
                } else {
                    session->commit_effective_dynamic_blocking_rules_buffer(buffer.release_value(), allocate_content_blocker_snapshot_revision());
                }
            } else {
                session->set_content_blocking_policy_revision(allocate_content_blocker_snapshot_revision());
            }
        }
    }

    if (!m_content_blocker_list_buffer.has_value()) {
        if (auto empty_buffer = Core::AnonymousBuffer::create_with_size(0); empty_buffer.is_error())
            warnln("Unable to create empty static content blocker snapshot: {}", empty_buffer.error());
        else {
            m_content_blocker_list_buffer = empty_buffer.release_value();
            rules_changed = true;
        }
    }

    auto enabled = content_blocking_enabled();
    auto disabled_sites = m_settings->content_blocker_disabled_sites().values();

    WebContentClient::for_each_client([&](WebContentClient& client) {
        client.for_each_page([&](WebContentPage& page) {
            auto& session = page.view().session();
            client.async_set_content_blocking_policy(page.id(), enabled, disabled_sites, session.content_blocking_log().enabled(), session.content_blocking_log_capture_epoch(), session.content_blocking_statistics_epoch());
            return IterationDecision::Continue;
        });
        send_content_blocker_snapshot(client, rules_changed || dynamic_rules_changed);
        return IterationDecision::Continue;
    });
    auto active_tag_mask = m_settings->content_blocker_social_embed_tag_mask();
    bool tag_mask_changed_for_workers = !m_last_content_blocker_tag_mask_sent_to_workers.has_value() || *m_last_content_blocker_tag_mask_sent_to_workers != active_tag_mask;
    WorkerProcessManager::the().update_content_blocking_policy(rules_changed || dynamic_rules_changed || tag_mask_changed_for_workers, m_content_blocker_policy_revision);
    m_last_content_blocker_tag_mask_sent_to_workers = active_tag_mask;
    ViewImplementation::for_each_view([](ViewImplementation& view) {
        view.notify_content_blocking_changed();
        return IterationDecision::Continue;
    });
}

bool Application::send_content_blocking_policy_to_worker(WebWorkerClient& worker, u64 request_id, u64 policy_revision, bool include_rule_buffers) const
{
    if (!m_content_blocker_list_buffer.has_value() || !m_content_blocker_resource_pack_buffer.has_value() || !m_dynamic_content_blocking_rules_buffer.has_value())
        return false;

    auto session = worker.session();
    if (!session || session->content_blocking_policy_revision() != policy_revision)
        return false;
    auto disabled_sites = m_settings->content_blocker_disabled_sites().values();
    worker.async_set_content_blocking_policy(request_id, policy_revision, include_rule_buffers, *m_content_blocker_list_buffer, *m_content_blocker_resource_pack_buffer, dynamic_content_blocking_rules_buffer_for_session(*session), content_blocking_enabled(), move(disabled_sites), m_settings->content_blocker_social_embed_tag_mask());
    return true;
}

bool Application::content_blocker_list_update_in_progress() const
{
    return m_active_content_blocker_list_update.has_value() || !m_pending_content_blocker_list_updates.is_empty()
        || (m_pending_content_blocker_list_candidate.has_value() && m_pending_content_blocker_list_candidate->local_import);
}

void Application::update_content_blocker_lists(Badge<SettingsUI>)
{
    start_content_blocker_list_update(ContentBlockerListUpdateTrigger::UserInitiated);
}

void Application::download_content_blocker_list_if_needed(Badge<Application, SettingsUI>, StringView identifier)
{
    if (content_blocker_list_last_updated_at(identifier).has_value())
        return;
    start_content_blocker_list_update(ContentBlockerListUpdateTrigger::UserInitiated, identifier);
}

void Application::update_bookmark_action_for_current_web_view()
{
    auto view = active_web_view();
    auto is_bookmarked = view.has_value() && m_bookmark_store->is_bookmarked(view->url());

    m_toggle_bookmark_action->set_text(is_bookmarked ? "Remove Bookmark"sv : "Add Bookmark"sv);
    m_toggle_bookmark_action->set_engaged(is_bookmarked);
}

// The shared actions that depend on the page follow the active view, whichever tab or window made it the active one.
void Application::update_actions_for_active_web_view()
{
    update_bookmark_action_for_current_web_view();
    update_editing_history_actions();
    update_report_website_issue_action();
}

void Application::bookmarks_changed(Badge<ApplicationBookmarkStoreObserver>)
{
    if (m_autocomplete_service)
        m_autocomplete_service->update_bookmarks(autocomplete_bookmark_snapshot(*m_bookmark_store));
    m_bookmarks_menu->shrink(m_bookmarks_menu_static_size);
    create_bookmark_menu_items();
    rebuild_bookmarks_menu();
}

void Application::toggle_bookmark_for_view(ViewImplementation& view)
{
    if (auto bookmark = m_bookmark_store->find_bookmark_by_url(view.url()); bookmark.has_value()) {
        m_bookmark_store->remove_item(bookmark->id);
        return;
    }

    display_add_bookmark_dialog()
        ->when_resolved([this](BookmarkDialogResult result) {
            auto& bookmark = result.data.get<BookmarkItem::Bookmark>();
            m_bookmark_store->add_bookmark(move(bookmark.url), move(bookmark.title), move(bookmark.favicon_hash), result.target_folder_id);
        });
}

void Application::set_spell_checker(OwnPtr<SpellChecker> spell_checker)
{
    m_spell_checker = move(spell_checker);
}

ErrorOr<NonnullRawPtr<Core::GeolocationProvider>> Application::ensure_geolocation_provider()
{
    if (!m_geolocation_provider)
        m_geolocation_provider = TRY(Core::GeolocationProvider::create());

    return NonnullRawPtr { *m_geolocation_provider };
}

static Core::GeolocationError geolocation_provider_unavailable_error(Error const& error)
{
    return { Core::GeolocationError::Type::PositionUnavailable, MUST(String::from_utf8(error.string_literal())) };
}

ErrorOr<Core::GeolocationProvider::RequestId, Core::GeolocationError> Application::request_geolocation_position(Core::GeolocationProvider::SuccessCallback on_success, Core::GeolocationProvider::ErrorCallback on_error)
{
    auto provider = ensure_geolocation_provider();
    if (provider.is_error())
        return geolocation_provider_unavailable_error(provider.error());

    return provider.value()->request_current_position(move(on_success), move(on_error));
}

void Application::cancel_geolocation_position_request(Core::GeolocationProvider::RequestId request_id)
{
    if (!m_geolocation_provider)
        return;

    m_geolocation_provider->cancel_current_position_request(request_id);
}

ErrorOr<Core::GeolocationProvider::WatchId, Core::GeolocationError> Application::start_watching_geolocation_position(Core::GeolocationProvider::SuccessCallback on_success, Core::GeolocationProvider::ErrorCallback on_error)
{
    auto provider = ensure_geolocation_provider();
    if (provider.is_error())
        return geolocation_provider_unavailable_error(provider.error());

    return provider.value()->start_watching_position(move(on_success), move(on_error));
}

void Application::stop_watching_geolocation_position(Core::GeolocationProvider::WatchId watch_id)
{
    if (!m_geolocation_provider)
        return;

    m_geolocation_provider->stop_watching_position(watch_id);
}

void Application::create_bookmark_menu_items(Optional<MenuData> data)
{
    auto const& [menu, items, target_folder_id] = data.ensure([&]() -> MenuData {
        return {
            .menu = *m_bookmarks_menu,
            .items = m_bookmark_store->root_items(),
            .target_folder_id = {},
        };
    });

    for (auto const& item : items) {
        item.data.visit(
            [&](BookmarkItem::Bookmark const& bookmark) {
                auto action = Action::create(bookmark.title.value_or({}), ActionID::BookmarkItem, [this, url = bookmark.url]() {
                    if (auto view = active_web_view(); view.has_value())
                        view->load_from_user_input(url);
                    else
                        open_url_in_new_tab(url, Web::HTML::ActivateTab::Yes);
                });

                action->set_png_icon(bookmark.favicon_hash.has_value()
                        ? default_session().favicon_store->favicon_png(*bookmark.favicon_hash)
                        : OptionalNone {});
                action->set_tooltip(bookmark.url.serialize());

                action->add_property("id"sv, item.id);
                action->add_property("type"sv, "bookmark"_string);
                if (target_folder_id.has_value()) {
                    action->add_property("target_folder_id"sv, *target_folder_id);
                    action->add_property("parent_folder_id"sv, *target_folder_id);
                }

                menu.add_action(move(action));
            },
            [&](BookmarkItem::Folder const& folder) {
                auto submenu = folder.title.has_value()
                    ? Menu::create_group(*folder.title)
                    : Menu::create_group("(no title)"sv);

                // Keep the stack commands at the top so large folders do not
                // require scrolling past every bookmark before reaching them.
                submenu->add_separator();
                auto open_foreground = Action::create("Open Folder as Stack in Foreground"sv, ActionID::OpenBookmarkFolderAsStackForeground, [this, folder_id = item.id]() {
                    open_bookmark_folder_as_stack(folder_id, BookmarkFolderStackOpenMode::Foreground);
                });
                open_foreground->add_property("target_folder_id"sv, item.id);
                submenu->add_action(move(open_foreground));
                auto open_background = Action::create("Open Folder as Stack in Background"sv, ActionID::OpenBookmarkFolderAsStackBackground, [this, folder_id = item.id]() {
                    open_bookmark_folder_as_stack(folder_id, BookmarkFolderStackOpenMode::Background);
                });
                open_background->add_property("target_folder_id"sv, item.id);
                submenu->add_action(move(open_background));
                submenu->add_separator();

                create_bookmark_menu_items(MenuData {
                    .menu = submenu,
                    .items = folder.children,
                    .target_folder_id = item.id,
                });

                // A folder's menu ends with a way to open every bookmark in it at once.
                size_t bookmark_count = 0;
                for (auto const& child : folder.children)
                    bookmark_count += child.is_bookmark() ? 1 : 0;
                if (bookmark_count > 0) {
                    submenu->add_separator();
                    submenu->add_action(Action::create(MUST(String::formatted("Open All in Tabs ({})", bookmark_count)), ActionID::OpenAllBookmarksInTabs, [this, folder_id = item.id]() {
                        open_bookmark_folder_in_new_tabs(folder_id);
                    }));
                }

                submenu->add_property("id"sv, item.id);
                submenu->add_property("type"sv, "folder"_string);
                submenu->add_property("target_folder_id"sv, item.id);
                if (target_folder_id.has_value())
                    submenu->add_property("parent_folder_id"sv, *target_folder_id);

                submenu->set_render_group_icon(true);
                menu.add_submenu(move(submenu));
            });
    }
}

Vector<BookmarkItem::Bookmark> Application::bookmarks_for_all_tabs_in_current_window() const
{
    Vector<WebView::BookmarkItem::Bookmark> bookmarks;

    for (auto& view : active_window_web_views()) {
        bookmarks.append(WebView::BookmarkItem::Bookmark {
            .url = view.url(),
            .title = view.title().is_empty() ? Optional<String> {} : view.title().to_utf8(),
            .favicon_hash = view.favicon_hash(),
        });
    }

    return bookmarks;
}

template<typename T>
static NonnullRefPtr<T> create_unsupported_rejection()
{
    auto promise = T::construct();
    promise->reject(Error::from_errno(ENOTSUP));
    return promise;
}

NonnullRefPtr<Application::BookmarkPromise> Application::display_add_bookmark_dialog(Optional<String const&>) const
{
    return create_unsupported_rejection<BookmarkPromise>();
}

NonnullRefPtr<Application::BookmarkPromise> Application::display_edit_bookmark_dialog(BookmarkItem const&, Optional<String const&>) const
{
    return create_unsupported_rejection<BookmarkPromise>();
}

NonnullRefPtr<Application::BookmarkPromise> Application::display_add_bookmark_folder_dialog(Optional<String const&>, Optional<String const&>) const
{
    return create_unsupported_rejection<BookmarkPromise>();
}

NonnullRefPtr<Application::BookmarkPromise> Application::display_edit_bookmark_folder_dialog(BookmarkItem const&, Optional<String const&>) const
{
    return create_unsupported_rejection<BookmarkPromise>();
}

ErrorOr<void> Application::toggle_devtools_enabled()
{
    if (m_devtools) {
        m_devtools_client.clear();
        m_devtools.clear();
        on_devtools_disabled();
    } else {
        TRY(launch_devtools_server());
    }

    return {};
}

void Application::on_devtools_enabled() const
{
    m_toggle_devtools_action->set_text("Disable DevTools"sv);
}

void Application::on_devtools_disabled() const
{
    m_toggle_devtools_action->set_text("Enable DevTools"sv);
}

void Application::refresh_tab_list()
{
    if (!m_devtools)
        return;
    m_devtools->refresh_tab_list();
}

Optional<Core::TimeZoneWatcher&> Application::time_zone_watcher()
{
    if (m_time_zone_watcher != nullptr)
        return *m_time_zone_watcher;
    return {};
}

Vector<DevTools::TabDescription> Application::tab_list() const
{
    Vector<DevTools::TabDescription> tabs;

    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (!view.owner_view_id().has_value())
            tabs.empend(view.view_id(), view.title().to_utf8(), view.url().to_string());
        return IterationDecision::Continue;
    });

    return tabs;
}

Vector<DevTools::CSSProperty> Application::css_property_list() const
{
    Vector<DevTools::CSSProperty> property_list;

    for (auto const& entry : Web::CSS::property_list()) {
        DevTools::CSSProperty property;
        property.name = MUST(String::from_utf8(entry.name));
        property.is_inherited = entry.is_inherited;
        property_list.append(move(property));
    }

    return property_list;
}

void Application::reload_tab(DevTools::TabDescription const& description, bool) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->reload();
}

void Application::navigate_tab(DevTools::TabDescription const& description, String const& url) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    auto parsed_url = sanitize_url(url, Application::settings().search_engine_settings().engine);
    if (!parsed_url.has_value())
        return;

    view->load(*parsed_url);
}

void Application::traverse_the_history_by_delta(DevTools::TabDescription const& description, int delta) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->traverse_the_history_by_delta(delta);
}

Vector<HTTP::Cookie::Cookie> Application::cookies(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return {};

    return view->session().cookie_jar->get_all_cookies();
}

ErrorOr<void> Application::set_cookie(DevTools::TabDescription const& description, Optional<HTTP::Cookie::Cookie> old_cookie, HTTP::Cookie::Cookie cookie) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return Error::from_string_literal("Unable to locate tab");

    auto url = URL::Parser::basic_parse(description.url);
    if (!url.has_value())
        return Error::from_string_literal("Unable to parse tab URL");

    Optional<CookieStorageKey> old_key;
    if (old_cookie.has_value())
        old_key = CookieStorageKey { old_cookie->name, old_cookie->domain, old_cookie->host_only, old_cookie->path, old_cookie->partition_key };

    TRY(view->session().cookie_jar->set_cookie_from_devtools(*url, move(old_key), move(cookie)));
    return {};
}

void Application::delete_cookies(DevTools::TabDescription const& description, Vector<HTTP::Cookie::Cookie> cookies) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    for (auto const& cookie : cookies)
        view->session().cookie_jar->delete_cookie({ cookie.name, cookie.domain, cookie.host_only, cookie.path, cookie.partition_key });
}

void Application::listen_for_host_cookie_changes(DevTools::TabDescription const& description, OnHostCookieChange on_host_cookie_change) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->listen_for_host_cookie_changes(move(on_host_cookie_change));
}

void Application::stop_listening_for_host_cookie_changes(DevTools::TabDescription const& description) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->stop_listening_for_host_cookie_changes();
}

static ErrorOr<Optional<String>> storage_set_result_to_error_or_old_value(StorageSetResult result)
{
    if (result.has<StorageOperationError>())
        return Error::from_string_literal("Unable to store more than the storage quota");

    auto old_value = result.get<Optional<Utf16String>>();
    if (!old_value.has_value())
        return Optional<String> {};
    return old_value->to_utf8();
}

void Application::inspect_storage(DevTools::TabDescription const& description, Web::StorageAPI::StorageEndpointType storage_endpoint, OnStorageItemsReceived on_complete) const
{
    static u64 next_request_id = 0;

    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    auto request_id = next_request_id++;
    view->on_received_storage_items.set(request_id, move(on_complete));
    view->inspect_storage(storage_endpoint, request_id);
}

// The jar a tab's storage of this kind lives in: session storage belongs to the tab's traversable, local storage to
// its browsing session. Every DevTools edit goes through the jar, like every other write, so the pages mirroring the
// bottle hear of it the same way.
static ErrorOr<StorageJar*> storage_jar_for_devtools(ViewImplementation& view, Web::StorageAPI::StorageEndpointType storage_endpoint)
{
    if (storage_endpoint == Web::StorageAPI::StorageEndpointType::SessionStorage) {
        if (!view.has_traversable())
            return Error::from_string_literal("Unable to locate session storage");
        return &view.traversable().session_storage();
    }
    return view.session().storage_jar.ptr();
}

// The bottle the pages of a DevTools storage host keep their storage in: the host names an origin, and the key is
// that origin's, the way every page names it.
static ErrorOr<String> storage_key_for_devtools_host(String const& host)
{
    auto storage_key = DevTools::storage_key_for_host(host);
    if (!storage_key.has_value())
        return Error::from_string_literal("Storage host is not available");
    return storage_key.release_value();
}

// Persistent normal-session candidates are keyed by the browser-owned session tab ID. Purge them before
// touching the live traversable jar so a later wake cannot restore the deleted item. Deliberate transient
// modes (including private sessions) retain their existing live DevTools behavior.
static ErrorOr<void> mutate_retained_session_storage_for_devtools(ViewImplementation& view, Web::StorageAPI::StorageEndpointType storage_endpoint, String const& storage_key, Utf16String const* item_key = nullptr)
{
    if (storage_endpoint != Web::StorageAPI::StorageEndpointType::SessionStorage)
        return {};

    auto& browsing_session = view.session();
    if (!browsing_session.session_store)
        return Error::from_string_literal("Unable to locate session storage store");

    auto& store = *browsing_session.session_store;
    if (!store.is_persistent()) {
        if (browsing_session.is_private() == IsPrivate::No && Application::the().session_store_fallback_due_to_error())
            return Error::from_string_literal("Unable to clear retained session storage because persistent session storage is unavailable");
        return {};
    }

    auto tab_id = view.session_tab_id();
    if (!tab_id.has_value() || *tab_id <= 0)
        return Error::from_string_literal("Unable to locate the persistent session tab for retained storage");

    if (item_key)
        TRY(store.remove_hibernation_candidate_storage_item(*tab_id, storage_key, *item_key));
    else
        TRY(store.clear_hibernation_candidate_storage_key(*tab_id, storage_key));
    return {};
}

ErrorOr<Optional<String>> Application::set_storage_item(DevTools::TabDescription const& description, Web::StorageAPI::StorageEndpointType storage_endpoint, String const& host, String const& key, String const& value) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return Error::from_string_literal("Unable to locate tab");

    auto* storage_jar = TRY(storage_jar_for_devtools(*view, storage_endpoint));
    auto storage_key = TRY(storage_key_for_devtools_host(host));
    return TRY(storage_set_result_to_error_or_old_value(storage_jar->set_item(storage_endpoint, storage_key, Utf16String::from_utf8(key), Utf16String::from_utf8(value))));
}

ErrorOr<Optional<String>> Application::remove_storage_item(DevTools::TabDescription const& description, Web::StorageAPI::StorageEndpointType storage_endpoint, String const& host, String const& key) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return Error::from_string_literal("Unable to locate tab");

    auto* storage_jar = TRY(storage_jar_for_devtools(*view, storage_endpoint));
    auto storage_key = TRY(storage_key_for_devtools_host(host));
    auto key_utf16 = Utf16String::from_utf8(key);
    TRY(mutate_retained_session_storage_for_devtools(*view, storage_endpoint, storage_key, &key_utf16));
    auto old_value = storage_jar->get_item(storage_endpoint, storage_key, key_utf16);
    if (!old_value.has_value())
        return Optional<String> {};

    storage_jar->remove_item(storage_endpoint, storage_key, key_utf16);
    return old_value->to_utf8();
}

ErrorOr<void> Application::clear_storage(DevTools::TabDescription const& description, Web::StorageAPI::StorageEndpointType storage_endpoint, String const& host) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return Error::from_string_literal("Unable to locate tab");

    auto* storage_jar = TRY(storage_jar_for_devtools(*view, storage_endpoint));
    auto storage_key = TRY(storage_key_for_devtools_host(host));
    TRY(mutate_retained_session_storage_for_devtools(*view, storage_endpoint, storage_key));
    storage_jar->clear_storage_key(storage_endpoint, storage_key);
    return {};
}

u64 Application::add_storage_change_listener(DevTools::TabDescription const& description, OnStorageChange on_storage_change) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        return view->add_storage_change_listener(move(on_storage_change));
    return 0;
}

void Application::remove_storage_change_listener(DevTools::TabDescription const& description, u64 listener_id) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->remove_storage_change_listener(listener_id);
}

void Application::inspect_indexed_database_storage(DevTools::TabDescription const& description, OnIndexedDBInspectionComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->inspect_indexed_database_storage(move(on_complete));
}

void Application::inspect_indexed_database_objects(DevTools::TabDescription const& description, String const& host, Optional<JsonArray> names, JsonObject options, OnIndexedDBInspectionComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->inspect_indexed_database_objects(host, move(names), move(options), move(on_complete));
}

void Application::update_report_website_issue_action()
{
    auto view = active_web_view();
    m_report_website_issue_action->set_enabled(view.has_value() && view->can_report_website_issue());
}

void Application::update_editing_history_actions()
{
    auto view = active_web_view();
    m_undo_action->set_enabled(view.has_value() && view->can_undo());
    m_redo_action->set_enabled(view.has_value() && view->can_redo());
}

void Application::delete_indexed_database(DevTools::TabDescription const& description, String const& host, String const& name, OnIndexedDBInspectionComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->delete_indexed_database(host, name, move(on_complete));
}

void Application::clear_indexed_database_object_store(DevTools::TabDescription const& description, String const& host, String const& name, OnIndexedDBInspectionComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->clear_indexed_database_object_store(host, name, move(on_complete));
}

void Application::delete_indexed_database_record(DevTools::TabDescription const& description, String const& host, String const& name, OnIndexedDBInspectionComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->delete_indexed_database_record(host, name, move(on_complete));
}

u64 Application::add_indexed_database_change_listener(DevTools::TabDescription const& description, OnIndexedDatabaseChange on_indexed_database_change) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        return view->add_indexed_database_change_listener(move(on_indexed_database_change));
    return 0;
}

void Application::remove_indexed_database_change_listener(DevTools::TabDescription const& description, u64 listener_id) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->remove_indexed_database_change_listener(listener_id);
}

void Application::inspect_tab(DevTools::TabDescription const& description, OnTabInspectionComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_received_dom_tree = [&view = *view, on_complete = move(on_complete)](JsonObject dom_tree) {
        view.on_received_dom_tree = nullptr;
        on_complete(move(dom_tree));
    };

    view->inspect_dom_tree();
}

void Application::inspect_accessibility_tree(DevTools::TabDescription const& description, OnAccessibilityTreeInspectionComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_received_accessibility_tree = [&view = *view, on_complete = move(on_complete)](JsonObject accessibility_tree) {
        view.on_received_accessibility_tree = nullptr;
        on_complete(move(accessibility_tree));
    };

    view->inspect_accessibility_tree();
}

void Application::listen_for_dom_properties(DevTools::TabDescription const& description, OnDOMNodePropertiesReceived on_dom_node_properties_received) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_received_dom_node_properties = move(on_dom_node_properties_received);
}

void Application::stop_listening_for_dom_properties(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_received_dom_node_properties = nullptr;
}

void Application::inspect_dom_node(DevTools::TabDescription const& description, DOMNodeProperties::Type property_type, Web::UniqueNodeID node_id, Optional<Web::CSS::PseudoElement> pseudo_element, JsonObject options) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->inspect_dom_node(node_id, property_type, pseudo_element, JsonValue { move(options) });
}

void Application::inspect_grid_layouts(DevTools::TabDescription const& description, Web::UniqueNodeID root_node_id, OnGridLayoutsReceived on_grid_layouts_received) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_grid_layouts_received({});
        return;
    }

    view->on_received_grid_layouts = [&view = *view, on_grid_layouts_received = move(on_grid_layouts_received)](JsonArray grid_layouts) {
        view.on_received_grid_layouts = nullptr;
        on_grid_layouts_received(move(grid_layouts));
    };

    view->inspect_grid_layouts(root_node_id);
}

void Application::inspect_current_grid(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, OnCurrentGridReceived on_current_grid_received) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_current_grid_received({});
        return;
    }

    view->on_received_current_grid = [&view = *view, on_current_grid_received = move(on_current_grid_received)](Optional<JsonObject> grid_layout) {
        view.on_received_current_grid = nullptr;
        on_current_grid_received(move(grid_layout));
    };

    view->inspect_current_grid(node_id);
}

void Application::inspect_current_flexbox(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, bool only_look_at_parents, OnCurrentFlexboxReceived on_current_flexbox_received) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_current_flexbox_received({});
        return;
    }

    view->on_received_current_flexbox = [&view = *view, on_current_flexbox_received = move(on_current_flexbox_received)](Optional<JsonObject> flexbox_layout) {
        view.on_received_current_flexbox = nullptr;
        on_current_flexbox_received(move(flexbox_layout));
    };

    view->inspect_current_flexbox(node_id, only_look_at_parents);
}

void Application::clear_inspected_dom_node(DevTools::TabDescription const& description) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->clear_inspected_dom_node();
}

void Application::start_node_picker(DevTools::TabDescription const& description, OnNodePickerEvent on_node_picker_event) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->start_node_picker(move(on_node_picker_event));
}

void Application::stop_node_picker(DevTools::TabDescription const& description) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->stop_node_picker();
}

void Application::clear_node_picker(DevTools::TabDescription const& description) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->clear_node_picker();
}

void Application::highlight_dom_node(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, Optional<Web::CSS::PseudoElement> pseudo_element) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->highlight_dom_node(node_id, pseudo_element);
}

void Application::clear_highlighted_dom_node(DevTools::TabDescription const& description) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->clear_highlighted_dom_node();
}

void Application::highlight_flexbox(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, JsonValue options) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->highlight_flexbox(node_id, move(options));
}

void Application::clear_flexbox_highlight(DevTools::TabDescription const& description, Web::UniqueNodeID node_id) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->clear_flexbox_highlight(node_id);
}

void Application::highlight_grid(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, JsonValue options) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->highlight_grid(node_id, move(options));
}

void Application::clear_grid_highlight(DevTools::TabDescription const& description, Web::UniqueNodeID node_id) const
{
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value())
        view->clear_grid_highlight(node_id);
}

void Application::listen_for_dom_mutations(DevTools::TabDescription const& description, OnDOMMutationReceived on_dom_mutation_received) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_dom_mutation_received = move(on_dom_mutation_received);
    view->set_listen_for_dom_mutations(true);
}

void Application::stop_listening_for_dom_mutations(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_dom_mutation_received = nullptr;
    view->set_listen_for_dom_mutations(false);
}

template<typename Edit>
static void edit_dom_node(DevTools::TabDescription const& description, Application::OnDOMNodeEditComplete on_complete, Edit&& edit)
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_finished_editing_dom_node = [&view = *view, on_complete = move(on_complete)](auto node_id) {
        view.on_finished_editing_dom_node = nullptr;

        if (node_id.has_value())
            on_complete(*node_id);
        else
            on_complete(Error::from_string_literal("Unable to find DOM node to edit"));
    };

    edit(*view);
}

void Application::get_dom_node_inner_html(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, OnDOMNodeHTMLReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_received_dom_node_html = [&view = *view, on_complete = move(on_complete)](auto html) {
        view.on_received_dom_node_html = nullptr;
        on_complete(html);
    };

    view->get_dom_node_inner_html(node_id);
}

void Application::get_dom_node_outer_html(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, OnDOMNodeHTMLReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_received_dom_node_html = [&view = *view, on_complete = move(on_complete)](auto html) {
        view.on_received_dom_node_html = nullptr;
        on_complete(html);
    };

    view->get_dom_node_outer_html(node_id);
}

void Application::set_dom_node_outer_html(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, String const& value, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.set_dom_node_outer_html(node_id, value);
    });
}

void Application::set_dom_node_text(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, String const& value, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.set_dom_node_text(node_id, value);
    });
}

void Application::set_dom_node_tag(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, Utf16FlyString const& value, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.set_dom_node_tag(node_id, value);
    });
}

void Application::add_dom_node_attributes(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, ReadonlySpan<Attribute> replacement_attributes, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.add_dom_node_attributes(node_id, replacement_attributes);
    });
}

void Application::replace_dom_node_attribute(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, Utf16FlyString const& name, ReadonlySpan<Attribute> replacement_attributes, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.replace_dom_node_attribute(node_id, name, replacement_attributes);
    });
}

void Application::create_child_element(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.create_child_element(node_id);
    });
}

void Application::insert_dom_node_before(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, Web::UniqueNodeID parent_node_id, Optional<Web::UniqueNodeID> sibling_node_id, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.insert_dom_node_before(node_id, parent_node_id, sibling_node_id);
    });
}

void Application::clone_dom_node(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.clone_dom_node(node_id);
    });
}

void Application::remove_dom_node(DevTools::TabDescription const& description, Web::UniqueNodeID node_id, OnDOMNodeEditComplete on_complete) const
{
    edit_dom_node(description, move(on_complete), [&](auto& view) {
        view.remove_dom_node(node_id);
    });
}

void Application::retrieve_style_sheets(DevTools::TabDescription const& description, OnStyleSheetsReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_received_style_sheet_list = [&view = *view, on_complete = move(on_complete)](Vector<Web::CSS::StyleSheetIdentifier> style_sheets) {
        view.on_received_style_sheet_list = nullptr;
        on_complete(move(style_sheets));
    };

    view->list_style_sheets();
}

void Application::retrieve_style_sheet_source(DevTools::TabDescription const& description, Web::CSS::StyleSheetIdentifier const& style_sheet) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->request_style_sheet_source(style_sheet);
}

void Application::listen_for_style_sheet_sources(DevTools::TabDescription const& description, OnStyleSheetSourceReceived on_style_sheet_source_received) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_received_style_sheet_source = [&view = *view, on_style_sheet_source_received = move(on_style_sheet_source_received)](auto const& style_sheet, auto const&, auto const& source) {
        on_style_sheet_source_received(style_sheet, source);
    };
}

void Application::stop_listening_for_style_sheet_sources(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_received_style_sheet_source = nullptr;
}

void Application::retrieve_sources(DevTools::TabDescription const& description, OnSourcesReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->retrieve_devtools_sources(move(on_complete));
}

void Application::retrieve_source(DevTools::TabDescription const& description, Web::HTML::ScriptRegistryIdentifier source_id, OnSourceReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_received_devtools_source.set(source_id, [on_complete = move(on_complete)](Optional<Web::HTML::ScriptRegistryContent> source) {
        if (!source.has_value()) {
            on_complete(Error::from_string_literal("Unable to locate source"));
            return;
        }

        on_complete(source.release_value());
    });

    view->request_devtools_source(source_id);
}

void Application::listen_for_sources(DevTools::TabDescription const& description, OnSourceAvailable on_source_available) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_devtools_source_available = [on_source_available = move(on_source_available)](Web::HTML::ScriptRegistryDescription source) {
        on_source_available(move(source));
    };
}

void Application::stop_listening_for_sources(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_devtools_source_available = nullptr;
}

void Application::attach_debugger(DevTools::TabDescription const& description, OnDebuggerPaused on_paused, OnDebuggerResumed on_resumed) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;
    view->attach_debugger(move(on_paused), move(on_resumed));
}

void Application::configure_debugger(DevTools::TabDescription const& description, DebuggerConfiguration configuration) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;
    view->configure_debugger(configuration);
}

void Application::detach_debugger(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;
    view->detach_debugger();
}

void Application::interrupt_debugger(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;
    view->interrupt_debugger();
}

void Application::resume_debugger(DevTools::TabDescription const& description, DebuggerResumeMode mode) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;
    view->resume_debugger(mode);
}

void Application::update_debugger_blackboxing(DevTools::TabDescription const& description, Utf16String url, Vector<DebuggerBlackboxRange> ranges, DebuggerBlackboxingOperation operation) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;
    view->update_debugger_blackboxing(move(url), move(ranges), operation);
}

void Application::retrieve_debugger_environments(DevTools::TabDescription const& description, u64 frame_id, OnDebuggerEnvironmentsReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }
    view->retrieve_debugger_environments(frame_id, move(on_complete));
}

void Application::evaluate_javascript_in_debugger_frame(DevTools::TabDescription const& description, u64 frame_id, String const& source_text, OnDebuggerEvaluationComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete("Unable to locate tab"_string);
        return;
    }
    view->evaluate_javascript_in_debugger_frame(frame_id, source_text, move(on_complete));
}

void Application::retrieve_debugger_object_properties(DevTools::TabDescription const& description, u64 object_id, OnDebuggerObjectPropertiesReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete("Unable to locate tab"_string);
        return;
    }
    view->retrieve_debugger_object_properties(object_id, move(on_complete));
}

void Application::set_debugger_breakpoint(DevTools::TabDescription const& description, DebuggerBreakpointLocation location, DebuggerBreakpointOptions options, OnDebuggerBreakpointOperationComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }
    view->set_debugger_breakpoint(move(location), move(options), move(on_complete));
}

void Application::remove_debugger_breakpoint(DevTools::TabDescription const& description, DebuggerBreakpointLocation location, OnDebuggerBreakpointOperationComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }
    view->remove_debugger_breakpoint(move(location), move(on_complete));
}

void Application::retrieve_debugger_source_positions(DevTools::TabDescription const& description, Web::HTML::ScriptRegistryIdentifier source_id, OnDebuggerSourcePositionsReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }
    view->retrieve_debugger_source_positions(source_id, move(on_complete));
}

void Application::resolve_dom_node_url(DevTools::TabDescription const& description, Optional<Web::UniqueNodeID> node_id, String const& url, OnResolvedURLReceived on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(url);
        return;
    }

    view->resolve_dom_node_url(node_id, url, move(on_complete));
}

void Application::evaluate_javascript(DevTools::TabDescription const& description, String const& script, OnScriptEvaluationComplete on_complete) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value()) {
        on_complete(Error::from_string_literal("Unable to locate tab"));
        return;
    }

    view->on_received_js_console_result = [&view = *view, on_complete = move(on_complete)](JsonValue result) {
        view.on_received_js_console_result = nullptr;
        on_complete(move(result));
    };

    view->js_console_input(script);
}

void Application::listen_for_console_messages(DevTools::TabDescription const& description, OnConsoleMessage on_console_message) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_console_message = move(on_console_message);
}

void Application::stop_listening_for_console_messages(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_console_message = nullptr;
}

void Application::listen_for_network_events(DevTools::TabDescription const& description, OnNetworkRequestStarted on_request_started, OnNetworkResponseHeadersReceived on_response_headers, OnNetworkResponseBodyReceived on_response_body, OnNetworkRequestFinished on_request_finished) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_network_request_started = [on_request_started = move(on_request_started)](u64 request_id, URL::URL const& url, ByteString const& method, Vector<HTTP::Header> const& headers, ByteBuffer request_body, Optional<String> initiator_type, String referrer_policy, bool is_navigation_request, Web::Fetch::Infrastructure::RequestPriority priority) {
        on_request_started({
            .request_id = request_id,
            .url = url.to_string(),
            .method = MUST(String::from_byte_string(method)),
            .start_time = UnixDateTime::now(),
            .request_headers = headers,
            .request_body = move(request_body),
            .initiator_type = move(initiator_type),
            .referrer_policy = move(referrer_policy),
            .is_navigation_request = is_navigation_request,
            .priority = priority,
        });
    };

    view->on_network_response_headers_received = [on_response_headers = move(on_response_headers)](u64 request_id, u32 status_code, Optional<String> const& reason_phrase, Vector<HTTP::Header> const& headers, Requests::CacheState cache_state) {
        on_response_headers({ request_id, status_code, reason_phrase, headers, cache_state });
    };

    view->on_network_response_body_received = [on_response_body = move(on_response_body)](u64 request_id, ByteBuffer data) {
        on_response_body(request_id, move(data));
    };

    view->on_network_request_finished = [on_request_finished = move(on_request_finished)](u64 request_id, u64 body_size, Requests::RequestTimingInfo const& timing_info, Optional<Requests::NetworkError> const& network_error) {
        on_request_finished({ request_id, body_size, timing_info, network_error });
    };
}

void Application::stop_listening_for_network_events(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->on_network_request_started = nullptr;
    view->on_network_response_headers_received = nullptr;
    view->on_network_response_body_received = nullptr;
    view->on_network_request_finished = nullptr;
}

void Application::listen_for_navigation_events(DevTools::TabDescription const& description, OnNavigationStarted on_started, OnNavigationFinished on_finished) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    ViewImplementation::NavigationListener listener;
    listener.on_load_start = [on_started = move(on_started)](URL::URL const& url) {
        on_started(url.to_string());
    };
    listener.on_load_finish = [view_id = view->view_id(), on_finished = move(on_finished)](URL::URL const& url) {
        auto view = ViewImplementation::find_view_by_id(view_id);
        if (!view.has_value())
            return;
        on_finished(url.to_string(), view->title().to_well_formed_utf8());
    };

    auto listener_id = view->add_navigation_listener(move(listener));
    m_navigation_listener_ids.set(description.id, listener_id);
}

void Application::stop_listening_for_navigation_events(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    if (auto listener_id = m_navigation_listener_ids.get(description.id); listener_id.has_value()) {
        view->remove_navigation_listener(listener_id.value());
        m_navigation_listener_ids.remove(description.id);
    }
}

void Application::did_connect_devtools_client(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->did_connect_devtools_client();
}

void Application::did_disconnect_devtools_client(DevTools::TabDescription const& description) const
{
    auto view = ViewImplementation::find_view_by_id(description.id);
    if (!view.has_value())
        return;

    view->did_disconnect_devtools_client();
}

void Application::did_close_devtools_connection()
{
    m_devtools_client.clear();
}

}
