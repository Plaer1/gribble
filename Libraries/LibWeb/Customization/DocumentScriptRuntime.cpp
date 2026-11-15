/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/QuickSort.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <LibGC/Heap.h>
#include <LibGC/Root.h>
#include <LibWeb/Customization/DocumentScriptRuntime.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/LocalNavigable.h>

namespace Web::Customization {

GC_DEFINE_ALLOCATOR(DocumentScriptRuntime);

static constexpr size_t installation_id_byte_limit = 128;

static String installation_incarnation_from_gm(StringView gm)
{
    if (gm.is_empty())
        return {};
    auto parsed = JsonParser::parse(gm);
    if (parsed.is_error() || !parsed.value().is_object())
        return {};
    auto data = parsed.value().as_object().get_object("data"sv);
    if (!data.has_value())
        return {};
    return data->get_string("installationIncarnation"sv).value_or(String {});
}

static bool is_valid_installation_id(StringView id)
{
    if (id.is_empty() || id.bytes().size() > installation_id_byte_limit)
        return false;
    for (auto byte : id.bytes()) {
        if (!((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '-' || byte == '_'))
            return false;
    }
    return true;
}

static bool is_valid_stage(DocumentScriptRunStage stage)
{
    switch (stage) {
    case DocumentScriptRunStage::Start:
    case DocumentScriptRunStage::End:
    case DocumentScriptRunStage::Idle:
        return true;
    }
    return false;
}

static u8 stage_index(DocumentScriptRunStage stage)
{
    switch (stage) {
    case DocumentScriptRunStage::Start:
        return 0;
    case DocumentScriptRunStage::End:
        return 1;
    case DocumentScriptRunStage::Idle:
        return 2;
    }
    VERIFY_NOT_REACHED();
}

DocumentScriptRuntime::Entry::Entry(DocumentScriptDescriptor&& descriptor, URLMatcher&& compiled_matcher, size_t descriptor_input_index)
    : installation_id(move(descriptor.installation_id))
    , installation_incarnation(installation_incarnation_from_gm(descriptor.gm.bytes_as_string_view()))
    , revision(descriptor.revision)
    , source(move(descriptor.source))
    , matcher(OwnPtr<URLMatcher>::lift(new URLMatcher(move(compiled_matcher))))
    , stage(descriptor.stage)
    , order(descriptor.order)
    , gm(move(descriptor.gm))
    , needs_values(descriptor.needs_values)
    , values_snapshot_present(descriptor.values_snapshot_present)
    , values(move(descriptor.values))
    , input_index(descriptor_input_index)
{
}

DocumentScriptRuntime::DocumentScriptRuntime(GC::Ref<DOM::Document> document, Vector<Entry> entries)
    : m_document(document)
    , m_entries(move(entries))
{
}

DocumentScriptRuntime::~DocumentScriptRuntime() = default;

ErrorOr<GC::Ref<DocumentScriptRuntime>> DocumentScriptRuntime::create(DOM::Document& document, Vector<DocumentScriptDescriptor> descriptors)
{
    if (descriptors.size() > maximum_descriptors)
        return Error::from_string_literal("Document script configuration exceeds 256 descriptors");
    if (!document.is_fully_active() || !document.window() || !document.browsing_context())
        return Error::from_string_literal("Cannot create a script runtime for an inactive document");

    HashTable<String> installation_ids;
    size_t total_source_bytes = 0;
    Vector<Entry> entries;
    entries.ensure_capacity(descriptors.size());

    for (size_t input_index = 0; input_index < descriptors.size(); ++input_index) {
        auto& descriptor = descriptors[input_index];
        if (!is_valid_installation_id(descriptor.installation_id.bytes_as_string_view()) || descriptor.revision == 0)
            return Error::from_string_literal("Document script descriptor has an invalid installation identity or revision");
        if (installation_ids.set(descriptor.installation_id) != AK::HashSetResult::InsertedNewEntry)
            return Error::from_string_literal("Document script configuration contains duplicate installation IDs");
        auto source_bytes = descriptor.source.bytes().size();
        if (source_bytes > maximum_source_bytes || source_bytes > maximum_total_source_bytes - min(total_source_bytes, maximum_total_source_bytes))
            return Error::from_string_literal("Document script source exceeds its per-script or aggregate byte limit");
        total_source_bytes += source_bytes;
        if (!is_valid_stage(descriptor.stage))
            return Error::from_string_literal("Document script descriptor has an invalid run stage");
        if (descriptor.needs_values != descriptor.values_snapshot_present)
            return Error::from_string_literal("Document script is missing its complete stored-value snapshot");
        if (!descriptor.needs_values && !descriptor.values.is_empty())
            return Error::from_string_literal("Document script has values without value API admission");

        auto matcher = URLMatcher::create(move(descriptor.patterns));
        if (matcher.is_error())
            return Error::from_string_literal("Document script URL match configuration is invalid");
        entries.append(Entry(move(descriptor), matcher.release_value(), input_index));
    }

    quick_sort(entries, [](Entry const& a, Entry const& b) {
        if (stage_index(a.stage) != stage_index(b.stage))
            return stage_index(a.stage) < stage_index(b.stage);
        if (a.order != b.order)
            return a.order < b.order;
        return a.input_index < b.input_index;
    });

    auto runtime = GC::Heap::the().allocate<DocumentScriptRuntime>(document, move(entries));
    return runtime;
}

void DocumentScriptRuntime::visit_edges(Cell::Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_document);
    for (auto& entry : m_entries)
        visitor.visit(entry.world);
}

bool DocumentScriptRuntime::document_is_active() const
{
    if (m_is_detached || !m_document->is_fully_active())
        return false;
    auto browsing_context = m_document->browsing_context();
    if (!browsing_context || browsing_context->active_document() != m_document.ptr())
        return false;
    auto navigable = m_document->navigable();
    return navigable && navigable->active_document().ptr() == m_document.ptr();
}

void DocumentScriptRuntime::append_diagnostic(StringView installation_id, u32 revision, DocumentScriptRunStage stage, StringView code)
{
    if (m_diagnostics.size() >= maximum_diagnostics)
        return;
    m_diagnostics.append({ MUST(String::from_utf8(installation_id)), revision, stage, MUST(String::from_utf8(code)) });
}

ErrorOr<void> DocumentScriptRuntime::run_stage(DocumentScriptRunStage stage)
{
    if (!is_valid_stage(stage))
        return Error::from_string_literal("Document script stage is invalid");
    if (m_is_detached)
        return Error::from_string_literal("Document script runtime is detached");
    if (m_stage_is_running)
        return Error::from_string_literal("A document script stage is already running");
    if (!document_is_active())
        return Error::from_string_literal("Document script runtime document is no longer fully active");

    auto requested_stage_index = stage_index(stage);
    if (requested_stage_index < m_next_stage_index)
        return {};
    if (requested_stage_index != m_next_stage_index)
        return Error::from_string_literal("Document script stages must run in Start, End, Idle order");

    auto browsing_context = m_document->browsing_context();
    URLMatcherFrameContext frame_context {
        .is_subframe = !browsing_context->is_top_level(),
        .allow_inherited_about_match = false,
        .trusted_initiator_url = {},
    };

    Vector<size_t> matching_entries;
    for (size_t index = 0; index < m_entries.size(); ++index) {
        auto const& entry = m_entries[index];
        if (entry.stage != stage || entry.attempted || entry.revoked)
            continue;
        auto matches = entry.matcher->matches(m_document->url(), frame_context);
        if (matches.is_error())
            return Error::from_string_literal("Document script URL matching failed closed");
        if (matches.release_value()) {
            matching_entries.append(index);
        } else {
            append_diagnostic(entry.installation_id, entry.revision, stage, "script-not-matched"sv);
        }
    }

    m_stage_is_running = true;
    for (auto& entry : m_entries) {
        if (entry.stage == stage)
            entry.attempted = true;
    }

    for (auto entry_index : matching_entries) {
        auto& entry = m_entries[entry_index];
        if (m_is_detached || entry.revoked)
            continue;
        if (!document_is_active()) {
            append_diagnostic(entry.installation_id, entry.revision, stage, "document-became-inactive"sv);
            break;
        }

        if (!entry.world) {
            auto world = ScriptWorld::create(*m_document);
            if (world.is_exception()) {
                append_diagnostic(entry.installation_id, entry.revision, stage, "world-creation-failed"sv);
                continue;
            }
            entry.world = world.release_value();
        }

        if (!entry.gm.is_empty()) {
            auto require_sources = entry.world->install_gm_api(entry.installation_id, entry.gm, entry.values);
            entry.gm = {};
            entry.values.clear();
            if (require_sources.is_error()) {
                append_diagnostic(entry.installation_id, entry.revision, stage, "gm-api-install-failed"sv);
                continue;
            }
            bool require_failed = false;
            for (auto const& require_source : require_sources.value()) {
                auto require_text = Utf16String::from_utf8(require_source.bytes_as_string_view());
                auto require_completion = entry.world->run(require_text);
                if (require_completion.is_error() || require_completion.value().type() == JS::Completion::Type::Throw) {
                    require_failed = true;
                    break;
                }
            }
            if (require_failed) {
                append_diagnostic(entry.installation_id, entry.revision, stage, "require-threw"sv);
                continue;
            }
        }

        auto source = Utf16String::from_utf8(entry.source.bytes_as_string_view());
        auto completion = entry.world->run(source);
        if (completion.is_error()) {
            append_diagnostic(entry.installation_id, entry.revision, stage, "world-run-refused"sv);
            continue;
        }
        if (completion.value().type() == JS::Completion::Type::Throw)
            append_diagnostic(entry.installation_id, entry.revision, stage, "script-threw"sv);
        else
            append_diagnostic(entry.installation_id, entry.revision, stage, "script-ran"sv);
    }

    m_stage_is_running = false;
    ++m_next_stage_index;
    return {};
}

bool DocumentScriptRuntime::has_installation(StringView installation_id) const
{
    for (auto const& entry : m_entries) {
        if (entry.installation_id == installation_id)
            return true;
    }
    return false;
}

void DocumentScriptRuntime::revoke_installation(StringView installation_id, StringView expected_incarnation)
{
    if (expected_incarnation.is_empty())
        return;
    auto self_root = GC::make_root(*this);
    Vector<GC::Root<ScriptWorld>> worlds_to_detach;
    for (auto& entry : m_entries) {
        if (entry.installation_id != installation_id || entry.installation_incarnation != expected_incarnation || entry.revoked)
            continue;
        entry.revoked = true;
        entry.source = {};
        entry.gm = {};
        if (entry.world) {
            worlds_to_detach.append(GC::make_root(*entry.world));
            entry.world = {};
        }
    }
    for (auto& world : worlds_to_detach)
        world->detach();
}

void DocumentScriptRuntime::detach()
{
    if (m_is_detached)
        return;
    auto self_root = GC::make_root(*this);
    m_is_detached = true;
    Vector<GC::Root<ScriptWorld>> worlds_to_detach;
    for (auto& entry : m_entries) {
        entry.revoked = true;
        entry.source = {};
        entry.gm = {};
        if (entry.world) {
            worlds_to_detach.append(GC::make_root(*entry.world));
            entry.world = {};
        }
    }
    for (auto& world : worlds_to_detach)
        world->detach();
}

ErrorOr<String> serialize_document_script_execution_diagnostics(DocumentScriptRunStage stage, ReadonlySpan<DocumentScriptDiagnostic const> diagnostics)
{
    constexpr size_t maximum_encoded_bytes = 64 * 1024;
    if (!is_valid_stage(stage) || diagnostics.size() > DocumentScriptRuntime::maximum_diagnostics)
        return Error::from_string_literal("Invalid userscript execution diagnostics");

    JsonArray issues;
    for (auto const& diagnostic : diagnostics) {
        if (diagnostic.stage != stage)
            continue;
        JsonObject issue;
        issue.set("id"sv, diagnostic.installation_id);
        issue.set("revision"sv, diagnostic.revision);
        issue.set("code"sv, diagnostic.code);
        issues.must_append(move(issue));
    }
    JsonObject root;
    root.set("version"sv, 1);
    root.set("stage"sv, stage_index(stage));
    root.set("issues"sv, move(issues));
    auto encoded = root.serialized();
    if (encoded.bytes().size() > maximum_encoded_bytes)
        return Error::from_string_literal("Userscript execution diagnostics exceed the report limit");
    return encoded;
}

}
