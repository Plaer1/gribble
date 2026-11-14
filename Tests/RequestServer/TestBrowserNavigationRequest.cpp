/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Vector.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/Socket.h>
#include <LibCore/System.h>
#include <LibCore/TCPServer.h>
#include <LibHTTP/Cache/CacheMode.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibIPC/ConnectionToServer.h>
#include <LibIPC/Transport.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibRequests/RequestControlClient.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibURL/Site.h>
#include <RequestServer/IsPrivate.h>
#include <RequestServer/RequestServerControlClientEndpoint.h>
#include <RequestServer/RequestServerControlEndpoint.h>

#include <sys/socket.h>
#include <sys/wait.h>
#include <errno.h>

namespace {

static HTTP::Cookie::SameSiteContext same_site_top_level_get()
{
    return {
        .status = HTTP::Cookie::SameSiteStatus::SameSite,
        .is_top_level_navigation = true,
        .is_safe_method = true,
    };
}

static ErrorOr<NonnullRefPtr<Requests::RequestClient>> connect_browser_client(Requests::RequestControlClient& client, RequestServer::IsPrivate is_private = RequestServer::IsPrivate::No)
{
    auto response = client.connect_browser_client(is_private);
    if (response.client_id() < 0)
        return Error::from_string_literal("failed to create BrowserUI client");
    auto transport = TRY(response.take_handle().create_transport());
    return make_ref_counted<Requests::RequestClient>(move(transport), response.client_id());
}

static ErrorOr<NonnullRefPtr<Requests::RequestClient>> connect_ordinary_client(Requests::RequestControlClient& client, RequestServer::SiteBinding site_binding = RequestServer::SiteBinding::Unrestricted)
{
    auto response = client.connect_new_client(RequestServer::IsPrivate::No, site_binding);
    if (response.client_id() < 0)
        return Error::from_string_literal("failed to create ordinary client");
    auto transport = TRY(response.take_handle().create_transport());
    return make_ref_counted<Requests::RequestClient>(move(transport), response.client_id());
}

static ByteString request_server_path()
{
    auto directory = LexicalPath::dirname(MUST(Core::System::current_executable_path()));
#if defined(AK_OS_WINDOWS)
    return LexicalPath::join(directory, "RequestServer.exe"sv).string();
#else
    return LexicalPath::join(directory, "../libexec/RequestServer"sv).string();
#endif
}

class RequestServerProcess {
public:
    RequestServerProcess()
    {
        int sockets[2] {};
        MUST(Core::System::socketpair(AF_LOCAL, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets));
        ArmedScopeGuard close_parent_socket = [&] { (void)Core::System::close(sockets[0]); };
        ArmedScopeGuard close_child_socket = [&] { (void)Core::System::close(sockets[1]); };

        Vector<ByteString> environment;
        for (auto** variable = Core::Environment::raw_environ(); *variable; ++variable) {
            auto entry = Core::Environment::Entry::from_chars(*variable);
            if (entry.name == "SOCKET_TAKEOVER"sv)
                continue;
            environment.append(ByteString(entry.full_entry));
        }
        environment.append(ByteString::formatted("SOCKET_TAKEOVER=ipc:{}", sockets[1]));

        Vector<ByteString> arguments {
            "--http-disk-cache-mode=disabled"sv,
            "--test-mode"sv,
        };
        auto path = request_server_path();
        auto process = MUST(Core::Process::spawn({
            .executable = path,
            .die_with_parent = true,
            .arguments = arguments,
            .environment = move(environment),
            .file_actions = { Core::FileAction::DupFd { .write_fd = sockets[1], .fd = sockets[1] }, Core::FileAction::CloseFile { .fd = sockets[0] } },
        }));
        m_process = move(process);

        MUST(Core::System::close(sockets[1]));
        close_child_socket.disarm();
        auto socket = MUST(Core::LocalSocket::adopt_fd(sockets[0]));
        close_parent_socket.disarm();
        MUST(socket->set_blocking(false));
        auto transport = make<IPC::Transport>(move(socket));
        m_control = make_ref_counted<Requests::RequestControlClient>(move(transport));
    }

    ~RequestServerProcess()
    {
        if (!m_process.has_value())
            return;

        auto pid = m_process->pid();
        auto has_exited = [pid] {
            siginfo_t status {};
            if (::waitid(P_PID, static_cast<id_t>(pid), &status, WEXITED | WNOHANG | WNOWAIT) == 0)
                return status.si_pid == pid;
            return errno == ECHILD;
        };
        auto wait_bounded = [&](AK::Duration duration) {
            auto deadline = MonotonicTime::now() + duration;
            while (MonotonicTime::now() < deadline) {
                if (has_exited())
                    return true;
                (void)Core::System::sleep_ms(5);
            }
            return has_exited();
        };

        if (!has_exited())
            (void)Core::Process::terminate_process(pid, Core::Process::TerminationMode::Graceful);
        if (!wait_bounded(AK::Duration::from_seconds(2)) && !has_exited())
            (void)Core::Process::terminate_process(pid, Core::Process::TerminationMode::Forceful);
        if (!wait_bounded(AK::Duration::from_seconds(2))) {
            EXPECT(false);
            return;
        }
        (void)m_process->wait_for_termination();
    }

