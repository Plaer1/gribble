/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/AnyOf.h>
#include <AK/Array.h>
#include <AK/ByteString.h>
#include <AK/RefCounted.h>
#include <AK/Mutex.h>
#include <AK/Optional.h>
#include <AK/ScopeGuard.h>
#include <AK/String.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/DirIterator.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibHTTP/Cache/Utilities.h>
#include <LibGfx/SystemTheme.h>
#include <LibHTTP/Cookie/ParsedCookie.h>
#include <LibHTTP/HeaderList.h>
#include <LibHTTP/NetworkIsolationKey.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibTest/TestCase.h>
#include <LibThreading/Thread.h>
#include <LibURL/Parser.h>
#include <LibURL/Site.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/BodyLimits.h>
#include <LibWebCommon/HTML/NavigationParamsDescriptor.h>
#include <LibWebCommon/HTML/NavigationPopulationRequest.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowserOwnedNavigation.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/HelperProcess.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#if defined(AK_OS_MACOS)
#    include <sys/xattr.h>
#endif

namespace {

struct RendererHeaderObservation : public RefCounted<RendererHeaderObservation> {
    bool seen { false };
};

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    using Test::HeadlessApplication::HeadlessApplication;

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions& request_server_options, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
        if (auto* selected_case = getenv("LADYBIRD_FILE_DOWNLOADER_TEST_CASE"); selected_case && StringView { selected_case, strlen(selected_case) } == "owned-context"sv)
            request_server_options.http_disk_cache_mode = WebView::HTTPDiskCacheMode::Testing;
    }

};
enum class RangeSupport {
    Yes,
    No,
};

enum class RangeRequestBehavior {
    Serve,
    Ignore,
    Reject429,
    Reject403,
};

enum class Validator {
    Yes,
    No,
    ChangesBetweenResponses,
};

enum class StallBehavior {
    None,
    StallFirstRangeRequest,
    TrickleFirstRangeRequest,
    DropFirstFullResponse,
    DropFirstRangeResponse,
};

class TestHttpServer {
public:
    TestHttpServer(ByteBuffer body, RangeSupport range_support, RangeRequestBehavior range_request_behavior = RangeRequestBehavior::Serve, Validator validator = Validator::Yes, StallBehavior stall_behavior = StallBehavior::None, Optional<ByteString> redirect_location = {}, Optional<ByteString> content_encoding = {}, Optional<ByteBuffer> subsequent_body = {}, Optional<u16> response_status = {}, Optional<ByteString> content_disposition = {})
        : m_body(move(body))
        , m_range_support(range_support)
        , m_range_request_behavior(range_request_behavior)
        , m_validator(validator)
        , m_stall_behavior(stall_behavior)
        , m_stall_pending(stall_behavior != StallBehavior::None)
        , m_redirect_location(move(redirect_location))
        , m_content_encoding(move(content_encoding))
        , m_subsequent_body(move(subsequent_body))
        , m_response_status(move(response_status))
        , m_content_disposition(move(content_disposition))
    {
        m_socket = MUST(Core::System::socket(AF_INET, SOCK_STREAM, 0)).release();

        int reuse_address = 1;
        MUST(Core::System::setsockopt(m_socket, SOL_SOCKET, SO_REUSEADDR, &reuse_address, sizeof(reuse_address)));

        sockaddr_in address {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;

        MUST(Core::System::bind(m_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)));
        MUST(Core::System::listen(m_socket, 16));
        // accept() must not block when a connection that poll() reported is gone by then.
        MUST(Core::System::fcntl(m_socket, F_SETFL, O_NONBLOCK));

        socklen_t address_size = sizeof(address);
        VERIFY(::getsockname(m_socket, reinterpret_cast<sockaddr*>(&address), &address_size) == 0);
        m_port = ntohs(address.sin_port);

        m_thread = Threading::Thread::construct("TestHttpServer"sv, [this] -> intptr_t {
            run();
            return 0;
        });
        m_thread->start();
    }

    ~TestHttpServer()
    {
        m_shutting_down.store(true);
        (void)m_thread->join();
        for (auto& thread : m_stalled_connection_threads)
            (void)thread->join();
        (void)Core::System::close(m_socket);
    }

    u16 port() const { return m_port; }

    void hold_responses(bool hold) { m_hold_responses.store(hold); }

    void answer_next_request_with(ByteString response)
    {
        MutexLocker locker { m_mutex };
        m_next_response = move(response);
    }

    Vector<ByteString> range_requests()
    {
        MutexLocker locker { m_mutex };
        return m_range_requests;
    }

    Vector<Vector<ByteString>> request_headers()
    {
        MutexLocker locker { m_mutex };
        return m_request_headers;
    }

    size_t request_count()
    {
        MutexLocker locker { m_mutex };
        return m_request_count;
    }

    Vector<ByteString> request_cookies()
    {
        MutexLocker locker { m_mutex };
        return m_request_cookies;
    }

    size_t refused_count()
    {
        MutexLocker locker { m_mutex };
        return m_refused_count;
    }

private:
    // A connection made to wake accept() can be lost to a signal, so poll and recheck for shutdown instead.
    void run()
    {
        while (!m_shutting_down.load()) {
            pollfd poll_fd { .fd = m_socket, .events = POLLIN, .revents = 0 };
            auto ready = Core::System::poll({ &poll_fd, 1 }, 100);
            if (ready.is_error() && ready.error().code() != EINTR)
                return;
            if (ready.is_error() || ready.value() == 0)
                continue;

            auto client = ::accept(m_socket, nullptr, nullptr);
            if (client < 0) {
                if (errno == EAGAIN || errno == ECONNABORTED)
                    continue;
                return;
            }
            // Accepted sockets inherit O_NONBLOCK on some platforms.
            MUST(Core::System::fcntl(client, F_SETFL, 0));

            if (handle_connection(client))
                (void)Core::System::close(client);
        }
    }

    // Returns whether the caller still owns the client socket and should close it.
    bool handle_connection(int client)
    {
        StringBuilder request;
        Array<u8, 4096> buffer;

        while (!request.string_view().contains("\r\n\r\n"sv)) {
            auto read = Core::System::read(client, buffer);
            if (read.is_error() || read.value() == 0)
                return true;
            request.append(StringView { buffer.span().trim(read.value()) });
        }

        Optional<ByteString> range_header;
        Vector<ByteString> request_headers;
        ByteString cookie_header;
        for (auto line : request.string_view().split_view("\r\n"sv)) {
            if (line.starts_with("Range:"sv, CaseSensitivity::CaseInsensitive))
                range_header = line.substring_view(6).trim_whitespace();
            if (line.contains(':'))
                request_headers.append(ByteString::copy(line.bytes()));
            if (line.starts_with("Cookie:"sv, CaseSensitivity::CaseInsensitive))
                cookie_header = line.substring_view(7).trim_whitespace();
        }

        size_t request_index;
        {
            MutexLocker locker { m_mutex };
            request_index = m_request_count;
            ++m_request_count;
            if (range_header.has_value())
                m_range_requests.append(*range_header);
            m_request_headers.append(move(request_headers));
            m_request_cookies.append(move(cookie_header));

            if (auto response = exchange(m_next_response, {}); response.has_value()) {
                (void)write_all(client, response->bytes());
                return true;
            }
        }
        auto const& response_body = request_index > 0 && m_subsequent_body.has_value() ? *m_subsequent_body : m_body;

        while (m_hold_responses.load() && !m_shutting_down.load())
            (void)Core::System::sleep_ms(10);

        if (m_redirect_location.has_value()) {
            StringBuilder redirect;
            redirect.append("HTTP/1.1 302 Found\r\nLocation: "sv);
            redirect.append(*m_redirect_location);
            redirect.append("\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"sv);
            (void)write_all(client, redirect.string_view().bytes());
            return true;
        }

        // Record the incoming Range above, then emulate a server returning the complete representation.
        if (m_range_request_behavior == RangeRequestBehavior::Ignore)
            range_header.clear();
        if (range_header.has_value() && m_range_request_behavior != RangeRequestBehavior::Serve) {
            {
                MutexLocker locker { m_mutex };
                ++m_refused_count;
            }

            StringBuilder rejection;
            if (m_range_request_behavior == RangeRequestBehavior::Reject429) {
                rejection.append("HTTP/1.1 429 Too Many Requests\r\n"sv);
                rejection.append("Retry-After: 1\r\n"sv);
            } else {
                rejection.append("HTTP/1.1 403 Forbidden\r\n"sv);
            }
            rejection.append("Content-Length: 0\r\n"sv);
            rejection.append("Connection: close\r\n\r\n"sv);

            (void)write_all(client, rejection.string_view().bytes());
            return true;
        }

        size_t start = 0;
        size_t end = response_body.size() - 1;
        auto is_partial = false;

        if (range_header.has_value() && m_range_support == RangeSupport::Yes) {
            auto value = range_header->view();
            if (value.starts_with("bytes="sv)) {
                auto parts = value.substring_view(6).split_view('-', SplitBehavior::KeepEmpty);
                if (parts.size() >= 1) {
                    if (auto parsed = parts[0].to_number<size_t>(); parsed.has_value())
                        start = *parsed;
                    if (parts.size() >= 2 && !parts[1].is_empty()) {
                        if (auto parsed = parts[1].to_number<size_t>(); parsed.has_value())
                            end = min(*parsed, response_body.size() - 1);
                    }
                    is_partial = start <= end;
                }
            }
        }

        if (!is_partial) {
            start = 0;
            end = response_body.size() - 1;
        }

        auto length = end - start + 1;

        StringBuilder response;
        auto status_code = is_partial ? 206 : m_response_status.value_or(200);
        auto reason_phrase = status_code == 421 ? "Misdirected Request"sv : (status_code == 206 ? "Partial Content"sv : "OK"sv);
        response.appendff("HTTP/1.1 {} {}\r\n", status_code, reason_phrase);
        response.append("Content-Type: application/octet-stream\r\n"sv);
        if (m_content_disposition.has_value())
            response.appendff("Content-Disposition: {}\r\n", *m_content_disposition);
        response.append("Cache-Control: public, max-age=3600\r\n"sv);
        if (m_content_encoding.has_value())
            response.appendff("Content-Encoding: {}\r\n", *m_content_encoding);
        response.appendff("Content-Length: {}\r\n", length);
        response.appendff("Accept-Ranges: {}\r\n", m_range_support == RangeSupport::Yes ? "bytes"sv : "none"sv);
        if (m_validator == Validator::Yes)
            response.append("ETag: \"test-etag\"\r\n"sv);
        else if (m_validator == Validator::ChangesBetweenResponses)
            response.appendff("ETag: \"{}\"\r\n", is_partial ? "changed-etag"sv : "test-etag"sv);
        if (is_partial)
            response.appendff("Content-Range: bytes {}-{}/{}\r\n", start, end, response_body.size());
        response.append("Connection: close\r\n\r\n"sv);

        if (is_partial && m_stall_behavior == StallBehavior::DropFirstRangeResponse && m_stall_pending.exchange(false)) {
            (void)write_all(client, response.string_view().bytes());
            return true;
        }

        // Keep this socket on another thread so the accept loop can serve replacement requests.
        bool should_stall_response = is_partial && (m_stall_behavior == StallBehavior::StallFirstRangeRequest || m_stall_behavior == StallBehavior::TrickleFirstRangeRequest);
        bool should_drop_full_response = !is_partial && m_stall_behavior == StallBehavior::DropFirstFullResponse;
        if ((should_stall_response || should_drop_full_response) && m_stall_pending.exchange(false)) {
            auto thread = Threading::Thread::construct("StalledConnection"sv, [this, client, response = response.to_byte_string(), start, length, response_body = &response_body] -> intptr_t {
                (void)write_all(client, response.bytes());

                if (m_stall_behavior == StallBehavior::DropFirstFullResponse || m_stall_behavior == StallBehavior::StallFirstRangeRequest) {
                    (void)write_all(client, response_body->bytes().slice(start, length / 2));

                    while (m_stall_behavior == StallBehavior::StallFirstRangeRequest && !m_shutting_down.load())
                        (void)Core::System::sleep_ms(50);
                } else {
                    static constexpr size_t trickle_chunk_size = 256 * KiB;

                    for (size_t offset = 0; offset < length && !m_shutting_down.load(); offset += trickle_chunk_size) {
                        if (!write_all(client, response_body->bytes().slice(start + offset, min(trickle_chunk_size, length - offset))))
                            break;
                        (void)Core::System::sleep_ms(50);
                    }
                }

                (void)Core::System::close(client);
                return 0;
            });
            thread->start();
            m_stalled_connection_threads.append(move(thread));
            return false;
        }

        if (!write_all(client, response.string_view().bytes()))
            return true;
        (void)write_all(client, response_body.bytes().slice(start, length));
        return true;
    }

