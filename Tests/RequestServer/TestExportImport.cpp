/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Checked.h>
#include <LibCore/EventLoop.h>
#include <LibCore/ImmutableBytes.h>
#include <LibCore/Socket.h>
#include <LibCore/System.h>
#include <LibCore/TCPServer.h>
#include <LibCore/Timer.h>
#include <LibHTTP/Cache/DiskCache.h>
#include <LibHTTP/Cache/Utilities.h>
#include <LibIPC/Transport.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibURL/Origin.h>
#include <LibURL/Parser.h>
#include <LibURL/Site.h>
#include <RequestServer/CURL.h>
#include <RequestServer/CertificateExceptions.h>
#include <RequestServer/ConnectionFromClient.h>
#include <RequestServer/Resolver.h>
#include <RequestServer/ResourceSubstitutionMap.h>

namespace {

static void initialize_libcurl()
{
    static bool libcurl_initialized = [] {
        MUST(RequestServer::initialize_libcurl());
        return true;
    }();
    (void)libcurl_initialized;
}

struct TestServer {
    explicit TestServer(StringView name)
    {
        static Test::TemporaryDirectory const cache_root { "TestExportImport"sv };
        disk_cache = MUST(HTTP::DiskCache::create(HTTP::DiskCache::Mode::Testing, cache_root.path().append(name))).release_value();
    }

    RequestServer::ConnectionFromClient::ConnectionMap connections;
    RequestServer::ConnectionFromClient::RequestTransferLeaseMap request_transfer_leases;
    Optional<HTTP::DiskCache> disk_cache;
};

template<typename Condition>
static bool spin_until_bounded(Core::EventLoop& event_loop, Condition&& condition, AK::Duration timeout)
{
    bool timed_out = false;
    bool completed = false;
    auto timeout_timer = Core::Timer::create_single_shot(timeout, [&] { timed_out = true; });
    auto wake_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(5), [] { });
    timeout_timer->start();
    wake_timer->start();
    event_loop.spin_until([&] {
        if (!completed && !timed_out)
            completed = condition();
        return completed || timed_out;
    });
    wake_timer->stop();
    timeout_timer->stop();
    return completed;
}

HTTP::NetworkIsolationKey navigation_key_for(URL::URL const& url)
{
    auto site = URL::Site::serialize_for_partitioning(url.origin()).release_value();
    return HTTP::NetworkIsolationKey {
        .top_level_site = site,
        .frame_site = site,
        .is_cross_site_main_frame_navigation = true,
    };
}

Vector<HTTP::Header> cacheable_request_headers()
{
    return { { ByteString { HTTP::TEST_CACHE_ENABLED_HEADER }, "1"sv } };
}

// A connection passing a response on leaves the body for its recipient, like a renderer with delivery paused.
enum class ReadsBodies {
    No,
    Yes,
};

// A data connection and the messages it receives, read from outside the event loop.
static HTTP::Cookie::SameSiteContext same_site_top_level_get()
{
    return {
        .status = HTTP::Cookie::SameSiteStatus::SameSite,
        .is_top_level_navigation = true,
        .is_safe_method = true,
    };
}

class TestConnection {
public:
    TestConnection(TestServer& server, ReadsBodies reads_bodies = ReadsBodies::Yes, RequestServer::SiteBinding site_binding = RequestServer::SiteBinding::Unrestricted, RequestServer::ClientRole client_role = RequestServer::ClientRole::Ordinary)
        : m_reads_bodies(reads_bodies)
    {
        initialize_libcurl();

        auto pair = MUST(IPC::Transport::create_paired());
        m_remote_transport = MUST(pair.remote_handle.create_transport());
        m_connection = RequestServer::ConnectionFromClient::construct(
            move(pair.local), RequestServer::IsPrivate::No, site_binding,
            server.connections, server.request_transfer_leases, server.disk_cache, client_role);
    }

    ~TestConnection()
    {
        if (m_connection->is_open())
            m_connection->shutdown();
    }

    int client_id() const { return m_connection->client_id(); }
    bool is_open() const { return m_connection->is_open(); }

    void start_request(u64 request_id, URL::URL url, HTTP::NetworkIsolationKey network_isolation_key, bool create_transfer_lease)
    {
        auto message = make<Messages::RequestServer::StartRequest>(request_id, ByteString { "GET" }, move(url), cacheable_request_headers(), ByteBuffer {}, HTTP::CacheMode::Default, move(network_isolation_key), HTTP::Cookie::IncludeCredentials::No, create_transfer_lease, Optional<u32> {}, false, 0, HTTP::Cookie::SameSiteContext {});
        VERIFY(!dispatch(move(message)));
    }

    void adopt_request(int source_client_id, u64 source_request_id, u64 target_request_id, bool preserve_transfer_lease, int owner_client_id)
    {
        auto message = make<Messages::RequestServer::AdoptRequest>(source_client_id, source_request_id, target_request_id, preserve_transfer_lease, owner_client_id);
        VERIFY(!dispatch(move(message)));
    }

    void stop_request(u64 request_id)
    {
        VERIFY(dispatch(make<Messages::RequestServer::StopRequest>(request_id)));
    }

    Optional<Requests::ExportedRequest> export_request(u64 request_id)
    {
        auto response = dispatch(make<Messages::RequestServer::ExportRequest>(request_id));
        if (!response)
            return {};

        Queue<IPC::Attachment> attachments;
        for (auto& attachment : response->take_attachments())
            attachments.enqueue(move(attachment));
        auto message = MUST(RequestServerEndpoint::decode_message(response->data(), attachments));
        VERIFY(message->message_id() == Messages::RequestServer::ExportRequestResponse::static_message_id());
        return message.template release_nonnull<Messages::RequestServer::ExportRequestResponse>()->take_exported_request();
    }

    void import_request(u64 request_id, Requests::ExportedRequest exported, bool create_transfer_lease)
    {
        auto message = make<Messages::RequestServer::ImportRequest>(request_id, move(exported), create_transfer_lease);
        VERIFY(!dispatch(move(message)));
    }

