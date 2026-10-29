/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <LibDatabase/Database.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Profile.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/CustomizationUI.h>

namespace WebView {

static constexpr size_t MAX_MANAGER_FRAME_BYTES = 13 * 1024 * 1024;
static constexpr size_t MAX_REQUEST_ID_BYTES = 64;
static constexpr size_t MAX_RESPONSE_ERROR_BYTES = 1024;

static Optional<Customization::Kind> kind_from_json(JsonValue const& value)
{
    if (!value.is_string())
        return {};
    if (value.as_string() == "script"sv)
        return Customization::Kind::Script;
    if (value.as_string() == "style"sv)
        return Customization::Kind::Style;
    return {};
}

static StringView kind_name(Customization::Kind kind)
{
    return kind == Customization::Kind::Script ? "script"sv : "style"sv;
}

template<typename StringType>
static bool valid_request_id(Optional<StringType> const& request_id)
{
    if (!request_id.has_value() || request_id->is_empty() || request_id->bytes().size() > MAX_REQUEST_ID_BYTES)
        return false;
    for (auto ch : request_id->bytes()) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'))
            return false;
    }
    return true;
}

static String bounded_error_text(StringView operation, Error const& error)
{
    auto text = MUST(String::formatted("{}: {}", operation, error.string_literal()));
    auto length = min(text.bytes().size(), MAX_RESPONSE_ERROR_BYTES);
    while (length > 0) {
        auto bounded = String::from_utf8(text.bytes().slice(0, length));
        if (!bounded.is_error())
            return bounded.release_value();
        --length;
    }
    if (text.bytes().size() > MAX_RESPONSE_ERROR_BYTES)
        return "Customization operation failed"_string;
    return text;
}

static String bounded_message(StringView message)
{
    auto length = min(message.bytes().size(), MAX_RESPONSE_ERROR_BYTES);
    while (length > 0) {
        auto bounded = String::from_utf8(message.bytes().slice(0, length));
        if (!bounded.is_error())
            return bounded.release_value();
        --length;
    }
    return {};
}

static void append_preview(JsonObject& object, Customization::SourcePreview const& preview)
{
    object.set("kind"sv, kind_name(preview.kind));
    object.set("name"sv, preview.name);
    object.set("version"sv, preview.version);
    object.set("description"sv, preview.description);
    object.set("valid"sv, preview.valid);
    object.set("executionStatus"sv, "Unavailable: execution integration is not connected"sv);

    JsonArray grants;
    for (auto const& grant : preview.requested_grants)
        grants.must_append(grant);
    object.set("requestedGrants"sv, move(grants));

    JsonArray dependencies;
    for (auto const& dependency : preview.dependencies)
        dependencies.must_append(dependency);
    object.set("dependencies"sv, move(dependencies));

    JsonArray unknown;
    for (auto const& directive : preview.unknown_metadata)
        unknown.must_append(directive);
    object.set("unknownMetadata"sv, move(unknown));

    JsonArray variables;
    for (auto const& variable : preview.variables)
        variables.must_append(variable);
    object.set("variables"sv, move(variables));

    JsonArray diagnostics;
    for (auto const& diagnostic : preview.diagnostics) {
        JsonObject entry;
        entry.set("code"sv, diagnostic.code);
        entry.set("message"sv, diagnostic.message);
        entry.set("line"sv, diagnostic.line);
        entry.set("severity"sv, diagnostic.is_error ? "error"sv : "warning"sv);
        diagnostics.must_append(move(entry));
    }
    object.set("diagnostics"sv, move(diagnostics));
}

static void append_summary(JsonArray& summaries, Customization::Summary const& summary)
{
    JsonObject object;
    object.set("id"sv, summary.id);
    object.set("kind"sv, kind_name(summary.kind));
    object.set("name"sv, summary.name);
    object.set("version"sv, summary.version);
    object.set("order"sv, summary.order);
    object.set("enabled"sv, summary.enabled);
    object.set("hasLocalEdits"sv, summary.has_local_edits);
    object.set("activeRevision"sv, summary.active_revision);
    object.set("executionStatus"sv, "Unavailable: execution integration is not connected"sv);
    summaries.must_append(move(object));
}

