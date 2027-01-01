/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/String.h>
#include <LibDevTools/DevToolsDelegate.h>
#include <LibDevTools/StorageHelpers.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibIPC/ReplyPromise.h>
#include <LibWebCommon/CSS/StyleSheetIdentifier.h>
#include <LibWebCommon/HTML/Scripting/ScriptRegistryTypes.h>
#include <LibWebCommon/StorageAPI/StorageEndpoint.h>
#include <LibWebCommon/WebView/Attribute.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebCommon/WebView/DOMNodeProperties.h>
#include <LibWebCommon/WebView/Debugger.h>
#include <LibWebView/Application.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/DevToolsUI.h>

namespace WebView {

// Console output carrying this prefix is panel plumbing (e.g. an in-page manifest fetch), not page output.
static constexpr auto s_internal_console_prefix = "__gribble_devtools__"sv;

static StringView console_level_name(ConsoleLogLevel level)
{
    switch (level) {
    case ConsoleLogLevel::Assert:
        return "assert"sv;
    case ConsoleLogLevel::Count:
        return "count"sv;
    case ConsoleLogLevel::CountReset:
        return "countReset"sv;
    case ConsoleLogLevel::Debug:
        return "debug"sv;
    case ConsoleLogLevel::Dir:
        return "dir"sv;
    case ConsoleLogLevel::DirXML:
        return "dirxml"sv;
    case ConsoleLogLevel::Error:
        return "error"sv;
    case ConsoleLogLevel::Group:
        return "group"sv;
    case ConsoleLogLevel::GroupCollapsed:
        return "groupCollapsed"sv;
    case ConsoleLogLevel::Info:
        return "info"sv;
    case ConsoleLogLevel::Log:
        return "log"sv;
    case ConsoleLogLevel::TimeEnd:
        return "timeEnd"sv;
    case ConsoleLogLevel::TimeLog:
        return "timeLog"sv;
    case ConsoleLogLevel::Table:
        return "table"sv;
    case ConsoleLogLevel::Trace:
        return "trace"sv;
    case ConsoleLogLevel::Warn:
        return "warn"sv;
    }
    return "log"sv;
}

static JsonValue serialize_debugger_value(DebuggerValue const& value)
{
    JsonObject object;
    switch (value.type) {
    case DebuggerValueType::Undefined:
        object.set("type"sv, "undefined"sv);
        break;
    case DebuggerValueType::Null:
        object.set("type"sv, "null"sv);
        break;
    case DebuggerValueType::Boolean:
        object.set("type"sv, "boolean"sv);
        object.set("booleanValue"sv, value.boolean_value);
        break;
    case DebuggerValueType::Number:
        object.set("type"sv, "number"sv);
        object.set("numberValue"sv, value.number_value);
        break;
    case DebuggerValueType::String:
        object.set("type"sv, "string"sv);
        break;
    case DebuggerValueType::BigInt:
        object.set("type"sv, "bigint"sv);
        break;
    case DebuggerValueType::Object:
        object.set("type"sv, "object"sv);
        object.set("objectClass"sv, value.object_class);
        object.set("objectId"sv, value.object_id);
        break;
    case DebuggerValueType::Uninitialized:
        object.set("type"sv, "uninitialized"sv);
        break;
    }
    object.set("text"sv, value.text.to_utf8());
    return object;
}

static StringView pause_reason_name(DebuggerPauseReason reason)
{
    switch (reason) {
    case DebuggerPauseReason::Breakpoint:
        return "breakpoint"sv;
    case DebuggerPauseReason::BreakpointConditionThrown:
        return "breakpoint-condition-thrown"sv;
    case DebuggerPauseReason::DebuggerStatement:
        return "debugger-statement"sv;
    case DebuggerPauseReason::Entry:
        return "entry"sv;
    case DebuggerPauseReason::Exception:
        return "exception"sv;
    case DebuggerPauseReason::ResumeLimit:
        return "resume-limit"sv;
    }
    return "breakpoint"sv;
}

static JsonValue serialize_script_description(Web::HTML::ScriptRegistryDescription const& description)
{
    JsonObject object;
    object.set("documentId"sv, static_cast<u64>(description.id.document_id.value()));
    object.set("scriptId"sv, description.id.script_id);
    object.set("url"sv, description.url.has_value() ? description.url->serialize() : String {});
    object.set("displayUrl"sv, description.display_url.to_utf8());
    object.set("introductionType"sv, description.introduction_type.to_utf8());
    object.set("contentType"sv, description.content_type.to_utf8());
    object.set("isInlineSource"sv, description.is_inline_source);
    object.set("sourceStartLine"sv, description.source_start_line);
    object.set("sourceLength"sv, static_cast<u64>(description.source_length));
    return object;
}

static JsonValue serialize_pause(DebuggerPause const& pause)
{
    JsonObject object;
    object.set("reason"sv, pause_reason_name(pause.reason));
    if (pause.reason_message.has_value())
        object.set("reasonMessage"sv, pause.reason_message->to_utf8());
    if (pause.exception.has_value())
        object.set("exception"sv, serialize_debugger_value(*pause.exception));

    JsonArray frames;
    for (auto const& frame : pause.frames) {
        JsonObject frame_object;
        frame_object.set("id"sv, frame.id);
        frame_object.set("displayName"sv, frame.display_name.to_utf8());
        frame_object.set("documentId"sv, static_cast<u64>(frame.location.source.id.document_id.value()));
        frame_object.set("scriptId"sv, frame.location.source.id.script_id);
        frame_object.set("displayUrl"sv, frame.location.source.display_url.to_utf8());
        frame_object.set("line"sv, frame.location.line);
        frame_object.set("column"sv, frame.location.column);
        frames.must_append(move(frame_object));
    }
    object.set("frames"sv, move(frames));
    return object;
}

static JsonValue serialize_cookie(HTTP::Cookie::Cookie const& cookie)
{
    JsonObject object;
    object.set("name"sv, cookie.name);
    object.set("value"sv, cookie.value);
    object.set("domain"sv, cookie.domain);
    object.set("path"sv, cookie.path);
    object.set("expires"sv, cookie.expiry_time_to_string());
    object.set("lastAccessed"sv, cookie.last_access_time_to_string());
    object.set("size"sv, static_cast<u64>(cookie.name.bytes().size() + cookie.value.bytes().size()));
    object.set("httpOnly"sv, cookie.http_only);
    object.set("secure"sv, cookie.secure);
    object.set("sameSite"sv, HTTP::Cookie::same_site_to_string(cookie.same_site));
    object.set("persistent"sv, cookie.persistent);
    object.set("partitionKey"sv, cookie.partition_key.to_utf8());
    return object;
}

static JsonValue serialize_style_sheet_identifier(Web::CSS::StyleSheetIdentifier const& identifier)
{
    JsonObject object;
    switch (identifier.type) {
    case Web::CSS::StyleSheetIdentifier::Type::StyleElement:
        object.set("type"sv, "style-element"sv);
        break;
    case Web::CSS::StyleSheetIdentifier::Type::LinkElement:
        object.set("type"sv, "link-element"sv);
        break;
    case Web::CSS::StyleSheetIdentifier::Type::ImportRule:
        object.set("type"sv, "import-rule"sv);
        break;
    case Web::CSS::StyleSheetIdentifier::Type::UserAgent:
        object.set("type"sv, "user-agent"sv);
        break;
    case Web::CSS::StyleSheetIdentifier::Type::UserStyle:
        object.set("type"sv, "user-style"sv);
        break;
    }
    if (identifier.dom_element_unique_id.has_value())
        object.set("domElementUniqueId"sv, static_cast<u64>(identifier.dom_element_unique_id->value()));
    if (identifier.url.has_value())
        object.set("url"sv, identifier.url->to_utf8());
    object.set("ruleCount"sv, static_cast<u64>(identifier.rule_count));
    return object;
}

DevTools::DevToolsDelegate& DevToolsUI::delegate() const
{
    return Application::the();
}

DevToolsUI::~DevToolsUI()
{
    unbind_tab();
    unregister_inspect_listeners();
}

#include "DevToolsDOM.inc"
#include "DevToolsConsole.inc"

// The page may still have queued actions for a previous inspected document.
void DevToolsUI::register_target_interface(StringView name, Interface callback)
{
    register_interface(name, [this, callback = move(callback)](JsonValue data) {
        if (!m_bound_tab.has_value() || m_navigating || !data.is_object() || data.as_object().get_u64("targetGeneration"sv) != m_generation)
            return;
        if (!can_inspect(*m_bound_tab))
            return;
        callback(move(data));
    });
}

void DevToolsUI::register_interfaces()
{
    if (has_client()) {
        if (auto* page = client().page(page_id()))
            m_own_view_id = page->view().view_id();
    }

    register_storage_edits();
    register_target_interface("editStyleSheet"sv, [this](JsonValue const& data) {
        auto reply_to_edit = [weak = make_weak_ptr<DevToolsUI>(), generation = m_generation, request = data.as_object().get_u64("requestId"sv).value_or(0)](JsonValue result) {
            if (!weak || weak->m_generation != generation)
                return;
            if (!result.is_object()) {
                JsonObject error;
                error.set("requestId"sv, request);
                error.set("error"sv, "Page unavailable"sv);
                result = move(error);
            }
            weak->async_send_message("styleSheetEdit"sv, move(result));
        };
        auto view = ViewImplementation::find_view_by_id(m_bound_tab->id);
        if (!view.has_value() || !view->has_traversable() || !view->traversable().display_page()) {
            reply_to_edit({});
            return;
        }
        view->page().async_edit_style_sheet(data, [reply_to_edit](IPC::ReplyOr<JsonValue> reply) {
            reply_to_edit(reply.is_error() ? JsonValue {} : reply.value());
        });
    });
    register_dom_edits();
    register_console_edits();
    register_interface("initialize"sv, [this](auto const& data) { initialize(data); });
    register_interface("listTabs"sv, [this](auto const&) { send_tabs(); });
    register_interface("selectTab"sv, [this](auto const& data) { select_tab(data); });
    register_target_interface("refreshDom"sv, [this](auto const&) { refresh_dom({}); });
    register_target_interface("domLayers"sv, [this](JsonValue const& data) {
        auto document_id = data.as_object().get_u64("documentId"sv);
        auto request = data.as_object().get_u64("request"sv);
        if (!document_id.has_value() || !request.has_value())
            return;
        JsonObject options;
        options.set("domLayers"sv, true);
        delegate().inspect_dom_node(*m_bound_tab, DOMNodeProperties::Type::Layout, Web::UniqueNodeID { static_cast<i64>(*document_id) }, {}, move(options),
            [weak = make_weak_ptr<DevToolsUI>(), generation = m_generation, request = *request](DOMNodeProperties properties) {
                if (!weak || weak->m_generation != generation || weak->m_navigating)
                    return;
                JsonObject message;
                message.set("request"sv, request);
                message.set("snapshot"sv, move(properties.properties));
                weak->async_send_message("domLayers"sv, move(message));
            });
    });
    register_target_interface("inspectNode"sv, [this](auto const& data) { inspect_node(data); });
    register_target_interface("editAttribute"sv, [this](auto const& data) { edit_dom_node(data, NodeEdit::Attribute); });
    register_target_interface("editText"sv, [this](auto const& data) { edit_dom_node(data, NodeEdit::Text); });
    register_target_interface("highlightNode"sv, [this](auto const& data) { highlight_node(data); });
    register_target_interface("clearHighlight"sv, [this](auto const&) { clear_highlight({}); });
    register_target_interface("evaluate"sv, [this](auto const& data) { evaluate(data); });
    register_target_interface("startNodePicker"sv, [this](auto const&) { start_node_picker({}); });
    register_target_interface("stopNodePicker"sv, [this](auto const&) { stop_node_picker({}); });

    register_target_interface("loadManifest"sv, [this](auto const&) { load_manifest({}); });
    register_target_interface("loadCookies"sv, [this](auto const&) { load_cookies({}); });
    register_target_interface("loadStorage"sv, [this](auto const& data) { load_storage(data); });
    register_target_interface("loadIndexedDB"sv, [this](auto const&) { load_indexed_db({}); });

    register_target_interface("loadStyleSheets"sv, [this](auto const&) { load_style_sheets({}); });
    register_target_interface("loadStyleSheetSource"sv, [this](auto const& data) { load_style_sheet_source(data); });

    register_target_interface("attachDebugger"sv, [this](auto const&) { attach_debugger({}); });
    register_target_interface("detachDebugger"sv, [this](auto const&) { detach_debugger({}); });
    register_target_interface("configureDebugger"sv, [this](auto const& data) { configure_debugger(data); });
    register_target_interface("loadSources"sv, [this](auto const&) { load_sources({}); });
    register_target_interface("loadResourceList"sv, [this](auto const&) { load_resource_list({}); });
    register_target_interface("loadSource"sv, [this](auto const& data) { load_source(data); });
    register_target_interface("setBreakpoint"sv, [this](auto const& data) { set_breakpoint(data); });
    register_target_interface("removeBreakpoint"sv, [this](auto const& data) { remove_breakpoint(data); });
    register_target_interface("resumeDebugger"sv, [this](auto const& data) { resume_debugger(data); });
    register_target_interface("interruptDebugger"sv, [this](auto const&) { interrupt_debugger({}); });
    register_target_interface("evaluateInFrame"sv, [this](auto const& data) { evaluate_in_frame(data); });
    register_target_interface("retrieveEnvironments"sv, [this](auto const& data) { retrieve_environments(data); });
    register_target_interface("expandObject"sv, [this](auto const& data) { expand_object(data); });
}

bool DevToolsUI::can_inspect(DevTools::TabDescription const& description) const
{
    if (description.id == m_own_view_id || description.url.starts_with_bytes("about:devtools"sv))
        return false;
    auto panel = ViewImplementation::find_view_by_id(m_own_view_id);
    auto target = ViewImplementation::find_view_by_id(description.id);
    return panel.has_value() && target.has_value() && panel->is_private() == target->is_private()
        && (m_owner.is_empty() || panel->logical_window_id() == target->logical_window_id());
}

void DevToolsUI::send_tabs()
{
    JsonArray tabs;
    for (auto const& description : delegate().tab_list()) {
        // Exclude the inspector tabs and pages outside the allowed browsing context.
        if (!can_inspect(description))
            continue;
        JsonObject tab;
        tab.set("id"sv, description.id);
        tab.set("title"sv, description.title);
        tab.set("url"sv, description.url);
        tabs.must_append(move(tab));
    }

    // A managed inspector must never replace a sibling inspector’s callbacks.
    register_inspect_listeners();

    JsonObject message;
    message.set("tabs"sv, move(tabs));
    message.set("boundTabId"sv, m_bound_tab.has_value() ? JsonValue { m_bound_tab->id } : JsonValue {});
    async_send_message("tabs"sv, move(message));
}

void DevToolsUI::register_inspect_listeners()
{
    for (auto const& description : delegate().tab_list()) {
        if (!can_inspect(description))
            continue;
        if (!m_owner.is_empty() && (!m_bound_tab.has_value() || m_bound_tab->id != description.id))
            continue;
        if (m_inspect_listener_tab_ids.contains_slow(description.id))
            continue;
        m_inspect_listener_tab_ids.append(description.id);

        delegate().listen_for_inspect_element_requests(description, [weak_this = make_weak_ptr<DevToolsUI>(), tab_id = description.id](Web::UniqueNodeID node_id) {
            auto* self = weak_this.ptr();
            if (!self)
                return;
            JsonObject message;
            message.set("tabId"sv, tab_id);
            message.set("nodeId"sv, static_cast<u64>(node_id.value()));
            self->async_send_message("inspectElementNode"sv, move(message));
        });
    }
}

void DevToolsUI::unregister_inspect_listeners()
{
    if (!m_inspect_listener_tab_ids.is_empty()) {
        for (auto tab_id : m_inspect_listener_tab_ids)
            delegate().stop_listening_for_inspect_element_requests({ tab_id, {}, {} });
        m_inspect_listener_tab_ids.clear();
    }
}

void DevToolsUI::initialize(JsonValue const& data)
{
    auto preferred_tab_id = data.is_object() ? data.as_object().get_u64("preferredTabId"sv) : Optional<u64> {};
    Optional<DevTools::TabDescription> candidate;
    if (data.is_object())
        m_owner = data.as_object().get_string("owner"sv).value_or(String {});

    for (auto const& description : delegate().tab_list()) {
        if (!can_inspect(description))
            continue;
        if (!m_owner.is_empty()) {
            auto target = ViewImplementation::find_view_by_id(description.id);
            auto identity = target->logical_tab_identity();
            if (identity.has_value() ? identity->incarnation != m_owner : MUST(String::formatted("view-{}", description.id)) != m_owner)
                continue;
            candidate = description;
            break;
        }
        if (preferred_tab_id.has_value() && description.id == *preferred_tab_id) {
            candidate = description;
            break;
        }
        if (!preferred_tab_id.has_value() && !candidate.has_value())
            candidate = description;
    }

    if (!candidate.has_value()) {
        send_tabs();
        JsonObject message;
        message.set("error"sv, "No inspectable tab is open. Open a web page, then use the tab picker."sv);
        async_send_message("status"sv, move(message));
        return;
    }

    // Bind before listing so the tab listing that follows already reports the bound tab id.
    bind_tab(*candidate);
    send_tabs();
}

void DevToolsUI::select_tab(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto tab_id = data.as_object().get_u64("tabId"sv);
    if (!tab_id.has_value())
        return;

    for (auto const& description : delegate().tab_list()) {
        if (description.id == *tab_id && can_inspect(description)) {
            if (!m_owner.is_empty()) {
                // Qt reveals the selected page's own inspector, retaining this document's drafts.
                if (auto view = ViewImplementation::find_view_by_id(*tab_id); view.has_value() && view->on_activate_tab)
                    view->on_activate_tab();
                send_tabs();
                return;
            }
            bind_tab(description);
            return;
        }
    }

    JsonObject message;
    message.set("error"sv, "That tab is no longer open."sv);
    async_send_message("status"sv, move(message));
}

void DevToolsUI::bind_tab(DevTools::TabDescription const& description)
{
    unbind_tab();
    m_bound_tab = description;
    ++m_generation;
    m_navigating = false;
    send_target();
    if (auto view = ViewImplementation::find_view_by_id(description.id); view.has_value()) {
        m_navigation_listener = view->add_navigation_listener({
            .on_load_start = [weak = make_weak_ptr<DevToolsUI>()](URL::URL const&) {
                if (!weak || !weak->m_bound_tab.has_value())
                    return;
                ++weak->m_generation;
                weak->m_navigating = true;
                weak->stop_node_picker({});
                weak->clear_storage_state();
                weak->async_send_message("targetInvalidated"sv, JsonObject {});
            },
            .on_load_finish = [weak = make_weak_ptr<DevToolsUI>()](URL::URL const& url) {
                if (!weak || !weak->m_bound_tab.has_value())
                    return;
                weak->m_bound_tab->url = url.to_string();
                if (!weak->can_inspect(*weak->m_bound_tab)) {
                    weak->unbind_tab();
                    weak->send_tabs();
                    return;
                }
                weak->m_navigating = false;
                weak->send_target();
                weak->send_tabs();
                weak->load_dom_tree();
            },
        });
        m_close_listener = view->add_close_listener([weak = make_weak_ptr<DevToolsUI>()] {
            if (!weak)
                return;
            weak->unbind_tab();
            weak->async_send_message("targetInvalidated"sv, JsonObject {});
            weak->send_tabs();
        });
    }

    // Tell the page it has a DevTools client so it collects layout and console data for us, exactly as the remote
    // protocol does when a watcher actor attaches.
    delegate().did_connect_devtools_client(description);
    delegate().start_sending_console_output(description, true, true);

    delegate().listen_for_console_messages(description, [weak_this = make_weak_ptr<DevToolsUI>()](ConsoleOutput output) {
        auto* self = weak_this.ptr();
        if (!self || !self->m_bound_tab.has_value() || !self->can_inspect(*self->m_bound_tab))
            return;

        // Internal plumbing messages (manifest fetch results) are routed away from the console view.
        if (output.output.has<ConsoleLog>()) {
            auto const& log = output.output.get<ConsoleLog>();
            if (!log.arguments.is_empty() && log.arguments.first().is_string()) {
                auto const& text = log.arguments.first().as_string();
                if (text.starts_with_bytes(s_internal_console_prefix)) {
                    self->handle_internal_console_payload(text);
                    return;
                }
            }
        }

        JsonObject message;
        self->serialize_console_output(output, message);
        self->async_send_message("consoleMessage"sv, move(message));
    });

    load_dom_tree();
}

void DevToolsUI::send_target()
{
    auto const& description = *m_bound_tab;
    JsonObject bound;
    bound.set("generation"sv, m_generation);
    bound.set("id"sv, description.id);
    auto view = ViewImplementation::find_view_by_id(description.id);
    bound.set("title"sv, view.has_value() ? view->title().to_utf8() : description.title);
    bound.set("url"sv, description.url);
    async_send_message("boundTab"sv, move(bound));

}

void DevToolsUI::unbind_tab()
{
    if (!m_bound_tab.has_value())
        return;

    ++m_generation;
    if (auto view = ViewImplementation::find_view_by_id(m_bound_tab->id); view.has_value()) {
        view->remove_dom_invalidation_listener(m_dom_listener);
        view->remove_navigation_listener(m_navigation_listener);
        view->remove_close_listener(m_close_listener);
    }
    m_dom_listener = 0;
    if (m_node_picker_active) {
        delegate().stop_node_picker(*m_bound_tab);
        m_node_picker_active = false;
    }
    if (m_debugger_attached) {
        delegate().detach_debugger(*m_bound_tab);
        m_debugger_attached = false;
    }
    ++m_style_sheet_request;
    delegate().stop_listening_for_sources(*m_bound_tab);
    delegate().clear_highlighted_dom_node(*m_bound_tab);
    delegate().clear_inspected_dom_node(*m_bound_tab);
    delegate().stop_listening_for_console_messages(*m_bound_tab);
    ++m_node_properties_request;
    delegate().did_disconnect_devtools_client(*m_bound_tab);

    clear_storage_state();
    m_bound_tab.clear();
}

void DevToolsUI::load_dom_tree()
{
    if (!m_bound_tab.has_value())
        return;

    if (!m_dom_listener) {
        if (auto view = ViewImplementation::find_view_by_id(m_bound_tab->id); view.has_value()) {
            m_dom_listener = view->add_dom_invalidation_listener([weak = make_weak_ptr<DevToolsUI>()] {
                if (!weak)
                    return;
                weak->m_dom_listener = 0;
                if (!weak->m_navigating)
                    weak->async_send_message("domInvalidated"sv, JsonObject {});
            });
        }
    }
    delegate().inspect_tab(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](ErrorOr<JsonValue> tree) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        if (tree.is_error()) {
            message.set("error"sv, tree.error().string_literal());
        } else {
            message.set("tree"sv, tree.release_value());
        }
        self->async_send_message("domTree"sv, move(message));
    });
}