    bool start_browser_navigation(u64 request_id, URL::URL url, HTTP::NetworkIsolationKey network_isolation_key, int permitted_client_id)
    {
        auto response = dispatch_response<Messages::RequestServer::StartBrowserNavigationResponse>(make<Messages::RequestServer::StartBrowserNavigation>(request_id, move(url), Vector<HTTP::Header> {}, HTTP::CacheMode::Default, move(network_isolation_key), HTTP::Cookie::IncludeCredentials::No, same_site_top_level_get(), false, Optional<HTTP::Cookie::SameSiteStatus> {}, permitted_client_id, static_cast<i32>(Core::System::getpid()), 0));
        return response->accepted();
    }

    bool seal_browser_navigation(u64 original_request_id, int final_client_id)
    {
        auto response = dispatch_response<Messages::RequestServer::SealBrowserNavigationResponse>(make<Messages::RequestServer::SealBrowserNavigation>(original_request_id, final_client_id));
        return response->sealed();
    }

    bool cancel_browser_navigation(u64 original_request_id)
    {
        auto response = dispatch_response<Messages::RequestServer::CancelBrowserNavigationResponse>(make<Messages::RequestServer::CancelBrowserNavigation>(original_request_id));
        return response->canceled();
    }

    NonnullOwnPtr<Messages::RequestServer::BrowserNavigationMetadataResponse> browser_navigation_metadata(u64 original_request_id)
    {
        return dispatch_response<Messages::RequestServer::BrowserNavigationMetadataResponse>(make<Messages::RequestServer::BrowserNavigationMetadata>(original_request_id));
    }

    void release_request_transfer_lease(Requests::RequestTransferLeaseKey const& lease_key)
    {
        auto message = make<Messages::RequestServer::ReleaseRequestTransferLease>(lease_key.source_client_id, lease_key.source_request_id);
        VERIFY(!dispatch(move(message)));
    }

    // Drain response bodies while waiting so the transfer cannot stall on a full pipe.
    template<typename MessageType>
    NonnullOwnPtr<MessageType> wait_for(Core::EventLoop& event_loop, u64 request_id)
    {
        auto wake_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(5), [] { });
        wake_timer->start();

        OwnPtr<MessageType> result;
        event_loop.spin_until([&] {
            read_client_messages();
            read_response_bodies();
            for (size_t i = 0; i < m_messages.size(); ++i) {
                if (m_messages[i]->message_id() != MessageType::static_message_id())
                    continue;
                auto message = m_messages.take(i).template release_nonnull<MessageType>();
                if (message->request_id() != request_id)
                    continue;
                result = move(message);
                return true;
            }
            return false;
        });
        return result.release_nonnull();
    }

    template<typename MessageType>
    OwnPtr<MessageType> wait_for_bounded(Core::EventLoop& event_loop, u64 request_id, AK::Duration timeout)
    {
        OwnPtr<MessageType> result;
        spin_until_bounded(event_loop, [&] {
            read_client_messages();
            read_response_bodies();
            result = take_message<MessageType>(request_id);
            return !!result; }, timeout);
        return result;
    }

    ByteBuffer read_whole_body(Core::EventLoop& event_loop, u64 request_id)
    {
        auto wake_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(5), [] { });
        wake_timer->start();

        event_loop.spin_until([&] {
            read_client_messages();
            read_response_bodies();
            return m_ended_bodies.contains(request_id);
        });
        return m_bodies.take(request_id).release_value();
    }

    Optional<ByteBuffer> read_whole_body_bounded(Core::EventLoop& event_loop, u64 request_id, AK::Duration timeout)
    {
        bool completed = spin_until_bounded(event_loop, [&] {
            read_client_messages();
            read_response_bodies();
            return m_ended_bodies.contains(request_id); }, timeout);
        if (!completed)
            return {};
        return m_bodies.take(request_id).release_value();
    }

    Optional<ByteBuffer> read_body_file_bounded(Core::EventLoop& event_loop, u64 request_id, size_t expected_size, AK::Duration timeout)
    {
        Optional<IPC::File> body_file;
        u64 body_file_offset = 0;
        u64 body_file_size = 0;
        bool received_file = spin_until_bounded(event_loop, [&] {
            read_client_messages();
            if (auto message = take_message<Messages::RequestClient::RequestBodyFileAvailable>(request_id)) {
                body_file_offset = message->offset();
                body_file_size = message->size();
                body_file = message->take_fd();
                return true;
            }
            if (auto message = take_message<Messages::RequestClient::RequestCachedBodyFileAvailable>(request_id)) {
                body_file_offset = message->offset();
                body_file_size = message->size();
                body_file = message->take_fd();
                return true;
            }
            return false;
        }, timeout);
        if (!received_file || !body_file.has_value() || body_file_size != expected_size || body_file_offset > NumericLimits<i64>::max())
            return {};

        if (!AK::is_within_range<off_t>(body_file_offset))
            return {};
        auto body = Core::ImmutableBytes::map_from_fd_range_and_close(body_file->take_fd(), "TestExportImport body"sv, static_cast<off_t>(body_file_offset), expected_size);
        if (body.is_error())
            return {};
        auto copy = body.value().copy_to_byte_buffer();
        if (copy.is_error())
            return {};
        return copy.release_value();
    }

    Optional<ByteBuffer> read_body_bytes_bounded(Core::EventLoop& event_loop, u64 request_id, size_t expected_size, AK::Duration timeout)
    {
        bool received = spin_until_bounded(event_loop, [&] {
            read_client_messages();
            read_response_bodies();
            return body_size_so_far(request_id) >= expected_size; }, timeout);
        if (!received)
            return {};
        return m_bodies.take(request_id).release_value();
    }

    size_t body_size_so_far(u64 request_id) const
    {
        return m_bodies.get(request_id).map([](auto const& body) { return body.size(); }).value_or(0);
    }

    void enable_body_reads() { m_reads_bodies = ReadsBodies::Yes; }

    void read_client_messages()
    {
        (void)m_remote_transport->read_as_many_messages_as_possible_without_blocking([&](auto&& raw_message) {
            auto message = MUST(RequestClientEndpoint::decode_message(raw_message.bytes.bytes(), raw_message.attachments));
            if (message->message_id() == Messages::RequestClient::RequestStarted::static_message_id()) {
                auto& started = static_cast<Messages::RequestClient::RequestStarted&>(*message);
                auto socket = MUST(Core::LocalSocket::adopt_fd(started.fd().take_fd()));
                socket->set_notifications_enabled(false);
                MUST(socket->set_blocking(false));
                m_response_sockets.set(started.request_id(), move(socket));
                m_bodies.ensure(started.request_id());
            }
            m_messages.append(move(message));
        });
    }

    void read_response_bodies()
    {
        if (m_reads_bodies == ReadsBodies::No)
            return;

        u8 buffer[64 * KiB];
        Vector<u64> ended;
        for (auto& [request_id, socket] : m_response_sockets) {
            while (true) {
                auto bytes = socket->read_some({ buffer, sizeof(buffer) });
                if (bytes.is_error()) {
                    if (bytes.error().code() != EAGAIN && bytes.error().code() != EWOULDBLOCK)
                        ended.append(request_id);
                    break;
                }
                if (bytes.value().is_empty()) {
                    if (socket->is_eof())
                        ended.append(request_id);
                    break;
                }
                MUST(m_bodies.ensure(request_id).try_append(bytes.value()));
            }
        }
        for (auto request_id : ended) {
            m_response_sockets.remove(request_id);
            m_ended_bodies.set(request_id);
        }
    }

