#include "AndroidViewport.h"
#include <AK/JsonArray.h>
#include <AK/Random.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/HTML/ColorPickerUpdateState.h>
#include <LibWebCommon/HTML/SelectItem.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Notifier.h>
#include <LibCore/Promise.h>
#include <LibCore/TimeZone.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ContentBlocking.h>
#include <LibWebView/SearchFormNavigation.h>
#include <LibWebView/Settings.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/PageBackingStores.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/TabPerformanceMonitor.h>
#include <LibWebView/TabHibernationPolicy.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace WebView {

// One shared RGBA frame with a width and height prefix. The activity owns the
// pixels between the frame notification and its acknowledgement on stdin.
class AndroidViewport final : public SettingsObserver {
public:
    AK_ALLOC_WITH_KMALLOC;
    explicit AndroidViewport(OwnPtr<HeadlessWebView> view)
        : m_theme(view->android_theme())
        , m_root(move(view))
    {
    }

    ~AndroidViewport() override
    {
        m_root.clear();
        if (m_pixels)
            munmap(m_pixels, mapping_size);
    }

    ErrorOr<void> start()
    {
        auto home = Core::Environment::get("HOME"sv);
        if (!home.has_value())
            return Error::from_errno(EINVAL);
        auto path = ByteString::formatted("{}/viewport.rgba", *home);
        int fd = open(path.characters(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0)
            return Error::from_errno(errno);
        struct stat info {};
        if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size != static_cast<off_t>(mapping_size)) {
            close(fd);
            return Error::from_errno(EINVAL);
        }
        auto* mapping = mmap(nullptr, mapping_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        auto error = errno;
        close(fd);
        if (mapping == MAP_FAILED)
            return Error::from_errno(error);
        m_pixels = static_cast<u32*>(mapping);
        m_input = Core::Notifier::construct(STDIN_FILENO, Core::Notifier::Type::Read);
        m_input->on_activation = [this] { receive(); };
        m_website = Core::Environment::get("GRIBBLE_ANDROID_WEBSITE"sv).has_value();
        bool const private_tab = Core::Environment::get("GRIBBLE_ANDROID_PRIVATE"sv).has_value();
        if (m_website && private_tab != (m_root->session().is_private() == IsPrivate::Yes))
            return Error::from_string_literal("Android browsing session mode mismatch");
        bind_root();
        return {};
    }

    void bind_root()
    {
        m_root->set_presents_from_cpu_memory(true);
        m_root->set_has_system_focus(m_visible);
        m_root->on_ready_to_paint = [this] { paint(); };
        m_root->on_close = [] { Core::EventLoop::current().quit(0); };
        bind_view(*m_root);
        if (m_website && m_root->is_private() == IsPrivate::No) {
            m_root->set_reports_session_history(true);
            m_root->on_discard_ready = [this] {
                if (m_discard_ticket)
                    dialog('u', json_row(m_discard_ticket, 1));
            };
        }
        if (m_website) {
            m_root->on_child_adopted = [this](HeadlessWebView& child) {
                auto& previous = active_view();
                if (m_picking)
                    cancel_picker();
                if (m_dialog_token.has_value())
                    previous.on_request_dismiss_dialog();
                if (m_select_token.has_value())
                    previous.select_dropdown_closed(m_request, {});
                if (m_color_token.has_value())
                    previous.color_picker_update({}, Web::HTML::ColorPickerUpdateState::Closed);
                previous.set_has_system_focus(false);
                previous.set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
                previous.set_current_tab_of_window(false);
                m_windows.append(&child);
                child.set_presents_from_cpu_memory(true);
                bind_view(child);
                child.on_ready_to_paint = [this, &child] { paint_window(child); };
                show_window();
            };
            m_root->on_child_discarded = [this](HeadlessWebView& child) {
                bool was_current = &active_view() == &child;
                m_windows.remove_first_matching([&](auto* window) { return window == &child; });
                if (was_current)
                    show_window();
            };
        }
    }

    void paint_window(HeadlessWebView& view)
    {
        if (&active_view() == &view)
            paint();
    }

private:
    HeadlessWebView& active_view() { return m_windows.is_empty() ? *m_root : *m_windows.last(); }

    void show_window()
    {
        m_select_token.clear();
        m_color_token.clear();
        m_dialog_token.clear();
        m_searches.clear();
        m_canceling_pick = false;
        m_pending_pick_mode = 0;
        finish_picker();
        m_editing = false;
        m_window_ticket = m_windows.is_empty() ? 0 : static_cast<i32>((++m_window_generation % 0x7fffffffu) + 1);
        notify('i');
        auto& view = active_view();
        view.set_current_tab_of_window(true);
        if (m_size.has_value())
            view.reset_viewport_size(*m_size);
        view.set_has_system_focus(m_visible);
        view.set_system_visibility_state(m_visible ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
        report_navigation();
        report_page_blocks(view.has_traversable() ? view.content_blocking_snapshot().blocked_resources.size() : 0);
        paint();
    }

    void bind_view(HeadlessWebView& view)
    {
        if (m_website) {
            view.on_performance_stats = [this, &view](TabPerformanceStats const& stats) {
                if (&active_view() != &view || !m_monitor_ticket || !m_visible)
                    return;
                JsonArray history;
                for (auto value : stats.cpu_history) {
                    if (history.size() >= 32)
                        break;
                    history.must_append(value);
                }
                dialog('t', json_row(m_monitor_ticket, stats.cpu_percent.value_or(-1.0),
                    stats.memory_bytes.has_value() ? format_performance_bytes(*stats.memory_bytes) : String {},
                    stats.peak_memory_bytes.has_value() ? format_performance_bytes(*stats.peak_memory_bytes) : String {},
                    format_performance_bytes(stats.download_bytes_per_second), format_performance_bytes(stats.upload_bytes_per_second),
                    stats.frames_per_second.value_or(-1.0), stats.other_tabs_sharing_processes, move(history)));
            };
            view.on_find_in_page = [this, &view](size_t index, Optional<size_t> const& total) {
                if (&active_view() != &view)
                    return;
                // WebContent answers each search and traversal in order. A new
                // active document clears matches without answering a query.
                if (!total.has_value()) {
                    m_searches.clear();
                    return;
                }
                if (!m_searches.is_empty())
                    dialog('f', json_row(m_searches.take_first(), index, *total));
            };
            // CanonicalNavigable reports top-level hosted state changes here,
            // including completion of the page's own dark theme detection.
            view.on_picked_cosmetic_filter = [this, &view](String const& filter) {
                if (&active_view() == &view && m_picking && m_pick_mode == 4)
                    finish_picker(false, filter);
            };
            view.on_content_blocking_change = [this, &view](ContentBlockingSnapshot const& snapshot) {
                if (m_root && &active_view() == &view) {
                    report_site_theme();
                    report_page_blocks(snapshot.blocked_resources.size());
                }
            };
            view.on_crash_overlay_state_change = [this, &view](bool) {
                if (m_root && &active_view() == &view)
                    report_site_theme();
            };
            view.on_title_change = [this, &view](auto const&) { if (&active_view() == &view) report_navigation(); };
            view.on_url_change = [this, &view](auto const&) { if (&active_view() == &view) report_navigation(); };
            view.on_loading_state_change = [this, &view](bool) { if (&active_view() == &view) report_navigation(); };
            view.on_load_finish = [this, &view](auto const&) { if (&active_view() == &view) report_navigation(); };
            view.on_browser_history_traversal_complete = [this, &view] { if (&active_view() == &view) report_navigation(); };
        }
        view.on_request_select_dropdown = [this, &view](u64 request, Gfx::IntPoint, i32, Vector<Web::HTML::SelectItem> items) {
            if (&active_view() != &view)
                return view.select_dropdown_closed(request, {});
            m_request = request;
            m_ids.clear();
            JsonArray rows;
            auto add = [&](String label, Optional<u32> id, bool selected) {
                rows.must_append(json_row(move(label), id.has_value(), selected));
                m_ids.append(id);
            };
            auto option = [&](Web::HTML::SelectItemOption const& item) {
                add(item.label.to_well_formed_utf8(), item.disabled ? Optional<u32> {} : item.id, item.selected);
            };
            for (auto const& item : items) {
                item.visit([&](Web::HTML::SelectItemOption const& child) { option(child); },
                    [&](Web::HTML::SelectItemOptionGroup const& group) {
                        add(group.label.to_well_formed_utf8(), {}, false);
                        for (auto const& child : group.items)
                            option(child);
                    },
                    [&](Web::HTML::SelectItemSeparator const&) { add("—"_string, {}, false); });
            }
            m_select_token = ++m_generation;
            if (!dialog('S', json_row(*m_select_token, move(rows)))) {
                m_select_token.clear();
                view.select_dropdown_closed(request, {});
            }
        };
        view.on_close_select_dropdown = [this, &view] {
            if (&active_view() != &view)
                return;
            m_select_token.clear();
            m_ids.clear();
            notify('X');
        };
        // Retain HeadlessWebView's dialog bookkeeping so its accept and
        // dismiss handlers resolve the original WebContent request.
        auto with_dialog = [this, &view](auto pending, bool confirm) {
            return [this, &view, pending = move(pending), confirm](Utf16String const& message) {
                pending(message);
                if (&active_view() != &view)
                    return view.on_request_dismiss_dialog();
                m_dialog_token = ++m_generation;
                if (!dialog('J', json_row(*m_dialog_token, message.to_well_formed_utf8(), confirm))) {
                    m_dialog_token.clear();
                    view.on_request_dismiss_dialog();
                }
            };
        };
        view.on_request_alert = with_dialog(move(view.on_request_alert), false);
        view.on_request_confirm = with_dialog(move(view.on_request_confirm), true);
        view.on_request_color_picker = [this, &view](Color color) {
            if (&active_view() != &view)
                return view.color_picker_update({}, Web::HTML::ColorPickerUpdateState::Closed);
            m_color_token = ++m_generation;
            dialog('P', json_row(*m_color_token, color.value() & 0xffffffu));
        };
        view.on_finish_handling_mouse_event = [this, &view](Web::MouseEvent const& event, Web::EventResult) {
            if (&active_view() != &view)
                return;
            if (m_canceling_pick && event.type == Web::MouseEvent::Type::MouseMove
                && event.position == Gfx::IntPoint(-2, -2).to_type<Web::DevicePixels>()) {
                m_canceling_pick = false;
                if (m_pending_pick_mode)
                    start_picker(exchange(m_pending_pick_mode, 0), m_pending_pick_token);
            }
            if (m_committing && event.type == Web::MouseEvent::Type::MouseMove
                && event.position == Gfx::IntPoint(-1, -1).to_type<Web::DevicePixels>()) {
                m_committing = false;
                notify('E');
            }
        };
        view.on_input_method_state_change = [this, &view] {
            if (&active_view() != &view)
                return;
            bool enabled = view.input_method_state().is_enabled;
            if (enabled != m_editing) {
                m_editing = enabled;
                notify(enabled ? 'K' : 'H');
            }
        };
    }

    void paint()
    {
        if (!m_visible)
            return;
        if (m_busy) {
            m_pending = true;
            return;
        }
        auto frame = active_view().backing_stores().displayed_frame();
        if (!frame.has_value() || !frame->shared_image_buffer)
            return;
        auto bitmap = frame->shared_image_buffer->bitmap_if_present();
        if (!bitmap)
            return;
        int w = frame->size.width();
        int h = frame->size.height();
        if (!valid_size(w, h) || w > bitmap->width() || h > bitmap->height())
            return;
        m_pixels[0] = w;
        m_pixels[1] = h;
        bool rgba = bitmap->format() == Gfx::BitmapFormat::RGBA8888 || bitmap->format() == Gfx::BitmapFormat::RGBx8888;
        for (int y = 0; y < h; ++y) {
            auto const* row = bitmap->scanline(y);
            auto* dest = m_pixels + 2 + y * w;
            for (int x = 0; x < w; ++x) {
                auto pixel = row[x];
                dest[x] = 0xff000000u | (rgba ? pixel : (pixel & 0xff00u) | ((pixel >> 16) & 255u) | ((pixel & 255u) << 16));
            }
        }
        m_busy = true;
        notify('F');
    }

private:
    static constexpr size_t mapping_size = 8 + 4 * 2048 * 2048;
    static bool valid_size(int w, int h) { return w > 0 && h > 0 && w <= 2048 && h <= 2048; }

    static void notify(char code)
    {
        if (write(STDOUT_FILENO, &code, 1) != 1)
            Core::EventLoop::current().quit(1);
    }

    template<typename... Values>
    static JsonArray json_row(Values&&... values)
    {
        JsonArray row;
        (row.must_append(forward<Values>(values)), ...);
        return row;
    }

    static bool dialog(char code, JsonArray const& data)
    {
        auto json = data.serialized();
        if (json.bytes().size() > 1024 * 1024)
            return false;
        u32 size = json.bytes().size();
        notify(code);
        for (auto bytes : { ReadonlyBytes(&size, sizeof(size)), json.bytes() }) {
            while (!bytes.is_empty()) {
                auto sent = write(STDOUT_FILENO, bytes.data(), bytes.size());
                if (sent < 0 && errno == EINTR)
                    continue;
                if (sent <= 0) {
                    Core::EventLoop::current().quit(1);
                    return false;
                }
                bytes = bytes.slice(sent);
            }
        }
        return true;
    }

    Vector<String> const* picked_rules() const
    {
        auto const& content = Application::settings().content_settings();
        auto const& rules = m_pick_mode == 3 ? content.element_invert_selectors_per_host : content.element_background_selectors_per_host;
        auto it = rules.find(m_pick_host);
        return it == rules.end() ? nullptr : &it->value;
    }

    void finish_picker(bool changed = false, String filter = {})
    {
        if (!exchange(m_picking, false))
            return;
        if (!m_pick_token) {
            notify('I');
            return;
        }
        // Return only a single addition or removal from this host and picker mode.
        auto const& url = active_view().url();
        String selector;
        if (!active_view().is_loading() && url.scheme() == "https"sv && url.serialized_host() == m_pick_host) {
            if (m_pick_mode == 4) {
                selector = move(filter);
            } else if (changed) {
                auto* rules = picked_rules();
                Vector<String> empty;
                auto const& after = rules ? *rules : empty;
                auto const& before = m_pick_rules;
                auto const& larger = before.size() > after.size() ? before : after;
                auto const& smaller = before.size() > after.size() ? after : before;
                if (larger.size() == smaller.size() + 1) {
                    size_t index = 0;
                    while (index < smaller.size() && smaller[index] == larger[index])
                        ++index;
                    auto candidate = index;
                    while (index < smaller.size() && smaller[index] == larger[index + 1])
                        ++index;
                    if (index == smaller.size() && larger[candidate].bytes().size() <= 4096)
                        selector = larger[candidate];
                }
            }
        }
        dialog('T', json_row(m_pick_token, m_pick_host, m_pick_mode, selector));
        m_pick_token = 0;
        m_pick_rules.clear();
    }

    void content_settings_changed() override
    {
        // The desktop picker commits through WebContentPage and Settings.
        if (m_pick_mode == 2 || m_pick_mode == 3)
            finish_picker(true);
    }

    void start_picker(i32 x, i32 y)
    {
        auto const& url = active_view().url();
        if ((x < 1 || x > 4) || active_view().is_loading() || url.scheme() != "https"sv || !url.host().has_value() || url.includes_credentials()) {
            if (y > 0)
                dialog('T', json_row(y, String {}, x, String {}));
            else
                notify('I');
            return;
        }
        m_pick_token = y;
        m_pick_mode = x;
        m_pick_host = MUST(String::from_utf8(url.serialized_host()));
        auto* rules = picked_rules();
        m_pick_rules = rules && (x == 2 || x == 3) && y > 0 ? *rules : Vector<String> {};
        m_picking = true;
        active_view().start_content_blocker_element_picker(static_cast<u8>(x == 4 ? 0 : x));
    }

    void cancel_picker()
    {
        m_pending_pick_mode = 0;
        if (!m_picking)
            return;
        Web::KeyEvent escape {};
        escape.type = Web::KeyEvent::Type::KeyDown;
        escape.key = Web::UIEvents::KeyCode::Key_Escape;
        auto up = escape.clone_without_browser_data();
        up.type = Web::KeyEvent::Type::KeyUp;
        active_view().enqueue_input_event(move(escape));
        active_view().enqueue_input_event(move(up));
        // Escape is queued, whereas starting a picker sends IPC directly.
        // Do not let an old Escape close the replacement picker.
        m_canceling_pick = true;
        Web::MouseEvent marker {};
        marker.position = Gfx::IntPoint(-2, -2).to_type<Web::DevicePixels>();
        marker.screen_position = marker.position;
        marker.type = Web::MouseEvent::Type::MouseMove;
        active_view().enqueue_input_event(move(marker));
        finish_picker();
    }

    void report_page_blocks(size_t count)
    {
        if (m_page_blocks == count)
            return;
        m_page_blocks = count;
        dialog('r', json_row(count));
    }

    void report_site_theme()
    {
        auto const& view = active_view();
        int mode = -1;
        if (!view.is_loading() && !view.crash_overlay_active() && view.has_traversable()) {
            auto const& top = view.traversable();
            auto const& hosted = top.hosted_state();
            if (top.active_document().host() && hosted.has_value() && hosted->skinned_top_level_document_id == top.active_document().id())
                mode = hosted->site_skin_light ? 0 : 1;
        }
        if (m_site_theme != mode) {
            m_site_theme = mode;
            dialog('a', json_row(mode));
        }
    }

    static constexpr size_t max_saved_addresses = 32;
    static constexpr size_t max_history_bytes = 24576;

    // Persist only top-level GET addresses. Never serialize a document or its script state.
    JsonArray saved_addresses()
    {
        if (!m_report_addresses || !m_root || !m_windows.is_empty() || m_root->is_loading()
            || m_root->session().is_private() == IsPrivate::Yes || !m_root->has_traversable())
            return {};
        auto const& history = m_root->traversable().session_history();
        if (history.size() < 2)
            return {};
        auto cursor = history.current_top_level_entry_index();
        auto start = cursor > max_saved_addresses / 2 ? cursor - max_saved_addresses / 2 : 0;
        auto end = min(history.size(), start + max_saved_addresses);
        if (end > max_saved_addresses)
            start = end - max_saved_addresses;
        JsonArray urls;
        size_t bytes = 0;
        for (auto i = start; i < end; ++i) {
            auto* entry = history.entry_at(i);
            if (!entry || !entry->document_state->resource.has<Empty>() || !entry->document_state->ever_populated)
                return {};
            auto const& url = entry->url;
            if (url.scheme() != "https"sv || !url.host().has_value() || url.includes_credentials())
                return {};
            auto address = url.serialize();
            bytes += address.bytes().size();
            if (address.bytes().size() > max_address_bytes || bytes > max_history_bytes)
                return {};
            urls.must_append(move(address));
        }
        return json_row(cursor - start, move(urls));
    }

    bool restore_addresses(URL::URL const& current, StringView payload)
    {
        if (!m_report_addresses || !m_windows.is_empty() || m_root->session().is_private() == IsPrivate::Yes)
            return false;
        auto parsed = JsonValue::from_string(payload);
        if (parsed.is_error() || !parsed.value().is_array())
            return false;
        auto const& data = parsed.value().as_array();
        if (data.size() != 2 || !data.at(1).is_array())
            return false;
        auto const& urls = data.at(1).as_array();
        auto cursor = data.at(0).get_u32();
        if (!cursor.has_value() || *cursor >= urls.size() || urls.size() < 2 || urls.size() > max_saved_addresses)
            return false;
        SessionHistorySnapshot snapshot;
        snapshot.current_used_step_index = *cursor;
        for (size_t i = 0; i < urls.size(); ++i) {
            if (!urls.at(i).is_string() || urls.at(i).as_string().bytes().size() > max_address_bytes)
                return false;
            auto url = URL::Parser::basic_parse(urls.at(i).as_string().bytes_as_string_view());
            if (!url.has_value() || url->scheme() != "https"sv || !url->host().has_value() || url->includes_credentials()
                || (i == *cursor && *url != current))
                return false;
            Web::HTML::SessionHistoryEntryDescriptor entry;
            entry.step = static_cast<i32>(i);
            entry.url = url.release_value();
            entry.document_state.id = Application::the().allocate_ui_process_cross_process_id();
            entry.document_state.ever_populated = true;
            entry.document_state.origin = entry.url.origin();
            entry.classic_history_api_state = Web::HTML::storage_serialization_record_for_null();
            entry.navigation_api_key = Utf16String::from_utf8(generate_random_uuid());
            entry.navigation_api_id = Utf16String::from_utf8(generate_random_uuid());
            entry.directive_state_id = Application::the().allocate_ui_process_cross_process_id();
            snapshot.used_steps.append(entry.step);
            snapshot.entries.append(move(entry));
        }
        return !m_root->restore_session_history_from_snapshot(move(snapshot)).is_error();
    }

    void report_navigation()
    {
        if (active_view().is_loading()) {
            m_pending_pick_mode = 0;
            m_canceling_pick = false;
            finish_picker();
        }
        auto const& url = active_view().displayed_url();
        auto show_url = (url.scheme() == "https"sv || url.scheme() == "http"sv)
            && !url.includes_credentials() && url.serialize().bytes().size() <= max_address_bytes;
        auto title = active_view().title().to_well_formed_utf8();
        dialog('L', json_row(show_url ? url.serialize() : String {}, active_view().is_loading(), active_view().can_navigate_back() || !m_windows.is_empty(), active_view().can_navigate_forward(), title.bytes().size() <= 1024 ? title : String {}, m_window_ticket, saved_addresses()));
        report_site_theme();
    }

    // A navigation or style header is followed by its UTF-8 payload. Reads from the
    // activity pipe may be split, so never wait for more input on the UI loop.
    bool queue_search(i32 ticket)
    {
        if (active_view().is_loading() || m_searches.size() >= 64) {
            dialog('f', json_row(ticket, 0, -1));
            return false;
        }
        m_searches.append(ticket);
        return true;
    }

    bool apply_website_preferences(StringView text)
    {
        auto parsed = JsonValue::from_string(text);
        if (parsed.is_error() || !parsed.value().is_object())
            return false;
        auto& requested = parsed.value().as_object();
        if (requested.size() != 5 || !requested.has_array("languages"sv) || !requested.has_object("autoplay"sv) || !requested.get_bool("globalPrivacyControl"sv).has_value())
            return false;

        auto dns = requested.get_object("dnsSettings"sv);
        if (!dns.has_value())
            return false;
        if (dns->get_string("mode"sv) == "custom"sv) {
            auto server = dns->get_string("server"sv);
            if (!server.has_value() || server->is_empty() || server->bytes().size() > 254 || !dns->get_u16("port"sv).value_or(0))
                return false;
        }

        // The phone can set only the cache limit, never arbitrary Hub variables.
        constexpr auto cache_key = "network.http_cache.maximum_size_mb"sv;
        auto config = requested.get_object("configVariables"sv);
        if (!config.has_value() || config->size() != 1)
            return false;
        auto limit = config->get_u64(cache_key);
        if (!limit.has_value() || !*limit || *limit > NumericLimits<i64>::max() / MiB)
            return false;
        auto& settings = Application::settings();
        auto snapshot = settings.serialize_json();
        auto merged = snapshot.as_object().get_object("configVariables"sv).value();
        merged.set(cache_key, *limit);
        requested.set("configVariables"sv, move(merged));

        auto matches = [&](JsonValue const& snapshot) {
            bool equal = true;
            requested.for_each_member([&](auto const& key, auto const& value) {
                auto actual = snapshot.as_object().get(key);
                equal &= actual.has_value() && actual->equals(value);
            });
            return equal;
        };
        if (matches(snapshot))
            return true;
        requested.for_each_member([&](auto const& key, auto const& value) {
            snapshot.as_object().set(key, value);
        });
        // A bad locale or autoplay exception can be silently dropped by the
        // desktop parser. Reject the entire edit before publishing any part.
        if (!matches(Settings::create_from_json(snapshot).serialize_json()))
            return false;
        settings.replace_with_json(snapshot, Settings::PersistChange::No);
        return matches(settings.serialize_json());
    }

    bool apply_blocking(StringView text)
    {
        auto parsed = JsonValue::from_string(text);
        if (parsed.is_error() || !parsed.value().is_object())
            return false;
        auto const& blockers = parsed.value().as_object();
        auto dynamic = blockers.get_string("dynamicRules"sv);
        auto lists = blockers.get_array("localLists"sv);
        if (!dynamic.has_value() || !lists.has_value())
            return false;
        auto& settings = Application::settings();
        auto snapshot = settings.serialize_json();
        snapshot.as_object().set("contentBlockers"sv, parsed.release_value());
        // Use the desktop parser before publishing. It can silently reject
        // invalid dynamic rules and malformed list identifiers on load.
        auto candidate = Settings::create_from_json(snapshot);
        if (candidate.dynamic_content_blocking_rules() != *dynamic)
            return false;
        for (auto const& row : lists->values()) {
            if (!row.is_object())
                return false;
            auto identifier = row.as_object().get_string("identifier"sv);
            if (!identifier.has_value() || !candidate.content_blocker_list(*identifier).has_value())
                return false;
        }
        settings.replace_with_json(snapshot, Settings::PersistChange::No);
        return true;
    }

    ErrorOr<void> request_log(StringView command)
    {
        auto& session = m_root ? active_view().session() : Application::default_session();
        if (!m_website || session.is_private() != IsPrivate::No)
            return Error::from_string_literal("No regular tab");
        auto& log = session.content_blocking_log();
        bool enabled = m_command.value != 0;
        bool publish = log.enabled() != enabled;
        TRY(session.set_content_blocking_log_enabled(enabled));
        if (command != "read"sv) {
            auto since = command.to_number<i64>();
            if (!since.has_value())
                return Error::from_string_literal("Invalid time range");
            TRY(session.clear_android_log_since(*since));
            publish = true;
        }
        if (publish) {
            WebContentClient::for_each_client([&](WebContentClient& client) {
                client.for_each_page([&](WebContentPage& page) {
                    if (&page.view().session() == &session)
                        Application::the().apply_content_blocking_policy(page);
                    return IterationDecision::Continue;
                });
                return IterationDecision::Continue;
            });
        }

        JsonArray rows;
        Optional<u64> cursor;
        while (enabled) {
            auto page = TRY(log.page_after(cursor));
            for (auto const& entry : page.entries) {
                rows.must_append(json_row(entry.source_url.value_or(String {}), entry.destination_url,
                    to_underlying(entry.request_type), to_underlying(entry.action), entry.received_at_ms));
            }
            if (!page.has_more)
                break;
            cursor = page.next_cursor;
        }
        if (!dialog('l', json_row(m_command.y, true, log.totals().dropped, move(rows))))
            return Error::from_string_literal("Oversized log");
        return {};
    }

    void receive_payload()
    {
        auto count = read(STDIN_FILENO, m_payload.data() + m_offset, m_payload.size() - m_offset);
        if (count < 0 && (errno == EINTR || errno == EAGAIN))
            return;
        if (count <= 0) {
            Core::EventLoop::current().quit(0);
            return;
        }
        m_offset += static_cast<size_t>(count);
        if (m_offset != m_payload.size())
            return;
        auto payload = move(m_payload);
        m_offset = 0;
        StringView text { payload.data(), payload.size() };
        if (m_command.op == 'l') {
            if (request_log(text).is_error())
                dialog('l', json_row(m_command.y, false, 0, JsonArray {}));
            return;
        }
        if (m_command.op == 'z') {
            auto& app = Application::the();
            bool night = m_command.y != 0;
            bool changed = app.system_prefers_dark() != night;
            bool zone_changed = m_command.value && !Core::TimeZone::set_current_time_zone(text).is_error();
            if (changed)
                app.set_system_prefers_dark(night);
            else if (zone_changed)
                app.run_force_dark_maintenance(true);
            return;
        }
        if (m_command.op == 'p') {
            dialog('p', json_row(m_command.y, apply_website_preferences(text)));
            return;
        }
        if (m_command.op == 'b') {
            dialog('b', json_row(m_command.y, apply_blocking(text)));
            return;
        }
        if (m_command.op == 'F') {
            if (!m_root)
                return;
            auto query = Utf16String::try_from_utf8(text);
            if (!query.is_error() && queue_search(m_command.value))
                active_view().find_in_page(query.value(), m_command.y ? CaseSensitivity::CaseSensitive : CaseSensitivity::CaseInsensitive);
            return;
        }
        if (m_command.op == 'H') {
            auto parsed = JsonValue::from_string(text);
            if (parsed.is_error() || !parsed.value().is_object())
                return;
            auto const& style = parsed.value().as_object();
            auto appearance = style.get_object("appearance"sv);
            auto content = style.get_object("content"sv);
            if (!appearance.has_value() || !content.has_value())
                return;
            auto& settings = Application::settings();
            settings.set_appearance(Settings::parse_appearance(JsonValue { *appearance }));
            auto next = Settings::parse_content_settings(JsonValue { *content });
            // Only Reset restores the original site selectors. Other edits must
            // keep any selections made by WebContent since this session began.
            if (!m_command.y) {
                auto const& current = settings.content_settings();
                next.element_background_selectors_per_host = current.element_background_selectors_per_host;
                next.element_invert_selectors_per_host = current.element_invert_selectors_per_host;
            }
            if (m_root && m_root->session().is_private() == IsPrivate::Yes) {
                // The regular settings snapshot is persisted. Temporary choices
                // belong only in the desktop engine's private host maps.
                settings.forget_private_host_settings();
                if (auto temporary = style.get_object("temporary"sv); temporary.has_value()) {
                    auto choices = Settings::parse_content_settings(JsonValue { *temporary });
                    for (auto const& [host, enabled] : choices.force_dark_per_host)
                        settings.set_force_dark_for_host(host, enabled, IsPrivate::Yes, choices.background_only_per_host.contains(host));
                    for (auto const& [host, zoom] : choices.zoom_per_host)
                        settings.set_zoom_for_host(host, zoom, IsPrivate::Yes);
                }
            }
            settings.set_content_settings(move(next));
            return;
        }
        bool const is_form = m_command.op == 'n';
        auto address_length = (is_form || m_command.op == '2') ? static_cast<size_t>(m_command.y) : text.length();
        auto url = URL::Parser::basic_parse(text.substring_view(0, address_length));
        if (!url.has_value() || url->scheme() != "https"sv || !url->host().has_value() || url->includes_credentials()) {
            report_navigation();
            return;
        }
        if (m_command.op == '2' && restore_addresses(*url, text.substring_view(address_length)))
            return;
        if (!is_form) {
            active_view().load_from_browser_ui(*url);
            return;
        }
        auto body = ByteBuffer::copy(text.bytes().slice(address_length));
        if (!body.is_error()) {
            auto navigation = prepare_search_form_navigation(url.release_value(), body.release_value());
            if (!navigation.is_error()) {
                active_view().load(navigation.release_value(), WebView::WebContentPage::BrowserUI {});
                return;
            }
        }
        report_navigation();
    }

    bool can_discard() const
    {
        return m_website && !m_visible && m_root && m_size.has_value() && m_windows.is_empty()
            && !m_picking && !m_dialog_token.has_value() && !m_select_token.has_value() && !m_color_token.has_value()
            && m_root->is_private() == IsPrivate::No && m_root->displayed_url().scheme() == "https"sv;
    }

    void cancel_discard()
    {
        if (!m_discard_ticket)
            return;
        m_root->did_decline_discard();
        dialog('u', json_row(exchange(m_discard_ticket, 0), 0));
    }

    void begin_discard(i32 ticket)
    {
        // Use desktop inactivity protections for both manual and timed requests.
        constexpr auto reason = ViewImplementation::DiscardReason::Inactivity;
        if (ticket <= 0 || m_discard_ticket || !can_discard() || !m_root->may_be_discarded(reason, {}, MonotonicTime::now())) {
            dialog('u', json_row(ticket, 0));
            return;
        }
        m_discard_ticket = ticket;
        m_root->request_discard(reason);
    }

    void complete_discard(i32 ticket, bool approved)
    {
        if (!ticket || ticket != m_discard_ticket)
            return;
        if (!approved || !can_discard())
            return cancel_discard();
        auto history = m_root->session_history_snapshot();
        if (!TabHibernationPolicy::validate_snapshot_for_native_restore(history).eligible())
            return cancel_discard();
        auto state = m_root->keep_state_for_discarding();
        if (!state.has_value())
            return cancel_discard();
        m_saved_state = *state;
        m_history = move(history);
        m_discard_ticket = 0;
        m_monitor_ticket = 0;
        m_searches.clear();
        m_root->update_state_of_discarded_tab();
        m_root.clear();
        m_site_theme = -1;
        m_page_blocks = 0;
        dialog('u', json_row(ticket, 2));
    }

    ErrorOr<void> wake()
    {
        cancel_discard();
        if (m_root)
            return {};
        m_root = TRY(HeadlessWebView::try_create(m_theme, *m_size));
        bind_root();
        m_root->restore_state_of_discarded_tab(exchange(m_saved_state, 0));
        dialog('u', json_row(0, 3));
        TRY(m_root->restore_session_history_from_snapshot(m_history.release_value()));
        return {};
    }

    void receive()
    {
        if (!m_payload.is_empty())
            return receive_payload();
        auto count = read(STDIN_FILENO, reinterpret_cast<u8*>(&m_command) + m_offset, sizeof(m_command) - m_offset);
        if (count < 0 && (errno == EINTR || errno == EAGAIN))
            return;
        if (count <= 0) {
            Core::EventLoop::current().quit(0);
            return;
        }
        m_offset += static_cast<size_t>(count);
        if (m_offset != sizeof(m_command))
            return;
        m_offset = 0;
        auto [op, x, y, value] = m_command;
        if (op == 'u')
            return begin_discard(x);
        if (op == 'j')
            return complete_discard(x, y != 0);
        if (op == 'w' || (op == 'V' && x) || op == 'N' || op == 'n' || op == 'B' || op == 'G' || op == 'Z') {
            if (wake().is_error()) {
                Core::EventLoop::current().quit(1);
                return;
            }
        }
        // A sleeping tab still owns the Hub, policy and browsing session.
        if (!m_root) {
            switch (op) {
            case 'A': m_busy = false; m_pending = false; return;
            case 'R':
                if (valid_size(x, y))
                    m_size = Gfx::IntSize(x, y).to_type<Web::DevicePixels>();
                return;
            case '1': case 'k': case 'K': case 'H': case 'b': case 'p': case 'l': case 'm': case 'c': case 'd': case 'z': case 'Q':
                break;
            case 'F':
                // Consume the complete payload even if the page is gone.
                break;
            default:
                return;
            }
        }
        switch (op) {
        case 'A':
            m_busy = false;
            if (exchange(m_pending, false))
                paint();
            break;
        case 'V':
            m_visible = x != 0;
            active_view().set_current_tab_of_window(m_visible);
            active_view().set_has_system_focus(m_visible);
            active_view().set_system_visibility_state(m_visible ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
            if (m_visible)
                paint();
            break;
        case 'R':
            if (valid_size(x, y)) {
                m_size = Gfx::IntSize(x, y).to_type<Web::DevicePixels>();
                active_view().reset_viewport_size(*m_size);
            }
            break;
        case 'S':
            if (m_select_token.has_value() && *m_select_token == static_cast<u32>(x)) {
                Optional<u32> id;
                if (y >= 0 && static_cast<size_t>(y) < m_ids.size())
                    id = m_ids[y];
                m_select_token.clear();
                m_ids.clear();
                active_view().select_dropdown_closed(m_request, id);
            }
            break;
        case 'J':
            if (m_dialog_token.has_value() && *m_dialog_token == static_cast<u32>(x)) {
                m_dialog_token.clear();
                if (y == 1)
                    active_view().on_request_accept_dialog();
                else
                    active_view().on_request_dismiss_dialog();
            }
            break;
        case 'P':
            if (m_color_token.has_value() && *m_color_token == static_cast<u32>(x)) {
                Optional<Color> color;
                if (y >= 0 && y <= 0xffffff)
                    color = Color::from_rgbx(y);
                m_color_token.clear();
                active_view().color_picker_update(color, Web::HTML::ColorPickerUpdateState::Closed);
            }
            break;
        case 'D':
        case 'M':
        case 'U':
        case 'X':
        case 'T':
        case 'W': {
            Web::MouseEvent event {};
            event.position = Gfx::IntPoint(x, y).to_type<Web::DevicePixels>();
            event.screen_position = event.position;
            if (op == 'W') {
                event.type = Web::MouseEvent::Type::MouseWheel;
                event.wheel_delta_y = value;
                event.wheel_delta_precision = Web::WheelDeltaPrecision::Precise;
                event.wheel_tick_120ths_y = Web::wheel_tick_120ths_from_pixel_delta(value, event.wheel_delta_precision);
                active_view().enqueue_input_event(move(event));
                break;
            }
            event.type = Web::MouseEvent::Type::MouseDown;
            event.button = Web::UIEvents::MouseButton::Primary;
            event.buttons = event.button;
            event.click_count = 1;
            if (op != 'T') {
                if (op == 'M') {
                    event.type = Web::MouseEvent::Type::MouseMove;
                    event.button = Web::UIEvents::MouseButton::None;
                } else if (op != 'D') {
                    event.type = op == 'U' ? Web::MouseEvent::Type::MouseUp : Web::MouseEvent::Type::MouseCancel;
                    event.buttons = Web::UIEvents::MouseButton::None;
                }
                active_view().enqueue_input_event(move(event));
                break;
            }
            auto up = event.clone_without_browser_data();
            up.type = Web::MouseEvent::Type::MouseUp;
            up.buttons = Web::UIEvents::MouseButton::None;
            active_view().enqueue_input_event(move(event));
            active_view().enqueue_input_event(move(up));
            break;
        }
        case 'E': {
            // Apply is a native button. Move focus just as Tab would, then
            // acknowledge a queued off-page move after the field's change event.
            m_committing = true;
            if (m_editing) {
                Web::KeyEvent tab {};
                tab.key = Web::UIEvents::KeyCode::Key_Tab;
                tab.type = Web::KeyEvent::Type::KeyDown;
                auto up = tab.clone_without_browser_data();
                up.type = Web::KeyEvent::Type::KeyUp;
                active_view().enqueue_input_event(move(tab));
                active_view().enqueue_input_event(move(up));
            }
            Web::MouseEvent marker {};
            marker.position = Gfx::IntPoint(-1, -1).to_type<Web::DevicePixels>();
            marker.screen_position = marker.position;
            marker.type = Web::MouseEvent::Type::MouseMove;
            active_view().enqueue_input_event(move(marker));
            break;
        }
        case 'C':
            if (x > 0 && x <= 0x10ffff && !(x >= 0xd800 && x <= 0xdfff)) {
                using Web::UIEvents::KeyCode;
                Web::KeyEvent event {};
                event.type = Web::KeyEvent::Type::KeyDown;
                event.code_point = x;
                event.key = x == 8 ? KeyCode::Key_Backspace : x == 10 ? KeyCode::Key_Return : Web::UIEvents::code_point_to_key_code(x);
                event.should_insert_text = x >= 32;
                auto up = event.clone_without_browser_data();
                up.type = Web::KeyEvent::Type::KeyUp;
                up.should_insert_text = false;
                active_view().enqueue_input_event(move(event));
                active_view().enqueue_input_event(move(up));
            }
            break;
        case 'Y':
            if (!m_website)
                break;
            cancel_picker();
            if (x != 0) {
                if (m_canceling_pick) {
                    m_pending_pick_mode = x;
                    m_pending_pick_token = y;
                } else {
                    start_picker(x, y);
                }
            }
            break;
        case 'd':
            if (m_website) {
                auto& app = Application::the();
                String revision;
                if (!x || !app.reload_android_force_dark_data().is_error()) {
                    if (x && m_root)
                        active_view().force_dark_compatibility_data_changed();
                    revision = app.force_dark_data_status().get_string("dataRevision"sv).value_or(String {});
                }
                dialog('d', json_row(revision));
            }
            break;
        case 't':
            if (m_website && active_view().session().is_private() == IsPrivate::No && x >= 0) {
                (void)TabPerformanceMonitor::the();
                m_monitor_ticket = x;
                Application::settings().set_config_variable(ConfigVariableID::ShowTabPerformanceMonitor, x != 0);
            }
            break;
        case 'I': {
            // Only the isolated settings document receives section requests.
            auto const& url = active_view().url();
            if (!m_website && url.scheme() == "about"sv && url.serialize_path() == "settings"sv
                && x >= -1 && x < 512 && y > 0 && value == 0)
                active_view().run_javascript(MUST(String::formatted("window.dispatchEvent(new CustomEvent('phoneSettingsJump', {{detail:[{},{}]}}))", x, y)));
            break;
        }
        case 'k':
        case 'K': {
            // Timed requests use the high 30 bits of y and all of value for epoch milliseconds.
            auto mask = y & 3;
            auto since_ms = (static_cast<i64>(static_cast<u32>(y) >> 2) << 32) | static_cast<u32>(value);
            if (!m_website || x <= 0 || !mask || (op == 'k' ? since_ms != 0 : since_ms == 0)) {
                dialog('k', json_row(x, false));
                break;
            }
            using Options = Application::ClearBrowsingDataOptions;
            Options options;
            if (op == 'K')
                options.since = UnixDateTime::from_milliseconds_since_epoch(since_ms);
            if (mask & 1)
                options.delete_site_data = Options::Delete::Yes;
            if (mask & 2)
                options.delete_cached_files = Options::Delete::Yes;
            Application::the().clear_browsing_data(options)
                ->when_resolved([ticket = x](Empty) { dialog('k', json_row(ticket, true)); })
                .when_rejected([ticket = x](Error const&) { dialog('k', json_row(ticket, false)); });
            break;
        }
        case 'm':
            if (m_website && (!m_root || active_view().session().is_private() == IsPrivate::No)) {
                JsonArray rows;
                Application::process_manager().for_each_process([&](Process& process) {
                    if (process.is_private() == IsPrivate::Yes || rows.size() >= 128)
                        return;
                    rows.must_append(json_row(process.pid(), String::from_utf8_without_validation(process_name_from_type(process.type()).bytes())));
                });
                dialog('m', json_row(x, move(rows)));
            }
            break;
        case 'c':
            if (m_website)
                dialog('c', json_row((m_root ? active_view().session() : Application::default_session()).reported_blocked_decision_count(), Application::settings().content_blocker_request_protections()));
            break;
        case 'f':
            if (!m_website)
                break;
            if (!x)
                active_view().find_in_page_end();
            else if (queue_search(value)) {
                if (x > 0)
                    active_view().find_in_page_next_match();
                else
                    active_view().find_in_page_previous_match();
            }
            break;
        case 'l':
        case 'z':
            if (x <= 0 || x > 128) {
                Core::EventLoop::current().quit(1);
                return;
            }
            m_payload.resize(static_cast<size_t>(x));
            break;
        case '1':
            m_report_addresses = m_website && x == 1;
            if (m_report_addresses && m_root)
                report_navigation();
            break;
        case '2':
            if (!m_website || y <= 0 || static_cast<size_t>(y) > max_address_bytes || x <= y || static_cast<size_t>(x - y) > max_history_bytes) {
                Core::EventLoop::current().quit(1);
                return;
            }
            m_payload.resize(static_cast<size_t>(x));
            break;
        case 'n':
            // A single packet carries the address prefix and encoded form.
            if (!m_website || y <= 0 || static_cast<size_t>(y) > max_address_bytes || x <= y || static_cast<size_t>(x - y) > max_search_form_bytes) {
                Core::EventLoop::current().quit(1);
                return;
            }
            m_payload.resize(static_cast<size_t>(x));
            break;
        case 'p':
        case 'b':
        case 'F':
        case 'H':
        case 'N':
            if (!m_website || x <= 0 || static_cast<size_t>(x) > ((op == 'b' || op == 'p') ? max_policy_bytes : op == 'H' ? max_style_bytes : max_address_bytes)) {
                Core::EventLoop::current().quit(1);
                return;
            }
            m_payload.resize(static_cast<size_t>(x));
            break;
        case 'G':
            if (m_website && active_view().can_navigate_forward())
                active_view().traverse_the_history_by_delta(1);
            break;
        case 'O':
            if (m_website)
                active_view().stop_loading();
            break;
        case 'Z':
            if (m_website)
                active_view().reload();
            break;
        case 'q':
            if (!m_windows.is_empty() && x == m_window_ticket)
                active_view().request_close();
            break;
        case 'B':
            if (m_picking)
                cancel_picker();
            else if (active_view().can_navigate_back())
                active_view().traverse_the_history_by_delta(-1);
            else if (!m_windows.is_empty())
                active_view().request_close();
            else
                notify('B');
            break;
        case 'Q':
            Core::EventLoop::current().quit(0);
            break;
        }
    }

    Core::AnonymousBuffer m_theme;
    OwnPtr<HeadlessWebView> m_root;
    Optional<SessionHistorySnapshot> m_history;
    u64 m_saved_state { 0 };
    i32 m_discard_ticket { 0 };
    Vector<HeadlessWebView*> m_windows;
    Optional<Web::DevicePixelSize> m_size;
    RefPtr<Core::Notifier> m_input;
    u32* m_pixels { nullptr };
    struct Command {
        i32 op, x, y, value;
    } m_command {};
    size_t m_offset { 0 };
    static constexpr size_t max_address_bytes = 8192;
    static constexpr size_t max_policy_bytes = 8 * 1024 * 1024;
    static constexpr size_t max_style_bytes = 2 * 1024 * 1024;
    Vector<char> m_payload;
    Vector<i32> m_searches;
    u32 m_window_generation { 0 };
    i32 m_window_ticket { 0 };
    i32 m_monitor_ticket { 0 };
    int m_site_theme { -1 };
    size_t m_page_blocks { 0 };
    bool m_website { false };
    bool m_report_addresses { false };
    bool m_picking { false };
    bool m_canceling_pick { false };
    i32 m_pending_pick_mode { 0 };
    i32 m_pending_pick_token { 0 };
    i32 m_pick_token { 0 };
    i32 m_pick_mode { 0 };
    String m_pick_host;
    Vector<String> m_pick_rules;
    u64 m_request { 0 };
    u32 m_generation { 0 };
    Optional<u32> m_select_token;
    Optional<u32> m_color_token;
    Optional<u32> m_dialog_token;
    Vector<Optional<u32>> m_ids;
    bool m_visible { true };
    bool m_busy { false };
    bool m_pending { false };
    bool m_editing { false };
    bool m_committing { false };
};

ErrorOr<int> run_android_viewport(OwnPtr<HeadlessWebView> view, URL::URL const& url)
{
    auto& root = *view;
    auto viewport = make<AndroidViewport>(move(view));
    TRY(viewport->start());
    root.load_from_browser_ui(url);
    return Core::EventLoop::current().exec();
}

}