void DevToolsUI::refresh_dom(JsonValue const&)
{
    load_dom_tree();
}

void DevToolsUI::request_node_properties(u64 node_id)
{
    if (!m_bound_tab.has_value())
        return;

    Web::UniqueNodeID unique_node_id { static_cast<i64>(node_id) };
    auto request = ++m_node_properties_request;
    auto inspect = [&](DOMNodeProperties::Type type, StringView name, JsonObject options = {}) {
        delegate().inspect_dom_node(*m_bound_tab, type, unique_node_id, {}, move(options),
            [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, request, name](DOMNodeProperties properties) {
                auto* self = weak_this.ptr();
                if (!self || generation != self->m_generation)
                    return;
                if (!self || request != self->m_node_properties_request)
                    return;
                JsonObject message;
                message.set("type"sv, name);
                message.set("properties"sv, move(properties.properties));
                self->async_send_message("nodeProperties"sv, move(message));
            });
    };
    inspect(DOMNodeProperties::Type::Layout, "layout"sv);
    inspect(DOMNodeProperties::Type::ComputedStyle, "computed-style"sv);
    JsonObject options;
    options.set("inherited"sv, true);
    inspect(DOMNodeProperties::Type::AppliedStyleRules, "applied-style-rules"sv, move(options));
}