private:
    template<typename ResponseType>
    NonnullOwnPtr<ResponseType> dispatch_response(NonnullOwnPtr<IPC::Message> message)
    {
        auto response = dispatch(move(message));
        VERIFY(response);
        Queue<IPC::Attachment> attachments;
        for (auto& attachment : response->take_attachments())
            attachments.enqueue(move(attachment));
        auto decoded = MUST(RequestServerEndpoint::decode_message(response->data(), attachments));
        VERIFY(decoded->message_id() == ResponseType::static_message_id());
        return decoded.template release_nonnull<ResponseType>();
    }

    template<typename MessageType>
    OwnPtr<MessageType> take_message(u64 request_id)
    {
        for (size_t i = 0; i < m_messages.size(); ++i) {
            if (m_messages[i]->message_id() != MessageType::static_message_id())
                continue;
            auto const& message = static_cast<MessageType const&>(*m_messages[i]);
            if (message.request_id() != request_id)
                continue;
            return m_messages.take(i).template release_nonnull<MessageType>();
        }
        return nullptr;
    }

    OwnPtr<IPC::MessageBuffer> dispatch(NonnullOwnPtr<IPC::Message> message)
    {
        return MUST(static_cast<RequestServerEndpoint::Stub&>(*m_connection).handle(move(message)));
    }

    ReadsBodies m_reads_bodies { ReadsBodies::Yes };
    OwnPtr<IPC::Transport> m_remote_transport;
    RefPtr<RequestServer::ConnectionFromClient> m_connection;
    Vector<NonnullOwnPtr<IPC::Message>> m_messages;
    HashMap<u64, NonnullOwnPtr<Core::LocalSocket>> m_response_sockets;
    HashMap<u64, ByteBuffer> m_bodies;
    HashTable<u64> m_ended_bodies;
};

// A local HTTP server that answers every request with the same cacheable body, a piece at a time.
class DrippingServer {
public:
    DrippingServer(ByteBuffer body, size_t piece_size, AK::Duration interval)
        : m_body(move(body))
        , m_piece_size(piece_size)
        , m_interval(interval)
    {
        m_server = MUST(Core::TCPServer::try_create());
        MUST(m_server->listen(IPv4Address { 127, 0, 0, 1 }, 0));
        m_server->on_ready_to_accept = [this] {
            auto socket = MUST(m_server->accept());
            MUST(socket->set_blocking(false));
            ++m_request_count;
            m_connections.append(make<Connection>(move(socket)));
            auto& connection = *m_connections.last();
            connection.socket->on_ready_to_read = [this, &connection] {
                if (!connection.socket->is_open())
                    return;
                u8 buffer[4096];
                auto bytes = connection.socket->read_some({ buffer, sizeof(buffer) });
                if (bytes.is_error() || bytes.value().is_empty()) {
                    connection.socket->on_ready_to_read = nullptr;
                    if (connection.piece_timer)
                        connection.piece_timer->stop();
                    connection.peer_closed = true;
                    return;
                }
                if (connection.started)
                    return;
                connection.started = true;
                MUST(connection.socket->set_blocking(true));
                auto head = ByteString::formatted("HTTP/1.1 200 OK\r\nCache-Control: max-age=600\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", m_body.size());
                MUST(connection.socket->write_until_depleted(head.bytes()));
                MUST(connection.socket->set_blocking(false));
                connection.piece_timer = Core::Timer::create_repeating(m_interval, [this, &connection] { write_piece(connection); });
                write_piece(connection);
                connection.piece_timer->start();
            };
        };
    }

    URL::URL url() const
    {
        return URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/document", *m_server->local_port())).release_value();
    }

    void end_first_transfer_early_at(size_t offset) { m_first_transfer_end = offset; }

    size_t request_count() const { return m_request_count; }
    bool peer_closed(size_t index) const { return m_connections[index]->peer_closed; }
    bool finished(size_t index) const { return m_connections[index]->offset == m_body.size(); }
    size_t bytes_sent(size_t index) const { return m_connections[index]->offset; }

private:
    struct Connection {
        AK_ALLOC_WITH_KMALLOC;

        explicit Connection(NonnullOwnPtr<Core::TCPSocket> socket)
            : socket(move(socket))
        {
        }

        NonnullOwnPtr<Core::TCPSocket> socket;
        bool started { false };
        bool peer_closed { false };
        size_t offset { 0 };
        RefPtr<Core::Timer> piece_timer;
    };