    static bool write_all(int fd, ReadonlyBytes bytes)
        {
            while (!bytes.is_empty()) {
                auto written = Core::System::write(fd, bytes);
                if (written.is_error() || written.value() == 0)
                    return false;
                bytes = bytes.slice(written.value());
            }
            return true;
        }

        ByteBuffer m_body;
        RangeSupport m_range_support;
        RangeRequestBehavior m_range_request_behavior { RangeRequestBehavior::Serve };
        Validator m_validator { Validator::Yes };
        int m_socket { -1 };
        u16 m_port { 0 };
        RefPtr<Threading::Thread> m_thread;
        Vector<NonnullRefPtr<Threading::Thread>> m_stalled_connection_threads;
        StallBehavior m_stall_behavior { StallBehavior::None };
        Atomic<bool> m_shutting_down { false };
        Atomic<bool> m_hold_responses { false };
        Optional<ByteString> m_next_response;
        Atomic<bool> m_stall_pending { false };
        Optional<ByteString> m_redirect_location;
        Optional<ByteString> m_content_encoding;
        Optional<ByteBuffer> m_subsequent_body;
        Optional<u16> m_response_status;
        Optional<ByteString> m_content_disposition;

        Mutex m_mutex;
        Vector<ByteString> m_range_requests;
        Vector<Vector<ByteString>> m_request_headers;
        Vector<ByteString> m_request_cookies;
        size_t m_request_count { 0 };
        size_t m_refused_count { 0 };
    };

    class DownloadWatcher final : public WebView::FileDownloaderObserver {
    public:
        virtual void download_updated(WebView::FileDownloader::Download const& download) override
        {
            if (download.id != m_download_id)
                return;

            m_status = download.status;
            m_error = download.error;
            m_downloaded_size = download.downloaded_size;
            m_total_size = download.total_size;
            m_can_resume = download.can_resume;

            if (on_update)
                on_update(download);
        }

        void watch(u64 download_id) { m_download_id = download_id; }

        bool is_finished() const
        {
            return m_status != WebView::FileDownloader::DownloadStatus::InProgress
                && m_status != WebView::FileDownloader::DownloadStatus::Paused;
        }

        WebView::FileDownloader::DownloadStatus status() const { return m_status; }
        Optional<String> const& error() const { return m_error; }
        u64 downloaded_size() const { return m_downloaded_size; }
        Optional<u64> total_size() const { return m_total_size; }
        bool can_resume() const { return m_can_resume; }

        Function<void(WebView::FileDownloader::Download const&)> on_update;

    private:
        u64 m_download_id { NumericLimits<u64>::max() };
        WebView::FileDownloader::DownloadStatus m_status { WebView::FileDownloader::DownloadStatus::InProgress };
        Optional<String> m_error;
        u64 m_downloaded_size { 0 };
        Optional<u64> m_total_size;
        bool m_can_resume { false };
    };

    ByteBuffer make_body(size_t size)
    {
        auto body = MUST(ByteBuffer::create_uninitialized(size));
        for (size_t i = 0; i < size; ++i)
            body[i] = static_cast<u8>((i * 31 + (i >> 8) * 17) & 0xff);
        return body;
    }

    ByteBuffer make_repeated_body(size_t size, u8 value)
    {
        auto body = MUST(ByteBuffer::create_uninitialized(size));
        for (size_t index = 0; index < size; ++index)
            body[index] = value;
        return body;
    }

    static HTTP::Cookie::SameSiteContext browser_owned_get_context()
    {
        return {
            .status = HTTP::Cookie::SameSiteStatus::CrossSite,
            .is_top_level_navigation = true,
            .is_safe_method = true,
        };
    }

    Web::Loader::BrowserNavigationRequest make_browser_owned_request(URL::URL const& url, HTTP::NetworkIsolationKey const& key)
    {
        return {
            .url = url,
            .headers = { { "User-Agent"sv, ""sv } },
            .cache_mode = HTTP::CacheMode::NoStore,
            .reload_navigation = false,
            .reloaded_document_same_site_status = {},
            .include_credentials = HTTP::Cookie::IncludeCredentials::No,
            .same_site_context = browser_owned_get_context(),
            .network_isolation_key = key,
        };
    }

    ByteBuffer make_gzip_encoded_513_byte_fixture()
    {
        static constexpr u8 encoded[] {
            0x1f,
            0x8b,
            0x08,
            0x00,
            0x00,
            0x00,
            0x00,
            0x00,
            0x02,
            0xff,
            0x73,
            0x74,
            0x1c,
            0x05,
            0x23,
            0x1a,
            0x00,
            0x00,
            0x91,
            0xba,
            0x6f,
            0x69,
            0x01,
            0x02,
            0x00,
            0x00,
        };
        return MUST(ByteBuffer::copy(ReadonlyBytes { encoded, sizeof(encoded) }));
    }

    ByteString run_download(TestHttpServer& server, StringView destination_directory, StringView file_name, Function<void(u64, DownloadWatcher&)> during_download = {}, Optional<WebView::ManagedDownloadRequestContext> request_context = {}, WebView::IsPrivate is_private = WebView::IsPrivate::No)
    {
        auto& downloader = WebView::Application::the().file_downloader();

        DownloadWatcher watcher;
        auto destination = LexicalPath::join(destination_directory, file_name);
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
        VERIFY(url.has_value());

        auto download_id = downloader.download_file(is_private, *url, destination, WebView::FileDownloader::MayReplaceDestination::No, {}, {}, move(request_context));
        watcher.watch(download_id);

        if (during_download)
            during_download(download_id, watcher);

        Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
        if (watcher.status() != WebView::FileDownloader::DownloadStatus::Completed)
            warnln("download did not complete: status {}, error {}", to_underlying(watcher.status()), watcher.error().value_or("(none)"_string));
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Completed);

        return destination.string();
    }

    void expect_file_matches(StringView path, ReadonlyBytes expected);