void DevToolsUI::inspect_node(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto node_id = data.as_object().get_u64("nodeId"sv);
    if (!node_id.has_value())
        return;
    request_node_properties(*node_id);
}

void DevToolsUI::edit_dom_node(JsonValue const& data, NodeEdit kind)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto node_id = data.as_object().get_u64("nodeId"sv);
    auto value = data.as_object().get_string("value"sv);
    if (!node_id.has_value() || !value.has_value())
        return;

    auto on_complete = [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, tab_id = m_bound_tab->id, node_id = *node_id](ErrorOr<Web::UniqueNodeID> result) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        if (!self || !self->m_bound_tab.has_value() || self->m_bound_tab->id != tab_id)
            return;
        JsonObject message;
        message.set("ok"sv, !result.is_error());
        if (result.is_error())
            message.set("error"sv, result.error().string_literal());
        message.set("nodeId"sv, node_id);
        self->async_send_message("attributeEdited"sv, move(message));
        if (!result.is_error())
            self->load_dom_tree();
    };

    Web::UniqueNodeID id { static_cast<i64>(*node_id) };
    if (kind == NodeEdit::Text) {
        delegate().set_dom_node_text(*m_bound_tab, id, *value, move(on_complete));
        return;
    }

    auto name = data.as_object().get_string("name"sv);
    if (!name.has_value() || name->is_empty())
        return;
    auto previous = data.as_object().get_string("previousName"sv);
    WebView::Attribute attribute { Utf16FlyString::from_utf8(*name), Utf16String::from_utf8(*value) };
    auto original_name = previous.has_value() ? Utf16FlyString::from_utf8(*previous) : attribute.name;
    auto remove = data.as_object().get_bool("remove"sv).value_or(false);
    delegate().replace_dom_node_attribute(*m_bound_tab, id, original_name, ReadonlySpan<WebView::Attribute> { &attribute, remove ? 0u : 1u }, move(on_complete));
}

