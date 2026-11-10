/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/MemoryStream.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/Time.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Socket.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibCore/TCPServer.h>
#include <LibCore/Timer.h>
#include <LibCore/UDPServer.h>
#include <LibDNS/Message.h>
#include <LibHTTP/Proxy.h>
#include <LibHTTP/Cache/DiskCache.h>
#include <LibHTTP/Cache/Utilities.h>
#include <LibHTTP/NetworkIsolationKey.h>
#include <LibIPC/Transport.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <RequestServer/CURL.h>
#include <RequestServer/ConnectionFromClient.h>
#include <RequestServer/Request.h>
#include <RequestServer/Resolver.h>
#include <RequestServer/ResourceSubstitutionMap.h>

namespace RequestServer {

OwnPtr<ResourceSubstitutionMap> g_resource_substitution_map;

}

namespace {

HTTP::NetworkIsolationKey test_network_isolation_key()
{
    return HTTP::NetworkIsolationKey {
        .top_level_site = "http://localhost"_utf16,
        .frame_site = "http://localhost"_utf16,
    };
}

// How the local HTTP server answers one connection: Pieces go out one at a time, one per interval. Then, the connection
// is closed or else left open and silent forever (what a transfer whose network path died looks like to RequestServer).
struct ServerResponse {
    enum class CloseAfterLastPiece {
        No,
        Yes,
    };

    static ServerResponse at_once(ByteString response)
    {
        return { { move(response) }, AK::Duration {}, CloseAfterLastPiece::Yes };
    }

    Vector<ByteString> pieces;
    AK::Duration interval;
    CloseAfterLastPiece close_after_last_piece { CloseAfterLastPiece::Yes };
};

// A local HTTP server that answers some connections — either all at once, or else a piece at a time — and leaves others
// hanging forever, with the request unanswered.
class StallingServer {
public:
    using ResponseForConnection = Function<Optional<ServerResponse>(size_t connection_index)>;

    explicit StallingServer(ResponseForConnection response_for_connection)
        : m_response_for_connection(move(response_for_connection))
    {
        m_server = MUST(Core::TCPServer::try_create());
        MUST(m_server->listen(IPv4Address { 127, 0, 0, 1 }, 0));

        m_server->on_ready_to_accept = [this] {
            auto socket = MUST(m_server->accept());
            MUST(socket->set_blocking(false));

            auto connection_index = m_connections.size();
            m_connections.append(Connection { move(socket) });

            auto& connection = m_connections.last();
            connection.socket->on_ready_to_read = [this, connection_index] {
                on_ready_to_read(connection_index);
            };
        };
    }

    URL::URL url_for_path(StringView path) const
    {
        return URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}{}", *m_server->local_port(), path)).release_value();
    }

    URL::URL url_for_host_path(StringView host, StringView path) const
    {
        return URL::Parser::basic_parse(ByteString::formatted("http://{}:{}{}", host, *m_server->local_port(), path)).release_value();
    }

    size_t connection_count() const { return m_connections.size(); }
    u16 port() const { return *m_server->local_port(); }
    bool request_contains(size_t index, StringView text) const { return StringView { m_connections[index].request }.contains(text); }

    // How many connections the server had seen by the time it wrote this connection's last piece — so a test can tell
    // whether a request that was waiting on this transfer held off until it finished.
    Optional<size_t> connection_count_when_finished(size_t connection_index) const { return m_connections[connection_index].connection_count_when_finished; }

private:
    struct Connection {
        explicit Connection(NonnullOwnPtr<Core::TCPSocket> socket)
            : socket(move(socket))
        {
        }

        NonnullOwnPtr<Core::TCPSocket> socket;
        ByteBuffer request;
        Optional<ServerResponse> response;
        size_t next_piece_index { 0 };
        RefPtr<Core::Timer> piece_timer;
        Optional<size_t> connection_count_when_finished;
    };

    void on_ready_to_read(size_t connection_index)
    {
        auto& connection = m_connections[connection_index];

        auto buffer = MUST(ByteBuffer::create_uninitialized(4096));
        auto bytes = MUST(connection.socket->read_some(buffer));
        if (bytes.is_empty()) {
            connection.socket->on_ready_to_read = nullptr;
            return;
        }

        MUST(connection.request.try_append(bytes));
        if (!StringView { connection.request }.contains("\r\n\r\n"sv))
            return;

        // The request head is complete. Either start answering it now, or never.
        connection.socket->on_ready_to_read = nullptr;

        auto response = m_response_for_connection(connection_index);
        if (!response.has_value())
            return;

        MUST(connection.socket->set_blocking(true));
        connection.response = response.release_value();
        write_next_piece(connection_index);
    }

    void write_next_piece(size_t connection_index)
    {
        auto& connection = m_connections[connection_index];
        auto const& response = *connection.response;

        MUST(connection.socket->write_until_depleted(response.pieces[connection.next_piece_index++].bytes()));

        if (connection.next_piece_index < response.pieces.size()) {
            connection.piece_timer = Core::Timer::create_single_shot(response.interval, [this, connection_index] {
                write_next_piece(connection_index);
            });
            connection.piece_timer->start();
            return;
        }

        connection.connection_count_when_finished = m_connections.size();
        if (response.close_after_last_piece == ServerResponse::CloseAfterLastPiece::Yes)
            connection.socket->close();
    }

    RefPtr<Core::TCPServer> m_server;
    Vector<Connection> m_connections;
    ResponseForConnection m_response_for_connection;
};

