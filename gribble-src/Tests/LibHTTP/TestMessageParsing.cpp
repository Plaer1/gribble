/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibHTTP/HTTP.h>
#include <LibHTTP/HttpRequest.h>
#include <LibTest/TestCase.h>

TEST_CASE(raw_request_method_resource_headers_and_body)
{
    auto input = "POST /example%20path?first=one?two HTTP/1.1\r\n"
                 "Host: localhost\r\n"
                 "cOnTeNt-LeNgTh: 4\r\n"
                 "X-Custom: value: with colon\r\n"
                 "\r\n"
                 "body"sv;
    auto request = HTTP::HttpRequest::from_raw_request(input.bytes());
    EXPECT(!request.is_error());
    if (request.is_error())
        return;

    EXPECT_EQ(request.value().method(), HTTP::HttpRequest::Method::POST);
    EXPECT_EQ(request.value().resource(), "/example%20path"sv);
    EXPECT_EQ(request.value().url().query(), "first=one?two"_string);
    EXPECT_EQ(request.value().headers().get("host"sv).value(), "localhost"sv);
    EXPECT_EQ(request.value().headers().get("x-custom"sv).value(), "value: with colon"sv);
    EXPECT_EQ(StringView { request.value().body().bytes() }, "body"sv);
}

TEST_CASE(raw_request_without_body)
{
    auto input = "GET /status HTTP/1.1\r\nHost: localhost\r\n\r\n"sv;
    auto request = HTTP::HttpRequest::from_raw_request(input.bytes());
    EXPECT(!request.is_error());
    if (request.is_error())
        return;

    EXPECT_EQ(request.value().method(), HTTP::HttpRequest::Method::GET);
    EXPECT_EQ(request.value().resource(), "/status"sv);
    EXPECT(request.value().body().is_empty());
}

TEST_CASE(raw_request_reports_partial_reads)
{
    auto input = "POST / HTTP/1.1\r\nContent-Length: 4\r\n\r\nbody"sv;
    for (size_t length = 0; length < input.length(); ++length) {
        auto request = HTTP::HttpRequest::from_raw_request(input.substring_view(0, length).bytes());
        EXPECT(request.is_error());
        if (request.is_error())
            EXPECT_EQ(request.error(), HTTP::HttpRequest::ParseError::RequestIncomplete);
    }
    EXPECT(!HTTP::HttpRequest::from_raw_request(input.bytes()).is_error());
}

TEST_CASE(response_status_and_header_lines)
{
    auto status = HTTP::parse_response_header_line("HTTP/1.1 299  Custom: reason \t\r\n"sv);
    EXPECT_EQ(status.kind, HTTP::ResponseHeaderLineKind::Status);
    EXPECT_EQ(status.first, "HTTP/1.1"sv);
    EXPECT_EQ(status.second, "Custom: reason"sv);

    auto status_without_reason = HTTP::parse_response_header_line("HTTP/2 200\r\n"sv);
    EXPECT_EQ(status_without_reason.kind, HTTP::ResponseHeaderLineKind::Status);
    EXPECT_EQ(status_without_reason.first, "HTTP/2"sv);
    EXPECT(status_without_reason.second.is_empty());

    auto header = HTTP::parse_response_header_line("X-Name \t:  two:parts\t\r\n"sv);
    EXPECT_EQ(header.kind, HTTP::ResponseHeaderLineKind::Header);
    EXPECT_EQ(header.first, "X-Name"sv);
    EXPECT_EQ(header.second, "two:parts"sv);

    EXPECT_EQ(HTTP::parse_response_header_line("\r\n"sv).kind, HTTP::ResponseHeaderLineKind::Empty);
}
