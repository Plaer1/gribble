/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Checked.h>
#include <AK/Debug.h>
#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibHTTP/HeaderList.h>
#include <LibURL/Site.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/BodyLimits.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowserOwnedNavigation.h>

namespace WebView {

static bool is_redirect_status(u32 status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static Optional<Web::Fetch::Infrastructure::ResponseCacheState> response_cache_state(Requests::CacheState state)
{
    switch (state) {
    case Requests::CacheState::NotCached:
        return {};
    case Requests::CacheState::Local:
        return Web::Fetch::Infrastructure::ResponseCacheState::Local;
    case Requests::CacheState::Validated:
        return Web::Fetch::Infrastructure::ResponseCacheState::Validated;
    }
    VERIFY_NOT_REACHED();
}

static bool response_headers_match(HTTP::HeaderList const& headers, Vector<HTTP::Header> const& expected)
{
    if (headers.headers().size() != expected.size())
        return false;
    for (size_t i = 0; i < expected.size(); ++i) {
        if (headers.headers()[i].name != expected[i].name || headers.headers()[i].value != expected[i].value)
            return false;
    }
    return true;
}

static void remove_renderer_navigation_mutations(Web::HTML::NavigationPopulationResult& result)
{
    result.redirected_url.clear();
    result.redirect_replaced_fragment = false;
    result.classic_history_api_state.clear();
    result.replacement_document_state.clear();
    result.resource_cleared = false;
    if (auto* params = result.navigation_params.get_pointer<Web::HTML::NavigationParamsDescriptor>())
        params->response.body = Empty {};
}

static bool preserve_renderer_network_error_as_inline_error(Web::HTML::NavigationPopulationResult& result)
{
    if (auto* error = result.navigation_params.get_pointer<Web::HTML::NavigationParamsNullOrError>()) {
        auto message = move(*error);
        remove_renderer_navigation_mutations(result);
        result.navigation_params.set<Web::HTML::NavigationParamsNullOrError>(move(message));
        return true;
    }

    auto* params = result.navigation_params.get_pointer<Web::HTML::NavigationParamsDescriptor>();
    if (!params || !params->response.network_error_message.has_value())
        return false;

    Web::HTML::NavigationParamsNullOrError message { Utf16String::from_utf8(*params->response.network_error_message) };
    remove_renderer_navigation_mutations(result);
    result.navigation_params.set<Web::HTML::NavigationParamsNullOrError>(move(message));
    return true;
}

BrowserOwnedNavigation::BrowserOwnedNavigation(BrowsingSession& session, Web::Loader::BrowserNavigationRequest request, String fingerprint)
    : m_source_session(session)
    , m_request_data(move(request))
    , m_request_fingerprint(move(fingerprint))
{
}

ErrorOr<NonnullRefPtr<BrowserOwnedNavigation>> BrowserOwnedNavigation::create(BrowsingSession& session, Web::Loader::BrowserNavigationRequest request)
{
    if (session.is_private() != IsPrivate::No)
        return Error::from_string_literal("Browser-owned navigation is unavailable in private sessions");

    if (request.reload_navigation)
        dbgln("TEMP_RELOAD_TUPLE role=browser_expected");
    auto fingerprint = TRY(Web::Loader::browser_navigation_request_fingerprint(request));
    return adopt_ref(*new BrowserOwnedNavigation(session, move(request), move(fingerprint)));
}

BrowserOwnedNavigation::~BrowserOwnedNavigation()
{
    if (m_original_request_id.has_value() && m_request_server && m_state != State::Downloaded && m_state != State::Canceled && m_state != State::Failed && m_state != State::Declined)
        defer_cancel_from_destructor();
}

BrowserOwnedNavigation::NetworkResult BrowserOwnedNavigation::request_network(RequestServerInstance& server, int permitted_consumer_client_id, i32 native_process_id, u64 native_page_id, StringView fingerprint)
{
    NonnullRefPtr protector { *this };
    if (m_state == State::Declined) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=already_declined");
        return { NetworkDisposition::Declined };
    }
    if (m_state != State::Pending && m_state != State::Issued) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=invalid_state state={}", static_cast<u8>(m_state));
        return { NetworkDisposition::Failed };
    }