    Requests::RequestControlClient& control() { return *m_control; }

private:
    Optional<Core::Process> m_process;
    RefPtr<Requests::RequestControlClient> m_control;
};

class LoopbackResponseServer {
public:
    explicit LoopbackResponseServer(u32 status_code = 200, bool hold_response_body = false, StringView additional_response_headers = {})
        : m_status_code(status_code)
        , m_hold_response_body(hold_response_body)
        , m_additional_response_headers(additional_response_headers)
    {
        m_server = MUST(Core::TCPServer::try_create());
        MUST(m_server->listen(IPv4Address { 127, 0, 0, 1 }, 0));
        m_server->on_ready_to_accept = [this] {
            auto socket = MUST(m_server->accept());
            MUST(socket->set_blocking(false));
            auto connection = make<Connection>(move(socket));
            auto* connection_ptr = connection.ptr();
            connection_ptr->socket->on_ready_to_read = [this, connection_ptr] { read_request(*connection_ptr); };
            m_connections.append(move(connection));
        };
    }

    URL::URL url() const
    {
        return URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/navigation", *m_server->local_port())).release_value();
    }

    size_t request_count() const { return m_request_count; }
    ByteString const& request_line() const { return m_request_line; }

private:
    struct Connection {
        AK_ALLOC_WITH_KMALLOC;

        explicit Connection(NonnullOwnPtr<Core::TCPSocket> socket)
            : socket(move(socket))
        {
        }

        NonnullOwnPtr<Core::TCPSocket> socket;
        ByteBuffer request_bytes;
        bool completed { false };
    };

    void read_request(Connection& connection)
    {
        u8 buffer[4096];
        while (!connection.completed) {
            auto bytes = connection.socket->read_some({ buffer, sizeof(buffer) });
            if (bytes.is_error()) {
                if (bytes.error().code() == EAGAIN || bytes.error().code() == EWOULDBLOCK)
                    return;
                connection.completed = true;
                connection.socket->close();
                return;
            }
            if (bytes.value().is_empty()) {
                if (connection.socket->is_eof()) {
                    connection.completed = true;
                    connection.socket->close();
                }
                return;
            }
            if (bytes.value().size() > 16 * KiB - connection.request_bytes.size()) {
                connection.completed = true;
                connection.socket->close();
                return;
            }
            MUST(connection.request_bytes.try_append(bytes.value()));

            StringView request { reinterpret_cast<char const*>(connection.request_bytes.data()), connection.request_bytes.size() };
            auto headers_end = request.find("\r\n\r\n"sv);
            if (!headers_end.has_value())
                continue;
            auto line_end = request.find("\r\n"sv);
            if (!line_end.has_value()) {
                connection.completed = true;
                connection.socket->close();
                return;
            }

            m_request_line = ByteString(request.substring_view(0, *line_end));
            connection.completed = true;
            MUST(connection.socket->set_blocking(true));
            if (m_hold_response_body) {
                auto response = m_status_code == 302
                    ? "HTTP/1.1 302 Found\r\nLocation: /redirect-target\r\nContent-Length: 1000\r\n"sv
                    : "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n"sv;
                auto head = ByteString::formatted("{}X-Browser-Request: yes\r\n{}Connection: keep-alive\r\n\r\n", response, m_additional_response_headers);
                MUST(connection.socket->write_until_depleted(head.bytes()));
                MUST(connection.socket->set_blocking(false));
            } else {
                auto response = m_status_code == 302
                    ? ByteString::formatted("HTTP/1.1 302 Found\r\nLocation: /redirect-target\r\nContent-Length: 6\r\nX-Browser-Request: yes\r\n{}Connection: close\r\n\r\nactual", m_additional_response_headers)
                    : ByteString::formatted("HTTP/1.1 {} Test\r\nContent-Length: 6\r\nX-Browser-Request: yes\r\n{}Connection: close\r\n\r\nactual", m_status_code, m_additional_response_headers);
                MUST(connection.socket->write_until_depleted(response.bytes()));
                connection.socket->close();
            }
            ++m_request_count;
        }
    }

    RefPtr<Core::TCPServer> m_server;
    Vector<NonnullOwnPtr<Connection>> m_connections;
    size_t m_request_count { 0 };
    ByteString m_request_line;
    u32 m_status_code { 200 };
    bool m_hold_response_body { false };
    ByteString m_additional_response_headers;
};

static HTTP::NetworkIsolationKey top_level_key_for(URL::URL const& url)
{
    auto site = URL::Site::serialize_for_partitioning(url.origin()).release_value();
    return HTTP::NetworkIsolationKey {
        .top_level_site = site,
        .frame_site = site,
        .is_cross_site_main_frame_navigation = true,
    };
}

template<typename Condition>
static bool spin_until(Core::EventLoop& event_loop, Condition&& condition, AK::Duration timeout)
{
    auto deadline = MonotonicTime::now() + timeout;
    while (MonotonicTime::now() < deadline) {
        (void)event_loop.pump(Core::EventLoop::WaitMode::PollForEvents);
        if (condition())
            return true;
        (void)Core::System::sleep_ms(1);
    }
    return condition();
}

static bool wait_for_browser_navigation_headers(Core::EventLoop& event_loop, Requests::RequestClient& issuer, u64 request_id)
{
    return spin_until(event_loop, [&] {
        auto metadata = issuer.browser_navigation_metadata(request_id);
        return !metadata.is_error() && metadata.value().has_value() && metadata.value()->headers_ready;
    }, AK::Duration::from_seconds(5));
}

}

