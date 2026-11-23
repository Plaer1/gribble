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
#include <LibJS/ConsoleLogLevel.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebCommon/WebView/DOMNodeProperties.h>
#include <LibWebCommon/WebView/Debugger.h>
#include <LibWebView/Application.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/DevToolsUI.h>

namespace WebView {

static StringView console_level_name(JS::ConsoleLogLevel level)
{
    switch (level) {
    case JS::ConsoleLogLevel::Assert:
        return "assert"sv;
    case JS::ConsoleLogLevel::Count:
        return "count"sv;
    case JS::ConsoleLogLevel::CountReset:
        return "countReset"sv;
    case JS::ConsoleLogLevel::Debug:
        return "debug"sv;
    case JS::ConsoleLogLevel::Dir:
        return "dir"sv;
    case JS::ConsoleLogLevel::DirXML:
        return "dirxml"sv;
    case JS::ConsoleLogLevel::Error:
        return "error"sv;
    case JS::ConsoleLogLevel::Group:
        return "group"sv;
    case JS::ConsoleLogLevel::GroupCollapsed:
        return "groupCollapsed"sv;
    case JS::ConsoleLogLevel::Info:
        return "info"sv;
    case JS::ConsoleLogLevel::Log:
        return "log"sv;
    case JS::ConsoleLogLevel::TimeEnd:
        return "timeEnd"sv;
    case JS::ConsoleLogLevel::TimeLog:
        return "timeLog"sv;
    case JS::ConsoleLogLevel::Table:
        return "table"sv;
    case JS::ConsoleLogLevel::Trace:
        return "trace"sv;
    case JS::ConsoleLogLevel::Warn:
        return "warn"sv;
    }
    return "log"sv;
}

static JsonValue serialize_debugger_value(WebView::DebuggerValue const& value)
{
    JsonObject object;
    switch (value.type) {
    case WebView::DebuggerValueType::Undefined:
        object.set("type"sv, "undefined"sv);
        break;
    case WebView::DebuggerValueType::Null:
        object.set("type"sv, "null"sv);
        break;
    case WebView::DebuggerValueType::Boolean:
        object.set("type"sv, "boolean"sv);
        object.set("booleanValue"sv, value.boolean_value);
        break;
    case WebView::DebuggerValueType::Number:
        object.set("type"sv, "number"sv);
        object.set("numberValue"sv, value.number_value);
        break;
    case WebView::DebuggerValueType::String:
        object.set("type"sv, "string"sv);
        break;
    case WebView::DebuggerValueType::BigInt:
        object.set("type"sv, "bigint"sv);
        break;
    case WebView::DebuggerValueType::Object:
        object.set("type"sv, "object"sv);
        object.set("objectClass"sv, value.object_class);
        object.set("objectId"sv, value.object_id);
        break;
    case WebView::DebuggerValueType::Uninitialized:
        object.set("type"sv, "uninitialized"sv);
        break;
    }
    object.set("text"sv, value.text.to_utf8());
    return object;
}

DevTools::DevToolsDelegate& DevToolsUI::delegate() const
{
    return Application::the();
}

DevToolsUI::~DevToolsUI()
{
    unbind_tab();
}

void DevToolsUI::register_interfaces()
{
    if (has_client()) {
        if (auto* page = client().page(page_id()))
            m_own_view_id = page->view().view_id();
    }

    register_interface("initialize"sv, [this](auto const& data) { initialize(data); });
    register_interface("listTabs"sv, [this](auto const&) { send_tabs(); });
    register_interface("selectTab"sv, [this](auto const& data) { select_tab(data); });
    register_interface("refreshDom"sv, [this](auto const&) { refresh_dom({}); });
    register_interface("inspectNode"sv, [this](auto const& data) { inspect_node(data); });
    register_interface("highlightNode"sv, [this](auto const& data) { highlight_node(data); });
    register_interface("clearHighlight"sv, [this](auto const&) { clear_highlight({}); });
    register_interface("evaluate"sv, [this](auto const& data) { evaluate(data); });
    register_interface("startNodePicker"sv, [this](auto const&) { start_node_picker({}); });
    register_interface("stopNodePicker"sv, [this](auto const&) { stop_node_picker({}); });
}

void DevToolsUI::send_tabs()
{
    JsonArray tabs;
    for (auto const& description : delegate().tab_list()) {
        // The panel's own tab (and any other about:devtools tab) is not an inspection target.
        if (description.id == m_own_view_id || description.url.starts_with_bytes("about:devtools"sv))
            continue;
        JsonObject tab;
        tab.set("id"sv, description.id);
        tab.set("title"sv, description.title);
        tab.set("url"sv, description.url);
        tabs.must_append(move(tab));
    }

    JsonObject message;
    message.set("tabs"sv, move(tabs));
    message.set("boundTabId"sv, m_bound_tab.has_value() ? JsonValue { m_bound_tab->id } : JsonValue {});
    async_send_message("tabs"sv, move(message));
}

void DevToolsUI::initialize(JsonValue const& data)
{
    send_tabs();

    auto preferred_tab_id = data.is_object() ? data.as_object().get_u64("preferredTabId"sv) : Optional<u64> {};
    Optional<DevTools::TabDescription> candidate;

    for (auto const& description : delegate().tab_list()) {
        if (description.id == m_own_view_id || description.url.starts_with_bytes("about:devtools"sv))
            continue;
        if (preferred_tab_id.has_value() && description.id == *preferred_tab_id) {
            candidate = description;
            break;
        }
        if (!candidate.has_value())
            candidate = description;
    }

    if (!candidate.has_value()) {
        JsonObject message;
        message.set("error"sv, "No inspectable tab is open. Open a web page, then use the tab picker."sv);
        async_send_message("status"sv, move(message));
        return;
    }

    bind_tab(*candidate);
}

void DevToolsUI::select_tab(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto tab_id = data.as_object().get_u64("tabId"sv);
    if (!tab_id.has_value())
        return;

    for (auto const& description : delegate().tab_list()) {
        if (description.id == *tab_id) {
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

    // Tell the page it has a DevTools client so it collects layout and console data for us, exactly as the remote
    // protocol does when a watcher actor attaches.
    delegate().did_connect_devtools_client(description);
    delegate().start_sending_console_output(description, true, true);

    delegate().listen_for_console_messages(description, [weak_this = make_weak_ptr<DevToolsUI>()](ConsoleOutput output) {
        auto* self = weak_this.ptr();
        if (!self)
            return;
        JsonObject message;
        self->serialize_console_output(output, message);
        self->async_send_message("consoleMessage"sv, move(message));
    });

    delegate().listen_for_dom_properties(description, [weak_this = make_weak_ptr<DevToolsUI>()](DOMNodeProperties properties) {
        auto* self = weak_this.ptr();
        if (!self)
            return;
        JsonObject message;
        switch (properties.type) {
        case DOMNodeProperties::Type::Layout:
            message.set("type"sv, "layout"sv);
            break;
        case DOMNodeProperties::Type::ComputedStyle:
            message.set("type"sv, "computed-style"sv);
            break;
        case DOMNodeProperties::Type::AppliedStyleRules:
            message.set("type"sv, "applied-style-rules"sv);
            break;
        case DOMNodeProperties::Type::UsedFonts:
            message.set("type"sv, "used-fonts"sv);
            break;
        }
        message.set("properties"sv, move(properties.properties));
        self->async_send_message("nodeProperties"sv, move(message));
    });

    JsonObject bound;
    bound.set("id"sv, description.id);
    bound.set("title"sv, description.title);
    bound.set("url"sv, description.url);
    async_send_message("boundTab"sv, move(bound));

    load_dom_tree();
}

void DevToolsUI::unbind_tab()
{
    if (!m_bound_tab.has_value())
        return;

    if (m_node_picker_active) {
        delegate().stop_node_picker(*m_bound_tab);
        m_node_picker_active = false;
    }
    delegate().clear_highlighted_dom_node(*m_bound_tab);
    delegate().clear_inspected_dom_node(*m_bound_tab);
    delegate().stop_listening_for_console_messages(*m_bound_tab);
    delegate().stop_listening_for_dom_properties(*m_bound_tab);
    delegate().did_disconnect_devtools_client(*m_bound_tab);

    m_bound_tab.clear();
}

void DevToolsUI::load_dom_tree()
{
    if (!m_bound_tab.has_value())
        return;

    delegate().inspect_tab(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>()](ErrorOr<JsonValue> tree) {
        auto* self = weak_this.ptr();
        if (!self)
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
    delegate().inspect_dom_node(*m_bound_tab, DOMNodeProperties::Type::Layout, unique_node_id, {});
    delegate().inspect_dom_node(*m_bound_tab, DOMNodeProperties::Type::ComputedStyle, unique_node_id, {});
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

    delegate().evaluate_javascript(*m_bound_tab, *script, [weak_this = make_weak_ptr<DevToolsUI>(), request_id = *request_id](ErrorOr<WebView::DebuggerValue> result) {
        auto* self = weak_this.ptr();
        if (!self)
            return;
        JsonObject message;
        message.set("requestId"sv, request_id);
        if (result.is_error()) {
            message.set("ok"sv, false);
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

    delegate().start_node_picker(*m_bound_tab, [weak_this = make_weak_ptr<DevToolsUI>()](DevTools::DevToolsDelegate::NodePickerEvent event) {
        auto* self = weak_this.ptr();
        if (!self)
            return;

        JsonObject message;
        switch (event.type) {
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Hovered:
            message.set("type"sv, "hovered"sv);
            break;
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Picked:
            message.set("type"sv, "picked"sv);
            self->m_node_picker_active = false;
            break;
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Previewed:
            message.set("type"sv, "previewed"sv);
            break;
        case DevTools::DevToolsDelegate::NodePickerEvent::Type::Canceled:
            message.set("type"sv, "canceled"sv);
            self->m_node_picker_active = false;
            break;
        }
        if (event.node_id.has_value()) {
            message.set("nodeId"sv, static_cast<u64>(event.node_id->value()));
            if (event.type == DevTools::DevToolsDelegate::NodePickerEvent::Type::Picked)
                self->request_node_properties(static_cast<u64>(event.node_id->value()));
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
        },
        [&](ConsoleTrace const& trace) {
            out.set("kind"sv, "trace"sv);
            out.set("level"sv, "trace"sv);
            out.set("label"sv, trace.label);
        },
        [&](ConsoleGroupEnd const&) {
            out.set("kind"sv, "groupEnd"sv);
            out.set("level"sv, "groupEnd"sv);
        });
}

}