void DevToolsUI::highlight_node(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto node_id = data.as_object().get_u64("nodeId"sv);
    if (!node_id.has_value())
        return;
    delegate().highlight_dom_node(*m_bound_tab, Web::UniqueNodeID { static_cast<i64>(*node_id) }, {});
}

void DevToolsUI::clear_highlight(JsonValue const&)
{
    if (m_bound_tab.has_value())
        delegate().clear_highlighted_dom_node(*m_bound_tab);
}

void DevToolsUI::evaluate(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;

    auto request_id = data.as_object().get_u64("requestId"sv);
    auto script = data.as_object().get_string("script"sv);
    if (!request_id.has_value() || !script.has_value())
        return;

    delegate().evaluate_javascript(*m_bound_tab, *script, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, request_id = *request_id](ErrorOr<DebuggerValue> result) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        message.set("requestId"sv, request_id);
        if (result.is_error()) {
            message.set("ok"sv, false);
            // WebContent reports a thrown exception as console output and
            // abandons the value reply. Keep an actual disconnect distinct.
            message.set("noValue"sv, result.error() == IPC::error_from_reply_error(IPC::ReplyError::Abandoned));
            message.set("error"sv, result.error().string_literal());
        } else {
            message.set("ok"sv, true);
            message.set("value"sv, serialize_debugger_value(result.release_value()));
        }
        self->async_send_message("evalResult"sv, move(message));
    });
}