    if (native_process_id <= 0 || native_page_id == 0) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=invalid_native_owner pid_valid={} page_valid={}", native_process_id > 0, native_page_id != 0);
        if (m_state == State::Pending)
            m_state = State::Declined;
        else
            fail_capture();
        return { m_state == State::Declined ? NetworkDisposition::Declined : NetworkDisposition::Failed };
    }
    if (m_state == State::Pending && fingerprint != m_request_fingerprint) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=fingerprint_mismatch expected_hash={} renderer_hash={}", m_request_fingerprint, fingerprint);
        m_state = State::Declined;
        return { NetworkDisposition::Declined };
    }

    auto* source_session = m_source_session.ptr();
    if (!source_session || source_session->is_private() != IsPrivate::No
        || &server.session() != source_session || server.is_retired()
        || !server.has_client(permitted_consumer_client_id)) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=server_binding session_present={} session_public={} same_session={} server_active={} client_present={}", !!source_session, source_session && source_session->is_private() == IsPrivate::No, source_session && &server.session() == source_session, !server.is_retired(), server.has_client(permitted_consumer_client_id));
        if (m_state == State::Pending)
            m_state = State::Declined;
        else
            fail_capture();
        return { m_state == State::Declined ? NetworkDisposition::Declined : NetworkDisposition::Failed };
    }

    auto target_site = URL::Site::serialize_for_partitioning(m_request_data.url.origin());
    if (!target_site.has_value() || (server.site().has_value() && *server.site() != *target_site)) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=server_site_matchable={} server_site_present={} server_site_matches={}", target_site.has_value(), server.site().has_value(), !server.site().has_value() || (target_site.has_value() && *server.site() == *target_site));
        if (m_state == State::Pending)
            m_state = State::Declined;
        else
            fail_capture();
        return { m_state == State::Declined ? NetworkDisposition::Declined : NetworkDisposition::Failed };
    }

    if (m_state == State::Pending) {
        auto headers = HTTP::HeaderList::create(m_request_data.headers);
        bool rejected_before_start = false;
        m_state = State::Admitting;
        auto request = server.ui_client().start_browser_navigation(
            m_request_data.url,
            Optional<HTTP::HeaderList const&> { *headers },
            m_request_data.cache_mode,
            m_request_data.network_isolation_key,
            m_request_data.include_credentials,
            m_request_data.same_site_context,
            permitted_consumer_client_id,
            native_process_id,
            native_page_id,
            &rejected_before_start,
            m_request_data.reload_navigation,
            m_request_data.reloaded_document_same_site_status);
        if (m_state != State::Admitting) {
            if (m_request_data.reload_navigation)
                dbgln("TEMP_RELOAD_HANDOFF stage=network reason=state_changed_during_admission state={}", static_cast<u8>(m_state));
            if (!request.is_error() && request.value())
                (void)server.ui_client().cancel_browser_navigation(request.value()->id());
            return { NetworkDisposition::Failed };
        }
        if (request.is_error() || !request.value()) {
            if (m_request_data.reload_navigation)
                dbgln("TEMP_RELOAD_HANDOFF stage=network reason=request_start_failed error={} has_request={} rejected_before_start={}", request.is_error(), !request.is_error() && !!request.value(), rejected_before_start);
            m_state = rejected_before_start ? State::Declined : State::Failed;
            return { rejected_before_start ? NetworkDisposition::Declined : NetworkDisposition::Failed };
        }

        m_request_server = server;
        m_permitted_consumer_client_id = permitted_consumer_client_id;
        m_native_process_id = native_process_id;
        m_native_page_id = native_page_id;
        m_original_request_id = request.value()->id();
        m_issuer_request = request.release_value();
        m_state = State::Issued;
        return { NetworkDisposition::Issued, server.ui_client().request_server_client_id(), *m_original_request_id };
    }

    // An issued request is never restarted or rebound to the continuation URL's fingerprint. A repeated call first
    // validates the original native caller association, then observes only the exact original key to decide whether
    // normal Fetch continuation is permitted for a redirect or Misdirected Request response.
    if (m_request_server.ptr() != &server || m_permitted_consumer_client_id != permitted_consumer_client_id
        || m_native_process_id != native_process_id || m_native_page_id != native_page_id || !m_original_request_id.has_value()) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=original_owner_binding server_match={} client_match={} pid_match={} page_match={} request_present={}", m_request_server.ptr() == &server, m_permitted_consumer_client_id == permitted_consumer_client_id, m_native_process_id == native_process_id, m_native_page_id == native_page_id, m_original_request_id.has_value());
        fail_capture();
        return { NetworkDisposition::Failed };
    }
    m_state = State::Classifying;
    auto metadata = server.ui_client().browser_navigation_metadata(*m_original_request_id);
    if (m_state != State::Classifying)
        return { NetworkDisposition::Failed };
    if (metadata.is_error() || !metadata.value().has_value()) {
        if (m_request_data.reload_navigation)
            dbgln("TEMP_RELOAD_HANDOFF stage=network reason=response_metadata_missing error={} present={}", metadata.is_error(), !metadata.is_error() && metadata.value().has_value());
        fail_capture();
        return { NetworkDisposition::Failed };
    }
    auto const& response = *metadata.value();
    if (response.headers_ready && response.method == "GET"sv && response.url == m_request_data.url && response.status_code.has_value()
        && (is_redirect_status(*response.status_code) || *response.status_code == 421)) {
        m_state = State::Declined;
        cancel_original_request();
        return { NetworkDisposition::Declined };
    }
    if (m_request_data.reload_navigation)
        dbgln("TEMP_RELOAD_HANDOFF stage=network reason=unexpected_response_classification headers_ready={} method_get={} url_match={} status_present={}", response.headers_ready, response.method == "GET"sv, response.url == m_request_data.url, response.status_code.has_value());
    fail_capture();
    return { NetworkDisposition::Failed };
}

