/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Customization/MetadataHeader.h>
#include <LibWebCommon/RustFFI.h>

namespace Web::Customization {

Optional<MetadataHeader> scan_metadata_header(StringView source, MetadataKind kind, MetadataHeaderError const& on_error, ScriptDirectiveLine const& on_directive)
{
    struct Visitor {
        StringView source;
        MetadataHeaderError const& error;
        ScriptDirectiveLine const& directive;
    } visitor { source, on_error, on_directive };

    auto bounds = FFI::customization_scan_header(source.bytes(), kind == MetadataKind::UserStyle, &visitor, [](void* ptr, FFI::MetadataHeaderEvent event, size_t start, size_t end, size_t line) {
        auto& visitor = *static_cast<Visitor*>(ptr);
        using enum FFI::MetadataHeaderEvent;
        switch (event) {
        case Directive:
            if (visitor.directive)
                visitor.directive(visitor.source.substring_view(start, end - start), line);
            return;
        case ScriptUnexpectedEnd:
            return visitor.error("unexpected-end"sv, "Found ==/UserScript== without an open metadata block"sv, line, start);
        case ScriptTrailingText:
            return visitor.error("unexpected-end"sv, "Only whitespace may follow ==/UserScript== inside the metadata comment"sv, line, start);
        case ScriptNestedHeader:
            return visitor.error("duplicate-block"sv, "Nested ==UserScript== blocks are not accepted"sv, line, start);
        case ScriptMissingHeader:
            return visitor.error("missing-block"sv, "No ==UserScript== metadata block was found"sv, line, start);
        case ScriptUnterminated:
            return visitor.error("unterminated-block"sv, "==UserScript== block has no ==/UserScript== terminator"sv, line, start);
        case ScriptHeaderTooLarge:
            return visitor.error("metadata-too-large"sv, "Userscript metadata block exceeds the 256 KiB limit"sv, line, start);
        case ScriptTooManyDirectives:
            return visitor.error("too-many-directives"sv, "Userscript metadata exceeds the 4096 directive limit"sv, line, start);
        case StyleUnterminatedComment:
            return visitor.error("unterminated-comment"sv, "Unterminated CSS comment"sv, line, start);
        case StyleMissingEnd:
            return visitor.error("missing-end-marker"sv, "UserCSS metadata is missing ==/UserStyle=="sv, line, start);
        case StyleDuplicateHeader:
            return visitor.error("duplicate-metadata-block"sv, "Only one UserCSS metadata block is supported"sv, line, start);
        case StyleMissingHeader:
            return visitor.error("missing-metadata"sv, "Could not find a UserCSS metadata comment"sv, line, start);
        }
        VERIFY_NOT_REACHED();
    });
    if (!bounds.comment_end)
        return {};
    return MetadataHeader { bounds.comment_start, bounds.content_start, bounds.end_marker_start, bounds.comment_end, bounds.uses_line_comments };
}

}