TEST_CASE(browser_navigation_uses_real_request_client_and_retains_body_until_adoption)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    LoopbackResponseServer http_server;

    auto browser_client = MUST(connect_browser_client(server.control()));
    auto other_browser_client = MUST(connect_browser_client(server.control()));
    auto consumer_client = MUST(connect_ordinary_client(server.control()));
    auto attacker_client = MUST(connect_ordinary_client(server.control()));
    auto private_browser_client = MUST(connect_browser_client(server.control(), RequestServer::IsPrivate::Yes));
    auto url = http_server.url();
    auto key = top_level_key_for(url);

    auto attacker_start = attacker_client->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer_client->request_server_client_id(), Core::System::getpid(), 1);
    EXPECT(attacker_start.is_error());
    auto private_start = private_browser_client->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer_client->request_server_client_id(), Core::System::getpid(), 1);
    EXPECT(private_start.is_error());
    EXPECT(browser_client->request_server_client_id() != other_browser_client->request_server_client_id());
    auto mismatched_key = top_level_key_for(URL::Parser::basic_parse("http://example.com/"sv).release_value());
    auto mismatched_start = browser_client->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, move(mismatched_key), HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer_client->request_server_client_id(), Core::System::getpid(), 1);
    EXPECT(mismatched_start.is_error());
    auto retry_refused_id = browser_client->send_sync_but_allow_failure<Messages::RequestServer::StartBrowserNavigation>(
        0, url, Vector<HTTP::Header> {}, HTTP::CacheMode::NoStore, key,
        HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), false, Optional<HTTP::Cookie::SameSiteStatus> {}, consumer_client->request_server_client_id(), Core::System::getpid(), 1);
    VERIFY(retry_refused_id);
    EXPECT(!retry_refused_id->accepted());
    auto refused_id_metadata = browser_client->browser_navigation_metadata(0);
    VERIFY(!refused_id_metadata.is_error());
    EXPECT(!refused_id_metadata.value().has_value());
    EXPECT_EQ(http_server.request_count(), 0u);

    auto started = browser_client->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer_client->request_server_client_id(), Core::System::getpid(), 1);
    VERIFY(!started.is_error());
    auto browser_request = started.release_value();
    EXPECT(browser_request);
    EXPECT(browser_request->has_transfer_lease());
    EXPECT(!browser_request->is_finished());

    EXPECT(spin_until(event_loop, [&] { return http_server.request_count() == 1; }, AK::Duration::from_seconds(5)));

    Optional<Requests::RequestClient::BrowserNavigationMetadata> metadata_value;
    bool metadata_query_failed = false;
    EXPECT(spin_until(event_loop, [&] {
        auto metadata = browser_client->browser_navigation_metadata(browser_request->id());
        if (metadata.is_error()) {
            metadata_query_failed = true;
            return true;
        }
        if (!metadata.value().has_value() || !metadata.value()->headers_ready)
            return false;
        metadata_value = metadata.release_value();
        return true;
    }, AK::Duration::from_seconds(5)));
    EXPECT(!metadata_query_failed);
    VERIFY(metadata_value.has_value());
    EXPECT_EQ(metadata_value->method, "GET"sv);
    EXPECT(metadata_value->status_code.has_value() && *metadata_value->status_code == 200);
    EXPECT(metadata_value->headers_ready);
    bool has_test_header = false;
    for (auto const& header : metadata_value->response_headers) {
        if (header.name.equals_ignoring_ascii_case("X-Browser-Request"sv) && header.value == "yes"sv)
            has_test_header = true;
    }
    EXPECT(has_test_header);

    // A distinct BrowserUI connection has the same role but a different issuer identity; it cannot query or cancel the
    // first issuer's key, even when it knows the local request ID.
    auto other_issuer_metadata = other_browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!other_issuer_metadata.is_error());
    EXPECT(!other_issuer_metadata.value().has_value());
    auto other_issuer_cancel = other_browser_client->cancel_browser_navigation(browser_request->id());
    VERIFY(!other_issuer_cancel.is_error());
    EXPECT(!other_issuer_cancel.value());
    auto issuer_record_after_denial = browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!issuer_record_after_denial.is_error());
    EXPECT(issuer_record_after_denial.value().has_value());
    EXPECT_EQ(http_server.request_count(), 1u);

    bool rejected_adoption_finished = false;
    Optional<Requests::NetworkError> rejected_adoption_error;
    auto rejected_adoption = attacker_client->adopt_request(browser_client->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    rejected_adoption->set_unbuffered_request_callbacks({}, {}, {}, [&](u64, auto const&, auto const& error) {
        rejected_adoption_finished = true;
        rejected_adoption_error = error;
    });
    EXPECT(spin_until(event_loop, [&] { return rejected_adoption_finished; }, AK::Duration::from_seconds(2)));
    EXPECT(rejected_adoption_error.has_value() && *rejected_adoption_error == Requests::NetworkError::Unknown);
    auto still_owned = browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!still_owned.is_error());
    EXPECT(still_owned.value().has_value());
    auto attacker_metadata = attacker_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!attacker_metadata.is_error());
    EXPECT(!attacker_metadata.value().has_value());
    auto attacker_cancel = attacker_client->cancel_browser_navigation(browser_request->id());
    VERIFY(!attacker_cancel.is_error());
    EXPECT(!attacker_cancel.value());

    // A replay of the original issuer/request key is rejected without replacing the accepted broker object or issuing
    // a second network request. This deliberately bypasses RequestClient's monotonic local ID allocator.
    auto replay = browser_client->send_sync_but_allow_failure<Messages::RequestServer::StartBrowserNavigation>(
        browser_request->id(), url, Vector<HTTP::Header> {}, HTTP::CacheMode::NoStore, key,
        HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), false, Optional<HTTP::Cookie::SameSiteStatus> {}, consumer_client->request_server_client_id(), Core::System::getpid(), 1);
    VERIFY(replay);
    EXPECT(!replay->accepted());
    EXPECT_EQ(http_server.request_count(), 1u);
    auto after_replay = browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!after_replay.is_error());
    EXPECT(after_replay.value().has_value());
    auto other_issuer_after_transfer = other_browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!other_issuer_after_transfer.is_error());
    EXPECT(!other_issuer_after_transfer.value().has_value());
    auto other_issuer_cancel_after_transfer = other_browser_client->cancel_browser_navigation(browser_request->id());
    VERIFY(!other_issuer_cancel_after_transfer.is_error());
    EXPECT(!other_issuer_cancel_after_transfer.value());
    auto original_issuer_after_transfer_denial = browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!original_issuer_after_transfer_denial.is_error());
    EXPECT(original_issuer_after_transfer_denial.value().has_value());

    ByteBuffer received_body;
    bool consumer_finished = false;
    Optional<Requests::NetworkError> consumer_error;
    auto adopted = consumer_client->adopt_request(browser_client->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    adopted->set_unbuffered_request_callbacks(
        [](auto, auto, auto const&, auto) { },
        [&](Requests::ResponseData data) { MUST(received_body.try_append(data.bytes())); },
        [&](Core::ImmutableBytes data) { MUST(received_body.try_append(data.bytes())); },
        [&](u64, auto const&, auto const& error) {
            consumer_finished = true;
            consumer_error = error;
        });

    EXPECT(spin_until(event_loop, [&] { return consumer_finished; }, AK::Duration::from_seconds(5)));
    EXPECT(!consumer_error.has_value());
    auto body_text = StringView { reinterpret_cast<char const*>(received_body.data()), received_body.size() };
    EXPECT(body_text == "actual"sv);
    EXPECT(!browser_request->has_transfer_lease());

    consumer_client->release_request_transfer_lease({ browser_client->request_server_client_id(), browser_request->id() });
    auto export_attempt = consumer_client->export_request(*adopted);
    EXPECT(export_attempt.is_error());
    auto after_unsupported_operations = browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!after_unsupported_operations.is_error());
    EXPECT(after_unsupported_operations.value().has_value());

    auto canceled = browser_client->cancel_browser_navigation(browser_request->id());
    VERIFY(!canceled.is_error());
    EXPECT(canceled.value());
    EXPECT(spin_until(event_loop, [&] { return !adopted->has_transfer_lease(); }, AK::Duration::from_seconds(2)));
    auto retired = browser_client->browser_navigation_metadata(browser_request->id());
    VERIFY(!retired.is_error());
    EXPECT(!retired.value().has_value());

    // Stop from the current owner retires a transferred broker object, even after its response completed.
    auto stop_started = browser_client->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer_client->request_server_client_id(), Core::System::getpid(), 2);
    VERIFY(!stop_started.is_error());
    auto stop_request = stop_started.release_value();
    EXPECT(spin_until(event_loop, [&] { return http_server.request_count() == 2; }, AK::Duration::from_seconds(5)));
    auto stop_adopted = consumer_client->adopt_request(browser_client->request_server_client_id(), stop_request->id(), Requests::RequestClient::TransferLease::Yes);
    EXPECT(spin_until(event_loop, [&] { return stop_adopted->is_finished(); }, AK::Duration::from_seconds(5)));
    EXPECT(stop_adopted->stop());
    EXPECT(spin_until(event_loop, [&] {
        auto metadata = browser_client->browser_navigation_metadata(stop_request->id());
        return !metadata.is_error() && !metadata.value().has_value();
    }, AK::Duration::from_seconds(2)));
    EXPECT_EQ(http_server.request_count(), 2u);
}