void DevToolsUI::start_node_picker(JsonValue const&)
{
    if (!m_bound_tab.has_value() || m_node_picker_active)
        return;
    m_node_picker_active = true;

    delegate().start_node_picker(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](DevTools::DevToolsDelegate::NodePickerEvent event) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;

        JsonObject message;
        switch (event.type) {
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Hovered:
            message.set("type"sv, "hovered"sv);
            break;
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Picked:
            message.set("type"sv, "picked"sv);
            self->stop_node_picker({});
            break;
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Previewed:
            message.set("type"sv, "previewed"sv);
            break;
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Canceled:
            message.set("type"sv, "canceled"sv);
            self->stop_node_picker({});
            break;
        }
        if (event.node_id.has_value()) {
            message.set("nodeId"sv, static_cast<u64>(event.node_id->value()));
            if (event.type == DevTools::DevToolsDelegate::NodePickerEvent::Type::Hovered || event.type == DevTools::DevToolsDelegate::NodePickerEvent::Type::Previewed)
                self->delegate().highlight_dom_node(*self->m_bound_tab, *event.node_id, {});
        }
        self->async_send_message("nodePickerEvent"sv, move(message));
    });
}

void DevToolsUI::stop_node_picker(JsonValue const&)
{
    if (!m_bound_tab.has_value() || !m_node_picker_active)
        return;
    m_node_picker_active = false;
    delegate().stop_node_picker(*m_bound_tab);
}

void DevToolsUI::serialize_console_output(ConsoleOutput const& output, JsonObject& out)
{
    out.set("timestampMs"sv, output.timestamp.milliseconds_since_epoch());

    output.output.visit(
        [&](ConsoleLog const& log) {
            out.set("kind"sv, "log"sv);
            out.set("level"sv, console_level_name(log.level));
            JsonArray arguments;
            for (auto const& argument : log.arguments)
                arguments.must_append(argument);
            out.set("arguments"sv, move(arguments));
            if (log.location.has_value()) {
                JsonObject location;
                location.set("file"sv, log.location->file.value_or(String {}));
                location.set("line"sv, log.location->line.value_or(0));
                location.set("column"sv, log.location->column.value_or(0));
                out.set("location"sv, move(location));
            }
        },
        [&](ConsoleError const& error) {
            out.set("kind"sv, "error"sv);
            out.set("level"sv, "error"sv);
            out.set("name"sv, error.name);
            out.set("message"sv, error.message);
            set_console_location(out, error.trace);
        },
        [&](ConsoleTrace const& trace) {
            out.set("kind"sv, "trace"sv);
            out.set("level"sv, "trace"sv);
            out.set("label"sv, trace.label);
            set_console_location(out, trace.stack);
        },
        [&](ConsoleGroupEnd const&) {
            out.set("kind"sv, "groupEnd"sv);
            out.set("level"sv, "groupEnd"sv);
        });
}

// -- Application / storage page --------------------------------------------------

void DevToolsUI::handle_internal_console_payload(String const& text)
{
    // Payloads: "__gribble_devtools__manifest:" + JSON text.
    auto payload = text.bytes_as_string_view().substring_view(s_internal_console_prefix.length());
    if (payload.starts_with("manifest:"sv)) {
        JsonObject message;
        message.set("manifestJson"sv, MUST(String::from_utf8(payload.substring_view("manifest:"sv.length()))));
        async_send_message("manifest"sv, move(message));
    }
}

