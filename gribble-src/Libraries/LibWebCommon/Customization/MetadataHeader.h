/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/StringView.h>
#include <LibWebCommon/Export.h>

namespace Web::Customization {

enum class MetadataKind { UserScript,
    UserStyle };

struct MetadataHeader {
    size_t comment_start;
    size_t content_start;
    size_t end_marker_start;
    size_t comment_end;
    bool uses_line_comments;
};

using MetadataHeaderError = Function<void(StringView code, StringView message, size_t line, size_t offset)>;
using ScriptDirectiveLine = Function<void(StringView text, size_t line)>;

// Script scanning stops after the first header and reports complete directive lines even on a later error.
// Styles must also check the trailing CSS for duplicates. Their directive values can span multiple lines.
WEBCOMMON_API Optional<MetadataHeader> scan_metadata_header(StringView, MetadataKind, MetadataHeaderError const&, ScriptDirectiveLine const& = {});

}