ByteString http_response_head(StringView cache_control, size_t body_length)
{
    return ByteString::formatted(
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: {}\r\n"
        "Cache-Control: {}\r\n"
        "ETag: \"v1\"\r\n"
        "Connection: close\r\n"
        "\r\n",
        body_length, cache_control);
}

ByteString http_response(StringView cache_control, StringView body)
{
    return ByteString::formatted("{}{}", http_response_head(cache_control, body.length()), body);
}

// A response whose body goes out one byte per interval — so the request receiving it keeps making progress for as long
// as the bytes keep coming. Delivering fewer bytes than the head has promised leaves the connection open and silent
// after the last one: A transfer that has stalled for good.
ServerResponse trickled_http_response(StringView cache_control, StringView body, size_t bytes_to_deliver, AK::Duration interval)
{
    VERIFY(bytes_to_deliver <= body.length());

    ServerResponse response;
    response.pieces.append(http_response_head(cache_control, body.length()));
    for (size_t i = 0; i < bytes_to_deliver; ++i)
        response.pieces.append(ByteString { body.substring_view(i, 1) });

    response.interval = interval;
    response.close_after_last_piece = bytes_to_deliver == body.length()
        ? ServerResponse::CloseAfterLastPiece::Yes
        : ServerResponse::CloseAfterLastPiece::No;
    return response;
}

// A response whose body goes out a piece at a time — so the whole of it reaches curl quickly, without the server ever
// blocking the event loop on one write.
ServerResponse chunked_http_response(StringView cache_control, StringView body, size_t piece_size, AK::Duration interval)
{
    ServerResponse response;
    response.pieces.append(http_response_head(cache_control, body.length()));
    for (size_t offset = 0; offset < body.length(); offset += piece_size)
        response.pieces.append(ByteString { body.substring_view(offset, min(piece_size, body.length() - offset)) });

    response.interval = interval;
    return response;
}

struct TestServer {
    Core::EventLoop event_loop;
    RequestServer::ConnectionFromClient::ConnectionMap connections;
    RequestServer::ConnectionFromClient::RequestTransferLeaseMap request_transfer_leases;
};

struct FinishedRequest {
    Optional<Requests::NetworkError> network_error;
    Optional<u32> status_code;
    // The disk cache's test mode reports how it treated the response: not-cached, written-to-cache or read-from-cache.
    ByteString cache_status;
};

struct CnameCandidateEvent {
    u64 nonce { 0 };
    Vector<ByteString> chain;
    u32 minimum_record_ttl_seconds { 0 };
};

struct CnameObservationEvent {
    Requests::CnameObservationOutcome outcome { Requests::CnameObservationOutcome::Failed };
    Vector<ByteString> chain;
    u32 minimum_record_ttl_seconds { 0 };
};

class TestConnection {
public:
    TestConnection(TestServer& server, HTTP::DiskCache& disk_cache)
        : m_server(server)
    {
        static bool libcurl_initialized = [] {
            MUST(RequestServer::initialize_libcurl());
            return true;
        }();
        (void)libcurl_initialized;

        auto pair = MUST(IPC::Transport::create_paired());
        m_remote_transport = MUST(pair.remote_handle.create_transport());
        m_connection = RequestServer::ConnectionFromClient::construct(
            move(pair.local), RequestServer::IsPrivate::No, RequestServer::SiteBinding::Unrestricted,
            m_server.connections, m_server.request_transfer_leases, disk_cache);
    }

    ~TestConnection()
    {
        if (m_connection && m_connection->is_open())
            m_connection->shutdown();
    }

    void start_request(u64 request_id, URL::URL url, ByteString method = "GET", bool inspect_cname_chain = false, HTTP::CacheMode cache_mode = HTTP::CacheMode::Default, bool only_if_cached_header = false)
    {
        // The disk cache only stores responses to requests that opt in while it runs in test mode.
        Vector<HTTP::Header> request_headers {
            { ByteString { HTTP::TEST_CACHE_ENABLED_HEADER }, "1"sv },
        };
        if (only_if_cached_header)
            request_headers.append({ "Cache-Control"sv, "only-if-cached"sv });

        auto message = make<Messages::RequestServer::StartRequest>(request_id, move(method), move(url), move(request_headers), ByteBuffer {}, cache_mode, test_network_isolation_key(), HTTP::Cookie::IncludeCredentials::No, false, Optional<u32> {}, false, inspect_cname_chain, inspect_cname_chain, 0, 0);
        auto response = MUST(static_cast<RequestServerEndpoint::Stub&>(*m_connection).handle(move(message)));
        VERIFY(!response);
    }

    Optional<CnameCandidateEvent> wait_for_cname_candidate(u64 request_id, AK::Duration budget)
    {
        auto deadline = MonotonicTime::now() + budget;
        while (MonotonicTime::now() < deadline) {
            m_server.event_loop.pump(Core::EventLoop::WaitMode::PollForEvents);
            drain_client_messages();
            if (auto event = m_cname_candidates.take(request_id); event.has_value())
                return event.release_value();
        }
        return {};
    }

    Optional<CnameObservationEvent> wait_for_cname_observation(u64 request_id, AK::Duration budget)
    {
        auto deadline = MonotonicTime::now() + budget;
        while (MonotonicTime::now() < deadline) {
            m_server.event_loop.pump(Core::EventLoop::WaitMode::PollForEvents);
            drain_client_messages();
            if (auto event = m_cname_observations.take(request_id); event.has_value())
                return event.release_value();
        }
        return {};
    }

    bool has_cname_candidate(u64 request_id) const { return m_cname_candidates.contains(request_id); }