TEST_CASE(browser_navigation_seals_one_final_consumer_and_releases_the_same_body)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    LoopbackResponseServer http_server;
    auto issuer = MUST(connect_browser_client(server.control()));
    auto other_issuer = MUST(connect_browser_client(server.control()));
    auto private_issuer = MUST(connect_browser_client(server.control(), RequestServer::IsPrivate::Yes));
    auto population = MUST(connect_ordinary_client(server.control()));
    auto final_consumer = MUST(connect_ordinary_client(server.control()));
    auto attacker = MUST(connect_ordinary_client(server.control(), RequestServer::SiteBinding::Bound));
    auto url = http_server.url();
    auto key = top_level_key_for(url);
    key.is_cross_site_main_frame_navigation = false;

    auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(),
        population->request_server_client_id(), Core::System::getpid(), 11);
    VERIFY(!started.is_error());
    auto browser_request = started.release_value();
    EXPECT(wait_for_browser_navigation_headers(event_loop, *issuer, browser_request->id()));

    // Move through the permitted population client, then let the UI issuer reclaim the exact lease before sealing.
    auto population_request = population->adopt_request(issuer->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    // Keep the response body with the issuer while the population client only observes the head.
    population_request->set_body_delivery_paused(true);
    bool population_headers = false;
    population_request->set_unbuffered_request_callbacks(
        [&](auto, auto, auto const&, auto) { population_headers = true; },
        {}, {}, {});
    EXPECT(spin_until(event_loop, [&] { return population_headers; }, AK::Duration::from_seconds(3)));
    auto reclaimed_request = issuer->adopt_request(issuer->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    // The issuer's placeholder must not drain the response before the sealed final consumer adopts it.
    reclaimed_request->set_body_delivery_paused(true);
    EXPECT(reclaimed_request->has_transfer_lease());
    EXPECT(!issuer->seal_browser_navigation(browser_request->id(), attacker->request_server_client_id()).value());
    EXPECT(!other_issuer->seal_browser_navigation(browser_request->id(), final_consumer->request_server_client_id()).value());
    EXPECT(!private_issuer->seal_browser_navigation(browser_request->id(), final_consumer->request_server_client_id()).value());
    EXPECT(issuer->seal_browser_navigation(browser_request->id(), final_consumer->request_server_client_id()).value());
    EXPECT(!issuer->seal_browser_navigation(browser_request->id(), final_consumer->request_server_client_id()).value());

    bool stale_consumer_finished = false;
    auto stale_consumer_request = population->adopt_request(issuer->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    stale_consumer_request->set_unbuffered_request_callbacks({}, {}, {}, [&](u64, auto const&, auto const& error) {
        stale_consumer_finished = error.has_value();
    });
    EXPECT(spin_until(event_loop, [&] { return stale_consumer_finished; }, AK::Duration::from_seconds(2)));

    auto final_request = final_consumer->adopt_request(issuer->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    ByteBuffer received_body;
    bool final_finished = false;
    Optional<Requests::NetworkError> final_error;
    final_request->set_unbuffered_request_callbacks(
        [](auto, auto, auto const&, auto) { },
        [&](Requests::ResponseData data) { MUST(received_body.try_append(data.bytes())); },
        [&](Core::ImmutableBytes data) { MUST(received_body.try_append(data.bytes())); },
        [&](u64, auto const&, auto const& error) { final_finished = true; final_error = error; });
    EXPECT(spin_until(event_loop, [&] { return final_finished; }, AK::Duration::from_seconds(5)));
    EXPECT(!final_error.has_value());
    auto received_body_view = StringView { reinterpret_cast<char const*>(received_body.data()), received_body.size() };
    EXPECT_EQ(received_body_view, "actual"sv);
    auto metadata = issuer->browser_navigation_metadata(browser_request->id());
    VERIFY(!metadata.is_error());
    EXPECT(metadata.value().has_value());
    EXPECT_EQ(http_server.request_count(), 1u);

    bool final_replay_finished = false;
    auto final_replay = final_consumer->adopt_request(issuer->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    final_replay->set_unbuffered_request_callbacks({}, {}, {}, [&](u64, auto const&, auto const& error) { final_replay_finished = error.has_value(); });
    EXPECT(spin_until(event_loop, [&] { return final_replay_finished; }, AK::Duration::from_seconds(2)));
    final_request->release_transfer_lease();
    EXPECT(spin_until(event_loop, [&] {
        auto current = issuer->browser_navigation_metadata(browser_request->id());
        return !current.is_error() && !current.value().has_value();
    }, AK::Duration::from_seconds(2)));
    EXPECT_EQ(http_server.request_count(), 1u);

    // Download handoff retires only the broker record; the issuer still owns and can consume the same response body.
    auto download_started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(),
        population->request_server_client_id(), Core::System::getpid(), 12);
    VERIFY(!download_started.is_error());
    auto download_request = download_started.release_value();
    ByteBuffer download_body;
    bool download_finished = false;
    Optional<Requests::NetworkError> download_error;
    download_request->set_unbuffered_request_callbacks(
        [](auto, auto, auto const&, auto) { },
        [&](Requests::ResponseData data) { MUST(download_body.try_append(data.bytes())); },
        [&](Core::ImmutableBytes data) { MUST(download_body.try_append(data.bytes())); },
        [&](u64, auto const&, auto const& error) { download_finished = true; download_error = error; });
    EXPECT(wait_for_browser_navigation_headers(event_loop, *issuer, download_request->id()));
    EXPECT(issuer->finish_browser_navigation_as_download(download_request->id()).value());
    EXPECT(!issuer->finish_browser_navigation_as_download(download_request->id()).value());
    download_request->release_transfer_lease();
    download_request->resume_body_delivery();
    EXPECT(spin_until(event_loop, [&] { return download_finished; }, AK::Duration::from_seconds(5)));
    EXPECT(!download_error.has_value());
    auto download_body_view = StringView { reinterpret_cast<char const*>(download_body.data()), download_body.size() };
    EXPECT_EQ(download_body_view, "actual"sv);
    EXPECT_EQ(http_server.request_count(), 2u);
}

TEST_CASE(browser_navigation_retains_bounded_redirect_metadata_after_permitted_consumer_stop)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    // This Request implementation exposes response headers when the response transfer completes, so provide a bounded
    // body and close the response instead of leaving a redirect with an unfinished Content-Length forever.
    LoopbackResponseServer http_server { 302 };
    auto issuer = MUST(connect_browser_client(server.control()));
    auto consumer = MUST(connect_ordinary_client(server.control()));
    auto url = http_server.url();
    auto key = top_level_key_for(url);
    auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(),
        consumer->request_server_client_id(), Core::System::getpid(), 21);
    VERIFY(!started.is_error());
    auto browser_request = started.release_value();
    VERIFY(wait_for_browser_navigation_headers(event_loop, *issuer, browser_request->id()));
    auto adopted = consumer->adopt_request(issuer->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    bool headers_arrived = false;
    adopted->set_unbuffered_request_callbacks([&](auto, auto, auto const&, auto) { headers_arrived = true; }, {}, {}, {});
    VERIFY(spin_until(event_loop, [&] { return headers_arrived; }, AK::Duration::from_seconds(3)));
    EXPECT(adopted->stop());

    auto metadata_result = issuer->browser_navigation_metadata(browser_request->id());
    VERIFY(!metadata_result.is_error());
    VERIFY(metadata_result.value().has_value());
    EXPECT(metadata_result.value()->headers_ready);
    EXPECT(metadata_result.value()->status_code.has_value() && *metadata_result.value()->status_code == 302);
    EXPECT(metadata_result.value()->response_headers.first_matching([](auto const& header) {
        return header.name.equals_ignoring_ascii_case("Location"sv) && header.value == "/redirect-target"sv;
    }).has_value());
    EXPECT_EQ(http_server.request_count(), 1u);

    bool bodyless_adoption_finished = false;
    auto bodyless_adoption = consumer->adopt_request(issuer->request_server_client_id(), browser_request->id(), Requests::RequestClient::TransferLease::Yes);
    bodyless_adoption->set_unbuffered_request_callbacks({}, {}, {}, [&](u64, auto const&, auto const& error) { bodyless_adoption_finished = error.has_value(); });
    EXPECT(spin_until(event_loop, [&] { return bodyless_adoption_finished; }, AK::Duration::from_seconds(2)));
    auto still_classifiable = issuer->browser_navigation_metadata(browser_request->id());
    VERIFY(!still_classifiable.is_error());
    EXPECT(still_classifiable.value().has_value());
    EXPECT_EQ(*still_classifiable.value()->status_code, 302u);

    EXPECT(issuer->cancel_browser_navigation(browser_request->id()).value());
    auto retired = issuer->browser_navigation_metadata(browser_request->id());
    VERIFY(!retired.is_error());
    EXPECT(!retired.value().has_value());
    EXPECT_EQ(http_server.request_count(), 1u);
}

TEST_CASE(browser_navigation_cancels_when_permitted_consumer_disconnects_before_adoption)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    LoopbackResponseServer http_server;
    auto issuer = MUST(connect_browser_client(server.control()));
    auto consumer = MUST(connect_ordinary_client(server.control()));
    auto url = http_server.url();
    auto key = top_level_key_for(url);

    auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer->request_server_client_id(), Core::System::getpid(), 1);
    VERIFY(!started.is_error());
    auto request = started.release_value();
    EXPECT(spin_until(event_loop, [&] { return http_server.request_count() == 1; }, AK::Duration::from_seconds(5)));
    EXPECT(wait_for_browser_navigation_headers(event_loop, *issuer, request->id()));

    consumer->shutdown();
    EXPECT(spin_until(event_loop, [&] {
        auto metadata = issuer->browser_navigation_metadata(request->id());
        return !metadata.is_error() && !metadata.value().has_value();
    }, AK::Duration::from_seconds(3)));
    EXPECT(spin_until(event_loop, [&] { return !request->has_transfer_lease(); }, AK::Duration::from_seconds(2)));
    auto cancel_after_consumer_death = issuer->cancel_browser_navigation(request->id());
    VERIFY(!cancel_after_consumer_death.is_error());
    EXPECT(!cancel_after_consumer_death.value());
    EXPECT_EQ(http_server.request_count(), 1u);
}

