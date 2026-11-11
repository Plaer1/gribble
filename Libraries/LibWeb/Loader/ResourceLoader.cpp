/*
 * Copyright (c) 2018-2024, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022, Dex♪ <dexes.ttp@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/Debug.h>
#include <AK/NeverDestroyed.h>
#include <LibCore/Directory.h>
#include <LibCore/MimeData.h>
#include <LibCore/Resource.h>
#include <LibCore/System.h>
#include <LibGC/Function.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibHTTP/HSTSPreloadData.h>
#include <LibHTTP/Header.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibURL/Parser.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/Fetch/Engine/NetworkTransportHandle.h>
#include <LibWeb/Fetch/Infrastructure/HTTP/Requests.h>
#include <LibWeb/Fetch/Infrastructure/NetworkPartitionKey.h>
#include <LibWeb/Loader/ContentBlocker.h>
#include <LibWeb/Loader/GeneratedPagesLoader.h>
#include <LibWeb/Loader/LoadRequest.h>
#include <LibWeb/Loader/ResourceLoader.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/EventLoopPlugin.h>
#include <LibWeb/Platform/Timer.h>
#include <LibWeb/WebDriver/BiDi/Network.h>
#include <LibWebCommon/Fetch/Infrastructure/DataURL.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebCommon/Loader/UserAgent.h>

namespace Web {

static RefPtr<ResourceLoader>& resource_loader()
{
    static thread_local NeverDestroyed<RefPtr<ResourceLoader>> resource_loader;
    return *resource_loader;
}

// NB: This is set from the command line, before any agent starts.
static Optional<URL::URL>& proxy_autoconfig_url_storage()
{
    static Optional<URL::URL>& proxy_autoconfig_url = *new Optional<URL::URL>;
    return proxy_autoconfig_url;
}

void ResourceLoader::set_proxy_autoconfig_url(URL::URL url)
{
    proxy_autoconfig_url_storage() = move(url);
}

Optional<URL::URL> const& ResourceLoader::proxy_autoconfig_url()
{
    return proxy_autoconfig_url_storage();
}

void ResourceLoader::initialize(GC::Heap& heap)
{
    resource_loader() = adopt_ref(*new ResourceLoader(heap));
}

void ResourceLoader::shut_down()
{
    resource_loader() = nullptr;
}

void ResourceLoader::stop_all_requests()
{
    // NB: A stopped request removes itself from the set.
    auto active_requests = m_active_requests;
    for (auto const& request : active_requests)
        request->stop();
}

bool ResourceLoader::is_initialized()
{
    return resource_loader() != nullptr;
}

ResourceLoader& ResourceLoader::the()
{
    if (!resource_loader()) {
        dbgln("Web::ResourceLoader was not initialized");
        VERIFY_NOT_REACHED();
    }
    return *resource_loader();
}

ResourceLoader::ResourceLoader(GC::Heap& heap)
    : m_heap(heap)
{
}

Atomic<NavigatorCompatibilityMode, AK::MemoryOrder::memory_order_relaxed> ResourceLoader::s_navigator_compatibility_mode { default_navigator_compatibility_mode };

void ResourceLoader::set_navigator_compatibility_mode(NavigatorCompatibilityMode mode)
{
    s_navigator_compatibility_mode = mode;

    // A script reads two strings to tell engines apart that no navigator attribute covers: the frames of an error's
    // stack, and the source text of a built-in function. Both follow the engine the navigator claims.
    if (mode == NavigatorCompatibilityMode::Chrome)
        JS::VM::set_source_text_syntaxes(JS::VM::StackFrameSyntax::Indented, JS::VM::NativeFunctionSourceSyntax::SingleLine);
    else
        JS::VM::set_source_text_syntaxes(JS::VM::StackFrameSyntax::AtSign, JS::VM::NativeFunctionSourceSyntax::MultiLine);
}

void ResourceLoader::set_client(Optional<Utf16String> const& top_level_site, NonnullRefPtr<Requests::RequestClient> request_client)
{
    request_client->on_request_server_died = [this, top_level_site, disconnected_client = request_client->make_weak_ptr<Requests::RequestClient>()]() {
        auto& client = ensure_client_for(top_level_site);
        if (client.ptr() == disconnected_client.ptr())
            client = nullptr;
    };
    ensure_client_for(top_level_site) = move(request_client);
}

RefPtr<Requests::RequestClient> ResourceLoader::request_client_for(Optional<HTTP::NetworkIsolationKey> const& network_isolation_key) const
{
    if (!network_isolation_key.has_value())
        return m_request_client;
    return request_client_for_top_level_site(network_isolation_key->top_level_site);
}

RefPtr<Requests::RequestClient> ResourceLoader::request_client_for_top_level_site(Optional<Utf16String> const& top_level_site) const
{
    if (top_level_site.has_value()) {
        if (auto it = m_site_request_clients.find(*top_level_site); it != m_site_request_clients.end())
            return it->value;
    }
    return m_request_client;
}

RefPtr<Requests::RequestClient>& ResourceLoader::ensure_client_for(Optional<Utf16String> const& top_level_site)
{
    if (!top_level_site.has_value())
        return m_request_client;
    return m_site_request_clients.ensure(*top_level_site);
}

Vector<Utf16String> ResourceLoader::top_level_sites() const
{
    Vector<Utf16String> top_level_sites;
    for (auto const& entry : m_site_request_clients)
        top_level_sites.append(entry.key);
    return top_level_sites;
}

RefPtr<Requests::RequestClient> ResourceLoader::take_client_for_testing(Optional<Utf16String> const& top_level_site)
{
    return move(ensure_client_for(top_level_site));
}

// Speculation warms up the RequestServer that the document's requests go through.
static Optional<HTTP::NetworkIsolationKey> speculative_network_isolation_key(GC::Ptr<DOM::Document> document)
{
    if (!document)
        return {};
    return Fetch::Infrastructure::determine_the_network_partition_key(document->relevant_settings_object());
}

void ResourceLoader::prefetch_dns(GC::Ptr<DOM::Document> document, URL::URL const& url, URL::URL const& source_url)
{
    if (url.scheme().is_one_of("file"sv, "data"sv))
        return;

    if (!document || document->content_blocking_enabled()) {
        if (ContentBlocker::the().is_filtered(url, source_url, ContentBlocker::ResourceType::Other)) {
            dbgln("ResourceLoader: Refusing to prefetch DNS for '{}': \033[31;1mURL was filtered\033[0m", url);
            return;
        }
    }

    // Speculation would resolve and connect without the proxy that the PAC file would have picked.
    if (proxy_autoconfig_url().has_value())
        return;

    // FIXME: We could put this request in a queue until the client connection is re-established.
    if (auto request_client = request_client_for(speculative_network_isolation_key(document)))
        request_client->ensure_connection(url, RequestServer::CacheLevel::ResolveOnly);
}

void ResourceLoader::preconnect(GC::Ptr<DOM::Document> document, URL::URL const& url, URL::URL const& source_url)
{
    if (url.scheme().is_one_of("file"sv, "data"sv))
        return;

    if (!document || document->content_blocking_enabled()) {
        if (ContentBlocker::the().is_filtered(url, source_url, ContentBlocker::ResourceType::Other)) {
            dbgln("ResourceLoader: Refusing to pre-connect to '{}': \033[31;1mURL was filtered\033[0m", url);
            return;
        }
    }

    // Speculation would resolve and connect without the proxy that the PAC file would have picked.
    if (proxy_autoconfig_url().has_value())
        return;

    // FIXME: We could put this request in a queue until the client connection is re-established.
    if (auto request_client = request_client_for(speculative_network_isolation_key(document)))
        request_client->ensure_connection(url, RequestServer::CacheLevel::CreateConnection);
}

static ByteString sanitized_url_for_logging(URL::URL const& url)
{
    if (url.scheme() == "data"sv)
        return "[data URL]"sv;
    return url.to_byte_string();
}

// https://www.rfc-editor.org/rfc/rfc6797#section-8.2
bool ResourceLoader::is_known_hsts_host(Page& page, String const& host)
{
    if (HTTP::HSTSPreloadData::the().is_known_preloaded_hsts_host(host.to_ascii_lowercase()))
        return true;

    return page.client().page_did_is_known_hsts_host(host);
}

static NonnullRefPtr<HTTP::HeaderList> response_headers_for_file(StringView path, size_t content_length, Optional<time_t> const& modified_time)
{
    // For file:// and resource:// URLs, we have to guess the MIME type, since there's no HTTP header to tell us what
    // it is. We insert a fake Content-Type header here, so that clients can use it to learn the MIME type.
    auto mime_type = Core::guess_mime_type_based_on_filename(path);

    auto response_headers = HTTP::HeaderList::create({
        { "Access-Control-Allow-Origin"sv, "null"sv },
        { "Content-Type"sv, mime_type },
        { "Content-Length"sv, ByteString::number(content_length) },
    });

    if (modified_time.has_value()) {
        auto const datetime = AK::UnixDateTime::from_seconds_since_epoch(modified_time.value());
        response_headers->set({ "Last-Modified"sv, datetime.to_byte_string("%a, %d %b %Y %H:%M:%S GMT"sv, AK::UnixDateTime::LocalTime::No) });
    }

    return response_headers;
}

static void log_request_start(LoadRequest const& request)
{
    auto url_for_logging = sanitized_url_for_logging(*request.url());

    dbgln_if(SPAM_DEBUG, "ResourceLoader: Starting load of: \"{}\"", url_for_logging);
}

static void log_success(LoadRequest const& request)
{
    auto url_for_logging = sanitized_url_for_logging(*request.url());
    auto load_time_ms = request.load_time().to_milliseconds();

    dbgln_if(SPAM_DEBUG, "ResourceLoader: Finished load of: \"{}\", Duration: {}ms", url_for_logging, load_time_ms);
}

template<typename ErrorType>
static void log_failure(LoadRequest const& request, ErrorType const& error)
{
    auto url_for_logging = sanitized_url_for_logging(*request.url());
    auto load_time_ms = request.load_time().to_milliseconds();

    dbgln("ResourceLoader: Failed load of: \"{}\", \033[31;1mError: {}\033[0m, Duration: {}ms", url_for_logging, error, load_time_ms);
}

static void log_filtered_request()
{
    dbgln("ResourceLoader: Filtered request");
}

// What kind of resource a blocked request was for, as the browser names it to the user.
static StringView blocked_resource_kind(LoadRequest const& request)
{
    using Destination = Fetch::Infrastructure::Request::Destination;
    if (!request.destination().has_value())
        return "Request"sv;
    switch (*request.destination()) {
    case Destination::Script:
    case Destination::AudioWorklet:
    case Destination::PaintWorklet:
    case Destination::ServiceWorker:
    case Destination::SharedWorker:
    case Destination::Worker:
        return "Script"sv;
    case Destination::Image:
        return "Image"sv;
    case Destination::Style:
    case Destination::XSLT:
        return "Stylesheet"sv;
    case Destination::Font:
        return "Font"sv;
    case Destination::Audio:
    case Destination::Track:
    case Destination::Video:
        return "Media"sv;
    case Destination::Document:
    case Destination::Embed:
    case Destination::Frame:
    case Destination::IFrame:
    case Destination::Object:
        return "Frame"sv;
    case Destination::JSON:
    case Destination::Manifest:
    case Destination::Report:
    case Destination::Text:
    case Destination::WebIdentity:
        return "Request"sv;
    }
    VERIFY_NOT_REACHED();
}

static bool is_port_blocked(int port)
{
    static constexpr auto ports = to_array({ 1, 7, 9, 11, 13, 15, 17, 19, 20, 21, 22, 23, 25, 37, 42,
        43, 53, 77, 79, 87, 95, 101, 102, 103, 104, 109, 110, 111, 113, 115, 117, 119, 123, 135, 139,
        143, 179, 389, 465, 512, 513, 514, 515, 526, 530, 531, 532, 540, 556, 563, 587, 601, 636,
        993, 995, 2049, 3659, 4045, 6000, 6379, 6665, 6666, 6667, 6668, 6669 });
    return ports.first_index_of(port).has_value();
}

static bool should_block_request(LoadRequest const& request)
{
    auto const& url = request.url().value();

    if (auto page = request.page(); !page || page->content_blocking_enabled_for_url(request.content_blocking_site_url())) {
        auto source_url = request.source_url().value_or(url);
        if (ContentBlocker::the().is_filtered(url, source_url, request.destination(), request.initiator_type(), request.request_mode(), request.method().view())) {
            log_filtered_request();
            if (page)
                page->client().page_did_block_resource(url, blocked_resource_kind(request));
            return true;
        }
    }

    return false;
}

static bool is_safe_content_blocker_redirect_mime(Web::Fetch::Infrastructure::DataURL const& data_url)
{
    auto const& essence = data_url.mime_type.essence();
    if (essence.is_one_of("image/png"sv, "image/gif"sv,
            "audio/mp3"sv, "audio/mpeg"sv, "video/mp4"sv,
            "text/plain"sv, "text/css"sv))
        return true;
    return essence.is_one_of("application/javascript"sv, "text/javascript"sv) && data_url.body.is_empty();
}

static Optional<URL::URL> validated_content_blocker_rewrite(URL::URL const& original_url, StringView rewritten_url)
{
    if (rewritten_url.is_empty() || rewritten_url.bytes().size() > 16 * KiB)
        return {};
    auto parsed_url = URL::Parser::basic_parse(rewritten_url);
    if (!parsed_url.has_value())
        return {};

    auto const& target_url = parsed_url.value();
    if (!target_url.scheme().is_one_of("http"sv, "https"sv)
        || target_url.scheme() != original_url.scheme()
        || target_url.serialized_host() != original_url.serialized_host()
        || target_url.port() != original_url.port()
        || target_url.username() != original_url.username()
        || target_url.password() != original_url.password()
        || target_url.serialize_path() != original_url.serialize_path()
        || target_url.fragment() != original_url.fragment()
        || target_url.query() == original_url.query())
        return {};

    return parsed_url.release_value();
}

template<typename FileHandler, typename ErrorHandler>
void ResourceLoader::handle_file_load_request(LoadRequest& request, FileHandler on_file, ErrorHandler on_error)
{
    auto page = request.page();
    if (!page) {
        auto const error_message = ByteString("INTERNAL ERROR: No Page for file scheme request"sv);
        on_error(error_message);
        return;
    }

    auto const& url = request.url().value();

    FileRequest file_request(url.file_path(), [request, on_file, on_error, url](ErrorOr<i32> file_or_error) mutable {
        if (file_or_error.is_error()) {
            auto const message = ByteString::formatted("{}", file_or_error.error());
            on_error(message);
            return;
        }

        auto const fd = file_or_error.value();

        auto maybe_is_valid_directory = Core::Directory::is_valid_directory(fd);
        if (!maybe_is_valid_directory.is_error() && maybe_is_valid_directory.value()) {
            auto maybe_response = load_file_directory_page(url);
            if (maybe_response.is_error()) {
                auto const message = ByteString::formatted("{}", maybe_response.error());
                on_error(message);
                return;
            }

            FileLoadResult load_result {
                .data = maybe_response.value().bytes(),
                .response_headers = HTTP::HeaderList::create({ { "Content-Type"sv, "text/html"sv } }),
            };
            on_file(load_result);
            return;
        }

        auto maybe_file = Core::File::adopt_fd(fd, Core::File::OpenMode::Read);
        if (maybe_file.is_error()) {
            on_error(ByteString::formatted("{}", maybe_file.error()));
            return;
        }

        auto file = maybe_file.release_value();

        auto st_or_error = file->stat();
        if (st_or_error.is_error()) {
            on_error(ByteString::formatted("{}", st_or_error.error()));
            return;
        }
        auto maybe_data = file->read_until_eof();
        if (maybe_data.is_error()) {
            on_error(ByteString::formatted("{}", maybe_data.error()));
            return;
        }

        FileLoadResult load_result {
            .data = maybe_data.value().bytes(),
            .response_headers = response_headers_for_file(request.url()->file_path(), maybe_data.value().size(), st_or_error.value().st_mtime),
        };
        on_file(load_result);
    });

    page->client().request_file(move(file_request));
}

template<typename ResourceHandler>
void ResourceLoader::handle_about_load_request(LoadRequest const& request, ResourceHandler on_resource, GC::Ref<GC::Function<void(ByteString const&)>> on_error)
{
    auto const& url = request.url().value();

    dbgln_if(SPAM_DEBUG, "Loading about: URL {}", url);

    auto response_headers = HTTP::HeaderList::create({
        { "Content-Type"sv, "text/html; charset=UTF-8"sv },
    });

    // FIXME: Implement timing info for about requests.
    Requests::RequestTimingInfo timing_info {};

    auto serialized_path = URL::percent_decode(url.serialize_path());
    auto target_file = ByteString::formatted("{}.html", serialized_path);

    auto about_directory = MUST(Core::Resource::load_from_uri("resource://ladybird/about-pages"_string));
    if (about_directory->children().contains_slow(target_file.view())) {
        auto resource = Core::Resource::load_from_uri(ByteString::formatted("resource://ladybird/about-pages/{}", target_file));
        if (!resource.is_error()) {
            auto const& buffer = resource.value()->data();
            ReadonlyBytes data(buffer.data(), buffer.size());
            on_resource(data, timing_info, response_headers);
            return;
        }
    }

    Platform::EventLoopPlugin::the().deferred_invoke(GC::create_function(
        m_heap, GC::captures(on_error, ByteString::formatted("No such about page: {}", serialized_path)), [](auto& on_error, auto& error_message) {
            on_error->function()(error_message);
        }));
}

template<typename ResourceHandler, typename ErrorHandler>
void ResourceLoader::handle_resource_load_request(LoadRequest const& request, ResourceHandler on_resource, ErrorHandler on_error)
{
    auto const& url = request.url().value();

    auto resource = Core::Resource::load_from_uri(url.serialize());
    if (resource.is_error()) {
        on_error(ByteString::formatted("{}", resource.error()));
        return;
    }

    auto resource_value = resource.release_value();

    // When resource URI is a directory use file directory loader to generate response
    if (resource_value->is_directory()) {
        auto directory_url = URL::Parser::basic_parse(resource_value->file_url());
        VERIFY(directory_url.has_value());

        auto maybe_response = load_file_directory_page(directory_url.release_value());
        if (maybe_response.is_error()) {
            on_error(ByteString::formatted("{}", maybe_response.error()));
            return;
        }

        FileLoadResult load_result {
            .data = maybe_response.value().bytes(),
            .response_headers = HTTP::HeaderList::create({ { "Content-Type"sv, "text/html"sv } }),
        };
        on_resource(load_result);
        return;
    }

    // FIXME: Implement timing info for resource requests.
    Requests::RequestTimingInfo timing_info {};

    FileLoadResult load_result {
        .data = resource_value->data(),
        .response_headers = response_headers_for_file(url.file_path(), resource_value->data().size(), resource_value->modified_time()),
        .timing_info = timing_info,
    };
    on_resource(load_result);
}

RefPtr<Fetch::Engine::NetworkTransportHandle> ResourceLoader::load(LoadRequest& request, GC::Root<OnHeadersReceived> on_headers_received, GC::Root<OnDataReceived> on_data_received, GC::Root<OnCachedBodyAvailable> on_cached_body_available, GC::Root<OnComplete> on_complete, Requests::RequestClient::TransferLease transfer_lease)
{
    auto const& url = request.url().value();

    log_request_start(request);
    request.start_timer();

    if (is_port_blocked(url.port_or_default())) {
        log_failure(request, ByteString::formatted("Port #{} is blocked", url.port_or_default()));
        on_complete->function()(false, {}, "Request was blocked"sv);
        return nullptr;
    }

    bool is_http_request = url.scheme().is_one_of("http"sv, "https"sv);
    if (!is_http_request && should_block_request(request)) {
        on_complete->function()(false, {}, "Request was blocked"sv);
        return nullptr;
    }

    if (url.scheme() == "about"sv) {
        handle_about_load_request(
            request,
            [on_headers_received = move(on_headers_received), on_data_received = move(on_data_received), on_complete, request](ReadonlyBytes data, Requests::RequestTimingInfo const& timing_info, HTTP::HeaderList const& response_headers) {
                log_success(request);
                on_headers_received->function()(nullptr, response_headers, {}, {}, Requests::CacheState::NotCached);
                on_data_received->function()(Requests::ResponseData::from_bytes(data));
                on_complete->function()(true, timing_info, {});
            },
            GC::create_function(m_heap, GC::captures(on_complete, request), [](auto& on_complete, auto& request, ByteString const& message) {
                log_failure(request, message);
                Requests::RequestTimingInfo fixme_implement_timing_info {};
                on_complete->function()(false, fixme_implement_timing_info, StringView(message));
            }));
        return nullptr;
    }

    if (url.scheme() == "resource"sv) {
        handle_resource_load_request(
            request,
            [on_headers_received = move(on_headers_received), on_data_received = move(on_data_received), on_complete](FileLoadResult const& load_result) {
                on_headers_received->function()(nullptr, load_result.response_headers, {}, {}, Requests::CacheState::NotCached);
                on_data_received->function()(Requests::ResponseData::from_bytes(load_result.data));
                on_complete->function()(true, load_result.timing_info, {});
            },
            [on_complete](ByteString const& message) {
                Requests::RequestTimingInfo fixme_implement_timing_info {};
                on_complete->function()(false, fixme_implement_timing_info, StringView(message));
            });
        return nullptr;
    }

    if (url.scheme() == "file"sv) {
        handle_file_load_request(
            request,
            [request, on_headers_received = move(on_headers_received), on_data_received = move(on_data_received), on_complete](FileLoadResult const& load_result) {
                log_success(request);
                on_headers_received->function()(nullptr, load_result.response_headers, {}, {}, Requests::CacheState::NotCached);
                on_data_received->function()(Requests::ResponseData::from_bytes(load_result.data));
                on_complete->function()(true, load_result.timing_info, {});
            },
            [on_complete, request](ByteString const& message) {
                log_failure(request, message);
                on_complete->function()(false, {}, StringView(message));
            });

        return nullptr;
    }

    if (!url.scheme().is_one_of("http"sv, "https"sv)) {
        auto not_implemented_error = ByteString::formatted("Protocol not implemented: {}", url.scheme());
        log_failure(request, not_implemented_error);
        on_complete->function()(false, {}, not_implemented_error);
        return nullptr;
    }

    // We cannot evaluate PAC files yet, and connecting directly would ignore the proxy that was asked for.
    if (proxy_autoconfig_url().has_value()) {
        dbgln("FIXME: Evaluate the PAC file to find the proxy for {}; failing the request", url);
        auto error = "PAC proxy configurations are not supported"sv;
        log_failure(request, error);
        on_complete->function()(false, {}, error);
        return nullptr;
    }

    Optional<ContentBlocker::NetworkDecision> content_blocker_decision;
    auto page = request.page();
    auto resource_type = ContentBlocker::resource_type_from_fetch_metadata(request.destination(), request.initiator_type(), request.request_mode());
    bool content_blocking_applies = !page || page->content_blocking_enabled_for_url(request.content_blocking_site_url());
    if (content_blocking_applies) {
        auto source_url = request.source_url().value_or(url);
        content_blocker_decision = ContentBlocker::the().query(url, source_url, resource_type, request.method().view());

        auto log_decision = [&](WebCommon::ContentBlockingLogAction action, Optional<StringView> attribution) {
            if (!page)
                return;
            WebCommon::ContentBlockingLogRequestType log_request_type;
            switch (resource_type) {
            case ContentBlocker::ResourceType::Document:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Document;
                break;
            case ContentBlocker::ResourceType::Subdocument:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Subdocument;
                break;
            case ContentBlocker::ResourceType::Script:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Script;
                break;
            case ContentBlocker::ResourceType::Image:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Image;
                break;
            case ContentBlocker::ResourceType::Stylesheet:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Stylesheet;
                break;
            case ContentBlocker::ResourceType::Font:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Font;
                break;
            case ContentBlocker::ResourceType::Media:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Media;
                break;
            case ContentBlocker::ResourceType::XMLHttpRequest:
                log_request_type = WebCommon::ContentBlockingLogRequestType::XMLHttpRequest;
                break;
            default:
                log_request_type = WebCommon::ContentBlockingLogRequestType::Other;
                break;
            }
            page->client().page_did_capture_content_blocking_decision(action, log_request_type, content_blocker_decision->generation, url, source_url, attribution);
        };

        auto const& decision = *content_blocker_decision;
        Optional<StringView> static_attribution;
        if (!decision.matched_filter.is_empty())
            static_attribution = decision.matched_filter.bytes_as_string_view();
        if (decision.valid && decision.should_block) {
            log_filtered_request();
            if (page)
                page->client().page_did_block_resource(url, blocked_resource_kind(request));

            if (!decision.redirect_data_url.is_empty()) {
                auto redirect_url = URL::Parser::basic_parse(decision.redirect_data_url);
                if (redirect_url.has_value() && redirect_url->scheme() == "data"sv) {
                    auto data_url = Fetch::Infrastructure::process_data_url(*redirect_url);
                    if (!data_url.is_error() && is_safe_content_blocker_redirect_mime(data_url.value())) {
                        log_decision(WebCommon::ContentBlockingLogAction::Redirect, static_attribution);
                        auto response_headers = HTTP::HeaderList::create();
                        auto mime_type = data_url.value().mime_type.serialized();
                        response_headers->append(HTTP::Header::isomorphic_encode("Content-Type"sv, mime_type.bytes()));
                        if (resource_type == ContentBlocker::ResourceType::Document || resource_type == ContentBlocker::ResourceType::Subdocument) {
                            auto policies = ContentBlocker::the().query_document_csp(url, source_url, request.method().view(), resource_type);
                            for (auto const& policy : policies)
                                response_headers->append(HTTP::Header::isomorphic_encode("Content-Security-Policy"sv, policy.bytes()));
                        }
                        on_headers_received->function()(nullptr, response_headers, 200u, "OK"_string, Requests::CacheState::NotCached);
                        on_data_received->function()(Requests::ResponseData::from_bytes(data_url.value().body.bytes()));
                        on_complete->function()(true, {}, {});
                        return nullptr;
                    }
                }
                warnln("Ignoring unsupported content-blocker redirect resource for {}", sanitized_url_for_logging(*request.url()));
            }

            log_decision(WebCommon::ContentBlockingLogAction::Block, static_attribution);

            on_complete->function()(false, {}, "Request was blocked"sv);
            return nullptr;
        }

        if (decision.valid && !decision.rewritten_url.is_empty()) {
            if (auto rewritten_url = validated_content_blocker_rewrite(url, decision.rewritten_url); rewritten_url.has_value()) {
                log_decision(WebCommon::ContentBlockingLogAction::Rewrite, static_attribution);
                auto response_headers = HTTP::HeaderList::create();
                response_headers->append(HTTP::Header::isomorphic_encode("Location"sv, rewritten_url->serialize().bytes()));
                on_headers_received->function()(nullptr, response_headers, 307u, "Temporary Redirect"_string, Requests::CacheState::NotCached);
                on_data_received->function()(Requests::ResponseData::from_bytes({}));
                on_complete->function()(true, {}, {});
                return nullptr;
            }
            warnln("Ignoring unsafe content-blocker URL rewrite for {}", sanitized_url_for_logging(*request.url()));
        }

        Optional<StringView> attribution;
        if (!decision.matched_exception.is_empty())
            attribution = decision.matched_exception.bytes_as_string_view();
        else if (!decision.matched_filter.is_empty())
            attribution = decision.matched_filter.bytes_as_string_view();
        auto explicit_allow = decision.dynamic_action == DynamicBlockingAction::Allow || !decision.matched_exception.is_empty();
        log_decision(explicit_allow ? WebCommon::ContentBlockingLogAction::Allow : WebCommon::ContentBlockingLogAction::Noop, attribution);
    }

    Vector<String> document_csp_policies;
    if ((!page || page->content_blocking_enabled_for_url(request.content_blocking_site_url()))
        && (!content_blocker_decision.has_value() || content_blocker_decision->dynamic_action != DynamicBlockingAction::Allow)
        && (resource_type == ContentBlocker::ResourceType::Document || resource_type == ContentBlocker::ResourceType::Subdocument)) {
        auto source_url = request.source_url().value_or(url);
        document_csp_policies = ContentBlocker::the().query_document_csp(url, source_url, request.method().view(), resource_type);
    }

    auto protocol_request = start_network_request(request, transfer_lease);
    if (!protocol_request) {
        on_complete->function()(false, {}, "Failed to start network request"sv);
        return nullptr;
    }

    auto network_transport = Fetch::Engine::NetworkTransportHandle::create(*protocol_request);

    auto protocol_headers_received = [on_headers_received = move(on_headers_received), request, document_csp_policies = move(document_csp_policies), &protocol_request = *protocol_request, network_transport](auto const& response_headers, auto status_code, auto const& reason_phrase, auto cache_state) {
        if (auto page = request.page())
            page->client().page_did_receive_network_response_headers(protocol_request.id(), status_code.value_or(0), reason_phrase, response_headers->headers(), cache_state);

        if (document_csp_policies.is_empty()) {
            on_headers_received->function()(network_transport.ptr(), response_headers, move(status_code), reason_phrase, cache_state);
            return;
        }

        auto response_headers_with_filter_policy = HTTP::HeaderList::create();
        for (auto const& header : response_headers->headers())
            response_headers_with_filter_policy->append_with_normalized_name(header);
        for (auto const& policy : document_csp_policies)
            response_headers_with_filter_policy->append(HTTP::Header::isomorphic_encode("Content-Security-Policy"sv, policy.bytes()));
        on_headers_received->function()(network_transport.ptr(), response_headers_with_filter_policy, move(status_code), reason_phrase, cache_state);
    };

    auto protocol_data_received = [on_data_received = move(on_data_received), request, request_id = protocol_request->id()](auto data) {
        if (auto page = request.page())
            page->client().page_did_receive_network_response_body(request_id, data.bytes());
        on_data_received->function()(move(data));
    };

    auto protocol_complete = [this, on_complete = move(on_complete), request, &protocol_request = *protocol_request](u64 total_size, Requests::RequestTimingInfo const& timing_info, Optional<Requests::NetworkError> const& network_error) {
        finish_network_request(protocol_request);

        if (auto page = request.page())
            page->client().page_did_finish_network_request(protocol_request.id(), total_size, timing_info, network_error);

        if (!network_error.has_value()) {
            log_success(request);
            on_complete->function()(true, timing_info, {});
        } else {
            auto error_description = MUST(String::formatted(
                "Request finished with error: {}",
                network_error_to_string(*network_error)));
            log_failure(request, error_description);
            on_complete->function()(false, timing_info, error_description);
        }
    };

    auto protocol_cached_body_available = [on_cached_body_available = move(on_cached_body_available)](auto data) {
        on_cached_body_available->function()(move(data));
    };

    protocol_request->set_unbuffered_request_callbacks(move(protocol_headers_received), move(protocol_data_received), move(protocol_cached_body_available), move(protocol_complete));
    protocol_request->set_stop_callback([this, &protocol_request = *protocol_request] {
        finish_network_request(protocol_request);
    });
    return network_transport;
}

static NonnullRefPtr<HTTP::HeaderList const> headers_with_normalized_values(HTTP::HeaderList const& headers)
{
    if (all_of(headers, [](auto const& header) { return HTTP::is_header_value(header.value); }))
        return headers;

    auto normalized_headers = HTTP::HeaderList::create();
    for (auto const& header : headers)
        normalized_headers->append_with_normalized_name({ header.name, HTTP::normalize_header_value(header.value) });
    return normalized_headers;
}

RefPtr<Requests::Request> ResourceLoader::start_network_request(LoadRequest const& request, Requests::RequestClient::TransferLease transfer_lease)
{
    auto cache_miss_notification = request.destination() == Fetch::Infrastructure::Request::Destination::Font
        ? Requests::RequestClient::CacheMissNotification::Yes
        : Requests::RequestClient::CacheMissNotification::No;
    // NB: Workers have a Page shim without a navigable or a browser page ID. Their
    //     requests are attributed through the worker's browser-level owners.
    auto originating_page_id = request.page() && request.page()->has_top_level_traversable() ? request.page()->client().id().value() : 0;
    auto headers = headers_with_normalized_values(request.headers());

    auto correlation = request.browser_navigation_correlation();
    RefPtr<Requests::RequestClient> request_client;
    bool native_candidate = correlation.has_value()
        && request.url().has_value()
        && request.method() == "GET"sv
        && request.body().is_empty()
        && request.is_navigation_request()
        && request.request_mode() == Fetch::Infrastructure::Request::Mode::Navigate
        && request.destination() == Fetch::Infrastructure::Request::Destination::Document
        && request.network_isolation_key().has_value()
        && request.url()->scheme().is_one_of("http"sv, "https"sv)
        && request.page();

    auto decline_pending_native_context = [&] {
        if (!correlation.has_value() || !request.page())
            return false;
        // An empty fingerprint is an explicit pre-start decline. Only an
        // acknowledged Declined result permits the ordinary renderer path.
        auto result = request.page()->client().page_request_browser_navigation(*correlation, {});
        return result.disposition == Loader::BrowserNavigationDisposition::Declined;
    };

    if (correlation.has_value()) {
        String fingerprint;
        if (native_candidate
            && !WebDriver::BiDi::network_events_enabled()
            && !WebDriver::BiDi::network_configuration_enabled()) {
            auto const& network_isolation_key = *request.network_isolation_key();
            auto const& initial_top_level_site = correlation->initial_top_level_site;
            if (initial_top_level_site.has_value()) {
                Loader::BrowserNavigationRequest fingerprint_request {
                    .url = *request.url(),
                    .headers = headers->headers(),
                    .cache_mode = request.cache_mode(),
                    .include_credentials = request.include_credentials(),
                    .same_site_context = request.same_site_context(),
                    .network_isolation_key = network_isolation_key,
                };
                // TEMPORARY: Correlated native GETs include wake-history traffic. Keep this tuple trace metadata-only:
                // it must not disclose URLs, header values, identity, or request bodies.
                dbgln("HIBERNATION_WAKE_TUPLE_DIAG: correlated GET same_site=({},{},{}) cache_mode={} nik_flags=({},{},{}) header_count={} sec_fetch_user_present={} initial_site_match={}",
                    to_underlying(fingerprint_request.same_site_context.status),
                    fingerprint_request.same_site_context.is_top_level_navigation,
                    fingerprint_request.same_site_context.is_safe_method,
                    to_underlying(fingerprint_request.cache_mode),
                    fingerprint_request.network_isolation_key.is_subframe_document,
                    fingerprint_request.network_isolation_key.is_cross_site_main_frame_navigation,
                    fingerprint_request.network_isolation_key.has_cross_site_ancestor,
                    fingerprint_request.headers.size(),
                    headers->contains("Sec-Fetch-User"sv),
                    network_isolation_key.top_level_site == *initial_top_level_site);
                auto computed_fingerprint = Loader::browser_navigation_request_fingerprint(fingerprint_request);
                if (!computed_fingerprint.is_error())
                    fingerprint = computed_fingerprint.release_value();

                if (network_isolation_key.top_level_site == *initial_top_level_site) {
                    auto top_level_site = Optional<Utf16String> { network_isolation_key.top_level_site };
                    auto site_client_it = m_site_request_clients.find(*top_level_site);
                    if (site_client_it == m_site_request_clients.end() || !site_client_it->value) {
                        request.page()->client().page_did_lose_request_server_connection(top_level_site);
                        site_client_it = m_site_request_clients.find(*top_level_site);
                    }
                    if (site_client_it != m_site_request_clients.end() && site_client_it->value)
                        request_client = site_client_it->value;
                    else
                        fingerprint = {};
                }
            }
        }

        if (fingerprint.is_empty()) {
            if (!decline_pending_native_context()) {
                log_failure(request, "Unable to decline browser navigation handoff before renderer request"sv);
                return nullptr;
            }
            request_client = request_client_for(request.network_isolation_key());
        } else {
            auto result = request.page()->client().page_request_browser_navigation(*correlation, fingerprint);
            if (result.disposition == Loader::BrowserNavigationDisposition::Failed) {
                log_failure(request, "Browser navigation request handoff failed"sv);
                return nullptr;
            }
            if (result.disposition == Loader::BrowserNavigationDisposition::Issued) {
                // The returned client ID identifies the browser UI's source
                // lease, while request_client is this renderer's permitted
                // consumer connection. Ensure that consumer binding survived
                // the synchronous round trip before adopting the source lease.
                auto initial_site_matches = correlation->initial_top_level_site.has_value()
                    && request.network_isolation_key()->top_level_site == *correlation->initial_top_level_site;
                auto current_site_client = m_site_request_clients.find(request.network_isolation_key()->top_level_site);
                if (!initial_site_matches
                    || !request_client
                    || result.request_server_client_id < 0
                    || current_site_client == m_site_request_clients.end()
                    || current_site_client->value.ptr() != request_client.ptr()) {
                    log_failure(request, "Browser navigation request client changed during handoff"sv);
                    return nullptr;
                }

                auto adopted_request = request_client->adopt_request(result.request_server_client_id, result.request_server_request_id, Requests::RequestClient::TransferLease::Yes);
                if (!adopted_request) {
                    log_failure(request, "Failed to adopt browser navigation request"sv);
                    return nullptr;
                }

                auto protocol_request = move(adopted_request);
                if (auto page = request.page()) {
                    Optional<String> initiator_type_string;
                    if (request.initiator_type().has_value())
                        initiator_type_string = MUST(Fetch::Infrastructure::initiator_type_to_string(request.initiator_type().value()).view().to_utf8());
                    auto referrer_policy = MUST(String::from_utf8(ReferrerPolicy::to_string(request.referrer_policy())));
                    page->client().page_did_start_network_request(protocol_request->id(), request.url().value(), request.method(), request.headers().headers(), request.body(), move(initiator_type_string), referrer_policy, request.is_navigation_request(), request.priority());
                }
                m_active_requests.set(*protocol_request);
                return protocol_request;
            }

            // Declined is the only non-error response that permits the
            // existing renderer-owned start_request path.
            request_client = request_client_for(request.network_isolation_key());
        }
    } else {
        // FIXME: We could put this request in a queue until the client connection is re-established.
        request_client = request_client_for(request.network_isolation_key());
    }

    if (!request_client) {
        log_failure(request, "RequestServer is currently unavailable"sv);
        return nullptr;
    }

    auto protocol_request = request_client->start_request(request.method(), request.url().value(), request.same_site_context(), *headers, request.body(), request.cache_mode(), request.include_credentials(), transfer_lease, {}, cache_miss_notification, originating_page_id, request.network_isolation_key());
    if (!protocol_request) {
        log_failure(request, "Failed to initiate load"sv);
        return nullptr;
    }

    if (auto page = request.page()) {
        Optional<String> initiator_type_string;
        if (request.initiator_type().has_value())
            initiator_type_string = MUST(Fetch::Infrastructure::initiator_type_to_string(request.initiator_type().value()).view().to_utf8());
        auto referrer_policy = MUST(String::from_utf8(ReferrerPolicy::to_string(request.referrer_policy())));
        page->client().page_did_start_network_request(protocol_request->id(), request.url().value(), request.method(), request.headers().headers(), request.body(), move(initiator_type_string), referrer_policy, request.is_navigation_request(), request.priority());
    }

    m_active_requests.set(*protocol_request);
    return protocol_request;
}

void ResourceLoader::finish_network_request(NonnullRefPtr<Requests::Request> protocol_request)
{
    if (!m_active_requests.remove(protocol_request))
        warnln("ResourceLoader: finish_network_request() called for request {}, which is not active", protocol_request->id());
}

}