    void acknowledge_cname_candidate(u64 request_id, u64 nonce)
    {
        auto message = make<Messages::RequestServer::ContinueAfterCnameCandidate>(request_id, nonce);
        VERIFY(!MUST(static_cast<RequestServerEndpoint::Stub&>(*m_connection).handle(move(message))));
    }

    void disconnect()
    {
        if (m_connection && m_connection->is_open())
            m_connection->shutdown();
        m_connection = nullptr;
    }

    void stop_request(u64 request_id)
    {
        auto message = make<Messages::RequestServer::StopRequest>(request_id);
        auto response = MUST(static_cast<RequestServerEndpoint::Stub&>(*m_connection).handle(move(message)));
        VERIFY(response);
    }

    // Pumps the event loop until the request finishes or the budget runs out — reading every response as it comes.
    Optional<FinishedRequest> wait_for_request_to_finish(u64 request_id, AK::Duration budget)
    {
        return wait_for_request_to_finish_reading_slowly(request_id, budget, 64 * KiB, AK::Duration {});
    }

    // Pumps the event loop until the request finishes or the budget runs out — reading a bounded amount of every
    // response, no more often than every interval: A client that's slow to consume what it asked for, but never stops.
    // Reading less than RequestServer has ready leaves it holding the rest.
    Optional<FinishedRequest> wait_for_request_to_finish_reading_slowly(u64 request_id, AK::Duration budget, size_t bytes_per_read, AK::Duration interval)
    {
        auto deadline = MonotonicTime::now() + budget;
        auto next_read = MonotonicTime::now();

        while (MonotonicTime::now() < deadline) {
            m_server.event_loop.pump(Core::EventLoop::WaitMode::PollForEvents);
            drain_client_messages();

            if (MonotonicTime::now() >= next_read) {
                read_from_response_sockets(bytes_per_read);
                next_read = MonotonicTime::now() + interval;
            }

            if (auto finished = m_finished_requests.get(request_id); finished.has_value())
                return *finished;
        }

        return {};
    }

private:
    void read_from_response_sockets(size_t max_bytes_per_socket)
    {
        if (m_response_read_buffer.size() < max_bytes_per_socket)
            m_response_read_buffer = MUST(ByteBuffer::create_uninitialized(max_bytes_per_socket));

        for (auto& response_socket : m_response_sockets)
            (void)response_socket.value->read_some(m_response_read_buffer.span().slice(0, max_bytes_per_socket));
    }

    void drain_client_messages()
    {
        (void)m_remote_transport->read_as_many_messages_as_possible_without_blocking([&](auto&& raw_message) {
            auto message = MUST(RequestClientEndpoint::decode_message(raw_message.bytes.bytes(), raw_message.attachments));

            if (message->message_id() == Messages::RequestClient::RequestStarted::static_message_id()) {
                auto& started = static_cast<Messages::RequestClient::RequestStarted&>(*message);

                // Take the read end off the message, so it outlives it: A client that lets the pipe close breaks the
                // transfer, and one that never reads it wedges a response too big for the pipe to hold. The tests read
                // it at a pace of their own — so, its notifier stays off.
                auto response_socket = MUST(Core::LocalSocket::adopt_fd(started.fd().take_fd()));
                response_socket->set_notifications_enabled(false);
                m_response_sockets.set(started.request_id(), move(response_socket));
            }

            if (message->message_id() == Messages::RequestClient::CnameCandidate::static_message_id()) {
                auto& candidate = static_cast<Messages::RequestClient::CnameCandidate&>(*message);
                m_cname_candidates.set(candidate.request_id(), CnameCandidateEvent { candidate.nonce(), candidate.canonical_chain(), candidate.minimum_record_ttl_seconds() });
            }

            if (message->message_id() == Messages::RequestClient::CnameObservation::static_message_id()) {
                auto& observation = static_cast<Messages::RequestClient::CnameObservation&>(*message);
                m_cname_observations.set(observation.request_id(), CnameObservationEvent { observation.outcome(), observation.canonical_chain(), observation.minimum_record_ttl_seconds() });
            }

            if (message->message_id() == Messages::RequestClient::HeadersBecameAvailable::static_message_id()) {
                auto& headers = static_cast<Messages::RequestClient::HeadersBecameAvailable&>(*message);
                if (headers.status_code().has_value())
                    m_status_codes.set(headers.request_id(), *headers.status_code());
                for (auto const& header : headers.response_headers()) {
                    if (header.name.equals_ignoring_ascii_case(HTTP::TEST_CACHE_STATUS_HEADER))
                        m_cache_statuses.set(headers.request_id(), header.value);
                }
            }

            if (message->message_id() == Messages::RequestClient::RequestFinished::static_message_id()) {
                auto& finished = static_cast<Messages::RequestClient::RequestFinished&>(*message);
                m_finished_requests.set(finished.request_id(), FinishedRequest { finished.network_error(), m_status_codes.get(finished.request_id()), m_cache_statuses.get(finished.request_id()).value_or({}) });
            }
        });
    }

    TestServer& m_server;
    OwnPtr<IPC::Transport> m_remote_transport;
    RefPtr<RequestServer::ConnectionFromClient> m_connection;
    HashMap<u64, ByteString> m_cache_statuses;
    HashMap<u64, u32> m_status_codes;
    HashMap<u64, NonnullOwnPtr<Core::LocalSocket>> m_response_sockets;
    ByteBuffer m_response_read_buffer;
    HashMap<u64, FinishedRequest> m_finished_requests;
    HashMap<u64, CnameCandidateEvent> m_cname_candidates;
    HashMap<u64, CnameObservationEvent> m_cname_observations;
};