TEST_CASE(browser_navigation_cancels_when_current_owner_disconnects_after_adoption)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    LoopbackResponseServer http_server;
    auto issuer = MUST(connect_browser_client(server.control()));
    auto consumer = MUST(connect_ordinary_client(server.control()));
    auto url = http_server.url();
    auto key = top_level_key_for(url);

    auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer->request_server_client_id(), Core::System::getpid(), 1);
    VERIFY(!started.is_error());
    auto request = started.release_value();
    EXPECT(spin_until(event_loop, [&] { return http_server.request_count() == 1; }, AK::Duration::from_seconds(5)));
    EXPECT(wait_for_browser_navigation_headers(event_loop, *issuer, request->id()));

    auto adopted = consumer->adopt_request(issuer->request_server_client_id(), request->id(), Requests::RequestClient::TransferLease::Yes);
    Optional<Requests::NetworkError> local_disconnect_error;
    adopted->set_unbuffered_request_callbacks({}, {}, {}, [&](u64, auto const&, auto const& error) {
        local_disconnect_error = error;
    });
    EXPECT(spin_until(event_loop, [&] {
        auto response_url = adopted->server_response_request_url();
        auto status = adopted->server_response_status_code();
        return response_url.has_value() && response_url->serialize() == url.serialize()
            && status.has_value() && *status == 200 && !request->has_transfer_lease();
    }, AK::Duration::from_seconds(5)));
    consumer->shutdown();
    EXPECT(spin_until(event_loop, [&] {
        auto metadata = issuer->browser_navigation_metadata(request->id());
        return !metadata.is_error() && !metadata.value().has_value();
    }, AK::Duration::from_seconds(3)));
    EXPECT(spin_until(event_loop, [&] {
        return local_disconnect_error.has_value() && *local_disconnect_error == Requests::NetworkError::RequestServerDied;
    }, AK::Duration::from_seconds(2)));
    EXPECT_EQ(http_server.request_count(), 1u);
}

