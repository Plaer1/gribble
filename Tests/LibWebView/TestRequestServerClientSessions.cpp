/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibGfx/SystemTheme.h>
#include <LibHTTP/Cache/CacheMode.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibMain/Main.h>
#include <LibRequests/RequestClient.h>
#include <LibRequests/RequestControlClient.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/HelperProcess.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/NavigationLoader.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WorkerProcessManager.h>

#include "ReportServer.h"

namespace {

class TestApplication : public WebView::Application {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : WebView::Application(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions&) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        browser_options.allow_popups = WebView::AllowPopups::Yes;
    }

    virtual bool should_coordinate_browser_process() const override { return false; }
};

// Connects a new RequestServer client the way the UI process does for its helpers, and asks RequestServer which ID
// it gave the client. The clients stay connected until the test ends, as RequestServer reuses the IDs of closed ones.
Vector<NonnullRefPtr<Requests::RequestClient>> s_clients;

int client_id_of(Requests::RequestClient& client)
{
    return client.send_sync<Messages::RequestServer::GetClientId>()->client_id();
}

int connect_request_server_client(WebView::BrowsingSession& session)
{
    auto connection = MUST(WebView::connect_new_request_server_client(session, RequestServer::SiteBinding::Bound));
    auto client = make_ref_counted<Requests::RequestClient>(MUST(connection.handle.create_transport()));
    auto client_id = client->send_sync<Messages::RequestServer::GetClientId>()->client_id();
    s_clients.append(move(client));
    return client_id;
}

Requests::RequestClient& request_client_for_id(int client_id)
{
    for (auto& client : s_clients) {
        if (client->request_server_client_id() == client_id)
            return *client;
    }
    VERIFY_NOT_REACHED();
}

static Web::HTML::NavigationParamsDescriptor navigation_params_with_response_handle(URL::URL const& url, int client_id, u64 request_id = 0xdeadbeef)
{
    Web::HTML::NavigationParamsDescriptor params {
        .id = {},
        .navigable_id = {},
        .request = {},
        .response = {},
        .fetch_timing_info = {},
        .coop_enforcement_result = { .url = url, .origin = url.origin(), .opener_policy = {} },
        .reserved_environment = {},
        .origin = url.origin(),
        .policy_container = {},
        .opener_policy = {},
        .about_base_url = {},
        .agent_cluster_id = {},
        .new_browsing_context_group_id = {},
    };
    params.response.url_list.append(url);
    params.response.body = Web::HTML::NavigationResponseBodyHandle {
        .request_server_client_id = client_id,
        // The rejection is expected before attempting to adopt a request. This synthetic ID is not a live lease.
        .request_server_request_id = request_id,
        .request_server_top_level_site = {},
    };
    return params;
}

}