HTTP::DiskCache create_test_disk_cache()
{
    auto cache_root = LexicalPath::join(Core::StandardPaths::cache_directory(), "Ladybird"sv);
    return MUST(HTTP::DiskCache::create(HTTP::DiskCache::Mode::Testing, cache_root)).release_value();
}

void expect_finished_without_error(Optional<FinishedRequest> const& finished, StringView expected_cache_status)
{
    EXPECT(finished.has_value());
    if (!finished.has_value())
        return;

    if (finished->network_error.has_value())
        FAIL(ByteString::formatted("Request finished with network error {}", to_underlying(*finished->network_error)));
    EXPECT_EQ(finished->cache_status, expected_cache_status);
}

}

TEST_CASE(cname_observation_is_opt_in_cache_miss_only_and_request_preserving)
{
    auto& dns_info = RequestServer::DNSInfo::the();
    auto previous_dns_server = dns_info.server_address;
    auto previous_dns_hostname = dns_info.server_hostname;
    auto previous_dns_port = dns_info.port;
    auto previous_dns_tls = dns_info.use_dns_over_tls;
    auto previous_loopback_domains = dns_info.loopback_domains;
    auto previous_proxy_configuration = RequestServer::proxy_configuration();

    TestServer server;
    auto dns_server = Core::UDPServer::construct();
    EXPECT(dns_server->bind(IPv4Address { 127, 0, 0, 1 }, 0));
    auto dns_port = dns_server->local_port().value();
    size_t dns_query_count = 0;
    dns_server->on_ready_to_receive = [&] {
        sockaddr_in from {};
        auto query_bytes = MUST(dns_server->receive(4096, from));
        ++dns_query_count;

        FixedMemoryStream stream { query_bytes.bytes() };
        auto query = MUST(DNS::Messages::Message::from_raw(stream));
        DNS::Messages::Message response;
        response.header.id = query.header.id;
        response.header.options.set_is_question(false);
        response.header.question_count = query.questions.size();
        response.questions = move(query.questions);

        auto owner = response.questions.first().name;
        auto canonical = DNS::Messages::DomainName::from_string("cname-origin.test"sv);
        bool has_alias = owner.to_string().contains("alias-"sv);
        bool return_empty_result = owner.to_string().contains("empty-"sv);
        if (has_alias)
            response.answers.append({ owner, DNS::Messages::ResourceType::CNAME, DNS::Messages::Class::IN, 45,
                DNS::Messages::Records::CNAME { canonical }, {} });
        if (response.questions.first().type == DNS::Messages::ResourceType::A && !return_empty_result) {
            response.answers.append({ has_alias ? canonical : owner, DNS::Messages::ResourceType::A, DNS::Messages::Class::IN, 45,
                DNS::Messages::Records::A { IPv4Address { 127, 0, 0, 1 } }, {} });
        }
        response.header.answer_count = response.answers.size();
        ByteBuffer response_bytes;
        MUST(response.to_raw(response_bytes));
        MUST(dns_server->send(response_bytes.bytes(), from));
    };

    dns_info.server_address = Core::SocketAddress { IPv4Address { 127, 0, 0, 1 }, dns_port };
    dns_info.server_hostname.clear();
    dns_info.port = dns_port;
    dns_info.use_dns_over_tls = false;
    dns_info.loopback_domains.clear();
    RequestServer::set_proxy_configuration({});

    {
        auto disk_cache = create_test_disk_cache();
        TestConnection connection { server, disk_cache };
        auto alias_label = ByteString::formatted("alias-{:x}.test", AK::get_random<u32>());
        auto alias_host = alias_label.view();
        StallingServer http_server { [](size_t) -> Optional<ServerResponse> {
            return ServerResponse::at_once(http_response("max-age=60"sv, "ok"sv));
        } };
        auto url = http_server.url_for_host_path(alias_host, "/first"sv);

        // Substitutions and cache-only misses terminate CNAME observation without performing a DNS lookup.
        auto temporary_directory = MUST(String::formatted("{}/ladybird-cname-observation-{:016x}", Core::StandardPaths::tempfile_directory(), AK::get_random<u64>()));
        MUST(Core::Directory::create(temporary_directory.to_byte_string(), Core::Directory::CreateDirectories::Yes));
        ScopeGuard cleanup_directory = [&] {
            MUST(FileSystem::remove(temporary_directory.to_byte_string(), FileSystem::RecursionMode::Allowed));
        };
        auto substitution_file_path = ByteString::formatted("{}/substitution.txt", temporary_directory);
        auto substitution_map_path = ByteString::formatted("{}/resources.json", temporary_directory);
        auto substitution_url = http_server.url_for_host_path(alias_host, "/substituted"sv);
        auto substitution_file = MUST(Core::File::open(substitution_file_path, Core::File::OpenMode::Write));
        MUST(substitution_file->write_until_depleted("local substitution"sv.bytes()));
        auto substitution_map_file = MUST(Core::File::open(substitution_map_path, Core::File::OpenMode::Write));
        auto substitution_map_json = ByteString::formatted(
            "{{\"substitutions\":[{{\"url\":\"{}\",\"file\":\"{}\"}}]}}",
            substitution_url.serialize(), substitution_file_path);
        MUST(substitution_map_file->write_until_depleted(substitution_map_json.bytes()));
        auto previous_substitution_map = move(RequestServer::g_resource_substitution_map);
        ScopeGuard restore_substitution_map = [&] {
            RequestServer::g_resource_substitution_map = move(previous_substitution_map);
        };
        RequestServer::g_resource_substitution_map = MUST(RequestServer::ResourceSubstitutionMap::load_from_file(substitution_map_path));

        auto dns_queries_before_substitution = dns_query_count;
        connection.start_request(110, substitution_url, ByteString { "GET" }, true);
        auto substitution_finished = connection.wait_for_request_to_finish(110, AK::Duration::from_seconds(5));
        EXPECT(substitution_finished.has_value());
        if (substitution_finished.has_value()) {
            EXPECT(!substitution_finished->network_error.has_value());
            EXPECT_EQ(substitution_finished->status_code, Optional<u32> { 200 });
        }
        auto substitution_outcome = connection.wait_for_cname_observation(110, AK::Duration::from_seconds(1));
        EXPECT(substitution_outcome.has_value());
        if (substitution_outcome.has_value())
            EXPECT_EQ(substitution_outcome->outcome, Requests::CnameObservationOutcome::ResourceSubstitutionSkipped);
        EXPECT_EQ(dns_query_count, dns_queries_before_substitution);
        EXPECT_EQ(http_server.connection_count(), 0u);

        auto cache_only_miss_url = http_server.url_for_host_path(alias_host, "/cache-only-miss"sv);
        auto dns_queries_before_cache_only_miss = dns_query_count;
        connection.start_request(111, cache_only_miss_url, ByteString { "GET" }, true, HTTP::CacheMode::Default, true);
        auto cache_only_miss_finished = connection.wait_for_request_to_finish(111, AK::Duration::from_seconds(5));
        EXPECT(cache_only_miss_finished.has_value());
        if (cache_only_miss_finished.has_value()) {
            EXPECT(!cache_only_miss_finished->network_error.has_value());
            EXPECT_EQ(cache_only_miss_finished->status_code, Optional<u32> { 504 });
        }
        auto cache_only_miss_outcome = connection.wait_for_cname_observation(111, AK::Duration::from_seconds(1));
        EXPECT(cache_only_miss_outcome.has_value());
        if (cache_only_miss_outcome.has_value())
            EXPECT_EQ(cache_only_miss_outcome->outcome, Requests::CnameObservationOutcome::CacheOnlyMiss);
        EXPECT_EQ(dns_query_count, dns_queries_before_cache_only_miss);
        EXPECT_EQ(http_server.connection_count(), 0u);

        connection.start_request(112, URL::Parser::basic_parse("http://localhost:6667/"sv).release_value(), ByteString { "GET" }, true);
        auto malformed_url_finished = connection.wait_for_request_to_finish(112, AK::Duration::from_seconds(5));
        EXPECT(malformed_url_finished.has_value());
        if (malformed_url_finished.has_value())
            EXPECT(malformed_url_finished->network_error == Requests::NetworkError::MalformedUrl);
        auto malformed_url_outcome = connection.wait_for_cname_observation(112, AK::Duration::from_seconds(1));
        EXPECT(malformed_url_outcome.has_value());
        if (malformed_url_outcome.has_value())
            EXPECT_EQ(malformed_url_outcome->outcome, Requests::CnameObservationOutcome::Failed);

        // An opted-in cache miss sees the CNAME from the same A/AAAA result, before any HTTP hit.
        connection.start_request(101, url, ByteString { "GET" }, true);
        auto candidate = connection.wait_for_cname_candidate(101, AK::Duration::from_seconds(5));
        EXPECT(candidate.has_value());
        if (candidate.has_value()) {
            EXPECT_EQ(candidate->chain.size(), 2u);
            EXPECT_EQ(candidate->chain[0], alias_label);
            EXPECT_EQ(candidate->chain[1], "cname-origin.test"sv);
            EXPECT_EQ(candidate->minimum_record_ttl_seconds, 45u);
            connection.acknowledge_cname_candidate(101, candidate->nonce);
        }
        auto first_finished = connection.wait_for_request_to_finish(101, AK::Duration::from_seconds(5));
        EXPECT(first_finished.has_value());
        if (first_finished.has_value())
            EXPECT(!first_finished->network_error.has_value());
        auto candidate_outcome = connection.wait_for_cname_observation(101, AK::Duration::from_seconds(1));
        EXPECT(candidate_outcome.has_value());
        if (candidate_outcome.has_value()) {
            EXPECT_EQ(candidate_outcome->outcome, Requests::CnameObservationOutcome::Candidate);
            EXPECT_EQ(candidate_outcome->chain.size(), 2u);
            EXPECT_EQ(candidate_outcome->minimum_record_ttl_seconds, 45u);
        }
        EXPECT_EQ(http_server.connection_count(), 1u);
        EXPECT(http_server.request_contains(0, ByteString::formatted("Host: {}:{}"sv, alias_host, http_server.port())));
        auto query_count_after_miss = dns_query_count;
        EXPECT(query_count_after_miss > 0);

        // The same URL is now served from the HTTP cache; opt-in must not trigger DNS or a candidate callback.
        connection.start_request(102, url, ByteString { "GET" }, true);
        auto cache_hit = connection.wait_for_request_to_finish(102, AK::Duration::from_seconds(5));
        EXPECT(!connection.has_cname_candidate(102));
        EXPECT(cache_hit.has_value());
        if (cache_hit.has_value())
            EXPECT(!cache_hit->network_error.has_value());
        auto cache_outcome = connection.wait_for_cname_observation(102, AK::Duration::from_seconds(1));
        EXPECT(cache_outcome.has_value());
        if (cache_outcome.has_value())
            EXPECT_EQ(cache_outcome->outcome, Requests::CnameObservationOutcome::CacheHit);
        EXPECT_EQ(http_server.connection_count(), 1u);
        EXPECT_EQ(dns_query_count, query_count_after_miss);

        // A new URL with the default-off flag makes the ordinary request but no callback.
        connection.start_request(103, http_server.url_for_host_path(alias_host, "/opt-out"sv));
        auto opted_out = connection.wait_for_request_to_finish(103, AK::Duration::from_seconds(5));
        EXPECT(!connection.has_cname_candidate(103));
        EXPECT(opted_out.has_value());
        if (opted_out.has_value())
            EXPECT(!opted_out->network_error.has_value());
        EXPECT_EQ(http_server.connection_count(), 2u);

        auto no_alias_host = ByteString::formatted("plain-{:x}.test", AK::get_random<u32>());
        connection.start_request(108, http_server.url_for_host_path(no_alias_host, "/no-alias"sv), ByteString { "GET" }, true);
        auto no_alias_finished = connection.wait_for_request_to_finish(108, AK::Duration::from_seconds(5));
        EXPECT(no_alias_finished.has_value());
        auto no_alias_outcome = connection.wait_for_cname_observation(108, AK::Duration::from_seconds(1));
        EXPECT(no_alias_outcome.has_value());
        if (no_alias_outcome.has_value())
            EXPECT_EQ(no_alias_outcome->outcome, Requests::CnameObservationOutcome::NoCandidate);

        auto empty_result_host = ByteString::formatted("empty-{:x}.test", AK::get_random<u32>());
        connection.start_request(109, http_server.url_for_host_path(empty_result_host, "/empty-dns"sv), ByteString { "GET" }, true);
        auto empty_result_finished = connection.wait_for_request_to_finish(109, AK::Duration::from_seconds(5));
        EXPECT(empty_result_finished.has_value());
        if (empty_result_finished.has_value())
            EXPECT(empty_result_finished->network_error.has_value());
        auto empty_result_outcome = connection.wait_for_cname_observation(109, AK::Duration::from_seconds(1));
        EXPECT(empty_result_outcome.has_value());
        if (empty_result_outcome.has_value())
            EXPECT_EQ(empty_result_outcome->outcome, Requests::CnameObservationOutcome::Failed);

        // No acknowledgment is fail-open after the bounded wait; the original authority is still fetched.
        connection.start_request(104, http_server.url_for_host_path(alias_host, "/timeout"sv), ByteString { "GET" }, true);
        auto timeout_candidate = connection.wait_for_cname_candidate(104, AK::Duration::from_seconds(5));
        EXPECT(timeout_candidate.has_value());
        auto timeout_finished = connection.wait_for_request_to_finish(104, AK::Duration::from_seconds(5));
        EXPECT(timeout_finished.has_value());
        if (timeout_finished.has_value())
            EXPECT(!timeout_finished->network_error.has_value());
        auto timeout_outcome = connection.wait_for_cname_observation(104, AK::Duration::from_seconds(1));
        EXPECT(timeout_outcome.has_value());
        if (timeout_outcome.has_value())
            EXPECT_EQ(timeout_outcome->outcome, Requests::CnameObservationOutcome::TimedOut);
        EXPECT_EQ(http_server.connection_count(), 4u);

        // Stop and disconnect both invalidate the candidate; late acknowledgment cannot open a connection.
        connection.start_request(105, http_server.url_for_host_path(alias_host, "/stopped"sv), ByteString { "GET" }, true);
        auto stopped_candidate = connection.wait_for_cname_candidate(105, AK::Duration::from_seconds(5));
        EXPECT(stopped_candidate.has_value());
        if (stopped_candidate.has_value()) {
            connection.stop_request(105);
            connection.acknowledge_cname_candidate(105, stopped_candidate->nonce);
        }
        auto canceled_outcome = connection.wait_for_cname_observation(105, AK::Duration::from_seconds(1));
        EXPECT(canceled_outcome.has_value());
        if (canceled_outcome.has_value())
            EXPECT_EQ(canceled_outcome->outcome, Requests::CnameObservationOutcome::Canceled);
        connection.start_request(106, http_server.url_for_host_path(alias_host, "/disconnected"sv), ByteString { "GET" }, true);
        EXPECT(connection.wait_for_cname_candidate(106, AK::Duration::from_seconds(5)).has_value());
        connection.disconnect();
        auto settle_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(900), [&] { server.event_loop.quit(0); });
        settle_timer->start();
        server.event_loop.exec();
        EXPECT_EQ(http_server.connection_count(), 4u);

        // A hostname-resolving HTTP proxy is used without direct DNS or CNAME callback.
        StallingServer proxy_server { [](size_t) -> Optional<ServerResponse> {
            return ServerResponse::at_once(http_response("no-store"sv, "proxy"sv));
        } };
        auto proxy = HTTP::Proxy { .type = HTTP::Proxy::Type::HTTP, .host = ByteString { "127.0.0.1" }, .port = proxy_server.port(), .userinfo = {} };
        EXPECT(proxy.resolves_hostnames());
        RequestServer::set_proxy_configuration(HTTP::ProxyConfiguration { Optional<HTTP::Proxy> { move(proxy) }, {}, {} });
        TestConnection proxied_connection { server, disk_cache };
        auto query_count_before_proxy_request = dns_query_count;
        proxied_connection.start_request(107, http_server.url_for_host_path(alias_host, "/proxy"sv), ByteString { "GET" }, true);
        auto proxy_finished = proxied_connection.wait_for_request_to_finish(107, AK::Duration::from_seconds(5));
        EXPECT(!proxied_connection.has_cname_candidate(107));
        EXPECT(proxy_finished.has_value());
        if (proxy_finished.has_value())
            EXPECT(!proxy_finished->network_error.has_value());
        auto proxy_outcome = proxied_connection.wait_for_cname_observation(107, AK::Duration::from_seconds(1));
        EXPECT(proxy_outcome.has_value());
        if (proxy_outcome.has_value())
            EXPECT_EQ(proxy_outcome->outcome, Requests::CnameObservationOutcome::ProxySkipped);
        EXPECT_EQ(dns_query_count, query_count_before_proxy_request);
        EXPECT_EQ(proxy_server.connection_count(), 1u);
        EXPECT(proxy_server.request_contains(0, ByteString::formatted("http://{}:{}"sv, alias_host, http_server.port())));
    }

    RequestServer::set_proxy_configuration(move(previous_proxy_configuration));
    dns_info.server_address = move(previous_dns_server);
    dns_info.server_hostname = move(previous_dns_hostname);
    dns_info.port = previous_dns_port;
    dns_info.use_dns_over_tls = previous_dns_tls;
    dns_info.loopback_domains = move(previous_loopback_domains);
}