TEST_CASE(browser_navigation_issuer_disconnect_after_transfer_retires_current_owner_lease)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    LoopbackResponseServer http_server;
    auto issuer = MUST(connect_browser_client(server.control()));
    auto consumer = MUST(connect_ordinary_client(server.control()));
    auto url = http_server.url();
    auto key = top_level_key_for(url);

    auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer->request_server_client_id(), Core::System::getpid(), 1);
    VERIFY(!started.is_error());
    auto request = started.release_value();
    EXPECT(spin_until(event_loop, [&] { return http_server.request_count() == 1; }, AK::Duration::from_seconds(5)));
    EXPECT(wait_for_browser_navigation_headers(event_loop, *issuer, request->id()));

    auto adopted = consumer->adopt_request(issuer->request_server_client_id(), request->id(), Requests::RequestClient::TransferLease::Yes);
    EXPECT(spin_until(event_loop, [&] {
        auto response_url = adopted->server_response_request_url();
        auto status = adopted->server_response_status_code();
        return response_url.has_value() && response_url->serialize() == url.serialize()
            && status.has_value() && *status == 200 && !request->has_transfer_lease();
    }, AK::Duration::from_seconds(5)));
    issuer->shutdown();
    EXPECT(spin_until(event_loop, [&] { return !adopted->has_transfer_lease(); }, AK::Duration::from_seconds(3)));
    EXPECT_EQ(http_server.request_count(), 1u);
}

