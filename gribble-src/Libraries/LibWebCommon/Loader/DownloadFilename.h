/*
 * Copyright (c) 2026, Tim Ledbetter <tim.ledbetter@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Optional.h>
#include <LibWebCommon/Export.h>
#include <LibHTTP/HeaderList.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>

namespace Web {

inline constexpr size_t maximum_filename_byte_length = 255;

WEBCOMMON_API ByteString truncate_filename_to_byte_length(ByteString, size_t maximum_byte_length);
WEBCOMMON_API ByteString sanitize_suggested_download_filename(ByteString);
// The filename with " (index)" before its extension, shortened to fit the maximum filename length.
WEBCOMMON_API ByteString numbered_download_filename(ByteString const& filename, u64 index);

}

namespace Web::HTML {

struct ContentDispositionInfo {
    bool is_attachment { false };
    Optional<ByteString> filename;
};

WEBCOMMON_API ContentDispositionInfo parse_content_disposition(HTTP::HeaderList const&);
WEBCOMMON_API ByteString suggested_download_filename(URL::URL const&, HTTP::HeaderList const&, Optional<ByteString> const&, Optional<URL::Origin> const&);

}