bool BrowserOwnedNavigation::decline_before_start()
{
    if (m_state == State::Pending) {
        m_state = State::Declined;
        return true;
    }
    return m_state == State::Declined;
}

bool BrowserOwnedNavigation::is_declined() const
{
    return m_state == State::Declined;
}

ErrorOr<void> BrowserOwnedNavigation::normalize_population_result(Web::HTML::NavigationPopulationResult& result)
{
    NonnullRefPtr protector { *this };
    if (m_state == State::Pending) {
        m_state = State::Declined;
        return {};
    }
    if (m_state == State::Declined)
        return {};
    if (m_state != State::Issued || !m_request_server || !m_original_request_id.has_value())
        return Error::from_string_literal("Browser-owned navigation is not available for response normalization");

    m_state = State::Normalizing;
    auto metadata = m_request_server->ui_client().browser_navigation_metadata(*m_original_request_id);
    if (m_state != State::Normalizing)
        return Error::from_string_literal("Browser-owned navigation normalization was canceled");
    if (!metadata.is_error() && metadata.value().has_value()) {
        auto const& observed = *metadata.value();
        if (observed.headers_ready && observed.method == "GET"sv && observed.url == m_request_data.url && observed.status_code.has_value()
            && (is_redirect_status(*observed.status_code) || *observed.status_code == 421)) {
            m_state = State::Declined;
            cancel_original_request();
            return {};
        }
    }

    if (metadata.is_error() || !metadata.value().has_value()) {
        if (preserve_renderer_network_error_as_inline_error(result)) {
            m_state = State::Failed;
            cancel_original_request();
            return {};
        }
        fail_capture();
        return metadata.is_error() ? metadata.release_error() : Error::from_string_literal("Browser-owned navigation response is no longer available");
    }
    auto const& response = *metadata.value();
    if (!response.headers_ready || response.method != "GET"sv || response.url != m_request_data.url || !response.status_code.has_value()) {
        if (preserve_renderer_network_error_as_inline_error(result)) {
            m_state = State::Failed;
            cancel_original_request();
            return {};
        }
        fail_capture();
        return Error::from_string_literal("Browser-owned navigation response metadata does not match its captured request");
    }

    if (preserve_renderer_network_error_as_inline_error(result)) {
        m_state = State::Failed;
        cancel_original_request();
        return {};
    }
    auto* params = result.navigation_params.get_pointer<Web::HTML::NavigationParamsDescriptor>();
    if (!params) {
        fail_capture();
        return Error::from_string_literal("Browser-owned navigation returned a non-fetch response");
    }
    // BiDi response metadata on the renderer descriptor is untrusted on this browser-owned request path.
    params->response.webdriver_bidi_network_response = JsonValue {};
    // The admitted request is a fixed GET whose initial resource is empty. The navigation algorithm reports
    // resource_cleared even when it clears that already-empty resource, so this signal is a no-op here.
    result.resource_cleared = false;
    if (result.redirected_url.has_value() || result.redirect_replaced_fragment || result.classic_history_api_state.has_value()
        || result.replacement_document_state.has_value()) {
        fail_capture();
        return Error::from_string_literal("Browser-owned navigation cannot accept renderer redirect or history mutations");
    }
    if (!params->request.has_value()) {
        fail_capture();
        return Error::from_string_literal("Browser-owned navigation response has no request descriptor");
    }
    if (*response.status_code == 204 || *response.status_code == 205) {
        params->request->url_list.clear();
        params->request->url_list.append(m_request_data.url);
        params->request->method = ByteString::copy(ReadonlyBytes { reinterpret_cast<u8 const*>("GET"), 3 });
        params->request->cache_mode = m_request_data.cache_mode;
        params->response.url_list.clear();
        params->response.url_list.append(response.url);
        params->response.status = static_cast<u16>(*response.status_code);
        params->response.status_message = {};
        params->response.headers = response.response_headers;
        params->response.network_error_message.clear();
        params->response.cache_state = response_cache_state(response.cache_state);
        params->response.body = Empty {};
        m_state = State::Failed;
        cancel_original_request();
        return {};
    }
    if (*response.status_code < 100 || *response.status_code > NumericLimits<u16>::max()) {
        fail_capture();
        return Error::from_string_literal("Browser-owned navigation response status is invalid");
    }

    params->request->url_list.clear();
    params->request->url_list.append(m_request_data.url);
    params->request->method = ByteString::copy(ReadonlyBytes { reinterpret_cast<u8 const*>("GET"), 3 });
    params->request->cache_mode = m_request_data.cache_mode;

    auto& native_response = params->response;
    native_response.url_list.clear();
    native_response.url_list.append(response.url);
    native_response.status = static_cast<u16>(*response.status_code);
    native_response.status_message = {};
    native_response.headers = response.response_headers;
    native_response.network_error_message.clear();
    native_response.cache_state = response_cache_state(response.cache_state);
    native_response.body = Web::HTML::NavigationResponseBodyHandle {
        .request_server_client_id = m_request_server->ui_client().request_server_client_id(),
        .request_server_request_id = *m_original_request_id,
        .request_server_top_level_site = m_request_server->site(),
    };

    m_response_url = response.url;
    m_response_status_code = *response.status_code;
    m_response_header_values = response.response_headers;
    m_response_cache_state = response.cache_state;
    m_state = State::Normalized;
    return {};
}

