/*
 * Copyright (c) 2026, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/CharacterTypes.h>
#include <AK/NumericLimits.h>
#include <AK/QuickSort.h>
#include <AK/Random.h>
#include <AK/RefCounted.h>
#include <AK/ScopeGuard.h>
#include <LibCore/DirIterator.h>
#include <LibCore/ElapsedTimer.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibHTTP/HeaderList.h>
#include <LibHTTP/NetworkIsolationKey.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibURL/Parser.h>
#include <LibURL/Site.h>
#include <LibWebCommon/Downloads/DownloadPlanner.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/BodyLimits.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/MIME.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/Statuses.h>
#include <LibWebCommon/Loader/DownloadFilename.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebCommon/ReferrerPolicy/ReferrerPolicy.h>
#include <LibWebView/Application.h>
#include <LibWebView/DownloadSegmentation.h>
#include <LibWebView/DownloadStore.h>
#include <LibWebView/FetchController.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/StringFFI.h>
#include <LibWebView/UIRequestSession.h>

#if defined(AK_OS_MACOS)
#    include <LibWebView/QuarantineMacOS.h>
#    include <sys/xattr.h>
#elif defined(AK_OS_WINDOWS)
#    include <LibWebView/ZoneIdentifierWindows.h>
#endif

namespace WebView {

struct DeferredResponseHeaders {
    Vector<HTTP::Header> headers;
    Optional<u32> response_code;
    Optional<String> reason_phrase;
    Requests::CacheState cache_state { Requests::CacheState::NotCached };
};

struct FileDownloader::Segment {
    u64 start_offset { 0 };
    u64 end_offset { NumericLimits<u64>::max() };
    u64 next_offset { 0 };

    RefPtr<Requests::Request> request;
    RefPtr<Core::Timer> retry_timer;

    // Request generations are download-wide so restarts cannot reuse an old generation.
    u64 request_generation { 0 };
    bool request_is_ranged { false };
    bool response_validated { false };
    Optional<DeferredResponseHeaders> deferred_browser_owned_headers;
    u8 retry_count { 0 };

    MonotonicTime last_activity;
    u8 stall_restart_count { 0 };

    bool is_complete() const { return next_offset > end_offset; }
    u64 downloaded_size() const { return next_offset - start_offset; }
    u64 remaining_size() const
    {
        if (is_complete())
            return 0;

        // An unbounded segment has all the bytes in the world left, and must not be allowed to wrap around to none.
        if (end_offset == NumericLimits<u64>::max())
            return NumericLimits<u64>::max();

        return end_offset - next_offset + 1;
    }
};

static bool response_has_non_identity_content_encoding(HTTP::HeaderList const& response_headers)
{
    auto content_encoding = response_headers.get("Content-Encoding"sv);
    return content_encoding.has_value() && !content_encoding->equals_ignoring_ascii_case("identity"sv);
}

// NB: An adopted response follows the download across intentional request stops and restarts.
class AdoptedResponseObserver : public RefCounted<AdoptedResponseObserver> {
    AK_ALLOC_WITH_KMALLOC;

public:
    explicit AdoptedResponseObserver(FileDownloader::ResponseFinished on_finish)
        : m_on_finish(move(on_finish))
    {
    }

    void set_timing_info(Requests::RequestTimingInfo const& timing) { m_timing_info = timing; }
    Requests::RequestTimingInfo const* timing_info() const { return m_timing_info.has_value() ? &*m_timing_info : nullptr; }

    void finish(u64 decoded_size, Requests::RequestTimingInfo const* timing,
        Optional<StringView> error)
    {
        NonnullRefPtr protect { *this };
        auto on_finish = move(m_on_finish);
        if (on_finish)
            on_finish(decoded_size, timing, error);
    }

private:
    FileDownloader::ResponseFinished m_on_finish;
    Optional<Requests::RequestTimingInfo> m_timing_info;
};

struct FileDownloader::ActiveDownload {
    AK_ALLOC_WITH_KMALLOC;

    ActiveDownload(IsPrivate is_private, BrowsingSession* private_session, NonnullOwnPtr<Core::File> file, LexicalPath temporary_destination)
        : request_session(is_private, private_session)
        , file(move(file))
        , temporary_destination(move(temporary_destination))
    {
        segments.empend();
    }

    explicit ActiveDownload(LexicalPath temporary_destination)
        : request_session(IsPrivate::No)
        , temporary_destination(move(temporary_destination))
    {
    }

    // A transfer can outlive its private windows. Keep the original network context for redirects and ranges.
    RefPtr<BrowsingSession> detached_session;
    UIRequestSession request_session;
    Vector<Segment> segments;
    RefPtr<AdoptedResponseObserver> response_observer;
    OwnPtr<Core::File> file;
    RefPtr<Core::Timer> stall_timer;
    FileDownloader::RedirectPolicy redirect_policy;
    FileDownloader::ResponseMetadataCallback response_metadata_callback;
    bool response_metadata_callback_invoked { false };

    // Segments share one file descriptor, so we track where it is currently positioned to avoid seeking when the
    // same segment writes twice in a row (which is every write for an unsegmented download). Empty means we do not
    // know where it is, and must seek before writing.
    Optional<u64> file_offset;

    LexicalPath temporary_destination;
    Core::ElapsedTimer progress_update_timer;
    Core::ElapsedTimer persist_timer;
    UnixDateTime created_time { UnixDateTime::now() };
    bool stopped { false };
    URL::URL effective_url;
    Optional<ManagedDownloadRequestContext> request_context;
    HTTPResponsePolicy response_policy { HTTPResponsePolicy::Default };
    Optional<DownloadRequestContext> page_context;

    RefPtr<Requests::Request> start_page_request(HTTP::HeaderList const& headers, u32 segment_index)
    {
        auto& context = page_context.value();
        context.set_current_url(effective_url);
        same_site_context = context.same_site_context();
        request_context->network_context = context.save();
        auto key = context.network_isolation_key();
        auto client = request_session.client(key);
        if (client.is_error())
            return {};
        auto include = credentials != RequestCredentials::Omit && context.may_include_credentials()
            ? request_context->include_credentials
            : HTTP::Cookie::IncludeCredentials::No;
        return client.value()->start_request("GET"sv, effective_url, same_site_context, headers, {}, HTTP::CacheMode::NoStore, include, Requests::RequestClient::TransferLease::No, segment_index, Requests::RequestClient::CacheMissNotification::No, 0, move(key));
    }

    WeakPtr<BrowsingSession> browsing_session;
    u32 redirect_count { 0 };
    bool can_issue_own_requests { false };
    // A browser-owned response may be transferred with either a streaming pipe
    // or a file-backed body. Keep the new owner paused until we can distinguish
    // those cases, otherwise a retained sniff prefix could be written twice.
    bool awaiting_browser_owned_body_classification { false };
    bool can_restart_from_zero { false };
    // The context of the request that started the download, so later requests send the same cookies.
    HTTP::Cookie::SameSiteContext same_site_context { HTTP::Cookie::SameSiteContext::same_site() };
    RequestCredentials credentials { RequestCredentials::Include };
    DownloadRangeSupport range_support;
    bool segmentation_abandoned { false };
    bool restored_from_disk { false };
    // Whether the user chose to replace a file at the destination.
    bool may_replace_destination { false };

    u8 restart_count { 0 };
    u64 last_request_generation { 0 };
    Optional<MonotonicTime> rate_sample_time;
    u64 rate_sample_downloaded_size { 0 };
};

Optional<AK::Duration> FileDownloader::Download::estimated_time_remaining() const
{
    if (!bytes_per_second.has_value() || *bytes_per_second == 0)
        return {};
    if (!total_size.has_value() || downloaded_size >= *total_size)
        return {};

    auto remaining_size = *total_size - downloaded_size;
    return AK::Duration::from_seconds(static_cast<i64>(remaining_size / *bytes_per_second));
}

Optional<double> FileDownloader::Download::progress() const
{
    if (!total_size.has_value() || *total_size == 0)
        return {};

    return static_cast<double>(min(downloaded_size, *total_size)) / static_cast<double>(*total_size);
}

FileDownloader::FileDownloader() = default;
FileDownloader::~FileDownloader() = default;

// The operating system checks a downloaded file before it is first opened, as long as the file carries the mark that
// browsers give their downloads.
static void mark_as_downloaded([[maybe_unused]] Core::File& file, [[maybe_unused]] LexicalPath const& path, [[maybe_unused]] IsPrivate is_private)
{
#if defined(AK_OS_MACOS)
    // The quarantine event of a web download stays in a system log after the file is gone, which a private download must
    // not leave behind.
    if (is_private == IsPrivate::No && mark_as_web_download(path.string()))
        return;

    // Without a quarantine event the system tells the user that we created the file, but it does check the file. These
    // are the quarantine flags of a download, and the time of the download in hexadecimal seconds.
    auto quarantine = ByteString::formatted("0083;{:08x};Ladybird;", UnixDateTime::now().seconds_since_epoch());
    if (::fsetxattr(file.fd(), "com.apple.quarantine", quarantine.characters(), quarantine.length(), 0, 0) < 0)
        dbgln("Unable to quarantine a download: {}", Error::from_errno(errno));
#elif defined(AK_OS_WINDOWS)
    if (auto result = mark_as_from_internet_zone(file); result.is_error())
        dbgln("Unable to mark a download as coming from the internet zone: {}", result.error());
#endif
}

static LexicalPath temporary_destination_for(LexicalPath const& destination, u64 download_id)
{
    auto suffix = ByteString::formatted(".{}.{}.download", download_id, generate_random_uuid());
    auto truncated_basename = Web::truncate_filename_to_byte_length(destination.basename(), Web::maximum_filename_byte_length - suffix.length());
    auto temporary_filename = ByteString::formatted("{}{}", truncated_basename, suffix);
    return LexicalPath::join(destination.dirname(), temporary_filename.view());
}

static constexpr u32 most_connections_we_are_willing_to_open = 16;

static NonnullRefPtr<HTTP::HeaderList> request_headers_for_download(Optional<ManagedDownloadRequestContext> const& context, URL::URL const& request_url)
{
    auto headers = context.has_value() ? HTTP::HeaderList::create(context->headers) : HTTP::HeaderList::create();
    if (!context.has_value())
        headers->set({ "User-Agent"sv, Web::default_user_agent });
    else if (context->referrer.has_value()) {
        auto referrer = Web::ReferrerPolicy::determine_requests_referrer(context->referrer, request_url, Web::ReferrerPolicy::DEFAULT_REFERRER_POLICY);
        if (referrer.has_value())
            headers->set({ "Referer"sv, referrer->serialize().to_byte_string() });
    }
    return headers;
}

static Optional<HTTP::NetworkIsolationKey> network_isolation_key_for_download(URL::URL const& url)
{
    if (!url.scheme().is_one_of("http"sv, "https"sv) || url.includes_credentials())
        return {};
    auto site = URL::Site::serialize_for_partitioning(url.origin());
    if (!site.has_value())
        return {};
    return HTTP::NetworkIsolationKey {
        .top_level_site = *site,
        .frame_site = *site,
        .is_subframe_document = false,
        .is_cross_site_main_frame_navigation = true,
        .has_cross_site_ancestor = false,
    };
}

static u32 maximum_allowed_download_connections()
{
    return min(
        Application::settings().config_variable_as_integer<u32>(ConfigVariableID::MaximumConnectionsPerDownload),
        most_connections_we_are_willing_to_open);
}

static String status_to_error_string(Optional<Requests::NetworkError> const& network_error, Optional<u32> response_code, Optional<String> const& reason_phrase)
{
    if (network_error.has_value())
        return MUST(String::formatted("Unable to download file: {}", Requests::network_error_to_string(*network_error)));

    VERIFY(response_code.has_value());
    if (reason_phrase.has_value())
        return MUST(String::formatted("Received error response code {} while downloading file: {}", *response_code, *reason_phrase));
    return MUST(String::formatted("Received error response code {} while downloading file", *response_code));
}

FileDownloader::DownloadSource::DownloadSource(BrowsingSession& session)
    : is_private(session.is_private())
    , private_session(is_private == IsPrivate::Yes ? &session : nullptr)
{
}

FileDownloader::DownloadSource::DownloadSource(IsPrivate privacy)
    : is_private(privacy)
    , private_session(is_private == IsPrivate::Yes ? Application::private_session_if_open() : nullptr)
{
}

u64 FileDownloader::download_file(DownloadSource const& source, URL::URL const& url, LexicalPath destination, MayReplaceDestination may_replace_destination, RedirectPolicy redirect_policy, DownloadAllocatedCallback on_allocated, Optional<ManagedDownloadRequestContext> request_context, ResponseMetadataCallback response_metadata_callback, HTTPResponsePolicy response_policy, StringView temporary_directory)
{
    HTTP::Cookie::SameSiteContext same_site_context { .status = HTTP::Cookie::SameSiteStatus::SameSite, .is_safe_method = true };
    // Queue jobs must retry through their owner to preserve destination and redirect checks.
    Optional<RetryRequest> retry;
    if (!redirect_policy && !response_metadata_callback && !on_allocated && temporary_directory.is_empty() && response_policy == HTTPResponsePolicy::Default)
        retry = RetryRequest { .same_site_context = same_site_context, .context = request_context, .may_replace_destination = may_replace_destination };
    auto download_id = start_download(source, url, move(destination), {}, may_replace_destination, move(retry), move(on_allocated), temporary_directory);
    auto* active = active_download(download_id);
    if (!active)
        return download_id;

    active->can_issue_own_requests = true;
    active->can_restart_from_zero = true;
    active->same_site_context = same_site_context;
    active->response_policy = response_policy;
    active->redirect_policy = move(redirect_policy);
    active->response_metadata_callback = move(response_metadata_callback);
    if (request_context.has_value()) {
        auto serialized_context = serialize_download_request_context(*request_context);
        if (serialized_context.is_error()) {
            m_retry_requests.remove(download_id);
            fail_download(download_id, MUST(String::formatted("Invalid download request context: {}", serialized_context.error())));
            return download_id;
        }
        auto* session = source.is_private == IsPrivate::Yes ? source.private_session.ptr() : &Application::default_session();
        if (!session) {
            m_retry_requests.remove(download_id);
            fail_download(download_id, "The browsing session for this download is no longer available"_string);
            return download_id;
        }
        active->request_context = move(request_context);
        active->browsing_session = *session;
    }
    start_download_request(download_id, url);

    return download_id;
}

void FileDownloader::start_download_request(u64 download_id, URL::URL const& url)
{
    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active)
        return;

    VERIFY(active->can_issue_own_requests);
    active->effective_url = url;

    // FIXME: What other request headers should be set? Perhaps we want to use exactly the same request headers used to
    //        originally fetch the image in WebContent.
    auto request_headers = request_headers_for_download(active->request_context, url);

    RefPtr<Requests::Request> request;
    if (active->page_context.has_value()) {
        request = active->start_page_request(*request_headers, 0u);
    } else if (active->request_context.has_value()) {
        auto* session = active->browsing_session.ptr();
        auto network_isolation_key = network_isolation_key_for_download(url);
        if (!session || !network_isolation_key.has_value()) {
            fail_download(download_id, "The browsing session or request site for this download is no longer available"_string);
            return;
        }
        auto site = network_isolation_key->top_level_site;
        auto instance = RequestServerManager::the().instance_for_site(*session, site);
        if (instance.is_error()) {
            fail_download(download_id, MUST(String::formatted("Unable to launch RequestServer: {}", instance.error())));
            return;
        }
        request = instance.value()->ui_client().start_request("GET"sv, url, active->same_site_context, *request_headers, {}, HTTP::CacheMode::NoStore, active->credentials == RequestCredentials::Omit ? HTTP::Cookie::IncludeCredentials::No : active->request_context->include_credentials, Requests::RequestClient::TransferLease::No, 0u, Requests::RequestClient::CacheMissNotification::No, 0, move(network_isolation_key));
    } else {
        auto client = active->request_session.client();
        if (client.is_error()) {
            fail_download(download_id, MUST(String::formatted("Unable to launch RequestServer: {}", client.error())));
            return;
        }
        request = client.value()->start_request("GET"sv, url, active->same_site_context, *request_headers, {}, HTTP::CacheMode::Default, active->credentials == RequestCredentials::Omit ? HTTP::Cookie::IncludeCredentials::No : HTTP::Cookie::IncludeCredentials::Yes, Requests::RequestClient::TransferLease::No, 0u);
    }
    if (!request) {
        fail_download(download_id, "Unable to start request to download file"_string);
        return;
    }

    attach_request_to_download(download_id, 0, request.release_nonnull());
}

void FileDownloader::retry_initial_download_request(u64 download_id)
{
    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active || active->segments.is_empty())
        return;
    auto retry_url = active->effective_url;

    auto& segment = active->segments[0];
    if (segment.next_offset > segment.start_offset && active->range_support.can_resume()) {
        // A validated range validator lets us continue exactly where the failed response stopped.
        start_segment_request(download_id, 0);
        return;
    }

    if (segment.next_offset > segment.start_offset) {
        // Without a usable validator, replaying a full GET at the current file offset would append
        // the whole object after the partial prefix. Truncate and restart while keeping the retry
        // budget already charged by retry_segment_request().
        if (active->file) {
            active->file_offset = {};
            if (auto result = active->file->truncate(0); result.is_error()) {
                fail_download(download_id, MUST(String::formatted("Unable to restart download: {}", result.error())));
                return;
            }
        }
        segment.start_offset = 0;
        segment.end_offset = NumericLimits<u64>::max();
        segment.next_offset = 0;
        segment.request_is_ranged = false;
        segment.response_validated = false;
        active->range_support = {};
        download->downloaded_size = 0;
        download->total_size = {};
        download->can_resume = false;
        forget_persisted_download(download_id);
        refresh_download_progress(*download, *active);
        persist_download_snapshot(download_id, PersistUrgency::Immediate);
    }

    start_download_request(download_id, retry_url);
}

void FileDownloader::follow_download_redirect(u64 download_id, HTTP::HeaderList const& response_headers)
{
    static constexpr u32 maximum_redirects = 20;

    auto* active = active_download(download_id);
    if (!active)
        return;

    auto location = response_headers.get("Location"sv);
    if (!location.has_value()) {
        fail_download(download_id, "Received a redirect response without a location while downloading file"_string);
        return;
    }

    if (++active->redirect_count > maximum_redirects) {
        fail_download(download_id, "Received too many redirects while downloading file"_string);
        return;
    }

    auto redirect_url = active->effective_url.complete_url(*location);
    if (!redirect_url.has_value() || (redirect_url->scheme() != "http"sv && redirect_url->scheme() != "https"sv)
        || (active->request_context.has_value() && redirect_url->includes_credentials())) {
        fail_download(download_id, "Received an invalid redirect location while downloading file"_string);
        return;
    }
    if (active->redirect_policy && !active->redirect_policy(*redirect_url)) {
        fail_download(download_id, "Download redirect was rejected by its redirect policy"_string);
        return;
    }

    if (active->credentials == RequestCredentials::SameOrigin && !redirect_url->origin().is_same_origin(active->effective_url.origin()))
        active->credentials = RequestCredentials::Omit;

    stop_segment_request(*active, 0);

    start_download_request(download_id, redirect_url.release_value());
}

u64 FileDownloader::adopt_download(BrowsingSession& session, URL::URL const& url, LexicalPath destination, Optional<u64> total_size, DownloadRequestContext context, int client_id, u64 request_id, int owner_id, MayIssueOwnRequests may_issue, Optional<RequestCredentials> credentials, ResponseFinished finished, MayReplaceDestination replace)
{
    ManagedDownloadRequestContext managed {
        .headers = { { "User-Agent"sv, Web::default_user_agent } },
        .include_credentials = context.may_include_credentials() ? HTTP::Cookie::IncludeCredentials::Yes : HTTP::Cookie::IncludeCredentials::No,
        .network_context = context.save(),
    };
    auto id = adopt_download(session, url, move(destination), total_size, context.same_site_context(), client_id, request_id, owner_id, may_issue, credentials, move(finished), replace, move(managed));
    if (auto* active = active_download(id))
        active->page_context = move(context);
    return id;
}

u64 FileDownloader::adopt_download(BrowsingSession& session, URL::URL const& url, LexicalPath destination, Optional<u64> total_size, HTTP::Cookie::SameSiteContext same_site_context, int request_server_client_id, u64 request_server_request_id, int owner_client_id, MayIssueOwnRequests may_issue_own_requests, Optional<RequestCredentials> retry_credentials, ResponseFinished on_response_finished, MayReplaceDestination may_replace_destination, Optional<ManagedDownloadRequestContext> request_context)
{
    ScopeGuard report_failure = [&] {
        if (on_response_finished)
            on_response_finished(0, nullptr,
                "Unable to adopt the download response"sv);
    };
    auto retry_request = retry_credentials.map([&](auto credentials) {
        return RetryRequest { .same_site_context = same_site_context, .context = request_context, .credentials = credentials, .may_replace_destination = may_replace_destination };
    });
    auto download_id = start_download(session, url, move(destination), total_size, may_replace_destination, move(retry_request));
    auto* active = active_download(download_id);
    if (!active)
        return download_id;

    active->effective_url = url;
    active->can_issue_own_requests = may_issue_own_requests == MayIssueOwnRequests::Yes;
    // Automatic retries (including 503) run on the active transfer before a manual retry ever reads RetryRequest.
    active->credentials = retry_credentials.value_or(RequestCredentials::Include);
    active->same_site_context = same_site_context;
    if (request_context.has_value()) {
        auto serialized_context = serialize_download_request_context(*request_context);
        if (serialized_context.is_error()) {
            m_retry_requests.remove(download_id);
            fail_download(download_id, MUST(String::formatted("Invalid download request context: {}", serialized_context.error())));
            return download_id;
        }
        if (!network_isolation_key_for_download(url).has_value()) {
            m_retry_requests.remove(download_id);
            fail_download(download_id, "A context-aware download requires a credential-free HTTP(S) URL"_string);
            return download_id;
        }
    }

    // The response lives in the RequestServer of its owner.
    RefPtr<Requests::Request> request;
    if (auto request_server = RequestServerManager::the().instance_for_client(owner_client_id); request_server && !request_server->is_retired() && request_server->session() == &session) {
        if (request_context.has_value()) {
            active->browsing_session = session;
            active->request_context = move(request_context);
        }
        request = request_server->ui_client().adopt_request(request_server_client_id, request_server_request_id, Requests::RequestClient::TransferLease::No, owner_client_id);
    }
    if (!request) {
        fail_download(download_id, "Unable to adopt request to download file"_string);
        return download_id;
    }

    attach_request_to_download(download_id, 0, request.release_nonnull(),
        move(on_response_finished));
    return download_id;
}

ErrorOr<u64> FileDownloader::adopt_browser_owned_download(RequestServerInstance& server, u64 original_request_id, LexicalPath destination, ManagedDownloadRequestContext request_context, HTTP::Cookie::SameSiteContext same_site_context, ReadonlyBytes native_body_prefix, ResponseFinished on_response_finished)
{
    if (server.is_retired() || server.session() != &Application::default_session())
        return Error::from_string_literal("The browser-owned download source is unavailable");
    if (same_site_context.status != HTTP::Cookie::SameSiteStatus::SameSite
        && same_site_context.status != HTTP::Cookie::SameSiteStatus::CrossSite)
        return Error::from_string_literal("The browser-owned download has an invalid SameSite context");
    if (native_body_prefix.size() > Web::Fetch::Infrastructure::MAX_SNIFF_BYTES)
        return Error::from_string_literal("The retained download response prefix exceeds the sniff limit");
    // Reuse the public validator/codec so this entry point and persisted contexts
    // enforce exactly the same header policy.
    TRY(serialize_download_request_context(request_context));

    auto metadata_result = server.ui_client().browser_navigation_metadata(original_request_id);
    if (metadata_result.is_error())
        return metadata_result.release_error();
    if (!metadata_result.value().has_value())
        return Error::from_string_literal("The browser-owned download response is no longer available");
    auto const& metadata = *metadata_result.value();
    if (!metadata.headers_ready || metadata.method != "GET"sv || !metadata.status_code.has_value())
        return Error::from_string_literal("The browser-owned response is not a ready GET response");
    if (metadata.url.scheme() != "http"sv && metadata.url.scheme() != "https"sv)
        return Error::from_string_literal("Only HTTP(S) responses can be attached as downloads");
    if (metadata.url.includes_credentials())
        return Error::from_string_literal("A URL containing credentials cannot be attached as a download");
    if (*metadata.status_code < 200 || *metadata.status_code >= 300 || *metadata.status_code == 204 || *metadata.status_code == 205
        || Web::Fetch::Infrastructure::is_redirect_status(*metadata.status_code))
        return Error::from_string_literal("This response status cannot be attached as a download");
    if (!network_isolation_key_for_download(metadata.url).has_value())
        return Error::from_string_literal("The download response has no usable request site");

    auto headers = HTTP::HeaderList::create(metadata.response_headers);
    Optional<u64> total_size;
    if (!response_has_non_identity_content_encoding(*headers)) {
        if (auto extracted_length = headers->extract_length(); extracted_length.has<u64>())
            total_size = extracted_length.get<u64>();
    }
    if (total_size.has_value() && native_body_prefix.size() > *total_size)
        return Error::from_string_literal("The retained download prefix exceeds the response size");

    auto download_id = start_download(IsPrivate::No, metadata.url, move(destination), total_size);
    auto* active = active_download(download_id);
    if (!active)
        return download_id;

    active->effective_url = metadata.url;
    active->request_context = move(request_context);
    active->same_site_context = same_site_context;
    active->browsing_session = *server.session();
    active->can_issue_own_requests = true;
    active->awaiting_browser_owned_body_classification = true;

    if (!native_body_prefix.is_empty()) {
        append_download_data(download_id, native_body_prefix);
        auto download = this->download(download_id);
        if (!download.has_value() || download->status != DownloadStatus::InProgress)
            return download_id;
    }

    auto& ui_client = server.ui_client();
    auto request = ui_client.adopt_request(ui_client.request_server_client_id(), original_request_id, Requests::RequestClient::TransferLease::Yes, ui_client.request_server_client_id());
    if (!request) {
        fail_download(download_id, "Unable to attach the browser-owned response to the download"_string);
        return Error::from_string_literal("Unable to attach the browser-owned response to the download");
    }

    // Install the response consumer before the synchronous broker retirement can dispatch more body events.
    auto request_for_lease = request;
    attach_request_to_download(download_id, 0, request.release_nonnull(), move(on_response_finished));
    auto* attached_download = active_download(download_id);
    if (!attached_download || attached_download->segments.is_empty() || !attached_download->segments[0].request
        || attached_download->segments[0].request.ptr() != request_for_lease.ptr()) {
        request_for_lease->release_transfer_lease();
        return Error::from_string_literal("The browser-owned download handoff changed before retirement");
    }
    auto attached_request_generation = attached_download->segments[0].request_generation;

    auto finished = ui_client.finish_browser_navigation_as_download(original_request_id);
    if (finished.is_error() || !finished.value()) {
        fail_download(download_id, "Unable to retire the browser-owned navigation as a download"_string);
        return Error::from_string_literal("Unable to retire the browser-owned navigation as a download");
    }

    // The synchronous acknowledgement may arrive while earlier transfer events
    // are still queued on this client. Dispatch only messages already sent on
    // this connection before checking the deferred headers or file-backed body.
    // The request remains held and paused, and every download lookup below is
    // refreshed because these callbacks can complete or stop the download.
    ui_client.dispatch_pending_messages();

    auto* current = active_download(download_id);
    if (!current || current->segments.is_empty() || !current->segments[0].request
        || current->segments[0].request.ptr() != request_for_lease.ptr()
        || current->segments[0].request_generation != attached_request_generation) {
        request_for_lease->release_transfer_lease();
        return Error::from_string_literal("The browser-owned download handoff changed while processing queued messages");
    }

    // The broker's transfer sends the response headers and any file-backed
    // body on this same client transport before its synchronous acknowledgement.
    // Headers handling deliberately left delivery paused, so it is now safe to
    // reject a nonempty stream prefix for a file-backed response before any of
    // that complete payload can be appended a second time.
    if (!native_body_prefix.is_empty() && request_for_lease->has_file_backed_response_body()) {
        request_for_lease->release_transfer_lease();
        fail_download(download_id, "A file-backed response cannot be attached with a retained stream prefix"_string);
        return Error::from_string_literal("A file-backed response cannot be attached with a retained stream prefix");
    }

    if (!current->segments[0].deferred_browser_owned_headers.has_value()) {
        request_for_lease->release_transfer_lease();
        fail_download(download_id, "The transferred response headers were unavailable to the download"_string);
        return Error::from_string_literal("The transferred response headers were unavailable to the download");
    }
    auto deferred_headers = current->segments[0].deferred_browser_owned_headers.release_value();
    auto request_generation = current->segments[0].request_generation;
    current->awaiting_browser_owned_body_classification = false;
    request_for_lease->release_transfer_lease();

    // Process the actual transferred head only after the synchronous handoff
    // has delivered any file-backed-body notification. This keeps the usual
    // range/redirect/header logic intact while ensuring it cannot resume a
    // body before the prefix compatibility check above.
    auto response_headers = HTTP::HeaderList::create(move(deferred_headers.headers));
    handle_segment_headers(download_id, 0, request_generation,
        *response_headers, deferred_headers.response_code, deferred_headers.reason_phrase, deferred_headers.cache_state);
    return download_id;
}

void FileDownloader::attach_request_to_download(u64 download_id, size_t segment_index, NonnullRefPtr<Requests::Request> request,
    ResponseFinished on_response_finished)
{
    auto* active = active_download(download_id);
    if (!active || segment_index >= active->segments.size()) {
        if (on_response_finished)
            on_response_finished(
                0, nullptr, "Download was stopped before adopting its response"sv);
        return;
    }
    RefPtr<AdoptedResponseObserver> observer;
    if (on_response_finished) {
        observer = adopt_ref(*new AdoptedResponseObserver(move(on_response_finished)));
        active->response_observer = observer;
    }

    auto& segment = active->segments[segment_index];
    auto request_generation = ++active->last_request_generation;
    segment.request_generation = request_generation;
    segment.request = request;
    segment.response_validated = false;
    segment.last_activity = MonotonicTime::now();

    // Response data does not arrive in lockstep with response headers - it comes over its own pipe, which can be
    // ready before the headers message has been dispatched. Hold the body back until the response has been checked
    // over, so redirects and rejected ranges cannot write bytes that belong to a response we are about to discard.
    request->set_body_delivery_paused(true);

    request->set_unbuffered_request_callbacks(
        [this, download_id, segment_index, request_generation](NonnullRefPtr<HTTP::HeaderList> response_headers, Optional<u32> response_code, Optional<String> const& reason_phrase, Requests::CacheState cache_state) {
            if (auto* active = active_download(download_id); active && active->awaiting_browser_owned_body_classification
                && segment_index < active->segments.size() && active->segments[segment_index].request_generation == request_generation) {
                active->segments[segment_index].deferred_browser_owned_headers.emplace(DeferredResponseHeaders {
                    response_headers->headers(), response_code, reason_phrase, cache_state });
                return;
            }
            handle_segment_headers(download_id, segment_index, request_generation, *response_headers, response_code, reason_phrase, cache_state);
        },
        [this, download_id, segment_index, request_generation](Requests::ResponseData data) {
            append_segment_data(download_id, segment_index, data.bytes(), request_generation);
        },
        [](Core::ImmutableBytes) {
        },
        [this, download_id, segment_index, request_generation, observer](u64 delivered_size, Requests::RequestTimingInfo const& timing_info, Optional<Requests::NetworkError> network_error) {
            if (observer) {
                auto* active = active_download(download_id);
                // NB: Offsets from a replacement or split request do not share the original fetch's start time.
                if (active && active->segments.size() == 1 && segment_index == 0
                    && active->segments[0].request_generation == request_generation
                    && !active->segments[0].request_is_ranged)
                    observer->set_timing_info(timing_info);
            }
            handle_segment_finished(download_id, segment_index, request_generation, delivered_size, network_error);
        });
}

void FileDownloader::handle_segment_headers(u64 download_id, size_t segment_index, u64 request_generation, HTTP::HeaderList const& response_headers, Optional<u32> response_code, Optional<String> const& reason_phrase, Requests::CacheState cache_state)
{
    auto* download = mutable_download_or_null(download_id);
    if (!download || download->status != DownloadStatus::InProgress)
        return;

    auto* active = active_download(download_id);
    if (!active || active->stopped || segment_index >= active->segments.size())
        return;

    if (active->segments[segment_index].request_generation != request_generation)
        return;

    active->segments[segment_index].last_activity = MonotonicTime::now();

    auto is_ranged = active->segments[segment_index].request_is_ranged;

    if (active->can_issue_own_requests && !is_ranged && response_code.has_value() && Web::Fetch::Infrastructure::is_redirect_status(*response_code)) {
        follow_download_redirect(download_id, response_headers);
        return;
    }

    auto policy = is_ranged ? HTTPResponsePolicy::Default : active->response_policy;
    if (response_code.has_value() && policy != HTTPResponsePolicy::AllowErrors
        && (*response_code >= 400 || (policy == HTTPResponsePolicy::RequireContent && (*response_code == 204 || *response_code == 205)))) {
        if (is_ranged && *response_code == 416) {
            restart_download_from_zero(download_id, "The file on the server changed while it was being downloaded"_string);
            return;
        }

        if (policy == HTTPResponsePolicy::Default && active->can_issue_own_requests && response_is_rate_limited(response_code)) {
            handle_rate_limited_segment(download_id, segment_index, response_headers);
            return;
        }

        if (is_ranged) {
            auto is_worth_retrying = *response_code == 408 || *response_code >= 500;
            if (is_worth_retrying && retry_segment_request(download_id, segment_index))
                return;

            abandon_segmentation(download_id);
            return;
        }

        if ((*response_code == 408 || *response_code >= 500) && active->request_context.has_value() && active->request_context->retry_delay_ms > 0 && retry_segment_request(download_id, segment_index))
            return;
        download->http_error_status = response_code;
        fail_download(download_id, status_to_error_string({}, response_code, reason_phrase));
        return;
    }

    download->is_waiting_to_retry = false;

    if (active->can_issue_own_requests
        && !active->restored_from_disk
        && !is_ranged
        && response_code.has_value()
        && *response_code >= 200 && *response_code < 300
        && active->segments[segment_index].next_offset == 0
        && download->downloaded_size == 0
        && !active->response_metadata_callback_invoked
        && active->response_metadata_callback) {
        active->response_metadata_callback_invoked = true;
        auto callback = move(active->response_metadata_callback);
        auto response_url = active->effective_url;
        auto resolved_destination = callback(response_url, response_headers);
        if (resolved_destination.is_error()) {
            fail_download(download_id, MUST(String::formatted("Unable to apply response download metadata: {}", resolved_destination.error())));
            return;
        }

        // The callback may cancel or otherwise change the transfer. Do not retain references across it.
        download = mutable_download_or_null(download_id);
        active = active_download(download_id);
        if (!download || download->status != DownloadStatus::InProgress || !active || active->stopped || segment_index >= active->segments.size())
            return;
        auto& current_segment = active->segments[segment_index];
        if (current_segment.request_generation != request_generation || current_segment.next_offset != 0 || download->downloaded_size != 0)
            return;

        auto destination = resolved_destination.release_value();
        if (destination.has_value() && destination->string() != download->destination.string()) {
            download->destination = destination.release_value();
            active->may_replace_destination = false;
            persist_download_snapshot(download_id, PersistUrgency::Immediate);
        }
    }

    if (is_ranged) {
        if (validate_range_response(download_id, segment_index, response_headers, response_code)) {
            auto& current_segment = active->segments[segment_index];
            current_segment.response_validated = true;
            current_segment.request->resume_body_delivery();
            maybe_redistribute_segments(download_id);
        }
        return;
    }

    if (auto type = Web::Fetch::Infrastructure::extract_mime_type(response_headers); type.has_value())
        download->mime_type = type->essence();
    if (!active->effective_url.equals(download->url))
        download->redirected_url = active->effective_url.serialize();

    if (active->request_context.has_value() && response_has_non_identity_content_encoding(response_headers)) {
        // Content-Length describes encoded bytes while Request delivers decoded
        // body bytes. Completion below supplies the authoritative decoded size.
        download->total_size = {};
    } else if (auto extracted_length = response_headers.extract_length(); extracted_length.has<u64>()) {
        download->total_size = extracted_length.get<u64>();
    }

    if (!active->can_issue_own_requests || active->credentials != RequestCredentials::Include) {
        auto& current_segment = active->segments[segment_index];
        current_segment.response_validated = true;
        if (!active->awaiting_browser_owned_body_classification)
            current_segment.request->resume_body_delivery();
        notify_download_updated(*download);
        return;
    }

    auto range_support = evaluate_range_support(response_headers, response_code, cache_state);

    // Splitting without validators is opt-in; resumption still needs an If-Range validator.
    auto may_use_range_support = range_support.validator.is_usable()
        || Application::settings().config_variable_as_bool(ConfigVariableID::SplitDownloadsWithoutValidators);

    if (range_support.supports_ranges && may_use_range_support) {
        active->range_support = move(range_support);
        download->can_resume = !download->is_detached && download->temporary_directory.is_empty() && active->range_support.can_resume();

        maybe_split_download(download_id);
        persist_download_snapshot(download_id, PersistUrgency::Immediate);
    }

    // Splitting can reallocate the segment list or fail the download, so re-resolve afterwards.
    if (download->status != DownloadStatus::InProgress)
        return;

    if (auto& current_segment = active->segments[segment_index]; current_segment.request) {
        current_segment.response_validated = true;
        if (!active->awaiting_browser_owned_body_classification)
            current_segment.request->resume_body_delivery();
    }
    notify_download_updated(*download);
}

bool FileDownloader::validate_range_response(u64 download_id, size_t segment_index, HTTP::HeaderList const& response_headers, Optional<u32> response_code)
{
    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active || segment_index >= active->segments.size())
        return false;

    auto const& segment = active->segments[segment_index];

    if (response_code != 206u) {
        abandon_segmentation(download_id);
        return false;
    }

    auto content_range = response_headers.extract_content_range_values();
    if (!content_range.has<HTTP::HeaderList::ContentRangeValues>()) {
        abandon_segmentation(download_id);
        return false;
    }

    // Never trust the offsets the server reports over the ones we asked for - we always write where we meant to. All
    // we do here is confirm that what is about to arrive is what we asked for.
    auto values = content_range.get<HTTP::HeaderList::ContentRangeValues>();
    if (!Web::Downloads::range_matches(segment.next_offset, segment.end_offset, values.first_byte_pos, values.last_byte_pos,
            download->total_size.value_or(0), values.complete_length.value_or(0), download->total_size.has_value() && values.complete_length.has_value())) {
        abandon_segmentation(download_id);
        return false;
    }

    auto validator = evaluate_range_support(response_headers, response_code, Requests::CacheState::NotCached).validator;
    if (!active->range_support.validator.matches(validator)) {
        abandon_segmentation(download_id);
        return false;
    }

    return true;
}

void FileDownloader::handle_segment_finished(u64 download_id, size_t segment_index, u64 request_generation, u64 delivered_size, Optional<Requests::NetworkError> const& network_error)
{
    auto* download = mutable_download_or_null(download_id);
    if (!download || download->status != DownloadStatus::InProgress)
        return;

    auto* active = active_download(download_id);
    if (!active || active->stopped || segment_index >= active->segments.size())
        return;

    if (active->segments[segment_index].request_generation != request_generation)
        return;

    auto is_segmented = active->segments.size() > 1 || active->segments[segment_index].request_is_ranged;
    active->segments[segment_index].request = nullptr;

    if (!is_segmented) {
        download->total_size = delivered_size;

        if (network_error.has_value() && active->request_context.has_value() && active->request_context->retry_delay_ms > 0 && retry_segment_request(download_id, segment_index))
            return;
        if (network_error.has_value())
            fail_download(download_id, status_to_error_string(network_error, {}, {}));
        else
            finish_download(download_id);

        return;
    }

    if (network_error.has_value() || !active->segments[segment_index].is_complete()) {
        if (retry_segment_request(download_id, segment_index))
            return;

        abandon_segmentation(download_id);
        return;
    }

    refresh_download_progress(*download, *active);
    persist_download_snapshot(download_id, PersistUrgency::Immediate);
    notify_download_updated(*download);

    maybe_finish_download(download_id);
}

void FileDownloader::maybe_finish_download(u64 download_id)
{
    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active)
        return;

    for (auto const& segment : active->segments) {
        if (!segment.is_complete())
            return;
    }

    finish_download(download_id);
}

void FileDownloader::maybe_split_download(u64 download_id)
{
    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active)
        return;

    if (active->segmentation_abandoned || active->segments.size() != 1 || !download->total_size.has_value())
        return;

    DownloadSegmentationParameters parameters;
    parameters.maximum_connections = maximum_allowed_download_connections();

    auto plan = plan_download_segments(*download->total_size, active->segments[0].next_offset, parameters);
    if (plan.is_empty())
        return;

    if (active->file)
        (void)active->file->truncate(*download->total_size);

    active->segments[0].start_offset = plan[0].start_offset;
    active->segments[0].end_offset = plan[0].end_offset;

    for (size_t i = 1; i < plan.size(); ++i) {
        active->segments.empend();

        auto& segment = active->segments.last();
        segment.start_offset = plan[i].start_offset;
        segment.end_offset = plan[i].end_offset;
        segment.next_offset = plan[i].start_offset;
    }

    for (size_t i = 1; i < plan.size(); ++i)
        start_segment_request(download_id, i);

    start_stall_watchdog(download_id);
    refresh_download_progress(*download, *active);
}

void FileDownloader::start_segment_request(u64 download_id, size_t segment_index)
{
    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || download->status != DownloadStatus::InProgress || !active || active->stopped)
        return;
    if (segment_index >= active->segments.size())
        return;

    VERIFY(active->can_issue_own_requests);

    auto& segment = active->segments[segment_index];
    if (segment.is_complete())
        return;

    auto request_headers = request_headers_for_download(active->request_context, active->effective_url);
    auto range = segment.end_offset == NumericLimits<u64>::max()
        ? ByteString::formatted("bytes={}-", segment.next_offset)
        : ByteString::formatted("bytes={}-{}", segment.next_offset, segment.end_offset);
    request_headers->set({ "Range"sv, move(range) });

    if (auto if_range = active->range_support.validator.if_range_value(); if_range.has_value())
        request_headers->set({ "If-Range"sv, if_range->to_byte_string() });

    segment.request_is_ranged = true;

    RefPtr<Requests::Request> request;
    if (active->page_context.has_value()) {
        request = active->start_page_request(*request_headers, static_cast<u32>(segment_index));
    } else if (active->request_context.has_value()) {
        auto* session = active->browsing_session.ptr();
        auto network_isolation_key = network_isolation_key_for_download(active->effective_url);
        if (!session || !network_isolation_key.has_value()) {
            fail_download(download_id, "The browsing session or request site for this download is no longer available"_string);
            return;
        }
        auto site = network_isolation_key->top_level_site;
        auto instance = RequestServerManager::the().instance_for_site(*session, site);
        if (instance.is_error()) {
            fail_download(download_id, MUST(String::formatted("Unable to launch RequestServer: {}", instance.error())));
            return;
        }
        request = instance.value()->ui_client().start_request("GET"sv, active->effective_url, active->same_site_context, *request_headers, {}, HTTP::CacheMode::NoStore, active->credentials == RequestCredentials::Omit ? HTTP::Cookie::IncludeCredentials::No : active->request_context->include_credentials, Requests::RequestClient::TransferLease::No, static_cast<u32>(segment_index), Requests::RequestClient::CacheMissNotification::No, 0, move(network_isolation_key));
    } else {
        auto client = active->request_session.client();
        if (client.is_error()) {
            fail_download(download_id, MUST(String::formatted("Unable to launch RequestServer: {}", client.error())));
            return;
        }
        request = client.value()->start_request("GET"sv, active->effective_url, active->same_site_context, *request_headers, {}, HTTP::CacheMode::NoStore, HTTP::Cookie::IncludeCredentials::Yes, Requests::RequestClient::TransferLease::No, static_cast<u32>(segment_index));
    }
    if (!request) {
        fail_download(download_id, "Unable to start request to download file"_string);
        return;
    }

    attach_request_to_download(download_id, segment_index, request.release_nonnull());
    refresh_download_progress(*download, *active);
}

void FileDownloader::maybe_redistribute_segments(u64 download_id)
{
    static constexpr u64 minimum_size_to_steal = 2 * DownloadSegmentationParameters {}.minimum_segment_size;

    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || download->status != DownloadStatus::InProgress || !active || active->stopped)
        return;
    if (active->segmentation_abandoned || active->segments.size() < 2 || !active->can_issue_own_requests)
        return;
    if (!active->range_support.supports_ranges)
        return;

    // A delayed retry still owns its connection slot when it wakes up.
    size_t occupied_slots = 0;
    for (auto const& segment : active->segments) {
        if (!segment.is_complete() && (segment.request || segment.retry_timer))
            ++occupied_slots;
    }
    if (occupied_slots >= maximum_allowed_download_connections())
        return;

    Optional<size_t> donor_index;
    u64 donor_remaining = 0;

    for (size_t i = 0; i < active->segments.size(); ++i) {
        auto const& segment = active->segments[i];
        if (segment.is_complete() || segment.end_offset == NumericLimits<u64>::max())
            continue;

        // Split work that is already streaming. Pending retries must finish their backoff first.
        if (!segment.request || !segment.response_validated)
            continue;

        if (segment.remaining_size() > donor_remaining) {
            donor_remaining = segment.remaining_size();
            donor_index = i;
        }
    }

    if (!donor_index.has_value() || donor_remaining < minimum_size_to_steal)
        return;

    auto stolen_start = active->segments[*donor_index].next_offset + (donor_remaining - donor_remaining / 2);
    auto stolen_end = active->segments[*donor_index].end_offset;
    active->segments[*donor_index].end_offset = stolen_start - 1;

    active->segments.empend();

    auto& stolen = active->segments.last();
    stolen.start_offset = stolen_start;
    stolen.end_offset = stolen_end;
    stolen.next_offset = stolen_start;

    start_segment_request(download_id, active->segments.size() - 1);
    persist_download_snapshot(download_id, PersistUrgency::Immediate);
}

void FileDownloader::start_stall_watchdog(u64 download_id)
{
    static constexpr int stall_check_interval_ms = 1000;

    auto* active = active_download(download_id);
    if (!active)
        return;

    if (!active->stall_timer) {
        active->stall_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(stall_check_interval_ms), [this, download_id] {
            check_for_stalled_segments(download_id);
        });
    }

    active->stall_timer->start();
}

void FileDownloader::check_for_stalled_segments(u64 download_id)
{
    static constexpr auto stalled_connection_timeout = AK::Duration::from_seconds(5);
    static constexpr u8 maximum_stall_restarts = 4;

    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active)
        return;

    if (download->status != DownloadStatus::InProgress || active->stopped || active->segments.size() <= 1) {
        // Keep the timer alive when stopping from inside its callback.
        active->stall_timer->stop();
        return;
    }

    if (!Application::settings().config_variable_as_bool(ConfigVariableID::RestartStalledConnections))
        return;

    auto now = MonotonicTime::now();

    for (size_t segment_index = 0; segment_index < active->segments.size(); ++segment_index) {
        auto& segment = active->segments[segment_index];

        if (segment.is_complete() || !segment.request)
            continue;
        if (now - segment.last_activity < stalled_connection_timeout)
            continue;

        if (segment.stall_restart_count >= maximum_stall_restarts) {
            fail_or_pause_download(download_id, "The download stalled and could not be revived"_string);
            return;
        }

        restart_stalled_segment(download_id, segment_index);

        download = mutable_download_or_null(download_id);
        active = active_download(download_id);
        if (!download || download->status != DownloadStatus::InProgress || !active)
            return;
    }
}

void FileDownloader::restart_stalled_segment(u64 download_id, size_t segment_index)
{
    auto* active = active_download(download_id);
    if (!active || segment_index >= active->segments.size())
        return;

    auto& segment = active->segments[segment_index];

    auto delay_seconds = segment.stall_restart_count == 0 ? 0 : 1 << (segment.stall_restart_count - 1);
    ++segment.stall_restart_count;

    stop_segment_request(*active, segment_index);
    segment.last_activity = MonotonicTime::now();

    if (delay_seconds == 0) {
        start_segment_request(download_id, segment_index);
        return;
    }

    segment.retry_timer = Core::Timer::create_single_shot(AK::Duration::from_seconds(delay_seconds), [this, download_id, segment_index] {
        auto* active = active_download(download_id);
        if (!active || active->stopped || segment_index >= active->segments.size())
            return;

        active->segments[segment_index].retry_timer = nullptr;
        start_segment_request(download_id, segment_index);
    });
    segment.retry_timer->start();
}

bool FileDownloader::retry_segment_request(u64 download_id, size_t segment_index, AK::Duration delay)
{
    auto* active = active_download(download_id);
    if (!active || segment_index >= active->segments.size())
        return false;

    auto& segment = active->segments[segment_index];
    if (segment.is_complete())
        return false;
    auto maximum_retries = active->request_context.has_value() ? active->request_context->maximum_retries : 5;
    if (++segment.retry_count > maximum_retries)
        return false;

    if (delay.is_zero() && active->request_context.has_value())
        delay = AK::Duration::from_milliseconds(Web::Downloads::retry_backoff_ms(active->request_context->retry_delay_ms, segment.retry_count - 1));

    stop_segment_request(*active, segment_index);

    auto is_initial_request = segment_index == 0 && !segment.request_is_ranged;

    if (delay.is_zero()) {
        if (is_initial_request)
            retry_initial_download_request(download_id);
        else
            start_segment_request(download_id, segment_index);

        return true;
    }

    segment.retry_timer = Core::Timer::create_single_shot(delay, [this, download_id, segment_index, is_initial_request] {
        auto* active = active_download(download_id);
        if (!active || active->stopped || segment_index >= active->segments.size())
            return;

        active->segments[segment_index].retry_timer = nullptr;

        if (is_initial_request)
            retry_initial_download_request(download_id);
        else
            start_segment_request(download_id, segment_index);
    });
    segment.retry_timer->start();

    return true;
}

void FileDownloader::handle_rate_limited_segment(u64 download_id, size_t segment_index, HTTP::HeaderList const& response_headers)
{
    static constexpr auto maximum_retry_delay = AK::Duration::from_seconds(60);

    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active || segment_index >= active->segments.size())
        return;

    active->segmentation_abandoned = true;

    if (active->segments.size() > 1) {
        abandon_segmentation(download_id);
        return;
    }

    auto delay = parse_retry_after(response_headers).value_or_lazy_evaluated([&] {
        auto base_delay_ms = active->request_context.has_value() && active->request_context->retry_delay_ms > 0
            ? active->request_context->retry_delay_ms
            : 1000u;
        return AK::Duration::from_milliseconds(Web::Downloads::retry_backoff_ms(base_delay_ms, active->segments[segment_index].retry_count));
    });
    delay = min(delay, maximum_retry_delay);

    if (!retry_segment_request(download_id, segment_index, delay)) {
        fail_download(download_id, "The server is refusing further requests for this file"_string);
        return;
    }

    download->is_waiting_to_retry = true;
    download->bytes_per_second = {};
    active->rate_sample_time = {};

    refresh_download_progress(*download, *active);
    notify_download_updated(*download);
}

void FileDownloader::abandon_segmentation(u64 download_id)
{
    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active || active->segments.is_empty())
        return;

    active->segmentation_abandoned = true;
    active->range_support = {};
    download->can_resume = false;
    forget_persisted_download(download_id);

    auto& first_segment = active->segments[0];
    if (first_segment.request && !first_segment.request_is_ranged) {
        for (size_t i = active->segments.size(); i > 1; --i)
            stop_segment_request(*active, i - 1);

        active->segments.shrink(1);
        active->segments[0].end_offset = download->total_size.has_value()
            ? *download->total_size - 1
            : NumericLimits<u64>::max();

        refresh_download_progress(*download, *active);
        notify_download_updated(*download);
        return;
    }

    restart_download_from_zero(download_id, "The server would not serve the rest of this file"_string);
}

void FileDownloader::restart_download_from_zero(u64 download_id, String reason_if_exhausted)
{
    static constexpr u8 maximum_download_restarts = 1;

    auto* download = mutable_download_or_null(download_id);
    auto* active = active_download(download_id);
    if (!download || !active)
        return;

    if (!active->can_restart_from_zero) {
        fail_download(download_id, move(reason_if_exhausted));
        return;
    }

    if (++active->restart_count > maximum_download_restarts) {
        fail_download(download_id, move(reason_if_exhausted));
        return;
    }

    for (size_t i = active->segments.size(); i > 0; --i)
        stop_segment_request(*active, i - 1);

    active->segments.clear();
    active->segments.empend();
    active->range_support = {};

    download->can_resume = false;
    download->total_size = {};
    forget_persisted_download(download_id);

    if (active->file) {
        // Truncating leaves the descriptor wherever it was, so the next write has to seek rather than trust where it
        // thinks it is.
        active->file_offset = {};

        if (auto result = active->file->truncate(0); result.is_error()) {
            download->failed_to_save = true;
            fail_download(download_id, MUST(String::formatted("Unable to save downloaded file: {}", result.error())));
            return;
        }
    }

    refresh_download_progress(*download, *active);
    start_download_request(download_id, active->effective_url);
}

u64 FileDownloader::start_download(DownloadSource const& source, URL::URL const& url, LexicalPath destination, Optional<u64> total_size, MayReplaceDestination may_replace_destination, Optional<RetryRequest> retry_request, DownloadAllocatedCallback on_allocated, StringView temporary_directory)
{
    auto const& [is_private, private_session] = source;
    auto download_id = m_next_download_id++;
    if (on_allocated)
        on_allocated(download_id);

    m_downloads.append(Download {
        .id = download_id,
        .is_private = is_private,
        .private_session_id = private_session ? Optional<u64> { private_session->id() } : OptionalNone {},
        .url = url,
        .destination = move(destination),
        .temporary_directory = temporary_directory,
        .total_size = total_size,
        .error = {},
        .is_detached = private_session && private_session->browsing_has_ended(),
        .bytes_per_second = {},
        .created_time = UnixDateTime::now(),
    });
    auto& download = m_downloads.last();
    if (!download.is_detached && retry_request.has_value() && url.scheme().is_one_of("http"sv, "https"sv)) {
        if (private_session)
            retry_request->private_session = private_session->make_weak_ptr();
        m_retry_requests.set(download_id, retry_request.release_value());
    }

    if (!download.is_detached)
        notify_download_added(download);

    if (auto* active = create_active_download(download, may_replace_destination, private_session.ptr()); active && download.is_detached) {
        active->detached_session = private_session;
        notify_detached_downloads_changed();
    }
    return download_id;
}

FileDownloader::ActiveDownload* FileDownloader::create_active_download(Download const& download, MayReplaceDestination may_replace_destination, BrowsingSession* private_session)
{
    auto download_id = download.id;
    auto temporary_destination = temporary_destination_for(download.destination, download_id);
    if (!download.temporary_directory.is_empty())
        temporary_destination = LexicalPath::join(download.temporary_directory, temporary_destination.basename());
    auto file_or_error = Core::File::open(temporary_destination.string(), Core::File::OpenMode::ReadWrite | Core::File::OpenMode::MustBeNew);
    if (file_or_error.is_error()) {
        if (auto* failed = mutable_download_or_null(download_id))
            failed->failed_to_save = true;
        fail_download(download_id, MUST(String::formatted("Unable to save downloaded file: {}", file_or_error.error())));
        return nullptr;
    }
    auto file = file_or_error.release_value();
    mark_as_downloaded(*file, temporary_destination, download.is_private);

    auto active = make<ActiveDownload>(download.is_private, private_session, move(file), temporary_destination);
    active->may_replace_destination = may_replace_destination == MayReplaceDestination::Yes;
    m_active_downloads.set(download_id, move(active));

    // NB: Reading a folder such as the user's downloads folder can make the system ask the user for permission. The
    //     user has just saved a file to this folder, so this is when to look for what earlier downloads left in it,
    //     rather than when the browser starts.
    if (m_download_store)
        remove_orphaned_temporary_files_once(temporary_destination.dirname());

    return active_download(download_id);
}

void FileDownloader::add_pending_download(u64 id, PendingDownload pending)
{
    auto is_private = pending.session->is_private();
    m_pending_downloads.set(id, move(pending));
    if (is_private == IsPrivate::Yes)
        notify_detached_downloads_changed();
}

Optional<FileDownloader::PendingDownload> FileDownloader::pending_download(u64 id) const
{
    if (auto pending = m_pending_downloads.get(id); pending.has_value())
        return *pending;
    return {};
}

void FileDownloader::finish_pending_download(u64 id)
{
    auto pending = m_pending_downloads.take(id);
    if (pending.has_value() && pending->session->is_private() == IsPrivate::Yes)
        notify_detached_downloads_changed();
}

u64 FileDownloader::add_failed_download(DownloadSource const& source, URL::URL const& url, LexicalPath destination, String error)
{
    auto const& [is_private, private_session] = source;
    auto download_id = m_next_download_id++;

    m_downloads.append(Download {
        .id = download_id,
        .is_private = is_private,
        .private_session_id = private_session ? Optional<u64> { private_session->id() } : OptionalNone {},
        .url = url,
        .destination = move(destination),
        .total_size = {},
        .error = {},
        .is_detached = private_session && private_session->browsing_has_ended(),
        .bytes_per_second = {},
        .created_time = UnixDateTime::now(),
    });
    if (auto const& download = m_downloads.last(); !download.is_detached)
        notify_download_added(download);
    fail_download(download_id, move(error));

    return download_id;
}

bool FileDownloader::has_active_downloads() const
{
    if (has_detached_downloads())
        return true;
    for (auto const& download : m_downloads) {
        if (download.status == DownloadStatus::InProgress)
            return true;
    }

    return false;
}

bool FileDownloader::has_detached_downloads() const
{
    for (auto const& [_, pending] : m_pending_downloads) {
        if (pending.session->is_private() == IsPrivate::Yes)
            return true;
    }
    return any_of(m_downloads, [](auto const& download) { return download.is_detached && download.status == DownloadStatus::InProgress; });
}

bool FileDownloader::has_unresumable_downloads() const
{
    if (has_detached_downloads())
        return true;
    for (auto const& download : m_downloads) {
        if (download.status == DownloadStatus::InProgress && !download.can_resume_after_quit())
            return true;
    }

    return false;
}

void FileDownloader::append_download_data(u64 id, ReadonlyBytes bytes)
{
    append_segment_data(id, 0, bytes);
}

void FileDownloader::append_segment_data(u64 id, size_t segment_index, ReadonlyBytes bytes, Optional<u64> request_generation)
{
    constexpr i64 progress_update_interval_ms = 100;

    auto* download = mutable_download_or_null(id);
    if (!download || download->status != DownloadStatus::InProgress)
        return;

    auto* active = active_download(id);
    if (!active || active->stopped || segment_index >= active->segments.size())
        return;

    auto& segment = active->segments[segment_index];
    if (request_generation.has_value() && segment.request_generation != *request_generation)
        return;

    segment.last_activity = MonotonicTime::now();
    segment.stall_restart_count = 0;

    if (bytes.size() > segment.remaining_size())
        bytes = bytes.trim(segment.remaining_size());
    if (bytes.is_empty())
        return;

    if (auto result = write_segment_data(*active, segment, bytes); result.is_error()) {
        download->failed_to_save = true;
        fail_or_pause_download(id, MUST(String::formatted("Unable to save downloaded file: {}", result.error())));
        return;
    }

    refresh_download_progress(*download, *active);

    if (segment.is_complete()) {
        stop_segment_request(*active, segment_index);
        maybe_redistribute_segments(id);

        download = mutable_download_or_null(id);
        active = active_download(id);
        if (!download || download->status != DownloadStatus::InProgress || !active)
            return;

        refresh_download_progress(*download, *active);

        notify_download_updated(*download);
        maybe_finish_download(id);
        return;
    }

    if (active->progress_update_timer.is_valid() && active->progress_update_timer.elapsed_milliseconds() < progress_update_interval_ms)
        return;

    active->progress_update_timer.start();
    sample_download_rate(*download, *active);
    persist_download_snapshot(id, PersistUrgency::Throttled);
    notify_download_updated(*download);
}

ErrorOr<void> FileDownloader::write_segment_data(ActiveDownload& active, Segment& segment, ReadonlyBytes bytes)
{
    VERIFY(active.file);

    if (active.file_offset != segment.next_offset) {
        active.file_offset = {};
        TRY(active.file->seek(static_cast<i64>(segment.next_offset), SeekMode::SetPosition));
        active.file_offset = segment.next_offset;
    }

    // If the write fails part way through we have no idea how much of it landed, so the position is only known again
    // once it has succeeded outright.
    active.file_offset = {};
    TRY(active.file->write_until_depleted(bytes));

    segment.next_offset += bytes.size();
    active.file_offset = segment.next_offset;

    return {};
}

void FileDownloader::sample_download_rate(Download& download, ActiveDownload& active)
{
    static constexpr auto rate_sample_interval = AK::Duration::from_milliseconds(500);
    static constexpr double rate_sample_weight = 0.3;

    auto now = MonotonicTime::now();

    if (!active.rate_sample_time.has_value()) {
        active.rate_sample_time = now;
        active.rate_sample_downloaded_size = download.downloaded_size;
        return;
    }

    auto elapsed = now - *active.rate_sample_time;
    if (elapsed < rate_sample_interval)
        return;

    auto downloaded_since_sample = download.downloaded_size > active.rate_sample_downloaded_size
        ? download.downloaded_size - active.rate_sample_downloaded_size
        : 0;

    auto sampled_rate = static_cast<double>(downloaded_since_sample) * 1000.0 / static_cast<double>(elapsed.to_milliseconds());

    download.bytes_per_second = download.bytes_per_second.has_value()
        ? static_cast<u64>((1.0 - rate_sample_weight) * static_cast<double>(*download.bytes_per_second) + rate_sample_weight * sampled_rate)
        : static_cast<u64>(sampled_rate);

    active.rate_sample_time = now;
    active.rate_sample_downloaded_size = download.downloaded_size;
}

void FileDownloader::refresh_download_progress(Download& download, ActiveDownload const& active)
{
    u64 downloaded_size = 0;
    for (auto const& segment : active.segments)
        downloaded_size += segment.downloaded_size();

    download.downloaded_size = downloaded_size;
}

void FileDownloader::stop_segment_request(ActiveDownload& active, size_t segment_index)
{
    if (segment_index >= active.segments.size())
        return;

    auto& segment = active.segments[segment_index];
    segment.retry_timer = nullptr;

    if (!segment.request)
        return;

    segment.request->stop();
    segment.request = nullptr;
    ++segment.request_generation;
}

// A file that appeared at the destination while the download ran is not the download's to replace, so the download
// takes the first free numbered name beside it instead.
LexicalPath FileDownloader::free_destination(ByteString const& directory, StringView name) const
{
    ByteString filename { name };
    for (u64 index = 0;; ++index) {
        auto candidate = LexicalPath::join(directory, index ? Web::numbered_download_filename(filename, index) : filename);
        if (FileSystem::exists(candidate.string()) || FileSystem::is_link(candidate.string())
            || Application::the().is_download_destination_reserved(candidate.string().view()))
            continue;
        if (!any_of(m_downloads, [&](auto const& download) {
                return status_is_active(download.status) && download.destination.string() == candidate.string();
            }))
            return candidate;
    }
}

static ErrorOr<void> move_to_destination(FileDownloader::Download& download, LexicalPath const& temporary_destination, bool may_replace_destination, ReadonlySpan<FileDownloader::Download> downloads)
{
    if (!download.temporary_directory.is_empty()) {
        // Extension folders are untrusted. Resolve beneath the chosen root without following links.
        ByteString path;
        if (!FFI::webview_downloads_finish_in_subdirectory(ffi_bytes(temporary_destination.string()), ffi_bytes(download.destination.string()), &path, set_byte_string))
            return Error::from_string_literal("Unable to save download in extension subdirectory");
        download.destination = LexicalPath { move(path) };
        return {};
    }
    if (may_replace_destination)
        return FileSystem::move_file(download.destination.string(), temporary_destination.string());

    for (u64 index = 0; index < 10'000; ++index) {
        auto destination = download.destination;
        if (index > 0) {
            auto numbered_filename = Web::numbered_download_filename(destination.basename(), index);
            destination = LexicalPath::join(destination.dirname(), numbered_filename.view());
            if (Application::the().is_download_destination_reserved(destination.string().view())
                || any_of(downloads, [&](auto const& other) {
                       return other.id != download.id && FileDownloader::status_is_active(other.status)
                           && other.destination.string() == destination.string();
                   }))
                continue;
        }
        auto result = FileSystem::rename_without_replacing(destination.string(), temporary_destination.string());
        if (!result.is_error()) {
            download.destination = move(destination);
            return {};
        }
        if (!result.error().is_errno() || result.error().code() != EEXIST)
            return result.release_error();
    }
    return Error::from_string_literal("No unused destination name is available");
}

void FileDownloader::finish_download(u64 id)
{
    auto* download = mutable_download_or_null(id);
    if (!download || download->status != DownloadStatus::InProgress)
        return;

    auto* active = active_download(id);
    if (!active) {
        notify_download_updated(*download);
        return;
    }

    active->file = nullptr;

    if (auto result = move_to_destination(*download, active->temporary_destination, active->may_replace_destination, downloads()); result.is_error()) {
        download->failed_to_save = true;
        fail_download(id, MUST(String::formatted("Unable to save downloaded file: {}", result.error())));
        return;
    }

    download->status = DownloadStatus::Completed;
    download->bytes_per_second = {};
    if (!download->total_size.has_value())
        download->total_size = download->downloaded_size;
    notify_download_updated(*download);

    Core::deferred_invoke([this, id] {
        m_active_downloads.remove(id);
    });
}

void FileDownloader::pause_download(u64 id)
{
    auto* download = mutable_download_or_null(id);
    if (!download || download->status != DownloadStatus::InProgress || !download->can_resume)
        return;

    auto* active = active_download(id);
    if (!active)
        return;

    for (size_t i = active->segments.size(); i > 0; --i)
        stop_segment_request(*active, i - 1);

    active->file = nullptr;
    active->file_offset = {};

    download->status = DownloadStatus::Paused;
    download->is_waiting_to_retry = false;
    active->rate_sample_time = {};

    refresh_download_progress(*download, *active);
    persist_download_snapshot(id, PersistUrgency::Immediate);
    notify_download_updated(*download);
}

void FileDownloader::resume_download(u64 id)
{
    // A partial file may be ahead of the offsets we recorded for it - the bytes we wrote last are only in the page
    // cache until the operating system gets around to them, so a machine that lost power has fewer of them than we
    // think. Re-downloading the tail end of each segment costs nothing, as writing a byte range twice produces the
    // same file either way.
    static constexpr u64 resume_rewind_margin = 1 * MiB;

    auto* download = mutable_download_or_null(id);
    if (!download || download->status != DownloadStatus::Paused)
        return;

    auto* active = active_download(id);
    if (!active)
        return;

    if (!active->file) {
        auto file_or_error = Core::File::open(active->temporary_destination.string(), Core::File::OpenMode::ReadWrite);
        if (file_or_error.is_error()) {
            fail_download(id, MUST(String::formatted("Unable to resume downloading file: {}", file_or_error.error())));
            return;
        }

        active->file = file_or_error.release_value();
        // NB: The file may come from a build that did not mark downloads, or have been created anew by opening it.
        mark_as_downloaded(*active->file, active->temporary_destination, download->is_private);
        active->file_offset = {};
    }

    u64 required_size = 0;
    for (auto const& segment : active->segments)
        required_size = max(required_size, segment.next_offset);

    auto size_or_error = active->file->size();
    if (size_or_error.is_error() || size_or_error.value() < required_size) {
        download->status = DownloadStatus::InProgress;
        restart_download_from_zero(id, "The partially downloaded file is no longer usable"_string);
        return;
    }

    if (active->restored_from_disk) {
        active->restored_from_disk = false;

        for (auto& segment : active->segments)
            segment.next_offset -= min(segment.downloaded_size(), resume_rewind_margin);
    }

    if (download->total_size.has_value()) {
        for (auto& segment : active->segments) {
            if (segment.end_offset == NumericLimits<u64>::max())
                segment.end_offset = *download->total_size - 1;
        }
    }

    download->status = DownloadStatus::InProgress;
    download->failed_to_save = false;
    download->error = {};
    active->rate_sample_time = {};

    for (size_t i = 0; i < active->segments.size(); ++i) {
        auto& segment = active->segments[i];
        segment.retry_count = 0;
        segment.stall_restart_count = 0;
        start_segment_request(id, i);
    }

    if (active->segments.size() > 1)
        start_stall_watchdog(id);

    refresh_download_progress(*download, *active);
    persist_download_snapshot(id, PersistUrgency::Immediate);
    notify_download_updated(*download);

    maybe_finish_download(id);
}

void FileDownloader::retry_download(u64 id)
{
    auto* download = mutable_download_or_null(id);
    if (!download || !download->can_retry)
        return;

    // The attempt that ended is removed from the event loop.
    if (active_download(id))
        return;

    auto const retry_request = m_retry_requests.get(id).release_value();

    // A retry reuses the ID. Its resumable and finished history rows must not coexist.
    forget_persisted_download(id);
    *download = Download {
        .id = id,
        .is_private = download->is_private,
        .private_session_id = download->private_session_id,
        .url = download->url,
        .destination = download->destination,
        .total_size = {},
        .error = {},
        .bytes_per_second = {},
        .created_time = UnixDateTime::now(),
    };
    notify_download_updated(*download);

    RefPtr<BrowsingSession> private_session;
    if (retry_request.private_session.has_value()) {
        private_session = retry_request.private_session->strong_ref();
        if (!private_session) {
            m_retry_requests.remove(id);
            fail_download(id, "The browsing session has ended"_string);
            return;
        }
    }
    auto* active = create_active_download(*download, retry_request.may_replace_destination, private_session.ptr());
    if (!active)
        return;

    active->can_issue_own_requests = true;
    active->can_restart_from_zero = true;
    active->same_site_context = retry_request.same_site_context;
    active->credentials = retry_request.credentials;
    if (retry_request.context.has_value()) {
        active->request_context = retry_request.context;
        if (auto const& saved = active->request_context->network_context; saved.has_value())
            active->page_context.emplace(*saved, download->url, download->url);
        active->browsing_session = private_session ? *private_session : Application::default_session();
    }
    start_download_request(id, download->url);
}

void FileDownloader::pause_active_downloads()
{
    Vector<u64> resumable_download_ids;
    for (auto const& download : m_downloads) {
        if (download.status == DownloadStatus::InProgress && download.can_resume)
            resumable_download_ids.append(download.id);
    }

    for (auto id : resumable_download_ids)
        pause_download(id);
}

void FileDownloader::fail_or_pause_download(u64 id, String error)
{
    auto* download = mutable_download_or_null(id);

    if (download && download->status == DownloadStatus::InProgress && download->can_resume) {
        pause_download(id);

        if (download->status == DownloadStatus::Paused) {
            download->error = move(error);
            notify_download_updated(*download);
            return;
        }
    }

    fail_download(id, move(error));
}

void FileDownloader::adopt_download_store(Badge<Application>, DownloadStore& download_store)
{
    m_download_store = &download_store;

    m_next_download_id = max(m_next_download_id, static_cast<u64>(download_store.maximum_download_id()) + 1);

    restore_persisted_downloads();
}

void FileDownloader::persist_download_snapshot(u64 id, PersistUrgency urgency)
{
    static constexpr i64 persist_interval_ms = 1000;

    if (!m_download_store)
        return;

    auto* download = mutable_download_or_null(id);
    auto* active = active_download(id);
    if (!download || !active)
        return;

    if (download->is_private == IsPrivate::Yes)
        return;

    if (!download->can_resume || !download->total_size.has_value() || !status_is_active(download->status))
        return;
    if (download->id > static_cast<u64>(NumericLimits<i64>::max()) || *download->total_size > static_cast<u64>(NumericLimits<i64>::max()))
        return;

    if (urgency == PersistUrgency::Throttled && active->persist_timer.is_valid() && active->persist_timer.elapsed_milliseconds() < persist_interval_ms)
        return;

    active->persist_timer.start();

    DownloadRecord record {
        .id = static_cast<i64>(download->id),
        .url = active->effective_url.serialize(),
        .display_url = download->url.serialize(),
        .destination = download->destination.string(),
        .temporary_destination = active->temporary_destination.string(),
        .total_size = static_cast<i64>(*download->total_size),
        .etag = active->range_support.validator.etag,
        .last_modified = active->range_support.validator.last_modified,
        .segments = {},
        .created_time = active->created_time,
        .can_restart_from_zero = active->can_restart_from_zero,
        .may_replace_destination = active->may_replace_destination,
        .request_context = active->request_context,
        .same_site_context = active->same_site_context,
    };

    record.segments.ensure_capacity(active->segments.size());
    for (auto const& segment : active->segments)
        record.segments.unchecked_append({ segment.start_offset, segment.end_offset, segment.next_offset });

    quick_sort(record.segments, [](auto const& a, auto const& b) { return a.start_offset < b.start_offset; });

    m_download_store->save_download(record);
}

void FileDownloader::forget_persisted_download(u64 id)
{
    if (!m_download_store || id > static_cast<u64>(NumericLimits<i64>::max()))
        return;
    m_download_store->remove_download(static_cast<i64>(id));
}

void FileDownloader::restore_persisted_downloads()
{
    VERIFY(m_download_store);

    HashTable<ByteString> directories;
    HashTable<ByteString> temporary_paths_in_use;

    for (auto& record : m_download_store->resumable_downloads()) {
        LexicalPath temporary_destination { record.temporary_destination };
        directories.set(temporary_destination.dirname());

        if (restore_persisted_download(record)) {
            temporary_paths_in_use.set(temporary_destination.string());
            continue;
        }

        m_download_store->remove_download(record.id);
        (void)FileSystem::remove(temporary_destination.string(), FileSystem::RecursionMode::Disallowed);
    }

    HashTable<u64> resumed;
    for (auto const& download : m_downloads)
        resumed.set(download.id);
    for (auto& record : m_download_store->finished_downloads()) {
        if (resumed.contains(static_cast<u64>(record.id)))
            continue;
        auto status = DownloadStatus::Completed;
        if (record.status == "failed"sv)
            status = DownloadStatus::Failed;
        else if (record.status == "canceled"sv)
            status = DownloadStatus::Canceled;
        else if (record.status != "completed"sv)
            continue;
        m_downloads.append(Download {
            .id = static_cast<u64>(record.id),
            .is_private = IsPrivate::No,
            .url = URL::Parser::basic_parse(record.url).value_or(URL::about_blank()),
            .destination = LexicalPath { record.destination.to_byte_string() },
            .status = status,
            .downloaded_size = static_cast<u64>(record.downloaded_size),
            .total_size = record.total_size.map([](i64 size) { return static_cast<u64>(size); }),
            .error = move(record.error),
            .bytes_per_second = {},
            .created_time = record.created_time,
        });
    }
    quick_sort(m_downloads, [](auto const& a, auto const& b) { return a.id < b.id; });

    // NB: These folders hold downloads that we just looked at. Other folders wait for their next download.
    remove_orphaned_temporary_files(directories, temporary_paths_in_use);
    for (auto const& directory : directories)
        m_directories_cleared_of_orphaned_temporary_files.set(directory);
}

void FileDownloader::remove_orphaned_temporary_files_once(ByteString const& directory)
{
    if (m_directories_cleared_of_orphaned_temporary_files.set(directory) != HashSetResult::InsertedNewEntry)
        return;

    HashTable<ByteString> temporary_paths_in_use;
    for (auto const& [id, active] : m_active_downloads)
        temporary_paths_in_use.set(active->temporary_destination.string());

    HashTable<ByteString> directories;
    directories.set(directory);
    remove_orphaned_temporary_files(directories, temporary_paths_in_use);
}

bool FileDownloader::restore_persisted_download(DownloadRecord& record)
{
    if (record.id < 0 || record.total_size <= 0 || record.segments.is_empty())
        return false;

    auto id = static_cast<u64>(record.id);
    auto total_size = static_cast<u64>(record.total_size);

    if (record.segments.last().end_offset + 1 != total_size)
        return false;

    // The persisted segments must tile [0, total_size) in order, with each segment's resume point inside its own range.
    u64 highest_next_offset = 0;
    u64 expected_start_offset = 0;
    for (auto const& segment : record.segments) {
        if (segment.start_offset != expected_start_offset)
            return false;
        if (segment.end_offset < segment.start_offset || segment.end_offset >= total_size)
            return false;
        if (segment.next_offset < segment.start_offset || segment.next_offset > segment.end_offset + 1)
            return false;

        expected_start_offset = segment.end_offset + 1;
        highest_next_offset = max(highest_next_offset, segment.next_offset);
    }

    auto url = URL::Parser::basic_parse(record.display_url);
    auto effective_url = URL::Parser::basic_parse(record.url);
    if (!url.has_value() || !effective_url.has_value())
        return false;
    if (record.request_context.has_value()) {
        if (Application::default_session().is_private() != IsPrivate::No
            || !network_isolation_key_for_download(effective_url.value()).has_value())
            return false;
        if (serialize_download_request_context(*record.request_context).is_error())
            return false;
    }

    LexicalPath temporary_destination { record.temporary_destination };

    auto size = FileSystem::size_from_stat(temporary_destination.string());
    if (size.is_error() || size.value() < highest_next_offset)
        return false;

    m_downloads.append(Download {
        .id = id,
        .is_private = IsPrivate::No,
        .url = url.release_value(),
        .destination = LexicalPath { record.destination },
        .status = DownloadStatus::Paused,
        .total_size = total_size,
        .error = {},
        .can_resume = true,
        .bytes_per_second = {},
        .created_time = record.created_time,
    });

    auto active = make<ActiveDownload>(move(temporary_destination));
    active->effective_url = effective_url.release_value();
    if (record.request_context.has_value()) {
        active->request_context = move(record.request_context);
        if (auto const& saved = active->request_context->network_context; saved.has_value())
            active->page_context.emplace(*saved, m_downloads.last().url, active->effective_url);
        active->browsing_session = Application::default_session();
    }
    active->can_issue_own_requests = true;
    active->can_restart_from_zero = record.can_restart_from_zero;
    active->may_replace_destination = record.may_replace_destination;
    active->same_site_context = record.same_site_context;
    active->created_time = record.created_time;
    active->restored_from_disk = true;
    active->range_support.supports_ranges = true;
    active->range_support.total_size = total_size;
    active->range_support.validator.etag = move(record.etag);
    active->range_support.validator.last_modified = move(record.last_modified);

    active->segments.ensure_capacity(record.segments.size());
    for (auto const& segment : record.segments) {
        active->segments.empend();

        auto& restored_segment = active->segments.last();
        restored_segment.start_offset = segment.start_offset;
        restored_segment.end_offset = segment.end_offset;
        restored_segment.next_offset = segment.next_offset;
    }

    auto& download = m_downloads.last();
    refresh_download_progress(download, *active);

    // Only downloads whose requests include credentials are persisted.
    if (record.same_site_context.is_safe_method)
        m_retry_requests.set(id, { .same_site_context = record.same_site_context, .context = active->request_context, .may_replace_destination = active->may_replace_destination ? MayReplaceDestination::Yes : MayReplaceDestination::No });

    m_active_downloads.set(id, move(active));
    notify_download_added(download);

    return true;
}

void FileDownloader::remove_orphaned_temporary_files(HashTable<ByteString> const& directories, HashTable<ByteString> const& temporary_paths_in_use)
{
    // Another Ladybird may well be downloading right now, and its partial files look exactly like ours. Only sweep
    // files old enough that nothing could plausibly still be writing to them.
    static constexpr auto minimum_orphan_age = AK::Duration::from_seconds(24 * 60 * 60);

    auto is_temporary_download_filename = [](StringView filename) {
        auto parts = filename.split_view('.');
        if (parts.size() < 4 || parts.take_last() != "download"sv)
            return false;

        auto uuid = parts.take_last();
        if (uuid.length() != 36)
            return false;

        auto download_id = parts.take_last();
        return !download_id.is_empty() && all_of(download_id, is_ascii_digit);
    };

    auto now = UnixDateTime::now();

    for (auto const& directory : directories) {
        Core::DirIterator iterator { directory, Core::DirIterator::SkipParentAndBaseDir };

        while (iterator.has_next()) {
            auto path = iterator.next_full_path();
            if (!is_temporary_download_filename(LexicalPath::basename(path)))
                continue;
            if (temporary_paths_in_use.contains(path))
                continue;

            auto stat = Core::File::stat(path);
            if (stat.is_error())
                continue;
            if (now - UnixDateTime::from_seconds_since_epoch(stat.value().st_mtime) < minimum_orphan_age)
                continue;

            (void)FileSystem::remove(path, FileSystem::RecursionMode::Disallowed);
        }
    }
}

Optional<FileDownloader::Download const&> FileDownloader::download(u64 id) const
{
    for (auto const& download : m_downloads) {
        if (download.id == id)
            return download;
    }
    return {};
}

Vector<FileDownloader::SegmentProgress> FileDownloader::segment_progress(u64 id) const
{
    auto active = m_active_downloads.get(id);
    if (!active.has_value() || (*active)->segments.size() < 2)
        return {};

    Vector<SegmentProgress> progress;
    progress.ensure_capacity((*active)->segments.size());

    for (auto const& segment : (*active)->segments)
        progress.unchecked_append({ segment.start_offset, segment.end_offset, segment.next_offset });

    quick_sort(progress, [](auto const& a, auto const& b) { return a.start_offset < b.start_offset; });

    return progress;
}

FileDownloader::Download* FileDownloader::mutable_download_or_null(u64 id)
{
    for (auto& download : m_downloads) {
        if (download.id == id)
            return &download;
    }
    return nullptr;
}

FileDownloader::ActiveDownload* FileDownloader::active_download(u64 id)
{
    if (auto active_download = m_active_downloads.get(id); active_download.has_value())
        return active_download.value();
    return nullptr;
}

void FileDownloader::discard_active_download(u64 id)
{
    auto* active = active_download(id);
    if (!active)
        return;

    active->stopped = true;
    for (size_t segment_index = 0; segment_index < active->segments.size(); ++segment_index)
        stop_segment_request(*active, segment_index);

    active->file = nullptr;
    (void)FileSystem::remove(active->temporary_destination.string(), FileSystem::RecursionMode::Disallowed);

    Core::deferred_invoke([this, id] {
        m_active_downloads.remove(id);
    });
}

void FileDownloader::cancel_pending_private_downloads()
{
    for (auto id : m_pending_downloads.keys()) {
        auto pending = m_pending_downloads.get(id);
        if (!pending.has_value() || pending->session->is_private() == IsPrivate::No)
            continue;
        pending->controller->cancel();
        finish_pending_download(id);
    }
}

void FileDownloader::cancel_unresumable_downloads()
{
    cancel_pending_private_downloads();
    Vector<u64> unresumable_download_ids;
    for (auto const& download : m_downloads) {
        if (download.status == DownloadStatus::InProgress && !download.can_resume_after_quit())
            unresumable_download_ids.append(download.id);
    }

    for (auto id : unresumable_download_ids)
        cancel_download(id);
}

// A private session leaves no record of its downloads behind for the next one.
void FileDownloader::discard_private_downloads(BrowsingSession* session)
{
    if (!session)
        cancel_pending_private_downloads();

    for (size_t i = m_downloads.size(); i > 0; --i) {
        auto& download = m_downloads[i - 1];

        if (download.is_private == IsPrivate::No || (session && download.private_session_id != session->id()))
            continue;

        auto id = download.id;
        m_retry_requests.remove(id);
        if (session && session->browsing_has_ended() && download.status == DownloadStatus::InProgress) {
            if (auto* active = active_download(id)) {
                active->detached_session = session;
                // The private queue is gone. Finish at the previously approved path.
                active->response_metadata_callback = {};
                download.is_detached = true;
                // No window can resume the transfer once it leaves the downloads list.
                download.can_resume = false;
                notify_detached_downloads_changed();
                notify_download_removed(id, IsPrivate::Yes);
                continue;
            }
        }

        auto was_detached = download.is_detached;
        if (status_is_active(download.status))
            cancel_download(id);
        m_downloads.remove(i - 1);
        if (!was_detached)
            notify_download_removed(id, IsPrivate::Yes);
    }
}

void FileDownloader::cancel_download(u64 id)
{
    auto* download = mutable_download_or_null(id);
    if (!download || !status_is_active(download->status))
        return;

    download->status = DownloadStatus::Canceled;
    download->error = {};
    download->can_retry = m_retry_requests.contains(id);
    forget_persisted_download(id);

    discard_active_download(id);

    notify_download_updated(*download);
}

void FileDownloader::fail_download(u64 id, String error)
{
    auto* download = mutable_download_or_null(id);
    if (!download || !status_is_active(download->status))
        return;

    download->status = DownloadStatus::Failed;
    download->error = move(error);
    download->can_retry = m_retry_requests.contains(id);
    forget_persisted_download(id);

    discard_active_download(id);

    notify_download_updated(*download);
}

Vector<FileDownloader::Download> FileDownloader::downloads_of_session(IsPrivate is_private) const
{
    Vector<Download> downloads;
    for (auto const& download : m_downloads) {
        if (!download.is_detached && download.is_private == is_private)
            downloads.append(download);
    }
    return downloads;
}

void FileDownloader::remove_inactive_download(u64 id)
{
    auto index = m_downloads.find_first_index_if([&](auto const& download) { return download.id == id; });
    if (!index.has_value() || status_is_active(m_downloads[*index].status))
        return;

    auto is_private = m_downloads[*index].is_private;
    auto was_detached = m_downloads[*index].is_detached;
    forget_persisted_download(id);
    m_active_downloads.remove(id);
    m_retry_requests.remove(id);
    m_downloads.remove(*index);

    if (!was_detached)
        notify_download_removed(id, is_private);
}

bool FileDownloader::remove_inactive_download(u64 id, IsPrivate is_private)
{
    auto const* download = mutable_download_or_null(id);
    if (!download || download->is_private != is_private || download->is_detached || status_is_active(download->status))
        return false;
    remove_inactive_download(id);
    return true;
}

void FileDownloader::prune_inactive_downloads(IsPrivate is_private)
{
    remove_inactive_downloads_created_since(UnixDateTime::earliest(), is_private);
}

void FileDownloader::remove_inactive_downloads_created_since(UnixDateTime since, Optional<IsPrivate> only_of_session)
{
    Vector<u64> ids;
    for (auto const& download : m_downloads.in_reverse()) {
        if (download.created_time >= since && (!only_of_session.has_value() || download.is_private == *only_of_session))
            ids.append(download.id);
    }

    for (auto id : ids)
        remove_inactive_download(id);
}

void FileDownloader::notify_detached_downloads_changed()
{
    auto still_downloading = has_detached_downloads();
    for (auto& observer : m_observers)
        observer.detached_downloads_changed(still_downloading);
}

void FileDownloader::notify_download_added(Download const& download)
{
    for (auto& observer : m_observers)
        observer.download_added(download);
}

static void save_finished_history(DownloadStore& store, FileDownloader::Download const& download)
{
    if (download.is_private == IsPrivate::Yes || download.id > static_cast<u64>(NumericLimits<i64>::max()))
        return;
    auto id = static_cast<i64>(download.id);
    auto destination = String::from_byte_string(download.destination.string());
    if (destination.is_error() || download.downloaded_size > static_cast<u64>(NumericLimits<i64>::max()) || download.total_size.value_or(0) > static_cast<u64>(NumericLimits<i64>::max())) {
        store.remove_download(id);
        return;
    }

    // Inline data URLs contain the file itself and may be megabytes long.
    auto url = download.url.scheme() == "data"sv || download.url.serialize().bytes().size() > 16 * KiB ? URL::about_blank() : download.url;
    if (url.includes_credentials()) {
        url.set_username(""sv);
        url.set_password(""sv);
    }
    String status;
    switch (download.status) {
    case FileDownloader::DownloadStatus::Completed:
        status = "completed"_string;
        break;
    case FileDownloader::DownloadStatus::Failed:
        status = "failed"_string;
        break;
    case FileDownloader::DownloadStatus::Canceled:
        status = "canceled"_string;
        break;
    default:
        VERIFY_NOT_REACHED();
    }
    store.save_finished_download({
        .id = id,
        .url = url.serialize(),
        .destination = destination.release_value(),
        .status = move(status),
        .downloaded_size = static_cast<i64>(download.downloaded_size),
        .total_size = download.total_size.map([](u64 size) { return static_cast<i64>(size); }),
        .error = download.error,
        .created_time = download.created_time,
    });
}

void FileDownloader::notify_download_updated(Download const& download)
{
    RefPtr<AdoptedResponseObserver> response_observer;
    Optional<Download> finished_download;
    if (!status_is_active(download.status)) {
        if (m_download_store)
            save_finished_history(*m_download_store, download);
        if (auto* active = active_download(download.id); active && active->response_observer) {
            // NB: Take the terminal owner before notifying observers, which may reenter or remove the download.
            response_observer = move(active->response_observer);
            finished_download = download;
        }
    }
    if (!download.is_detached) {
        for (auto& observer : m_observers)
            observer.download_updated(download);
    } else if (!status_is_active(download.status)) {
        notify_detached_downloads_changed();
        Core::deferred_invoke([this, id = download.id] { remove_inactive_download(id); });
    }
    if (response_observer) {
        Optional<StringView> error;
        if (finished_download->status != DownloadStatus::Completed)
            error = finished_download->error.has_value() ? finished_download->error->bytes_as_string_view() : "Download was canceled"sv;
        response_observer->finish(finished_download->downloaded_size, response_observer->timing_info(), error);
    }
}

void FileDownloader::notify_download_removed(u64 id, IsPrivate is_private)
{
    for (auto& observer : m_observers)
        observer.download_removed(id, is_private);
}

void FileDownloader::add_observer(Badge<FileDownloaderObserver>, FileDownloaderObserver& observer)
{
    m_observers.append(observer);
}

void FileDownloader::remove_observer(Badge<FileDownloaderObserver>, FileDownloaderObserver& observer)
{
    auto was_removed = m_observers.remove_first_matching([&](auto const& candidate) {
        return &candidate == &observer;
    });
    VERIFY(was_removed);
}

FileDownloaderObserver::FileDownloaderObserver()
    : m_file_downloader(Application::the().file_downloader())
{
    m_file_downloader->add_observer({}, *this);
}

FileDownloaderObserver::~FileDownloaderObserver()
{
    if (m_file_downloader)
        m_file_downloader->remove_observer({}, *this);
}

}