TEST_CASE(browser_navigation_metadata_preserves_large_response_policy_headers_with_response_only_bounds)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    auto issuer = MUST(connect_browser_client(server.control()));
    auto consumer = MUST(connect_ordinary_client(server.control()));

    for (auto header_value_size : { 12'401u, 32'768u }) {
        auto header_value = ByteString::repeated('a', header_value_size);
        auto additional_headers = ByteString::formatted("Content-Security-Policy: {}\r\n", header_value);
        LoopbackResponseServer http_server { 200, false, additional_headers };
        auto url = http_server.url();
        auto key = top_level_key_for(url);
        auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No,
            same_site_top_level_get(), consumer->request_server_client_id(), Core::System::getpid(), header_value_size);
        VERIFY(!started.is_error());
        auto request = started.release_value();

        Optional<Requests::RequestClient::BrowserNavigationMetadata> metadata;
        EXPECT(spin_until(event_loop, [&] {
            auto response = issuer->browser_navigation_metadata(request->id());
            if (response.is_error() || !response.value().has_value() || !response.value()->headers_ready)
                return false;
            metadata = response.release_value();
            return true;
        }, AK::Duration::from_seconds(5)));
        VERIFY(metadata.has_value());
        auto csp = metadata->response_headers.first_matching([](auto const& header) {
            return header.name.equals_ignoring_ascii_case("Content-Security-Policy"sv);
        });
        VERIFY(csp.has_value());
        EXPECT_EQ(csp->value.length(), header_value_size);
        EXPECT(csp->value == header_value);
        EXPECT_EQ(http_server.request_count(), 1u);
        EXPECT(issuer->cancel_browser_navigation(request->id()).value());
    }

    auto over_limit_headers = ByteString::formatted(
        "X-One: {}\r\nX-Two: {}\r\nX-Three: {}\r\n",
        ByteString::repeated('a', 24 * KiB),
        ByteString::repeated('b', 24 * KiB),
        ByteString::repeated('c', 17 * KiB));
    LoopbackResponseServer http_server { 200, false, over_limit_headers };
    auto url = http_server.url();
    auto key = top_level_key_for(url);
    auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No,
        same_site_top_level_get(), consumer->request_server_client_id(), Core::System::getpid(), 65);
    VERIFY(!started.is_error());
    auto request = started.release_value();
    bool metadata_rejected = false;
    EXPECT(spin_until(event_loop, [&] {
        auto response = issuer->browser_navigation_metadata(request->id());
        metadata_rejected = response.is_error();
        return metadata_rejected;
    }, AK::Duration::from_seconds(5)));
    EXPECT(metadata_rejected);
    EXPECT_EQ(http_server.request_count(), 1u);
    EXPECT(issuer->cancel_browser_navigation(request->id()).value());

    StringBuilder many_headers_builder;
    for (size_t i = 0; i < 257; ++i)
        many_headers_builder.append("X-Count: value\r\n"sv);
    auto many_headers = MUST(many_headers_builder.to_string());
    LoopbackResponseServer count_server { 200, false, many_headers };
    auto count_url = count_server.url();
    auto count_key = top_level_key_for(count_url);
    auto count_started = issuer->start_browser_navigation(count_url, {}, HTTP::CacheMode::NoStore, count_key, HTTP::Cookie::IncludeCredentials::No,
        same_site_top_level_get(), consumer->request_server_client_id(), Core::System::getpid(), 66);
    VERIFY(!count_started.is_error());
    auto count_request = count_started.release_value();
    bool count_metadata_rejected = false;
    EXPECT(spin_until(event_loop, [&] {
        auto response = issuer->browser_navigation_metadata(count_request->id());
        count_metadata_rejected = response.is_error();
        return count_metadata_rejected;
    }, AK::Duration::from_seconds(5)));
    EXPECT(count_metadata_rejected);
    EXPECT_EQ(count_server.request_count(), 1u);
    EXPECT(issuer->cancel_browser_navigation(count_request->id()).value());
}

