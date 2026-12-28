// SPDX-License-Identifier: BSD-2-Clause

static Optional<String> inspected_storage_host(DevTools::TabDescription const& tab)
{
    auto view = ViewImplementation::find_view_by_id(tab.id);
    if (!view.has_value())
        return {};
    auto url = view->url();
    if (url.scheme() != "https"sv && url.scheme() != "http"sv)
        return {};
    auto host = DevTools::storage_host_for_url(url);
    if (host != DevTools::storage_host_for_url(tab.url))
        return {};
    return host;
}

static bool cookie_visible_for_host(HTTP::Cookie::Cookie const& cookie, String const& host)
{
    // The delegate returns the whole browsing session's jar. Show the first-party
    // cookies for this host only, including paths other than the current page.
    return cookie.partition_key.is_empty()
        && (cookie.host_only ? cookie.domain == host : HTTP::Cookie::domain_matches(host, cookie.domain));
}

void DevToolsUI::load_cookies(JsonValue const&)
{
    if (!m_bound_tab.has_value())
        return;

    if (!m_storage_listener) {
        m_storage_listener = delegate().add_storage_change_listener(*m_bound_tab, [weak = make_weak_ptr<DevToolsUI>()](DevTools::DevToolsDelegate::StorageChange change) {
            if (!weak || !weak->m_bound_tab.has_value() || weak->m_navigating || inspected_storage_host(*weak->m_bound_tab) != change.host)
                return;
            JsonObject event;
            event.set("endpoint"sv, change.storage_endpoint == Web::StorageAPI::StorageEndpointType::SessionStorage ? "session"sv : "local"sv);
            weak->async_send_message("storageChanged"sv, move(event));
        });
    }
    if (!m_idb_listener) {
        m_idb_listener = delegate().add_indexed_database_change_listener(*m_bound_tab, [weak = make_weak_ptr<DevToolsUI>()](JsonObject) {
            if (!weak || !weak->m_bound_tab.has_value() || weak->m_navigating)
                return;
            JsonObject event;
            event.set("endpoint"sv, "indexeddb"sv);
            weak->async_send_message("storageChanged"sv, move(event));
        });
    }

    m_visible_cookies.clear();
    JsonArray cookies;
    JsonObject message;
    auto origin = inspected_storage_host(*m_bound_tab);
    if (origin.has_value()) {
        auto host = DevTools::storage_host_name(*origin);
        if (host.has_value()) {
            for (auto const& cookie : delegate().cookies(*m_bound_tab)) {
                if (!cookie_visible_for_host(cookie, *host))
                    continue;
                auto entry = serialize_cookie(cookie);
                entry.as_object().set("hostOnly"sv, cookie.host_only);
                entry.as_object().set("index"sv, static_cast<u64>(m_visible_cookies.size()));
                cookies.must_append(move(entry));
                m_visible_cookies.append(cookie);
            }
        }
    } else {
        message.set("error"sv, "Cookie editing requires an HTTP or HTTPS page."sv);
    }
    message.set("cookies"sv, move(cookies));
    async_send_message("cookies"sv, move(message));
}

static ErrorOr<void> edit_inspected_cookie(DevTools::DevToolsDelegate& delegate, DevTools::TabDescription const& tab, String const& origin, Vector<HTTP::Cookie::Cookie> const& visible, JsonObject const& data, StringView action)
{
    auto host = DevTools::storage_host_name(origin);
    auto name = data.get_string("name"sv);
    auto path = data.get_string("path"sv);
    auto value = data.get_string("value"sv);
    if (!host.has_value() || !name.has_value() || !path.has_value() || !value.has_value() || !path->starts_with_bytes("/"sv))
        return Error::from_string_literal("Invalid cookie fields");

    HTTP::Cookie::Cookie cookie;
    if (action == "create"sv) {
        cookie.name = *name;
        cookie.path = *path;
        cookie.domain = *host;
        cookie.host_only = true;
        cookie.expiry_time = UnixDateTime::from_unix_time_parts(3000, 1, 1, 0, 0, 0, 0);
        cookie.creation_time = cookie.last_access_time = UnixDateTime::now();
        cookie.same_site = HTTP::Cookie::SameSite::Lax;
    } else {
        auto index = data.get_u64("index"sv);
        if (!index.has_value() || *index >= visible.size())
            return Error::from_string_literal("Cookie is no longer available");
        cookie = visible[*index];
        if (!cookie_visible_for_host(cookie, *host) || cookie.name != *name || cookie.path != *path || data.get_string("domain"sv) != cookie.domain || data.get_bool("hostOnly"sv) != cookie.host_only || data.get_string("original"sv) != cookie.value)
            return Error::from_string_literal("Cookie changed. Refresh and try again.");
    }

    auto matches = [&](HTTP::Cookie::Cookie const& other) {
        return cookie.name == other.name && cookie.path == other.path && cookie.host_only == other.host_only && cookie.domain == other.domain && cookie.partition_key == other.partition_key;
    };
    bool exists = false;
    for (auto const& item : delegate.cookies(tab)) {
        if (!matches(item))
            continue;
        exists = true;
        if (action == "create"sv || item.value != cookie.value || item.secure != cookie.secure || item.http_only != cookie.http_only || item.same_site != cookie.same_site || item.expiry_time != cookie.expiry_time)
            return Error::from_string_literal("Cookie already exists or changed. Refresh and try again.");
    }
    if (action != "create"sv && !exists)
        return Error::from_string_literal("Cookie was removed");

    if (action == "delete"sv) {
        delegate.delete_cookies(tab, { cookie });
    } else {
        cookie.value = *value;
        cookie.secure = data.get_bool("secure"sv).value_or(cookie.secure);
        cookie.http_only = data.get_bool("httpOnly"sv).value_or(cookie.http_only);
        // Identity is immutable. Never remove the original before a successful set.
        TRY(delegate.set_cookie(tab, {}, cookie));
    }
    for (auto const& item : delegate.cookies(tab)) {
        if (!matches(item))
            continue;
        if (action != "delete"sv && item.value == cookie.value && item.secure == cookie.secure && item.http_only == cookie.http_only)
            return {};
        return Error::from_string_literal("Cookie change rejected");
    }
    if (action != "delete"sv)
        return Error::from_string_literal("Cookie was not saved");
    return {};
}

