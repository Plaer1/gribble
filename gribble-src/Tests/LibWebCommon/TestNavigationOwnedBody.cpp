/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/MemoryStream.h>
#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/BodyLimits.h>
#include <LibWebCommon/HTML/NavigationParamsDescriptor.h>

using namespace Web::HTML;

static ErrorOr<NavigationResponseDescriptor> round_trip(NavigationResponseDescriptor const& response)
{
    IPC::MessageBuffer message;
    IPC::Encoder encoder { message };
    TRY(encoder.encode(response));
    Queue<IPC::Attachment> attachments;
    for (auto& attachment : message.take_attachments())
        attachments.enqueue(move(attachment));
    FixedMemoryStream stream { message.data().span() };
    IPC::Decoder decoder { stream, attachments };
    return decoder.decode<NavigationResponseDescriptor>();
}

static ErrorOr<NavigationResponseBody> decode_body_from(IPC::MessageBuffer& message)
{
    Queue<IPC::Attachment> attachments;
    for (auto& attachment : message.take_attachments())
        attachments.enqueue(move(attachment));
    FixedMemoryStream stream { message.data().span() };
    IPC::Decoder decoder { stream, attachments };
    return decoder.decode<NavigationResponseBody>();
}

static ByteBuffer bytes_of_size(size_t size, u8 value = 0x5a)
{
    auto buffer = MUST(ByteBuffer::create_uninitialized(size));
    __builtin_memset(buffer.data(), value, size);
    return buffer;
}

static NavigationResponseDescriptor response_with_body(NavigationResponseBody body)
{
    NavigationResponseDescriptor response {};
    response.body = move(body);
    return response;
}

TEST_CASE(browser_owned_navigation_body_round_trips_in_response_descriptor)
{
    auto prefix = bytes_of_size(Web::Fetch::Infrastructure::MAX_SNIFF_BYTES);
    NavigationResponseBodyHandle handle {};
    handle.request_server_client_id = 0;
    handle.request_server_request_id = 0;
    handle.request_server_top_level_site = "example.test"_utf16;
    handle.devtools_request_id = 42;
    BrowserOwnedNavigationResponseBodyHandle owned_body { .handle = move(handle), .prefix = move(prefix) };
    auto response = response_with_body(move(owned_body));

    auto decoded = MUST(round_trip(response));
    EXPECT_EQ(decoded.body.index(), 3uz);
    auto const& body = decoded.body.get<BrowserOwnedNavigationResponseBodyHandle>();
    EXPECT_EQ(body.handle.request_server_client_id, 0);
    EXPECT_EQ(body.handle.request_server_request_id, 0u);
    EXPECT_EQ(body.handle.request_server_top_level_site, Optional<Utf16String> { "example.test"_utf16 });
    EXPECT_EQ(body.handle.devtools_request_id, Optional<u64> { 42 });
    EXPECT_EQ(body.prefix.size(), Web::Fetch::Infrastructure::MAX_SNIFF_BYTES);
    EXPECT_EQ(body.prefix.bytes()[0], 0x5a);
    EXPECT_EQ(body.prefix.bytes().last(), 0x5a);
}

TEST_CASE(browser_owned_navigation_body_accepts_absent_site_empty_prefix_and_exact_site_bound)
{
    NavigationResponseBodyHandle absent_handle {};
    absent_handle.request_server_client_id = 0;
    absent_handle.request_server_request_id = 0;
    auto absent_site = response_with_body(BrowserOwnedNavigationResponseBodyHandle { .handle = move(absent_handle), .prefix = {} });
    auto decoded_absent = MUST(round_trip(absent_site));
    auto const& absent_body = decoded_absent.body.get<BrowserOwnedNavigationResponseBodyHandle>();
    EXPECT(!absent_body.handle.request_server_top_level_site.has_value());
    EXPECT(absent_body.prefix.is_empty());

    StringBuilder site_builder;
    site_builder.append_repeated('s', 16 * 1024);
    auto site_string = MUST(site_builder.to_string());
    NavigationResponseBodyHandle exact_site_handle {};
    exact_site_handle.request_server_client_id = 0;
    exact_site_handle.request_server_top_level_site = Utf16String::from_utf8(site_string.bytes_as_string_view());
    auto exact_site = response_with_body(BrowserOwnedNavigationResponseBodyHandle { .handle = move(exact_site_handle), .prefix = {} });
    auto decoded_exact_site = MUST(round_trip(exact_site));
    EXPECT_EQ(decoded_exact_site.body.get<BrowserOwnedNavigationResponseBodyHandle>().handle.request_server_top_level_site->length_in_code_units(), 16 * 1024uz);
}

