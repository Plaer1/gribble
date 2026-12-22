/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <LibURL/Forward.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/Forward.h>

namespace WebView {

inline constexpr size_t max_search_form_bytes = 4 * 1024 * 1024;

// The caller has already encoded the fields as application/x-www-form-urlencoded.
WEBVIEW_API ErrorOr<Web::HTML::PreparedNavigationDescriptor> prepare_search_form_navigation(URL::URL, ByteBuffer);

}
