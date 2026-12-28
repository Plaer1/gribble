/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include "PageServer.h"
#include "ReportServer.h"
#include <AK/LexicalPath.h>
#include <AK/Random.h>
#include <AK/RefCounted.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibGfx/SystemTheme.h>
#include <LibHTTP/Cache/CacheMode.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibHTTP/Cookie/ParsedCookie.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibRequests/RequestControlClient.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/HelperProcess.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/NavigationLoader.h>
#include <LibWebView/PartitionedRequestServerClient.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/ProcessSnapshot.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/RequestServerSiteBindings.h>
#include <LibWebView/Settings.h>
#include <LibWebView/TabPerformanceMonitor.h>
#include <LibWebView/UIRequestSession.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WorkerAgentManager.h>



namespace {

struct ResponseHeaderObservation : public RefCounted<ResponseHeaderObservation> {
    Optional<u32> status;
};

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions&) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        browser_options.allow_popups = WebView::AllowPopups::Yes;
    }
};

class DownloadDialogApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(DownloadDialogApplication)

public:
    using Test::HeadlessApplication::HeadlessApplication;

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode.clear();
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }

    virtual NonnullRefPtr<Core::Promise<ByteString>> ask_user_for_download_path(ByteString const&) const override { return path; }
    virtual void display_error_dialog(StringView message) const override { error = MUST(String::from_utf8(message)); }

    NonnullRefPtr<Core::Promise<ByteString>> path = Core::Promise<ByteString>::construct();
    mutable String error;
};

// Connects a new RequestServer client the way the UI process does for its helpers, and asks RequestServer which ID
// it gave the client. The clients stay connected until the test ends, as RequestServer reuses the IDs of closed ones.
Vector<NonnullRefPtr<Requests::RequestClient>> s_clients;

int client_id_of(Requests::RequestClient& client)
{
    return client.request_server_client_id();
}

int connect_request_server_client(WebView::BrowsingSession& session)
{
    auto connection = MUST(WebView::connect_new_request_server_client(session, RequestServer::SiteBinding::Bound));
    s_clients.append(MUST(connection.end.connect<Requests::RequestClient>(connection.client_id)));
    return connection.client_id;
}

NonnullRefPtr<Requests::RequestClient> connect_renderer_client(WebView::HeadlessWebView& view)
{
    auto& stub = static_cast<WebContentClientStub&>(view.page().client());
    auto connection = stub.did_lose_request_server_connection({});
    auto client = MUST(connection.take_end()->connect<Requests::RequestClient>(connection.client_id()));
    s_clients.append(client);
    return client;
}

static NonnullRefPtr<WebView::NavigationLoader> navigation_loader_with_response(URL::URL const& request_url, URL::URL const& response_url, int client_id, u64 request_id)
{
    Web::HTML::NavigationPopulationRequest request {};
    request.history_entry.url = request_url;
    auto loader = WebView::NavigationLoader::create(move(request));
    auto response = Web::Fetch::Infrastructure::Response::create();
    response->url_list().append(response_url);
    WebView::NavigationParams params {
        .request = {},
        .response = move(response),
        .response_body = Web::HTML::NavigationResponseBodyHandle {
            .request_server_client_id = client_id,
            .request_server_request_id = request_id,
            .request_server_top_level_site = {},
            .devtools_request_id = {},
        },
        .fetch_timing_info = {},
        .coop_enforcement_result = { .url = response_url, .origin = response_url.origin(), .opener_policy = {} },
        .reserved_environment = {},
        .origin = response_url.origin(),
        .policy_container = Web::HTML::PolicyContainer::create(),
        .opener_policy = {},
        .about_base_url = {},
    };
    loader->did_finish_navigation_params_creation({ .navigation_params = move(params) }, {});
    return loader;
}

// Loads a page that a link covers, and chooses to save the link from its context menu.
void save_link_as(WebView::HeadlessWebView& view)
{
    view.load_html(R"(<!DOCTYPE html>
        <a href="https://example.test/file" style="position: fixed; inset: 0">file</a>
        <script>document.title = "loaded";</script>)"sv);
    VERIFY(Test::spin_until([&] { return view.title() == "loaded"sv; }));

    Optional<WebView::ContextMenuRequest> menu;
    view.on_request_context_menu = [&](WebView::ContextMenuRequest const& request) { menu = request; };
    for (auto type : { Web::MouseEvent::Type::MouseDown, Web::MouseEvent::Type::MouseUp }) {
        view.enqueue_input_event(Web::MouseEvent {
            .type = type,
            .position = { 50, 50 },
            .screen_position = { 50, 50 },
            .button = Web::UIEvents::MouseButton::Secondary,
            .buttons = type == Web::MouseEvent::Type::MouseDown ? Web::UIEvents::MouseButton::Secondary : Web::UIEvents::MouseButton::None,
            .browser_data = nullptr,
        });
    }
    VERIFY(Test::spin_until([&] { return menu.has_value(); }));
    view.on_request_context_menu = nullptr;
    view.do_context_menu_navigation_action(menu->id, WebView::ContextMenuNavigationTarget::Link, WebView::ContextMenuNavigationAction::SaveAs);
}

}