void DevToolsUI::register_storage_edits()
{
    register_target_interface("storageAction"sv, [this](JsonValue const& data) {
        auto const& object = data.as_object();
        auto action = object.get_string("action"sv);
        auto endpoint = object.get_string("endpoint"sv);
        auto request = object.get_u64("request"sv);
        if (!action.has_value() || !endpoint.has_value() || !request.has_value())
            return;

        auto respond = [weak = make_weak_ptr<DevToolsUI>(), generation = m_generation, request = *request](ErrorOr<JsonObject> result) {
            if (!weak || weak->m_generation != generation)
                return;
            JsonObject message;
            if (result.is_error())
                message.set("error"sv, result.error().string_literal());
            else
                message = result.release_value();
            message.set("request"sv, request);
            weak->async_send_message("storageResult"sv, move(message));
        };
        auto host = inspected_storage_host(*m_bound_tab);
        if (!host.has_value() || object.get_string("origin"sv) != *host)
            return respond(Error::from_string_literal("Page origin changed or unavailable"));

        if (*endpoint == "indexeddb"sv) {
            auto path = object.get_string("path"sv);
            if (!path.has_value())
                return respond(Error::from_string_literal("Missing IndexedDB path"));
            if (*action == "list"sv) {
                JsonArray names;
                if (!path->is_empty())
                    names.must_append(*path);
                JsonObject options;
                options.set("offset"sv, object.get_u64("offset"sv).value_or(0));
                options.set("size"sv, 50);
                delegate().inspect_indexed_database_objects(*m_bound_tab, *host, move(names), move(options), move(respond));
            } else if (*action == "deleteDatabase"sv) {
                delegate().delete_indexed_database(*m_bound_tab, *host, *path, move(respond));
            } else if (*action == "clearStore"sv) {
                delegate().clear_indexed_database_object_store(*m_bound_tab, *host, *path, move(respond));
            } else if (*action == "deleteRecord"sv) {
                delegate().delete_indexed_database_record(*m_bound_tab, *host, *path, move(respond));
            } else {
                respond(Error::from_string_literal("Unsupported IndexedDB operation"));
            }
            return;
        }
        if (*action != "create"sv && *action != "edit"sv && *action != "delete"sv && *action != "clear"sv)
            return respond(Error::from_string_literal("Unsupported storage operation"));
        if (*endpoint == "cookies"sv && *action != "clear"sv) {
            auto result = edit_inspected_cookie(delegate(), *m_bound_tab, *host, m_visible_cookies, object, *action);
            if (result.is_error())
                return respond(result.release_error());
            return respond(JsonObject {});
        }
        if (*endpoint != "local"sv && *endpoint != "session"sv)
            return respond(Error::from_string_literal("Unknown storage type"));
        auto type = *endpoint == "local"sv ? Web::StorageAPI::StorageEndpointType::LocalStorage : Web::StorageAPI::StorageEndpointType::SessionStorage;
        // Check the current value again before applying a draft.
        delegate().inspect_storage(*m_bound_tab, type, [weak = make_weak_ptr<DevToolsUI>(), generation = m_generation, respond, type, host = *host, input = object](ErrorOr<Vector<DevTools::DevToolsDelegate::StorageItem>> items) {
            if (!weak || weak->m_generation != generation || !weak->m_bound_tab.has_value() || inspected_storage_host(*weak->m_bound_tab) != host)
                return;
            if (items.is_error())
                return respond(items.release_error());
            auto action = input.get_string("action"sv);
            auto& tab = *weak->m_bound_tab;
            if (*action == "clear"sv) {
                if (input.get_u64("count"sv) != items.value().size())
                    return respond(Error::from_string_literal("Storage changed. Refresh and try again."));
                auto result = weak->delegate().clear_storage(tab, type, host);
                if (result.is_error())
                    return respond(result.release_error());
            } else {
                auto key = input.get_string("name"sv);
                auto value = input.get_string("value"sv);
                if (!key.has_value() || !value.has_value())
                    return respond(Error::from_string_literal("Missing key or value"));
                Optional<String> previous;
                for (auto const& item : items.value()) {
                    if (item.name == *key)
                        previous = item.value;
                }
                if ((*action == "create"sv && previous.has_value()) || (*action != "create"sv && (!previous.has_value() || *previous != input.get_string("original"sv))))
                    return respond(Error::from_string_literal("Storage changed. Refresh and try again."));
                auto result = *action == "delete"sv ? weak->delegate().remove_storage_item(tab, type, host, *key) : weak->delegate().set_storage_item(tab, type, host, *key, *value);
                if (result.is_error())
                    return respond(result.release_error());
            }
            respond(JsonObject {});
        });
    });
}