void retry_download(u64 id)
{
    // The canceled or failed attempt is removed from the event loop.
    Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
    WebView::Application::the().file_downloader().retry_download(id);
    VERIFY(WebView::Application::the().file_downloader().download(id)->status == WebView::FileDownloader::DownloadStatus::InProgress);
}

    void expect_response_metadata_renames_before_body_and_cancels_safely(StringView destination_directory)
    {
        auto& downloader = WebView::Application::the().file_downloader();
        auto response_body = make_body(4 * KiB);
        auto disposition = ByteString { "attachment; filename=\"server-name.bin\"" };
        TestHttpServer server { response_body, RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::None, {}, {}, {}, {}, disposition };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
        VERIFY(url.has_value());

        DownloadWatcher watcher;
        auto original = LexicalPath::join(destination_directory, "response-original.bin"sv);
        auto renamed = LexicalPath::join(destination_directory, "server-name.bin"sv);
        size_t callback_count = 0;
        bool saw_content_disposition = false;
        bool callback_ran_before_body = false;
        Optional<u64> allocated_id;
        auto download_id = downloader.download_file(WebView::IsPrivate::No, *url, original, WebView::FileDownloader::MayReplaceDestination::No, {}, [&](u64 id) {
            allocated_id = id;
            watcher.watch(id);
        }, {}, [&](URL::URL const& response_url, HTTP::HeaderList const& headers) -> ErrorOr<Optional<LexicalPath>> {
            ++callback_count;
            saw_content_disposition = response_url == *url && headers.get("Content-Disposition"sv).has_value();
            if (allocated_id.has_value()) {
                auto current = downloader.download(*allocated_id);
                callback_ran_before_body = current.has_value() && current->downloaded_size == 0;
            }
            return Optional<LexicalPath> { renamed };
        });
        watcher.watch(download_id);
        Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Completed);
        VERIFY(callback_count == 1);
        VERIFY(saw_content_disposition);
        VERIFY(callback_ran_before_body);
        VERIFY(server.request_count() == 1);
        VERIFY(!FileSystem::exists(original.string().view()));
        expect_file_matches(renamed.string().view(), response_body.bytes());

        TestHttpServer cancel_server { response_body, RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::None, {}, {}, {}, {}, disposition };
        auto cancel_url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", cancel_server.port()));
        VERIFY(cancel_url.has_value());
        DownloadWatcher canceled_watcher;
        auto canceled_original = LexicalPath::join(destination_directory, "response-canceled-original.bin"sv);
        auto canceled_renamed = LexicalPath::join(destination_directory, "response-canceled-name.bin"sv);
        Optional<u64> canceled_id;
        size_t cancel_callback_count = 0;
        bool cancel_callback_had_id = false;
        auto canceled_download_id = downloader.download_file(WebView::IsPrivate::No, *cancel_url, canceled_original, WebView::FileDownloader::MayReplaceDestination::No, {}, [&](u64 id) {
            canceled_id = id;
            canceled_watcher.watch(id);
        }, {}, [&](URL::URL const&, HTTP::HeaderList const&) -> ErrorOr<Optional<LexicalPath>> {
            ++cancel_callback_count;
            cancel_callback_had_id = canceled_id.has_value();
            if (canceled_id.has_value())
                downloader.cancel_download(*canceled_id);
            return Optional<LexicalPath> { canceled_renamed };
        });
        canceled_watcher.watch(canceled_download_id);
        Core::EventLoop::current().spin_until([&] { return canceled_watcher.is_finished(); });
        VERIFY(canceled_watcher.status() == WebView::FileDownloader::DownloadStatus::Canceled);
        VERIFY(!downloader.download(canceled_download_id)->can_retry);
        VERIFY(cancel_callback_count == 1);
        VERIFY(cancel_callback_had_id);
        VERIFY(cancel_server.request_count() == 1);
        VERIFY(!FileSystem::exists(canceled_original.string().view()));
        VERIFY(!FileSystem::exists(canceled_renamed.string().view()));
    }

    void expect_download_allocation_callback_precedes_synchronous_failure(StringView destination_directory)
    {
        auto& downloader = WebView::Application::the().file_downloader();
        DownloadWatcher watcher;
        Optional<u64> allocated_id;
        bool failure_observed_after_registration = false;
        watcher.on_update = [&](WebView::FileDownloader::Download const& download) {
            if (download.status == WebView::FileDownloader::DownloadStatus::Failed)
                failure_observed_after_registration = allocated_id.has_value() && *allocated_id == download.id;
        };

        auto url = URL::Parser::basic_parse("http://127.0.0.1/fail-before-request"sv);
        VERIFY(url.has_value());
        auto destination = LexicalPath::join(destination_directory, "missing-directory/failure.bin"sv);
        auto download_id = downloader.download_file(WebView::IsPrivate::No, *url, destination, WebView::FileDownloader::MayReplaceDestination::No, {}, [&](u64 id) {
            allocated_id = id;
            watcher.watch(id);
        });

        VERIFY(allocated_id.has_value());
        VERIFY(*allocated_id == download_id);
        VERIFY(watcher.is_finished());
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Failed);
        VERIFY(failure_observed_after_registration);
    }

    void expect_file_matches(StringView path, ReadonlyBytes expected)
    {
        auto file = MUST(Core::File::open(path, Core::File::OpenMode::Read));
        auto contents = MUST(file->read_until_eof());

        VERIFY(contents.size() == expected.size());
        VERIFY(contents.bytes() == expected);
    }

    bool request_has_header(Vector<ByteString> const& headers, StringView name, StringView value)
    {
        return any_of(headers, [&](auto const& line) {
            auto colon = line.view().find(':');
            if (!colon.has_value() || !line.view().substring_view(0, *colon).equals_ignoring_ascii_case(name))
                return false;
            return line.view().substring_view(*colon + 1).trim_whitespace() == value;
        });
    }

    void expect_download_context_preserves_empty_ua_and_ordered_headers(StringView destination_directory)
    {
        auto response_body = make_body(4 * KiB);
        TestHttpServer server { response_body, RangeSupport::No };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/context", server.port()));
        VERIFY(url.has_value());

        WebView::ManagedDownloadRequestContext context {
            .headers = {
                { "User-Agent"sv, ""sv },
                { "Accept"sv, "application/x-ladybird-download-test"sv },
                { "Sec-Fetch-Site"sv, "same-origin"sv },
            },
            .include_credentials = HTTP::Cookie::IncludeCredentials::No,
        };

        DownloadWatcher watcher;
        auto destination = LexicalPath::join(destination_directory, "request-context.bin"sv);
        auto download_id = WebView::Application::the().file_downloader().download_file(
            WebView::IsPrivate::No, *url, destination, WebView::FileDownloader::MayReplaceDestination::No, {}, {}, move(context));
        watcher.watch(download_id);
        Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Completed);

        expect_file_matches(destination.string(), response_body.bytes());
        auto observed = server.request_headers();
        VERIFY(observed.size() == 1);
        VERIFY(request_has_header(observed[0], "User-Agent"sv, ""sv));
        VERIFY(request_has_header(observed[0], "Accept"sv, "application/x-ladybird-download-test"sv));
        VERIFY(request_has_header(observed[0], "Sec-Fetch-Site"sv, "same-origin"sv));
    }

    static WebView::ManagedDownloadRequestContext test_download_context();

    void expect_download_referrer_uses_strict_origin_when_cross_origin(StringView destination_directory)
    {
        {
            auto response_body = make_body(4 * KiB);
            TestHttpServer server { response_body, RangeSupport::No };
            auto referrer = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/source/page?token=private#fragment", server.port()));
            VERIFY(referrer.has_value());
            auto context = test_download_context();
            context.referrer = *referrer;
            auto path = run_download(server, destination_directory, "same-origin-referrer.bin"sv, {}, move(context));
            expect_file_matches(path, response_body.bytes());
            auto requests = server.request_headers();
            VERIFY(requests.size() == 1u);
            auto expected_referrer = ByteString::formatted("http://127.0.0.1:{}/source/page?token=private", server.port());
            VERIFY(request_has_header(requests[0], "Referer"sv, expected_referrer.view()));
        }

        {
            auto response_body = make_body(4 * KiB);
            TestHttpServer server { response_body, RangeSupport::No };
            auto referrer = URL::Parser::basic_parse("https://source.example.test/private/path?token=private#fragment"sv);
            VERIFY(referrer.has_value());
            auto context = test_download_context();
            context.referrer = *referrer;
            auto path = run_download(server, destination_directory, "cross-origin-referrer.bin"sv, {}, move(context));
            expect_file_matches(path, response_body.bytes());
            auto requests = server.request_headers();
            VERIFY(requests.size() == 1u);
            VERIFY(request_has_header(requests[0], "Referer"sv, "https://source.example.test/"sv));
        }
    }

    static WebView::ManagedDownloadRequestContext test_download_context()
    {
        return {
            .headers = {
                { "User-Agent"sv, ""sv },
                { "Accept"sv, "application/x-ladybird-download-test"sv },
                { "Sec-Fetch-Site"sv, "same-origin"sv },
            },
            .include_credentials = HTTP::Cookie::IncludeCredentials::No,
        };
    }

    void expect_download_context_survives_redirect_and_range_resume(StringView destination_directory)
    {
        {
            auto response_body = make_body(4 * KiB);
            TestHttpServer target { response_body, RangeSupport::No };
            auto target_url = ByteString::formatted("http://127.0.0.1:{}/redirect-target", target.port());
            TestHttpServer redirect { make_body(1), RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::None, target_url };
            auto path = run_download(redirect, destination_directory, "context-redirect.bin"sv, {}, test_download_context());
            expect_file_matches(path, response_body.bytes());
            VERIFY(redirect.request_count() == 1);
            VERIFY(target.request_count() == 1);
            auto target_headers = target.request_headers();
            VERIFY(target_headers.size() == 1);
            VERIFY(request_has_header(target_headers[0], "User-Agent"sv, ""sv));
            VERIFY(request_has_header(target_headers[0], "Accept"sv, "application/x-ladybird-download-test"sv));
        }

        {
            auto response_body = make_body(12 * MiB);
            TestHttpServer server { response_body, RangeSupport::Yes };
            auto& downloader = WebView::Application::the().file_downloader();
            auto paused = false;
            auto original_limit = WebView::Application::settings().config_variable_as_integer<u32>(WebView::ConfigVariableID::MaximumConnectionsPerDownload);
            WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 2);
            auto restore_limit = ScopeGuard([&] {
                WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, original_limit);
            });
            auto path = run_download(server, destination_directory, "context-range-resume.bin"sv, [&](u64 download_id, DownloadWatcher& watcher) { watcher.on_update = [&, download_id](auto const& download) {
                                                                                                                                                       if (paused || !download.can_resume || download.downloaded_size < 1 * MiB)
                                                                                                                                                           return;
                                                                                                                                                       paused = true;
                                                                                                                                                       downloader.pause_download(download_id);
                                                                                                                                                       Core::deferred_invoke([&downloader, download_id] { downloader.resume_download(download_id); });
                                                                                                                                                   }; }, test_download_context());
            VERIFY(paused);
            expect_file_matches(path, response_body.bytes());
            auto requests = server.request_headers();
            VERIFY(requests.size() >= 2);
            VERIFY(server.range_requests().size() >= 1);
            for (auto const& headers : requests) {
                VERIFY(request_has_header(headers, "User-Agent"sv, ""sv));
                VERIFY(request_has_header(headers, "Accept"sv, "application/x-ladybird-download-test"sv));
                VERIFY(request_has_header(headers, "Sec-Fetch-Site"sv, "same-origin"sv));
            }
        }
    }

    void expect_browser_owned_download_attaches_without_refetch(StringView destination_directory)
    {
        // Exercise a short remainder after retaining the native sniff prefix.
        auto response_body = make_body(513);
        TestHttpServer server { response_body, RangeSupport::No };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/owned", server.port()));
        VERIFY(url.has_value());

        auto site = URL::Site::serialize_for_partitioning(url->origin());
        VERIFY(site.has_value());
        HTTP::NetworkIsolationKey key {
            .top_level_site = *site,
            .frame_site = *site,
            .is_cross_site_main_frame_navigation = true,
        };
        auto instance = MUST(WebView::RequestServerManager::the().browser_instance(WebView::Application::default_session()));
        auto permitted_consumer = MUST(WebView::RequestServerManager::the().connect_new_client(
            *instance, WebView::Application::default_session(), RequestServer::SiteBinding::Unrestricted));
        auto& issuer = instance->ui_client();
        auto context_headers = HTTP::HeaderList::create();
        context_headers->set({ "User-Agent"sv, ""sv });
        context_headers->set({ "Accept"sv, "application/x-ladybird-owned-test"sv });
        Optional<HTTP::HeaderList const&> optional_context_headers { *context_headers };
        auto request = MUST(issuer.start_browser_navigation(*url, optional_context_headers, HTTP::CacheMode::NoStore, key,
            HTTP::Cookie::IncludeCredentials::No, browser_owned_get_context(), permitted_consumer.client_id, Core::System::getpid(), 0));

        constexpr size_t retained_prefix_size = 257;
        ByteBuffer retained_prefix;
        bool headers_seen = false;
        bool original_finished_before_transfer = false;
        request->set_unbuffered_request_callbacks(
            [&](NonnullRefPtr<HTTP::HeaderList>, Optional<u32> status, Optional<String> const&, Requests::CacheState) {
                headers_seen = status.has_value() && *status == 200;
                request->resume_body_delivery_up_to(retained_prefix_size);
            },
            [&](Requests::ResponseData data) { MUST(retained_prefix.try_append(data.bytes())); },
            [&](Core::ImmutableBytes data) { MUST(retained_prefix.try_append(data.bytes())); },
            [&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) { original_finished_before_transfer = true; });
        Core::EventLoop::current().spin_until([&] { return retained_prefix.size() == retained_prefix_size || original_finished_before_transfer; });
        VERIFY(headers_seen);
        VERIFY(retained_prefix.size() == retained_prefix_size);
        VERIFY(!original_finished_before_transfer);

        Optional<Requests::RequestClient::BrowserNavigationMetadata> metadata;
        auto timed_out = false;
        auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
        timeout->start();
        Core::EventLoop::current().spin_until([&] {
            if (timed_out)
                return true;
            auto result = issuer.browser_navigation_metadata(request->id());
            if (result.is_error())
                return true;
            if (!result.value().has_value() || !result.value()->headers_ready)
                return false;
            metadata = result.release_value();
            return true;
        });
        VERIFY(!timed_out);
        VERIFY(metadata.has_value());
        VERIFY(metadata->status_code.has_value() && *metadata->status_code == 200);

        size_t finish_count = 0;
        Optional<u64> callback_size;
        auto destination = LexicalPath::join(destination_directory, "owned-response.bin"sv);
        auto download_id = MUST(WebView::Application::the().file_downloader().adopt_browser_owned_download(
            *instance, request->id(), destination, {
                                                       .headers = {
                                                           { "User-Agent"sv, ""sv },
                                                           { "Accept"sv, "application/x-ladybird-owned-test"sv },
                                                       },
                                                       .include_credentials = HTTP::Cookie::IncludeCredentials::No,
                                                   },
            browser_owned_get_context(), retained_prefix.bytes(), [&](u64 size, Requests::RequestTimingInfo const*, Optional<StringView> error) {
                ++finish_count;
                callback_size = size;
                VERIFY(!error.has_value());
            }));
        request->release_transfer_lease();

        DownloadWatcher watcher;
        watcher.watch(download_id);
        Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Completed);
        VERIFY(watcher.downloaded_size() == response_body.size());
        VERIFY(watcher.total_size().has_value() && *watcher.total_size() == response_body.size());
        VERIFY(finish_count == 1);
        VERIFY(callback_size.has_value() && *callback_size == response_body.size());
        expect_file_matches(destination.string(), response_body.bytes());
        VERIFY(server.request_count() == 1);
        auto observed = server.request_headers();
        VERIFY(observed.size() == 1);
        VERIFY(request_has_header(observed[0], "User-Agent"sv, ""sv));
        VERIFY(request_has_header(observed[0], "Accept"sv, "application/x-ladybird-owned-test"sv));
        auto remaining = issuer.browser_navigation_metadata(request->id());
        VERIFY(!remaining.is_error() && !remaining.value().has_value());
    }

    void expect_browser_owned_gzip_download_uses_decoded_sizes(StringView destination_directory)
    {
        auto encoded_body = make_gzip_encoded_513_byte_fixture();
        auto decoded_body = MUST(ByteBuffer::create_uninitialized(513));
        for (size_t index = 0; index < decoded_body.size(); ++index)
            decoded_body[index] = 'A';

        TestHttpServer server { encoded_body, RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes,
            StallBehavior::None, {}, ByteString { "gzip" } };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/gzip-owned", server.port()));
        VERIFY(url.has_value());
        auto site = URL::Site::serialize_for_partitioning(url->origin());
        VERIFY(site.has_value());
        HTTP::NetworkIsolationKey key {
            .top_level_site = *site,
            .frame_site = *site,
            .is_cross_site_main_frame_navigation = true,
        };
        auto instance = MUST(WebView::RequestServerManager::the().browser_instance(WebView::Application::default_session()));
        auto permitted_consumer = MUST(WebView::RequestServerManager::the().connect_new_client(
            *instance, WebView::Application::default_session(), RequestServer::SiteBinding::Unrestricted));
        auto& issuer = instance->ui_client();
        auto request_headers = HTTP::HeaderList::create();
        request_headers->set({ "User-Agent"sv, ""sv });
        request_headers->set({ "Accept"sv, "application/x-ladybird-gzip-test"sv });
        Optional<HTTP::HeaderList const&> optional_request_headers { *request_headers };
        auto request = MUST(issuer.start_browser_navigation(*url, optional_request_headers, HTTP::CacheMode::NoStore, key,
            HTTP::Cookie::IncludeCredentials::No, browser_owned_get_context(), permitted_consumer.client_id, Core::System::getpid(), 0));

        constexpr size_t retained_prefix_size = 257;
        ByteBuffer retained_prefix;
        bool headers_seen = false;
        request->set_unbuffered_request_callbacks(
            [&](NonnullRefPtr<HTTP::HeaderList> headers, Optional<u32> status, Optional<String> const&, Requests::CacheState) {
                VERIFY(status.has_value() && *status == 200);
                auto content_encoding = headers->get("Content-Encoding"sv);
                VERIFY(content_encoding.has_value() && content_encoding->equals_ignoring_ascii_case("gzip"sv));
                auto content_length = headers->extract_length();
                VERIFY(content_length.has<u64>() && content_length.get<u64>() < retained_prefix_size);
                headers_seen = true;
                request->resume_body_delivery_up_to(retained_prefix_size);
            },
            [&](Requests::ResponseData data) { MUST(retained_prefix.try_append(data.bytes())); },
            [&](Core::ImmutableBytes data) { MUST(retained_prefix.try_append(data.bytes())); },
            [](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) { VERIFY_NOT_REACHED(); });

        bool timed_out = false;
        auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
        timeout->start();
        Core::EventLoop::current().spin_until([&] { return timed_out || retained_prefix.size() == retained_prefix_size; });
        VERIFY(!timed_out);
        VERIFY(headers_seen);
        VERIFY(retained_prefix.bytes() == decoded_body.bytes().slice(0, retained_prefix_size));

        auto metadata = MUST(issuer.browser_navigation_metadata(request->id()));
        VERIFY(metadata.has_value() && metadata->headers_ready);
        VERIFY(metadata->response_headers.size() > 0);
        auto metadata_headers = HTTP::HeaderList::create(metadata->response_headers);
        auto encoded_content_length = metadata_headers->extract_length();
        VERIFY(encoded_content_length.has<u64>() && encoded_content_length.get<u64>() < retained_prefix_size);

        size_t finish_count = 0;
        Optional<u64> callback_size;
        auto destination = LexicalPath::join(destination_directory, "owned-gzip-decoded.bin"sv);
        auto download_id = MUST(WebView::Application::the().file_downloader().adopt_browser_owned_download(
            *instance, request->id(), destination, {
                                                       .headers = {
                                                           { "User-Agent"sv, ""sv },
                                                           { "Accept"sv, "application/x-ladybird-gzip-test"sv },
                                                       },
                                                       .include_credentials = HTTP::Cookie::IncludeCredentials::No,
                                                   },
            browser_owned_get_context(), retained_prefix.bytes(), [&](u64 size, Requests::RequestTimingInfo const*, Optional<StringView> error) {
                ++finish_count;
                callback_size = size;
                VERIFY(!error.has_value());
            }));
        request->release_transfer_lease();

        DownloadWatcher watcher;
        watcher.watch(download_id);
        Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Completed);
        VERIFY(watcher.downloaded_size() == decoded_body.size());
        VERIFY(watcher.total_size().has_value() && *watcher.total_size() == decoded_body.size());
        VERIFY(finish_count == 1);
        VERIFY(callback_size.has_value() && *callback_size == decoded_body.size());
        expect_file_matches(destination.string(), decoded_body.bytes());
        VERIFY(server.request_count() == 1);
    }

    void expect_browser_owned_navigation_transfers_exact_native_object(StringView destination_directory)
    {
        constexpr size_t body_size = 8 * KiB;
        constexpr size_t sniff_size = Web::Fetch::Infrastructure::MAX_SNIFF_BYTES;
        auto first_body = make_repeated_body(body_size, 'A');
        auto second_body = make_repeated_body(body_size, 'B');
        TestHttpServer server { first_body, RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes,
            StallBehavior::None, {}, {}, second_body };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/owned-object", server.port()));
        VERIFY(url.has_value());
        auto site = URL::Site::serialize_for_partitioning(url->origin());
        VERIFY(site.has_value());
        HTTP::NetworkIsolationKey key {
            .top_level_site = *site,
            .frame_site = *site,
            .is_cross_site_main_frame_navigation = true,
        };

        auto instance = MUST(WebView::RequestServerManager::the().browser_instance(WebView::Application::default_session()));
        auto ordinary_connection = MUST(WebView::RequestServerManager::the().connect_new_client(
            *instance, WebView::Application::default_session(), RequestServer::SiteBinding::Bound));
        auto ordinary = MUST(ordinary_connection.end.connect<Requests::RequestClient>(ordinary_connection.client_id));
        auto site_binding = instance->control_client().send_sync_but_allow_failure<Messages::RequestServerControl::BindClientToSite>(
            ordinary_connection.client_id, RequestServer::SiteGrant { .top_level_site = *site, .frame_site = *site, .may_be_without_cross_site_ancestor = true, .may_be_same_site = true });
        VERIFY(site_binding);
        auto& issuer = instance->ui_client();
        auto owner = MUST(WebView::BrowserOwnedNavigation::create(
            WebView::Application::default_session(), make_browser_owned_request(*url, key)));
        auto network_result = owner->request_network(*instance, ordinary_connection.client_id, Core::System::getpid(), 1,
            owner->request_fingerprint());
        VERIFY(network_result.disposition == WebView::BrowserOwnedNavigation::NetworkDisposition::Issued);
        VERIFY(network_result.request_server_client_id == issuer.request_server_client_id());

        auto original_request_id = owner->original_request_id();
        VERIFY(original_request_id.has_value() && *original_request_id == network_result.request_server_request_id);
        auto first_response_ready = [&] {
            if (server.request_count() != 1)
                return false;
            auto metadata = issuer.browser_navigation_metadata(*original_request_id);
            return !metadata.is_error() && metadata.value().has_value() && metadata.value()->headers_ready
                && metadata.value()->status_code.has_value() && *metadata.value()->status_code == 200;
        };
        bool timed_out = false;
        auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
        timeout->start();
        Core::EventLoop::current().spin_until([&] { return timed_out || first_response_ready(); });
        VERIFY(!timed_out);

        // Model the renderer receiving the UI-issued lease before the UI captures its sniffing prefix. Keep this
        // request paused so the UI recapture and final consumer transfer exercise the same exact response body.
        auto renderer_adopt_response = [&](u64 request_id) {
            auto renderer_request = ordinary->adopt_request(issuer.request_server_client_id(), request_id,
                Requests::RequestClient::TransferLease::Yes, ordinary_connection.client_id);
            VERIFY(renderer_request);
            VERIFY(renderer_request->request_server_client_id() == ordinary_connection.client_id);
            renderer_request->set_body_delivery_paused(true);
            auto header_observation = make_ref_counted<RendererHeaderObservation>();
            renderer_request->set_unbuffered_request_callbacks(
                [header_observation](NonnullRefPtr<HTTP::HeaderList>, Optional<u32> status, Optional<String> const&, Requests::CacheState) {
                    VERIFY(status.has_value() && *status == 200);
                    header_observation->seen = true;
                },
                [](Requests::ResponseData) { },
                [](Core::ImmutableBytes) { },
                [](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) { });
            timed_out = false;
            timeout->restart();
            Core::EventLoop::current().spin_until([&] { return timed_out || header_observation->seen; });
            VERIFY(!timed_out);
            VERIFY(header_observation->seen);
            return renderer_request;
        };
        auto renderer_adoption = renderer_adopt_response(*original_request_id);

        MUST(owner->normalize_issued_response());
        auto normalized = MUST(issuer.browser_navigation_metadata(*original_request_id));
        VERIFY(normalized.has_value() && normalized->url == *url && normalized->method == "GET"sv && normalized->status_code == 200u);

        bool capture_finished = false;
        bool capture_succeeded = false;
        owner->acquire_response_body([&](bool succeeded) {
            capture_finished = true;
            capture_succeeded = succeeded;
        });
        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] { return timed_out || capture_finished; });
        VERIFY(!timed_out);
        VERIFY(capture_succeeded);
        VERIFY(renderer_adoption);
        VERIFY(owner->native_prefix().size() == sniff_size);
        for (size_t index = 0; index < owner->native_prefix().size(); ++index)
            VERIFY(owner->native_prefix()[index] == 'A');

        // A separate request uses the same URL and authorized consumer but has a
        // distinct server body. It stays paused across the owner transfer/cancel.
        auto unrelated = ordinary->start_request("GET"_string.to_byte_string(), *url, HTTP::Cookie::SameSiteContext::same_site(), {}, {}, HTTP::CacheMode::NoStore,
            HTTP::Cookie::IncludeCredentials::No, Requests::RequestClient::TransferLease::No, {},
            Requests::RequestClient::CacheMissNotification::No, 2, key);
        VERIFY(unrelated);
        unrelated->set_body_delivery_paused(true);
        ByteBuffer unrelated_body;
        bool unrelated_headers_seen = false;
        bool unrelated_finished = false;
        unrelated->set_unbuffered_request_callbacks(
            [&](NonnullRefPtr<HTTP::HeaderList>, Optional<u32> status, Optional<String> const&, Requests::CacheState) {
                VERIFY(status.has_value() && *status == 200);
                unrelated_headers_seen = true;
            },
            [&](Requests::ResponseData data) { MUST(unrelated_body.try_append(data.bytes())); },
            [&](Core::ImmutableBytes data) { MUST(unrelated_body.try_append(data.bytes())); },
            [&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> error) {
                VERIFY(!error.has_value());
                unrelated_finished = true;
            });
        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] { return timed_out || (server.request_count() == 2 && unrelated_headers_seen); });
        VERIFY(!timed_out);
        VERIFY(unrelated_body.is_empty());

        auto sealed = MUST(owner->seal_for_final_consumer(*instance, ordinary_connection.client_id));
        VERIFY(sealed);
        auto final_request = ordinary->adopt_request(issuer.request_server_client_id(), *original_request_id, Requests::RequestClient::TransferLease::Yes, ordinary_connection.client_id);
        VERIFY(final_request);
        ByteBuffer final_tail;
        bool final_finished = false;
        Optional<Requests::NetworkError> final_error;
        final_request->set_unbuffered_request_callbacks(
            [](NonnullRefPtr<HTTP::HeaderList>, Optional<u32> status, Optional<String> const&, Requests::CacheState) {
                VERIFY(status.has_value() && *status == 200);
            },
            [&](Requests::ResponseData data) { MUST(final_tail.try_append(data.bytes())); },
            [&](Core::ImmutableBytes data) { MUST(final_tail.try_append(data.bytes())); },
            [&](u64 delivered_size, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> error) {
                final_error = error;
                VERIFY(delivered_size == body_size);
                final_finished = true;
            });

        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] { return timed_out || final_finished; });
        if (timed_out)
            warnln("Final consumer received {} of {} body bytes and server finish was {}", final_tail.size(), body_size - sniff_size, final_request->is_finished());
        VERIFY(!timed_out);
        VERIFY(!final_error.has_value());
        VERIFY(final_tail.size() == body_size - sniff_size);
        ByteBuffer reconstructed = MUST(ByteBuffer::copy(owner->native_prefix()));
        MUST(reconstructed.try_append(final_tail.bytes()));
        VERIFY(reconstructed.bytes() == first_body.bytes());
        VERIFY(server.request_count() == 2);

        final_request->release_transfer_lease();
        bool original_retired = false;
        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] {
            if (timed_out)
                return true;
            auto released = issuer.browser_navigation_metadata(*original_request_id);
            original_retired = !released.is_error() && !released.value().has_value();
            return original_retired;
        });
        VERIFY(!timed_out);
        VERIFY(original_retired);
        owner->cancel();
        VERIFY(unrelated_body.is_empty());

        unrelated->resume_body_delivery();
        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] { return timed_out || unrelated_finished; });
        VERIFY(!timed_out);
        VERIFY(unrelated_body.bytes() == second_body.bytes());
        VERIFY(server.request_count() == 2);

        // A body shorter than the sniff limit is only complete once EOF is observed;
        // after that, the retained prefix must be the entire body exactly once.
        auto short_body = make_body(513);
        TestHttpServer short_server { short_body, RangeSupport::No };
        auto short_url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/owned-short", short_server.port()));
        VERIFY(short_url.has_value());
        auto short_site = URL::Site::serialize_for_partitioning(short_url->origin());
        VERIFY(short_site.has_value());
        HTTP::NetworkIsolationKey short_key {
            .top_level_site = *short_site,
            .frame_site = *short_site,
            .is_cross_site_main_frame_navigation = true,
        };
        auto short_owner = MUST(WebView::BrowserOwnedNavigation::create(WebView::Application::default_session(), make_browser_owned_request(*short_url, short_key)));
        auto short_issued = short_owner->request_network(*instance, ordinary_connection.client_id, Core::System::getpid(), 1,
            short_owner->request_fingerprint());
        VERIFY(short_issued.disposition == WebView::BrowserOwnedNavigation::NetworkDisposition::Issued);
        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] {
            if (timed_out)
                return true;
            auto metadata = issuer.browser_navigation_metadata(short_issued.request_server_request_id);
            return !metadata.is_error() && metadata.value().has_value() && metadata.value()->headers_ready
                && metadata.value()->status_code.has_value() && *metadata.value()->status_code == 200;
        });
        VERIFY(!timed_out);
        auto short_renderer_adoption = renderer_adopt_response(short_issued.request_server_request_id);
        MUST(short_owner->normalize_issued_response());
        size_t short_capture_completions = 0;
        bool short_capture_succeeded = false;
        short_owner->acquire_response_body([&](bool succeeded) {
            ++short_capture_completions;
            short_capture_succeeded = succeeded;
        });
        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] { return timed_out || short_capture_completions != 0; });
        VERIFY(!timed_out);
        VERIFY(short_capture_completions == 1);
        VERIFY(short_capture_succeeded);
        VERIFY(short_renderer_adoption);
        VERIFY(short_owner->native_prefix() == short_body.bytes());
        auto short_destination = LexicalPath::join(destination_directory, "browser-owned-short.bin"sv);
        auto short_download_id = MUST(short_owner->adopt_as_download(short_destination));
        DownloadWatcher short_watcher;
        short_watcher.watch(short_download_id);
        timed_out = false;
        timeout->restart();
        Core::EventLoop::current().spin_until([&] { return timed_out || short_watcher.is_finished(); });
        VERIFY(!timed_out);
        VERIFY(short_watcher.status() == WebView::FileDownloader::DownloadStatus::Completed);
        VERIFY(short_watcher.downloaded_size() == short_body.size());
        expect_file_matches(short_destination.string(), short_body.bytes());
        VERIFY(short_server.request_count() == 1);
    }

    void expect_browser_owned_replay_and_hop_classification()
    {
        auto& session = WebView::Application::default_session();
        auto instance = MUST(WebView::RequestServerManager::the().browser_instance(session));
        auto permitted = MUST(WebView::RequestServerManager::the().connect_new_client(
            *instance, session, RequestServer::SiteBinding::Bound));
        auto& issuer = instance->ui_client();

        auto exercise = [&](TestHttpServer& server, StringView path, u16 expected_status, WebView::BrowserOwnedNavigation::NetworkDisposition expected_disposition) {
            auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}{}", server.port(), path));
            VERIFY(url.has_value());
            auto site = URL::Site::serialize_for_partitioning(url->origin());
            VERIFY(site.has_value());
            auto site_binding = instance->control_client().send_sync_but_allow_failure<Messages::RequestServerControl::BindClientToSite>(
                permitted.client_id, RequestServer::SiteGrant { .top_level_site = *site, .frame_site = *site, .may_be_without_cross_site_ancestor = true, .may_be_same_site = true });
            VERIFY(site_binding);
            HTTP::NetworkIsolationKey key {
                .top_level_site = *site,
                .frame_site = *site,
                .is_cross_site_main_frame_navigation = true,
            };
            auto owner = MUST(WebView::BrowserOwnedNavigation::create(session, make_browser_owned_request(*url, key)));
            auto issued = owner->request_network(*instance, permitted.client_id, Core::System::getpid(), 1, owner->request_fingerprint());
            VERIFY(issued.disposition == WebView::BrowserOwnedNavigation::NetworkDisposition::Issued);
            VERIFY(issued.request_server_client_id == issuer.request_server_client_id());
            VERIFY(issued.request_server_request_id == owner->original_request_id().value());

            bool timed_out = false;
            auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
            timeout->start();
            bool response_ready = false;
            Core::EventLoop::current().spin_until([&] {
                if (timed_out)
                    return true;
                auto metadata = issuer.browser_navigation_metadata(issued.request_server_request_id);
                if (metadata.is_error() || !metadata.value().has_value())
                    return false;
                auto const& response = *metadata.value();
                response_ready = response.headers_ready && response.status_code.has_value() && *response.status_code == expected_status;
                return response_ready;
            });
            VERIFY(!timed_out);
            VERIFY(response_ready);

            // An issued GET is never replayed. A real 200 turns continuation into a failure;
            // an actual redirect declines continuation even when its digest differs. A real
            // 421 is declined during normalization before renderer-supplied fields are used.
            if (expected_status == 421) {
                MUST(owner->normalize_issued_response());
                VERIFY(owner->is_declined());
            } else {
                auto continuation = owner->request_network(*instance, permitted.client_id, Core::System::getpid(), 1,
                    "different-continuation-fingerprint"sv);
                VERIFY(continuation.disposition == expected_disposition);
            }
            bool retired = false;
            timed_out = false;
            timeout->restart();
            Core::EventLoop::current().spin_until([&] {
                if (timed_out)
                    return true;
                auto metadata = issuer.browser_navigation_metadata(issued.request_server_request_id);
                retired = !metadata.is_error() && !metadata.value().has_value();
                return retired;
            });
            VERIFY(!timed_out);
            VERIFY(retired);
            VERIFY(server.request_count() == 1);
            owner->cancel();
        };

        auto successful_body = make_body(1);
        {
            TestHttpServer server { successful_body, RangeSupport::No };
            exercise(server, "/replay"sv, 200, WebView::BrowserOwnedNavigation::NetworkDisposition::Failed);
        }

        auto target_body = make_body(1);
        {
            TestHttpServer target { target_body, RangeSupport::No };
            auto target_url = ByteString::formatted("http://127.0.0.1:{}/redirect-target", target.port());
            TestHttpServer redirect { make_body(1), RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes,
                StallBehavior::None, target_url };
            exercise(redirect, "/redirect"sv, 302, WebView::BrowserOwnedNavigation::NetworkDisposition::Declined);
            VERIFY(target.request_count() == 0);
        }
        {
            TestHttpServer misdirected { make_body(1), RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes,
                StallBehavior::None, {}, {}, {}, 421 };
            exercise(misdirected, "/misdirected"sv, 421, WebView::BrowserOwnedNavigation::NetworkDisposition::Declined);
        }

        TestHttpServer canceled_server { make_body(1), RangeSupport::No };
        auto canceled_url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/cancel", canceled_server.port()));
        VERIFY(canceled_url.has_value());
        auto canceled_site = URL::Site::serialize_for_partitioning(canceled_url->origin());
        VERIFY(canceled_site.has_value());
        auto canceled_site_binding = instance->control_client().send_sync_but_allow_failure<Messages::RequestServerControl::BindClientToSite>(
            permitted.client_id, RequestServer::SiteGrant { .top_level_site = *canceled_site, .frame_site = *canceled_site, .may_be_without_cross_site_ancestor = true, .may_be_same_site = true });
        VERIFY(canceled_site_binding);
        HTTP::NetworkIsolationKey canceled_key {
            .top_level_site = *canceled_site,
            .frame_site = *canceled_site,
            .is_cross_site_main_frame_navigation = true,
        };
        auto canceled_owner = MUST(WebView::BrowserOwnedNavigation::create(session, make_browser_owned_request(*canceled_url, canceled_key)));
        auto canceled_issued = canceled_owner->request_network(*instance, permitted.client_id, Core::System::getpid(), 1,
            canceled_owner->request_fingerprint());
        VERIFY(canceled_issued.disposition == WebView::BrowserOwnedNavigation::NetworkDisposition::Issued);
        bool timed_out = false;
        auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
        timeout->start();
        Core::EventLoop::current().spin_until([&] {
            if (timed_out)
                return true;
            auto metadata = issuer.browser_navigation_metadata(canceled_issued.request_server_request_id);
            return !metadata.is_error() && metadata.value().has_value() && metadata.value()->headers_ready;
        });
        VERIFY(!timed_out);
        canceled_owner->cancel();
        auto canceled_metadata = issuer.browser_navigation_metadata(canceled_issued.request_server_request_id);
        VERIFY(!canceled_metadata.is_error() && !canceled_metadata.value().has_value());
        VERIFY(canceled_server.request_count() == 1);
    }

    void prime_test_disk_cache(Requests::RequestClient& request_client, TestHttpServer& server, URL::URL const& url,
        HTTP::NetworkIsolationKey const& key, ReadonlyBytes expected_body)
    {
        auto headers = HTTP::HeaderList::create({ { ByteString { HTTP::TEST_CACHE_ENABLED_HEADER }, "1"sv } });
        auto request = request_client.start_request("GET"sv, url, HTTP::Cookie::SameSiteContext::same_site(), *headers, {}, HTTP::CacheMode::Default,
            HTTP::Cookie::IncludeCredentials::No, Requests::RequestClient::TransferLease::No, {},
            Requests::RequestClient::CacheMissNotification::No, 0, key);
        VERIFY(request);

        ByteBuffer received;
        bool finished = false;
        request->set_unbuffered_request_callbacks(
            [](NonnullRefPtr<HTTP::HeaderList> response_headers, Optional<u32> status, Optional<String> const&, Requests::CacheState cache_state) {
                VERIFY(status.has_value() && *status == 200);
                VERIFY(cache_state != Requests::CacheState::Local);
                VERIFY(response_headers->contains("Cache-Control"sv));
            },
            [&](Requests::ResponseData data) { MUST(received.try_append(data.bytes())); },
            [&](Core::ImmutableBytes cached_body_snapshot) {
                // The optional cache snapshot is auxiliary to the delivered response
                // stream; it is not another body chunk.
                VERIFY(cached_body_snapshot.bytes() == expected_body);
            },
            [&](u64 delivered_size, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> error) {
                VERIFY(!error.has_value());
                VERIFY(delivered_size == expected_body.size());
                finished = true;
            });

        bool timed_out = false;
        auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
        timeout->start();
        Core::EventLoop::current().spin_until([&] { return finished || timed_out; });
        VERIFY(!timed_out);
        VERIFY(received.bytes() == expected_body);
        VERIFY(server.request_count() == 1);
    }

    void verify_cache_hit_is_file_backed(Requests::RequestClient& request_client, TestHttpServer& server, URL::URL const& url,
        HTTP::NetworkIsolationKey const& key, ReadonlyBytes expected_body)
    {
        auto headers = HTTP::HeaderList::create({ { ByteString { HTTP::TEST_CACHE_ENABLED_HEADER }, "1"sv } });
        auto request = request_client.start_request("GET"sv, url, HTTP::Cookie::SameSiteContext::same_site(), *headers, {}, HTTP::CacheMode::Default,
            HTTP::Cookie::IncludeCredentials::No, Requests::RequestClient::TransferLease::No, {},
            Requests::RequestClient::CacheMissNotification::No, 0, key);
        VERIFY(request);

        ByteBuffer received;
        bool saw_file_backed_slice = false;
        bool headers_seen = false;
        bool finished = false;
        request->set_unbuffered_request_callbacks(
            [&](NonnullRefPtr<HTTP::HeaderList>, Optional<u32> status, Optional<String> const&, Requests::CacheState cache_state) {
                VERIFY(status.has_value() && *status == 200);
                VERIFY(cache_state == Requests::CacheState::Local);
                headers_seen = true;
            },
            [&](Requests::ResponseData data) {
                saw_file_backed_slice |= data.file_backed_slice() != nullptr;
                MUST(received.try_append(data.bytes()));
            },
            [&](Core::ImmutableBytes cached_body_snapshot) {
                // Cache snapshots are separate metadata/persistence payloads, not
                // bytes in this request's body stream.
                VERIFY(cached_body_snapshot.bytes() == expected_body);
            },
            [&](u64 delivered_size, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> error) {
                VERIFY(!error.has_value());
                VERIFY(delivered_size == expected_body.size());
                finished = true;
            });

        bool timed_out = false;
        auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
        timeout->start();
        Core::EventLoop::current().spin_until([&] { return finished || timed_out; });
        VERIFY(!timed_out);
        VERIFY(headers_seen);
        VERIFY(saw_file_backed_slice);
        VERIFY(received.bytes() == expected_body);
        VERIFY(server.request_count() == 1);
    }

    void expect_cached_browser_owned_download_file_backing(StringView destination_directory, bool retain_prefix)
    {
        auto response_body = make_body(8 * KiB);
        TestHttpServer server { response_body, RangeSupport::No };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/cached-owned", server.port()));
        VERIFY(url.has_value());
        auto site = URL::Site::serialize_for_partitioning(url->origin());
        VERIFY(site.has_value());
        HTTP::NetworkIsolationKey key {
            .top_level_site = *site,
            .frame_site = *site,
            .is_cross_site_main_frame_navigation = true,
        };
        auto& session = WebView::Application::default_session();
        auto instance = MUST(WebView::RequestServerManager::the().instance_for_site(session, *site));
        auto permitted_consumer = MUST(WebView::RequestServerManager::the().connect_new_client(
            *instance, session, RequestServer::SiteBinding::Bound));
        auto site_binding = instance->control_client().send_sync_but_allow_failure<Messages::RequestServerControl::BindClientToSite>(
            permitted_consumer.client_id, RequestServer::SiteGrant { .top_level_site = *site, .frame_site = *site, .may_be_without_cross_site_ancestor = true, .may_be_same_site = true });
        VERIFY(site_binding);
        auto& issuer = instance->ui_client();
        prime_test_disk_cache(issuer, server, *url, key, response_body.bytes());
        verify_cache_hit_is_file_backed(issuer, server, *url, key, response_body.bytes());

        auto navigation_headers = HTTP::HeaderList::create({
            { ByteString { HTTP::TEST_CACHE_ENABLED_HEADER }, "1"sv },
            { "User-Agent"sv, ""sv },
            { "Accept"sv, "application/x-ladybird-owned-cache-test"sv },
        });
        auto request = MUST(issuer.start_browser_navigation(*url, *navigation_headers, HTTP::CacheMode::Default, key,
            HTTP::Cookie::IncludeCredentials::No, browser_owned_get_context(), permitted_consumer.client_id, Core::System::getpid(), 0));
        request->set_body_delivery_paused(true);

        constexpr size_t retained_prefix_size = 257;
        ByteBuffer retained_prefix;
        bool saw_file_backed_slice = false;
        bool headers_seen = false;
        bool finished = false;
        Optional<Requests::NetworkError> request_error;
        request->set_unbuffered_request_callbacks(
            [&](NonnullRefPtr<HTTP::HeaderList>, Optional<u32> status, Optional<String> const&, Requests::CacheState cache_state) {
                VERIFY(status.has_value() && *status == 200);
                VERIFY(cache_state == Requests::CacheState::Local);
                headers_seen = true;
                if (retain_prefix)
                    request->resume_body_delivery_up_to(retained_prefix_size);
            },
            [&](Requests::ResponseData data) {
                saw_file_backed_slice |= data.file_backed_slice() != nullptr;
                MUST(retained_prefix.try_append(data.bytes()));
            },
            [&](Core::ImmutableBytes cached_body_snapshot) {
                // Do not count the auxiliary full cached copy as bytes consumed from
                // the paused response stream or as a retained sniff prefix.
                VERIFY(cached_body_snapshot.bytes() == response_body.bytes());
            },
            [&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> error) {
                request_error = error;
                finished = true;
            });

        bool timed_out = false;
        auto timeout = Core::Timer::create_single_shot(AK::Duration::from_seconds(10), [&] { timed_out = true; });
        timeout->start();
        Core::EventLoop::current().spin_until([&] {
            return timed_out || (headers_seen && request->has_file_backed_response_body() && (!retain_prefix || retained_prefix.size() == retained_prefix_size));
        });
        VERIFY(!timed_out);
        VERIFY(request->has_file_backed_response_body());
        VERIFY(!finished);
        if (retain_prefix) {
            VERIFY(retained_prefix.size() == retained_prefix_size);
            VERIFY(saw_file_backed_slice);
        } else {
            VERIFY(retained_prefix.is_empty());
        }

        auto metadata = MUST(issuer.browser_navigation_metadata(request->id()));
        VERIFY(metadata.has_value() && metadata->headers_ready);
        VERIFY(metadata->cache_state == Requests::CacheState::Local);

        auto destination = LexicalPath::join(destination_directory,
            retain_prefix ? "file-backed-prefix-rejected.bin"sv : "file-backed-empty-prefix.bin"sv);
        auto result = WebView::Application::the().file_downloader().adopt_browser_owned_download(
            *instance, request->id(), destination, {
                                                       .headers = {
                                                           { "User-Agent"sv, ""sv },
                                                           { "Accept"sv, "application/x-ladybird-owned-cache-test"sv },
                                                       },
                                                       .include_credentials = HTTP::Cookie::IncludeCredentials::No,
                                                   },
            browser_owned_get_context(), retained_prefix.bytes());

        if (retain_prefix) {
            VERIFY(result.is_error());
            VERIFY(result.error().string_literal() == "A file-backed response cannot be attached with a retained stream prefix"sv);
            VERIFY(!FileSystem::exists(destination.string()));
            auto downloads = WebView::Application::the().file_downloader().downloads_of_session(WebView::IsPrivate::No);
            auto failed_download = downloads.end();
            for (auto it = downloads.begin(); it != downloads.end(); ++it) {
                if (it->destination.string() == destination.string()) {
                    failed_download = it;
                    break;
                }
            }
            VERIFY(failed_download != downloads.end());
            VERIFY(failed_download->status == WebView::FileDownloader::DownloadStatus::Failed);
            VERIFY(failed_download->error.has_value());
        } else {
            auto download_id = MUST(result);
            request->release_transfer_lease();
            DownloadWatcher watcher;
            watcher.watch(download_id);
            Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
            VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Completed);
            VERIFY(watcher.downloaded_size() == response_body.size());
            VERIFY(watcher.total_size().has_value() && *watcher.total_size() == response_body.size());
            expect_file_matches(destination.string(), response_body.bytes());
        }
        VERIFY(server.request_count() == 1);
        auto remaining = issuer.browser_navigation_metadata(request->id());
        VERIFY(!remaining.is_error() && !remaining.value().has_value());
    }