// A request whose cache entry is held open by a request that never completes must not wait forever: it goes to
// the network without the cache once the wait times out.
TEST_CASE(request_waiting_on_a_stalled_cache_entry_writer_eventually_bypasses_the_cache)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_milliseconds(250));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    // The first connection is never answered, so the first request keeps its cache entry writer open forever.
    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 0)
            return {};
        return ServerResponse::at_once(http_response("max-age=60"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    connection.start_request(2, url);

    auto finished = connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10));
    expect_finished_without_error(finished, "not-cached"sv);
    EXPECT_EQ(http_server.connection_count(), 2u);
}

// A background revalidation that stops receiving data is abandoned, which closes the cache entry it holds open and
// lets requests waiting on that entry proceed.
TEST_CASE(stalled_background_revalidation_is_abandoned_and_releases_waiting_requests)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(60));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(1));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    // The first connection stores a response that is stale immediately but may be served while it is revalidated
    // in the background. The second connection, the revalidation, is never answered.
    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 1)
            return {};
        return ServerResponse::at_once(http_response("max-age=0, stale-while-revalidate=600"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    // Served from the cache, and kicks off the background revalidation that will stall.
    connection.start_request(2, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "read-from-cache"sv);

    // Waits on the entry held by the stalled revalidation. Abandoning a revalidation discards the entry, so once that
    // happens this request fetches the resource anew, long before the 60 second wait limit could have let it go.
    connection.start_request(3, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(3, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 3u);
}

// A request whose cache entry is held open by a request still receiving data (however slowly) keeps waiting — rather
// than fetching a second copy over the network. And it reads the entry after that request has finished filling it.
TEST_CASE(request_waiting_on_a_slow_cache_entry_writer_keeps_waiting_and_reads_the_finished_entry)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(1));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    // The body arrives one byte every 100ms. So, the transfer takes a whole wait limit — without ever going quiet for
    // more than a tenth of one.
    StallingServer http_server { [](size_t) -> Optional<ServerResponse> {
        return trickled_http_response("max-age=60"sv, "0123456789"sv, 10, AK::Duration::from_milliseconds(100));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    connection.start_request(2, url);

    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "read-from-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 1u);
}

// A request whose cache entry is held open by a request that received data for a while, and then stopped for good,
// bypasses the cache once that request has been quiet for a whole wait limit — and not before.
TEST_CASE(request_waiting_on_a_cache_entry_writer_that_stopped_receiving_data_bypasses_the_cache_once_it_stalls)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(1));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    // The first connection delivers half of its body, one byte every 100ms, and then falls silent — with the connection
    // left open. Any later connection is answered at once.
    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 0)
            return trickled_http_response("max-age=60"sv, "0123456789abcdefghij"sv, 10, AK::Duration::from_milliseconds(100));
        return ServerResponse::at_once(http_response("max-age=60"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    connection.start_request(2, url);

    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "not-cached"sv);
    EXPECT_EQ(http_server.connection_count(), 2u);

    // The second connection arrived only after the first had stopped sending: The waiting request held off for as long
    // as the transfer holding its entry kept receiving data.
    EXPECT_EQ(http_server.connection_count_when_finished(0).value_or(0), 1u);
}