    void write_piece(Connection& connection)
    {
        // A timer tick may already be queued when the transfer ends.
        if (connection.peer_closed || connection.offset == m_body.size() || !connection.socket->is_open())
            return;
        auto piece = m_body.bytes().slice(connection.offset, min(m_piece_size, m_body.size() - connection.offset));
        MUST(connection.socket->set_blocking(true));
        if (connection.socket->write_until_depleted(piece).is_error()) {
            connection.peer_closed = true;
            connection.piece_timer->stop();
            return;
        }
        MUST(connection.socket->set_blocking(false));
        connection.offset += piece.size();
        auto ends_early = m_first_transfer_end.has_value() && &connection == m_connections.first().ptr() && connection.offset >= *m_first_transfer_end;
        if (connection.offset == m_body.size() || ends_early) {
            connection.piece_timer->stop();
            connection.socket->close();
        }
    }

    RefPtr<Core::TCPServer> m_server;
    Vector<NonnullOwnPtr<Connection>> m_connections;
    ByteBuffer m_body;
    size_t m_piece_size { 0 };
    AK::Duration m_interval;
    size_t m_request_count { 0 };
    Optional<size_t> m_first_transfer_end;
};

ByteBuffer patterned_body(size_t size)
{
    auto body = MUST(ByteBuffer::create_uninitialized(size));
    for (size_t i = 0; i < size; ++i)
        body[i] = static_cast<u8>('a' + ((i * 7) % 26));
    return body;
}

}

TEST_CASE(exported_response_is_delivered_and_cached_by_the_importing_request_server)
{
    Core::EventLoop event_loop;
    TestServer source_server { "export-source"sv };
    TestServer target_server { "export-target"sv };
    DrippingServer http_server { patterned_body(300 * KiB), 16 * KiB, AK::Duration::from_milliseconds(2) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);
    auto const stage_timeout = AK::Duration::from_seconds(5);

    // Mirror navigation: the document's process fetches the response, then the UI process adopts it.
    TestConnection navigator { source_server, ReadsBodies::No };
    TestConnection source_ui { source_server, ReadsBodies::No };
    navigator.start_request(1, url, key, true);
    (void)navigator.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 1);
    source_ui.adopt_request(navigator.client_id(), 1, 10, true, navigator.client_id());
    (void)source_ui.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 10);

    // Transfer through the target site's UI client before another client adopts the response.
    auto exported = source_ui.export_request(10);
    EXPECT(exported.has_value());
    if (!exported.has_value())
        return;
    auto transfer_notice = source_ui.wait_for_bounded<Messages::RequestClient::RequestTransferred>(event_loop, 10, stage_timeout);
    EXPECT(transfer_notice);
    if (!transfer_notice)
        return;

    TestConnection target_ui { target_server, ReadsBodies::No };
    TestConnection target { target_server };
    target_ui.import_request(20, exported.release_value(), true);
    (void)target_ui.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 20);
    target.adopt_request(target_ui.client_id(), 20, 30, false, target_ui.client_id());

    auto headers = target.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 30, stage_timeout);
    EXPECT(headers);
    if (!headers)
        return;
    EXPECT_EQ(headers->server_request_url(), url);
    EXPECT_EQ(headers->status_code(), 200u);
    EXPECT(headers->response_headers().first_matching([](auto const& header) { return header.name == "Cache-Control"sv; }).has_value());

    auto finished = target.wait_for_bounded<Messages::RequestClient::RequestFinished>(event_loop, 30, stage_timeout);
    EXPECT(finished);
    if (!finished)
        return;
    EXPECT(!finished->network_error().has_value());
    EXPECT_EQ(finished->total_size(), 300 * KiB);

    auto body = target.read_whole_body_bounded(event_loop, 30, stage_timeout);
    EXPECT(body.has_value());
    if (!body.has_value())
        return;
    EXPECT_EQ(body->size(), 300 * KiB);
    EXPECT(*body == patterned_body(300 * KiB));

    target.start_request(31, url, key, false);
    auto cached_headers = target.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 31, stage_timeout);
    EXPECT(cached_headers);
    if (!cached_headers)
        return;
    EXPECT_EQ(cached_headers->server_request_url(), url);
    EXPECT_EQ(cached_headers->status_code(), 200u);
    auto cache_status = cached_headers->response_headers().first_matching([](auto const& header) { return header.name == HTTP::TEST_CACHE_STATUS_HEADER; });
    EXPECT(cache_status.has_value());
    if (!cache_status.has_value())
        return;
    EXPECT_EQ(cache_status->value, "read-from-cache"sv);
    auto cached_finished = target.wait_for_bounded<Messages::RequestClient::RequestFinished>(event_loop, 31, stage_timeout);
    EXPECT(cached_finished);
    if (!cached_finished)
        return;
    auto imported_cache_body = target.read_body_file_bounded(event_loop, 31, 300 * KiB, stage_timeout);
    EXPECT(imported_cache_body.has_value());
    if (!imported_cache_body.has_value())
        return;
    EXPECT(*imported_cache_body == patterned_body(300 * KiB));

    // The exporter also cached the original chunked network response; verify that cache is byte-for-byte exact.
    TestConnection network_cache_reader { source_server };
    network_cache_reader.start_request(32, url, key, false);
    auto network_cached_headers = network_cache_reader.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 32, stage_timeout);
    EXPECT(network_cached_headers);
    if (!network_cached_headers)
        return;
    auto network_cache_status = network_cached_headers->response_headers().first_matching([](auto const& header) { return header.name == HTTP::TEST_CACHE_STATUS_HEADER; });
    EXPECT(network_cache_status.has_value());
    if (!network_cache_status.has_value())
        return;
    EXPECT_EQ(network_cache_status->value, "read-from-cache"sv);
    auto network_cache_finished = network_cache_reader.wait_for_bounded<Messages::RequestClient::RequestFinished>(event_loop, 32, stage_timeout);
    EXPECT(network_cache_finished);
    if (!network_cache_finished)
        return;
    auto network_cache_body = network_cache_reader.read_body_file_bounded(event_loop, 32, 300 * KiB, stage_timeout);
    EXPECT(network_cache_body.has_value());
    if (!network_cache_body.has_value())
        return;
    EXPECT(*network_cache_body == patterned_body(300 * KiB));
    EXPECT_EQ(http_server.request_count(), 1u);
}

