/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <LibURL/URL.h>
#include <LibWebView/Forward.h>

class QSettings;

namespace Ladybird::TidalRoute {

struct Destination {
    String kind;
    String id;
    URL::URL original_url;
};

void initialize(StringView profile_data_directory);
QSettings& settings();
bool fixture_mode();
bool enabled();
bool set_enabled(bool);
Optional<Destination> from_item(StringView kind, StringView id);
Optional<Destination> from_page_url(URL::URL const&);
Optional<URL::URL> redirect(URL::URL const&, WebView::IsPrivate);

}