OwnPtr<IPC::Message> CustomizationUI::try_parse_message(ReadonlyBytes bytes, Queue<IPC::Attachment>& attachments)
{
    if (bytes.size() > MAX_MANAGER_FRAME_BYTES || !attachments.is_empty()) {
        warnln("Rejected oversized or attachment-bearing customization WebUI message");
        return nullptr;
    }
    return WebUI::try_parse_message(bytes, attachments);
}

ErrorOr<Customization::Manager*> CustomizationUI::manager()
{
    if (!has_client())
        return Error::from_string_literal("Customization page is disconnected");
    auto* page = client().page(page_id());
    if (!page)
        return Error::from_string_literal("Customization page is no longer available");
    return page->view().session().ensure_customization_manager(Application::profile().paths().data);
}

void CustomizationUI::register_interfaces()
{
    register_interface("listCustomizations"sv, [this](auto const& data) { list_customizations(data); });
    register_interface("getCustomization"sv, [this](auto const& data) { get_customization(data); });
    register_interface("previewCustomizationSource"sv, [this](auto const& data) { preview_source(data); });
    register_interface("stageCustomization"sv, [this](auto const& data) { stage_source(data); });
    register_interface("stageCustomizationImport"sv, [this](auto const& data) { stage_import(data); });
    register_interface("promoteCustomization"sv, [this](auto const& data) { promote(data); });
    register_interface("cancelCustomizationReview"sv, [this](auto const& data) { cancel_review(data); });
    register_interface("setCustomizationEnabled"sv, [this](auto const& data) { set_enabled(data); });
    register_interface("rollbackCustomization"sv, [this](auto const& data) { rollback(data); });
    register_interface("removeCustomization"sv, [this](auto const& data) { remove(data); });
}

void CustomizationUI::report_error(StringView response_name, JsonValue const& request, StringView message)
{
    JsonObject result;
    if (request.is_object()) {
        if (auto request_id = request.as_object().get_string("requestId"sv); valid_request_id(request_id))
            result.set("requestId"sv, *request_id);
    }
    result.set("success"sv, false);
    result.set("message"sv, bounded_message(message));
    async_send_message(response_name, move(result));
}