#if defined(AK_OS_MACOS)
    enum class QuarantineEvent : u8 {
        No,
        Yes,
    };

    void expect_file_is_quarantined(ByteString const& path, QuarantineEvent event)
    {
        Array<char, 256> value {};
        auto size = getxattr(path.characters(), "com.apple.quarantine", value.data(), value.size(), 0, 0);
        VERIFY(size > 0);

        // The fields are the flags, the time, the agent and the identifier of the quarantine event.
        auto fields = StringView { value.data(), static_cast<size_t>(size) }.split_view(';', SplitBehavior::KeepEmpty);
        VERIFY(fields.size() == 4);
        VERIFY(fields[3].is_empty() == (event == QuarantineEvent::No));

        // With a quarantine event the system picks the agent, which is the quarantine identifier of this process if it
        // inherited one from whatever launched it.
        if (event == QuarantineEvent::No)
            VERIFY(fields[2] == "Ladybird"sv);
    }
#endif

    void expect_request_can_be_released_from_finish_callback(TestHttpServer& server, size_t expected_body_size)
    {
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
        VERIFY(url.has_value());

        auto request = MUST(WebView::Application::request_server_client())->start_request("GET"sv, *url, HTTP::Cookie::SameSiteContext::same_site());
        VERIFY(request);

        size_t delivered_size = 0;
        bool finished = false;

        request->set_body_delivery_paused(true);
        request->set_unbuffered_request_callbacks(
            [](NonnullRefPtr<HTTP::HeaderList>, Optional<u32>, Optional<String> const&, Requests::CacheState) {
            },
            [&](Requests::ResponseData data) {
                delivered_size += data.bytes().size();
            },
            [](Core::ImmutableBytes) {
            },
            [&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) {
                request = nullptr;
                finished = true;
            });

        // Wait for RequestServer completion to release its reference while the response body remains paused. This makes
        // the finish callback release the final external reference to the request when body delivery resumes.
        Core::EventLoop::current().spin_until([&] { return request->ref_count() == 1; });

        request->resume_body_delivery();
        Core::EventLoop::current().spin_until([&] { return finished; });

    VERIFY(!request);
    VERIFY(delivered_size == expected_body_size);
}

