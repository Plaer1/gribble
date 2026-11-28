/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebView/Customization/DocumentScriptSnapshot.h>
#include <LibWebView/Customization/UserscriptMetadata.h>

namespace WebView::Customization {

static constexpr size_t MAX_INSTALLATIONS_PER_PAGE = 100;
static constexpr size_t MAX_DOCUMENT_SCRIPTS = 256;
static constexpr size_t MAX_SCRIPT_SOURCE_BYTES = 2 * 1024 * 1024;
static constexpr size_t MAX_TOTAL_SOURCE_BYTES = 16 * 1024 * 1024;

static DocumentScriptSnapshot rejected(StringView installation_id, StringView code)
{
    return {
        .descriptors = {},
        .issue = DocumentScriptSnapshotIssue {
            .installation_id = MUST(String::from_utf8(installation_id)),
            .code = MUST(String::from_utf8(code)),
        },
    };
}

static Optional<Web::Customization::WireDocumentScriptRunStage> map_stage(RunAt run_at)
{
    switch (run_at) {
    case RunAt::DocumentStart:
        return Web::Customization::WireDocumentScriptRunStage::Start;
    case RunAt::DocumentEnd:
        return Web::Customization::WireDocumentScriptRunStage::End;
    case RunAt::Idle:
        return Web::Customization::WireDocumentScriptRunStage::Idle;
    }
    return {};
}

static bool has_unsupported_execution_metadata(Metadata const& metadata)
{
    return !metadata.grants.is_empty()
        || !metadata.connects.is_empty()
        || !metadata.require_urls.is_empty()
        || !metadata.resources.is_empty()
        || !metadata.unknown_directives.is_empty();
}

ErrorOr<DocumentScriptSnapshot> build_document_script_snapshot(Manager& manager)
{
    DocumentScriptSnapshot snapshot;
    size_t offset = 0;
    size_t total_source_bytes = 0;
    while (true) {
        auto summaries = TRY(manager.list(offset, MAX_INSTALLATIONS_PER_PAGE));
        if (summaries.is_empty())
            break;

        for (auto const& summary : summaries) {
            if (!summary.enabled)
                continue;
            if (summary.kind != Kind::Script)
                continue;
            if (summary.active_revision == 0)
                return rejected(summary.id, "active-revision-missing"sv);
            if (snapshot.descriptors.size() >= MAX_DOCUMENT_SCRIPTS)
                return rejected(summary.id, "document-script-count-limit"sv);

            auto active = TRY(manager.active(summary.id));
            if (!active.has_value() || !active->is_active || active->revision != summary.active_revision)
                return rejected(summary.id, "active-revision-changed-during-snapshot"sv);
            auto const& installation = active->installation;
            if (installation.kind != Kind::Script)
                return rejected(summary.id, "active-kind-changed-during-snapshot"sv);
            if (!installation.enabled)
                return rejected(summary.id, "enabled-state-changed-during-snapshot"sv);
            auto source_bytes = installation.source.bytes().size();
            if (source_bytes > MAX_SCRIPT_SOURCE_BYTES || source_bytes > MAX_TOTAL_SOURCE_BYTES - min(total_source_bytes, MAX_TOTAL_SOURCE_BYTES))
                return rejected(summary.id, "document-script-source-limit"sv);
            total_source_bytes += source_bytes;

            auto parsed = parse_userscript_metadata(installation.source);
            if (!parsed.metadata.has_value())
                return rejected(summary.id, "userscript-metadata-invalid"sv);
            auto const& metadata = *parsed.metadata;
            if (has_unsupported_execution_metadata(metadata))
                return rejected(summary.id, "userscript-requests-unsupported-capability-or-metadata"sv);
            if (!installation.grants.is_empty() || !installation.dependencies.is_empty())
                return rejected(summary.id, "stored-capability-or-dependency-state-unsupported"sv);
            auto stage = map_stage(metadata.run_at);
            if (!stage.has_value())
                return rejected(summary.id, "userscript-run-at-unsupported"sv);

            snapshot.descriptors.append({
                .installation_id = installation.id,
                .revision = active->revision,
                .source = installation.source,
                .patterns = {
                    .matches = metadata.matches,
                    .includes = metadata.includes,
                    .excludes = metadata.excludes,
                    .exclude_matches = metadata.exclude_matches,
                    .noframes = metadata.noframes,
                },
                .stage = *stage,
                .order = installation.order,
            });
        }
        offset += summaries.size();
        if (summaries.size() < MAX_INSTALLATIONS_PER_PAGE)
            break;
    }

    auto encoded = Web::Customization::serialize_wire_document_script_descriptors(snapshot.descriptors);
    if (encoded.is_error())
        return rejected(snapshot.descriptors.is_empty() ? StringView {} : snapshot.descriptors.last().installation_id.bytes_as_string_view(), "document-script-snapshot-codec-rejected-data"sv);
    return snapshot;
}

}