void CustomizationUI::list_customizations(JsonValue const& request)
{
    auto response_name = "customizationsListed"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "List request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto offset = object.get_integer<size_t>("offset"sv);
    auto limit = object.get_integer<size_t>("limit"sv);
    if (!valid_request_id(request_id) || !offset.has_value() || !limit.has_value() || *limit == 0 || *limit > 100) {
        report_error(response_name, request, "Invalid request ID or page bounds"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto summaries = manager_result.value()->list(*offset, *limit);
    if (summaries.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to list customizations"sv, summaries.error()));
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("offset"sv, *offset);
    result.set("limit"sv, *limit);
    result.set("hasMore"sv, summaries.value().size() == *limit);
    JsonArray items;
    for (auto const& summary : summaries.value())
        append_summary(items, summary);
    result.set("items"sv, move(items));
    auto serialized = result.serialized();
    if (serialized.bytes().size() > 128 * 1024) {
        report_error(response_name, request, "Customization list response exceeds 128 KiB"sv);
        return;
    }
    async_send_message(response_name, move(result));
}

void CustomizationUI::get_customization(JsonValue const& request)
{
    auto response_name = "customizationLoaded"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Read request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    if (!valid_request_id(request_id) || !id.has_value()) {
        report_error(response_name, request, "Invalid request ID or installation ID"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto installation = manager_result.value()->active(*id);
    if (installation.is_error() || !installation.value().has_value()) {
        report_error(response_name, request, "Customization is unavailable"sv);
        return;
    }
    auto const& record = *installation.value();
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("id"sv, record.installation.id);
    result.set("kind"sv, kind_name(record.installation.kind));
    result.set("name"sv, record.installation.name);
    result.set("version"sv, record.installation.version);
    result.set("revision"sv, record.revision);
    result.set("order"sv, record.installation.order);
    result.set("source"sv, record.installation.source);
    result.set("hasLocalEdits"sv, record.installation.has_local_edits);
    result.set("enabled"sv, record.installation.enabled);
    result.set("executionStatus"sv, "Unavailable: execution integration is not connected"sv);
    auto serialized = result.serialized();
    if (serialized.bytes().size() > MAX_MANAGER_FRAME_BYTES) {
        report_error(response_name, request, "Customization source response exceeds the 13 MiB frame limit"sv);
        return;
    }
    async_send_message(response_name, move(result));
}

void CustomizationUI::preview_source(JsonValue const& request)
{
    auto response_name = "customizationPreviewed"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Preview request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto kind_value = object.get("kind"sv);
    auto source = object.get_string("source"sv);
    if (!valid_request_id(request_id) || !kind_value.has_value() || !source.has_value()) {
        report_error(response_name, request, "Invalid preview request fields"sv);
        return;
    }
    auto kind = kind_from_json(*kind_value);
    if (!kind.has_value()) {
        report_error(response_name, request, "Unknown customization kind"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto preview = manager_result.value()->preview_source(*kind, *source);
    if (preview.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to preview source"sv, preview.error()));
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    append_preview(result, preview.value());
    async_send_message(response_name, move(result));
}

void CustomizationUI::stage_source(JsonValue const& request)
{
    auto response_name = "customizationStaged"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Stage request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto kind_value = object.get("kind"sv);
    auto source = object.get_string("source"sv);
    auto id = object.get_string("id"sv);
    auto is_local_edit = object.get_bool("localEdit"sv).value_or(false);
    auto order = object.get_integer<i64>("order"sv).value_or(0);
    auto enabled = object.get_bool("enabled"sv).value_or(true);
    if (!valid_request_id(request_id) || !kind_value.has_value() || !source.has_value()) {
        report_error(response_name, request, "Invalid stage request fields"sv);
        return;
    }
    auto kind = kind_from_json(*kind_value);
    if (!kind.has_value()) {
        report_error(response_name, request, "Unknown customization kind"sv);
        return;
    }
    Optional<StringView> existing_id;
    if (id.has_value())
        existing_id = *id;
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto staged = manager_result.value()->stage_source(existing_id, *kind, *source, is_local_edit, order, enabled);
    if (staged.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to stage customization"sv, staged.error()));
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("reviewKey"sv, staged.value().review_key);
    result.set("id"sv, staged.value().installation_id);
    result.set("candidateRevision"sv, staged.value().candidate_revision);
    if (staged.value().active_revision.has_value())
        result.set("activeRevision"sv, *staged.value().active_revision);
    result.set("overwritesLocalEdits"sv, staged.value().overwrites_local_edits);
    JsonArray added_grants;
    for (auto const& grant : staged.value().added_grants)
        added_grants.must_append(grant);
    result.set("addedGrants"sv, move(added_grants));
    append_preview(result, staged.value().preview);
    async_send_message(response_name, move(result));
}

void CustomizationUI::stage_import(JsonValue const& request)
{
    auto response_name = "customizationStaged"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Import request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto record_value = object.get("record"sv);
    if (!valid_request_id(request_id) || !record_value.has_value() || !record_value->is_object()) {
        report_error(response_name, request, "Invalid structured import request"sv);
        return;
    }
    auto const& record = record_value->as_object();
    auto kind_value = record.get("kind"sv);
    auto source = record.get_string("source"sv);
    if (!kind_value.has_value() || !source.has_value()) {
        report_error(response_name, request, "Imported record needs kind and source"sv);
        return;
    }
    auto kind = kind_from_json(*kind_value);
    if (!kind.has_value()) {
        report_error(response_name, request, "Unknown imported customization kind"sv);
        return;
    }
    Customization::Installation imported;
    imported.kind = *kind;
    imported.source = *source;
    imported.id = record.get_string("id"sv).value_or(String {});
    imported.order = record.get_integer<i64>("order"sv).value_or(0);
    imported.enabled = record.get_bool("enabled"sv).value_or(true);
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto staged = manager_result.value()->stage_import(imported);
    if (staged.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to stage import"sv, staged.error()));
        return;
    }
    JsonObject result;
    result.set("requestId"sv, *request_id);
    result.set("success"sv, true);
    result.set("reviewKey"sv, staged.value().review_key);
    result.set("id"sv, staged.value().installation_id);
    result.set("candidateRevision"sv, staged.value().candidate_revision);
    result.set("overwritesLocalEdits"sv, staged.value().overwrites_local_edits);
    JsonArray added_grants;
    for (auto const& grant : staged.value().added_grants)
        added_grants.must_append(grant);
    result.set("addedGrants"sv, move(added_grants));
    append_preview(result, staged.value().preview);
    async_send_message(response_name, move(result));
}

void CustomizationUI::promote(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Promotion request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto review_key = object.get_string("reviewKey"sv);
    auto acknowledged = object.get_array("acknowledgeAddedGrants"sv);
    auto overwrite_local_edits = object.get_bool("overwriteLocalEdits"sv).value_or(false);
    if (!valid_request_id(request_id) || !review_key.has_value() || !acknowledged.has_value()) {
        report_error(response_name, request, "Invalid promotion request fields"sv);
        return;
    }
    Vector<String> grants;
    for (size_t i = 0; i < acknowledged->size(); ++i) {
        auto const& item = acknowledged->at(i);
        if (!item.is_string()) {
            report_error(response_name, request, "Grant acknowledgements must be strings"sv);
            return;
        }
        grants.append(item.as_string());
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto result = manager_result.value()->promote(*review_key, grants, overwrite_local_edits);
    if (result.is_error()) {
        report_error(response_name, request, bounded_error_text("Promotion was not applied"sv, result.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Storage saved. Execution integration is not available yet."sv);
    async_send_message(response_name, move(response));
}

void CustomizationUI::cancel_review(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Review cancellation request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto review_key = object.get_string("reviewKey"sv);
    if (!valid_request_id(request_id) || !review_key.has_value()) {
        report_error(response_name, request, "Invalid review cancellation fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto cancelled = manager_result.value()->cancel_review(*review_key);
    if (cancelled.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to cancel customization review"sv, cancelled.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Review cancelled. The staged source remains inactive."sv);
    async_send_message(response_name, move(response));
}

void CustomizationUI::set_enabled(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Enable request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto enabled = object.get_bool("enabled"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !enabled.has_value()) {
        report_error(response_name, request, "Invalid enable request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto result = manager_result.value()->set_enabled(*id, *enabled);
    if (result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to save enablement"sv, result.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Enablement saved. Execution integration is not available yet."sv);
    async_send_message(response_name, move(response));
}

void CustomizationUI::rollback(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Rollback request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    if (!valid_request_id(request_id) || !id.has_value()) {
        report_error(response_name, request, "Invalid rollback request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto result = manager_result.value()->rollback(*id);
    if (result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to roll back customization"sv, result.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Previous source revision restored. Execution integration is not available yet."sv);
    async_send_message(response_name, move(response));
}

void CustomizationUI::remove(JsonValue const& request)
{
    auto response_name = "customizationMutationResult"sv;
    if (!request.is_object()) {
        report_error(response_name, request, "Removal request must be an object"sv);
        return;
    }
    auto const& object = request.as_object();
    auto request_id = object.get_string("requestId"sv);
    auto id = object.get_string("id"sv);
    auto confirmation = object.get_string("confirmName"sv);
    if (!valid_request_id(request_id) || !id.has_value() || !confirmation.has_value()) {
        report_error(response_name, request, "Invalid removal request fields"sv);
        return;
    }
    auto manager_result = manager();
    if (manager_result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to open customizations"sv, manager_result.error()));
        return;
    }
    auto active = manager_result.value()->active(*id);
    if (active.is_error() || !active.value().has_value() || active.value()->installation.name != *confirmation) {
        report_error(response_name, request, "Type the customization name exactly to confirm removal"sv);
        return;
    }
    auto result = manager_result.value()->remove(*id);
    if (result.is_error()) {
        report_error(response_name, request, bounded_error_text("Unable to remove customization"sv, result.error()));
        return;
    }
    JsonObject response;
    response.set("requestId"sv, *request_id);
    response.set("success"sv, true);
    response.set("message"sv, "Customization removed from storage."sv);
    async_send_message(response_name, move(response));
}

}