void expect_request_can_be_exported_from_headers_callback(TestHttpServer& server, size_t expected_body_size)
{
    auto& request_client = *MUST(WebView::Application::request_server_client());
    auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
    VERIFY(url.has_value());

    auto request = request_client.start_request("GET"sv, *url, HTTP::Cookie::SameSiteContext::same_site(), {}, {}, HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials::Yes, Requests::RequestClient::TransferLease::Yes);
    VERIFY(request);

    size_t delivered_size = 0;
    bool finished = false;
    request->set_body_delivery_paused(true);
    request->set_unbuffered_request_callbacks(
        [&](NonnullRefPtr<HTTP::HeaderList>, Optional<u32>, Optional<String> const&, Requests::CacheState) {
            auto exported = MUST(request_client.export_request(*request));
            request = request_client.import_request(move(exported));
            VERIFY(request);
            request->set_unbuffered_request_callbacks(
                [](NonnullRefPtr<HTTP::HeaderList>, Optional<u32>, Optional<String> const&, Requests::CacheState) {
                },
                [&](Requests::ResponseData data) {
                    delivered_size += data.bytes().size();
                },
                [](Core::ImmutableBytes) {
                },
                [&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> error) {
                    VERIFY(!error.has_value());
                    finished = true;
                });
        },
        [](Requests::ResponseData) {
            VERIFY_NOT_REACHED();
        },
        [](Core::ImmutableBytes) {
            VERIFY_NOT_REACHED();
        },
        [](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) {
            VERIFY_NOT_REACHED();
        });

    bool timed_out = false;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(10'000), [&] { timed_out = true; });
    timeout->start();
    Core::EventLoop::current().spin_until([&] { return finished || timed_out; });
    VERIFY(!timed_out);
    VERIFY(delivered_size == expected_body_size);
}

void expect_leased_request_is_torn_down_when_transferred_after_finishing(TestHttpServer& server, size_t expected_body_size, bool export_response = false)
{
    auto& request_client = *MUST(WebView::Application::request_server_client());

    auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
    VERIFY(url.has_value());

    auto request = request_client.start_request("GET"sv, *url, HTTP::Cookie::SameSiteContext::same_site(), {}, {}, HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials::Yes, Requests::RequestClient::TransferLease::Yes);
    VERIFY(request);

    bool finished = false;
    bool stopped = false;

    request->set_body_delivery_paused(true);
    request->set_unbuffered_request_callbacks(
        [](NonnullRefPtr<HTTP::HeaderList>, Optional<u32>, Optional<String> const&, Requests::CacheState) {
        },
        [](Requests::ResponseData) {
        },
        [](Core::ImmutableBytes) {
        },
        [&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) {
            finished = true;
        });
    request->set_stop_callback([&] {
        stopped = true;
    });

    // Let RequestServer finish the request while its body stays paused. That's the state every navigation to a small or
    // cached document is in by the time the UI process adopts its response.
    Core::EventLoop::current().spin_until([&] { return request->is_finished(); });
    VERIFY(!finished);

    // Transferring a finished request must release the original client's reference.
    auto adopted_request = [&] {
        if (export_response) {
            auto exported = MUST(request_client.export_request(*request));
            // RequestTransferred releases the old request asynchronously after the export reply.
            return request_client.import_request(move(exported));
        }
        return request_client.adopt_request(request_client.request_server_client_id(), request->id(), Requests::RequestClient::TransferLease::No, request_client.request_server_client_id());
    }();
    VERIFY(adopted_request);

    size_t delivered_size = 0;
    bool adopted_request_finished = false;

    adopted_request->set_unbuffered_request_callbacks(
        [](NonnullRefPtr<HTTP::HeaderList>, Optional<u32>, Optional<String> const&, Requests::CacheState) {
        },
        [&](Requests::ResponseData data) {
            delivered_size += data.bytes().size();
        },
        [](Core::ImmutableBytes) {
        },
        [&](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) {
            adopted_request_finished = true;
        });

    bool timed_out = false;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(10'000), [&] {
        timed_out = true;
    });
    timeout->start();

    Core::EventLoop::current().spin_until([&] { return (stopped && adopted_request_finished && request->ref_count() == 1) || timed_out; });
    VERIFY(!timed_out);
    VERIFY(!finished);
    VERIFY(delivered_size == expected_body_size);
}