TEST_CASE(imported_response_whose_transfer_failed_is_not_cached)
{
    Core::EventLoop event_loop;
    TestServer source_server { "failed-export-source"sv };
    TestServer target_server { "failed-export-target"sv };
    DrippingServer http_server { patterned_body(300 * KiB), 16 * KiB, AK::Duration::from_milliseconds(2) };
    http_server.end_first_transfer_early_at(128 * KiB);
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    TestConnection navigator { source_server, ReadsBodies::No };
    TestConnection source_ui { source_server, ReadsBodies::No };
    navigator.start_request(1, url, key, true);
    (void)navigator.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 1);
    source_ui.adopt_request(navigator.client_id(), 1, 10, true, navigator.client_id());
    (void)source_ui.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 10);

    auto exported = source_ui.export_request(10);
    EXPECT(exported.has_value());

    TestConnection target_ui { target_server, ReadsBodies::No };
    TestConnection target { target_server };
    target_ui.import_request(20, exported.release_value(), true);
    target.adopt_request(target_ui.client_id(), 20, 30, false, target_ui.client_id());

    auto finished = target.wait_for<Messages::RequestClient::RequestFinished>(event_loop, 30);
    EXPECT(finished->network_error().has_value());

    target.start_request(31, url, key, false);
    auto headers = target.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 31);
    auto cache_status = headers->response_headers().first_matching([](auto const& header) { return header.name == HTTP::TEST_CACHE_STATUS_HEADER; });
    EXPECT(cache_status.has_value());
    EXPECT_NE(cache_status->value, "read-from-cache"sv);
    (void)target.wait_for<Messages::RequestClient::RequestFinished>(event_loop, 31);
    EXPECT_EQ(http_server.request_count(), 2u);
}

TEST_CASE(exporter_reports_a_response_from_a_server_with_a_certificate_exception)
{
    Core::EventLoop event_loop;
    TestServer server { "certificate-exception-export"sv };
    DrippingServer http_server { patterned_body(16 * KiB), 16 * KiB, AK::Duration::from_milliseconds(2) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    RequestServer::add_certificate_exception(url.serialized_host().to_byte_string(), url.port_or_default(), "00"sv);

    TestConnection navigator { server, ReadsBodies::No };
    TestConnection ui { server, ReadsBodies::No };
    navigator.start_request(1, url, key, true);
    (void)navigator.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 1);
    ui.adopt_request(navigator.client_id(), 1, 10, true, navigator.client_id());
    (void)ui.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 10);

    auto exported = ui.export_request(10);
    EXPECT(exported.has_value());
    EXPECT(exported->may_rely_on_certificate_exception);
}

TEST_CASE(imported_response_that_may_rely_on_a_certificate_exception_is_not_cached)
{
    Core::EventLoop event_loop;
    TestServer source_server { "certificate-exception-source"sv };
    TestServer target_server { "certificate-exception-target"sv };
    DrippingServer http_server { patterned_body(64 * KiB), 16 * KiB, AK::Duration::from_milliseconds(2) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    TestConnection navigator { source_server, ReadsBodies::No };
    TestConnection source_ui { source_server, ReadsBodies::No };
    navigator.start_request(1, url, key, true);
    (void)navigator.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 1);
    source_ui.adopt_request(navigator.client_id(), 1, 10, true, navigator.client_id());
    (void)source_ui.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 10);

    auto exported = source_ui.export_request(10);
    EXPECT(exported.has_value());

    // NB: The target RequestServer has no exception for the server, so only the exporter's word keeps this uncached.
    exported->may_rely_on_certificate_exception = true;

    TestConnection target_ui { target_server, ReadsBodies::No };
    TestConnection target { target_server };
    target_ui.import_request(20, exported.release_value(), true);
    (void)target_ui.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 20);
    target.adopt_request(target_ui.client_id(), 20, 30, false, target_ui.client_id());
    auto finished = target.wait_for<Messages::RequestClient::RequestFinished>(event_loop, 30);
    EXPECT(!finished->network_error().has_value());
    (void)target.read_whole_body(event_loop, 30);

    target.start_request(31, url, key, false);
    auto headers = target.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 31);
    auto cache_status = headers->response_headers().first_matching([](auto const& header) { return header.name == HTTP::TEST_CACHE_STATUS_HEADER; });
    EXPECT(cache_status.has_value());
    EXPECT_NE(cache_status->value, "read-from-cache"sv);
    (void)target.wait_for<Messages::RequestClient::RequestFinished>(event_loop, 31);
    EXPECT_EQ(http_server.request_count(), 2u);
}

TEST_CASE(failed_request_with_a_transfer_lease_releases_its_cache_entry)
{
    Core::EventLoop event_loop;
    TestServer server { "failed-lease"sv };
    DrippingServer http_server { patterned_body(300 * KiB), 16 * KiB, AK::Duration::from_milliseconds(2) };
    http_server.end_first_transfer_early_at(128 * KiB);
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    TestConnection connection { server };
    connection.start_request(1, url, key, true);
    auto finished = connection.wait_for<Messages::RequestClient::RequestFinished>(event_loop, 1);
    EXPECT(finished->network_error().has_value());

    connection.start_request(2, url, key, false);
    auto headers = connection.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 2);
    auto cache_status = headers->response_headers().first_matching([](auto const& header) { return header.name == HTTP::TEST_CACHE_STATUS_HEADER; });
    EXPECT(cache_status.has_value());
    EXPECT_EQ(cache_status->value, "written-to-cache"sv);
    (void)connection.wait_for<Messages::RequestClient::RequestFinished>(event_loop, 2);
}