// A request whose cache entry is held open by a transfer that's over on the wire, but whose bytes are still going out
// to a slow client, keeps waiting: The entry is still filling — however slowly — so fetching a second copy would waste
// a request on a response that's already on its way to disk.
TEST_CASE(request_waiting_on_a_cache_entry_a_slow_client_is_still_filling_keeps_waiting)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(1));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    // 8 MiB goes out in 32 KiB pieces, so the transfer is over on the wire in well under a second. The client pipe
    // holds only a small part of that: The rest waits in RequestServer until the client reads what it has.
    auto body = ByteString::repeated('x', 8 * MiB);
    StallingServer http_server { [&](size_t) -> Optional<ServerResponse> {
        return chunked_http_response("max-age=60"sv, body, 32 * KiB, AK::Duration::from_milliseconds(2));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    auto started_at = MonotonicTime::now();
    connection.start_request(1, url);
    connection.start_request(2, url);

    // The client takes 64 KiB every 25ms: three wait limits or so for the whole body, with the entry filling the whole
    // way through — and the request waiting on it has to sit through all of it. And that pace isn't arbitrary:
    // RequestServer writes to the entry only as the pipe takes bytes, and Linux reports a stream socket writable again
    // only once three quarters of its send buffer have drained. So, the client has to take a few hundred KiB well within
    // one limit — or the entry goes quiet for a whole one, and the waiting request rightly gives up on it.
    auto finished = connection.wait_for_request_to_finish_reading_slowly(1, AK::Duration::from_seconds(30), 64 * KiB, AK::Duration::from_milliseconds(25));
    expect_finished_without_error(finished, "written-to-cache"sv);

    // NB: A pipe that could hold the whole body would end the transfer at once — and leave the wait untested.
    EXPECT(MonotonicTime::now() - started_at >= AK::Duration::from_seconds(2));

    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "read-from-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 1u);
}

TEST_CASE(not_modified_response_that_changes_vary_fails_revalidation)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(10));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 1)
            return ServerResponse::at_once("HTTP/1.1 304 Not Modified\r\nETag: \"v1\"\r\nVary: *\r\nConnection: close\r\n\r\n");
        return ServerResponse::at_once(http_response("no-cache"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    // The 304 names another entity than the stored one, so the response is fetched again, unconditionally.
    connection.start_request(2, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 3u);

    connection.start_request(3, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(3, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 4u);
}

TEST_CASE(not_modified_response_with_another_validator_fails_revalidation)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(10));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 1)
            return ServerResponse::at_once("HTTP/1.1 304 Not Modified\r\nETag: \"v2\"\r\nConnection: close\r\n\r\n");
        return ServerResponse::at_once(http_response("no-cache"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    // The 304 names another entity than the stored one, so the response is fetched again, unconditionally.
    connection.start_request(2, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 3u);

    connection.start_request(3, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(3, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 4u);
}

TEST_CASE(truncated_background_revalidation_response_is_not_stored)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(10));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 1)
            return ServerResponse::at_once(ByteString::formatted("{}short", http_response_head("max-age=0, stale-while-revalidate=600"sv, 10)));
        return ServerResponse::at_once(http_response("max-age=0, stale-while-revalidate=600"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    connection.start_request(2, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "read-from-cache"sv);

    // Allow background revalidation to finish.
    (void)connection.wait_for_request_to_finish(0, AK::Duration::from_milliseconds(500));
    EXPECT_EQ(http_server.connection_count(), 2u);

    connection.start_request(3, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(3, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 3u);
}

TEST_CASE(trailer_fields_are_not_stored)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(10));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t) -> Optional<ServerResponse> {
        return ServerResponse::at_once(
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/plain\r\n"
            "Cache-Control: max-age=60\r\n"
            "Transfer-Encoding: chunked\r\n"
            "Trailer: Vary\r\n"
            "Connection: close\r\n"
            "\r\n"
            "5\r\nhello\r\n"
            "0\r\nVary: *\r\n\r\n");
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    connection.start_request(2, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "read-from-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 1u);
}

TEST_CASE(unsafe_request_invalidates_stored_responses)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(10));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 1)
            return ServerResponse::at_once("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
        return ServerResponse::at_once(http_response("max-age=60"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    connection.start_request(2, url, "POST");
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "not-cached"sv);

    connection.start_request(3, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(3, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 3u);
}

// Vary on a revalidation validator must prevent unconditional reuse.
TEST_CASE(response_varying_on_revalidation_validators_is_stored_with_them)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(10));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 1) {
            return ServerResponse::at_once(
                "HTTP/1.1 200 OK\r\n"
                "Content-Length: 11\r\n"
                "Cache-Control: max-age=60\r\n"
                "Vary: If-None-Match\r\n"
                "Connection: close\r\n"
                "\r\n"
                "conditional");
        }
        return ServerResponse::at_once(http_response("no-cache"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    connection.start_request(2, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    connection.start_request(3, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(3, AK::Duration::from_seconds(10)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 3u);
}

TEST_CASE(stopped_revalidation_releases_its_cache_entry)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(10));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 1)
            return {};
        return ServerResponse::at_once(http_response("no-cache"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    connection.start_request(1, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(1, AK::Duration::from_seconds(10)), "written-to-cache"sv);

    connection.start_request(2, url);
    EXPECT(!connection.wait_for_request_to_finish(2, AK::Duration::from_milliseconds(250)).has_value());
    EXPECT_EQ(http_server.connection_count(), 2u);
    connection.stop_request(2);

    connection.start_request(3, url);
    expect_finished_without_error(connection.wait_for_request_to_finish(3, AK::Duration::from_seconds(5)), "written-to-cache"sv);
    EXPECT_EQ(http_server.connection_count(), 3u);
}

TEST_CASE(request_waiting_on_a_trickling_cache_entry_writer_gives_up_after_the_maximum_wait)
{
    RequestServer::Request::set_wait_for_cache_timeout(AK::Duration::from_seconds(1));
    RequestServer::Request::set_maximum_wait_for_cache(AK::Duration::from_seconds(2));
    RequestServer::Request::set_revalidation_stall_timeout(AK::Duration::from_seconds(60));

    TestServer server;
    auto disk_cache = create_test_disk_cache();
    TestConnection connection { server, disk_cache };

    StallingServer http_server { [](size_t connection_index) -> Optional<ServerResponse> {
        if (connection_index == 0)
            return trickled_http_response("max-age=60"sv, ByteString::repeated('x', 80), 80, AK::Duration::from_milliseconds(100));
        return ServerResponse::at_once(http_response("max-age=60"sv, "hello"sv));
    } };

    auto url = http_server.url_for_path("/resource"sv);
    auto started_at = MonotonicTime::now();
    connection.start_request(1, url);
    connection.start_request(2, url);

    expect_finished_without_error(connection.wait_for_request_to_finish(2, AK::Duration::from_seconds(10)), "not-cached"sv);
    EXPECT(MonotonicTime::now() - started_at < AK::Duration::from_seconds(5));
    EXPECT_EQ(http_server.connection_count(), 2u);

    RequestServer::Request::set_maximum_wait_for_cache(AK::Duration::from_seconds(30));
}