ByteString run_adopted_cross_site_download(TestHttpServer& server, StringView destination_directory, StringView destination_name, ByteBuffer const& body, WebView::FileDownloader::MayIssueOwnRequests may_issue_own_requests, Optional<WebView::FileDownloader::RequestCredentials> retry_credentials = {}, Function<void(u64)> during_download = {}, WebView::BrowsingSession& session = WebView::Application::default_session())
{
    auto& request_client = *MUST(WebView::Application::request_server_client(session));
    auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
    VERIFY(url.has_value());

    auto& cookie_jar = *session.cookie_jar;
    for (auto cookie_string : { "strict=1; SameSite=Strict"sv, "lax=1; SameSite=Lax"sv }) {
        auto cookie = HTTP::Cookie::parse_cookie(*url, cookie_string);
        VERIFY(cookie.has_value());
        cookie_jar.set_cookie(*url, *cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
    }

    HTTP::Cookie::SameSiteContext cross_site_navigation { .status = HTTP::Cookie::SameSiteStatus::CrossSite, .is_top_level_navigation = true, .is_safe_method = true };
    auto request = request_client.start_request("GET"sv, *url, cross_site_navigation, {}, {}, HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials::Yes, Requests::RequestClient::TransferLease::Yes);
    VERIFY(request);

    bool received_headers = false;
    request->set_body_delivery_paused(true);
    request->set_unbuffered_request_callbacks(
        [&](NonnullRefPtr<HTTP::HeaderList>, Optional<u32>, Optional<String> const&, Requests::CacheState) {
            received_headers = true;
        },
        [](Requests::ResponseData) {
        },
        [](Core::ImmutableBytes) {
        },
        [](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError>) {
        });
    Core::EventLoop::current().spin_until([&] { return received_headers; });

    DownloadWatcher watcher;
    auto destination = LexicalPath::join(destination_directory, destination_name);
    auto download_id = WebView::Application::the().file_downloader().adopt_download(session, *url, destination, body.size(), cross_site_navigation, request_client.request_server_client_id(), request->id(), request_client.request_server_client_id(), may_issue_own_requests, retry_credentials);
    watcher.watch(download_id);

    if (during_download)
        during_download(download_id);

    Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });

    return destination.string();
}

}