// RequestServer asks the UI process for the cookies of a request by the ID of the client that made it. The UI process
// uses the browsing session that it created the client for, so a client of a private session that has since been
// restarted never gets the new session's cookies.

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    auto test_config_directory = ByteString::formatted("{}/Ladybird-TestRequestServerClientSessions-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
    TRY(Core::Directory::create(test_config_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup_test_config_directory = ScopeGuard([&] {
        MUST(FileSystem::remove(test_config_directory, FileSystem::RecursionMode::Allowed));
    });
    MUST(Core::Environment::set("XDG_CONFIG_HOME"sv, test_config_directory, Core::Environment::Overwrite::Yes));

#if defined(LADYBIRD_BINARY_PATH)
    auto app = TRY(TestApplication::create(arguments, LADYBIRD_BINARY_PATH));
#else
    auto app = TRY(TestApplication::create(arguments, OptionalNone {}));
#endif

    auto normal_client = connect_request_server_client(WebView::Application::default_session());
    VERIFY(app->session_for_request_server_client(normal_client).ptr() == &WebView::Application::default_session());

    // The views of the first private session keep it alive after the user restarts private browsing.
    auto first_private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto first_private_client = connect_request_server_client(*first_private_session);
    auto first_ui_private_client = client_id_of(*TRY(WebView::Application::request_server_client(WebView::IsPrivate::Yes)));
    VERIFY(app->session_for_request_server_client(first_ui_private_client) == first_private_session);

    app->reset_private_browsing_session();
    auto second_private_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    auto second_private_client = connect_request_server_client(*second_private_session);

    // The UI process's own private client is replaced along with the session, so its requests use the new cookies.
    auto second_ui_private_client = client_id_of(*TRY(WebView::Application::request_server_client(WebView::IsPrivate::Yes)));
    VERIFY(app->session_for_request_server_client(second_ui_private_client) == second_private_session);

    VERIFY(first_private_session.ptr() != second_private_session.ptr());
    VERIFY(first_private_session->session_id() != second_private_session->session_id());
    VERIFY(app->session_for_request_server_client(first_private_client) == first_private_session);
    VERIFY(app->session_for_request_server_client(second_private_client) == second_private_session);

    // NavigationLoader must bind response-body client IDs to the exact source session. These two private
    // sessions have the same privacy mode but different identities; a handle from the replacement session
    // cannot be adopted by a loader created for the still-live previous session.
    auto reject_foreign_navigation_handle = [&](WebView::BrowsingSession& source_session, int foreign_client_id) {
        auto url = URL::Parser::basic_parse("https://ladybird.org/navigation-lease-test"sv).release_value();
        Web::HTML::NavigationPopulationRequest request {};
        request.history_entry.url = url;
        auto loader = WebView::NavigationLoader::create(source_session, move(request));
        MUST(loader->did_finish_navigation_params_creation({
            .navigation_params = navigation_params_with_response_handle(url, foreign_client_id),
            .redirected_url = {},
            .classic_history_api_state = {},
            .replacement_document_state = {},
        }));

        bool completion_called = false;
        Optional<bool> acquisition_succeeded;
        loader->acquire_response_body([&](bool succeeded) {
            completion_called = true;
            acquisition_succeeded = succeeded;
        });
        VERIFY(completion_called);
        VERIFY(acquisition_succeeded.has_value());
        VERIFY(!*acquisition_succeeded);
        // The client remains registered to its real owner after the rejected cross-session handle.
        VERIFY(app->session_for_request_server_client(foreign_client_id));
    };
    reject_foreign_navigation_handle(*first_private_session, second_private_client);
    reject_foreign_navigation_handle(*second_private_session, first_private_client);
    reject_foreign_navigation_handle(WebView::Application::default_session(), first_private_client);

    // Keep a real RequestServer transfer lease alive behind a held loopback response. Rejecting that
    // cross-session handle must leave the original owner able to adopt and complete the exact request.
    ReportServerTest::ReportServer lease_server;
    lease_server.respond_with({ 200, ByteString { "lease-survived-rejection"sv }, {} });
    auto& lease_owner = request_client_for_id(second_private_client);
    auto lease_url = URL::Parser::basic_parse(ByteString::formatted("{}/held-lease", lease_server.endpoint())).release_value();
    auto original_request = lease_owner.start_request(
        ByteString { "GET"sv },
        lease_url,
        {},
        {},
        HTTP::CacheMode::Default,
        HTTP::Cookie::IncludeCredentials::Yes,
        Requests::RequestClient::TransferLease::Yes);
    VERIFY(original_request);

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

    auto url_for_navigation = lease_url;
    Web::HTML::NavigationPopulationRequest foreign_request {};
    foreign_request.history_entry.url = url_for_navigation;
    auto foreign_loader = WebView::NavigationLoader::create(*first_private_session, move(foreign_request));
    MUST(foreign_loader->did_finish_navigation_params_creation({
        .navigation_params = navigation_params_with_response_handle(url_for_navigation, second_private_client, original_request->id()),
        .redirected_url = {},
        .classic_history_api_state = {},
        .replacement_document_state = {},
    }));
    bool foreign_completion_called = false;
    Optional<bool> foreign_acquisition_succeeded;
    foreign_loader->acquire_response_body([&](bool succeeded) {
        foreign_completion_called = true;
        foreign_acquisition_succeeded = succeeded;
    });
    VERIFY(foreign_completion_called);
    VERIFY(foreign_acquisition_succeeded.has_value());
    VERIFY(!*foreign_acquisition_succeeded);

    auto retained_request = lease_owner.adopt_request(second_private_client, original_request->id(), Requests::RequestClient::TransferLease::Yes);
    VERIFY(retained_request);
    bool retained_lease_completed = false;
    bool retained_lease_succeeded = false;
    retained_request->set_buffered_request_finished_callback([&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> const& network_error, NonnullRefPtr<HTTP::HeaderList>, Optional<u32> response_code, Optional<String> const&, Optional<Core::ImmutableBytes>, Optional<u64>, Requests::CacheState, Core::ImmutableBytes payload) {
        retained_lease_completed = true;
        retained_lease_succeeded = !network_error.has_value()
            && response_code.has_value()
            && *response_code == 200u
            && StringView { payload.bytes() } == "lease-survived-rejection"sv;
    });
    bool adoption_wait_timed_out = false;
    auto adoption_wait_timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { adoption_wait_timed_out = true; });
    adoption_wait_timeout->start();
    Core::EventLoop::current().spin_until([&] { return retained_lease_completed || adoption_wait_timed_out; });
    adoption_wait_timeout->stop();
    VERIFY(retained_lease_completed);
    VERIFY(retained_lease_succeeded);

    // Observe only metadata associated with the RequestServer lease adopted by NavigationLoader.
    // The server's request URL/status are intentionally kept separate from the renderer descriptor's
    // response URL list; this test does not use the observation to authorize or rewrite the document.
    auto observe_server_response = [&](ReportServerTest::ReportServer& response_server, URL::URL const& actual_request_url, URL::URL const& claimed_response_url, u32 expected_status) {
        auto observed_request = lease_owner.start_request(
            ByteString { "GET"sv },
            actual_request_url,
            {},
            {},
            HTTP::CacheMode::Default,
            HTTP::Cookie::IncludeCredentials::Yes,
            Requests::RequestClient::TransferLease::Yes);
        VERIFY(observed_request);

        Web::HTML::NavigationPopulationRequest navigation_request {};
        navigation_request.history_entry.url = actual_request_url;
        auto loader = WebView::NavigationLoader::create(*second_private_session, move(navigation_request));
        MUST(loader->did_finish_navigation_params_creation({
            .navigation_params = navigation_params_with_response_handle(claimed_response_url, second_private_client, observed_request->id()),
            .redirected_url = {},
            .classic_history_api_state = {},
            .replacement_document_state = {},
        }));

        Optional<bool> acquisition_succeeded;
        bool acquisition_timed_out = false;
        auto acquisition_timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { acquisition_timed_out = true; });
        acquisition_timeout->start();
        loader->acquire_response_body([&](bool succeeded) { acquisition_succeeded = succeeded; });
        Core::EventLoop::current().spin_until([&] { return acquisition_succeeded.has_value() || acquisition_timed_out; });
        acquisition_timeout->stop();
        VERIFY(acquisition_succeeded.has_value());
        if (!acquisition_succeeded.has_value())
            return;
        VERIFY(*acquisition_succeeded);

        auto const& observation = loader->server_response_observation();
        VERIFY(observation.has_value());
        if (!observation.has_value())
            return;
        VERIFY(observation->server_request_url == actual_request_url);
        VERIFY(observation->status_code.has_value());
        if (observation->status_code.has_value())
            VERIFY(*observation->status_code == expected_status);

        auto response_document = loader->response_document();
        VERIFY(response_document.has_value());
        if (response_document.has_value())
            VERIFY(response_document->response_url == claimed_response_url);

        (void)loader->take_result();
        loader->reclaim_response_body_after_failed_handoff();
        VERIFY(!loader->server_response_observation().has_value());
        VERIFY(response_server.requests.size() == 1u);
    };

    ReportServerTest::ReportServer observation_server;
    observation_server.respond_with({ 200, ByteString { "metadata-body"sv }, {} });
    auto observation_url = URL::Parser::basic_parse(ByteString::formatted("{}/lease-metadata"sv, observation_server.endpoint())).release_value();
    auto renderer_claimed_url = URL::Parser::basic_parse("https://claimed.example/renderer-response-url"sv).release_value();
    observe_server_response(observation_server, observation_url, renderer_claimed_url, 200);

    // A redirect hop is observed as a separate RequestServer response; the final URL/fragment chain
    // remains a Fetch concern and this observation does not synthesize it.
    ReportServerTest::ReportServer redirect_observation_server;
    redirect_observation_server.respond_with({ 302, {}, ByteString { "Location: /redirect-target\r\n"sv } });
    auto redirect_request_url = URL::Parser::basic_parse(ByteString::formatted("{}/redirect-hop"sv, redirect_observation_server.endpoint())).release_value();
    auto redirect_claimed_url = URL::Parser::basic_parse("https://claimed.example/redirected#inherited"sv).release_value();
    observe_server_response(redirect_observation_server, redirect_request_url, redirect_claimed_url, 302);

    // A client ID that was never handed out belongs to no session.
    VERIFY(!app->session_for_request_server_client(-1));

    // When RequestServer restarts, every WebContent process gets a replacement client. The one for a view of the old
    // private session must keep using that session's cookies.
    auto theme = TRY(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
    app->reset_private_browsing_session();
    auto old_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    auto& old_private_session = old_private_view->page().client().session();
    app->reset_private_browsing_session();
    auto new_private_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    auto& new_private_session = new_private_view->page().client().session();
    VERIFY(&old_private_session != &new_private_session);
    VERIFY(old_private_session.session_id() != new_private_session.session_id());

    WebView::WorkerProcessManager::SharedWorkerKey old_private_worker_key {
        .is_private = WebView::IsPrivate::Yes,
        .session_id = old_private_session.session_id(),
        .storage_key = { URL::Origin::create_opaque() },
        .url = {},
        .name = {},
        .top_level_site = {},
        .has_cross_site_ancestor = false,
        .identity = {},
    };
    auto another_old_private_worker_key = old_private_worker_key;
    auto new_private_worker_key = old_private_worker_key;
    new_private_worker_key.session_id = new_private_session.session_id();
    VERIFY(old_private_worker_key == another_old_private_worker_key);
    VERIFY(!(old_private_worker_key == new_private_worker_key));

    // A cross-process frame opened by a still-live old private view must retain that exact session after reset.
    auto old_child_process = MUST(app->launch_child_frame_web_content_process(
        NonnullRefPtr<WebView::BrowsingSession>(old_private_session),
        old_private_view->traversable().remote_navigable_graph(),
        old_private_view->traversable().id(),
        old_private_view->traversable().session_history().current_entry().descriptor(),
        Web::HTML::VisibilityState::Hidden));
    VERIFY(old_child_process.client->session().session_id() == old_private_session.session_id());

    auto new_child_process = MUST(app->launch_child_frame_web_content_process(
        NonnullRefPtr<WebView::BrowsingSession>(new_private_session),
        new_private_view->traversable().remote_navigable_graph(),
        new_private_view->traversable().id(),
        new_private_view->traversable().session_history().current_entry().descriptor(),
        Web::HTML::VisibilityState::Hidden));
    VERIFY(new_child_process.client->session().session_id() == new_private_session.session_id());

    auto old_worker_process = MUST(WebView::launch_web_worker_process(Web::HTML::AgentType::DedicatedWorker, NonnullRefPtr<WebView::BrowsingSession>(old_private_session), 70'001));
    VERIFY(old_worker_process->session()->session_id() == old_private_session.session_id());
    auto new_worker_process = MUST(WebView::launch_web_worker_process(Web::HTML::AgentType::DedicatedWorker, NonnullRefPtr<WebView::BrowsingSession>(new_private_session), 70'002));
    VERIFY(new_worker_process->session()->session_id() == new_private_session.session_id());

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

    // A temporary identity belongs to the logical tab, not the current WebView ID. Deliberately
    // reuse an untracked view ID as the logical tab ID to prove those namespaces do not collide.
    auto untracked_collision_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::No);
    VERIFY(untracked_collision_view->view_id() <= static_cast<u64>(NumericLimits<i64>::max()));
    auto logical_tab_id = static_cast<WebView::SessionTabId>(untracked_collision_view->view_id());
    VERIFY(logical_tab_id > 0);
    VERIFY(!normal_session.tab_model().tab(logical_tab_id));
    MUST(normal_identity_service.set_tab_override(untracked_collision_view->view_id(), WebView::IdentityOverride {
        .context_id = 0,
        .action = WebView::IdentityPolicyAction::Native,
        .profile_id = {},
    }));

    auto selected_profile = normal_identity_service.configuration().profiles.first_matching([](auto const& profile) {
        return profile.mode == WebView::IdentityProfileMode::Replace && profile.user_agent.has_value();
    });
    VERIFY(selected_profile.has_value());
    auto tracked_profile_id = selected_profile->id;
    auto tracked_user_agent = selected_profile->user_agent;
    auto identity_lifetime_url = URL::Parser::basic_parse("https://identity-lifetime.test/"sv).value();
    MUST(normal_session.tab_model().insert_tab({
        .id = logical_tab_id,
        .window_id = 0x5142,
        .title = "Temporary identity lifetime test"_string,
        .url = URL::about_blank(),
        .lifecycle = WebView::TabLifecycle::Dormant,
    }));

    u64 replaced_view_id = 0;
    {
        auto tracked_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::No);
        replaced_view_id = tracked_view->view_id();
        // Set while untracked, then promote the same view to a logical tab. The service must migrate
        // the existing choice rather than losing it or conflating it with the colliding raw ID.
        MUST(normal_identity_service.set_tab_override(tracked_view->view_id(), WebView::IdentityOverride {
            .context_id = 0,
            .action = WebView::IdentityPolicyAction::Profile,
            .profile_id = tracked_profile_id,
        }));
        tracked_view->set_session_tab_id(logical_tab_id);
        auto tracked_identity = MUST(normal_identity_service.resolve(tracked_view->view_id(), identity_lifetime_url));
        VERIFY(tracked_identity.provenance == WebView::IdentityProvenance::TabOverride);
        VERIFY(tracked_identity.snapshot.user_agent == tracked_user_agent);
        auto untracked_identity = MUST(normal_identity_service.resolve(untracked_collision_view->view_id(), identity_lifetime_url));
        VERIFY(untracked_identity.provenance == WebView::IdentityProvenance::TabOverride);
        VERIFY(untracked_identity.snapshot.mode == Web::Identity::DocumentIdentityMode::Native);
    }

    {
        auto replacement_view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::No);
        VERIFY(replacement_view->view_id() != replaced_view_id);
        replacement_view->set_session_tab_id(logical_tab_id);
        auto replacement_identity = MUST(normal_identity_service.resolve(replacement_view->view_id(), identity_lifetime_url));
        VERIFY(replacement_identity.provenance == WebView::IdentityProvenance::TabOverride);
        VERIFY(replacement_identity.snapshot.user_agent == tracked_user_agent);
        VERIFY(normal_identity_service.tab_override(replacement_view->view_id())->profile_id == Optional<String> { tracked_profile_id });

        Vector<WebView::SessionTabId> closing_tab_ids { logical_tab_id };
        auto closed_records = MUST(normal_session.tab_model().close_snapshot(closing_tab_ids));
        VERIFY(closed_records.size() == 1);
        VERIFY(!normal_identity_service.tab_override(replacement_view->view_id()).has_value());
        // The raw numeric collision is an unrelated untracked view and keeps its own temporary choice.
        auto untracked_override = normal_identity_service.tab_override(untracked_collision_view->view_id());
        VERIFY(untracked_override.has_value());
        VERIFY(untracked_override->action == WebView::IdentityPolicyAction::Native);
    }

    auto normal_configuration_before_private_edit = normal_identity_service.configuration();
    auto normal_configuration_bytes_before_private_edit = MUST(WebView::IdentityPolicyConfigurationCodec::encode(normal_configuration_before_private_edit));
    auto normal_service_revision_before_private_edit = normal_identity_service.revision();
    auto normal_untracked_override_before_private_edit = normal_identity_service.tab_override(untracked_collision_view->view_id());
    VERIFY(normal_untracked_override_before_private_edit.has_value());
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
    auto normal_untracked_override_after_private_edit = normal_identity_service.tab_override(untracked_collision_view->view_id());
    VERIFY(normal_untracked_override_after_private_edit.has_value());
    VERIFY(normal_untracked_override_after_private_edit->context_id == normal_untracked_override_before_private_edit->context_id);
    VERIFY(normal_untracked_override_after_private_edit->action == normal_untracked_override_before_private_edit->action);
    VERIFY(normal_untracked_override_after_private_edit->profile_id == normal_untracked_override_before_private_edit->profile_id);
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

    outln("PASS: RequestServer clients use the cookies of the browsing session they were created for");
    return 0;
}
