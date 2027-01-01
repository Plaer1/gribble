/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibHTTP/HeaderList.h>
#include <LibTest/TestCase.h>
#include <LibURL/Origin.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Loader/DownloadFilename.h>

static URL::URL parse_url(StringView input)
{
    auto url = URL::Parser::basic_parse(input);
    VERIFY(url.has_value());
    return url.release_value();
}

static NonnullRefPtr<HTTP::HeaderList> headers(StringView value)
{
    return HTTP::HeaderList::create({ { "Content-Disposition"sv, value } });
}

TEST_CASE(bittorrent_response_keeps_metadata_extension)
{
    auto metadata = HTTP::HeaderList::create({ { "Content-Type"sv, "Application/X-Bittorrent; charset=binary"sv } });
    EXPECT_EQ(Web::HTML::suggested_download_filename(parse_url("https://example.org/get?id=123"sv), *metadata, {}, {}), "get.torrent"sv);
    EXPECT_EQ(Web::HTML::suggested_download_filename(parse_url("https://example.org/file.TORRENT"sv), *metadata, {}, {}), "file.TORRENT"sv);
}

TEST_CASE(content_disposition_attachment_and_inline)
{
    auto attachment = Web::HTML::parse_content_disposition(*headers("attachment; filename=report.txt"sv));
    EXPECT(attachment.is_attachment);
    EXPECT_EQ(attachment.filename, Optional<ByteString> { ByteString::copy("report.txt"sv.bytes()) });

    auto inline_disposition = Web::HTML::parse_content_disposition(*headers("inline; filename=page.html"sv));
    EXPECT(!inline_disposition.is_attachment);
    EXPECT_EQ(inline_disposition.filename, Optional<ByteString> { ByteString::copy("page.html"sv.bytes()) });
}

TEST_CASE(content_disposition_quoted_semicolons_and_escapes)
{
    auto disposition = Web::HTML::parse_content_disposition(*headers("attachment; filename=\"a; b\\\"c.txt\""sv));
    EXPECT(disposition.is_attachment);
    EXPECT_EQ(disposition.filename, Optional<ByteString> { ByteString::copy("a; b\"c.txt"sv.bytes()) });
}

TEST_CASE(content_disposition_extended_filename_takes_precedence)
{
    auto disposition = Web::HTML::parse_content_disposition(*headers("attachment; filename=plain.txt; filename*=UTF-8''caf%C3%A9.txt"sv));
    EXPECT_EQ(disposition.filename, Optional<ByteString> { ByteString::copy("caf\xc3\xa9.txt"sv.bytes()) });
}

TEST_CASE(suggested_filename_uses_url_basename_without_disposition)
{
    auto url = parse_url("https://example.test/files/report.pdf?download=1"sv);
    auto filename = Web::HTML::suggested_download_filename(url, *HTTP::HeaderList::create(), {}, {});
    EXPECT_EQ(filename, "report.pdf"sv);
}

TEST_CASE(suggested_filename_respects_interface_origin_and_attachment)
{
    auto response_url = parse_url("https://downloads.test/server-name.bin"sv);
    auto same_origin = response_url.origin();
    auto inline_headers = headers("inline; filename=server.html"sv);

    auto proposed = ByteString::copy("client.txt"sv.bytes());
    auto same_origin_name = Web::HTML::suggested_download_filename(response_url, *headers("inline"sv), proposed, Optional<URL::Origin> { same_origin });
    EXPECT_EQ(same_origin_name, "client.txt"sv);

    auto other_origin = parse_url("https://caller.test/"sv).origin();
    auto cross_origin_inline = Web::HTML::suggested_download_filename(response_url, *inline_headers, proposed, Optional<URL::Origin> { other_origin });
    EXPECT_EQ(cross_origin_inline, "server.html"sv);

    auto attachment = headers("attachment"sv);
    auto cross_origin_attachment = Web::HTML::suggested_download_filename(response_url, *attachment, proposed, Optional<URL::Origin> { other_origin });
    EXPECT_EQ(cross_origin_attachment, "client.txt"sv);
}