void BrowserOwnedNavigation::acquire_response_body(Function<void(bool)> completion)
{
    NonnullRefPtr protector { *this };
    if (m_state != State::Normalized || !m_request_server || !m_original_request_id.has_value()) {
        completion(false);
        return;
    }

    auto request = m_request_server->ui_client().adopt_request(
        m_request_server->ui_client().request_server_client_id(), *m_original_request_id, Requests::RequestClient::TransferLease::Yes);
    if (!request) {
        fail_capture();
        completion(false);
        return;
    }

    m_response_request = request;
    m_completion = move(completion);
    ++m_completion_generation;
    m_completion_scheduled = false;
    m_is_file_backed = false;
    m_native_prefix.clear();
    m_response_headers = nullptr;
    m_response_reason_phrase.clear();
    m_state = State::Capturing;
    request->set_body_delivery_paused(true);
    set_capture_callbacks(*request);

    // The Request's file-backed classification may already be known for a cached representation.
    if (request->has_file_backed_response_body()) {
        m_is_file_backed = true;
        if (!m_response_headers)
            m_response_headers = HTTP::HeaderList::create(m_response_header_values);
        mark_capture_ready();
        return;
    }
}

void BrowserOwnedNavigation::set_capture_callbacks(Requests::Request& request)
{
    auto weak_owner = make_weak_ptr();
    auto weak_request = request.make_weak_ptr();
    auto generation = m_completion_generation;
    request.set_unbuffered_request_callbacks(
        [weak_owner, weak_request, generation](NonnullRefPtr<HTTP::HeaderList> headers, Optional<u32> status, Optional<String> const& reason, Requests::CacheState cache_state) {
            auto owner_ref = weak_owner.strong_ref();
            auto* owner = owner_ref.ptr();
            auto* request = weak_request.ptr();
            if (!owner || !request || owner->m_state != State::Capturing || owner->m_completion_generation != generation)
                return;
            auto request_url = request->server_response_request_url();
            if (!request_url.has_value() || !owner->m_response_url.has_value() || *request_url != *owner->m_response_url
                || !status.has_value() || !owner->m_response_status_code.has_value() || *status != *owner->m_response_status_code
                || cache_state != owner->m_response_cache_state || !response_headers_match(*headers, owner->m_response_header_values)) {
                owner->fail_capture();
                return;
            }
            owner->m_response_headers = move(headers);
            if (reason.has_value())
                owner->m_response_reason_phrase = *reason;
            if (request->has_file_backed_response_body()) {
                owner->m_is_file_backed = true;
                owner->m_native_prefix.clear();
                owner->mark_capture_ready();
                return;
            }
            request->resume_body_delivery_up_to(Web::Fetch::Infrastructure::MAX_SNIFF_BYTES);
        },
        [weak_owner, weak_request, generation](Requests::ResponseData data) {
            auto owner_ref = weak_owner.strong_ref();
            auto* owner = owner_ref.ptr();
            auto* request = weak_request.ptr();
            if (!owner || !request || owner->m_state != State::Capturing || owner->m_completion_generation != generation)
                return;
            if (data.file_backed_slice() || request->has_file_backed_response_body()) {
                if (!owner->m_native_prefix.is_empty()) {
                    owner->fail_capture();
                    return;
                }
                owner->m_is_file_backed = true;
                if (!owner->m_response_headers)
                    owner->m_response_headers = HTTP::HeaderList::create(owner->m_response_header_values);
                owner->mark_capture_ready();
                return;
            }
            auto bytes = data.bytes();
            constexpr size_t limit = Web::Fetch::Infrastructure::MAX_SNIFF_BYTES;
            if (bytes.size() > limit - owner->m_native_prefix.size()) {
                owner->fail_capture();
                return;
            }
            auto result = owner->m_native_prefix.try_append(bytes.data(), bytes.size());
            if (result.is_error()) {
                owner->fail_capture();
                return;
            }
            if (owner->m_native_prefix.size() == limit)
                owner->mark_capture_ready();
        },
        [](Core::ImmutableBytes) { },
        [weak_owner, weak_request, generation](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> const& error) {
            auto owner_ref = weak_owner.strong_ref();
            auto* owner = owner_ref.ptr();
            auto* request = weak_request.ptr();
            if (!owner || !request || owner->m_completion_generation != generation
                || (owner->m_state != State::Capturing && owner->m_state != State::Ready))
                return;
            if (error.has_value()) {
                if (owner->m_state == State::Capturing || (owner->m_completion && owner->m_completion_scheduled))
                    owner->fail_capture();
                return;
            }
            if (owner->m_state == State::Ready)
                return;
            if (!owner->m_response_headers) {
                owner->fail_capture();
                return;
            }
            if (!owner->m_is_file_backed)
                owner->mark_capture_ready();
        });
}

