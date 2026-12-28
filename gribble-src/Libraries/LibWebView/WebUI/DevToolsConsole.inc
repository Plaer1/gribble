// SPDX-License-Identifier: BSD-2-Clause

static void set_console_location(JsonObject& output, Vector<StackFrame> const& frames)
{
    for (auto const& frame : frames) {
        if (!frame.file.has_value() || frame.file->is_empty())
            continue;
        JsonObject location;
        location.set("file"sv, *frame.file);
        location.set("line"sv, frame.line.value_or(0));
        location.set("column"sv, frame.column.value_or(0));
        output.set("location"sv, move(location));
        return;
    }
}

void DevToolsUI::register_console_edits()
{
    register_target_interface("consoleCopy"sv, [this](JsonValue const& data) {
        if (!m_bound_tab.has_value() || !data.is_object())
            return;
        if (auto text = data.as_object().get_string("text"sv); text.has_value())
            Application::the().set_clipboard_text(*text);
    });

    register_target_interface("completeConsole"sv, [this](JsonValue const& data) {
        if (!m_bound_tab.has_value() || !data.is_object())
            return;
        auto request = data.as_object().get_u64("requestId"sv);
        auto prefix = data.as_object().get_string("prefix"sv);
        if (!request.has_value() || !prefix.has_value())
            return;
        delegate().complete_console_input(*m_bound_tab, *prefix, [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, id = *request, tab = m_bound_tab->id](auto result) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            if (!self || !self->m_bound_tab.has_value() || self->m_bound_tab->id != tab)
                return;
            JsonObject message;
            message.set("requestId"sv, id);
            JsonArray matches;
            if (!result.is_error()) {
                auto completion = result.release_value();
                message.set("prefix"sv, move(completion.match_prop));
                if (completion.matches.has_value()) {
                    for (auto const& name : *completion.matches) {
                        if (matches.size() == 100)
                            break;
                        matches.must_append(name);
                    }
                }
            }
            message.set("matches"sv, move(matches));
            self->async_send_message("consoleCompletion"sv, move(message));
        });
    });

    register_target_interface("inspectConsoleObject"sv, [this](JsonValue const& data) {
        if (!m_bound_tab.has_value() || !data.is_object())
            return;
        auto request = data.as_object().get_u64("requestId"sv);
        auto object = data.as_object().get_u64("objectId"sv);
        if (!request.has_value() || !object.has_value())
            return;
        delegate().retrieve_debugger_object_properties(*m_bound_tab, *object, DebuggerObjectScope::Console,
            [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, id = *request, tab = m_bound_tab->id](auto result) {
                auto* self = weak_this.ptr();
                if (!self || generation != self->m_generation)
                    return;
                if (!self || !self->m_bound_tab.has_value() || self->m_bound_tab->id != tab)
                    return;
                JsonObject message;
                message.set("requestId"sv, id);
                if (result.is_error()) {
                    message.set("error"sv, result.release_error());
                } else {
                    auto inspected = result.release_value();
                    JsonArray properties;
                    for (auto const& property : inspected.properties) {
                        if (properties.size() == 100)
                            break;
                        JsonObject item;
                        item.set("name"sv, property.name.to_utf8());
                        if (property.value.has_value())
                            item.set("value"sv, serialize_debugger_value(*property.value));
                        properties.must_append(move(item));
                    }
                    message.set("truncated"sv, properties.size() < inspected.properties.size());
                    message.set("properties"sv, move(properties));
                }
                self->async_send_message("consoleProperties"sv, move(message));
            });
    });
}