TEST_CASE(private_download_outlives_its_windows)
{
    Test::HeadlessTestEnvironment environment { "TestPrivateDownload"sv };
    auto const& test_directory = environment.directory();
    signal(SIGPIPE, SIG_IGN);
    auto app = TRY_OR_FAIL(environment.create_application());
    auto body = make_body(12 * MiB);
    TestHttpServer server { body, RangeSupport::Yes };
    server.hold_responses(true);
    auto& downloader = app->file_downloader();
    auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port())).release_value();
    auto path = LexicalPath::join(test_directory, "ongoing-private.bin"sv);
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv).string()));
    WeakPtr<WebView::BrowsingSession> original;
    u64 id;
    {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
        original = view->session().make_weak_ptr();
        auto cookie = HTTP::Cookie::parse_cookie(url, "marker=original"sv).release_value();
        original->cookie_jar->set_cookie(url, cookie, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
        id = downloader.download_file(view->session(), url, path);
    }
    Core::EventLoop::current().spin_until([] { return !WebView::Application::private_session_if_open(); });
    VERIFY(original);
    VERIFY(downloader.has_detached_downloads());
    auto next = WebView::HeadlessWebView::create(theme, { 800, 600 }, WebView::IsPrivate::Yes);
    VERIFY(next->session().cookie_jar->get_cookie(url, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site()).is_empty());
    VERIFY(downloader.downloads_of_session(WebView::IsPrivate::Yes).is_empty());

    server.hold_responses(false);
    Core::EventLoop::current().spin_until([&] { return !original; });
    expect_file_matches(path.string(), body.bytes());
    VERIFY(!downloader.has_detached_downloads());
    VERIFY(!server.range_requests().is_empty());
    for (auto const& cookies : server.request_cookies())
        VERIFY(cookies == "marker=original"sv);
    VERIFY(!downloader.download(id).has_value());
}

TEST_CASE(file_downloader)
{
    Test::HeadlessTestEnvironment environment { "TestFileDownloader"sv, 120 };
    auto const& test_directory = environment.directory();

    VERIFY(setenv("XDG_DOWNLOAD_DIR", test_directory.characters(), 1) == 0);
    signal(SIGPIPE, SIG_IGN);

    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());

    if (auto* selected_case = getenv("LADYBIRD_FILE_DOWNLOADER_TEST_CASE")) {
        auto is_owned_context_case = StringView { selected_case, strlen(selected_case) } == "owned-context"sv;
        EXPECT(is_owned_context_case);
        if (!is_owned_context_case)
            return;

        expect_download_context_preserves_empty_ua_and_ordered_headers(test_directory);
        outln("download context preserves empty User-Agent and captured headers");
        expect_download_referrer_uses_strict_origin_when_cross_origin(test_directory);
        outln("download context derives same-origin and cross-origin Referer values");
        expect_download_context_survives_redirect_and_range_resume(test_directory);
        outln("download context survives redirect and range pause/resume");
        expect_browser_owned_download_attaches_without_refetch(test_directory);
        outln("browser-owned response attaches once without a second GET");
        expect_browser_owned_navigation_transfers_exact_native_object(test_directory);
        outln("browser-owned navigation substitutes the native response and captures/attaches full and short bodies once");
        expect_browser_owned_replay_and_hop_classification();
        outln("browser-owned replay fails and actual redirect/421 responses decline without extra GETs");
        expect_browser_owned_gzip_download_uses_decoded_sizes(test_directory);
        outln("browser-owned gzip response uses decoded prefix and completion sizes");
        expect_cached_browser_owned_download_file_backing(test_directory, false);
        outln("cached browser-owned file-backed response attaches with an empty prefix");
        expect_cached_browser_owned_download_file_backing(test_directory, true);
        outln("cached file-backed response rejects a retained prefix before duplicate delivery");
        {
            auto response_body = make_body(4 * KiB);
            TestHttpServer server { response_body, RangeSupport::No };
            auto path = run_download(server, test_directory, "legacy-context-control.bin"sv);
            expect_file_matches(path, response_body.bytes());
            VERIFY(server.request_count() == 1);
        }
        outln("legacy context-free download control remains unchanged");
        return;
    }

    expect_download_allocation_callback_precedes_synchronous_failure(test_directory);
    outln("download allocation callback precedes synchronous failure notification");

    expect_response_metadata_renames_before_body_and_cancels_safely(test_directory);
    outln("response metadata renames before body delivery and cancellation leaves no final file");

    {
        auto response_body = make_body(4 * KiB);
        TestHttpServer server { response_body, RangeSupport::No };

        expect_request_can_be_released_from_finish_callback(server, response_body.size());
        outln("release request from finish callback");
    }

    {
        auto response_body = make_body(4 * KiB);
        TestHttpServer server { response_body, RangeSupport::No };

        auto private_download_session = [] {
            WeakPtr<WebView::BrowsingSession> session;
            WebView::Application::request_server_manager().for_each_instance([&](auto& instance) {
                if (instance.session()->is_private() == WebView::IsPrivate::Yes)
                    session = instance.session()->make_weak_ptr();
                return IterationDecision::Continue;
            });
            return session;
        };
        WeakPtr<WebView::BrowsingSession> session;
        auto during_download = [&](auto, auto&) {
            session = private_download_session();
            VERIFY(session);
            VERIFY(!WebView::Application::private_session_if_open());
        };
        auto private_path = run_download(server, test_directory, "private.bin"sv, move(during_download), {}, WebView::IsPrivate::Yes);
        expect_file_matches(private_path, response_body.bytes());
        Core::EventLoop::current().spin_until([&] { return !session; });
        outln("private download without a private window");

        auto& downloader = WebView::Application::the().file_downloader();
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port())).release_value();
        auto id = downloader.download_file(WebView::IsPrivate::Yes, url, LexicalPath::join(test_directory, "cancel-private.bin"sv));
        session = private_download_session();
        VERIFY(session);
        downloader.cancel_download(id);
        Core::EventLoop::current().spin_until([&] { return !session; });
        outln("cancel private download without a private window");

        {
            auto window_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
            retry_download(id);
            session = private_download_session();
            VERIFY(session && session.ptr() != window_session.ptr());
            downloader.cancel_download(id);
            Core::EventLoop::current().spin_until([&] { return !session; });

            id = downloader.download_file(WebView::IsPrivate::Yes, url, LexicalPath::join(test_directory, "retry-private.bin"sv));
            downloader.cancel_download(id);
            retry_download(id);
            downloader.cancel_download(id);
        }
        Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        auto next_session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        downloader.retry_download(id);
        VERIFY(!downloader.download(id).has_value());
        outln("private retries never switch to a later window's session");

#if defined(AK_OS_MACOS)
        expect_file_is_quarantined(private_path, QuarantineEvent::No);
        outln("quarantine private download without an event");

        expect_file_is_quarantined(run_download(server, test_directory, "quarantined.bin"sv), QuarantineEvent::Yes);
        outln("quarantine as web download");