void DevToolsUI::load_manifest(JsonValue const&)
{
    if (!m_bound_tab.has_value())
        return;

    // The inspected page fetches its own manifest (same-origin) and reports the JSON text through the console
    // channel, which is the only in-page-to-host path that can carry an async result today. The console listener
    // routes the sentinel-prefixed payload here instead of the console view.
    static constexpr auto script = "(() => {"
                                   " const link = document.querySelector('link[rel=\"manifest\"]');"
                                   " const send = (payload) => console.log('__gribble_devtools__manifest:' + payload);"
                                   " if (!link || !link.href) { send(JSON.stringify(null)); return; }"
                                   " fetch(link.href).then((response) => response.text())"
                                   "  .then((text) => send(text))"
                                   "  .catch((error) => send(JSON.stringify({ error: String(error) })));"
                                   "})()"sv;

    delegate().evaluate_javascript(*m_bound_tab, MUST(String::from_utf8(script)), [](auto) { });
}

#include "DevToolsStorage.inc"

void DevToolsUI::clear_storage_state()
{
    if (m_storage_listener)
        delegate().remove_storage_change_listener(*m_bound_tab, exchange(m_storage_listener, 0));
    if (m_idb_listener)
        delegate().remove_indexed_database_change_listener(*m_bound_tab, exchange(m_idb_listener, 0));
    m_visible_cookies.clear();
}

void DevToolsUI::load_storage(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;

    auto endpoint_name = data.as_object().get_string("endpoint"sv);
    if (!endpoint_name.has_value())
        return;

    Web::StorageAPI::StorageEndpointType endpoint;
    if (*endpoint_name == "local"sv)
        endpoint = Web::StorageAPI::StorageEndpointType::LocalStorage;
    else if (*endpoint_name == "session"sv)
        endpoint = Web::StorageAPI::StorageEndpointType::SessionStorage;
    else
        return;

    delegate().inspect_storage(*m_bound_tab, endpoint,
        [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, endpoint = *endpoint_name](ErrorOr<Vector<DevTools::DevToolsDelegate::StorageItem>> items) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            JsonObject message;
            message.set("endpoint"sv, endpoint);
            if (items.is_error()) {
                message.set("error"sv, items.error().string_literal());
            } else {
                JsonArray entries;
                for (auto const& item : items.release_value()) {
                    JsonObject entry;
                    entry.set("name"sv, item.name);
                    entry.set("value"sv, item.value);
                    entries.must_append(move(entry));
                }
                message.set("items"sv, move(entries));
            }
            self->async_send_message("storageItems"sv, move(message));
        });
}

void DevToolsUI::load_indexed_db(JsonValue const&)
{
    if (!m_bound_tab.has_value())
        return;

    delegate().inspect_indexed_database_storage(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](ErrorOr<JsonObject> hosts_or_error) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        if (hosts_or_error.is_error()) {
            message.set("error"sv, hosts_or_error.error().string_literal());
        } else {
            message.set("hosts"sv, hosts_or_error.release_value());
        }
        self->async_send_message("indexedDB"sv, move(message));
    });
}

// -- Style editor page -----------------------------------------------------------

void DevToolsUI::load_style_sheets(JsonValue const&)
{
    if (!m_bound_tab.has_value())
        return;

    delegate().retrieve_style_sheets(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](ErrorOr<Vector<Web::CSS::StyleSheetIdentifier>> sheets) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        if (sheets.is_error()) {
            message.set("error"sv, sheets.error().string_literal());
        } else {
            JsonArray list;
            for (auto const& identifier : sheets.release_value())
                list.must_append(serialize_style_sheet_identifier(identifier));
            message.set("styleSheets"sv, move(list));
        }
        self->async_send_message("styleSheets"sv, move(message));
    });
}

void DevToolsUI::load_style_sheet_source(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;

    auto type_name = data.as_object().get_string("type"sv);
    auto url = data.as_object().get_string("url"sv);
    auto dom_element_unique_id = data.as_object().get_u64("domElementUniqueId"sv);
    if (!type_name.has_value())
        return;

    Optional<Web::CSS::StyleSheetIdentifier::Type> type;
    if (*type_name == "style-element"sv)
        type = Web::CSS::StyleSheetIdentifier::Type::StyleElement;
    else if (*type_name == "link-element"sv)
        type = Web::CSS::StyleSheetIdentifier::Type::LinkElement;
    else if (*type_name == "import-rule"sv)
        type = Web::CSS::StyleSheetIdentifier::Type::ImportRule;
    else if (*type_name == "user-agent"sv)
        type = Web::CSS::StyleSheetIdentifier::Type::UserAgent;
    else if (*type_name == "user-style"sv)
        type = Web::CSS::StyleSheetIdentifier::Type::UserStyle;
    if (!type.has_value())
        return;

    Web::CSS::StyleSheetIdentifier identifier { .type = *type };
    if (url.has_value())
        identifier.url = Utf16String::from_utf8(*url);
    if (dom_element_unique_id.has_value())
        identifier.dom_element_unique_id = Web::UniqueNodeID { static_cast<i64>(*dom_element_unique_id) };

    delegate().retrieve_style_sheet_source(*m_bound_tab, identifier,
        [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, request = ++m_style_sheet_request, identifier](Utf16String source) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            if (!self || request != self->m_style_sheet_request)
                return;
            JsonObject message;
            message.set("identifier"sv, serialize_style_sheet_identifier(identifier));
            message.set("source"sv, source.to_utf8());
            self->async_send_message("styleSheetSource"sv, move(message));
        });
}

// -- Sources / debugger page -----------------------------------------------------

void DevToolsUI::attach_debugger(JsonValue const&)
{
    if (!m_bound_tab.has_value() || m_debugger_attached)
        return;
    m_debugger_attached = true;

    delegate().attach_debugger(*m_bound_tab,
        [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](DebuggerPause pause) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            self->async_send_message("debuggerPaused"sv, serialize_pause(pause));
        },
        [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation]() {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            self->async_send_message("debuggerResumed"sv, JsonObject {});
        });
}