TEST_CASE(accepting_a_save_dialog_after_the_private_session_ends_reports_cancellation)
{
    Test::HeadlessTestEnvironment environment { "TestPrivateDownloadDialog"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DownloadDialogApplication>());
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
    {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
        save_link_as(*view);
    }
    Core::EventLoop::current().spin_until([] { return !WebView::Application::private_session_if_open(); });
    auto next_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    app->path->resolve(LexicalPath::join(environment.directory(), "file"sv).string());
    EXPECT_EQ(app->error, "The download was canceled because the private browsing session ended."sv);
    EXPECT(app->file_downloader().downloads_of_session(WebView::IsPrivate::Yes).is_empty());
}

TEST_CASE(resetting_private_browsing_cancels_a_save_dialog_even_if_its_view_is_still_open)
{
    Test::HeadlessTestEnvironment environment { "TestResetPrivateDownloadDialog"sv };
    auto app = TRY_OR_FAIL(environment.create_application<DownloadDialogApplication>());
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
    auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    save_link_as(*view);
    app->reset_private_browsing_session();
    auto next_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    app->path->resolve(LexicalPath::join(environment.directory(), "file"sv).string());
    EXPECT_EQ(app->error, "The download was canceled because the private browsing session ended."sv);
    EXPECT(app->file_downloader().downloads_of_session(WebView::IsPrivate::Yes).is_empty());
}

TEST_CASE(request_server_snapshots_report_session_privacy)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerSnapshots"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());

    auto& manager = WebView::Application::request_server_manager();
    auto& regular_session = WebView::Application::default_session();
    auto private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto site = "https://example.com"_utf16;
    (void)TRY_OR_FAIL(manager.instance_for_site(regular_session, site));
    (void)TRY_OR_FAIL(manager.instance_for_site(*private_session, site));
    (void)TRY_OR_FAIL(manager.browser_instance(*private_session));

    auto snapshots = WebView::process_snapshots(WebView::Application::process_manager());
    auto site_url = URL::Parser::basic_parse(site);
    auto has_request_server = [&](Optional<URL::URL> const& url, WebView::IsPrivate is_private) {
        auto match = snapshots.first_matching([&](auto const& snapshot) {
            return snapshot.type == WebView::ProcessType::RequestServer && snapshot.site_url == url && snapshot.is_private == is_private;
        });
        return match.has_value();
    };
    for (auto is_private : { WebView::IsPrivate::No, WebView::IsPrivate::Yes }) {
        EXPECT(has_request_server(site_url, is_private));
        EXPECT(has_request_server({}, is_private));
    }
}

