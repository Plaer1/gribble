/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/JsonValue.h>
#include <LibWebView/Export.h>

namespace Hub {

class View;

class DownloadCandidateCollector {
public:
    // Collects from the source document and all currently hosted frame documents.
    // Completion receives { ok, candidates, sourceUrl, pageTitle, errors? }.
    static void collect(View&, bool selection_only, bool text_links, Function<void(JsonValue)> completion);
};

}
