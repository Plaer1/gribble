/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibFetch/Export.h>
#include <LibHTTP/HeaderList.h>
#include <LibURL/Forward.h>

namespace Web {

StringView ui_locale();
ByteString localized_ui_string(StringView);

// A response the browser makes from its own resources.
struct LocalResource {
    ByteBuffer data;
    NonnullRefPtr<HTTP::HeaderList> response_headers;
};

// The page an about: URL other than about:blank names.
FETCH_API ErrorOr<LocalResource, ByteString> load_about_page(URL::URL const&, Optional<String> const& settings_font_family = {}, Optional<u8> settings_font_size = {});

// The resource a resource: URL names, or a listing of the directory it names.
FETCH_API ErrorOr<LocalResource, ByteString> load_resource(URL::URL const&);

}