TEST_CASE(stopping_an_imported_request_aborts_the_transfer)
{
    Core::EventLoop event_loop;
    TestServer source_server { "abort-source"sv };
    TestServer target_server { "abort-target"sv };
    // A body that takes far longer to arrive than the test runs for.
    DrippingServer http_server { patterned_body(8 * MiB), 4 * KiB, AK::Duration::from_milliseconds(10) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    TestConnection navigator { source_server, ReadsBodies::No };
    TestConnection source_ui { source_server, ReadsBodies::No };
    navigator.start_request(1, url, key, true);
    (void)navigator.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 1);
    source_ui.adopt_request(navigator.client_id(), 1, 10, true, navigator.client_id());
    (void)source_ui.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 10);

    auto exported = source_ui.export_request(10);
    EXPECT(exported.has_value());

    TestConnection target_ui { target_server, ReadsBodies::No };
    TestConnection target { target_server };
    target_ui.import_request(20, exported.release_value(), true);
    target.adopt_request(target_ui.client_id(), 20, 30, false, target_ui.client_id());
    (void)target.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 30);

    event_loop.spin_until([&] {
        target.read_client_messages();
        target.read_response_bodies();
        return target.body_size_so_far(30) >= 16 * KiB;
    });
    target.stop_request(30);

    auto wake_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(5), [] { });
    wake_timer->start();
    event_loop.spin_until([&] { return http_server.peer_closed(0); });
    EXPECT(!http_server.finished(0));
}

TEST_CASE(only_unrestricted_clients_may_move_responses)
{
    Core::EventLoop event_loop;
    TestServer server { "bound-export"sv };
    DrippingServer http_server { patterned_body(1 * KiB), 1 * KiB, AK::Duration::from_milliseconds(1) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    TestConnection exporter { server, ReadsBodies::No, RequestServer::SiteBinding::Bound };
    EXPECT(!exporter.export_request(1).has_value());
    EXPECT(!exporter.is_open());

    TestConnection navigator { server, ReadsBodies::No };
    navigator.start_request(1, url, key, true);
    (void)navigator.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, 1);
    auto exported = navigator.export_request(1);
    EXPECT(exported.has_value());

    TestConnection importer { server, ReadsBodies::No, RequestServer::SiteBinding::Bound };
    importer.import_request(2, exported.release_value(), true);
    EXPECT(!importer.is_open());
}

TEST_CASE(responses_for_other_sites_are_not_cached_by_a_site_request_server)
{
    Core::EventLoop event_loop;
    TestServer server { "own-site"sv };
    DrippingServer http_server { patterned_body(4 * KiB), 4 * KiB, AK::Duration::from_milliseconds(1) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    RequestServer::set_process_top_level_site("https://other.example"_utf16);
    ScopeGuard reset_site = [] { RequestServer::set_process_top_level_site({}); };

    TestConnection client { server };
    for (u64 request_id : { 1u, 2u }) {
        client.start_request(request_id, url, key, false);
        auto headers = client.wait_for<Messages::RequestClient::HeadersBecameAvailable>(event_loop, request_id);
        // A request that never touches the disk cache reports no cache status at all.
        auto cache_status = headers->response_headers().first_matching([](auto const& header) { return header.name == HTTP::TEST_CACHE_STATUS_HEADER; });
        EXPECT(!cache_status.has_value());
        (void)client.wait_for<Messages::RequestClient::RequestFinished>(event_loop, request_id);
    }
    EXPECT_EQ(http_server.request_count(), 2u);
}

TEST_CASE(browser_navigation_seal_keeps_deadline_and_final_adoption_retires_expiry_without_stopping_body)
{
    Core::EventLoop event_loop;
    TestServer server { "browser-navigation-expiry"sv };
    auto expected_body = patterned_body(256 * KiB);
    DrippingServer http_server { expected_body, 4 * KiB, AK::Duration::from_milliseconds(5) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    TestConnection issuer { server, ReadsBodies::No, RequestServer::SiteBinding::Unrestricted, RequestServer::ClientRole::BrowserUI };
    TestConnection unrelated_issuer { server, ReadsBodies::No, RequestServer::SiteBinding::Unrestricted, RequestServer::ClientRole::BrowserUI };
    TestConnection consumer { server, ReadsBodies::No };

    constexpr u64 request_id = 41;
    constexpr u64 unrelated_request_id = 73;
    auto const lease_key = Requests::RequestTransferLeaseKey { issuer.client_id(), request_id };
    auto const unrelated_lease_key = Requests::RequestTransferLeaseKey { unrelated_issuer.client_id(), unrelated_request_id };

    EXPECT(issuer.start_browser_navigation(request_id, url, key, consumer.client_id()));
    EXPECT(unrelated_issuer.start_browser_navigation(unrelated_request_id, url, key, consumer.client_id()));

    auto initial_deadline = server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at;
    auto unrelated_deadline = server.request_transfer_leases.get(unrelated_lease_key)->browser_navigation->expires_at;
    auto expiry_timer = server.request_transfer_leases.get(lease_key)->browser_navigation->expiry_timer;
    EXPECT(expiry_timer);
    EXPECT(expiry_timer->is_active());
    auto unrelated_expiry_timer = server.request_transfer_leases.get(unrelated_lease_key)->browser_navigation->expiry_timer;
    EXPECT(unrelated_expiry_timer);

    auto issuer_headers = issuer.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, request_id, AK::Duration::from_seconds(3));
    auto unrelated_headers = unrelated_issuer.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, unrelated_request_id, AK::Duration::from_seconds(3));
    VERIFY(issuer_headers);
    VERIFY(unrelated_headers);
    EXPECT_EQ(issuer_headers->status_code(), 200u);
    EXPECT_EQ(unrelated_headers->status_code(), 200u);
    EXPECT_EQ(http_server.request_count(), 2u);

    // A sealed request that has not been adopted by its final consumer still expires against the original deadline.
    EXPECT(issuer.seal_browser_navigation(request_id, consumer.client_id()));
    EXPECT_EQ(server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at, initial_deadline);
    EXPECT(expiry_timer->is_active());
    server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at = MonotonicTime::now() - AK::Duration::from_milliseconds(1);
    expiry_timer->restart(AK::Duration {});
    EXPECT(spin_until_bounded(event_loop, [&] { return !server.request_transfer_leases.contains(lease_key); }, AK::Duration::from_seconds(2)));

    // The actual final adoption stops the original timer while the response body is still streaming. Retaining an
    // external timer reference makes stop observable independently of the broker record clearing its reference.
    constexpr u64 unrelated_adopted_request_id = 104;
    EXPECT(unrelated_issuer.seal_browser_navigation(unrelated_request_id, consumer.client_id()));
    EXPECT_EQ(server.request_transfer_leases.get(unrelated_lease_key)->browser_navigation->expires_at, unrelated_deadline);
    EXPECT(unrelated_expiry_timer->is_active());
    consumer.adopt_request(unrelated_issuer.client_id(), unrelated_request_id, unrelated_adopted_request_id, true, consumer.client_id());
    auto unrelated_adopted_headers = consumer.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, unrelated_adopted_request_id, AK::Duration::from_seconds(3));
    VERIFY(unrelated_adopted_headers);
    auto unrelated_record = server.request_transfer_leases.get(unrelated_lease_key);
    VERIFY(unrelated_record.has_value() && unrelated_record->browser_navigation.has_value());
    EXPECT(unrelated_record->browser_navigation->final_adopted);
    EXPECT(!unrelated_record->browser_navigation->expiry_timer);
    EXPECT_EQ(unrelated_record->browser_navigation->expires_at, unrelated_deadline);
    EXPECT(!unrelated_expiry_timer->is_active());
    EXPECT(spin_until_bounded(event_loop, [&] {
        consumer.read_client_messages();
        return http_server.bytes_sent(1) > 0;
    }, AK::Duration::from_seconds(2)));
    EXPECT(http_server.bytes_sent(1) < expected_body.size());

    unrelated_record->browser_navigation->expires_at = MonotonicTime::now() - AK::Duration::from_milliseconds(1);
    unrelated_expiry_timer->restart(AK::Duration {});
    EXPECT(spin_until_bounded(event_loop, [&] {
        consumer.read_client_messages();
        return !unrelated_expiry_timer->is_active();
    }, AK::Duration::from_seconds(2)));
    auto after_old_deadline = unrelated_issuer.browser_navigation_metadata(unrelated_request_id);
    EXPECT(after_old_deadline->found());
    EXPECT(after_old_deadline->metadata_available());
    EXPECT(server.request_transfer_leases.contains(unrelated_lease_key));

    consumer.release_request_transfer_lease(unrelated_lease_key);
    consumer.enable_body_reads();
    auto body = consumer.read_whole_body_bounded(event_loop, unrelated_adopted_request_id, AK::Duration::from_seconds(5));
    VERIFY(body.has_value());
    EXPECT(body.value() == expected_body);
    EXPECT(!server.request_transfer_leases.contains(unrelated_lease_key));
    EXPECT_EQ(http_server.request_count(), 2u);
}