TEST_CASE(request_servers_retire_when_the_private_session_ends)
{
    Test::HeadlessTestEnvironment environment { "TestPrivateSessionLifetime"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto& manager = WebView::Application::request_server_manager();
    auto regular = TRY_OR_FAIL(manager.browser_instance(WebView::Application::default_session()));

    RefPtr<WebView::BrowsingSession> session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto session_id = session->id();
    WebView::UIRequestSession ui_request(WebView::IsPrivate::Yes);
    (void)TRY_OR_FAIL(ui_request.client());
    auto browser = TRY_OR_FAIL(manager.browser_instance(*session));
    auto site = TRY_OR_FAIL(manager.instance_for_site(*session, "https://example.com"_utf16));
    EXPECT_EQ(WebView::Application::session_for_new_view(WebView::IsPrivate::Yes)->id(), session_id);

    session = nullptr;
    EXPECT(!WebView::Application::private_session_if_open());
    EXPECT(browser->is_retired());
    EXPECT(site->is_retired());
    EXPECT(!regular->is_retired());
    auto next_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    EXPECT_NE(next_session->id(), session_id);
    EXPECT(ui_request.client().is_error());
}

TEST_CASE(retiring_a_private_session_settles_pending_requests)
{
    Test::HeadlessTestEnvironment environment { "TestPrivateSessionRetirement"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto& manager = WebView::Application::request_server_manager();
    RefPtr<WebView::BrowsingSession> session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto instance = TRY_OR_FAIL(manager.browser_instance(*session));

    bool received = false;
    Test::PageServer server([&](StringView) -> Test::PageResponse {
        received = true;
        return { .hold = true };
    });
    auto request = instance->ui_client().start_request("GET"sv, server.url("127.0.0.1"sv, "/"sv), HTTP::Cookie::SameSiteContext::same_site());
    VERIFY(request);
    bool finished = false;
    request->set_buffered_request_finished_callback([&](auto, auto const&, auto const& error, auto const&...) {
        EXPECT(error.has_value());
        finished = true;
    });
    Core::EventLoop::current().spin_until([&] { return received; });

    auto estimate = manager.estimate_cache_size_accessed_since(UnixDateTime::earliest());
    auto clear = manager.clear_cache(UnixDateTime::earliest());
    session = nullptr;
    EXPECT(!instance->control_client().is_open());
    Core::EventLoop::current().spin_until([&] { return finished && estimate->is_resolved() && clear->is_resolved(); });
    EXPECT(!instance->ui_client().is_open());
}

TEST_CASE(a_request_server_uses_the_cookies_of_its_own_clients_alone)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerCookies"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto& manager = WebView::Application::request_server_manager();
    auto& session = WebView::Application::default_session();

    struct Site {
        URL::URL url;
        HTTP::Cookie::PartitionContext context;
        NonnullRefPtr<WebView::PartitionedRequestServerClient> client;
        NonnullRefPtr<WebView::RequestServerInstance> instance;
    };
    auto create_site = [&](StringView origin) -> Site {
        auto top_level_site = Utf16String::from_utf8(origin);
        auto client = MUST(WebView::PartitionedRequestServerClient::connect(session, WebView::NavigationRequestSites { .top_level_site = top_level_site, .frame_site = top_level_site }, {}));
        auto instance = MUST(manager.instance_for_site(session, top_level_site));
        return { URL::Parser::basic_parse(origin).release_value(), { .top_level_site = top_level_site }, client, instance };
    };
    auto a = create_site("https://a.example"sv);
    auto b = create_site("https://b.example"sv);
    auto browser_instance = MUST(manager.browser_instance(session));
    EXPECT_NE(a.instance.ptr(), b.instance.ptr());

    auto same_site = HTTP::Cookie::SameSiteContext::same_site();
    auto store = [&](WebView::RequestServerInstance& instance, int client_id, Site const& site, Optional<HTTP::Cookie::PartitionContext> context, StringView cookie) {
        instance.control_client().on_store_response_cookies_and_hsts_policy(client_id, site.url, context, same_site, { *HTTP::Cookie::parse_cookie(site.url, cookie) }, {});
    };
    auto retrieve = [&](WebView::RequestServerInstance& instance, int client_id, Site const& site, Optional<HTTP::Cookie::PartitionContext> context) {
        return instance.control_client().on_retrieve_http_cookie(client_id, site.url, context, same_site);
    };
    auto cookie_of = [&](Site const& site) {
        return session.cookie_jar->get_cookie(site.url, HTTP::Cookie::Source::Http, site.context, same_site);
    };

    store(*a.instance, a.client->client_id(), a, a.context, "name=a; HttpOnly; SameSite=Strict"sv);
    store(*b.instance, b.client->client_id(), b, b.context, "name=b; HttpOnly; SameSite=Strict"sv);
    EXPECT_EQ(retrieve(*a.instance, a.client->client_id(), a, a.context), "name=a"sv);
    EXPECT_EQ(retrieve(*b.instance, b.client->client_id(), b, b.context), "name=b"sv);

    auto a_ui_client_id = a.instance->ui_client().request_server_client_id();
    auto browser_ui_client_id = browser_instance->ui_client().request_server_client_id();
    EXPECT_EQ(retrieve(*a.instance, a_ui_client_id, a, a.context), "name=a"sv);
    EXPECT_EQ(retrieve(*browser_instance, browser_ui_client_id, b, {}), "name=b"sv);

    for (auto client_id : { a.client->client_id(), a_ui_client_id, b.client->client_id(), b.instance->ui_client().request_server_client_id(), browser_ui_client_id }) {
        for (auto const& context : { Optional<HTTP::Cookie::PartitionContext> {}, Optional<HTTP::Cookie::PartitionContext> { a.context }, Optional<HTTP::Cookie::PartitionContext> { b.context } }) {
            EXPECT_NE(retrieve(*a.instance, client_id, b, context), "name=b"sv);
            store(*a.instance, client_id, b, context, "name=changed"sv);
            EXPECT_EQ(cookie_of(b), "name=b"sv);
        }
    }

    a.instance->control_client().on_client_disconnected(b.client->client_id());
    EXPECT_EQ(app->session_for_request_server_client(b.client->client_id()).ptr(), &session);
}

TEST_CASE(a_request_server_reports_the_network_use_of_its_own_clients_alone)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerNetworkUse"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    (void)WebView::TabPerformanceMonitor::the();
    auto& manager = WebView::Application::request_server_manager();
    auto& session = WebView::Application::default_session();
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
    auto view = WebView::HeadlessWebView::create(theme, { 800, 600 });

    auto site = "https://a.example"_utf16;
    auto client = MUST(WebView::PartitionedRequestServerClient::connect(session, WebView::NavigationRequestSites { .top_level_site = site, .frame_site = site }, view->view_id()));
    auto instance = MUST(manager.instance_for_site(session, site));
    auto other_instance = MUST(manager.instance_for_site(session, "https://b.example"_utf16));

    Optional<WebView::TabPerformanceStats> stats;
    view->on_performance_stats = [&](auto const& new_stats) { stats = new_stats; };
    WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::ShowTabPerformanceMonitor, true);

    other_instance->control_client().on_network_usage({ { .client_id = client->client_id(), .download_bytes = 1000 } }, 500'000);
    instance->control_client().on_network_usage({ { .client_id = client->client_id(), .upload_bytes = 1000 } }, 500'000);
    VERIFY(Test::spin_until([&] { return stats.has_value() && stats->upload_bytes_per_second != 0; }));
    EXPECT_EQ(stats->download_bytes_per_second, 0u);
}

TEST_CASE(private_views_start_with_fresh_site_data_after_the_last_one_closes)
{
    Test::HeadlessTestEnvironment environment { "TestPrivateViewSiteData"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
    Test::PageServer server([](StringView path, StringView request) -> Test::PageResponse {
        if (path == "/write"sv)
            return { .headers = "Set-Cookie: marker=private; HttpOnly\r\n"sv, .body = "<script>localStorage.marker = 'private'; document.title = 'result:stored'</script>"sv };
        if (request.contains("marker=private"sv))
            return { .body = "<script>document.title = 'result:cookie:' + localStorage.marker</script>"sv };
        return { .body = "<script>document.title = 'result:' + (localStorage.marker || 'empty')</script>"sv };
    });
    auto visit = [&](StringView path) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
        view->load_from_browser_ui(server.url("127.0.0.1"sv, path));
        Core::EventLoop::current().spin_until([&] { return view->title().starts_with("result:"_utf16); });
        return view;
    };
    {
        auto first = visit("/write"sv);
        EXPECT_EQ(first->title(), "result:stored"sv);
        EXPECT_EQ(visit("/read"sv)->title(), "result:cookie:private"sv);
    }
    Core::EventLoop::current().spin_until([] { return !WebView::Application::private_session_if_open(); });
    EXPECT_EQ(visit("/read"sv)->title(), "result:empty"sv);
}

// RequestServer asks the UI process for the cookies of a request by the ID of the client that made it. The UI process
// uses the browsing session that it created the client for, so a client of a private session that has since been
// restarted never gets the new session's cookies.

TEST_CASE(request_server_client_sessions)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerClientSessions"sv };

    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));

    auto normal_client = connect_request_server_client(WebView::Application::default_session());
    VERIFY(app->session_for_request_server_client(normal_client).ptr() == &WebView::Application::default_session());

    // The views of the first private session keep it alive after the user restarts private browsing.
    auto first_private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto first_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    auto& first_private_worker = first_private_view->page().client();
    VERIFY(&first_private_worker.session() == first_private_session.ptr());
    auto first_private_renderer_client = connect_renderer_client(*first_private_view);
    auto first_private_client = connect_request_server_client(*first_private_session);
    auto first_ui_private_client = client_id_of(*TRY_OR_FAIL(WebView::UIRequestSession(WebView::IsPrivate::Yes).client()));
    VERIFY(app->session_for_request_server_client(first_ui_private_client) == first_private_session);

    app->reset_private_browsing_session();
    auto second_private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto second_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    auto& second_private_worker = second_private_view->page().client();
    VERIFY(&second_private_worker.session() == second_private_session.ptr());
    auto second_private_renderer_client = connect_renderer_client(*second_private_view);
    auto second_private_client = connect_request_server_client(*second_private_session);

    // The UI process's own private client is replaced along with the session, so its requests use the new cookies.
    auto second_ui_private_client = client_id_of(*TRY_OR_FAIL(WebView::UIRequestSession(WebView::IsPrivate::Yes).client()));
    VERIFY(app->session_for_request_server_client(second_ui_private_client) == second_private_session);

    VERIFY(first_private_session.ptr() != second_private_session.ptr());
    VERIFY(first_private_session->session_id() != second_private_session->session_id());
    VERIFY(app->session_for_request_server_client(first_private_client) == first_private_session);
    VERIFY(app->session_for_request_server_client(second_private_client) == second_private_session);
    VERIFY(app->session_for_request_server_client(first_private_renderer_client->request_server_client_id()) == first_private_session);
    VERIFY(app->session_for_request_server_client(second_private_renderer_client->request_server_client_id()) == second_private_session);
    VERIFY(first_private_worker.request_server_site_bindings().has_client(first_private_renderer_client->request_server_client_id()));
    VERIFY(second_private_worker.request_server_site_bindings().has_client(second_private_renderer_client->request_server_client_id()));

    auto owner_partition = WebView::PartitionedRequestServerClient::create_for_testing(second_private_renderer_client, second_private_renderer_client->request_server_client_id(), {});
    auto foreign_partition = WebView::PartitionedRequestServerClient::create_for_testing(first_private_renderer_client, first_private_renderer_client->request_server_client_id(), {});
    ReportServerTest::ReportServer lease_server;
    lease_server.respond_with({ 200, ByteString { "lease-survived-rejection"sv }, {} });
    auto& lease_owner = *second_private_renderer_client;
    auto lease_url = URL::Parser::basic_parse(ByteString::formatted("{}/held-lease", lease_server.endpoint())).release_value();
    auto original_request = lease_owner.start_request(
        ByteString { "GET"sv },
        lease_url,
        {},
        {},
        {},
        HTTP::CacheMode::Default,
        HTTP::Cookie::IncludeCredentials::Yes,
        Requests::RequestClient::TransferLease::Yes);
    VERIFY(original_request);
    original_request->set_body_delivery_paused(true);

    size_t retained_lease_completion_count = 0;
    bool retained_lease_succeeded = false;
    original_request->set_buffered_request_finished_callback([&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> const& network_error, NonnullRefPtr<HTTP::HeaderList>, Optional<u32> response_code, Optional<String>, Requests::CacheState, Core::ImmutableBytes payload) {
        ++retained_lease_completion_count;
        retained_lease_succeeded = !network_error.has_value()
            && response_code.has_value()
            && *response_code == 200u
            && StringView { payload.bytes() } == "lease-survived-rejection"sv;
    });

    bool request_reached_loopback = false;
    bool loopback_wait_timed_out = false;
    auto loopback_wait_timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { loopback_wait_timed_out = true; });
    loopback_wait_timeout->start();
    Core::EventLoop::current().spin_until([&] {
        request_reached_loopback = !lease_server.requests.is_empty();
        return request_reached_loopback || loopback_wait_timed_out;
    });
    loopback_wait_timeout->stop();
    VERIFY(request_reached_loopback);

    auto loader = navigation_loader_with_response(lease_url, lease_url, owner_partition->client_id(), original_request->id());
    VERIFY(!loader->acquire_response_body_fetched_through(foreign_partition, original_request, {}));
    auto wrong_lease = navigation_loader_with_response(lease_url, lease_url, owner_partition->client_id(), original_request->id() + 1);
    VERIFY(!wrong_lease->acquire_response_body_fetched_through(owner_partition, original_request, {}));
    // The rejected foreign claim must not consume or cancel the original owner's request or transfer lease.
    VERIFY(original_request);
    VERIFY(original_request->has_transfer_lease());
    VERIFY(original_request->transfer_lease().has_value());
    VERIFY(*original_request->transfer_lease() == (Requests::RequestTransferLeaseKey { second_private_renderer_client->request_server_client_id(), original_request->id() }));
    VERIFY(retained_lease_completion_count == 0);
    original_request->resume_body_delivery();
    bool owner_completion_wait_timed_out = false;
    auto owner_completion_timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { owner_completion_wait_timed_out = true; });
    owner_completion_timeout->start();
    Core::EventLoop::current().spin_until([&] { return retained_lease_completion_count > 0 || owner_completion_wait_timed_out; });
    owner_completion_timeout->stop();
    VERIFY(retained_lease_completion_count == 1);
    VERIFY(retained_lease_succeeded);
    original_request->release_transfer_lease();

    // Acquire a native Request body through NavigationLoader, while retaining the Fetch response URL supplied by the
    // navigation descriptor.
    auto acquire_navigation_response = [&](ReportServerTest::ReportServer& response_server, URL::URL const& actual_request_url, URL::URL const& claimed_response_url) {
        auto request_with_lease = lease_owner.start_request(
            ByteString { "GET"sv },
            actual_request_url,
            {},
            {},
            {},
            HTTP::CacheMode::Default,
            HTTP::Cookie::IncludeCredentials::Yes,
            Requests::RequestClient::TransferLease::Yes);
        VERIFY(request_with_lease);

        // Wait until the renderer-owned request has actually received its response head before the UI client adopts
        // its transfer lease. This preserves the native ownership handoff order across the two client connections.
        request_with_lease->set_body_delivery_paused(true);
        auto header_observation = make_ref_counted<ResponseHeaderObservation>();
        request_with_lease->set_unbuffered_request_callbacks(
            [header_observation](NonnullRefPtr<HTTP::HeaderList>, Optional<u32> status, Optional<String> const&, Requests::CacheState) {
                header_observation->status = status;
            },
            [](Requests::ResponseData) { },
            [](Core::ImmutableBytes) { },
            [](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) { });
        bool headers_timed_out = false;
        auto headers_timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { headers_timed_out = true; });
        headers_timeout->start();
        Core::EventLoop::current().spin_until([&] { return header_observation->status.has_value() || headers_timed_out; });
        headers_timeout->stop();
        VERIFY(!headers_timed_out);
        VERIFY(header_observation->status.has_value());

        auto loader = navigation_loader_with_response(actual_request_url, claimed_response_url, owner_partition->client_id(), request_with_lease->id());
        VERIFY(loader->acquire_response_body_fetched_through(owner_partition, request_with_lease, {}));
        Optional<bool> moved;
        loader->move_response_body_to(first_private_worker.request_server_site_bindings(), [&](bool succeeded) { moved = succeeded; });
        VERIFY(moved.has_value() && !*moved);
        moved.clear();
        loader->move_response_body_to(second_private_worker.request_server_site_bindings(), [&](bool succeeded) { moved = succeeded; });
        VERIFY(moved.has_value() && *moved);
        auto const& response = loader->result().navigation_params.get<WebView::NavigationParams>().response;
        VERIFY(response->url_list().last() == claimed_response_url);
        VERIFY(response_server.requests.size() == 1u);
    };

    ReportServerTest::ReportServer response_server;
    response_server.respond_with({ 200, ByteString { "metadata-body"sv }, {} });
    auto response_url = URL::Parser::basic_parse(ByteString::formatted("{}/lease-metadata"sv, response_server.endpoint())).release_value();
    auto renderer_claimed_url = URL::Parser::basic_parse("https://claimed.example/renderer-response-url"sv).release_value();
    acquire_navigation_response(response_server, response_url, renderer_claimed_url);

    // Redirect response URL and fragment handling remains part of Fetch's response list.
    ReportServerTest::ReportServer redirect_response_server;
    redirect_response_server.respond_with({ 302, {}, ByteString { "Location: /redirect-target\r\n"sv } });
    auto redirect_request_url = URL::Parser::basic_parse(ByteString::formatted("{}/redirect-hop"sv, redirect_response_server.endpoint())).release_value();
    auto redirect_claimed_url = URL::Parser::basic_parse("https://claimed.example/redirected#inherited"sv).release_value();
    acquire_navigation_response(redirect_response_server, redirect_request_url, redirect_claimed_url);

    // A client ID that was never handed out belongs to no session.
    VERIFY(!app->session_for_request_server_client(-1));

    // When RequestServer restarts, every WebContent process gets a replacement client. The one for a view of the old
    // private session must keep using that session's cookies.
    app->reset_private_browsing_session();
    auto old_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    auto& old_private_session = old_private_view->page().client().session();
    app->reset_private_browsing_session();
    auto new_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    auto& new_private_session = new_private_view->page().client().session();
    VERIFY(&old_private_session != &new_private_session);
    VERIFY(old_private_session.session_id() != new_private_session.session_id());

    WebView::WorkerAgentManager::SharedWorkerKey old_private_worker_key {
        .is_private = WebView::IsPrivate::Yes,
        .session_id = old_private_session.session_id(),
        .storage_key = { URL::Origin::create_opaque() },
        .url = {},
        .name = {},
        .top_level_site = {},
        .has_cross_site_ancestor = false,
    };
    auto another_old_private_worker_key = old_private_worker_key;
    auto new_private_worker_key = old_private_worker_key;
    new_private_worker_key.session_id = new_private_session.session_id();
    VERIFY(old_private_worker_key == another_old_private_worker_key);
    VERIFY(!(old_private_worker_key == new_private_worker_key));

    // WorkerAgentManager hosts workers in WebContent processes associated with their owner's exact session.
    auto old_worker_host = MUST(app->launch_web_content_process_without_page(NonnullRefPtr<WebView::BrowsingSession>(old_private_session)));
    VERIFY(old_worker_host->session().session_id() == old_private_session.session_id());
    auto new_worker_host = MUST(app->launch_web_content_process_without_page(NonnullRefPtr<WebView::BrowsingSession>(new_private_session)));
    VERIFY(new_worker_host->session().session_id() == new_private_session.session_id());

    auto normal_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::No);
    auto& normal_session = normal_view->page().client().session();
    auto& normal_identity_service = normal_session.identity_service();
    auto& old_private_identity_service = old_private_session.identity_service();
    auto& new_private_identity_service = new_private_session.identity_service();
    VERIFY(normal_identity_service.view_belongs_to_session(normal_view->view_id(), normal_session));
    VERIFY(!normal_identity_service.view_belongs_to_session(normal_view->view_id(), old_private_session));
    VERIFY(!normal_identity_service.view_belongs_to_session(old_private_view->view_id(), normal_session));
    VERIFY(old_private_identity_service.view_belongs_to_session(old_private_view->view_id(), old_private_session));
    VERIFY(new_private_identity_service.view_belongs_to_session(new_private_view->view_id(), new_private_session));
    VERIFY(!new_private_identity_service.view_belongs_to_session(new_private_view->view_id(), old_private_session));

    auto normal_configuration_before_private_edit = normal_identity_service.configuration();
    auto normal_configuration_bytes_before_private_edit = MUST(WebView::IdentityPolicyConfigurationCodec::encode(normal_configuration_before_private_edit));
    auto normal_service_revision_before_private_edit = normal_identity_service.revision();
    auto private_configuration = new_private_identity_service.configuration();
    VERIFY(private_configuration.default_profile_id == normal_configuration_before_private_edit.default_profile_id);
    VERIFY(!private_configuration.profiles.is_empty());
    auto private_profile = private_configuration.profiles[0];
    private_profile.id = "private-session-only-test"_string;
    private_profile.label = "Private Session Test"_string;
    private_configuration.profiles.append(move(private_profile));
    private_configuration.default_profile_id = "private-session-only-test"_string;
    MUST(new_private_identity_service.replace_configuration(move(private_configuration), new_private_identity_service.revision()));
    auto normal_configuration_after_private_edit = normal_identity_service.configuration();
    VERIFY(MUST(WebView::IdentityPolicyConfigurationCodec::encode(normal_configuration_after_private_edit)) == normal_configuration_bytes_before_private_edit);
    VERIFY(normal_identity_service.revision() == normal_service_revision_before_private_edit);
    VERIFY(normal_configuration_after_private_edit.default_profile_id == normal_configuration_before_private_edit.default_profile_id);
    VERIFY(old_private_identity_service.configuration().default_profile_id == normal_configuration_before_private_edit.default_profile_id);

    // A temporary override is removed when its view is destroyed. Opening a replacement private session does not
    // inherit the prior view's override, even though both sessions represent private browsing.
    u64 closed_private_view_id = 0;
    {
        auto closing_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
        closed_private_view_id = closing_view->view_id();
        auto& closing_session_identity_service = closing_view->page().client().session().identity_service();
        auto set_private_override = closing_session_identity_service.set_tab_override(closed_private_view_id, WebView::IdentityOverride {
            .context_id = 0,
            .action = WebView::IdentityPolicyAction::Native,
            .profile_id = {},
        });
        VERIFY(!set_private_override.is_error());
        VERIFY(closing_session_identity_service.tab_override(closed_private_view_id).has_value());
    }
    VERIFY(!new_private_identity_service.tab_override(closed_private_view_id).has_value());
    VERIFY(!WebView::ViewImplementation::find_view_by_id(closed_private_view_id).has_value());
    auto reopened_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    VERIFY(!new_private_identity_service.tab_override(reopened_private_view->view_id()).has_value());
    VERIFY(new_private_identity_service.view_belongs_to_session(reopened_private_view->view_id(), new_private_session));

    // Pages that a private view opens are private too, whether they share its process or get their own.
    Vector<bool> popups_are_private;
    auto open_popup = move(new_private_view->on_new_web_view);
    new_private_view->on_new_web_view = [&](auto activate_tab, auto hints, WebView::CanonicalTraversable& traversable) {
        auto handle = open_popup(activate_tab, hints, traversable);
        popups_are_private.append(WebView::ViewImplementation::find_view_by_handle(handle)->is_private() == WebView::IsPrivate::Yes);
        return handle;
    };
    new_private_view->run_javascript("window.open('about:blank'); window.open('about:blank', '_blank', 'noopener');"_string);
    Core::EventLoop::current().spin_until([&] { return popups_are_private.size() == 2; });
    VERIFY(popups_are_private[0] && popups_are_private[1]);

    // Holding on to the old control client keeps its address from being reused by the replacement.
    NonnullRefPtr<Requests::RequestControlClient> old_control_client = WebView::Application::request_server_control_client();
    WebView::Application::process_manager().for_each_process([](WebView::Process& process) {
        if (process.type() == WebView::ProcessType::RequestServer)
            MUST(Core::System::kill(process.pid(), SIGKILL));
    });
    Core::EventLoop::current().spin_until([&] {
        return &WebView::Application::request_server_control_client() != old_control_client.ptr();
    });

    VERIFY(!app->request_server_client_ids_for_testing(old_private_session).is_empty());
    VERIFY(!app->request_server_client_ids_for_testing(new_private_session).is_empty());

    // RequestServer hands out a client ID only once, so the UI process forgets a client when it disconnects.
    auto disconnecting_client = connect_request_server_client(WebView::Application::default_session());
    VERIFY(app->session_for_request_server_client(disconnecting_client));
    s_clients.clear();
    Core::EventLoop::current().spin_until([&] { return !app->session_for_request_server_client(disconnecting_client); });

    // Once every owner releases a private session, a later private session is freshly copied from the current
    // normal policy. Its ephemeral policy edits and tab overrides must not survive that lifetime boundary.
    app->reset_private_browsing_session();
    WeakPtr<WebView::BrowsingSession> expired_private_session;
    Optional<String> old_private_default;
    Optional<String> edited_private_default;
    constexpr u64 transient_tab_id = 77'777'777;
    {
        auto ephemeral_private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        expired_private_session = ephemeral_private_session->make_weak_ptr();
        auto& ephemeral_identity_service = ephemeral_private_session->identity_service();
        auto ephemeral_configuration = ephemeral_identity_service.configuration();
        VERIFY(ephemeral_configuration.profiles.size() > 1);
        old_private_default = ephemeral_configuration.default_profile_id;
        for (auto const& profile : ephemeral_configuration.profiles) {
            if (!old_private_default.has_value() || profile.id != *old_private_default) {
                edited_private_default = profile.id;
                break;
            }
        }
        VERIFY(edited_private_default.has_value());
        ephemeral_configuration.default_profile_id = edited_private_default;
        MUST(ephemeral_identity_service.replace_configuration(move(ephemeral_configuration), ephemeral_identity_service.revision()));
        MUST(ephemeral_identity_service.set_tab_override(transient_tab_id, WebView::IdentityOverride {
            .context_id = 0,
            .action = WebView::IdentityPolicyAction::Native,
            .profile_id = {},
        }));
        VERIFY(ephemeral_identity_service.tab_override(transient_tab_id).has_value());
        VERIFY(ephemeral_identity_service.configuration().default_profile_id != normal_identity_service.configuration().default_profile_id);
    }
    VERIFY(!expired_private_session.strong_ref());

    auto recreated_private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto& recreated_identity_service = recreated_private_session->identity_service();
    VERIFY(recreated_identity_service.configuration().default_profile_id == normal_identity_service.configuration().default_profile_id);
    VERIFY(recreated_identity_service.configuration().default_profile_id == old_private_default);
    VERIFY(recreated_identity_service.configuration().default_profile_id != edited_private_default);
    VERIFY(!recreated_identity_service.tab_override(transient_tab_id).has_value());


    // A worker uses the cookies of the browsing session of the process it runs in, also one that a page's worker
    // starts after the page's private session was restarted, whether or not the next private session has begun.
    auto worker_owner_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    worker_owner_view->load_from_browser_ui(URL::Parser::basic_parse("data:text/html,<title>workers</title>"sv).release_value());
    Core::EventLoop::current().spin_until([&] { return worker_owner_view->title() == "workers"sv; });
    auto& worker_owner_session = worker_owner_view->page().client().session();
    worker_owner_view->run_javascript(R"js(
        const script = `
            const nestedWorkers = [];
            onmessage = () => {
                const nestedWorker = new Worker("data:text/javascript,postMessage(0)");
                nestedWorker.onmessage = () => postMessage(nestedWorkers.length);
                nestedWorkers.push(nestedWorker);
            };
            postMessage(0);
        `;
        window.worker = new Worker(`data:text/javascript,${encodeURIComponent(script)}`);
        worker.onmessage = event => document.title = `nested workers: ${event.data}`;
    )js"_string);
    auto wait_for_nested_workers = [&](size_t count) {
        auto title = ByteString::formatted("nested workers: {}", count);
        Core::EventLoop::current().spin_until([&] { return worker_owner_view->title() == title.view(); });
    };
    wait_for_nested_workers(0);

    app->reset_private_browsing_session();
    worker_owner_view->run_javascript("worker.postMessage(null);"_string);
    wait_for_nested_workers(1);
    auto next_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    VERIFY(&next_private_view->page().client().session() != &worker_owner_session);
    worker_owner_view->run_javascript("worker.postMessage(null);"_string);
    wait_for_nested_workers(2);

    size_t worker_count = 0;
    WebView::WorkerAgentManager::the().for_each_request_server_site_bindings([&](WebView::RequestServerSiteBindings& bindings) {
        VERIFY(app->session_for_request_server_client(*bindings.client_id()).ptr() == &worker_owner_session);
        ++worker_count;
        return IterationDecision::Continue;
    });
    VERIFY(worker_count == 3);
    outln("PASS: RequestServer clients use the cookies of the browsing session they were created for");
}