TEST_CASE(suggested_filename_sanitizes_path_separators_and_nul)
{
    auto filename = Web::sanitize_suggested_download_filename(ByteString::copy("folder/file\\name.txt"sv.bytes()));
    EXPECT_EQ(filename, "file_name.txt"sv);

    StringBuilder builder;
    builder.append("bad"sv);
    builder.append('\0');
    builder.append("name.txt"sv);
    auto with_nul = Web::sanitize_suggested_download_filename(builder.to_byte_string());
    EXPECT_EQ(with_nul, "bad_name.txt"sv);
}

TEST_CASE(suggested_filename_truncates_utf8_at_255_bytes_and_preserves_extension)
{
    StringBuilder builder;
    for (size_t i = 0; i < 130; ++i)
        builder.append("é"sv);
    builder.append(".txt"sv);
    auto input = MUST(builder.to_string()).to_byte_string();
    auto output = Web::sanitize_suggested_download_filename(move(input));
    EXPECT(output.bytes().size() <= Web::maximum_filename_byte_length);
    EXPECT(output.bytes_as_string_view().ends_with(".txt"sv));
    EXPECT(!String::from_utf8(output.bytes()).is_error());
}

TEST_CASE(sanitize_suggested_download_filename_replaces_invalid_utf8)
{
    EXPECT_EQ(Web::sanitize_suggested_download_filename("file-\xff\xfe.bin"sv), "file-\xef\xbf\xbd\xef\xbf\xbd.bin"sv);
}

TEST_CASE(sanitize_suggested_download_filename_keeps_valid_utf8)
{
    EXPECT_EQ(Web::sanitize_suggested_download_filename("caf\xc3\xa9.txt"sv), "caf\xc3\xa9.txt"sv);
}

TEST_CASE(suggested_download_filename_uses_inline_filename_of_cross_origin_response)
{
    auto url = URL::Parser::basic_parse("https://assets.example/3f2b9c1e-7a4d-4e0b-9c55"sv).release_value();
    auto interface_origin = URL::Parser::basic_parse("https://example.com/"sv)->origin();
    auto headers = HTTP::HeaderList::create({ { "Content-Disposition", "inline; filename=archive.zip" } });

    ByteString proposed_filename = "proposed.zip"sv;

    EXPECT_EQ(Web::suggested_download_filename(url, *headers, {}, interface_origin), "archive.zip"sv);
    EXPECT_EQ(Web::suggested_download_filename(url, *headers, proposed_filename, interface_origin), "archive.zip"sv);
}

TEST_CASE(suggested_download_filename_uses_url_of_cross_origin_response_without_filename)
{
    auto url = URL::Parser::basic_parse("https://assets.example/file.bin"sv).release_value();
    auto interface_origin = URL::Parser::basic_parse("https://example.com/"sv)->origin();
    auto headers = HTTP::HeaderList::create({ { "Content-Disposition", "inline" } });
    ByteString proposed_filename = "proposed.zip"sv;

    EXPECT_EQ(Web::suggested_download_filename(url, *headers, proposed_filename, interface_origin), "file.bin"sv);

    auto empty_filename_headers = HTTP::HeaderList::create({ { "Content-Disposition", "inline; filename=\"\"" } });
    EXPECT_EQ(Web::suggested_download_filename(url, *empty_filename_headers, {}, interface_origin), "file.bin"sv);
}

TEST_CASE(suggested_download_filename_treats_empty_filename_as_absent)
{
    auto url = URL::Parser::basic_parse("https://example.com/file.bin"sv).release_value();
    auto interface_origin = url.origin();
    ByteString proposed = "proposed.zip"sv;

    for (auto value : { "inline; filename=\"\""sv, "attachment; filename=\"\""sv, "inline; filename*=UTF-8''"sv }) {
        auto headers = HTTP::HeaderList::create({ { "Content-Disposition", value } });
        EXPECT_EQ(Web::suggested_download_filename(url, *headers, {}, interface_origin), "file.bin"sv);
        EXPECT_EQ(Web::suggested_download_filename(url, *headers, proposed, interface_origin), "proposed.zip"sv);
    }

    auto value = "inline; filename=archive.zip; filename*=UTF-8''"sv;
    auto headers = HTTP::HeaderList::create({ { "Content-Disposition", value } });
    EXPECT_EQ(Web::suggested_download_filename(url, *headers, {}, interface_origin), "archive.zip"sv);
}