TEST_CASE(browser_navigation_expiry_uses_fixed_deadline_and_preserves_unrelated_lease)
{
    Core::EventLoop event_loop;
    TestServer server { "browser-navigation-expiry"sv };
    auto expected_body = patterned_body(16 * KiB);
    DrippingServer http_server { expected_body, 4 * KiB, AK::Duration::from_milliseconds(1) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);

    TestConnection issuer { server, ReadsBodies::No, RequestServer::SiteBinding::Unrestricted, RequestServer::ClientRole::BrowserUI };
    TestConnection unrelated_issuer { server, ReadsBodies::No, RequestServer::SiteBinding::Unrestricted, RequestServer::ClientRole::BrowserUI };
    TestConnection consumer { server, ReadsBodies::Yes };

    constexpr u64 request_id = 41;
    constexpr u64 unrelated_request_id = 73;
    constexpr u64 adopted_request_id = 101;
    auto const lease_key = Requests::RequestTransferLeaseKey { issuer.client_id(), request_id };
    auto const unrelated_lease_key = Requests::RequestTransferLeaseKey { unrelated_issuer.client_id(), unrelated_request_id };

    EXPECT(issuer.start_browser_navigation(request_id, url, key, consumer.client_id()));
    EXPECT(unrelated_issuer.start_browser_navigation(unrelated_request_id, url, key, consumer.client_id()));

    auto initial_deadline = server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at;
    auto unrelated_deadline = server.request_transfer_leases.get(unrelated_lease_key)->browser_navigation->expires_at;
    auto expiry_timer = server.request_transfer_leases.get(lease_key)->browser_navigation->expiry_timer;
    EXPECT(expiry_timer);

    auto issuer_headers = issuer.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, request_id, AK::Duration::from_seconds(3));
    auto unrelated_headers = unrelated_issuer.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, unrelated_request_id, AK::Duration::from_seconds(3));
    VERIFY(issuer_headers);
    VERIFY(unrelated_headers);
    EXPECT_EQ(issuer_headers->status_code(), 200u);
    EXPECT_EQ(unrelated_headers->status_code(), 200u);
    EXPECT_EQ(http_server.request_count(), 2u);

    auto before_adoption_metadata = issuer.browser_navigation_metadata(request_id);
    EXPECT(before_adoption_metadata->found());
    EXPECT(before_adoption_metadata->metadata_available());
    EXPECT(before_adoption_metadata->headers_ready());
    EXPECT_EQ(server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at, initial_deadline);

    consumer.adopt_request(issuer.client_id(), request_id, adopted_request_id, true, consumer.client_id());
    auto adopted_headers = consumer.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, adopted_request_id, AK::Duration::from_seconds(3));
    VERIFY(adopted_headers);
    EXPECT_EQ(adopted_headers->server_request_url(), url);
    EXPECT_EQ(adopted_headers->status_code(), 200u);
    EXPECT_EQ(server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at, initial_deadline);

    auto after_adoption_metadata = issuer.browser_navigation_metadata(request_id);
    EXPECT(after_adoption_metadata->found());
    EXPECT(after_adoption_metadata->metadata_available());
    EXPECT(after_adoption_metadata->headers_ready());
    EXPECT_EQ(server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at, initial_deadline);

    auto finished = consumer.wait_for_bounded<Messages::RequestClient::RequestFinished>(event_loop, adopted_request_id, AK::Duration::from_seconds(3));
    VERIFY(finished);
    EXPECT(!finished->network_error().has_value());
    EXPECT_EQ(finished->total_size(), expected_body.size());
    // The completed Request remains owned by the transfer lease, so its pipe writer is retained until lease teardown.
    // Prove all response bytes arrived without waiting for EOF before triggering expiry.
    auto body = consumer.read_body_bytes_bounded(event_loop, adopted_request_id, expected_body.size(), AK::Duration::from_seconds(3));
    VERIFY(body.has_value());
    EXPECT_EQ(body->size(), expected_body.size());
    EXPECT(body.value() == expected_body);

    // Expire only this test record by mutating its public fixture state and rearming the existing production timer.
    // The wait below observes the map only; metadata/cancel operations would hide whether the timer fired itself.
    server.request_transfer_leases.get(lease_key)->browser_navigation->expires_at = MonotonicTime::now() - AK::Duration::from_milliseconds(1);
    expiry_timer->restart(AK::Duration {});
    EXPECT(spin_until_bounded(event_loop, [&] {
        consumer.read_client_messages();
        consumer.read_response_bodies();
        return !server.request_transfer_leases.contains(lease_key); }, AK::Duration::from_seconds(3)));

    EXPECT(server.request_transfer_leases.contains(unrelated_lease_key));
    EXPECT_EQ(server.request_transfer_leases.get(unrelated_lease_key)->browser_navigation->expires_at, unrelated_deadline);
    EXPECT_EQ(http_server.request_count(), 2u);
    auto transferred = consumer.wait_for_bounded<Messages::RequestClient::RequestTransferred>(event_loop, adopted_request_id, AK::Duration::from_seconds(3));
    EXPECT(transferred);
}