#endif
    }

    {
        auto response_body = make_body(4 * KiB);
        TestHttpServer server { response_body, RangeSupport::No };

        expect_leased_request_is_torn_down_when_transferred_after_finishing(server, response_body.size());
        outln("leased request torn down when transferred after finishing");
    }

    {
        auto response_body = make_body(4 * KiB);
        TestHttpServer server { response_body, RangeSupport::No };

        expect_leased_request_is_torn_down_when_transferred_after_finishing(server, response_body.size(), true);
        outln("leased request released when exported after finishing");
    }

    {
        auto response_body = make_body(4 * KiB);
        TestHttpServer server { response_body, RangeSupport::No };

        expect_request_can_be_exported_from_headers_callback(server, response_body.size());
        outln("export request from headers callback");
    }

    auto body = make_body(12 * MiB);

    {
        TestHttpServer server { body, RangeSupport::Yes };

        auto path = run_download(server, test_directory, "ranges.bin"sv);
        expect_file_matches(path, body.bytes());

        auto range_requests = server.range_requests();
        outln("multi-connection: {} requests, {} of them ranged", server.request_count(), range_requests.size());
        VERIFY(range_requests.size() >= 2);
    }

    {
        TestHttpServer server { body, RangeSupport::No };
        auto& downloader = WebView::Application::the().file_downloader();
        Optional<u64> id;
        auto path = run_download(server, test_directory, "no-ranges.bin"sv, [&](u64 active_id, DownloadWatcher&) {
            id = active_id;
            downloader.remove_inactive_download(active_id);
            VERIFY(downloader.download(active_id).has_value());
        });

        downloader.remove_inactive_download(id.value());
        VERIFY(!downloader.download(id.value()).has_value());
        expect_file_matches(path, body.bytes());

        outln("single connection: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
        VERIFY(server.request_count() == 1);
        VERIFY(server.range_requests().is_empty());
    }

    {
        TestHttpServer server { body, RangeSupport::No };

        // A file that appears at the destination while the download runs is not the download's to replace.
        auto late_file_contents = "created while downloading"sv;
        auto destination = run_download(server, test_directory, "late.bin"sv, [&](u64, DownloadWatcher&) {
            auto file = MUST(Core::File::open(LexicalPath::join(test_directory, "late.bin"sv).string(), Core::File::OpenMode::Write | Core::File::OpenMode::MustBeNew));
            MUST(file->write_until_depleted(late_file_contents.bytes()));
        });
        expect_file_matches(destination, late_file_contents.bytes());
        expect_file_matches(LexicalPath::join(test_directory, "late (1).bin"sv).string(), body.bytes());
        outln("download beside a file created while downloading");
    }

    {
        TestHttpServer server { body, RangeSupport::Yes };
        auto& downloader = app->file_downloader();
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port())).release_value();
        RefPtr<WebView::BrowsingSession> original = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        app->reset_private_browsing_session();
        auto current = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        auto other_id = downloader.download_file(*current, url, LexicalPath::join(test_directory, "other-private.bin"sv));
        downloader.cancel_download(other_id);

        auto has_partial_file = [&] {
            Core::DirIterator files(test_directory, Core::DirIterator::SkipParentAndBaseDir);
            while (files.has_next()) {
                if (files.next_path().starts_with("paused-private.bin."sv))
                    return true;
            }
            return false;
        };

        DownloadWatcher watcher;
        auto id = downloader.download_file(*original, url, LexicalPath::join(test_directory, "paused-private.bin"sv));
        watcher.watch(id);
        watcher.on_update = [&](auto const& download) {
            if (download.status == WebView::FileDownloader::DownloadStatus::InProgress && download.can_resume && download.downloaded_size >= 1 * MiB) {
                VERIFY(!download.can_resume_after_quit());
                downloader.pause_download(id);
            }
        };
        Core::EventLoop::current().spin_until([&] { return watcher.status() == WebView::FileDownloader::DownloadStatus::Paused || watcher.is_finished(); });
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Paused);
        VERIFY(has_partial_file());
        original = nullptr;
        VERIFY(!has_partial_file());
        VERIFY(!downloader.download(id).has_value());
        VERIFY(downloader.download(other_id).has_value());
        outln("ending a private session removes only its own paused downloads and partial files");
    }

    {
        TestHttpServer server { body, RangeSupport::Yes };
        auto& downloader = WebView::Application::the().file_downloader();

        auto paused = false;
        auto path = run_download(server, test_directory, "paused.bin"sv, [&](u64 download_id, DownloadWatcher& watcher) {
            watcher.on_update = [&, download_id](auto const& download) {
                if (paused || !download.can_resume || download.downloaded_size < 1 * MiB)
                    return;

                paused = true;
                downloader.pause_download(download_id);

                Core::deferred_invoke([&downloader, download_id] {
                    downloader.resume_download(download_id);
                });
            };
        });

        VERIFY(paused);
        expect_file_matches(path, body.bytes());
        outln("pause and resume: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
    }

    {
        WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::SplitDownloadsWithoutValidators, true);
        auto reset_setting = ScopeGuard([] {
            WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::SplitDownloadsWithoutValidators, false);
        });

        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Serve, Validator::No };

        auto path = run_download(server, test_directory, "no-validator-opt-in.bin"sv);
        expect_file_matches(path, body.bytes());

        auto range_requests = server.range_requests();
        outln("no validator, split allowed: {} requests, {} of them ranged", server.request_count(), range_requests.size());
        VERIFY(range_requests.size() >= 2);
    }

    {
        WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 2);
        auto reset_setting = ScopeGuard([] {
            WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 4);
        });

        TestHttpServer server { body, RangeSupport::Yes };

        auto path = run_download(server, test_directory, "two-connections.bin"sv);
        expect_file_matches(path, body.bytes());

        outln("two connections: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
        // Two minimum (initial + attempted split), but redistribution may add more depending on how the serial server interleaves with response validation.
        VERIFY(server.request_count() >= 2);
        VERIFY(server.range_requests().size() == server.request_count() - 1);
    }

    {
        WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 8);
        auto reset_setting = ScopeGuard([] {
            WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 4);
        });

        TestHttpServer server { body, RangeSupport::Yes };

        // The 12 MiB body splits into 6 segments, enough to reallocate the segment list.
        auto path = run_download(server, test_directory, "eight-connections.bin"sv);
        expect_file_matches(path, body.bytes());

        outln("eight connections: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
        // Six minimum, but redistribution may add more depending on how the serial server interleaves with response validation.
        VERIFY(server.request_count() >= 6);
        VERIFY(server.range_requests().size() == server.request_count() - 1);
    }

    {
        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::StallFirstRangeRequest };

        auto path = run_download(server, test_directory, "stalled.bin"sv);
        expect_file_matches(path, body.bytes());

        outln("stalled connection: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
        VERIFY(server.request_count() >= 5);
        VERIFY(server.range_requests().size() >= 4);
    }

    {
        WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 2);
        auto reset_setting = ScopeGuard([] {
            WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 4);
        });

        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::TrickleFirstRangeRequest };

        auto path = run_download(server, test_directory, "redistributed.bin"sv);
        expect_file_matches(path, body.bytes());

        outln("redistributed: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
        VERIFY(server.request_count() >= 3);
        VERIFY(server.range_requests().size() >= 2);
    }

    {
        WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 3);
        auto reset_setting = ScopeGuard([] {
            WebView::Application::settings().set_config_variable(WebView::ConfigVariableID::MaximumConnectionsPerDownload, 4);
        });

        auto retry_body = make_body(24 * MiB);
        TestHttpServer server { retry_body, RangeSupport::Yes, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::DropFirstRangeResponse };
        auto context = test_download_context();
        context.maximum_retries = 1;
        context.retry_delay_ms = 2000;
        auto path = run_download(server, test_directory, "delayed-retry.bin"sv, {}, move(context));
        expect_file_matches(path, retry_body.bytes());

        // The first ranged request closes without a body. While it backs off,
        // completed workers can help other active ranges but must leave it intact.
        auto ranges = server.range_requests();
        VERIFY(ranges.size() >= 3);
        VERIFY(any_of(ranges.span().slice(1), [&](auto const& range) { return range == ranges.first(); }));
    }

    {
        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Reject429 };

        auto path = run_download(server, test_directory, "rate-limited.bin"sv);
        expect_file_matches(path, body.bytes());

        outln("rate limited: {} requests, {} of them refused", server.request_count(), server.refused_count());
        VERIFY(server.refused_count() >= 1);

        VERIFY(server.request_count() <= 8);
    }

    {
        TestHttpServer server { body, RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::None, {}, {}, {}, 500 };
        WebView::ManagedDownloadRequestContext request_context {
            .headers = { HTTP::Header::isomorphic_encode("User-Agent"sv, "Download Center retry test"sv) },
            .include_credentials = HTTP::Cookie::IncludeCredentials::No,
            .maximum_retries = 0,
            .retry_delay_ms = 100,
        };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
        VERIFY(url.has_value());
        auto destination = LexicalPath::join(test_directory, "retry-disabled.bin"sv);
        auto download_id = WebView::Application::the().file_downloader().download_file(WebView::IsPrivate::No, *url, destination, WebView::FileDownloader::MayReplaceDestination::No, {}, {}, move(request_context));
        DownloadWatcher watcher;
        watcher.watch(download_id);
        Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Failed);
        VERIFY(server.request_count() == 1);
    }

    {
        TestHttpServer server { body, RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::None, {}, {}, {}, 500 };
        WebView::ManagedDownloadRequestContext request_context {
            .headers = { HTTP::Header::isomorphic_encode("User-Agent"sv, "Download Center retry test"sv) },
            .include_credentials = HTTP::Cookie::IncludeCredentials::No,
            .maximum_retries = 1,
            .retry_delay_ms = 100,
        };
        auto url = URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/file", server.port()));
        VERIFY(url.has_value());
        auto destination = LexicalPath::join(test_directory, "retry-once.bin"sv);
        auto download_id = WebView::Application::the().file_downloader().download_file(WebView::IsPrivate::No, *url, destination, WebView::FileDownloader::MayReplaceDestination::No, {}, {}, move(request_context));
        DownloadWatcher watcher;
        watcher.watch(download_id);
        Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
        VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Failed);
        VERIFY(server.request_count() == 2);
    }

    {
        TestHttpServer server { body, RangeSupport::No, RangeRequestBehavior::Serve, Validator::Yes, StallBehavior::DropFirstFullResponse };
        WebView::ManagedDownloadRequestContext request_context {
            .headers = { HTTP::Header::isomorphic_encode("User-Agent"sv, "Download Center partial retry test"sv) },
            .include_credentials = HTTP::Cookie::IncludeCredentials::No,
            .maximum_retries = 1,
            .retry_delay_ms = 100,
        };
        auto path = run_download(server, test_directory, "retry-partial-full-body.bin"sv, {}, move(request_context));
        expect_file_matches(path, body.bytes());
        VERIFY(server.request_count() == 2u);
        VERIFY(server.range_requests().is_empty());
    }

    {
        auto original = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        app->reset_private_browsing_session();
        auto current = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        TestHttpServer server { body, RangeSupport::Yes };
        auto path = run_adopted_cross_site_download(server, test_directory, "adopted-private.bin"sv, body, WebView::FileDownloader::MayIssueOwnRequests::Yes, {}, {}, *original);
        expect_file_matches(path, body.bytes());
        VERIFY(!server.range_requests().is_empty());
        for (auto const& cookies : server.request_cookies())
            VERIFY(cookies == "lax=1"sv);
        outln("adopted private ranges use the original window's cookies after a reset");
    }

    {
        TestHttpServer server { body, RangeSupport::Yes };

        auto path = run_adopted_cross_site_download(server, test_directory, "adopted-cross-site.bin"sv, body, WebView::FileDownloader::MayIssueOwnRequests::Yes);
        expect_file_matches(path, body.bytes());

        // Requests the downloader makes itself send what the cross-site navigation sent.
        auto request_cookies = server.request_cookies();
        outln("adopted cross-site: {} requests, {} of them ranged", request_cookies.size(), server.range_requests().size());
        VERIFY(!server.range_requests().is_empty());
        for (auto const& cookies : request_cookies)
            VERIFY(cookies == "lax=1"sv);
    }

    {
        TestHttpServer server { body, RangeSupport::Yes };

        auto path = run_adopted_cross_site_download(server, test_directory, "adopted-without-own-requests.bin"sv, body, WebView::FileDownloader::MayIssueOwnRequests::No);
        expect_file_matches(path, body.bytes());

        outln("adopted without own requests: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
        VERIFY(server.request_count() == 1);
        VERIFY(server.range_requests().is_empty());
    }

    {
        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Serve, Validator::No };

        auto path = run_download(server, test_directory, "no-validator.bin"sv);
        expect_file_matches(path, body.bytes());

        outln("no validator: {} requests, {} of them ranged", server.request_count(), server.range_requests().size());
        VERIFY(server.request_count() == 1);
        VERIFY(server.range_requests().is_empty());
    }

    {
        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Reject403 };

        auto path = run_download(server, test_directory, "refused.bin"sv);
        expect_file_matches(path, body.bytes());

        outln("refused ranges: {} requests, {} of them refused", server.request_count(), server.refused_count());
        VERIFY(server.refused_count() >= 1);

        VERIFY(server.refused_count() <= 4);
    }

    {
        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Ignore };
        auto path = run_download(server, test_directory, "ignored-range.bin"sv);
        expect_file_matches(path, body.bytes());
        VERIFY(!server.range_requests().is_empty());
    }

    {
        TestHttpServer server { body, RangeSupport::Yes, RangeRequestBehavior::Serve, Validator::ChangesBetweenResponses };

        auto path = run_download(server, test_directory, "changed-validator.bin"sv);
        expect_file_matches(path, body.bytes());

        auto range_requests = server.range_requests();
        outln("changed validator: {} requests, {} of them ranged", server.request_count(), range_requests.size());
        VERIFY(range_requests.size() >= 1);
    }

    {
        TestHttpServer server { body, RangeSupport::Yes };
        auto& downloader = WebView::Application::the().file_downloader();
        server.answer_next_request_with("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"sv);

        auto path = run_download(server, test_directory, "retried.bin"sv, [&](u64 id, DownloadWatcher& watcher) {
            Core::EventLoop::current().spin_until([&] { return watcher.is_finished(); });
            VERIFY(watcher.status() == WebView::FileDownloader::DownloadStatus::Failed);
            VERIFY(downloader.download(id)->can_retry);

            retry_download(id);
            VERIFY(!downloader.download(id)->can_retry);
            VERIFY(!downloader.download(id)->error.has_value());
        });
        expect_file_matches(path, body.bytes());
        outln("retry after failing: {} requests", server.request_count());
    }

    {
        using Credentials = WebView::FileDownloader::RequestCredentials;
        struct RetriedDownload {
            StringView file_name;
            Credentials credentials;
            StringView cookies;
            StringView cookies_after_redirect;
        };
        for (auto const& test : {
                 RetriedDownload { "retried-include.bin"sv, Credentials::Include, "lax=1"sv, "lax=1"sv },
                 RetriedDownload { "retried-same-origin.bin"sv, Credentials::SameOrigin, "lax=1"sv, ""sv },
                 RetriedDownload { "retried-omit.bin"sv, Credentials::Omit, ""sv, ""sv },
             }) {
            TestHttpServer server { body, RangeSupport::No };
            TestHttpServer other_server { body, RangeSupport::No };

            auto path = run_adopted_cross_site_download(server, test_directory, test.file_name, body, WebView::FileDownloader::MayIssueOwnRequests::No, test.credentials, [&](u64 id) {
                WebView::Application::the().file_downloader().cancel_download(id);
                server.answer_next_request_with(ByteString::formatted("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:{}/file\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", other_server.port()));
                retry_download(id);
            });
            expect_file_matches(path, body.bytes());

            VERIFY(server.request_cookies().last() == test.cookies);
            VERIFY(other_server.request_cookies().last() == test.cookies_after_redirect);
        }
        outln("retry with the credentials of the first request");
    }

    {
        TestHttpServer server { body, RangeSupport::No };
        auto& downloader = WebView::Application::the().file_downloader();

        run_adopted_cross_site_download(server, test_directory, "not-retriable.bin"sv, body, WebView::FileDownloader::MayIssueOwnRequests::Yes, {}, [&](u64 id) {
            downloader.cancel_download(id);
            VERIFY(!downloader.download(id)->can_retry);
        });
        outln("no retry of a request that is not repeatable");
    }

    outln("PASS");
}