TEST_CASE(navigation_response_body_legacy_variant_indexes_are_unchanged)
{
    Vector<NavigationResponseBody> bodies;
    bodies.append(Empty {});
    NavigationResponseBodyHandle handle {};
    handle.request_server_client_id = 1;
    handle.request_server_request_id = 2;
    bodies.append(move(handle));
    bodies.append(bytes_of_size(3));

    for (size_t index = 0; index < bodies.size(); ++index) {
        auto response = response_with_body(bodies[index]);
        auto decoded = MUST(round_trip(response));
        EXPECT_EQ(decoded.body.index(), index);
    }
}

TEST_CASE(browser_owned_navigation_body_encoder_rejects_invalid_fields)
{
    auto encode_body = [](BrowserOwnedNavigationResponseBodyHandle body) {
        auto response = response_with_body(move(body));
        return round_trip(response);
    };

    NavigationResponseBodyHandle negative_handle {};
    negative_handle.request_server_client_id = -1;
    EXPECT(encode_body(BrowserOwnedNavigationResponseBodyHandle { .handle = move(negative_handle), .prefix = {} }).is_error());

    NavigationResponseBodyHandle prefix_handle {};
    prefix_handle.request_server_client_id = 0;
    EXPECT(encode_body(BrowserOwnedNavigationResponseBodyHandle { .handle = move(prefix_handle), .prefix = bytes_of_size(Web::Fetch::Infrastructure::MAX_SNIFF_BYTES + 1) }).is_error());

    StringBuilder site_builder;
    site_builder.append_repeated('s', 16 * 1024 + 1);
    auto oversized_site_string = MUST(site_builder.to_string());
    NavigationResponseBodyHandle site_handle {};
    site_handle.request_server_client_id = 0;
    site_handle.request_server_top_level_site = Utf16String::from_utf8(oversized_site_string.bytes_as_string_view());
    EXPECT(encode_body(BrowserOwnedNavigationResponseBodyHandle { .handle = move(site_handle), .prefix = {} }).is_error());
}

TEST_CASE(browser_owned_navigation_body_decoder_rejects_oversized_announced_values_before_payload)
{
    auto malformed_body = [](bool oversized_site) {
        IPC::MessageBuffer message;
        IPC::Encoder encoder { message };
        MUST(encoder.encode(static_cast<NavigationResponseBody::IndexType>(3)));
        MUST(encoder.encode(0));
        MUST(encoder.encode(static_cast<u64>(0)));
        MUST(encoder.encode(oversized_site));
        if (oversized_site) {
            // Utf16String encodes its ASCII marker before the bounded code-unit count.
            MUST(encoder.encode(true));
            MUST(encoder.encode_size(16 * 1024 + 1));
        } else {
            MUST(encoder.encode(false)); // No DevTools request ID.
            MUST(encoder.encode_size(Web::Fetch::Infrastructure::MAX_SNIFF_BYTES + 1));
        }
        return message;
    };

    auto oversized_prefix = malformed_body(false);
    EXPECT(decode_body_from(oversized_prefix).is_error());
    auto oversized_site = malformed_body(true);
    EXPECT(decode_body_from(oversized_site).is_error());

    IPC::MessageBuffer negative_client_message;
    IPC::Encoder encoder { negative_client_message };
    MUST(encoder.encode(static_cast<NavigationResponseBody::IndexType>(3)));
    MUST(encoder.encode(-1));
    EXPECT(decode_body_from(negative_client_message).is_error());
}