TEST_CASE(stopped_redirect_tombstone_cancel_does_not_remove_reused_consumer_request_id)
{
    Core::EventLoop event_loop;
    TestServer server { "browser-navigation-tombstone-id-reuse"sv };
    DrippingServer http_server { patterned_body(32 * KiB), 4 * KiB, AK::Duration::from_milliseconds(1) };
    auto url = http_server.url();
    auto key = navigation_key_for(url);
    TestConnection issuer { server, ReadsBodies::No, RequestServer::SiteBinding::Unrestricted, RequestServer::ClientRole::BrowserUI };
    TestConnection consumer { server, ReadsBodies::Yes };
    constexpr u64 original_request_id = 41;
    constexpr u64 reused_consumer_request_id = 55;
    auto lease_key = Requests::RequestTransferLeaseKey { issuer.client_id(), original_request_id };

    // Model the record left by stopping a permitted consumer's redirect, then reuse its old local request ID for a
    // separate ordinary request. Cancelling the metadata-only record must not use that stale ID to remove the new one.
    auto consumer_connection = server.connections.get(consumer.client_id());
    VERIFY(consumer_connection.has_value());
    RequestServer::ConnectionFromClient::RequestTransferLease::BrowserNavigationRecord::StoppedRedirectMetadata snapshot {
        .url = url,
        .method = ByteString { "GET" },
        .status_code = 302,
        .response_headers = { HTTP::Header { ByteString { "Location" }, ByteString { "/redirect-target" } } },
        .headers_ready = true,
    };
    RequestServer::ConnectionFromClient::RequestTransferLease::BrowserNavigationRecord broker {
        .issuer_client_id = issuer.client_id(),
        .permitted_consumer_client_id = consumer.client_id(),
        .request_url = url,
        .network_isolation_key = key,
        .same_site_context = same_site_top_level_get(),
        .reload_navigation = false,
        .reloaded_document_same_site_status = {},
        .expires_at = MonotonicTime::now() + AK::Duration::from_seconds(120),
        .expiry_timer = nullptr,
        .stopped_redirect_metadata = move(snapshot),
    };
    server.request_transfer_leases.set(lease_key, RequestServer::ConnectionFromClient::RequestTransferLease {
        .owner = NonnullRefPtr { **consumer_connection },
        .request_id = reused_consumer_request_id,
        .browser_navigation = move(broker),
    });

    consumer.start_request(reused_consumer_request_id, url, key, true);
    auto headers = consumer.wait_for_bounded<Messages::RequestClient::HeadersBecameAvailable>(event_loop, reused_consumer_request_id, AK::Duration::from_seconds(5));
    VERIFY(headers);
    auto finished = consumer.wait_for_bounded<Messages::RequestClient::RequestFinished>(event_loop, reused_consumer_request_id, AK::Duration::from_seconds(5));
    VERIFY(finished);
    auto body = consumer.read_body_bytes_bounded(event_loop, reused_consumer_request_id, 32 * KiB, AK::Duration::from_seconds(5));
    VERIFY(body.has_value());
    EXPECT_EQ(body->size(), 32 * KiB);
    EXPECT_EQ(http_server.request_count(), 1u);

    auto metadata = issuer.browser_navigation_metadata(original_request_id);
    EXPECT(metadata->found());
    EXPECT(metadata->metadata_available());
    EXPECT(metadata->status_code().has_value() && *metadata->status_code() == 302);
    EXPECT(issuer.cancel_browser_navigation(original_request_id));
    EXPECT(!server.request_transfer_leases.contains(lease_key));

    auto exported_reused_request = consumer.export_request(reused_consumer_request_id);
    EXPECT(exported_reused_request.has_value());
    EXPECT_EQ(http_server.request_count(), 1u);
}