TEST_CASE(browser_navigation_enforces_per_issuer_record_cap_and_reuses_retired_capacity)
{
    Core::EventLoop event_loop;
    RequestServerProcess server;
    LoopbackResponseServer http_server;
    auto issuer = MUST(connect_browser_client(server.control()));
    auto consumer = MUST(connect_ordinary_client(server.control()));
    auto url = http_server.url();
    auto key = top_level_key_for(url);
    Vector<RefPtr<Requests::Request>> requests;
    requests.ensure_capacity(64);

    // A local input-bound failure has not contacted the server, so it must not
    // be confused with a trustworthy negative admission acknowledgement.
    auto oversized_headers = HTTP::HeaderList::create({ { "X-Test"sv, ByteString::repeated('x', 8 * KiB + 1) } });
    bool oversized_rejected_before_start = true;
    auto oversized_start = issuer->start_browser_navigation(url, *oversized_headers, HTTP::CacheMode::NoStore, key,
        HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), consumer->request_server_client_id(), Core::System::getpid(), 0,
        &oversized_rejected_before_start);
    EXPECT(oversized_start.is_error());
    EXPECT(!oversized_rejected_before_start);
    EXPECT_EQ(http_server.request_count(), 0u);

    for (size_t index = 0; index < 64; ++index) {
        bool rejected_before_start = true;
        auto started = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(),
            consumer->request_server_client_id(), Core::System::getpid(), index + 1,
            index == 0 ? &rejected_before_start : nullptr);
        VERIFY(!started.is_error());
        if (index == 0)
            EXPECT(!rejected_before_start);
        auto request = started.release_value();
        EXPECT_EQ(request->id(), index);
        requests.append(move(request));

        // TCPServer's test listen backlog is intentionally small. Service each accepted fixture request before
        // starting the next one so this proves the broker's retained-record cap rather than the OS accept backlog.
        VERIFY(spin_until(event_loop, [&] {
            if (http_server.request_count() != index + 1)
                return false;
            auto metadata = issuer->browser_navigation_metadata(requests.last()->id());
            return !metadata.is_error() && metadata.value().has_value() && metadata.value()->headers_ready
                && metadata.value()->complete && metadata.value()->status_code.has_value() && *metadata.value()->status_code == 200;
        }, AK::Duration::from_seconds(5)));
    }

    bool cap_rejected_before_start = false;
    auto over_cap = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(),
        consumer->request_server_client_id(), Core::System::getpid(), 65, &cap_rejected_before_start);
    EXPECT(over_cap.is_error());
    EXPECT(cap_rejected_before_start);
    auto rejected_id_metadata = issuer->browser_navigation_metadata(64);
    VERIFY(!rejected_id_metadata.is_error());
    EXPECT(!rejected_id_metadata.value().has_value());

    EXPECT(spin_until(event_loop, [&] {
        if (http_server.request_count() != 64)
            return false;
        for (auto const& request : requests) {
            auto metadata = issuer->browser_navigation_metadata(request->id());
            if (metadata.is_error() || !metadata.value().has_value() || !metadata.value()->headers_ready
                || !metadata.value()->complete || !metadata.value()->status_code.has_value() || *metadata.value()->status_code != 200)
                return false;
        }
        return true;
    }, AK::Duration::from_seconds(10)));
    EXPECT_EQ(http_server.request_count(), 64u);

    ByteBuffer first_body;
    bool first_body_finished = false;
    auto first_adopted = consumer->adopt_request(issuer->request_server_client_id(), requests[0]->id(), Requests::RequestClient::TransferLease::Yes);
    first_adopted->set_unbuffered_request_callbacks(
        [](auto, auto, auto const&, auto) { },
        [&](Requests::ResponseData data) { MUST(first_body.try_append(data.bytes())); },
        [&](Core::ImmutableBytes data) { MUST(first_body.try_append(data.bytes())); },
        [&](u64, auto const&, auto const&) { first_body_finished = true; });
    EXPECT(spin_until(event_loop, [&] { return first_body_finished; }, AK::Duration::from_seconds(5)));
    auto first_body_text = StringView { reinterpret_cast<char const*>(first_body.data()), first_body.size() };
    EXPECT(first_body_text == "actual"sv);

    for (auto const& request : requests) {
        auto canceled = issuer->cancel_browser_navigation(request->id());
        VERIFY(!canceled.is_error());
        EXPECT(canceled.value());
    }

    auto replay_rejected_cap_id = issuer->send_sync_but_allow_failure<Messages::RequestServer::StartBrowserNavigation>(
        64, url, Vector<HTTP::Header> {}, HTTP::CacheMode::NoStore, key,
        HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), false, Optional<HTTP::Cookie::SameSiteStatus> {}, consumer->request_server_client_id(), Core::System::getpid(), 65);
    VERIFY(replay_rejected_cap_id);
    EXPECT(!replay_rejected_cap_id->accepted());
    EXPECT_EQ(http_server.request_count(), 64u);

    auto reused = issuer->start_browser_navigation(url, {}, HTTP::CacheMode::NoStore, key, HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(),
        consumer->request_server_client_id(), Core::System::getpid(), 66);
    VERIFY(!reused.is_error());
    auto reused_request = reused.release_value();
    EXPECT_EQ(reused_request->id(), 65u);
    EXPECT(spin_until(event_loop, [&] { return http_server.request_count() == 65; }, AK::Duration::from_seconds(5)));
    EXPECT(wait_for_browser_navigation_headers(event_loop, *issuer, reused_request->id()));
    auto final_cancel = issuer->cancel_browser_navigation(reused_request->id());
    VERIFY(!final_cancel.is_error());
    EXPECT(final_cancel.value());
    EXPECT_EQ(http_server.request_count(), 65u);
}
