/*
 * Copyright (c) 2018-2020, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022, the SerenityOS developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibHTTP/HttpRequest.h>
#include <LibHTTP/RustFFI.h>

namespace HTTP {

HttpRequest::HttpRequest(NonnullRefPtr<HeaderList> headers)
    : m_headers(move(headers))
{
}

StringView to_string_view(HttpRequest::Method method)
{
    switch (method) {
    case HttpRequest::Method::GET:
        return "GET"sv;
    case HttpRequest::Method::HEAD:
        return "HEAD"sv;
    case HttpRequest::Method::POST:
        return "POST"sv;
    case HttpRequest::Method::DELETE:
        return "DELETE"sv;
    case HttpRequest::Method::PATCH:
        return "PATCH"sv;
    case HttpRequest::Method::OPTIONS:
        return "OPTIONS"sv;
    case HttpRequest::Method::TRACE:
        return "TRACE"sv;
    case HttpRequest::Method::CONNECT:
        return "CONNECT"sv;
    case HttpRequest::Method::PUT:
        return "PUT"sv;
    default:
        VERIFY_NOT_REACHED();
    }
}

StringView HttpRequest::method_name() const
{
    return to_string_view(m_method);
}

ErrorOr<HttpRequest, HttpRequest::ParseError> HttpRequest::from_raw_request(ReadonlyBytes raw_request)
{
    struct ParseContext {
        StringView input;
        NonnullRefPtr<HeaderList> headers;
        Optional<unsigned> content_length;
    };
    ParseContext context { StringView { raw_request }, HeaderList::create(), {} };

    auto append_header = [](void* opaque_context, FFI::ByteRange name_range, FFI::ByteRange value_range) {
        auto& context = *static_cast<ParseContext*>(opaque_context);
        auto name = context.input.substring_view(name_range.offset, name_range.length);
        auto value = context.input.substring_view(value_range.offset, value_range.length);
        if (name.equals_ignoring_ascii_case("Content-Length"sv))
            context.content_length = value.to_number<unsigned>();

        context.headers->append({ name, value });
    };

    FFI::RequestParts parts {};
    switch (FFI::http_rust_parse_request(raw_request.data(), raw_request.size(), &context, append_header, &parts)) {
    case FFI::RequestParseResult::Complete:
        break;
    case FFI::RequestParseResult::Incomplete:
        return ParseError::RequestIncomplete;
    case FFI::RequestParseResult::TooLarge:
        return ParseError::RequestTooLarge;
    }

    auto maybe_body = ByteBuffer::copy(raw_request.slice(parts.body.offset, parts.body.length));
    if (maybe_body.is_error()) {
        VERIFY(maybe_body.error().code() == ENOMEM);
        return ParseError::OutOfMemory;
    }

    if (context.content_length.has_value() && *context.content_length != parts.body.length)
        return ParseError::RequestIncomplete;

    auto method = context.input.substring_view(parts.method.offset, parts.method.length);
    auto resource = ByteString { context.input.substring_view(parts.resource.offset, parts.resource.length) };
    HttpRequest request { move(context.headers) };
    if (method == "GET"sv)
        request.m_method = Method::GET;
    else if (method == "HEAD"sv)
        request.m_method = Method::HEAD;
    else if (method == "POST"sv)
        request.m_method = Method::POST;
    else if (method == "DELETE"sv)
        request.set_method(HTTP::HttpRequest::Method::DELETE);
    else if (method == "PATCH"sv)
        request.set_method(HTTP::HttpRequest::Method::PATCH);
    else if (method == "OPTIONS"sv)
        request.set_method(HTTP::HttpRequest::Method::OPTIONS);
    else if (method == "TRACE"sv)
        request.set_method(HTTP::HttpRequest::Method::TRACE);
    else if (method == "CONNECT"sv)
        request.set_method(HTTP::HttpRequest::Method::CONNECT);
    else if (method == "PUT"sv)
        request.set_method(HTTP::HttpRequest::Method::PUT);
    else
        return ParseError::UnsupportedMethod;

    auto url_parts = resource.split_limit('?', 2, SplitBehavior::KeepEmpty);

    auto url_part_to_string = [](ByteString const& url_part) -> ErrorOr<String, ParseError> {
        auto query_string_or_error = String::from_byte_string(url_part);
        if (!query_string_or_error.is_error())
            return query_string_or_error.release_value();

        if (query_string_or_error.error().code() == ENOMEM)
            return ParseError::OutOfMemory;

        return ParseError::InvalidURL;
    };

    if (url_parts.size() == 2) {
        request.m_resource = url_parts[0];
        request.m_url.set_opaque_path(URL::percent_encode(url_parts[0], URL::PercentEncodeSet::Path));
        auto query = TRY(url_part_to_string(url_parts[1]));
        request.m_url.set_query(query);
    } else {
        request.m_resource = resource;
        request.m_url.set_opaque_path(URL::percent_encode(resource, URL::PercentEncodeSet::Path));
    }

    request.set_body(maybe_body.release_value());

    return request;
}

}