void DevToolsUI::detach_debugger(JsonValue const&)
{
    if (!m_bound_tab.has_value() || !m_debugger_attached)
        return;
    m_debugger_attached = false;
    delegate().detach_debugger(*m_bound_tab);
}

void DevToolsUI::configure_debugger(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;

    DebuggerConfiguration configuration;
    if (auto pause_on_exceptions = data.as_object().get_bool("pauseOnExceptions"sv); pause_on_exceptions.has_value())
        configuration.pause_on_exceptions = *pause_on_exceptions;
    if (auto ignore_caught = data.as_object().get_bool("ignoreCaughtExceptions"sv); ignore_caught.has_value())
        configuration.ignore_caught_exceptions = *ignore_caught;
    if (auto skip = data.as_object().get_bool("skipBreakpoints"sv); skip.has_value())
        configuration.skip_breakpoints = *skip;

    delegate().configure_debugger(*m_bound_tab, configuration);
}

void DevToolsUI::load_sources(JsonValue const&)
{
    if (!m_bound_tab.has_value())
        return;

    delegate().retrieve_sources(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](ErrorOr<Vector<Web::HTML::ScriptRegistryDescription>> sources) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        if (sources.is_error()) {
            message.set("error"sv, sources.error().string_literal());
        } else {
            JsonArray list;
            for (auto const& source : sources.release_value())
                list.must_append(serialize_script_description(source));
            message.set("sources"sv, move(list));
        }
        self->async_send_message("sources"sv, move(message));
    });

    // New scripts arriving later land here.
    delegate().listen_for_sources(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](Web::HTML::ScriptRegistryDescription source) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        self->async_send_message("sourceAvailable"sv, serialize_script_description(source));
    });
}

void DevToolsUI::load_resource_list(JsonValue const&)
{
    if (!m_bound_tab.has_value())
        return;

    // The Resource Timing buffer is the honest retrospective list of everything the page was served (it is
    // filled by the fetch engine as requests complete, including those from before the panel attached).
    static constexpr auto script = "(() => {"
                                   " try {"
                                   "  const entries = performance.getEntriesByType('resource') || [];"
                                   "  return JSON.stringify(entries.map((entry) => ({"
                                   "   url: String(entry.name),"
                                   "   type: String(entry.initiatorType || 'other'),"
                                   "   size: Number(entry.transferSize || 0),"
                                   "  })));"
                                   " } catch (error) { return JSON.stringify({ error: String(error) }); }"
                                   "})()"sv;

    delegate().evaluate_javascript(*m_bound_tab, MUST(String::from_utf8(script)), [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation](ErrorOr<DebuggerValue> result) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;

        JsonObject message;
        if (result.is_error()) {
            message.set("error"sv, result.error().string_literal());
            self->async_send_message("resourceList"sv, move(message));
            return;
        }

        auto value = result.release_value();
        auto text = value.text.to_utf8();
        auto parsed = JsonValue::from_string(text);
        if (!parsed.is_error() && parsed.value().is_array()) {
            message.set("resources"sv, parsed.release_value());
            self->async_send_message("resourceList"sv, move(message));
            return;
        }

        // The probe returns {"error": ...} when the page cannot report entries; anything else is a plain failure.
        if (!parsed.is_error() && parsed.value().is_object()) {
            if (auto error = parsed.value().as_object().get_string("error"sv); error.has_value())
                message.set("error"sv, error.release_value());
            else
                message.set("error"sv, "The page reported no resource timing entries."sv);
        } else {
            message.set("error"sv, "The page reported no resource timing entries."sv);
        }
        self->async_send_message("resourceList"sv, move(message));
    });
}

void DevToolsUI::load_source(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto document_id = data.as_object().get_u64("documentId"sv);
    auto script_id = data.as_object().get_u64("scriptId"sv);
    if (!document_id.has_value() || !script_id.has_value())
        return;

    Web::HTML::ScriptRegistryIdentifier identifier { Web::UniqueNodeID { static_cast<i64>(*document_id) }, *script_id };
    delegate().retrieve_source(*m_bound_tab, identifier, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, document_id = *document_id, script_id = *script_id](ErrorOr<Web::HTML::ScriptRegistryContent> content) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        message.set("documentId"sv, document_id);
        message.set("scriptId"sv, script_id);
        if (content.is_error()) {
            message.set("error"sv, content.error().string_literal());
        } else {
            auto value = content.release_value();
            message.set("contentType"sv, value.content_type.to_utf8());
            message.set("text"sv, value.text.to_utf8());
        }
        self->async_send_message("sourceContent"sv, move(message));
    });
}

static Optional<Web::HTML::ScriptRegistryIdentifier> parse_source_id(JsonObject const& object)
{
    auto document_id = object.get_u64("documentId"sv);
    auto script_id = object.get_u64("scriptId"sv);
    if (!document_id.has_value() || !script_id.has_value())
        return {};
    return Web::HTML::ScriptRegistryIdentifier { Web::UniqueNodeID { static_cast<i64>(*document_id) }, *script_id };
}

void DevToolsUI::set_breakpoint(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto source_id = parse_source_id(data.as_object());
    auto line = data.as_object().get_u32("line"sv);
    if (!source_id.has_value() || !line.has_value())
        return;

    DebuggerBreakpointLocation location { .source_id = source_id, .filename = {}, .line = *line, .column = {} };
    if (auto column = data.as_object().get_u32("column"sv); column.has_value())
        location.column = *column;

    DebuggerBreakpointOptions options;
    if (auto condition = data.as_object().get_string("condition"sv); condition.has_value() && !condition->is_empty())
        options.condition = Utf16String::from_utf8(*condition);

    delegate().set_debugger_breakpoint(*m_bound_tab, location, options,
        [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, line = *line, document_id = source_id->document_id.value(), script_id = source_id->script_id](ErrorOr<void> result) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            JsonObject message;
            message.set("ok"sv, !result.is_error());
            if (result.is_error())
                message.set("error"sv, result.error().string_literal());
            message.set("line"sv, line);
            message.set("documentId"sv, static_cast<u64>(document_id));
            message.set("scriptId"sv, script_id);
            self->async_send_message("breakpointResult"sv, move(message));
        });
}