void BrowserOwnedNavigation::mark_capture_ready()
{
    if (m_state != State::Capturing)
        return;
    m_state = State::Ready;
    if (m_response_request)
        m_response_request->set_body_delivery_paused(true);
    defer_capture_completion(true);
}

void BrowserOwnedNavigation::fail_capture()
{
    if (m_state == State::Failed || m_state == State::Canceled || m_state == State::Downloaded || m_state == State::Declined)
        return;
    m_state = State::Failed;
    ++m_completion_generation;
    m_completion_scheduled = false;
    if (m_response_request)
        m_response_request->set_body_delivery_paused(true);
    defer_terminal_cleanup();
    defer_capture_completion(false);
}

void BrowserOwnedNavigation::defer_capture_completion(bool succeeded)
{
    if (!m_completion || m_completion_scheduled)
        return;
    m_completion_scheduled = true;
    auto generation = m_completion_generation;
    Core::deferred_invoke([weak_owner = make_weak_ptr(), generation, succeeded] {
        if (auto owner = weak_owner.strong_ref())
            owner->complete_capture(generation, succeeded);
    });
}

void BrowserOwnedNavigation::complete_capture(u64 generation, bool succeeded)
{
    if (generation != m_completion_generation || !m_completion)
        return;
    if (succeeded && m_state != State::Ready)
        return;
    if (!succeeded && m_state != State::Failed)
        return;
    m_completion_scheduled = false;
    NonnullRefPtr protector { *this };
    auto completion = move(m_completion);
    completion(succeeded);
}