TEST_CASE(request_server_clients_look_up_known_hsts_hosts_of_their_session)
{
    Test::HeadlessTestEnvironment environment { "TestRequestServerKnownHSTSHosts"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());

    auto& normal_session = WebView::Application::default_session();
    auto private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    normal_session.hsts_store->store_policy("normal.test"_string, { AK::Duration::from_seconds(3600), false });
    private_session->hsts_store->store_policy("private.test"_string, { AK::Duration::from_seconds(3600), false });

    auto connect_client = [](WebView::BrowsingSession& session) {
        auto connection = MUST(WebView::connect_new_request_server_client(session, RequestServer::SiteBinding::Bound));
        return MUST(connection.end.connect<Requests::RequestClient>(connection.client_id));
    };
    auto look_up = [](Requests::RequestClient& client, String const& host) {
        Optional<bool> answer;
        client.look_up_known_hsts_host(host, [&](bool is_known) { answer = is_known; });
        Core::EventLoop::current().spin_until([&] { return answer.has_value(); });
        return *answer;
    };

    auto normal_client = connect_client(normal_session);
    auto private_client = connect_client(*private_session);
    EXPECT(look_up(*normal_client, "normal.test"_string));
    EXPECT(!look_up(*normal_client, "private.test"_string));
    EXPECT(look_up(*private_client, "private.test"_string));
    EXPECT(!look_up(*private_client, "normal.test"_string));

    auto& manager = WebView::Application::request_server_manager();
    auto normal_instance = TRY_OR_FAIL(manager.browser_instance(normal_session));
    auto& on_look_up = normal_instance->control_client().on_look_up_known_hsts_host;
    EXPECT(!on_look_up(client_id_of(*normal_client), "unknown.test"_string));
    EXPECT(on_look_up(client_id_of(*private_client), "unknown.test"_string));
}