void DevToolsUI::remove_breakpoint(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto source_id = parse_source_id(data.as_object());
    auto line = data.as_object().get_u32("line"sv);
    if (!source_id.has_value() || !line.has_value())
        return;

    DebuggerBreakpointLocation location { .source_id = source_id, .filename = {}, .line = *line, .column = {} };
    if (auto column = data.as_object().get_u32("column"sv); column.has_value())
        location.column = *column;

    delegate().remove_debugger_breakpoint(*m_bound_tab, location, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, line = *line, document_id = source_id->document_id.value(), script_id = source_id->script_id](ErrorOr<void> result) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        message.set("ok"sv, !result.is_error());
        if (result.is_error())
            message.set("error"sv, result.error().string_literal());
        message.set("line"sv, line);
        message.set("documentId"sv, static_cast<u64>(document_id));
        message.set("scriptId"sv, script_id);
        self->async_send_message("breakpointRemoved"sv, move(message));
    });
}

void DevToolsUI::resume_debugger(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !m_debugger_attached)
        return;

    DebuggerResumeMode mode = DebuggerResumeMode::Continue;
    if (data.is_object()) {
        if (auto name = data.as_object().get_string("mode"sv); name.has_value()) {
            if (*name == "stepInto"sv)
                mode = DebuggerResumeMode::StepInto;
            else if (*name == "stepOut"sv)
                mode = DebuggerResumeMode::StepOut;
            else if (*name == "stepOver"sv)
                mode = DebuggerResumeMode::StepOver;
        }
    }
    delegate().resume_debugger(*m_bound_tab, mode);
}

void DevToolsUI::interrupt_debugger(JsonValue const&)
{
    if (m_bound_tab.has_value() && m_debugger_attached)
        delegate().interrupt_debugger(*m_bound_tab);
}

void DevToolsUI::evaluate_in_frame(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto request_id = data.as_object().get_u64("requestId"sv);
    auto frame_id = data.as_object().get_u64("frameId"sv);
    auto script = data.as_object().get_string("script"sv);
    if (!request_id.has_value() || !frame_id.has_value() || !script.has_value())
        return;

    delegate().evaluate_javascript_in_debugger_frame(*m_bound_tab, *frame_id, *script,
        [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, request_id = *request_id](ErrorOr<DebuggerEvaluationResult, String> result) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            JsonObject message;
            message.set("requestId"sv, request_id);
            if (result.is_error()) {
                message.set("ok"sv, false);
                message.set("error"sv, result.error());
            } else {
                auto value = result.release_value();
                message.set("ok"sv, true);
                message.set("isThrow"sv, value.is_throw);
                message.set("value"sv, serialize_debugger_value(value.value));
            }
            self->async_send_message("evalResult"sv, move(message));
        });
}

void DevToolsUI::retrieve_environments(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto frame_id = data.as_object().get_u64("frameId"sv);
    if (!frame_id.has_value())
        return;

    delegate().retrieve_debugger_environments(*m_bound_tab, *frame_id, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, frame_id = *frame_id](ErrorOr<Vector<DebuggerEnvironment>> environments) {
        auto* self = weak_this.ptr();
        if (!self || generation != self->m_generation)
            return;
        JsonObject message;
        message.set("frameId"sv, frame_id);
        if (environments.is_error()) {
            message.set("error"sv, environments.error().string_literal());
        } else {
            JsonArray list;
            for (auto const& environment : environments.release_value()) {
                JsonObject entry;
                entry.set("id"sv, environment.id);
                switch (environment.type) {
                case DebuggerEnvironmentType::Block:
                    entry.set("type"sv, "block"sv);
                    break;
                case DebuggerEnvironmentType::Function:
                    entry.set("type"sv, "function"sv);
                    break;
                case DebuggerEnvironmentType::Object:
                    entry.set("type"sv, "object"sv);
                    break;
                }
                if (environment.parent_id.has_value())
                    entry.set("parentId"sv, *environment.parent_id);
                if (environment.function_name.has_value())
                    entry.set("functionName"sv, environment.function_name->to_utf8());
                if (environment.object.has_value())
                    entry.set("object"sv, serialize_debugger_value(*environment.object));

                JsonArray bindings;
                for (auto const& binding : environment.bindings) {
                    JsonObject binding_object;
                    binding_object.set("name"sv, binding.name.to_utf8());
                    binding_object.set("value"sv, serialize_debugger_value(binding.value));
                    binding_object.set("writable"sv, binding.writable);
                    bindings.must_append(move(binding_object));
                }
                entry.set("bindings"sv, move(bindings));
                list.must_append(move(entry));
            }
            message.set("environments"sv, move(list));
        }
        self->async_send_message("environments"sv, move(message));
    });
}

void DevToolsUI::expand_object(JsonValue const& data)
{
    if (!m_bound_tab.has_value() || !data.is_object())
        return;
    auto request_id = data.as_object().get_u64("requestId"sv);
    auto object_id = data.as_object().get_u64("objectId"sv);
    if (!request_id.has_value() || !object_id.has_value())
        return;

    auto scope = DebuggerObjectScope::Console;
    if (auto scope_name = data.as_object().get_string("scope"sv); scope_name.has_value() && *scope_name == "pause"sv)
        scope = DebuggerObjectScope::Pause;

    delegate().retrieve_debugger_object_properties(*m_bound_tab, *object_id, scope,
        [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, request_id = *request_id, object_id = *object_id](ErrorOr<DebuggerObjectProperties, String> result) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            JsonObject message;
            message.set("requestId"sv, request_id);
            message.set("objectId"sv, object_id);
            if (result.is_error()) {
                message.set("ok"sv, false);
                message.set("error"sv, result.error());
            } else {
                auto properties = result.release_value();
                message.set("ok"sv, true);
                if (properties.prototype.has_value())
                    message.set("prototype"sv, serialize_debugger_value(*properties.prototype));
                JsonArray list;
                for (auto const& property : properties.properties) {
                    JsonObject entry;
                    entry.set("name"sv, property.name.to_utf8());
                    if (property.value.has_value())
                        entry.set("value"sv, serialize_debugger_value(*property.value));
                    entry.set("writable"sv, property.writable);
                    entry.set("enumerable"sv, property.enumerable);
                    list.must_append(move(entry));
                }
                message.set("properties"sv, move(list));
            }
            self->async_send_message("objectProperties"sv, move(message));
        });
}

}