ErrorOr<bool> BrowserOwnedNavigation::seal_for_final_consumer(RequestServerInstance& server, int final_client_id)
{
    NonnullRefPtr protector { *this };
    if (m_state != State::Ready || !m_request_server || m_request_server.ptr() != &server || server.is_retired()
        || !m_original_request_id.has_value() || final_client_id < 0 || !server.has_client(final_client_id))
        return false;
    m_state = State::Sealing;
    auto sealed = server.ui_client().seal_browser_navigation(*m_original_request_id, final_client_id);
    if (m_state != State::Sealing) {
        cancel_original_request();
        return false;
    }
    if (sealed.is_error()) {
        m_state = State::Failed;
        cancel_original_request();
        return sealed.release_error();
    }
    if (!sealed.value()) {
        m_state = State::Ready;
        return false;
    }
    m_state = State::Sealed;
    return true;
}

ErrorOr<u64> BrowserOwnedNavigation::adopt_as_download(LexicalPath destination, FileDownloader::ResponseFinished on_finished)
{
    NonnullRefPtr protector { *this };
    if ((m_state != State::Ready && m_state != State::Sealed) || !m_request_server || !m_original_request_id.has_value())
        return Error::from_string_literal("The browser-owned response is not ready for download");
    m_state = State::Downloading;
    DownloadRequestContext context {
        .headers = m_request_data.headers,
        .include_credentials = m_request_data.include_credentials,
    };
    auto download_id_or_error = Application::the().file_downloader().adopt_browser_owned_download(
        *m_request_server, *m_original_request_id, move(destination), move(context), m_request_data.same_site_context, native_prefix(), move(on_finished));
    if (download_id_or_error.is_error()) {
        if (m_state == State::Downloading)
            m_state = State::Failed;
        cancel_original_request();
        return download_id_or_error.release_error();
    }
    auto download_id = download_id_or_error.release_value();
    auto download = Application::the().file_downloader().download(download_id);
    if (!download.has_value() || (!FileDownloader::status_is_active(download->status) && download->status != FileDownloader::DownloadStatus::Completed)) {
        m_state = State::Failed;
        cancel_original_request();
        return Error::from_string_literal("The browser-owned response could not be attached to the download");
    }
    m_state = State::Downloaded;
    return download_id;
}

bool BrowserOwnedNavigation::has_owned_response() const
{
    return m_state == State::Normalized || m_state == State::Capturing || m_state == State::Ready || m_state == State::Sealed || m_state == State::Downloaded;
}

bool BrowserOwnedNavigation::has_successful_http_response() const
{
    return has_owned_response() && m_response_status_code.has_value() && *m_response_status_code >= 200 && *m_response_status_code < 300;
}

void BrowserOwnedNavigation::cancel_original_request()
{
    if (!m_request_server || !m_original_request_id.has_value())
        return;
    (void)m_request_server->ui_client().cancel_browser_navigation(*m_original_request_id);
}

void BrowserOwnedNavigation::cancel()
{
    NonnullRefPtr protector { *this };
    // Once the exact download handoff has started, its independent FileDownloader owner is responsible for the body;
    // closing the source tab must not cancel that transfer.
    if (m_state == State::Downloading)
        return;
    if (m_state == State::Canceled || m_state == State::Downloaded || m_state == State::Failed || m_state == State::Declined)
        return;
    m_state = State::Canceled;
    ++m_completion_generation;
    m_completion = nullptr;
    m_completion_scheduled = false;
    if (m_response_request) {
        m_response_request->set_body_delivery_paused(true);
        m_response_request->stop();
    }
    cancel_original_request();
}

void BrowserOwnedNavigation::defer_terminal_cleanup()
{
    if (m_terminal_cleanup_scheduled)
        return;
    m_terminal_cleanup_scheduled = true;
    auto request = m_response_request;
    auto server = m_request_server;
    auto request_id = m_original_request_id;
    Core::deferred_invoke([request = move(request), server = move(server), request_id] {
        if (request)
            request->stop();
        if (server && request_id.has_value() && !server->is_retired())
            (void)server->ui_client().cancel_browser_navigation(*request_id);
    });
}

void BrowserOwnedNavigation::defer_cancel_from_destructor()
{
    auto server = m_request_server;
    auto request_id = *m_original_request_id;
    Core::deferred_invoke([server = move(server), request_id] {
        if (server && !server->is_retired())
            (void)server->ui_client().cancel_browser_navigation(request_id);
    });
}

}
