// SPDX-License-Identifier: BSD-2-Clause

void DevToolsUI::register_dom_edits()
{
    register_target_interface("domAction"sv, [this](JsonValue const& data) {
        if (!m_bound_tab.has_value() || !data.is_object())
            return;
        auto const& object = data.as_object();
        auto action = object.get_string("action"sv);
        auto node = object.get_u64("nodeId"sv);
        auto request = object.get_u64("request"sv);
        if (!action.has_value() || !node.has_value() || !request.has_value())
            return;
        Web::UniqueNodeID id { static_cast<i64>(*node) };
        auto respond = [weak_this = make_weak_ptr<DevToolsUI>(), generation = m_generation, tab = m_bound_tab->id, request = *request, copy = *action == "copy"sv](JsonObject message) {
            auto* self = weak_this.ptr();
            if (!self || generation != self->m_generation)
                return;
            if (!self || !self->m_bound_tab.has_value() || self->m_bound_tab->id != tab)
                return;
            if (copy) {
                if (auto html = message.get_string("value"sv); html.has_value()) {
                    Application::the().set_clipboard_text(*html);
                    message = JsonObject {};
                }
            }
            message.set("request"sv, request);
            self->async_send_message("domActionResult"sv, move(message));
        };
        if (*action == "read"sv || *action == "copy"sv) {
            delegate().get_dom_node_outer_html(*m_bound_tab, id, [respond](ErrorOr<String> result) {
                JsonObject message;
                if (result.is_error())
                    message.set("error"sv, result.error().string_literal());
                else if (result.value().is_empty())
                    message.set("error"sv, "Node no longer available"sv);
                else
                    message.set("value"sv, result.release_value());
                respond(move(message));
            });
            return;
        }
        auto complete = [respond](ErrorOr<Web::UniqueNodeID> result) {
            JsonObject message;
            if (result.is_error())
                message.set("error"sv, result.error().string_literal());
            else
                message.set("nodeId"sv, static_cast<u64>(result.value().value()));
            respond(move(message));
        };
        auto value = object.get_string("value"sv);
        if (*action == "html"sv && value.has_value())
            delegate().set_dom_node_outer_html(*m_bound_tab, id, *value, move(complete));
        else if (*action == "rename"sv && value.has_value() && !value->is_empty())
            delegate().set_dom_node_tag(*m_bound_tab, id, Utf16FlyString::from_utf8(*value), move(complete));
        else if (*action == "duplicate"sv)
            delegate().clone_dom_node(*m_bound_tab, id, move(complete));
        else if (*action == "remove"sv)
            delegate().remove_dom_node(*m_bound_tab, id, move(complete));
        else if (*action == "create"sv)
            delegate().create_child_element(*m_bound_tab, id, move(complete));
        else if (*action == "move"sv && object.get_u64("parentId"sv).has_value()) {
            Web::UniqueNodeID parent { static_cast<i64>(*object.get_u64("parentId"sv)) };
            Optional<Web::UniqueNodeID> sibling;
            if (auto next = object.get_u64("before"sv); next.has_value())
                sibling = Web::UniqueNodeID { static_cast<i64>(*next) };
            delegate().insert_dom_node_before(*m_bound_tab, id, parent, sibling, move(complete));
        } else {
            complete(Error::from_string_literal("Invalid DOM action"));
        }
    });
}
