/*
 * Copyright (c) 2020, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022, Sam Atkins <atkinssj@serenityos.org>
 * Copyright (c) 2024-2025, Tim Ledbetter <tim.ledbetter@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/Array.h>
#include <AK/Base64.h>
#include <AK/JsonObject.h>
#include <AK/JsonArray.h>
#include <AK/Random.h>
#include <AK/SourceLocation.h>
#include <LibWebCommon/Appearance/OpenClankAccents.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/TemporaryChange.h>
#include <AK/Utf16StringBuilder.h>
#include <LibAudio/RecordStream.h>
#include <LibCamera/CaptureStream.h>
#include <LibFetch/Loader/ContentBlocker.h>
#include <LibGC/Heap.h>
#include <LibGC/HeapVector.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Color.h>
#include <LibGfx/Font/Font.h>
#include <LibGfx/FourCC.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibWeb/CSS/StyleValues/StyleValue.h>
#include <LibWeb/CSS/ComputedValues.h>
#include <LibWeb/CSS/StyleComputer.h>
#include <LibWeb/CSS/StyleEngineInput.h>
#include <LibWeb/CSS/StyleScope.h>
#include <LibWeb/CSS/StyleSheetState.h>
#include <LibWeb/Compositor/CompositorHost.h>
#include <LibWeb/ContentBlocking/DocumentCosmeticRuntime.h>
#include <LibWeb/DOM/AbstractElement.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/Element.h>
#include <LibWeb/DOM/Range.h>
#include <LibWeb/DOM/Text.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/DecodedImageData.h>
#include <LibWeb/HTML/CheckUnloadingCanceledState.h>
#include <LibWeb/HTML/DecodedImageData.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/EventNames.h>
#include <LibWeb/HTML/FormAssociatedTextControlElement.h>
#include <LibWeb/HTML/HTMLCanvasElement.h>
#include <LibWeb/HTML/HTMLIFrameElement.h>
#include <LibWeb/HTML/HTMLImageElement.h>
#include <LibWeb/HTML/HTMLInputElement.h>
#include <LibWeb/HTML/HTMLLinkElement.h>
#include <LibWeb/HTML/HTMLMediaElement.h>
#include <LibWeb/HTML/HTMLSelectElement.h>
#include <LibWeb/HTML/HTMLVideoElement.h>
#include <LibWeb/HTML/HistoryExecutor.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/NavigableContainer.h>
#include <LibWeb/HTML/OffscreenCanvas.h>
#include <LibWeb/HTML/Parser/HTMLParser.h>
#include <LibWeb/HTML/RemoteNavigable.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/HTML/TagNames.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/HTML/WindowProxy.h>
#include <LibWeb/Layout/Node.h>
#include <LibWeb/MediaCapture/MediaDevices.h>
#include <LibWeb/MediaClient/RemotePlaybackManager.h>
#include <LibWeb/MediaSession/ActiveMediaSessionTracker.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Page/WebsiteBackground.h>
#include <LibWeb/Page/ScreenshotCaptureLimits.h>
#include <LibWeb/Page/PageState.h>
#include <LibWeb/Page/RenderingStats.h>
#include <LibWeb/Painting/BoxViews.h>
#include <LibWeb/Painting/PaintFacts.h>
#include <LibWeb/PictureInPicture/PictureInPictureController.h>
#include <LibWeb/Platform/EventLoopPlugin.h>
#include <LibWeb/PointerLock/PointerLock.h>
#include <LibWeb/SVG/SVGDecodedImageData.h>
#include <LibWeb/Selection/Selection.h>
#include <LibWeb/ServiceWorker/ServiceWorkerGlobalScope.h>
#include <LibWeb/WebDriver/JSON.h>
#include <LibWeb/WebIDL/Promise.h>
#include <LibWebCommon/Appearance/PageAppearance.h>
#include <LibWebCommon/Bindings/CSS.h>
#include <LibWebCommon/Clipboard/SystemClipboard.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebCommon/Fetch/Engine/NetworkActivity.h>
#include <LibWebCommon/HTML/NavigationPopulationRequest.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebCommon/Page/Screenshot.h>

extern "C" {

// Defined in Bindings/Rust/src/web_gl/exports.rs.
void web_webgl_lose_contexts_of_this_thread();
void web_webgl_restore_contexts_of_this_thread();
}

namespace Web {

namespace {

Optional<bool> detect_native_dark_theme(DOM::Document& document, JsonArray const& hints, bool system_dark, bool is_top_frame)
{
    bool has_applicable_hint = false;
    size_t processed_hints = 0;
    for (auto const& value : hints.values()) {
        if (processed_hints++ >= 128)
            break;
        if (!value.is_object())
            continue;
        auto const& hint = value.as_object();
        bool iframe_hint = hint.has("iframe"sv);
        if (!is_top_frame && !iframe_hint)
            continue;
        if (hint.get_bool("noDarkTheme"sv).value_or(false))
            return false;
        if (hint.get_bool("systemTheme"sv).value_or(false) && system_dark)
            return true;
        auto target_selector = hint.get_string("target"sv);
        auto matches = hint.get_array("match"sv);
        if (!target_selector.has_value() || !matches.has_value() || target_selector->is_empty() || target_selector->bytes().size() > 4096 || matches->is_empty())
            continue;
        has_applicable_hint = true;
        auto* target = DOM::RustFFI::rust_dom_theme_target(&document, Utf16String::from_utf8(target_selector->bytes_as_string_view()).raw_identity());
        if (!target)
            continue;
        size_t processed_matches = 0;
        for (auto const& match_value : matches->values()) {
            if (processed_matches++ >= 128)
                break;
            if (!match_value.is_string() || match_value.as_string().is_empty() || match_value.as_string().bytes().size() > 4096)
                continue;
            if (DOM::RustFFI::rust_dom_theme_matches(target, Utf16String::from_utf8(match_value.as_string().bytes_as_string_view()).raw_identity()))
                return true;
        }
    }
    // A target/match hint is intentionally left pending when its target or authored class has not
    // appeared yet. Document::update_style retries it on later authored style/mutation updates.
    if (has_applicable_hint)
        return {};

    auto root = document.document_element();
    if (!root)
        return {};
    if (auto const* meta = as_if<DOM::Element>(DOM::RustFFI::rust_dom_theme_target(&document, "meta[name=\"color-scheme\"]"_utf16.raw_identity()))) {
        if (auto content = meta->get_attribute(Utf16FlyString::from_utf8("content"sv)); content.has_value()) {
            auto value = Utf16View(*content).trim_ascii_whitespace();
            if (value.equals_ignoring_ascii_case("dark"sv) || value.equals_ignoring_ascii_case("only dark"sv))
                return true;
            if (value.equals_ignoring_ascii_case("light"sv) || value.equals_ignoring_ascii_case("only light"sv))
                return false;
        }
    }
    if (root->has_class(Utf16FlyString::from_utf8("dark"sv)))
        return true;
    if (auto body = document.body(); body && body->has_class(Utf16FlyString::from_utf8("dark"sv)))
        return true;
    if (auto theme = root->get_attribute(Utf16FlyString::from_utf8("data-theme"sv)); theme.has_value() && Utf16View(*theme).equals_ignoring_ascii_case("dark"sv))
        return true;



    auto root_style = root->computed_style();
    if (!root_style)
        return {};
    auto background_for = [](DOM::Element const& element, CSS::ComputedValues const& style) {
        auto const* background = element.style_group<CSS::ComputedValues::BackgroundValues>();
        return background ? background->background_color_value(style.color()) : Gfx::Color::Transparent;
    };
    auto root_background = background_for(*root, *root_style);
    auto body = document.body();
    Gfx::Color body_background { Gfx::Color::Transparent };
    if (body) {
        auto body_style = body->computed_style();
        if (body_style)
            body_background = background_for(*body, *body_style);
    }
    auto text_color = root_style->color();
    auto srgb_lightness = [](Gfx::Color color) {
        return (0.2126 * color.red() + 0.7152 * color.green() + 0.0722 * color.blue()) / 255.0;
    };
    auto luminance = [&](Gfx::Color color) {
        double alpha = color.alpha() / 255.0;
        return (1.0 - alpha) + alpha * srgb_lightness(color);
    };
    if (root_background.alpha() == 0 && body_background.alpha() == 0)
        return Optional<bool> { srgb_lightness(text_color) > 0.5 };
    auto root_luminance = luminance(root_background);
    auto body_luminance = (1.0 - body_background.alpha() / 255.0) * root_luminance
        + body_background.alpha() / 255.0 * srgb_lightness(body_background);
    if (body_background.alpha() == 0)
        body_luminance = root_luminance;
    return Optional<bool> { body_luminance < 0.5 };
}

}

GC_DEFINE_ALLOCATOR(Page);

GC::Ref<Page> Page::create(GC::Ref<PageClient> page_client)
{
    return GC::Heap::the().allocate<Page>(page_client);
}

Page::Page(GC::Ref<PageClient> client)
    : m_client(client)
    , m_state(*web_page_state_create(*this, client))
    , m_history_executor(GC::Heap::the().allocate<HTML::HistoryExecutor>(*this))
    , m_picture_in_picture_controller(GC::Heap::the().allocate<PictureInPicture::PictureInPictureController>(*this))
    , m_hover_link(DOM::RustFFI::rust_page_hover_link_create())
    , m_active_media_session_tracker(make<MediaSession::ActiveMediaSessionTracker>(*this))
{
}

Page::~Page() = default;

void Page::finalize()
{
    forget_rendering_pending(*this);
    DOM::RustFFI::rust_page_hover_link_release(exchange(m_hover_link, nullptr));
    Base::finalize();
}

void Page::set_hover_link_client(void* connection, void (*show)(void* connection, u64 page_id, void const* url), u64 page_id)
{
    DOM::RustFFI::rust_page_hover_link_set_client(m_hover_link, connection, page_id, show);
}

void Page::reset_hover_link_for_testing()
{
    DOM::RustFFI::rust_page_hover_link_reset_for_testing(m_hover_link);
}

void Page::acquire_screen_wake_lock()
{
    if (m_active_screen_wake_lock_count++ == 0)
        client().page_did_change_screen_wake_lock_state(ScreenWakeLockState::Acquired);
}

void Page::release_screen_wake_lock()
{
    VERIFY(m_active_screen_wake_lock_count > 0);
    if (--m_active_screen_wake_lock_count == 0)
        client().page_did_change_screen_wake_lock_state(ScreenWakeLockState::Released);
}

bool Page::has_compositor_host() const
{
    return m_client->compositor_host();
}

void Page::retire_page_compositor_context(OwnPtr<Compositor::CompositorContextHandle> context)
{
    m_retired_page_compositor_context = move(context);
}

OwnPtr<Compositor::CompositorContextHandle> Page::take_retired_page_compositor_context()
{
    return move(m_retired_page_compositor_context);
}

void Page::drop_retired_page_compositor_context()
{
    m_retired_page_compositor_context.clear();
}

void Page::ensure_compositor_host()
{
    if (!m_client->supports_compositor())
        return;

    m_client->ensure_compositor_host();
}

Compositor::CompositorHost& Page::compositor_host()
{
    auto* compositor_host = m_client->compositor_host();
    VERIFY(compositor_host);
    return *compositor_host;
}

Compositor::CompositorHost const& Page::compositor_host() const
{
    auto const* compositor_host = m_client->compositor_host();
    VERIFY(compositor_host);
    return *compositor_host;
}

void Page::visit_edges(GC::Cell::Visitor& visitor)
{
    Base::visit_edges(visitor);
    if (m_context_menu_request.has_value())
        visitor.visit(m_context_menu_request->target);
    visitor.visit(m_top_level_traversable);
    visitor.visit(m_navigables_being_destroyed);
    visitor.visit(m_history_executor);
    visitor.visit(m_picture_in_picture_controller);
    visitor.visit(m_client);
    visitor.visit(m_website_background);
    visitor.visit(m_state);
    visitor.visit(m_find_in_page_session);
    m_active_media_session_tracker->visit_edges(visitor);
    visitor.visit(m_on_pending_dialog_closed);
    visitor.visit(m_offscreen_canvases_pending_placeholder_commit);

    visitor.visit(m_unloading_canceled_checks);
}

// https://html.spec.whatwg.org/multipage/interaction.html#user-attention
bool Page::top_level_traversable_has_user_attention() const
{
    // A top-level traversable has user attention when its system visibility state is "visible", and it either has
    // system focus or user agent widgets directly related to it can receive keyboard input channeled from the
    // operating system.
    // FIXME: Also give the top-level traversable user attention while a user agent widget related to it, such as the
    //        location bar, can receive keyboard input.
    return m_system_visibility_state == HTML::VisibilityState::Visible && client().has_focus();
}

// https://html.spec.whatwg.org/multipage/interaction.html#activation-notification
// NB: The UI process gathers the windows of steps 2 to 4, which documents in other processes can hold, and names each
//     one this page hosts.
void Page::notify_document_about_user_activation(HTML::CrossProcessId document_id)
{
    for (auto const& navigable : hosted_navigables()) {
        auto document = navigable->active_document();
        if (!document || !document->is_fully_active() || document->id() != document_id)
            continue;

        // 5.1. Set window's last activation timestamp to the current high resolution time.
        // 5.2. Set window's has history-action activation to true.
        // 5.3. Set window's has sticky activation to true.
        // 5.4. Notify the close watcher manager about user activation given window.
        document->window()->notify_about_user_activation();
        return;
    }
}

// The navigable keyboard input goes to in the tab, which is the top-level traversable until focus moves into another.
GC::Ptr<HTML::Navigable> Page::focused_navigable() const
{
    if (m_focused_navigable && !m_focused_navigable->has_been_destroyed())
        return m_focused_navigable.ptr();
    return m_top_level_traversable;
}

GC::Ptr<HTML::LocalNavigable> Page::hosted_focused_navigable() const
{
    return as_if<HTML::LocalNavigable>(focused_navigable().ptr());
}

void Page::update_primary_selection()
{
    if (!enable_primary_paste())
        return;
    auto navigable = hosted_focused_navigable();
    if (!navigable)
        return;
    if (auto text = navigable->selected_text(); !text.is_empty())
        client().page_did_update_primary_selection(text);
}

void Page::system_focus_changed()
{
    for (auto const& navigable : hosted_navigables()) {
        auto document = navigable->active_document();
        if (!document)
            continue;
        auto window = document->window();
        if (!window)
            continue;
        if (auto media_devices = window->media_devices_if_created())
            media_devices->system_focus_changed();
    }

    if (auto focused_navigable = hosted_focused_navigable()) {
        if (auto focused_document = focused_navigable->active_document()) {
            HTML::TemporaryExecutionContext execution_context { focused_document->relevant_settings_object() };
            DOM::RustFFI::rust_html_dispatch_system_focus_events(focused_document.ptr(), client().has_focus());
        }
    }
    if (m_website_background)
        m_website_background->focus_changed();
}

void Page::set_focused_navigable(HTML::Navigable& navigable)
{
    if (m_focused_navigable == &navigable)
        return;
    update_focused_navigable(navigable);

    // NB: The UI process holds the tab's focused navigable and tells the other pages of the tab. A navigable hosted by
    //     another process is focused there, and that process tells it.
    if (is<HTML::LocalNavigable>(navigable))
        m_client->page_did_change_focused_navigable(navigable.id());
}

void Page::focused_navigable_changed_in_another_page(HTML::CrossProcessId id)
{
    // NB: The focus update steps ran in the page that moved focus, for the documents it hosts. The documents this page
    //     hosts go from the focus chain they held to the one the tab's focused navigable shows here.
    auto root = top_level_traversable();
    auto old_focused_area = root->currently_focused_area();
    update_focused_navigable(navigable_with_id(id));
    auto new_focused_area = root->currently_focused_area_shown_by_focused_navigable();
    if (old_focused_area == new_focused_area)
        return;
    DOM::RustFFI::rust_html_run_focus_update_steps_between(old_focused_area.ptr(), new_focused_area.ptr());
}

void Page::update_focused_navigable(GC::Ptr<HTML::Navigable> navigable)
{
    invalidate_compositor_keyboard_scroll_state();
    GC::Ptr<HTML::Navigable> previously_focused_navigable = m_focused_navigable.ptr();
    m_focused_navigable = navigable;
    for (auto const& root : local_roots())
        root->set_needs_repaint();

    // A navigable below the top-level traversable paints its focus ring, caret and selection as focused only while it
    // is the focused navigable, so the two navigables focus moved between record again.
    for (auto navigable_whose_focus_changed : { previously_focused_navigable, navigable }) {
        auto* local_navigable = navigable_whose_focus_changed ? as_if<HTML::LocalNavigable>(*navigable_whose_focus_changed) : nullptr;
        if (auto document = local_navigable ? local_navigable->active_document() : nullptr)
            Painting::request_document_repaint(*document, InvalidateDisplayList::PaintCommands);
    }
}

void Page::navigable_document_destroyed(Badge<DOM::Document>, HTML::LocalNavigable& navigable)
{
    // NB: The tab's focused navigable outlives the documents it shows, and is cleared when it is itself destroyed.
    if (GC::Ref { navigable } == m_mouse_event_tracking_navigable.ptr())
        m_mouse_event_tracking_navigable = nullptr;
}

void Page::queue_screenshot_task(Compositing::ScreenshotRequestId request_id, Optional<UniqueNodeID> node_id, ScreenshotOrigin origin)
{
    if (!has_local_traversable()) {
        cancel_screenshot(request_id);
        return;
    }
    m_screenshot_tasks.enqueue(RasterScreenshotTask { request_id, node_id, origin });
    local_traversable()->set_needs_repaint();
    client().request_frame();
}

// The Browser hears from the compositor whether the screenshot was taken.
static void ignore_screenshot_result(Compositor::ScreenshotResult) { }
void Page::queue_svg_screenshot_task(Compositing::ScreenshotRequestId request_id, bool full_page, bool include_document, Vector<Gfx::IntRect> selection)
{
    if (!has_local_traversable()) {
        cancel_screenshot(request_id);
        return;
    }
    m_screenshot_tasks.enqueue(SVGScreenshotTask { .request_id = request_id, .full_page = full_page, .include_document = include_document, .selection = move(selection) });
    local_traversable()->set_needs_repaint();
    client().request_frame();
}

static Gfx::DoubleRect archive_rect(CSSPixelRect rect)
{
    return { rect.x().to_double(), rect.y().to_double(), rect.width().to_double(), rect.height().to_double() };
}

static void append_escaped_archive_text(StringBuilder& out, StringView value)
{
    for (auto ch : value) {
        switch (ch) {
        case '&':
            out.append("&amp;"sv);
            break;
        case '<':
            out.append("&lt;"sv);
            break;
        case '"':
            out.append("&quot;"sv);
            break;
        default:
            out.append(ch);
            break;
        }
    }
}

static CSSPixelRect element_bounds(DOM::Element const& element)
{
    CSSPixelRect rect;
    DOM::RustFFI::rust_dom_element_bounding_client_rect(&element, &rect);
    return rect;
}

static String archive_property(DOM::Element const& element, CSS::PropertyID property)
{
    auto style = element.computed_style();
    if (!style)
        return {};
    auto value = style->computed_style_value(property);
    return value ? value->to_string(CSS::SerializationMode::Normal) : String {};
}

static bool archive_range_is_visible(DOM::Element& element, Gfx::DoubleRect rect, Layout::BegunRead const& read)
{
    if (rect.is_empty() || !DOM::RustFFI::rust_dom_archive_range_is_visible(&element))
        return false;
    for (auto* ancestor = &element; ancestor; ancestor = ancestor->flat_tree_parent_element()) {
        auto const* layout = ancestor->layout_node(read);
        if (!layout)
            continue;
        if ((layout->overflow_x() != CSS::Overflow::Visible || layout->overflow_y() != CSS::Overflow::Visible)
            && !archive_rect(element_bounds(*ancestor)).contains(rect))
            return false;

        auto legacy_clip = archive_property(*ancestor, CSS::PropertyID::Clip);
        if (archive_property(*ancestor, CSS::PropertyID::ClipPath) != "none"sv
            || archive_property(*ancestor, CSS::PropertyID::MaskImage) != "none"sv
            || (!legacy_clip.is_empty() && legacy_clip != "auto"sv))
            return false;
    }
    return true;
}

static ErrorOr<String> archive_selection(DOM::Document& document, Vector<Gfx::DoubleRect> const& selection, Layout::BegunRead const& read, Function<Optional<Utf16String>(HTML::HTMLImageElement const&)> const& image_url)
{
    StringBuilder markup;
    markup.append("<main>"sv);
    auto contains = [&](Gfx::DoubleRect rect) {
        return !rect.is_empty() && any_of(selection, [&](auto bounds) { return bounds.contains(rect); });
    };

    Function<void(DOM::Node&)> append_node = [&](DOM::Node& node) {
        if (auto* text = as_if<DOM::Text>(node)) {
            auto element = text->parent_element();
            if (!element || DOM::data_of(*text).is_empty())
                return;
            auto const* layout = element->layout_node(read);
            if (!layout || layout->color().alpha() == 0)
                return;
            auto range = DOM::Range::create(*text, 0, *text, text->length());
            Vector<Gfx::DoubleRect> rects;
            DOM::RustFFI::rust_dom_range_client_rects(range.ptr(), &rects, [](void* context, DOM::RustFFI::ClientRect rect) {
                static_cast<Vector<Gfx::DoubleRect>*>(context)->append({ rect.x, rect.y, rect.width, rect.height });
            });
            if (rects.is_empty())
                return;
            for (auto rect : rects) {
                if (!contains(rect) || !archive_range_is_visible(*element, rect, read))
                    return;
            }
            append_escaped_archive_text(markup, DOM::data_of(*text).to_utf8());
            return;
        }

        auto* element = as_if<HTML::HTMLElement>(node);
        if (!element)
            return;
        auto tag = element->local_name().to_utf16_string().to_utf8();
        if (tag.is_one_of("script"sv, "style"sv, "template"sv, "noscript"sv, "iframe"sv, "object"sv, "textarea"sv, "select"sv))
            return;
        if (auto const* image = as_if<HTML::HTMLImageElement>(*element)) {
            auto bounds = archive_rect(element_bounds(*image));
            if (!contains(bounds) || !archive_range_is_visible(*element, bounds, read))
                return;

            if (archive_property(*element, CSS::PropertyID::ObjectFit) != "fill"sv)
                return;
            if (auto url = image_url(*image); url.has_value())
                markup.appendff("<img src=\"{}\" width=\"{}\" height=\"{}\" alt=\"\">", url->to_utf8(), bounds.width(), bounds.height());
            return;
        }
        if (!tag.is_one_of("p"sv, "strong"sv, "em"sv, "span"sv, "b"sv, "i"sv, "u"sv, "h1"sv, "h2"sv, "h3"sv, "div"sv, "section"sv, "article"sv, "main"sv, "ul"sv, "ol"sv, "li"sv, "blockquote"sv, "pre"sv, "code"sv))
            tag = "div"_string;

        auto start = markup.length();
        markup.appendff("<{} style=\"", tag);

        for (auto property : { "color"sv, "background-color"sv, "font-size"sv, "font-weight"sv, "font-style"sv, "text-decoration-line"sv, "white-space-collapse"sv, "text-wrap-mode"sv }) {
            auto value = archive_property(*element, CSS::property_id_from_string(property).value());
            if (value.is_empty())
                continue;
            markup.appendff("{}:", property);
            append_escaped_archive_text(markup, value.bytes_as_string_view());
            markup.append(';');
        }
        markup.append("\">"sv);
        auto start_children = markup.length();
        element->for_each_child([&](auto& child) {
            append_node(child);
            return IterationDecision::Continue;
        });
        if (markup.length() == start_children)
            markup.trim(markup.length() - start);
        else
            markup.appendff("</{}>", tag);
    };

    if (auto body = document.body())
        append_node(*body);
    markup.append("</main>"sv);
    return markup.to_string();
}

static ErrorOr<Core::AnonymousBuffer> archive_document(DOM::Document& document, Vector<Gfx::DoubleRect> const& selection, Layout::BegunRead const& read)
{
    // Bound the renderer's snapshot and the buffer passed back to the UI.
    constexpr size_t max_archive_document_bytes = 64 * MiB;
    size_t embedded_bytes = 0;
    bool exceeded_limit = false;
    auto data_url = [&](StringView mime_type, ReadonlyBytes bytes) -> ErrorOr<Utf16String> {
        if (bytes.size() > (max_archive_document_bytes - embedded_bytes) / 2) {
            exceeded_limit = true;
            return Error::from_string_literal("Archive document assets exceed the capture limit");
        }
        auto base64 = TRY(encode_base64(bytes));
        embedded_bytes += base64.bytes().size();
        auto url = TRY(String::formatted("data:{};base64,{}", mime_type, base64));
        return Utf16String::from_utf8(url);
    };
    Function<Optional<Utf16String>(HTML::HTMLImageElement const&)> image_url = [&](HTML::HTMLImageElement const& image) -> Optional<Utf16String> {
        auto decoded = HTML::shown_image_of(image);
        if (!decoded.has_value() || !decoded->data)
            return {};
        auto natural_size = decoded->data->natural_size();
        if (natural_size.width.value_or(0) > 4096 || natural_size.height.value_or(0) > 4096) {
            exceeded_limit = true;
            return {};
        }
        auto frame = decoded->current_frame(HTML::up_to_date_vector_image_color_scheme_of(image));
        if (!frame.has_value())
            return {};
        auto png = Gfx::PNGWriter::encode(*frame->bitmap_sharing_pixels());
        if (png.is_error())
            return {};
        auto url = data_url("image/png"sv, png.value().bytes());
        if (url.is_error())
            return {};
        return url.release_value();
    };
    auto const selection_marker = Utf16FlyString::from_utf8("data-gribble-box-selected"sv);
    HTML::HTMLParser::OverrideSerializedAttributes archive_attributes = [&](DOM::Element const& element) {
        HTML::HTMLParser::SerializedAttributeOverrides attributes;
        if (element.has_attribute(selection_marker))
            attributes.set(selection_marker, {});
        if (element.local_name() == HTML::TagNames::meta && element.has_attribute(HTML::AttributeNames::http_equiv))
            attributes.set(HTML::AttributeNames::http_equiv, {});
        if (auto const* image = as_if<HTML::HTMLImageElement>(element)) {
            if (auto url = image_url(*image); url.has_value()) {
                attributes.set(HTML::AttributeNames::src, url.release_value());
                attributes.set(HTML::AttributeNames::srcset, {});
                attributes.set(HTML::AttributeNames::loading, {});
            }
        } else if (element.local_name() == HTML::TagNames::source && element.parent() && is<HTML::HTMLElement>(*element.parent()) && as<HTML::HTMLElement>(*element.parent()).local_name() == HTML::TagNames::picture) {
            attributes.set(HTML::AttributeNames::srcset, {});
        } else if (auto const* link = as_if<HTML::HTMLLinkElement>(element)) {
            if (auto const* sheet = static_cast<CSS::StyleSheetState const*>(DOM::RustFFI::rust_link_associated_css_style_sheet(link)); sheet && !sheet->disabled()) {
                if (auto source = sheet->source_text(); source.has_value()) {
                    auto utf8 = source->to_utf8();
                    auto url = data_url("text/css;charset=utf-8"sv, utf8.bytes());
                    if (!url.is_error()) {
                        attributes.set(HTML::AttributeNames::href, url.release_value());
                        attributes.set(HTML::AttributeNames::integrity, {});
                        attributes.set(HTML::AttributeNames::crossorigin, {});
                    }
                }
            }
        }
        return attributes;
    };

    auto utf8 = TRY([&]() -> ErrorOr<String> {
        if (!selection.is_empty())
            return archive_selection(document, selection, read, image_url);
        auto html = HTML::HTMLParser::serialize_html_fragment(document, HTML::HTMLParser::SerializableShadowRoots::Yes, {}, DOM::FragmentSerializationMode::Inner, &archive_attributes);
        if (html.length_in_code_units() > max_archive_document_bytes)
            return Error::from_string_literal("Archive document exceeds the capture limit");
        return html.utf16_view().to_utf8();
    }());
    if (exceeded_limit)
        return Error::from_string_literal("Archive document exceeds the capture limit");
    if (utf8.is_empty() || utf8.bytes().size() > max_archive_document_bytes)
        return Error::from_string_literal("Archive document is empty or exceeds the capture limit");
    auto buffer = TRY(Core::AnonymousBuffer::create_with_size(utf8.bytes().size()));
    utf8.bytes().copy_to({ buffer.data<u8>(), utf8.bytes().size() });
    return buffer;
}

// NB: What is outside the viewport may have skipped its contents, which the screenshot shows.
static void update_layout_for_screenshot_beyond_viewport(DOM::Document& document)
{
    document.update_layout(DOM::UpdateLayoutReason::ProcessScreenshot);
    DOM::RustFFI::rust_dom_show_contents_of_auto_content_visibility(&document);
    document.update_layout(DOM::UpdateLayoutReason::ProcessScreenshot);
}

void Page::process_screenshot_requests()
{
    // Screenshots are of the tab as the view displays it.
    if (m_screenshot_tasks.is_empty())
        return;
    auto navigable = local_traversable();
    // The compositor measures a screenshot's origin from the viewport's corner, and these rects from the document's.
    auto screenshot_origin = [&](DevicePixelRect const& rect) {
        return (rect.location() - enclosing_device_rect(navigable->viewport_rect()).location()).to_type<int>();
    };
    // A screenshot larger than the compositor takes shows the part of the area at its top left.
    auto screenshot_size = [](DevicePixelRect const& rect) {
        auto size = rect.size().to_type<int>();
        return Gfx::IntSize { min(size.width(), Web::maximum_screenshot_dimension), min(size.height(), Web::maximum_screenshot_dimension) };
    };
    auto& client = this->client();
    while (!m_screenshot_tasks.is_empty()) {
        auto task = m_screenshot_tasks.dequeue();
        if (auto const* svg_task = task.get_pointer<SVGScreenshotTask>()) {
            if (!navigable->active_document()) {
                client.page_did_prepare_svg_screenshot(svg_task->request_id, {});
                continue;
            }
            Layout::ForcedReadScope read { *navigable->active_document() };
            navigable->active_document()->update_layout(DOM::UpdateLayoutReason::ProcessScreenshot);
            auto const* layout_node = navigable->active_document()->layout_node(read);
            if (!layout_node || !Painting::has_committed_box(*layout_node)) {
                client.page_did_prepare_svg_screenshot(svg_task->request_id, {});
                continue;
            }

            Gfx::IntRect capture_rect;
            HTML::PaintConfig paint_config { .paint_overlay = true };
            if (svg_task->full_page) {
                auto scrollable_overflow_rect = Painting::scrollable_overflow_rect(*layout_node);
                if (!scrollable_overflow_rect.has_value()) {
                    client.page_did_prepare_svg_screenshot(svg_task->request_id, {});
                    continue;
                }
                capture_rect = enclosing_device_rect(scrollable_overflow_rect.value()).to_type<int>();
                paint_config.records_whole_document = true;
                paint_config.canvas_fill_rect = capture_rect;
            } else {
                capture_rect = Gfx::IntRect { {}, navigable->viewport_size_in_device_pixels() };
                paint_config.canvas_fill_rect = capture_rect;
            }

            if (capture_rect.is_empty()) {
                client.page_did_prepare_svg_screenshot(svg_task->request_id, {});
                continue;
            }

            Optional<Core::AnonymousBuffer> document_html;
            if (svg_task->include_document) {
                Vector<Gfx::DoubleRect> selection;
                if (!svg_task->full_page) {
                    for (auto rect : svg_task->selection) {
                        rect.intersect(capture_rect);
                        if (!rect.is_empty())
                            selection.append(archive_rect(device_to_css_rect(rect.to_type<DevicePixels>())));
                    }
                    if (selection.is_empty()) {
                        client.page_did_prepare_svg_screenshot(svg_task->request_id, {});
                        continue;
                    }
                }
                auto snapshot = archive_document(*navigable->active_document(), selection, read);
                if (snapshot.is_error()) {
                    client.page_did_prepare_svg_screenshot(svg_task->request_id, {});
                    continue;
                }
                document_html = snapshot.release_value();
            }
            // Name the committed frame for the browser before handing over the SVG capture bounds.
            navigable->render_screenshot(svg_task->request_id, { 1, 1 }, paint_config, [weak_page = GC::Weak { *this }, request_id = svg_task->request_id, capture_rect, document_html = move(document_html)](Compositor::ScreenshotResult result) mutable {
                if (weak_page && result == Compositor::ScreenshotResult::FrameNamed)
                    weak_page->client().page_did_prepare_svg_screenshot(request_id, capture_rect, move(document_html));
            });
            continue;
        }
        auto const& raster_task = task.get<RasterScreenshotTask>();
        if (raster_task.node_id.has_value()) {
            auto const* layout_node = [&]() -> Layout::Node const* {
                auto* dom_node = DOM::Node::from_unique_id(*raster_task.node_id);
                if (!dom_node)
                    return nullptr;
                // The screenshot reads the node's box as the page's own read of its document's render state.
                Layout::ForcedReadScope read { dom_node->document() };
                update_layout_for_screenshot_beyond_viewport(dom_node->document());
                return dom_node->layout_node(read);
            }();
            if (!layout_node || !Painting::has_committed_box(*layout_node)) {
                cancel_screenshot(raster_task.request_id);
                continue;
            }
            CSSPixelRect border_box_rect_of_fragments;
            Layout::RustFFI::layout_script_paintable_border_box_rect_of_fragments(layout_node->document_host(), Layout::Node::slot_id(layout_node), &border_box_rect_of_fragments);
            if (!ScreenshotCaptureLimits::checked_capture_rect(border_box_rect_of_fragments, client.device_pixels_per_css_pixel()).has_value()) {
                cancel_screenshot(raster_task.request_id);
                continue;
            }
            auto rect = enclosing_device_rect(border_box_rect_of_fragments);
            // The box's client rect is where it shows in the viewport, past every scroll that moves it (or none, for a
            // fixed box).
            auto client_rect = Painting::bounding_client_rect(*layout_node, Painting::viewport_mapping(layout_node->document()));
            auto origin = enclosing_device_rect(client_rect).location().to_type<int>();
            HTML::PaintConfig paint_config { .canvas_fill_rect = rect.to_type<int>() };
            navigable->render_screenshot(raster_task.request_id, screenshot_size(rect), paint_config, ignore_screenshot_result, origin);
        } else {
            Layout::ForcedReadScope read { *navigable->active_document() };
            update_layout_for_screenshot_beyond_viewport(*navigable->active_document());
            auto const* layout_node = navigable->active_document()->layout_node(read);
            VERIFY(layout_node && Painting::has_committed_box(*layout_node));
            auto scrollable_overflow_rect = Painting::scrollable_overflow_rect(*layout_node);
            if (!ScreenshotCaptureLimits::checked_capture_rect(scrollable_overflow_rect.value(), client.device_pixels_per_css_pixel()).has_value()) {
                cancel_screenshot(raster_task.request_id);
                continue;
            }
            auto rect = enclosing_device_rect(scrollable_overflow_rect.value());
            auto origin = raster_task.origin == ScreenshotOrigin::Viewport ? Gfx::IntPoint {} : screenshot_origin(rect);
            HTML::PaintConfig paint_config { .paint_overlay = true, .canvas_fill_rect = rect.to_type<int>() };
            navigable->render_screenshot(raster_task.request_id, screenshot_size(rect), paint_config, ignore_screenshot_result, origin);
        }
    }
}

Gfx::Palette Page::palette() const
{
    return m_client->palette();
}

static CSSPixelRect device_pixel_rect_in_css_pixels_ignoring_zoom(PageClient const& client, DevicePixelRect device_pixel_rect)
{
    auto scale = client.device_pixel_ratio();
    return {
        device_pixel_rect.x().value() / scale,
        device_pixel_rect.y().value() / scale,
        device_pixel_rect.width().value() / scale,
        device_pixel_rect.height().value() / scale
    };
}

// https://drafts.csswg.org/cssom-view-1/#web-exposed-screen-area
CSSPixelRect Page::web_exposed_screen_area() const
{
    // FIXME: 1. Let target be this’s relevant global object’s browsing context.
    // FIXME: 2. Let emulated screen area be the WebDriver BiDi emulated total screen area of target.
    // FIXME: 3. If emulated screen area is not null, return emulated screen area.

    // 4. Otherwise, return one of the following:
    //    - The area of the output device, in CSS pixels.
    //    - The area of the viewport, in CSS pixels.
    // NB: This is the area of the output device in CSS pixels at a zoom level of 1. Like Chrome and Safari, we leave the
    //     page zoom out of it, so zooming in doesn't make sites switch to their tablet or phone layouts.
    //     See: https://github.com/LadybirdBrowser/ladybird/pull/4084
    return device_pixel_rect_in_css_pixels_ignoring_zoom(*m_client, m_client->screen_rect());
}

// https://drafts.csswg.org/cssom-view-1/#web-exposed-available-screen-area
CSSPixelRect Page::web_exposed_available_screen_area() const
{
    // FIXME: 1. Let target be this’s relevant global object’s browsing context.
    // FIXME: 2. Let emulated screen area be the WebDriver BiDi emulated total screen area of target.
    // FIXME: 3. If emulated screen area is not null, return emulated screen area.

    // 4. Otherwise, return one of the following:
    //    - The available area of the rendering surface of the output device, in CSS pixels.
    //    - The area of the output device, in CSS pixels.
    //    - The area of the viewport, in CSS pixels.
    // NB: This is the available area of the output device, at a zoom level of 1 like web_exposed_screen_area().
    return device_pixel_rect_in_css_pixels_ignoring_zoom(*m_client, m_client->available_screen_rect());
}

CSS::PreferredColorScheme Page::preferred_color_scheme() const
{
    if (m_preferred_color_scheme_override_for_testing.has_value())
        return *m_preferred_color_scheme_override_for_testing;

    if (m_native_appearance_policy_context.has_value()) {
        if (m_native_appearance_preferred_color_scheme.has_value())
            return *m_native_appearance_preferred_color_scheme;
    } else if (has_local_traversable() ? local_traversable()->force_dark_enabled() : m_force_dark_for_local_roots) {
        // Legacy force-dark presents a dark preference, the way Android WebView's force-dark does (Chrome itself leaves
        // the preference alone and darkens per element).
        return CSS::PreferredColorScheme::Dark;
    }

    auto preferred_color_scheme = m_client->preferred_color_scheme();

    if (preferred_color_scheme == CSS::PreferredColorScheme::Auto)
        preferred_color_scheme = palette().is_dark() ? CSS::PreferredColorScheme::Dark : CSS::PreferredColorScheme::Light;

    return preferred_color_scheme;
}

CSS::PreferredContrast Page::preferred_contrast() const
{
    return m_client->preferred_contrast();
}

CSS::PreferredMotion Page::preferred_motion() const
{
    return m_client->preferred_motion();
}

CSSPixelPoint Page::device_to_css_point(DevicePixelPoint point) const
{
    return {
        point.x().value() / client().device_pixels_per_css_pixel(),
        point.y().value() / client().device_pixels_per_css_pixel(),
    };
}

DevicePixelPoint Page::css_to_device_point(CSSPixelPoint point) const
{
    return {
        point.x() * client().device_pixels_per_css_pixel(),
        point.y() * client().device_pixels_per_css_pixel(),
    };
}

DevicePixelRect Page::css_to_device_rect(CSSPixelRect rect) const
{
    return {
        rect.location().to_type<double>() * client().device_pixels_per_css_pixel(),
        rect.size().to_type<double>() * client().device_pixels_per_css_pixel(),
    };
}

CSSPixelRect Page::device_to_css_rect(DevicePixelRect rect) const
{
    auto scale = client().device_pixels_per_css_pixel();
    return {
        CSSPixels::nearest_value_for(rect.x().value() / scale),
        CSSPixels::nearest_value_for(rect.y().value() / scale),
        CSSPixels::floored_value_for(rect.width().value() / scale),
        CSSPixels::floored_value_for(rect.height().value() / scale),
    };
}

CSSPixelSize Page::device_to_css_size(DevicePixelSize size) const
{
    auto scale = client().device_pixels_per_css_pixel();
    return {
        CSSPixels::floored_value_for(size.width().value() / scale),
        CSSPixels::floored_value_for(size.height().value() / scale),
    };
}

DevicePixelRect Page::enclosing_device_rect(CSSPixelRect rect) const
{
    auto scale = client().device_pixels_per_css_pixel();
    return DevicePixelRect(
        floor(rect.x().to_double() * scale),
        floor(rect.y().to_double() * scale),
        ceil(rect.width().to_double() * scale),
        ceil(rect.height().to_double() * scale));
}

ChromeMetrics Page::chrome_metrics() const
{
    return ChromeMetrics { m_client->zoom_level() };
}

// https://w3c.github.io/pointerlock/#dfn-pointer-lock-state
// NB: A locked pointer stays where it was locked, in the document of the pointer-lock target, whose event handler makes
//     that target the target of the pointer's events. So the events of a locked pointer take the path of any other.
Page::MousePointer Page::mouse_pointer(HTML::LocalNavigable& root, DevicePixelPoint position, DevicePixelPoint screen_position)
{
    if (auto locked_pointer = PointerLock::locked_pointer(*this); locked_pointer.has_value()) {
        if (auto navigable = locked_pointer->target->document().navigable())
            return { navigable->event_handler(), locked_pointer->visual_viewport_position, locked_pointer->screen_position };
    }
    return { root.event_handler(), device_to_css_point(position), device_to_css_point(screen_position) };
}

EventResult Page::handle_mouseup(HTML::LocalNavigable& root, DevicePixelPoint position, DevicePixelPoint screen_position, unsigned button, unsigned buttons, unsigned modifiers, Optional<RemoteInputEventTarget>* remote_target)
{
    // INTEROP: Releasing outside an iframe still ends selection and drag tracking in the child document where the
    //          interaction began, even when its mouseup went to another document.
    ScopeGuard reset_mouse_input_tracking = [&] {
        // NB: A release while another button stays pressed leaves the press going, whose last release ends it. A primary
        //     release still ends what only the primary button does, also where the mouseup could not reach.
        if (buttons != 0) {
            if (auto navigable = m_mouse_event_tracking_navigable; navigable && button == UIEvents::MouseButton::Primary)
                navigable->event_handler().end_primary_press({});
            return;
        }
        if (auto navigable = m_mouse_event_tracking_navigable) {
            m_mouse_event_tracking_navigable = nullptr;
            navigable->event_handler().reset_mouse_input_tracking({});
        }
    };
    GC::Ptr<HTML::LocalNavigable> middle_button_scrolling_navigable = m_middle_button_scrolling_navigable.ptr();
    auto pointer = mouse_pointer(root, position, screen_position);
    auto result = pointer.event_handler.handle_mouse_input({ .visual_viewport_position = pointer.position, .screen_position = pointer.screen_position, .button = button, .buttons = buttons, .modifiers = modifiers, .type = MouseInput::Type::Up }, remote_target);
    if (middle_button_scrolling_navigable && !middle_button_scrolling_navigable->has_been_destroyed())
        middle_button_scrolling_navigable->event_handler().end_middle_button_scroll_after_release_elsewhere({}, button);
    return result;
}

// NB: The input of these, which only tests send, goes to the top-level traversable. A page that hosts only frames of
//     another process has none, as its input comes through the UI process to one of its local roots, so it drops it.
EventResult Page::handle_mouseup(DevicePixelPoint position, DevicePixelPoint screen_position, unsigned button, unsigned buttons, unsigned modifiers)
{
    if (!has_local_traversable())
        return EventResult::Dropped;
    return handle_mouseup(local_traversable(), position, screen_position, button, buttons, modifiers, nullptr);
}

EventResult Page::handle_mousedown(HTML::LocalNavigable& root, DevicePixelPoint position, DevicePixelPoint screen_position, unsigned button, unsigned buttons, unsigned modifiers, int click_count, Optional<Web::ScrollbarDraggedByCompositor> const& scrollbar_dragged_by_compositor, Optional<RemoteInputEventTarget>* remote_target, bool ends_middle_button_scroll)
{
    // NB: A primary press while another button is held continues that press, which keeps its tracking.
    if (button == UIEvents::MouseButton::Primary && (buttons & ~button) == 0) {
        if (auto navigable = m_mouse_event_tracking_navigable)
            navigable->event_handler().reset_mouse_input_tracking({});
        m_mouse_event_tracking_navigable = nullptr;
    }

    if (auto scrolling = m_middle_button_scrolling_navigable; scrolling && !scrolling->has_been_destroyed()) {
        ends_middle_button_scroll = true;
        scrolling->event_handler().end_middle_button_scroll_for_press({});
    }
    auto pointer = mouse_pointer(root, position, screen_position);
    return pointer.event_handler.handle_mouse_input({ .visual_viewport_position = pointer.position, .screen_position = pointer.screen_position, .button = button, .buttons = buttons, .modifiers = modifiers, .click_count = click_count, .type = MouseInput::Type::Down, .ends_middle_button_scroll = ends_middle_button_scroll }, remote_target, scrollbar_dragged_by_compositor);
}

EventResult Page::handle_mousedown(DevicePixelPoint position, DevicePixelPoint screen_position, unsigned button, unsigned buttons, unsigned modifiers, int click_count)
{
    if (!has_local_traversable())
        return EventResult::Dropped;
    return handle_mousedown(local_traversable(), position, screen_position, button, buttons, modifiers, click_count, {}, nullptr);
}

void Page::set_mouse_event_tracking_navigable(HTML::LocalNavigable& navigable)
{
    m_mouse_event_tracking_navigable = navigable;
}

void Page::set_middle_button_scrolling_navigable(Badge<EventHandler>, GC::Ptr<HTML::LocalNavigable> navigable, u64 input_event_id)
{
    m_middle_button_scrolling_navigable = navigable;
    if (navigable)
        m_middle_button_scroll_input_event_id = input_event_id;
    else if (auto id = exchange(m_middle_button_scroll_input_event_id, 0))
        client().page_did_stop_middle_button_scroll(id);
}

void Page::end_middle_button_scroll_for_press(u64 input_event_id)
{
    if (input_event_id != m_middle_button_scroll_input_event_id)
        return;
    if (auto scrolling = m_middle_button_scrolling_navigable; scrolling && !scrolling->has_been_destroyed())
        scrolling->event_handler().end_middle_button_scroll_for_press({});
}

// NB: A pointer capture ends as the pointer is locked, as if the page released it.
void Page::did_lock_pointer(DOM::Document& document)
{
    if (auto navigable = document.navigable())
        navigable->event_handler().release_mouse(MouseRelease::PointerLock);
}

// NB: The hover catches up with where the pointer rests, which it did not follow while the pointer was locked.
void Page::did_unlock_pointer(DOM::Document& document)
{
    if (auto navigable = document.navigable())
        navigable->local_root()->event_handler().note_hover_may_be_stale_after_pointer_lock({});
}

EventResult Page::handle_mousemove(HTML::LocalNavigable& root, DevicePixelPoint position, DevicePixelPoint screen_position, unsigned buttons, unsigned modifiers, Optional<RemoteInputEventTarget>* remote_target)
{
    // A middle button scroll follows the pointer wherever it moves, whichever document the move goes to.
    if (auto navigable = m_middle_button_scrolling_navigable; navigable && !navigable->has_been_destroyed())
        navigable->event_handler().update_middle_button_scroll({}, device_to_css_point(screen_position));
    auto pointer = mouse_pointer(root, position, screen_position);
    return pointer.event_handler.handle_mouse_input({ .visual_viewport_position = pointer.position, .screen_position = pointer.screen_position, .buttons = buttons, .modifiers = modifiers, .type = MouseInput::Type::Move }, remote_target);
}

EventResult Page::handle_mousemove(DevicePixelPoint position, DevicePixelPoint screen_position, unsigned buttons, unsigned modifiers)
{
    if (!has_local_traversable())
        return EventResult::Dropped;
    return handle_mousemove(local_traversable(), position, screen_position, buttons, modifiers, nullptr);
}

EventResult Page::handle_mouseleave(HTML::LocalNavigable& root)
{
    return root.event_handler().handle_mouse_input({ .type = MouseInput::Type::Leave });
}

EventResult Page::handle_mouseleave()
{
    if (!has_local_traversable())
        return EventResult::Dropped;
    return handle_mouseleave(local_traversable());
}

EventResult Page::handle_mousecancel(HTML::LocalNavigable& root)
{
    // The press that is cancelled is tracked by the navigable it began in, which may be nested in the root.
    GC::Ptr<HTML::LocalNavigable> navigable = m_mouse_event_tracking_navigable.ptr();
    m_mouse_event_tracking_navigable = nullptr;
    if (!navigable)
        navigable = root;
    auto result = navigable->event_handler().handle_mouse_input({ .type = MouseInput::Type::Cancel });

    // The cancelled pointer has left the page, so no document in it hovers anything until the pointer moves again.
    (void)handle_mouseleave(root);
    return result;
}

EventResult Page::handle_mousecancel()
{
    if (!has_local_traversable())
        return EventResult::Dropped;
    return handle_mousecancel(local_traversable());
}

static WebView::DictionaryLookupTextStyle dictionary_lookup_text_style_from_layout_node(Layout::Node const& layout_node, double scale)
{
    auto const& font = layout_node.first_available_font();
    return {
        .font_family = MUST(font.family().view().to_utf8()),
        .ui_point_size = font.pixel_size() * static_cast<float>(scale),
        .optical_size = font.variation_settings().get(Gfx::FourCC("opsz")),
        .weight = font.weight(),
        .slope = font.slope(),
    };
}

static Layout::Node const* layout_node_for_dictionary_lookup(DOM::Node const& node)
{
    Layout::ForcedReadScope read { node.document() };
    for (auto const* current = &node; current; current = current->parent_or_shadow_host_node()) {
        auto const* layout_node = current->layout_node(read);
        if (layout_node && layout_node->has_style_or_parent_with_style())
            return layout_node;
    }

    return nullptr;
}

static Optional<Gfx::IntPoint> dictionary_lookup_baseline_origin(DOM::Range const& range, Gfx::DoubleRect const& rect, Page& page, Layout::Node const& layout_node)
{
    auto navigable = range.start_container()->document().navigable();
    if (!navigable || rect.width() <= 0 || rect.height() <= 0)
        return {};

    auto const& font = layout_node.first_available_font();
    CSSPixelPoint baseline_origin {
        CSSPixels::nearest_value_for(rect.x()),
        CSSPixels::nearest_value_for(rect.y() + font.pixel_metrics().ascent),
    };
    return page.css_to_device_point(navigable->to_page_position(baseline_origin)).to_type<int>();
}

Optional<WebView::DictionaryLookup> Page::dictionary_lookup(Optional<DevicePixelPoint> position)
{
    auto navigable = hosted_focused_navigable();
    if (!navigable)
        return {};

    GC::Ptr<DOM::Range> range;
    Utf16String text;
    if (position.has_value()) {
        range = navigable->local_root()->event_handler().dictionary_lookup_range_at(device_to_css_point(*position));
        if (!range)
            return {};
        text = Utf16String::adopt_raw(DOM::RustFFI::rust_editing_serialize_range_as_plain_text_for_clipboard(range.ptr()));
    } else {
        text = navigable->selected_text();
        if (auto document = navigable->active_document())
            range = document->get_selection()->range();
    }
    if (text.is_empty())
        return {};

    // Computing the range's rect can update layout, which can replace the layout node found below.
    Optional<Gfx::DoubleRect> range_rect;
    if (range)
        range_rect = range->bounding_client_rect();

    auto const* layout_node = range ? layout_node_for_dictionary_lookup(range->start_container()) : nullptr;
    if (!layout_node) {
        if (auto document = navigable->active_document(); document && document->active_element())
            layout_node = layout_node_for_dictionary_lookup(*document->active_element());
    }

    WebView::DictionaryLookup lookup;
    lookup.text = text.to_utf8();
    if (layout_node) {
        // The word is drawn over the page as the user sees it, which the local root's visual viewport may magnify.
        auto scale = client().zoom_level();
        if (auto local_root_document = navigable->local_root()->active_document())
            scale *= local_root_document->visual_viewport_scale();
        lookup.style = dictionary_lookup_text_style_from_layout_node(*layout_node, scale);
        if (range)
            lookup.baseline_origin = dictionary_lookup_baseline_origin(*range, *range_rect, *this, *layout_node);
    }
    return lookup;
}

extern "C" void web_html_window_scroll(DOM::EventTarget*, double x, double y, CSSPixelPoint const* relative_displacement, void* promise);

GC::Ptr<DOM::Element> Page::browser_ui_element_by_id(DOM::Document& document, Utf16String const& id)
{
    return as_if<DOM::Element>(const_cast<DOM::Node*>(DOM::RustFFI::rust_dom_get_element_by_id(&document, id.raw_identity())));
}

void Page::scroll_window_by(HTML::Window& window, double dx, double dy)
{
    CSSPixelPoint displacement { CSSPixels::nearest_value_for(dx), CSSPixels::nearest_value_for(dy) };
    if (auto navigable = window.navigable()) {
        auto offset = navigable->viewport_scroll_offset();
        web_html_window_scroll(&window, offset.x().to_double() + dx, offset.y().to_double() + dy, &displacement, nullptr);
    }
}

UniqueNodeID Page::node_id_at_position(DevicePixelPoint position, Optional<Gfx::IntRect>* bounds)
{
    if (!has_local_traversable())
        return 0;

    // DevTools selects only elements, and its DOM tree leaves out whitespace-only text, so a hit on text resolves to
    // the element around it here.
    GC::Ptr<DOM::Node> node = local_traversable()->event_handler().target_node_for_mouse_position(device_to_css_point(position));
    while (node && !is<DOM::Element>(*node))
        node = node->parent_or_shadow_host();
    if (!node)
        return 0;

    if (bounds) {
        // Each frame has its own viewport. Capture a nested frame as one visible element.
        auto element = GC::Ptr { &static_cast<DOM::Element&>(*node) };
        auto document = local_traversable()->active_document();
        while (element && &element->document() != document.ptr()) {
            auto navigable = element->document().navigable();
            element = navigable ? navigable->container() : nullptr;
        }
        if (element) {
            auto css_bounds = element_bounds(*element);
            if (!css_bounds.is_empty()) {
                DOM::RustFFI::rust_dom_map_rect_from_layout_viewport(document.ptr(), &css_bounds);
                *bounds = enclosing_device_rect(css_bounds).to_type<int>();
            }
        }
    }

    return node->unique_id();
}

EventResult Page::handle_mousewheel(HTML::LocalNavigable& root, Web::MouseEvent const& event, AsyncScrollOperation* async_scroll_operation, Optional<RemoteInputEventTarget>* remote_target)
{
    auto pointer = mouse_pointer(root, event.position, event.screen_position);
    WheelInput input {
        .visual_viewport_position = pointer.position,
        .screen_position = pointer.screen_position,
        .button = to_underlying(event.button),
        .buttons = to_underlying(event.buttons),
        .modifiers = static_cast<u32>(event.modifiers),
        .delta_x = event.wheel_delta_x,
        .delta_y = event.wheel_delta_y,
        .tick_120ths_x = event.wheel_tick_120ths_x,
        .tick_120ths_y = event.wheel_tick_120ths_y,
        .delta_precision = event.wheel_delta_precision,
        .scroll_gesture_phase = event.scroll_gesture_phase,
        .performed_default_action = event.async_scroll_performed_default_action,
        .has_gesture_mark = event.wheel_gesture_mark.has_value(),
        .gesture_mark = event.wheel_gesture_mark.value_or({}),
    };
    return pointer.event_handler.handle_mousewheel(input, async_scroll_operation, remote_target);
}

EventResult Page::handle_drag_and_drop_event(HTML::LocalNavigable& root, DragEvent::Type type, DevicePixelPoint position, DevicePixelPoint screen_position, unsigned button, unsigned buttons, unsigned modifiers, Vector<HTML::SelectedFile> files)
{
    return root.event_handler().handle_drag_and_drop_event(type, device_to_css_point(position), device_to_css_point(screen_position), button, buttons, modifiers, move(files));
}

EventResult Page::handle_drag_and_drop_event(DragEvent::Type type, DevicePixelPoint position, DevicePixelPoint screen_position, unsigned button, unsigned buttons, unsigned modifiers, Vector<HTML::SelectedFile> files)
{
    if (!has_local_traversable())
        return EventResult::Dropped;
    return handle_drag_and_drop_event(local_traversable(), type, position, screen_position, button, buttons, modifiers, move(files));
}

EventResult Page::handle_pinch_event(HTML::LocalNavigable& root, PinchEvent const& event, Optional<RemoteInputEventTarget>* remote_target)
{
    // The compositor forwards its scroll updates ahead of the event. Listeners must see the zoom already presented.
    if (root.is_top_level_traversable())
        root.adopt_pending_async_scroll_offsets(Compositing::AsyncScrollUpdateFreshness::Pushed);
    return root.event_handler().handle_pinch_event(device_to_css_point(event.position), event, remote_target);
}

EventResult Page::handle_pinch_event(DevicePixelPoint position, unsigned modifiers, double scale)
{
    PinchEvent event {
        .position = position,
        .modifiers = static_cast<UIEvents::KeyModifier>(modifiers),
        .scale_delta = scale,
    };
    if (!has_local_traversable())
        return EventResult::Dropped;
    auto result = handle_pinch_event(local_traversable(), event, nullptr);
    if (result != EventResult::Accepted)
        return result;

    // NB: No UI process is there to ask for the zoom of an event left uncanceled.
    event.wheel_event_was_dispatched = true;
    return handle_pinch_event(local_traversable(), event, nullptr);
}

EventResult Page::handle_keydown(Web::KeyEvent const& event)
{
    // The compositor forwards these updates ahead of keyboard events. Both DOM listeners and a main-thread
    // fallback default action must observe the offsets that have already been presented.
    auto navigable = hosted_focused_navigable();
    if (!navigable)
        return EventResult::Dropped;
    navigable->local_root()->adopt_pending_async_scroll_offsets(Compositing::AsyncScrollUpdateFreshness::Pushed);
    // NB: The compositor found nothing to scroll for this key, and left it here for content the page may have added
    //     past the end of a scroll range it knew. This thread may hear of the key late. Once the compositor has
    //     scrolled for later input, the key has been left behind, and scrolling for it now would go against that input.
    auto scroll_count = event.user_input_scroll_count_with_nothing_to_scroll;
    auto was_left_behind = scroll_count.has_value() && navigable->local_root()->compositor_user_input_scroll_count() > *scroll_count;
    return navigable->event_handler().handle_keydown(event, was_left_behind);
}

EventResult Page::handle_keyup(Web::KeyEvent const& event)
{
    auto navigable = hosted_focused_navigable();
    if (!navigable)
        return EventResult::Dropped;
    navigable->local_root()->adopt_pending_async_scroll_offsets(Compositing::AsyncScrollUpdateFreshness::Pushed);
    return navigable->event_handler().handle_keyup(event);
}

void Page::handle_gamepad_connected(Gamepad::GamepadDescription const& description)
{
    for (auto const& root : local_roots())
        root->event_handler().handle_gamepad_connected(description);
}

void Page::handle_gamepad_updated(Gamepad::GamepadState const& state)
{
    for (auto const& root : local_roots())
        root->event_handler().handle_gamepad_updated(state);
}

void Page::handle_gamepad_disconnected(Gamepad::GamepadHandle handle)
{
    for (auto const& root : local_roots())
        root->event_handler().handle_gamepad_disconnected(handle);
}

void Page::invalidate_compositor_keyboard_scroll_state()
{
    if (!m_keyboard_scroll_state_is_current)
        return;
    m_keyboard_scroll_state_is_current = false;
    ++m_keyboard_scroll_state_generation;
    if (has_local_traversable() && local_traversable()->has_compositor_context()) {
        // No synchronous barrier is needed if the last publication already disabled keyboard scrolling.
        if (m_keyboard_scroll_state_is_scrollable)
            local_traversable()->compositor_context().invalidate_keyboard_scroll_state(m_keyboard_scroll_state_generation);
        local_traversable()->set_needs_repaint();
    }
}

void Page::invalidate_compositor_keyboard_scroll_state_for_document(DOM::Document const& document)
{
    if (has_local_traversable() && local_traversable()->active_document().ptr() == &document)
        invalidate_compositor_keyboard_scroll_state();
}

void Page::keyboard_scroll_event_path_changed(DOM::EventTarget const& target)
{
    if (m_keyboard_scroll_state_is_current && m_keyboard_scroll_event_path.contains([&](auto const& dependency) { return dependency.ptr().ptr() == &target; }))
        invalidate_compositor_keyboard_scroll_state();
}

void Page::keyboard_scroll_dom_tree_changed(DOM::Node const& subtree)
{
    if (!m_keyboard_scroll_state_is_current || !has_local_traversable())
        return;
    auto document = local_traversable()->active_document();
    if (!document || &subtree.document() != document.ptr())
        return;

    keyboard_scroll_event_path_changed(subtree);
    if (auto target = m_keyboard_scroll_dom_target.ptr(); target && subtree.is_shadow_including_inclusive_ancestor_of(*target))
        invalidate_compositor_keyboard_scroll_state();

    // With no focused area, inserting/replacing the body can change the event target even though the new body
    // was not in the previous snapshot's path.
    if (!document->focused_area() && !m_keyboard_scroll_event_path.is_empty()) {
        DOM::Node const* event_target = document->body() ?: &document->root();
        if (m_keyboard_scroll_event_path.first().ptr().ptr() != event_target)
            invalidate_compositor_keyboard_scroll_state();
    }
}

void Page::keyboard_scroll_editability_changed(DOM::Document& document)
{
    if (m_keyboard_scroll_state_is_current && has_local_traversable()
        && local_traversable()->active_document().ptr() == &document
        && m_keyboard_scroll_focus_is_editable != (DOM::RustFFI::rust_html_active_input_events_target(&document, nullptr) != nullptr))
        invalidate_compositor_keyboard_scroll_state();
}

Compositing::KeyboardScrollState Page::take_keyboard_scroll_state_for_compositor()
{
    if (!has_local_traversable() || !local_traversable()->has_compositor_context())
        return {};
    auto snapshot = local_traversable()->event_handler().keyboard_scroll_snapshot();
    m_keyboard_scroll_event_path = move(snapshot.event_path);
    m_keyboard_scroll_dom_target = snapshot.scroll_target;
    auto document = local_traversable()->active_document();
    if (document)
        DOM::RustFFI::rust_html_note_keyboard_scroll_state_taken(document.ptr());
    m_keyboard_scroll_focus_is_editable = document && DOM::RustFFI::rust_html_active_input_events_target(document.ptr(), nullptr);
    auto state = snapshot.state;
    state.generation = m_keyboard_scroll_state_generation;
    m_keyboard_scroll_state_is_scrollable = state.target.has_value();
    m_keyboard_scroll_state_is_current = true;
    return state;
}

// A document's listeners only see the wheel events over that document, so they only hold back the wheel steps of its own
// navigable's context.
void Page::invalidate_compositor_wheel_event_listener_state(DOM::Document& document)
{
    ++m_wheel_event_listener_state_generation;
    document.set_wheel_event_listener_state_generation(m_wheel_event_listener_state_generation);

    if (auto navigable = document.navigable(); navigable && navigable->has_compositor_context())
        navigable->compositor_context().invalidate_wheel_event_listener_state(m_wheel_event_listener_state_generation);
}

void Page::update_needs_beforeunload_check()
{
    auto needs_beforeunload_check = [&] {
        if (!has_top_level_traversable())
            return true;

        // Each page reports the listeners of the documents it hosts.
        for (auto const& navigable : hosted_navigables()) {
            auto window = navigable->active_window();
            if (window && window->has_event_listener(HTML::EventNames::beforeunload))
                return true;
        }

        return false;
    }();

    if (m_needs_beforeunload_check == needs_beforeunload_check)
        return;

    m_needs_beforeunload_check = needs_beforeunload_check;
    client().page_did_change_needs_beforeunload_check(m_needs_beforeunload_check);
}

// Whether the user edited a document this page hosts, so that they would lose what they typed if the page went away.
void Page::update_had_user_edits()
{
    auto had_user_edits = false;
    for (auto const& navigable : hosted_navigables()) {
        // NB: A document that is leaving its navigable, such as that of a removed iframe, is still its active document.
        if (auto document = navigable->active_document(); document && document->navigable().ptr() == navigable.ptr() && document->had_user_edits()) {
            had_user_edits = true;
            break;
        }
    }

    if (m_had_user_edits == had_user_edits)
        return;

    m_had_user_edits = had_user_edits;
    client().page_did_change_had_user_edits(m_had_user_edits);
}

void Page::set_top_level_traversable(GC::Ref<HTML::Navigable> navigable)
{
    VERIFY(!m_top_level_traversable); // Replacement is not allowed!
    VERIFY(&navigable->page() == this);
    m_top_level_traversable = navigable;
    update_needs_beforeunload_check();
}

GC::Ref<HTML::Navigable> Page::top_level_traversable() const
{
    return *m_top_level_traversable;
}

bool Page::has_local_traversable() const
{
    return m_top_level_traversable && is<HTML::LocalNavigable>(*m_top_level_traversable);
}

GC::Ref<HTML::LocalNavigable> Page::local_traversable() const
{
    return as<HTML::LocalNavigable>(*m_top_level_traversable);
}

GC::Ptr<DOM::Document> Page::local_top_level_document() const
{
    if (!has_local_traversable())
        return nullptr;
    return local_traversable()->active_document();
}

void Page::set_force_dark_for_local_roots(bool enabled)
{
    if (m_force_dark_for_local_roots == enabled)
        return;
    m_force_dark_for_local_roots = enabled;
    // NB: A local root can still be a stand-in that its remote parent doesn't list as a child yet, which local_roots()
    //     wouldn't find, so this sets it on every local navigable of the page.
    GC::RootVector<GC::Ref<HTML::LocalNavigable>> navigables;
    for (auto& navigable : HTML::all_local_navigables()) {
        if (&navigable.page() == this && !navigable.has_been_destroyed())
            navigables.append(navigable);
    }
    for (auto const& navigable : navigables)
        navigable->set_force_dark_enabled(enabled);
}

GC::RootVector<GC::Ref<HTML::LocalNavigable>> Page::local_roots() const
{
    GC::RootVector<GC::Ref<HTML::LocalNavigable>> roots;
    if (!m_top_level_traversable)
        return roots;
    Function<void(HTML::Navigable&)> collect = [&](HTML::Navigable& navigable) {
        if (navigable.has_been_destroyed())
            return;
        if (auto* local_navigable = as_if<HTML::LocalNavigable>(navigable)) {
            roots.append(*local_navigable);
            return;
        }
        for (auto const& child : as<HTML::RemoteNavigable>(navigable).children())
            collect(*child);
    };
    collect(*m_top_level_traversable);
    return roots;
}

Vector<GC::Root<HTML::LocalNavigable>> Page::hosted_navigables() const
{
    Vector<GC::Root<HTML::LocalNavigable>> navigables;
    for (auto const& root : local_roots())
        navigables.extend(root->hosted_inclusive_descendant_navigables());
    return navigables;
}

void Page::set_native_appearance_policy(JsonObject context, String data_id)
{
    bool detector_inputs_changed = !m_native_appearance_policy_context.has_value() || m_native_appearance_data_id != data_id;
    if (m_native_appearance_policy_context.has_value()) {
        auto previous_system_dark = m_native_appearance_policy_context->get_bool("systemDark"sv);
        auto next_system_dark = context.get_bool("systemDark"sv);
        detector_inputs_changed |= previous_system_dark != next_system_dark;
        auto previous_options = m_native_appearance_policy_context->get_object("options"sv);
        auto next_options = context.get_object("options"sv);
        auto keeps_native_dark = [](Optional<JsonObject const&> const& options) {
            return options.has_value() && options->get_bool("detectDarkTheme"sv).value_or(false);
        };
        detector_inputs_changed |= keeps_native_dark(previous_options) != keeps_native_dark(next_options);
        auto serialized_local_fixes = [](Optional<JsonObject const&> const& options) {
            if (!options.has_value())
                return String {};
            auto local_fixes = options->get("localFixes"sv);
            return local_fixes.has_value() ? local_fixes->serialized() : String {};
        };
        detector_inputs_changed |= serialized_local_fixes(previous_options) != serialized_local_fixes(next_options);
    }
    m_native_appearance_policy_context = move(context);
    m_native_appearance_data_id = move(data_id);
    if (detector_inputs_changed) {
        for (auto const& navigable : hosted_navigables()) {
            if (auto document = navigable->active_document()) {
                document->set_native_appearance_detected_dark_theme({});
                document->set_native_appearance_detector_pending(false);
                document->set_native_appearance_detector_attempt_count(0);
            }
        }
    }
    for (auto const& navigable : hosted_navigables()) {
        // The new policy fully replaces the legacy automatic filter on this page. Dynamic mode installs its own theme;
        // stylesheet/filter engines must not inherit the legacy paint resolver.
        navigable->set_force_dark_enabled(false);
        update_native_appearance_for(*navigable);
    }
}

void Page::set_native_appearance_preferred_color_scheme(Optional<CSS::PreferredColorScheme> scheme)
{
    if (m_native_appearance_preferred_color_scheme == scheme)
        return;
    m_native_appearance_preferred_color_scheme = scheme;
    invalidate_style_for_preference_change();
}

void Page::clear_native_appearance_policy()
{
    m_native_appearance_policy_context = {};
    set_native_appearance_preferred_color_scheme({});
    m_native_appearance_data_id = {};
    for (auto const& navigable : hosted_navigables()) {
        if (auto document = navigable->active_document()) {
            document->set_native_appearance_detected_dark_theme({});
            document->set_native_appearance_detector_pending(false);
            document->set_native_appearance_detector_attempt_count(0);
        }
        update_native_appearance_for(*navigable);
    }
}

void Page::set_window_backdrop_supported(bool supported)
{
    if (m_window_backdrop_supported == supported)
        return;
    m_window_backdrop_supported = supported;
    if (m_native_appearance_policy_context.has_value() && has_local_traversable())
        update_native_appearance_for(*local_traversable());
}

bool Page::has_window_emoji_backdrop() const
{
    return m_window_backdrop_supported && m_website_background_preferences.has_value()
        && m_website_background_preferences->get_string("pattern"sv).value_or(String {}) == "clanker-emoji-drift"sv;
}

bool Page::document_uses_window_backdrop(DOM::Document const& document) const
{
    // Decoded SVG images paint in a private document without a cross-process navigation ID.
    return m_window_backdrop_document_id.has_value() && !document.is_decoded_svg() && *m_window_backdrop_document_id == document.id();
}

void Page::set_document_uses_window_backdrop(DOM::Document& document, bool enabled)
{
    auto navigable = document.navigable();
    if (!navigable || !navigable->is_top_level_traversable() || navigable->active_document().ptr() != &document)
        return;
    if (document_uses_window_backdrop(document) == enabled)
        return;
    m_window_backdrop_document_id = enabled ? Optional<HTML::CrossProcessId> { document.id() } : Optional<HTML::CrossProcessId> {};
    document.set_needs_to_record_display_list_keeping_hit_test_items_on_screen();
    navigable->set_needs_repaint();
    navigable->report_hosted_state();
}

void Page::set_open_clank_selection(bool enabled)
{
    if (exchange(m_clank_selection, enabled) == enabled)
        return;
    if (enabled && m_selection_extended) {
        m_selection_extended = false;
        selection_extent_changed(false);
    }
}

void Page::selection_extent_changed(bool collapsed)
{
    // Pick once as the selection opens, never on drag updates or repaints.
    if (exchange(m_selection_extended, !collapsed) || collapsed || !m_clank_selection)
        return;
    auto const& accents = Ladybird::open_clank_accents;
    auto index = get_random_uniform(accents.size());
    if (Color::from_bgrx(accents[index]) == m_selection_accent)
        index = (index + 1 + get_random_uniform(accents.size() - 1)) % accents.size();
    m_selection_accent = Color::from_bgrx(accents[index]);
}

void Page::set_website_background_preferences(Optional<String> configuration, bool low_motion)
{
    Optional<JsonObject> preferences;
    if (configuration.has_value() && configuration->bytes().size() <= 16 * KiB) {
        auto parsed = JsonValue::from_string(configuration->bytes_as_string_view());
        if (!parsed.is_error() && parsed.value().is_object()) {
            auto const& object = parsed.value().as_object();
            auto pattern = object.get_string("pattern"sv);
            if (object.get_bool("enabled"sv).value_or(false) && pattern.has_value() && *pattern != "none"sv)
                preferences = object;
        }
    }
    auto serialized = [](Optional<JsonObject> const& value) { return value.has_value() ? value->serialized() : String {}; };
    if (serialized(m_website_background_preferences) == serialized(preferences) && m_website_background_low_motion == low_motion)
        return;
    m_website_background_preferences = move(preferences);
    m_website_background_low_motion = low_motion;
    if (m_native_appearance_policy_context.has_value() && has_local_traversable())
        update_native_appearance_for(*local_traversable());
}

void Page::set_system_visibility_state(HTML::VisibilityState visibility_state)
{
    if (m_system_visibility_state == visibility_state)
        return;
    m_system_visibility_state = visibility_state;
    update_website_background_activity();
}

void Page::update_website_background_activity()
{
    // Hidden tabs keep their appearance preferences, but don't hold effect canvases or decoded sprites.
    if (!m_website_background_preferences.has_value() || !m_native_appearance_policy_context.has_value()
        || !has_local_traversable())
        return;

    if (has_window_emoji_backdrop() || (m_system_visibility_state == HTML::VisibilityState::Hidden && !m_website_background))
        return;

    update_native_appearance_for(*local_traversable());
}

bool Page::update_website_background(DOM::Document& document, Gfx::Color fallback)
{
    if (!m_website_background_preferences.has_value() || m_system_visibility_state != HTML::VisibilityState::Visible
        || !document.is_fully_active() || !document.is_html_document()
        || !document.document_element() || document.readiness() != HTML::DocumentReadyState::Complete
        || document.is_pdf_viewer() || !document.url().scheme().is_one_of("http"sv, "https"sv)) {
        clear_website_background();
        return false;
    }

    if (!m_website_background) {
        auto background = WebsiteBackground::create(document);
        if (background.is_error()) {
            dbgln("Could not load website background: {}", background.error());
            return false;
        }
        m_website_background = background.release_value();
    }

    auto preferences = *m_website_background_preferences;
    if (preferences.get_string("baseColor"sv).value_or(String {}).is_empty())
        preferences.set("baseColor"sv, fallback.to_utf16_string_without_alpha().to_well_formed_utf8());
    if (m_website_background->configure(preferences.serialized(), m_website_background_low_motion))
        return true;
    clear_website_background();
    return false;
}

void Page::clear_website_background()
{
    if (m_website_background) {
        auto background = GC::make_root(*m_website_background);
        m_website_background = nullptr;
        background->detach();
    }
}

void Page::update_native_appearance_for(HTML::LocalNavigable& navigable)
{
    if (navigable.is_svg_page())
        return;
    auto document = navigable.active_document();
    bool is_top_level = navigable.is_top_level_traversable();
    if (is_top_level && m_website_background && &m_website_background->document() != document.ptr())
        clear_website_background();
    if (!document)
        return;

    // Activation already carries the hosted state. Also publish effective skin changes on a live
    // document after stylesheet installation, removal, or rollback has finished.
    auto previous_skin = document->applied_light_skin();
    ScopeGuard report_skin_change = [&] {
        if (is_top_level && navigable.active_document() == document && !document->native_appearance_detector_snapshot_in_progress() && previous_skin != document->applied_light_skin())
            navigable.report_hosted_state();
    };

    bool is_preferred_scheme_owner = is_top_level;
    if (!is_preferred_scheme_owner && !has_local_traversable()) {
        auto roots = local_roots();
        is_preferred_scheme_owner = !roots.is_empty() && roots[0].ptr() == &navigable;
    }
    auto clear_document_appearance = [&](bool keep_background = false) {
        document->set_applied_light_skin({});
        if (is_top_level && !keep_background) {
            clear_website_background();
            // The browser UI presenter owns trusted about: documents independently.
            if (document->url().scheme() != "about"sv)
                set_document_uses_window_backdrop(*document, false);
        }
        if (is_preferred_scheme_owner)
            set_native_appearance_preferred_color_scheme({});
        document->set_native_appearance_svg_filters({});
        if (!document->native_appearance_user_style_sheet_text().is_empty()) {
            auto result = document->style_scope().set_native_appearance_user_style_sheet(Utf16View {});
            if (result.is_error())
                dbgln("Failed to clear native appearance stylesheet: {}", result.error());
            document->set_native_appearance_user_style_sheet_text({});
            document->DOM::Node::set_needs_repaint();
        }
        navigable.set_native_appearance_theme({});
    };

    if (!m_native_appearance_policy_context.has_value()) {
        clear_document_appearance();
        // The wallpaper is not Force Dark. Still put the shared emoji scene under top-level sites
        // when the appearance setting is on, so regular websites match about: pages.
        if (is_top_level && has_window_emoji_backdrop() && document->is_html_document()
            && (document->is_pdf_viewer()
                || document->url().scheme().is_one_of("http"sv, "https"sv, "about"sv, "file"sv))) {
            set_document_uses_window_backdrop(*document, true);
            // PDF.js paints a solid chrome around the page; let the wallpaper show in that padding.
            Utf16String css = document->is_pdf_viewer()
                ? u"@media screen { html, body, #outerContainer, #viewerContainer, #viewer, .pdfViewer { background: transparent !important; } }\n"_utf16
                : u"@media screen { :root, :root > body { background: transparent !important; } }\n"_utf16;
            if (document->native_appearance_user_style_sheet_text() != css) {
                if (auto result = document->style_scope().set_native_appearance_user_style_sheet(css.utf16_view()); result.is_error())
                    dbgln("Failed to install wallpaper transparency stylesheet: {}", result.error());
                else
                    document->set_native_appearance_user_style_sheet_text(move(css));
            }
        }
        return;
    }

    JsonObject request = *m_native_appearance_policy_context;
    if (navigable.is_top_level_traversable())
        m_native_appearance_policy_context->set("topURL"sv, document->url().serialize());
    auto top_url_string = m_native_appearance_policy_context->get_string("topURL"sv).value_or(document->url().serialize());
    request.set("topURL"sv, top_url_string);
    Optional<URL::URL> top_url;
    if (navigable.is_top_level_traversable())
        top_url = document->url();
    else if (auto parsed_top_url = URL::create_with_url_or_path(top_url_string.to_byte_string()); parsed_top_url.has_value())
        top_url = move(*parsed_top_url);
    // A site can opt into the wallpaper without changing its own palette or color scheme.
    auto wallpaper_sites = request.get_object("backgroundOnlyPerHost"sv);
    if (top_url.has_value() && wallpaper_sites.has_value() && wallpaper_sites->get_bool(WebView::host_for_settings(*top_url)).value_or(false)) {
        bool eligible = is_top_level && document->is_html_document() && document->url().scheme().is_one_of("http"sv, "https"sv) && !document->is_pdf_viewer();
        clear_document_appearance(eligible);
        if (!eligible)
            return;
        bool shared = has_window_emoji_backdrop();
        set_document_uses_window_backdrop(*document, shared);
        if (shared)
            clear_website_background();
        else if (!update_website_background(*document, Gfx::Color { 34, 35, 40 }))
            return;
        // Match WebView's top-level app shells without touching cards or images.
        auto css = u"@media screen { :root, :root > body, :root > body > :is(#root, #app, #__next, #__nuxt, #react-root, #application, app-root, .app-shell, .app-root, [data-reactroot]):not([role]) { background-color: transparent !important; } }"_utf16;
        if (auto result = document->style_scope().set_native_appearance_user_style_sheet(css.utf16_view()); result.is_error())
            clear_document_appearance();
        else
            document->set_native_appearance_user_style_sheet_text(move(css));
        return;
    }
    request.remove("backgroundOnlyPerHost"sv);
    if (auto host_overrides = m_native_appearance_policy_context->get_object("hostOverrides"sv); host_overrides.has_value()) {
        JsonValue host_override;
        if (top_url.has_value()) {
            auto host = WebView::host_for_settings(*top_url);
            if (auto value = host_overrides->get_bool(host); value.has_value())
                host_override = *value;
        }
        request.set("hostOverride"sv, move(host_override));
    }
    request.set("operation"sv, "evaluate"sv);
    request.set("dataId"sv, m_native_appearance_data_id);
    request.set("url"sv, document->url().serialize());
    request.set("isTopFrame"sv, navigable.is_top_level_traversable());
    request.set("isPDF"sv, document->is_pdf_viewer());
    if (auto detected = document->native_appearance_detected_dark_theme(); detected.has_value())
        request.set("detectedDarkTheme"sv, *detected);
    JsonValue evaluation_request { move(request) };
    auto evaluation = Web::Appearance::process(evaluation_request);
    bool should_detect_dark_theme = !evaluation.is_error() && evaluation.value().is_object() && evaluation.value().as_object().get_bool("shouldDetectDarkTheme"sv).value_or(false);
    if (!should_detect_dark_theme)
        document->set_native_appearance_detector_pending(false);
    if (should_detect_dark_theme && document->readiness() == HTML::DocumentReadyState::Complete && !document->native_appearance_detected_dark_theme().has_value() && !document->native_appearance_detector_snapshot_in_progress() && document->native_appearance_detector_attempt_count() < 32) {
        auto const& initial_result = evaluation.value().as_object();
        if (initial_result.get_bool("ok"sv).value_or(false) && initial_result.get_bool("enabled"sv).value_or(false)) {
            auto saved_sheet = document->native_appearance_user_style_sheet_text();
            auto saved_preferred_scheme = m_native_appearance_preferred_color_scheme;
            document->set_native_appearance_detector_snapshot_in_progress(true);
            ScopeGuard finish_snapshot = [&] { document->set_native_appearance_detector_snapshot_in_progress(false); };
            document->set_native_appearance_detector_attempt_count(document->native_appearance_detector_attempt_count() + 1);
            ErrorOr<void> detached;
            if (!saved_sheet.is_empty())
                detached = document->style_scope().set_native_appearance_user_style_sheet(Utf16View {});
            if (detached.is_error()) {
                dbgln("Could not suspend native appearance stylesheet for dark-theme detection: {}", detached.error());
                document->set_native_appearance_detector_pending(false);
            } else {
                if (!saved_sheet.is_empty())
                    document->set_native_appearance_user_style_sheet_text({});
                if (is_preferred_scheme_owner)
                    set_native_appearance_preferred_color_scheme({});
                document->update_style();
                bool system_dark = m_native_appearance_policy_context->get_bool("systemDark"sv).value_or(false);
                bool is_dark = navigable.is_top_level_traversable();
                Optional<bool> detected;
                if (auto hints = initial_result.get_array("detectorHints"sv); hints.has_value())
                    detected = detect_native_dark_theme(*document, *hints, system_dark, is_dark);
                else
                    detected = detect_native_dark_theme(*document, JsonArray {}, system_dark, is_dark);
                if (is_preferred_scheme_owner)
                    set_native_appearance_preferred_color_scheme(saved_preferred_scheme);
                ErrorOr<void> restored;
                if (!saved_sheet.is_empty())
                    restored = document->style_scope().set_native_appearance_user_style_sheet(saved_sheet.utf16_view());
                if (restored.is_error()) {
                    dbgln("Could not restore native appearance stylesheet after dark-theme detection: {}", restored.error());
                    document->set_native_appearance_user_style_sheet_text({});
                } else if (!saved_sheet.is_empty()) {
                    document->set_native_appearance_user_style_sheet_text(saved_sheet);
                }
                document->update_style();
                if (detected.has_value()) {
                    document->set_native_appearance_detected_dark_theme(*detected);
                    document->set_native_appearance_detector_pending(false);
                    evaluation_request.as_object().set("detectedDarkTheme"sv, *detected);
                    evaluation = Web::Appearance::process(evaluation_request);
                } else {
                    document->set_native_appearance_detector_pending(document->native_appearance_detector_attempt_count() < 32);
                }
            }
        }
    }
    if (evaluation.is_error() || !evaluation.value().is_object()) {
        dbgln("Native appearance evaluation failed for a hosted document");
        clear_document_appearance();
        return;
    }

    auto const& result = evaluation.value().as_object();
    if (!result.get_bool("ok"sv).value_or(false) || !result.get_bool("enabled"sv).value_or(false)) {
        clear_document_appearance();
        return;
    }

    auto theme = result.get_object("theme"sv);
    auto engine = result.get_string("engine"sv).value_or(String {});
    if (!theme.has_value()) {
        clear_document_appearance();
        return;
    }

    Vector<DOM::Document::NativeAppearanceSvgFilter> native_svg_filters;
    auto valid_filter_id = [](String const& id) {
        auto view = id.bytes_as_string_view();
        constexpr StringView main_prefix = "gribble-appearance-main-"sv;
        constexpr StringView reverse_prefix = "gribble-appearance-reverse-"sv;
        StringView prefix;
        if (view.starts_with(main_prefix))
            prefix = main_prefix;
        else if (view.starts_with(reverse_prefix))
            prefix = reverse_prefix;
        else
            return false;
        if (!id.is_ascii() || view.length() > 96 || view.length() != prefix.length() + 16)
            return false;
        auto suffix = view.substring_view(prefix.length());
        for (auto character : suffix) {
            if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f')))
                return false;
        }
        return true;
    };
    if (engine == "svgFilter"sv) {
        if (auto svg_filters = result.get_array("svgFilters"sv); svg_filters.has_value()) {
            for (auto const& value : svg_filters->values()) {
                if (native_svg_filters.size() >= 2 || !value.is_object())
                    break;
                auto const& filter = value.as_object();
                auto id = filter.get_string("id"sv);
                auto matrix = filter.get_array("matrix"sv);
                if (!id.has_value() || !valid_filter_id(*id) || !matrix.has_value() || matrix->size() != 20) {
                    dbgln("Rejected malformed native SVG appearance filter record");
                    continue;
                }
                DOM::Document::NativeAppearanceSvgFilter native_filter;
                native_filter.id = Utf16String::from_utf8(id->bytes_as_string_view());
                bool valid_matrix = true;
                for (size_t index = 0; index < 20; ++index) {
                    auto coefficient = matrix->at(index).get_float_with_precision_loss();
                    if (!coefficient.has_value() || !__builtin_isfinite(*coefficient) || *coefficient < -32.0f || *coefficient > 32.0f) {
                        valid_matrix = false;
                        break;
                    }
                    native_filter.matrix[index] = *coefficient;
                }
                if (!valid_matrix) {
                    dbgln("Rejected out-of-range native SVG appearance matrix");
                    continue;
                }
                native_svg_filters.append(move(native_filter));
            }
        }
    }
    document->set_native_appearance_svg_filters(move(native_svg_filters));

    auto mode = theme->get_integer<u8>("mode"sv).value_or(1);
    if (is_preferred_scheme_owner) {
        if (theme->get_bool("styleSystemControls"sv).value_or(true))
            set_native_appearance_preferred_color_scheme(mode == 1 ? CSS::PreferredColorScheme::Dark : CSS::PreferredColorScheme::Light);
        else
            set_native_appearance_preferred_color_scheme({});
    }
    auto theme_color = [&](StringView key, Gfx::Color fallback) {
        auto value = theme->get_string(key);
        if (!value.has_value())
            return fallback;
        return Gfx::Color::from_string(value->bytes_as_string_view()).value_or(fallback);
    };

    auto dark_background = theme_color("darkSchemeBackgroundColor"sv, Gfx::Color { 25, 26, 30 });
    auto dark_text = theme_color("darkSchemeTextColor"sv, Gfx::Color { 255, 244, 214 });
    auto light_background = theme_color("lightSchemeBackgroundColor"sv, Gfx::Color { 243, 238, 219 });
    auto light_text = theme_color("lightSchemeTextColor"sv, Gfx::Color { 23, 32, 42 });
    auto dynamic_engine = engine == "dynamicTheme"sv;
    auto non_static_engine = engine == "cssFilter"sv || engine == "svgFilter"sv || dynamic_engine;

    auto background_variable = non_static_engine ? "#ffffff"_string : (mode == 1 ? dark_background.to_utf16_string_without_alpha().to_well_formed_utf8() : light_background.to_utf16_string_without_alpha().to_well_formed_utf8());
    auto text_variable = non_static_engine ? "#000000"_string : (mode == 1 ? dark_text.to_utf16_string_without_alpha().to_well_formed_utf8() : light_text.to_utf16_string_without_alpha().to_well_formed_utf8());
    auto border_variable = non_static_engine ? "#808080"_string : "#777777"_string;
    auto selection_background_variable = non_static_engine ? "#b3d7ff"_string : "#4a78b8"_string;

    // Dynamic paint skips pages declaring a dark color scheme. Compatibility
    // rules can still supply their surfaces (e.g. Google's --xhUGwc), so
    // neutral colors must be readable even without a second paint pass.
    auto neutral_background = dynamic_engine && mode == 1 ? dark_background.to_utf16_string_without_alpha().to_well_formed_utf8() : background_variable;
    auto neutral_text = dynamic_engine && mode == 1 ? dark_text.to_utf16_string_without_alpha().to_well_formed_utf8() : text_variable;
    StringBuilder stylesheet_builder;
    stylesheet_builder.append(":root {"sv);
    stylesheet_builder.appendff(
        " --gribble-appearance-background: {}; --gribble-appearance-text: {}; --gribble-appearance-border: {}; --gribble-appearance-foreground: {}; --gribble-appearance-neutral-background: {}; --gribble-appearance-neutral-text: {}; --gribble-appearance-selection-background: {}; --gribble-appearance-selection-text: {}; }}",
        background_variable, text_variable, border_variable, text_variable, neutral_background, neutral_text,
        selection_background_variable, text_variable);
    stylesheet_builder.append("\n"sv);
    if (auto compatibility_stylesheet = result.get_string("stylesheet"sv); compatibility_stylesheet.has_value())
        stylesheet_builder.append(compatibility_stylesheet->bytes_as_string_view());

    // PDF page canvases bypass the native dynamic color resolver. This marker is set only for
    // Ladybird's bundled PDF viewer, so ordinary website canvases are not filtered by this rule.
    // CSS/SVG filter engines already transform the viewer canvas with their document-wide filter.
    if (document->is_pdf_viewer() && mode == 1 && (dynamic_engine || engine == "staticTheme"sv))
        stylesheet_builder.append("canvas { filter: invert(100%) hue-rotate(180deg) contrast(90%) !important; }\n"sv);

    if (dynamic_engine) {
        Vector<String> invert_selectors;
        size_t selector_bytes = 0;
        size_t skipped_inversion_selectors = 0;
        auto invert_values = result.get_array("invert"sv);
        if (invert_values.has_value()) {
            for (auto const& value : invert_values->values()) {
                if (!value.is_string()) {
                    ++skipped_inversion_selectors;
                    continue;
                }
                auto const& selector = value.as_string();
                if (selector.is_empty() || selector.bytes().size() > 4096 || invert_selectors.size() >= 128 || selector_bytes + selector.bytes().size() > 16 * KiB) {
                    ++skipped_inversion_selectors;
                    continue;
                }
                auto utf16_selector = Utf16String::from_utf8(selector.bytes_as_string_view());
                if (!DOM::RustFFI::rust_dom_valid_style_selector(document.ptr(), utf16_selector.raw_identity())) {
                    ++skipped_inversion_selectors;
                    continue;
                }
                selector_bytes += selector.bytes().size();
                invert_selectors.append(selector);
            }
        }
        if (skipped_inversion_selectors > 0)
            dbgln("Ignored {} invalid or over-limit native inversion selectors", skipped_inversion_selectors);
        if (!invert_selectors.is_empty()) {
            StringBuilder filter;
            if (mode == 1)
                filter.append("invert(100%) hue-rotate(180deg)"sv);
            auto append_filter = [&](StringView name, float value, float default_value) {
                if (value == default_value)
                    return;
                if (!filter.is_empty())
                    filter.append(' ');
                filter.appendff("{}({}%)", name, value);
            };
            append_filter("brightness"sv, theme->get_float_with_precision_loss("brightness"sv).value_or(100.0f), 100.0f);
            auto contrast = theme->get_float_with_precision_loss("contrast"sv).value_or(100.0f);
            if (mode == 1)
                contrast = contrast > 10.0f ? contrast - 10.0f : 0.0f;
            append_filter("contrast"sv, contrast, 100.0f);
            append_filter("grayscale"sv, theme->get_float_with_precision_loss("grayscale"sv).value_or(0.0f), 0.0f);
            append_filter("sepia"sv, theme->get_float_with_precision_loss("sepia"sv).value_or(0.0f), 0.0f);
            if (!filter.is_empty()) {
                for (size_t index = 0; index < invert_selectors.size(); ++index) {
                    if (index)
                        stylesheet_builder.append(",\n"sv);
                    stylesheet_builder.append(invert_selectors[index].bytes_as_string_view());
                }
                stylesheet_builder.append(" { color-scheme: only light !important; filter: "sv);
                stylesheet_builder.append(filter.string_view());
                stylesheet_builder.append(" !important; }\n"sv);
            }
        }
    }

    if (dynamic_engine) {
        Vector<String> image_analysis_exceptions;
        size_t image_exception_bytes = 0;
        size_t skipped_image_exceptions = 0;
        if (auto selectors = result.get_array("ignoreImageAnalysis"sv); selectors.has_value()) {
            for (auto const& value : selectors->values()) {
                if (!value.is_string()) {
                    ++skipped_image_exceptions;
                    continue;
                }
                auto const& selector = value.as_string();
                if (selector.is_empty() || selector.bytes().size() > 4096 || image_analysis_exceptions.size() >= 128 || image_exception_bytes + selector.bytes().size() > 16 * KiB) {
                    ++skipped_image_exceptions;
                    continue;
                }
                auto utf16_selector = Utf16String::from_utf8(selector.bytes_as_string_view());
                if (!DOM::RustFFI::rust_dom_valid_style_selector(document.ptr(), utf16_selector.raw_identity())) {
                    ++skipped_image_exceptions;
                    continue;
                }
                image_exception_bytes += selector.bytes().size();
                image_analysis_exceptions.append(selector);
            }
        }
        if (skipped_image_exceptions > 0)
            dbgln("Ignored {} invalid or over-limit native image-analysis selectors", skipped_image_exceptions);
        if (!image_analysis_exceptions.is_empty()) {
            for (auto const& selector : image_analysis_exceptions) {
                stylesheet_builder.append(selector.bytes_as_string_view());
                stylesheet_builder.append(" { --gribble-internal-appearance-ignore-image-analysis: 1 !important; }\n"sv);
            }
        }
    }

    // A saved picker filter would invert the already transformed subtree,
    // including its text and any nested media compensation filters.
    if (dynamic_engine)
        stylesheet_builder.append("\n:root { --gribble-picker-filter: none !important; }\n"sv);

    bool use_window_backdrop = false;
    if (is_top_level) {
        // Wallpaper enabled in Appearance is enough; Force Dark's useBrowserBackground is optional.
        bool wants_background = theme->get_bool("useBrowserBackground"sv).value_or(false) || has_window_emoji_backdrop();
#if defined(AK_OS_ANDROID)
        // Android paints the shared wallpaper in WebsiteBackground instead of a Qt window.
        if (m_website_background_preferences.has_value() && m_website_background_preferences->get_string("pattern"sv).value_or(String {}) == "clanker-emoji-drift"sv)
            wants_background = true;
#endif
        use_window_backdrop = has_window_emoji_backdrop() && document->is_html_document()
            && (document->is_pdf_viewer()
                || document->url().scheme().is_one_of("http"sv, "https"sv, "about"sv, "file"sv));
        if (use_window_backdrop || !wants_background)
            clear_website_background();
        if (use_window_backdrop && document->is_pdf_viewer())
            stylesheet_builder.append("\n@media screen { html, body, #outerContainer, #viewerContainer, #viewer, .pdfViewer { background: transparent !important; } }\n"sv);
        else if (use_window_backdrop)
            stylesheet_builder.append("\n@media screen { :root, :root > body { background: transparent !important; } }\n"sv);
        else if (wants_background && update_website_background(*document, mode == 1 ? dark_background : light_background))
            stylesheet_builder.append("\n@media screen { :root, :root > body { background-color: transparent !important; } }\n"sv);
        else
            wants_background = false;

        if (wants_background && !document->is_pdf_viewer() && document->url().scheme().is_one_of("http"sv, "https"sv)) {
            if (auto panels = result.get_string("panelCSS"sv); panels.has_value()) {
                // Native dynamic paint may preserve an already dark site. Its reading
                // surfaces need the actual palette even when no recoloring takes place.
                if (dynamic_engine)
                    stylesheet_builder.appendff("\n:root {{ --gribble-panel-background: {}; }}\n", (mode == 1 ? dark_background : light_background).to_utf16_string_without_alpha().to_well_formed_utf8());
                stylesheet_builder.append(panels->bytes_as_string_view());
            }
        }
    }

    auto css = Utf16String::from_utf8(stylesheet_builder.string_view());
    if (document->native_appearance_user_style_sheet_text() != css) {
        auto stylesheet_result = document->style_scope().set_native_appearance_user_style_sheet(css.utf16_view());
        if (stylesheet_result.is_error()) {
            dbgln("Rejected native appearance stylesheet: {}", stylesheet_result.error());
            clear_document_appearance();
            return;
        }
        document->set_native_appearance_user_style_sheet_text(move(css));
        // A live site fix can change CSS while the paint theme stays identical.
        // An idle page needs a frame to apply the new rules before the next input.
        document->DOM::Node::set_needs_repaint();
    }

    document->set_applied_light_skin(mode == 0);
    if (is_top_level)
        set_document_uses_window_backdrop(*document, use_window_backdrop);

    if (!dynamic_engine) {
        navigable.set_native_appearance_theme({});
        return;
    }

    HTML::NativeAppearancePaintTheme paint_theme;
    paint_theme.mode = mode;
    paint_theme.brightness = theme->get_float_with_precision_loss("brightness"sv).value_or(100.0f);
    paint_theme.contrast = theme->get_float_with_precision_loss("contrast"sv).value_or(100.0f);
    paint_theme.grayscale = theme->get_float_with_precision_loss("grayscale"sv).value_or(0.0f);
    paint_theme.sepia = theme->get_float_with_precision_loss("sepia"sv).value_or(0.0f);
    paint_theme.style_system_controls = theme->get_bool("styleSystemControls"sv).value_or(true);
    paint_theme.dark_background = dark_background;
    paint_theme.dark_text = dark_text;
    paint_theme.light_background = light_background;
    paint_theme.light_text = light_text;
    navigable.set_native_appearance_theme(paint_theme);
}

GC::Ptr<HTML::Navigable> Page::navigable_with_id(HTML::CrossProcessId id) const
{
    for (auto& navigable : HTML::all_local_navigables()) {
        if (navigable.id() == id && &navigable.page() == this && !navigable.has_been_destroyed())
            return navigable;
    }
    if (auto navigable = HTML::remote_navigable_with_id(*this, id); navigable && !navigable->has_been_destroyed())
        return navigable;
    return nullptr;
}

void Page::create_remote_navigable_graph(Vector<HTML::RemoteNavigableDescriptor> descriptors)
{
    VERIFY(!m_top_level_traversable);
    ensure_compositor_host();

    // The graph is every navigable of the tab, parents before children and siblings in creation order, every one of
    // them hosted by another process until this page begins hosting one.
    for (auto& descriptor : descriptors) {
        GC::Ptr<HTML::Navigable> parent;
        if (descriptor.parent_id.has_value()) {
            parent = HTML::remote_navigable_with_id(*this, *descriptor.parent_id);
            VERIFY(parent);
        }
        auto navigable = HTML::RemoteNavigable::create(*this, descriptor.id, parent, move(descriptor.replicated_state));
        if (parent)
            as<HTML::RemoteNavigable>(*parent).append_child(navigable);
        else
            set_top_level_traversable(navigable);
    }
    VERIFY(m_top_level_traversable);
}

// The page destroys a child before the UI process hears of it, and messages about that child, or about its subtree,
// can still be on their way here: a navigable the page no longer holds is left alone.
void Page::insert_remote_navigable(HTML::RemoteNavigableDescriptor descriptor)
{
    VERIFY(descriptor.parent_id.has_value());
    auto parent = HTML::remote_navigable_with_id(*this, *descriptor.parent_id);
    if (!parent)
        return;
    parent->append_child(HTML::RemoteNavigable::create(*this, descriptor.id, parent, move(descriptor.replicated_state)));
}

void Page::remove_remote_navigable(HTML::CrossProcessId id)
{
    auto navigable = HTML::remote_navigable_with_id(*this, id);
    if (!navigable)
        return;
    as<HTML::RemoteNavigable>(*navigable->parent()).remove_child(*navigable);
    navigable->set_has_been_destroyed();
    navigable->remove_from_all_remote_navigables();
}

void Page::update_remote_navigable(HTML::CrossProcessId id, HTML::ReplicatedNavigableState state)
{
    auto navigable = HTML::remote_navigable_with_id(*this, id);
    if (!navigable)
        return;
    navigable->set_replicated_state(move(state));
}

// https://html.spec.whatwg.org/multipage/browsing-the-web.html#completely-finish-loading
void Page::content_navigable_completely_finished_loading(HTML::CrossProcessId id)
{
    // NB: The document completely finished loading in the process hosting it. Its container, whose document this page
    //     hosts, runs steps 4 and 5 here.
    auto navigable = HTML::remote_navigable_with_id(*this, id);
    if (!navigable)
        return;
    if (auto container = navigable->container())
        DOM::RustFFI::rust_html_navigable_container_content_navigable_completely_finished_loading(container.ptr());
}

void Page::discard_provisional_navigable_of(HTML::RemoteNavigable& remote_navigable)
{
    auto navigable = remote_navigable.provisional_navigable();
    if (!navigable)
        return;
    remote_navigable.set_provisional_navigable(nullptr);
    navigable->clear_provisional_for();
    if (navigable->is_delaying_load_events())
        navigable->set_delaying_load_events(false);
    navigable->set_container(nullptr);
    // The tab's stand-in gives the page's traversable back to the RemoteNavigable it stood in for.
    if (m_top_level_traversable.ptr() == navigable.ptr()) {
        clear_website_background();
        m_top_level_traversable = remote_navigable;
        cancel_queued_screenshots();
        update_needs_beforeunload_check();
        update_had_user_edits();
        retire_page_compositor_context(navigable->take_compositor_context());
    }
    navigable->set_has_been_destroyed();
    if (auto document = navigable->active_document())
        document->destroy_a_document_and_its_descendants();
    navigable->remove_from_all_local_navigables();
}

// A tab's traversable created before a view displayed it joins the group the UI process creates for the tab then.
void Page::set_browsing_context_group(u64 browsing_context_group_id)
{
    auto* traversable = as_if<HTML::LocalTraversableNavigable>(m_top_level_traversable.ptr());
    if (auto browsing_context = traversable ? traversable->active_browsing_context() : nullptr)
        browsing_context->set_browsing_context_group_id(browsing_context_group_id);
}

GC::Ref<HTML::LocalNavigable> Page::begin_hosting(HTML::CrossProcessId id, HTML::SessionHistoryEntryDescriptor const& current_history_entry)
{
    auto navigable = HTML::remote_navigable_with_id(*this, id);
    VERIFY(navigable && !navigable->has_been_destroyed());
    // A host chosen for the navigable's previous navigation, which never activated a document here.
    discard_provisional_navigable_of(*navigable);
    // The tab's document, or an isolated frame's. The tab's stand-in is the page's traversable from now on: the page
    // displays the tab through it until the document it populates activates, or the stand-in is discarded.
    if (!navigable->parent()) {
        auto stand_in = HTML::LocalTraversableNavigable::create_stand_in({}, *navigable, current_history_entry);
        auto const& replicated_state = navigable->replicated_state();
        auto& browsing_context = *stand_in->active_browsing_context();
        browsing_context.set_browsing_context_group_id(replicated_state.browsing_context_group_id);
        browsing_context.set_is_auxiliary(replicated_state.active_browsing_context_is_auxiliary);
        stand_in->set_is_created_by_web_content(replicated_state.top_level_is_created_by_web_content);
        stand_in->set_session_history_entry_count(replicated_state.top_level_session_history_entry_count);
        VERIFY(m_top_level_traversable.ptr() == navigable.ptr());
        m_top_level_traversable = stand_in;
        update_needs_beforeunload_check();
        update_had_user_edits();
        return stand_in;
    }
    return HTML::LocalNavigable::create_stand_in({}, *navigable, current_history_entry);
}

void Page::adopt_hosted(HTML::LocalNavigable& navigable)
{
    auto remote_navigable = navigable.provisional_for();
    VERIFY(remote_navigable && remote_navigable->provisional_navigable().ptr() == &navigable);

    if (auto container = remote_navigable->container()) {
        HTML::swap_content_navigable_to_local({}, *container, navigable);
    } else if (auto parent = remote_navigable->parent()) {
        as<HTML::RemoteNavigable>(*parent).replace_child(*remote_navigable, navigable);
    } else {
        // The tab's stand-in has been the page's traversable since it began hosting the tab.
        VERIFY(m_top_level_traversable.ptr() == &navigable);
    }

    navigable.clear_provisional_for();
    remote_navigable->set_provisional_navigable(nullptr);
    remote_navigable->set_has_been_destroyed();
    remote_navigable->remove_from_all_remote_navigables();
}

void Page::discard_provisional_navigable(HTML::CrossProcessId id)
{
    if (auto navigable = HTML::remote_navigable_with_id(*this, id))
        discard_provisional_navigable_of(*navigable);
}

void Page::stop_hosting(HTML::CrossProcessId id, HTML::ReplicatedNavigableState state)
{
    auto navigable = navigable_with_id(id);
    if (!navigable)
        return;
    // The page retired the navigable when its document was unloaded. This is the state its next document activated
    // with.
    if (auto* remote_navigable = as_if<HTML::RemoteNavigable>(*navigable)) {
        remote_navigable->set_replicated_state(move(state));
        return;
    }
    stop_hosting(as<HTML::LocalNavigable>(*navigable), move(state));
}

void Page::stop_hosting(HTML::LocalNavigable& local_navigable, HTML::ReplicatedNavigableState state)
{
    // A stand-in for a lost document never took the navigable's node over.
    if (auto remote_navigable = local_navigable.provisional_for()) {
        discard_provisional_navigable_of(*remote_navigable);
        remote_navigable->set_replicated_state(move(state));
        return;
    }

    if (auto container = local_navigable.container()) {
        HTML::swap_content_navigable_to_remote({}, *container, move(state));
        return;
    }

    // A local root: the RemoteNavigable takes its place among the children of its parent, whose document another
    // process hosts, or as the traversable of a page displaying the tab no longer.
    auto parent = local_navigable.parent();
    auto remote_navigable = HTML::RemoteNavigable::create(*this, local_navigable.id(), parent, move(state));
    if (!parent)
        clear_website_background();
    // The container's page can destroy the navigable while its document activates here, after the UI process's walk
    // unloaded the document it displayed before: the document is unloaded now, as that walk would have.
    if (auto document = local_navigable.active_document()) {
        local_navigable.inform_the_navigation_api_about_child_navigable_destruction();
        document->unload();
    }
    // The WindowProxy scripts hold stays theirs.
    if (auto window_proxy = local_navigable.window_proxy_after_unload()) {
        remote_navigable->set_window_proxy(*window_proxy);
        window_proxy->set_window(remote_navigable->active_window());
    }
    if (parent) {
        as<HTML::RemoteNavigable>(*parent).replace_child(local_navigable, remote_navigable);
    } else {
        VERIFY(m_top_level_traversable.ptr() == &local_navigable);
        m_top_level_traversable = remote_navigable;
        cancel_queued_screenshots();
        retire_page_compositor_context(local_navigable.take_compositor_context());
    }
    local_navigable.set_has_been_destroyed();
    local_navigable.remove_from_all_local_navigables();
}

// https://fullscreen.spec.whatwg.org/#exit-fullscreen
void Page::unfullscreen_descendant_documents(Vector<GC::Root<HTML::Navigable>> const& descendant_navigables)
{
    for (auto const& descendant : descendant_navigables) {
        if (auto* local_descendant = as_if<HTML::LocalNavigable>(*descendant)) {
            if (auto document = local_descendant->active_document())
                DOM::RustFFI::rust_dom_unfullscreen_a_descendant_document(document.ptr());
            continue;
        }
        // NB: The document of a descendant hosted by another process is there, with its own descendants. The UI process
        //     has that process run these steps for it.
        auto& remote_descendant = as<HTML::RemoteNavigable>(*descendant);
        if (remote_descendant.parent() && is<HTML::LocalNavigable>(*remote_descendant.parent()))
            m_client->page_did_request_remote_document_unfullscreen(remote_descendant.id());
    }
}

void Page::discard()
{
    if (m_has_been_discarded)
        return;
    m_has_been_discarded = true;

    // Nothing answers a dialog of a closed tab anymore, and the process's event loop stays paused while it is open.
    if (has_pending_dialog()) {
        m_dialog_of_another_process = {};
        own_dialog_closed();
    }
    clear_website_background();

    // A tab closed while this page still displayed a document of it: the document goes without the unload the UI
    // process runs otherwise, as the documents of a top-level traversable being destroyed do.
    auto navigables = local_roots();
    if (navigables.is_empty()) {
        finish_discarding();
        return;
    }

    m_local_roots_left_to_discard = navigables.size();
    for (auto const& navigable : navigables) {
        auto detach_navigable = GC::create_function(heap(), GC::captures(*this, navigable), [](Page& page, GC::Ref<HTML::LocalNavigable> navigable) {
            navigable->set_has_been_destroyed();
            navigable->remove_from_all_local_navigables();
            if (--page.m_local_roots_left_to_discard == 0)
                page.finish_discarding();
        });

        // NB: The task destroying a document only runs while the document is fully active, so its navigable can only
        //     be detached after that task.
        auto document = navigable->active_document();
        if (document && !document->has_been_destroyed() && document->is_fully_active()) {
            document->destroy_a_document_and_its_descendants(detach_navigable);
            continue;
        }
        if (document && !document->has_been_destroyed())
            document->destroy();
        detach_navigable->function()();
    }
}

void Page::finish_discarding()
{
    // The navigables of other processes this page held no longer stand for anything here, and a WindowProxy a script
    // of another page holds for one of them is closed.
    GC::RootVector<GC::Ref<HTML::RemoteNavigable>> remote_navigables;
    for (auto& remote_navigable : HTML::all_remote_navigables()) {
        if (&remote_navigable.page() == this)
            remote_navigables.append(remote_navigable);
    }
    for (auto& remote_navigable : remote_navigables) {
        remote_navigable->set_has_been_destroyed();
        remote_navigable->remove_from_all_remote_navigables();
    }
    client().page_did_close();
}

void Page::hold_navigable_being_destroyed(GC::Ref<HTML::Navigable> navigable)
{
    m_navigables_being_destroyed.append(navigable);
}

void Page::release_navigable_being_destroyed(HTML::Navigable& navigable)
{
    m_navigables_being_destroyed.remove_first_matching([&](auto const& held) { return held.ptr() == &navigable; });
}

HTML::HistoryExecutor& Page::history_executor()
{
    return *m_history_executor;
}

void Page::did_receive_network_activity(Fetch::Engine::Event::TransportActivity const& network_activity)
{
    auto request_id = network_activity.request_id.value();
    network_activity.activity.visit(
        [&](Fetch::Engine::Event::TransportActivity::RequestStarted const& started) {
            auto referrer_policy = MUST(String::from_utf8(ReferrerPolicy::to_string(started.referrer_policy)));
            client().page_did_start_network_request(request_id, started.url, started.method, started.headers, started.body.bytes(), started.initiator_type, referrer_policy, started.is_navigation_request, started.priority);
        },
        [&](Fetch::Engine::Event::TransportActivity::ResponseHeaders const& headers) {
            client().page_did_receive_network_response_headers(request_id, headers.status_code, headers.reason_phrase, headers.headers, headers.cache_state);
        },
        [&](Fetch::Engine::Event::TransportActivity::ResponseBodyBytes const& body_bytes) {
            client().page_did_receive_network_response_body(request_id, body_bytes.bytes.bytes());
        },
        [&](Fetch::Engine::Event::TransportActivity::RequestFinished const& finished) {
            client().page_did_finish_network_request(request_id, finished.total_size, finished.timing_info, finished.network_error);
        });
}

void Page::spin_event_loop_until_own_dialog_closed(HTML::EventLoop& event_loop)
{
    auto pause_handle = event_loop.pause();
    Web::Platform::EventLoopPlugin::the().spin_until(GC::create_function(heap(), GC::captures(*this), [](Page& page) {
        return page.m_own_dialog.kind == PendingDialog::None || page.has_been_discarded() || !page.client().is_connection_open();
    }));
}

void Page::own_dialog_closed()
{
    m_own_dialog = {};
    run_steps_after_dialog_closed();
}

void Page::did_request_alert(HTML::CrossProcessId document_id, Utf16String const& message)
{
    if (has_pending_dialog())
        return;
    m_own_dialog = { PendingDialog::Alert, message };
    m_client->page_did_request_alert(document_id, message, GC::create_function(heap(), GC::captures(*this), [](Page& page) {
        page.own_dialog_closed();
    }));
    spin_event_loop_until_own_dialog_closed(Web::HTML::current_settings_object().responsible_event_loop());
}

bool Page::did_request_before_unload(HTML::CrossProcessId check_id, String const& source, HTML::EventLoop& event_loop)
{
    // NB: The prompt takes the place of a dialog that another process of the tab shows, as the user is leaving.
    if (m_own_dialog.kind != PendingDialog::None)
        return true;
    m_own_dialog = { PendingDialog::BeforeUnload, {} };
    m_dialog_accepted = true;
    m_client->page_did_request_before_unload(check_id, source, GC::create_function(heap(), GC::captures(*this), [](Page& page, bool accepted) {
        page.m_dialog_accepted = accepted;
        page.own_dialog_closed();
    }));
    spin_event_loop_until_own_dialog_closed(event_loop);
    return m_dialog_accepted;
}

bool Page::did_request_confirm(HTML::CrossProcessId document_id, Utf16String const& message)
{
    if (has_pending_dialog())
        return false;
    m_own_dialog = { PendingDialog::Confirm, message };
    m_dialog_accepted = false;
    m_client->page_did_request_confirm(document_id, message, GC::create_function(heap(), GC::captures(*this), [](Page& page, bool accepted) {
        page.m_dialog_accepted = accepted;
        page.own_dialog_closed();
    }));
    spin_event_loop_until_own_dialog_closed(Web::HTML::current_settings_object().responsible_event_loop());
    return m_dialog_accepted;
}

Optional<Utf16String> Page::did_request_prompt(HTML::CrossProcessId document_id, Utf16String const& message, Utf16String const& default_)
{
    if (has_pending_dialog())
        return {};
    m_own_dialog = { PendingDialog::Prompt, message };
    m_prompt_response = {};
    m_client->page_did_request_prompt(document_id, message, default_, GC::create_function(heap(), GC::captures(*this), [](Page& page, Optional<Utf16String> response) {
        page.m_prompt_response = move(response);
        page.own_dialog_closed();
    }));
    spin_event_loop_until_own_dialog_closed(Web::HTML::current_settings_object().responsible_event_loop());
    return move(m_prompt_response);
}

// NB: A dialog blocks the whole tab, so every page of the tab holds the one a document of any of them opened.
void Page::did_open_dialog_in_another_process(PendingDialog dialog, Utf16String const& message)
{
    m_dialog_of_another_process = { dialog, message };
    if (!has_pending_dialog())
        run_steps_after_dialog_closed();
}

void Page::dismiss_dialog(GC::Ref<GC::Function<void()>> on_dialog_closed)
{
    m_on_pending_dialog_closed = on_dialog_closed;

    switch (pending_dialog()) {
    case PendingDialog::None:
        break;
    case PendingDialog::Alert:
        m_client->page_did_request_accept_dialog();
        break;
    case PendingDialog::BeforeUnload:
    case PendingDialog::Confirm:
    case PendingDialog::Prompt:
        m_client->page_did_request_dismiss_dialog();
        break;
    }
}

void Page::accept_dialog(GC::Ref<GC::Function<void()>> on_dialog_closed)
{
    m_on_pending_dialog_closed = on_dialog_closed;

    switch (pending_dialog()) {
    case PendingDialog::None:
        break;
    case PendingDialog::Alert:
    case PendingDialog::BeforeUnload:
    case PendingDialog::Confirm:
    case PendingDialog::Prompt:
        m_client->page_did_request_accept_dialog();
        break;
    }
}

void Page::run_steps_after_dialog_closed()
{
    if (auto on_closed = exchange(m_on_pending_dialog_closed, nullptr))
        on_closed->function()();
}

void Page::color_picker_update(u64 request_id, Optional<Color> picked_color, HTML::ColorPickerUpdateState state)
{
    auto color = picked_color.map([](auto const& color) { return color.to_utf16_string_without_alpha().into_raw(); });
    web_page_color_picker_update(m_state, request_id, color.has_value() ? &color.value() : nullptr, state == HTML::ColorPickerUpdateState::Closed);
}

CSSPixelRect Page::request_select_dropdown(HTML::HTMLElement& target, Vector<HTML::SelectItem> items, u64 request_id)
{
    auto navigable = target.document().navigable();
    CSSPixelRect rect;
    DOM::RustFFI::rust_dom_element_bounding_client_rect(&target, &rect);

    GC::Ptr<GC::Function<void(Optional<u32>)>> on_close;
    if (request_id) {
        on_close = GC::create_function(heap(), GC::captures(*this, request_id), [](Page& page, u64 id, Optional<u32> item) {
            web_page_select_dropdown_closed(page.m_state, id, item.has_value() ? &item.value() : nullptr);
        });
    }
    auto style = target.computed_style();
    auto item_font_size = style ? style->font_size() : CSS::InitialValues::font_size();
    auto select_rect = navigable->to_page_rect(rect);
    DevicePixelRect device_rect;
    if (is<HTML::HTMLInputElement>(target)) {
        device_rect = Gfx::enclosing_int_rect(select_rect.to_type<float>() * client().device_pixels_per_css_pixel()).to_type<DevicePixels>();
    } else {
        device_rect = css_to_device_rect(select_rect);
        device_rect.set_bottom(css_to_device_point(select_rect.bottom_left()).y());
    }
    m_client->page_did_request_select_dropdown(navigable->local_root()->id(), device_rect, item_font_size, move(items), on_close);
    return device_to_css_rect(device_rect);
}

void Page::replace_context_menu_misspelling(Utf16String const& replacement)
{
    web_page_replace_context_menu_misspelling(m_state, replacement.raw_identity());
}

void Page::accept_spelling_word(Utf16String const& word)
{
    web_page_accept_spelling_word(m_state, word.raw_identity());
}

void Page::forget_accepted_spelling_words()
{
    web_page_forget_accepted_spelling_words(m_state);
}

void Page::did_complete_spelling_menu_action_for_testing(String const& menu)
{
    web_page_did_complete_spelling_menu_action_for_testing(m_state, Utf16String::from_utf8(menu).raw_identity());
}

void Page::request_display_capture(HTML::CrossProcessId requesting_document_id, ScreenCapture::SelectionOptions options, bool show_cursor, DisplayCaptureCallback callback)
{
    VERIFY(options.offer_monitors || options.offer_windows);
    client().page_did_request_display_capture(requesting_document_id, options, show_cursor, callback);
}

void Page::add_unloading_canceled_check(Badge<HTML::CheckUnloadingCanceledState>, GC::Ref<HTML::CheckUnloadingCanceledState> check)
{
    m_unloading_canceled_checks.set(check);
}

void Page::remove_unloading_canceled_check(Badge<HTML::CheckUnloadingCanceledState>, GC::Ref<HTML::CheckUnloadingCanceledState> check)
{
    m_unloading_canceled_checks.remove(check);
}

void Page::receive_notification_report(u64 notification_id, NotificationReport report)
{
    web_page_receive_notification_report(m_state, notification_id, report);
}

void Page::receive_geolocation_position(u64 request_id, Geolocation::GeolocationPositionResult const& result)
{
    web_page_receive_geolocation_position(m_state, request_id, &result);
}

// https://w3c.github.io/geolocation/#dfn-emulated-position-data
void Page::set_emulated_position_data(Geolocation::GeolocationPositionResult const* data)
{
    web_page_set_emulated_position_data(m_state, data);
}

// https://w3c.github.io/mediasession/#handle-media-session-action
void Page::handle_media_session_action(Bindings::MediaSessionAction action, Optional<double> seek_offset, Optional<double> seek_time, Optional<bool> fast_seek)
{
    auto document = m_active_media_session_tracker->active_document();
    if (!document)
        return;
    HTML::queue_global_task(HTML::Task::Source::UserInteraction, HTML::relevant_settings_object(*document), GC::create_function(heap(), GC::captures(*this, action, seek_offset, seek_time, fast_seek), [](auto& page, auto action, auto seek_offset, auto seek_time, auto fast_seek) {
        page.active_media_session_tracker().handle_action(action, seek_offset, seek_time, fast_seek);
    }));
}

void Page::register_media_element(UniqueNodeID media_id)
{
    m_media_elements.append(media_id);
}

void Page::unregister_media_element(UniqueNodeID media_id)
{
    m_media_elements.remove_all_matching([&](auto candidate_id) {
        return candidate_id == media_id;
    });
    m_active_media_session_tracker->media_element_unregistered(media_id);
}

void Page::for_each_media_element(Function<void(HTML::HTMLMediaElement&)> const& callback)
{
    for (auto media_id : m_media_elements) {
        if (auto* node = DOM::Node::from_unique_id(media_id))
            callback(as<HTML::HTMLMediaElement>(*node));
    }
}

Vector<GC::Root<HTML::HTMLVideoElement>> Page::video_elements_of(DOM::Document const& document)
{
    Vector<GC::Root<HTML::HTMLVideoElement>> video_elements;
    for_each_media_element([&](auto& media_element) {
        if (auto* video_element = as_if<HTML::HTMLVideoElement>(media_element); video_element && &video_element->document() == &document)
            video_elements.append(*video_element);
    });
    return video_elements;
}

bool Page::has_media_element_playing_audio(DOM::Document const& document) const
{
    for (auto media_id : m_media_elements) {
        auto* node = DOM::Node::from_unique_id(media_id);
        if (node && &node->document() == &document && HTML::is_media_playing_audio(as<HTML::HTMLMediaElement>(*node)))
            return true;
    }
    return false;
}

void Page::sync_media_element_video_sink_ticking(ReadonlySpan<GC::Root<DOM::Document>> laid_out_documents)
{
    for_each_media_element([&](auto& media_element) {
        auto document_was_laid_out = any_of(laid_out_documents, [&](auto const& document) { return document.ptr() == &media_element.document(); });
        HTML::sync_video_sink_ticking(media_element, document_was_laid_out ? HTML::DocumentWasLaidOut::Yes : HTML::DocumentWasLaidOut::No);
    });
}

void Page::begin_screenshot(Compositing::ScreenshotRequestId request_id, Function<void(Compositor::ScreenshotResult)> on_frame)
{
    m_pending_screenshots.set(request_id, { move(on_frame), {} });
}

void Page::set_screenshot_retry(Compositing::ScreenshotRequestId request_id, Function<void(Page&)> retry)
{
    if (auto it = m_pending_screenshots.find(request_id); it != m_pending_screenshots.end())
        it->value.retry = move(retry);
}

void Page::did_name_screenshot_frame(Compositing::ScreenshotRequestId request_id)
{
    // A replacement compositor may need the frame again. Answer the caller only the first time.
    if (auto it = m_pending_screenshots.find(request_id); it != m_pending_screenshots.end()) {
        if (auto on_frame = move(it->value.on_frame))
            on_frame(Compositor::ScreenshotResult::FrameNamed);
    }
}

void Page::screenshot_finished(Compositing::ScreenshotRequestId request_id)
{
    // The Browser can cancel while remote descendants paint or we wait for a new compositor.
    if (auto pending = m_pending_screenshots.take(request_id); pending.has_value() && pending->on_frame)
        pending->on_frame(Compositor::ScreenshotResult::Failed);
}

void Page::cancel_screenshot(Compositing::ScreenshotRequestId request_id)
{
    client().page_did_cancel_screenshot(request_id);
    screenshot_finished(request_id);
}

void Page::cancel_queued_screenshots()
{
    while (!m_screenshot_tasks.is_empty())
        cancel_screenshot(m_screenshot_tasks.dequeue().visit([](auto const& task) { return task.request_id; }));
}

void Page::did_lose_compositor()
{
    m_compositor_lost = true;
}

void Page::did_reconnect_compositor()
{
    m_compositor_lost = false;
}

void Page::did_finish_reconnecting_compositor()
{
    // A retry can finish a request, install a fresh retry, or lose the replacement compositor.
    // Leave the other requests in the map so they can still be canceled in the meantime.
    for (auto request_id : m_pending_screenshots.keys()) {
        if (m_compositor_lost)
            break;
        auto it = m_pending_screenshots.find(request_id);
        if (it == m_pending_screenshots.end())
            continue;
        if (auto retry = move(it->value.retry))
            retry(*this);
    }
}

void Page::restore_all_media_element_video_sinks()
{
    for_each_media_element([&](auto& media_element) {
        HTML::add_current_video_sink(media_element);
    });
}

void Page::detach_all_media_element_video_sinks_after_compositor_lost()
{
    for_each_media_element([&](auto& media_element) {
        HTML::detach_video_sink_edge(media_element);
    });
}

void Page::register_canvas_element(UniqueNodeID canvas_id)
{
    m_canvas_elements.append(canvas_id);
}

void Page::unregister_canvas_element(UniqueNodeID canvas_id)
{
    m_canvas_elements.remove_all_matching([&](auto candidate_id) {
        return candidate_id == canvas_id;
    });
}

template<typename Callback>
void Page::for_each_canvas_element(Callback&& callback)
{
    for (auto canvas_id : m_canvas_elements) {
        if (auto* node = DOM::Node::from_unique_id(canvas_id))
            callback(as<HTML::HTMLCanvasElement>(*node));
    }
}

void Page::enqueue_offscreen_canvas_placeholder_commit(HTML::OffscreenCanvas& offscreen_canvas)
{
    m_offscreen_canvases_pending_placeholder_commit.append(offscreen_canvas);
}

void Page::prepare_canvas_contexts_for_compositing()
{
    for_each_canvas_element([](auto& canvas_element) {
        HTML::prepare_canvas_for_compositing(canvas_element);
    });

    // Preparing only records commands and present markers into the shared
    // canvas command stream; flush it here so canvases reach the Compositor
    // even when nothing else repaints this rendering update.
    if (has_compositor_host())
        compositor_host().flush_canvas_2d_stream();

    GC::RootVector<GC::Ref<HTML::OffscreenCanvas>> offscreen_canvases { m_offscreen_canvases_pending_placeholder_commit.span() };
    m_offscreen_canvases_pending_placeholder_commit.clear();
    for (auto& offscreen_canvas : offscreen_canvases)
        offscreen_canvas->commit_to_placeholder();
}

void Page::restore_lost_webgl_contexts()
{
    web_webgl_restore_contexts_of_this_thread();
}

void Page::notify_all_canvas_elements_of_lost_backing_storage()
{
    restore_lost_webgl_contexts();
    for_each_canvas_element([](auto& canvas_element) {
        HTML::notify_canvas_backing_storage_lost(canvas_element);
    });
}

void Page::notify_all_webgl_contexts_lost()
{
    web_webgl_lose_contexts_of_this_thread();
}

void Page::record_context_menu_request(Badge<EventHandler>, ContextMenuRequest request)
{
    m_context_menu_request = request;
}

Optional<Page::ContextMenuRequest> Page::take_context_menu_request()
{
    auto request = m_context_menu_request;
    m_context_menu_request.clear();
    return request;
}

Optional<ByteBuffer> Page::context_menu_image_png(URL::URL const& expected_url)
{
    if (!m_image_context_menu_element_id.has_value())
        return {};
    auto* image = as_if<HTML::HTMLImageElement>(DOM::Node::from_unique_id(*m_image_context_menu_element_id));
    if (!image || !image->is_connected() || !image->document().is_fully_active() || &image->document().page() != this)
        return {};
    auto url = image->document().encoding_parse_url(HTML::image_current_src(*image));
    if (!url.has_value() || *url != expected_url)
        return {};
    auto shown = HTML::shown_image_of(*image);
    if (!shown.has_value() || !shown->data)
        return {};
    constexpr size_t max_pixels = 2 * 1024 * 1024;
    auto fits = [](Gfx::IntSize dimensions) {
        return !dimensions.is_empty() && static_cast<size_t>(dimensions.width()) <= max_pixels / static_cast<size_t>(dimensions.height());
    };
    auto natural = shown->data->natural_size();
    if (natural.width.has_value() && natural.height.has_value() && !fits({ natural.width->to_int(), natural.height->to_int() }))
        return {};
    auto frame = shown->default_frame(HTML::up_to_date_vector_image_color_scheme_of(*image));
    if (!frame.has_value() || !fits(frame->size()))
        return {};
    auto encoded = Gfx::PNGWriter::encode(*frame->bitmap_sharing_pixels());
    if (encoded.is_error() || encoded.value().size() > 2 * MiB)
        return {};
    return encoded.release_value();
}

void Page::copy_context_menu_image()
{
    if (!m_image_context_menu_element_id.has_value())
        return;
    auto* image_element = as_if<HTML::HTMLImageElement>(DOM::Node::from_unique_id(*m_image_context_menu_element_id));
    if (!image_element)
        return;
    // NB: The copy holds the image's own pixels, which an image shown smaller than its natural size may only have once it
    //     is decoded at its full size, so that waits until the copy is asked for.
    auto frame = HTML::shown_image_of(*image_element)->default_frame(HTML::up_to_date_vector_image_color_scheme_of(*image_element));
    if (!frame.has_value())
        return;
    auto encoded = Gfx::PNGWriter::encode(*frame->bitmap_sharing_pixels());
    if (encoded.is_error())
        return;
    Vector<Clipboard::SystemClipboardRepresentation> representations;
    representations.empend("image/png"_string, ByteString { encoded.value().bytes() });
    // NB: The user copies the image, not the page, so the copy is not attributed to it.
    client().page_did_insert_clipboard_item({ move(representations) }, "unspecified"sv, {});
}

void Page::did_request_media_context_menu(UniqueNodeID media_id, HTML::CrossProcessId local_root_id, HTML::CrossProcessId navigable_id, CSSPixelPoint position, ByteString const& target, unsigned modifiers, MediaContextMenu const& menu, Optional<HTML::PreparedNavigationDescriptor> navigation, HTML::ResourceRequestSettings const& request_settings, String extension_options)
{
    m_media_context_menu_element_id = media_id;
    client().page_did_request_media_context_menu(local_root_id, navigable_id, position, target, modifiers, menu, move(navigation), request_settings, move(extension_options));
}

void Page::toggle_media_play_state()
{
    auto media_element = media_context_menu_element();
    if (!media_element)
        return;

    if (HTML::is_media_potentially_playing(*media_element))
        HTML::pause_media(*media_element);
    else
        HTML::play_media_from_user_interaction(*media_element);
}

void Page::toggle_media_mute_state()
{
    auto media_element = media_context_menu_element();
    if (!media_element)
        return;

    // AD-HOC: An execution context is required for Promise creation hooks.
    HTML::TemporaryExecutionContext execution_context { media_element->document().relevant_settings_object() };

    HTML::set_media_muted(*media_element, !HTML::is_media_muted(*media_element));
}

void Page::toggle_media_loop_state()
{
    auto media_element = media_context_menu_element();
    if (!media_element)
        return;

    // AD-HOC: An execution context is required for Promise creation hooks.
    HTML::TemporaryExecutionContext execution_context { media_element->document().relevant_settings_object() };

    if (media_element->has_attribute(HTML::AttributeNames::loop))
        media_element->remove_attribute(HTML::AttributeNames::loop);
    else
        media_element->set_attribute_value(HTML::AttributeNames::loop, Utf16String {});
}

void Page::toggle_media_statistics_state()
{
    auto media_element = media_context_menu_element();
    if (!media_element || !is<HTML::HTMLVideoElement>(*media_element))
        return;

    HTML::set_media_showing_statistics(*media_element, !HTML::is_media_showing_statistics(*media_element));
}

void Page::set_media_playback_rate(double playback_rate)
{
    auto media_element = media_context_menu_element();
    if (!media_element)
        return;

    HTML::set_media_playback_rate_from_user(*media_element, playback_rate);
}

void Page::toggle_media_fullscreen_state()
{
    auto media_element = media_context_menu_element();
    if (!media_element)
        return;

    HTML::TemporaryExecutionContext execution_context { media_element->document().relevant_settings_object() };
    HTML::toggle_media_fullscreen(*media_element);
}

void Page::toggle_media_picture_in_picture_state()
{
    auto* video_element = as_if<HTML::HTMLVideoElement>(media_context_menu_element().ptr());
    if (!video_element)
        return;

    auto& document = video_element->document();
    if (video_element->is_picture_in_picture_element()) {
        picture_in_picture_controller().enqueue_exit(document, nullptr);
        return;
    }

    // AD-HOC: An execution context is required for Promise creation hooks.
    HTML::TemporaryExecutionContext execution_context { document.relevant_settings_object() };

    // The request is the page's own, so a page that has changed since the menu opened can still reject it.
    auto promise = WebIDL::create_promise_for(document.relevant_settings_object());
    WebIDL::mark_promise_as_handled(promise);
    HTML::request_picture_in_picture(*video_element, promise);
}

void Page::toggle_media_controls_state()
{
    auto media_element = media_context_menu_element();
    if (!media_element)
        return;

    HTML::TemporaryExecutionContext execution_context { media_element->document().relevant_settings_object() };

    if (media_element->has_attribute(HTML::AttributeNames::controls))
        media_element->remove_attribute(HTML::AttributeNames::controls);
    else
        media_element->set_attribute_value(HTML::AttributeNames::controls, Utf16String {});
}

// The browser's controls over a Picture-in-Picture window keep the controls of the player that its page shows up while
// they are hovered or pressed, as the player's own controls do.
void Page::set_picture_in_picture_window_controls_in_use(bool in_use)
{
    if (!has_local_traversable())
        return;
    auto document = local_traversable()->active_document();
    if (!document)
        return;

    document->for_each_in_inclusive_subtree_of_type<HTML::HTMLMediaElement>([&](auto& media_element) {
        HTML::set_picture_in_picture_window_controls_in_use(media_element, in_use);
        return TraversalDecision::Continue;
    });
}

GC::Ptr<HTML::HTMLMediaElement> Page::media_context_menu_element()
{
    if (!m_media_context_menu_element_id.has_value())
        return nullptr;

    auto* dom_node = DOM::Node::from_unique_id(*m_media_context_menu_element_id);
    if (dom_node == nullptr)
        return nullptr;

    if (!is<HTML::HTMLMediaElement>(dom_node))
        return nullptr;

    return static_cast<HTML::HTMLMediaElement*>(dom_node);
}

void Page::set_user_style(Utf16String source)
{
    // An empty user style is indistinguishable from having none, and shadow scopes only share style
    // caches while no user style is present, so setting an empty source clears it outright. This
    // matters across tests too: page state outlives the documents a test runner loads into it.
    if (source.is_empty())
        m_user_style_sheet_source = {};
    else
        m_user_style_sheet_source = move(source);
    invalidate_user_style();
}

void Page::invalidate_user_style()
{
    if (!has_top_level_traversable())
        return;

    // NB: The new user sheet is attached in place of the old one, which restyles the elements the rules of either
    //     match. It is attached now, so a style read before the next style update sees it pending. Its rules
    //     match in shadow trees as in the document, and the animations naming its @keyframes, which the document's
    //     scope publishes, are planned again, so no element of a shadow tree restyles for it otherwise.
    auto invalidate_document = [](DOM::Document& document) {
        document.invalidate_content_blocker_style_sheet();
        document.style_scope().invalidate_user_style_sheet();
        if (document.style_computer_if_created())
            CSS::record_non_author_stylesheets(document);
    };

    // Each page invalidates the documents it hosts.
    for (auto const& navigable : hosted_navigables()) {
        if (auto document = navigable->active_document())
            invalidate_document(*document);
    }
}

void Page::invalidate_style_for_preference_change()
{
    if (!has_top_level_traversable())
        return;

    auto changes = DOM::StyleEnvironmentChange::ColorScheme | DOM::StyleEnvironmentChange::MediaFeatures;
    auto invalidate_document = [changes](DOM::Document& document) {
        document.record_style_environment_change(changes);
        document.update_favicon(HTML::FaviconChangeCause::MediaQuery);
    };

    // Each page invalidates the documents it hosts.
    for (auto const& navigable : hosted_navigables()) {
        auto document = navigable->active_document();
        if (!document)
            continue;
        invalidate_document(*document);
        // AD-HOC: A document of a page that is never rendered evaluates its media queries and reports their changes
        //         without a rendering opportunity, as it would get none.
        if (m_is_never_rendered) {
            HTML::queue_global_task(HTML::Task::Source::DOMManipulation, HTML::relevant_settings_object(*document), GC::create_function(heap(), GC::captures(*document), [](auto& document) {
                document.evaluate_media_queries_and_report_changes();
            }));
        }
    }
    SVG::redraw_svg_images_for_environment_change(*this, changes);
    m_client->request_frame();
}

bool Page::content_blocking_enabled_for_url(Optional<URL::URL> const& url) const
{
    if (!m_content_blocking_enabled)
        return false;
    if (!url.has_value())
        return true;

    auto host = content_blocking_site(*url);
    return !host.has_value() || !m_content_blocking_disabled_sites.contains(*host);
}

bool Page::content_blocking_protection_enabled(ContentBlocking::RequestProtection protection, Optional<URL::URL> const& site_url) const
{
    return (m_content_blocking_protections & to_underlying(protection)) != 0
        && site_url.has_value() && site_url->scheme().is_one_of("http"sv, "https"sv)
        && content_blocking_enabled_for_url(site_url);
}

void Page::set_content_blocking_policy(bool enabled, ReadonlySpan<String> disabled_sites, u8 protections)
{
    HashTable<String> sites;
    sites.ensure_capacity(disabled_sites.size());

    for (auto const& site : disabled_sites)
        sites.set(site);

    m_content_blocking_enabled = enabled;
    m_content_blocking_protections = protections;
    m_content_blocking_disabled_sites = move(sites);
    invalidate_user_style();

    // Stop active procedural work without disturbing the element picker or rerunning start-of-document
    // scriptlets. A reload restarts procedural filters and restores elements that filters removed.
    if (!(protections & to_underlying(ContentBlocking::RequestProtection::DisableCosmetics)))
        return;
    for (auto const& navigable : hosted_navigables()) {
        auto document = navigable->active_document();
        if (document && content_blocking_protection_enabled(ContentBlocking::RequestProtection::DisableCosmetics, document->relevant_settings_object().top_level_creation_url())) {
            if (auto runtime = document->content_blocker_runtime())
                runtime->stop_procedural_filters();
        }
    }
}

// Mirrors LentQuery in Bindings/Rust/src/page/find_in_page.rs.
struct FindInPageQueryABI {
    FlatPtr string;
    bool is_case_sensitive;
    bool highlights_all_matches;
    bool dims_page;
};

// Mirrors FullscreenClientRequest in Bindings/Rust/src/page/page_client.rs.
enum class FullscreenClientRequest : u8 {
    EnterWindow,
    ExitWindow,
    EnterContainer,
    ExitContainer,
    DidExitContainer,
};

// Mirrors GeolocationClientRequest in Bindings/Rust/src/page/page_client.rs.
enum class GeolocationClientRequest : u8 {
    Position,
    CancelPosition,
    StartWatch,
    StopWatch,
};

// Mirrors LentSuggestion in Bindings/Rust/src/page/text_services.rs.
struct SuggestionABI {
    u32 start;
    u32 length;
    FlatPtr text;
};

// Mirrors FindInPageResult in Bindings/Rust/src/page/find_in_page.rs.
struct FindInPageResultABI {
    size_t current_match_index;
    size_t total_match_count;
    bool has_total_match_count;
};

// Mirrors SearchedDocuments in Bindings/Rust/src/page/find_in_page.rs.
struct SearchedDocuments {
    GC::Ptr<DOM::Document> active_document;
    GC::Ptr<DOM::Document> focused_document;
};
static_assert(sizeof(SearchedDocuments) == 2 * sizeof(void*));

extern "C" {
// Defined in Bindings/Rust/src/page/find_in_page.rs.
GC::ForeignCell* web_page_find_in_page_create(Page*);
FindInPageResultABI web_page_find_in_page_find(GC::ForeignCell const*, FindInPageQueryABI const*);
FindInPageResultABI web_page_find_in_page_continue(GC::ForeignCell const*, Page::FindInPageStep);
void web_page_find_in_page_dim(GC::ForeignCell const*, DOM::Document const*, Page::FindInPageDim*);
void web_page_find_in_page_stop_dimming(GC::ForeignCell const*);

// Called by Bindings/Rust/src/page/find_in_page.rs.
void web_page_documents_to_search(Page&, SearchedDocuments*, void* context, void (*append)(void*, DOM::Document*));
bool web_page_animates_find_in_page_dim(Page&);
}

void web_page_documents_to_search(Page& page, SearchedDocuments* documents, void* context, void (*append)(void*, DOM::Document*))
{
    auto traversable = page.local_traversable();
    documents->active_document = traversable->active_document();
    if (auto focused_navigable = page.hosted_focused_navigable())
        documents->focused_document = focused_navigable->active_document();
    for (auto const& navigable : traversable->hosted_inclusive_descendant_navigables()) {
        if (auto document = navigable->active_document(); document && document->window())
            append(context, document.ptr());
    }
}

bool web_page_animates_find_in_page_dim(Page& page)
{
    return !HTML::Window::in_test_mode() && page.preferred_motion() != CSS::PreferredMotion::Reduce;
}

static Page::FindInPageResult from_abi(FindInPageResultABI const& result)
{
    return {
        .current_match_index = result.current_match_index,
        .total_match_count = result.has_total_match_count ? result.total_match_count : Optional<size_t> {},
    };
}

Page::FindInPageResult Page::find_in_page(FindInPageQuery const& query)
{
    if (!has_local_traversable())
        return {};
    if (!m_find_in_page_session)
        m_find_in_page_session = web_page_find_in_page_create(this);
    FindInPageQueryABI query_abi {
        .string = query.string.raw_identity(),
        .is_case_sensitive = query.case_sensitivity == CaseSensitivity::CaseSensitive,
        .highlights_all_matches = query.highlight_all_matches,
        .dims_page = query.dim_page,
    };
    return from_abi(web_page_find_in_page_find(m_find_in_page_session.ptr(), &query_abi));
}

Page::FindInPageResult Page::continue_find_in_page(FindInPageStep step)
{
    if (!m_find_in_page_session || (step != FindInPageStep::End && !has_local_traversable()))
        return {};
    return from_abi(web_page_find_in_page_continue(m_find_in_page_session.ptr(), step));
}

Page::FindInPageDim Page::find_in_page_dim(DOM::Document const& document) const
{
    FindInPageDim dim;
    if (m_find_in_page_session)
        web_page_find_in_page_dim(m_find_in_page_session.ptr(), &document, &dim);
    return dim;
}

void Page::stop_dimming_for_find_in_page()
{
    if (m_find_in_page_session)
        web_page_find_in_page_stop_dimming(m_find_in_page_session.ptr());
}

Optional<HTML::CrossProcessId> Page::fullscreen_container(HTML::NavigableContainer& container, Fullscreen::RequestType request_type)
{
    HTML::CrossProcessId hosted_root_id;
    if (!web_page_fullscreen_container(container, request_type, &hosted_root_id))
        return {};
    return hosted_root_id;
}

void Page::set_viewport_is_fullscreen(ViewportIsFullscreen is_fullscreen)
{
    web_page_set_viewport_is_fullscreen(m_state, is_fullscreen == ViewportIsFullscreen::Yes);
}

void Page::did_deny_fullscreen_window()
{
    web_page_did_deny_fullscreen_window(m_state);
}

void Page::container_fullscreen_complete(HTML::CrossProcessId hosted_root_id)
{
    web_page_container_fullscreen_complete(m_state, &hosted_root_id);
}

void Page::container_unfullscreen_complete(HTML::CrossProcessId hosted_root_id)
{
    web_page_container_unfullscreen_complete(m_state, &hosted_root_id);
}

Optional<MediaSession::MediaSessionState> PageClient::page_did_request_now_playing_state_for_testing()
{
    return {};
}

void PageClient::request_navigation_start(HTML::LocalNavigable&, URL::URL const&, Utf16String, Optional<HTML::NavigationStartRequest>)
{
    VERIFY_NOT_REACHED();
}

Audio::PlaybackGroupId PageClient::audio_context_playback_group()
{
    VERIFY_NOT_REACHED();
}

MediaClient::OwnedRemotePlaybackManager PageClient::create_media_playback_manager(MediaClient::PlaybackMode)
{
    VERIFY_NOT_REACHED();
}

void PageClient::rebind_media_playback_manager(MediaClient::RemotePlaybackManager const&)
{
    VERIFY_NOT_REACHED();
}

TranslationLanguageSample Page::translation_language_sample()
{
    auto sample = web_page_translation_language_sample(m_state);
    TranslationLanguageSample result;
    if (sample.text)
        result.text = Utf16String::adopt_raw(sample.text);
    if (sample.declared_language) {
        auto declared_language = Utf16String::adopt_raw(sample.declared_language);
        if (!declared_language.is_empty())
            result.declared_language = declared_language.to_utf8_but_should_be_ported_to_utf16();
    }
    return result;
}

void Page::start_translation(String const& source_language, String const& target_language)
{
    web_page_start_translation(m_state, source_language.bytes(), target_language.bytes());
}

void Page::stop_translation()
{
    web_page_stop_translation(m_state);
}

// Mirrors LentRun in Bindings/Rust/src/page/translation.rs.
struct TranslationRunABI {
    FlatPtr text;
    u32 token;
    bool keep_as_is;
};

extern "C" {

bool web_page_translation_viewport_rect(DOM::Node const* document, CSSPixelRect* rect);
// For the Rust bindings of Internals, see Bindings/Rust/src/internals/internals.rs.
size_t web_page_client_make_request_for_testing(HTML::Window& window, ReadonlyBytes action, ReadonlySpan<size_t> arguments);
void web_page_client_request_extension_change_for_testing(HTML::Window& window, size_t action, size_t argument, GC::Cell& cell, void (*on_answer)(GC::Cell*, size_t answer));

// Called by Bindings/Rust/src/page/page.rs.
PageClient* web_page_client(Page&);
bool web_page_pdf_viewer_supported(Page const&);
bool web_page_is_webdriver_active(Page const&);
void web_page_window_position(Page const&, Gfx::IntPoint&);
void web_page_window_size(Page const&, Gfx::IntSize&);
void web_page_prepare_canvas_contexts_for_compositing(Page&);
void web_page_hosted_navigables(Page const&, void* navigables, void (*on_navigable)(void*, HTML::Navigable*));

// Called by Bindings/Rust/src/page/page_client.rs.
u64 web_page_client_id(PageClient const&);
void web_page_client_allocate_cross_process_id(PageClient&, HTML::CrossProcessId&);
double web_page_client_device_pixels_per_css_pixel(PageClient const&);
double web_page_client_maximum_frames_per_second(PageClient const&);
bool web_page_client_wait_for_display_tick(PageClient&);
void web_page_client_page_did_report_worker_exception(PageClient&, FlatPtr message, FlatPtr filename, u32 lineno, u32 colno);
void web_page_client_page_did_close_shared_worker(PageClient&);
void web_page_client_page_did_consume_user_activation(PageClient&, HTML::UserActivationConsumption);
void web_page_client_page_did_notify_about_user_activation(PageClient&, DOM::Document const&);
void web_page_client_page_did_import_service_worker_script(PageClient&, URL::FFI::RustUrl const&, Fetch::Infrastructure::ResponseView const&, Core::ImmutableBytes const& body);
void web_page_client_page_did_use_service_worker_script(PageClient&, URL::FFI::RustUrl const&);
void web_page_client_page_did_fetch_imported_service_worker_script_from_network(PageClient&);
void web_page_client_set_virtual_gamepad_button(PageClient&, Gamepad::GamepadHandle, i32 button, bool down);
void web_page_client_set_virtual_gamepad_axis(PageClient&, Gamepad::GamepadHandle, i32 axis, i16 value);
void web_page_client_disconnect_virtual_gamepad(PageClient&, Gamepad::GamepadHandle);
void web_page_client_virtual_gamepad_received_rumble_effects(PageClient&, Gamepad::GamepadHandle, void* context, void (*receive)(void* context, ReadonlySpan<Gamepad::ReceivedDualRumbleEffect>, ReadonlySpan<Gamepad::ReceivedTriggerRumbleEffect>));
void web_page_client_received_message_from_web_ui(PageClient&, FlatPtr name, void* context, WebDriver::JSONCloneSteps);
void web_page_client_request_fullscreen(PageClient&, FullscreenClientRequest, HTML::CrossProcessId const*, Fullscreen::RequestType);
void web_page_client_request_geolocation(PageClient&, GeolocationClientRequest, u64 id, DOM::Document&);
void web_page_client_request_spell_check(PageClient&, FlatPtr text, GC::Cell& request, void (*on_answer)(GC::Cell*, ReadonlySpan<SpellingError>));
void web_page_client_request_writing_suggestion(PageClient&, FlatPtr text, u32 caret_offset, GC::Cell& request, void (*on_answer)(GC::Cell*, SuggestionABI const*));
void web_page_client_request_text_replacement(PageClient&, FlatPtr text, GC::Cell& request, void (*on_answer)(GC::Cell*, SuggestionABI const*));
void web_page_client_request_spelling_menu_action_for_testing(PageClient&, SpellingMenuActionForTesting, u32 guess_index);
void web_page_client_request_translation(PageClient&, ReadonlySpan<TranslationRunABI>, GC::Cell& unit, void (*on_answer)(GC::Cell*, ReadonlySpan<TranslationRunABI> const*));
void web_page_client_request_page_translation_for_testing(PageClient&, FlatPtr target_language);
void web_page_client_close_select_dropdown(DOM::Node&);
void web_page_client_withdraw_picker(DOM::Node&);
void web_page_client_request_color_picker(DOM::Node& input, u64 request_id, u32 color);
void web_page_client_request_date_picker(DOM::Node& input, FlatPtr input_type, FlatPtr value);

bool web_page_translation_viewport_rect(DOM::Node const* document, CSSPixelRect* rect)
{
    auto navigable = document->document().navigable();
    if (!navigable)
        return false;
    *rect = navigable->viewport_rect();
    return true;
}

// Has the page client of the window make the request of a test with the arguments, AK::Utf16Strings that the caller
// gives up, and gives up the answer, an AK::Utf16String.
size_t web_page_client_make_request_for_testing(HTML::Window& window, ReadonlyBytes action, ReadonlySpan<size_t> arguments)
{
    Vector<String> utf8_arguments;
    utf8_arguments.ensure_capacity(arguments.size());
    for (auto argument : arguments)
        utf8_arguments.unchecked_append(Utf16String::adopt_raw(argument).to_utf8());
    auto answer = window.page().client().page_did_make_request_for_testing(StringView { action }, utf8_arguments);
    return Utf16String::from_utf8_without_validation(answer.bytes_as_string_view()).into_raw();
}

// Has the page client of the window make the request of a test that the browser answers later, with the action and the
// argument, AK::Utf16Strings that the caller gives up. The answer, an AK::Utf16String that the callee gives up, calls
// back with the cell, which lives until then.
void web_page_client_request_extension_change_for_testing(HTML::Window& window, size_t action, size_t argument, GC::Cell& cell, void (*on_answer)(GC::Cell*, size_t answer))
{
    window.page().client().page_did_request_extension_change_for_testing(Utf16String::adopt_raw(action).to_utf8(), Utf16String::adopt_raw(argument).to_utf8(), GC::create_function(window.heap(), GC::captures(GC::Ref { cell }, on_answer), [](auto& cell, auto& on_answer, String answer) {
        on_answer(cell.ptr(), Utf16String::from_utf8(answer).into_raw());
    }));
}

// Called by Rust/src/html/hover_link.rs.
void DOM::RustFFI::web_page_client_did_enter_tooltip_area(void* page_client, size_t text)
{
    static_cast<PageClient*>(page_client)->page_did_enter_tooltip_area(Utf16String::from_raw(text).to_byte_string());
}

void DOM::RustFFI::web_page_client_did_leave_tooltip_area(void* page_client)
{
    static_cast<PageClient*>(page_client)->page_did_leave_tooltip_area();
}

PageClient* web_page_client(Page& page)
{
    return &page.client();
}

bool web_page_pdf_viewer_supported(Page const& page)
{
    return page.pdf_viewer_supported();
}

bool web_page_is_webdriver_active(Page const& page)
{
    return page.is_webdriver_active();
}

void web_page_window_position(Page const& page, Gfx::IntPoint& position)
{
    position = page.window_position().to_type<int>();
}

void web_page_window_size(Page const& page, Gfx::IntSize& size)
{
    size = page.window_size().to_type<int>();
}

void web_page_prepare_canvas_contexts_for_compositing(Page& page)
{
    page.prepare_canvas_contexts_for_compositing();
}

void web_page_hosted_navigables(Page const& page, void* navigables, void (*on_navigable)(void*, HTML::Navigable*))
{
    for (auto const& navigable : page.hosted_navigables())
        on_navigable(navigables, navigable.ptr());
}

u64 web_page_client_id(PageClient const& page_client)
{
    return page_client.id().value();
}

void web_page_client_allocate_cross_process_id(PageClient& page_client, HTML::CrossProcessId& id)
{
    id = page_client.allocate_cross_process_id();
}

double web_page_client_device_pixels_per_css_pixel(PageClient const& page_client)
{
    return page_client.device_pixels_per_css_pixel();
}

double web_page_client_maximum_frames_per_second(PageClient const& page_client)
{
    return page_client.maximum_frames_per_second();
}

bool web_page_client_wait_for_display_tick(PageClient& page_client)
{
    return page_client.wait_for_display_tick();
}

void web_page_client_page_did_report_worker_exception(PageClient& page_client, FlatPtr message, FlatPtr filename, u32 lineno, u32 colno)
{
    page_client.page_did_report_worker_exception(Utf16String::from_raw(message), Utf16String::from_raw(filename), lineno, colno);
}

void web_page_client_page_did_close_shared_worker(PageClient& page_client)
{
    page_client.page_did_close_shared_worker();
}

void web_page_client_page_did_consume_user_activation(PageClient& page_client, HTML::UserActivationConsumption consumption)
{
    page_client.page_did_consume_user_activation(consumption);
}

void web_page_client_page_did_notify_about_user_activation(PageClient& page_client, DOM::Document const& document)
{
    page_client.page_did_notify_about_user_activation(document.id());
}

void web_page_client_page_did_import_service_worker_script(PageClient& page_client, URL::FFI::RustUrl const& rust_url, Fetch::Infrastructure::ResponseView const& response, Core::ImmutableBytes const& body)
{
    URL::URL url;
    url.set_from_rust(rust_url);
    page_client.page_did_import_service_worker_script(ServiceWorker::script_resource_from_response(move(url), response, body.bytes()));
}

void web_page_client_page_did_use_service_worker_script(PageClient& page_client, URL::FFI::RustUrl const& rust_url)
{
    URL::URL url;
    url.set_from_rust(rust_url);
    page_client.page_did_use_service_worker_script(url);
}

void web_page_client_page_did_fetch_imported_service_worker_script_from_network(PageClient& page_client)
{
    page_client.page_did_fetch_imported_service_worker_script_from_network();
}

void web_page_client_set_virtual_gamepad_button(PageClient& page_client, Gamepad::GamepadHandle handle, i32 button, bool down)
{
    page_client.set_virtual_gamepad_button(handle, button, down);
}

void web_page_client_set_virtual_gamepad_axis(PageClient& page_client, Gamepad::GamepadHandle handle, i32 axis, i16 value)
{
    page_client.set_virtual_gamepad_axis(handle, axis, value);
}

void web_page_client_disconnect_virtual_gamepad(PageClient& page_client, Gamepad::GamepadHandle handle)
{
    page_client.disconnect_virtual_gamepad(handle);
}

void web_page_client_virtual_gamepad_received_rumble_effects(PageClient& page_client, Gamepad::GamepadHandle handle, void* context, void (*receive)(void* context, ReadonlySpan<Gamepad::ReceivedDualRumbleEffect>, ReadonlySpan<Gamepad::ReceivedTriggerRumbleEffect>))
{
    auto effects = page_client.virtual_gamepad_received_rumble_effects(handle);
    receive(context, effects.dual_rumble_effects, effects.trigger_rumble_effects);
}

void web_page_client_received_message_from_web_ui(PageClient& page_client, FlatPtr name, void* context, WebDriver::JSONCloneSteps steps)
{
    auto data = WebDriver::json_clone(context, steps);
    if (data.is_error()) {
        warnln("Unable to deserialize JS data from WebUI: {}", data.error());
        return;
    }

    page_client.received_message_from_web_ui(Utf16String::from_raw(name), data.release_value());
}

void web_page_client_request_fullscreen(PageClient& page_client, FullscreenClientRequest request, HTML::CrossProcessId const* navigable_id, Fullscreen::RequestType request_type)
{
    switch (request) {
    case FullscreenClientRequest::EnterWindow:
        return page_client.page_did_request_fullscreen_window();
    case FullscreenClientRequest::ExitWindow:
        return page_client.page_did_request_exit_fullscreen();
    case FullscreenClientRequest::EnterContainer:
        return page_client.page_did_request_container_fullscreen(*navigable_id, *navigable_id, request_type);
    case FullscreenClientRequest::ExitContainer:
        return page_client.page_did_request_container_unfullscreen(*navigable_id);
    case FullscreenClientRequest::DidExitContainer:
        return page_client.page_did_complete_container_unfullscreen(*navigable_id);
    }
    VERIFY_NOT_REACHED();
}

void web_page_client_request_geolocation(PageClient& page_client, GeolocationClientRequest request, u64 id, DOM::Document& document)
{
    switch (request) {
    case GeolocationClientRequest::Position:
        return page_client.page_did_request_geolocation_position(id, document.id());
    case GeolocationClientRequest::CancelPosition:
        return page_client.page_did_cancel_geolocation_position_request();
    case GeolocationClientRequest::StartWatch:
        return page_client.page_did_start_geolocation_position_watch(id, document.id());
    case GeolocationClientRequest::StopWatch:
        return page_client.page_did_stop_geolocation_position_watch(id);
    }
    VERIFY_NOT_REACHED();
}

void web_page_client_request_spell_check(PageClient& page_client, FlatPtr text, GC::Cell& request, void (*on_answer)(GC::Cell*, ReadonlySpan<SpellingError>))
{
    page_client.page_did_request_spell_check(Utf16String::from_raw(text), GC::create_function(page_client.heap(), GC::captures(GC::Ref { request }, on_answer), [](auto& request, auto& on_answer, Vector<SpellingError> errors) {
        on_answer(request.ptr(), errors.span());
    }));
}

void web_page_client_request_writing_suggestion(PageClient& page_client, FlatPtr text, u32 caret_offset, GC::Cell& request, void (*on_answer)(GC::Cell*, SuggestionABI const*))
{
    page_client.page_did_request_writing_suggestion(Utf16String::from_raw(text), caret_offset, GC::create_function(page_client.heap(), GC::captures(GC::Ref { request }, on_answer), [](auto& request, auto& on_answer, Optional<WritingSuggestion> suggestion) {
        auto abi = suggestion.map([](auto const& it) { return SuggestionABI { it.replacement_start, it.replacement_length, it.text.raw_identity() }; });
        on_answer(request.ptr(), abi.has_value() ? &abi.value() : nullptr);
    }));
}

void web_page_client_request_text_replacement(PageClient& page_client, FlatPtr text, GC::Cell& request, void (*on_answer)(GC::Cell*, SuggestionABI const*))
{
    page_client.page_did_request_text_replacement(Utf16String::from_raw(text), GC::create_function(page_client.heap(), GC::captures(GC::Ref { request }, on_answer), [](auto& request, auto& on_answer, Optional<TextReplacement> replacement) {
        auto abi = replacement.map([](auto const& it) { return SuggestionABI { it.start, it.length, it.text.raw_identity() }; });
        on_answer(request.ptr(), abi.has_value() ? &abi.value() : nullptr);
    }));
}

void web_page_client_close_select_dropdown(DOM::Node& document)
{
    document.document().page().client().page_did_close_select_dropdown();
}

void web_page_client_withdraw_picker(DOM::Node& document)
{
    document.document().page().client().page_did_withdraw_picker();
}

void web_page_client_request_color_picker(DOM::Node& input, u64 request_id, u32 color)
{
    input.document().page().client().page_did_request_color_picker(request_id, Color::from_bgra(color));
}

void web_page_client_request_date_picker(DOM::Node& input, FlatPtr input_type, FlatPtr value)
{
    auto& element = as<DOM::Element>(input);
    auto& page = input.document().page();
    page.client().page_did_request_date_picker(Utf16FlyString::from_raw(input_type).to_utf16_string(), Utf16String::from_raw(value), element.get_attribute(HTML::AttributeNames::min).value_or({}), element.get_attribute(HTML::AttributeNames::max).value_or({}), GC::create_function(page.heap(), GC::captures(page.state()), [](auto& state, Optional<Utf16String> picked) {
        auto value = picked.map([](auto const& value) { return Utf16String { value }.into_raw(); });
        web_page_date_picker_closed(state, value.has_value() ? &value.value() : nullptr);
    }));
}

void web_page_client_request_spelling_menu_action_for_testing(PageClient& page_client, SpellingMenuActionForTesting action, u32 guess_index)
{
    page_client.page_did_request_spelling_menu_action_for_testing(action, guess_index);
}

void web_page_client_request_translation(PageClient& page_client, ReadonlySpan<TranslationRunABI> runs, GC::Cell& unit, void (*on_answer)(GC::Cell*, ReadonlySpan<TranslationRunABI> const*))
{
    TranslationUnit translation_unit;
    for (auto const& run : runs)
        translation_unit.runs.append({ Utf16String::from_raw(run.text), run.token, run.keep_as_is });
    page_client.page_did_request_translation(translation_unit, GC::create_function(page_client.heap(), GC::captures(GC::Ref { unit }, on_answer), [](auto& unit, auto& on_answer, Optional<Vector<TranslationRun>> translated) {
        if (!translated.has_value())
            return on_answer(unit.ptr(), nullptr);
        Vector<TranslationRunABI> runs;
        for (auto const& run : *translated)
            runs.append({ run.text.raw_identity(), run.token, run.keep_as_is });
        auto span = runs.span();
        ReadonlySpan<TranslationRunABI> const_span = span;
        on_answer(unit.ptr(), &const_span);
    }));
}

void web_page_client_request_page_translation_for_testing(PageClient& page_client, FlatPtr target_language)
{
    page_client.page_did_request_page_translation_for_testing(Utf16String::from_raw(target_language).to_utf8_but_should_be_ported_to_utf16());
}

// Called by Bindings/Rust/src/page/state.rs.
GC::ForeignCell* web_page_state_of_document(DOM::Document& document)
{
    return document.page().state().ptr();
}

void web_page_for_each_hosted_document(Page& page, void* context, void (*append)(void*, DOM::Document*))
{
    for (auto const& navigable : page.hosted_navigables()) {
        if (auto document = navigable->active_document())
            append(context, document.ptr());
    }
}

// Called by Bindings/Rust/src/page/fullscreen.rs.
bool web_page_hosted_root_of(DOM::Document& document, HTML::CrossProcessId* id)
{
    auto navigable = document.navigable();
    if (!navigable || navigable->container() || !navigable->parent())
        return false;
    *id = navigable->id();
    return true;
}

void web_page_unfullscreen_descendant_documents(DOM::Document& document)
{
    document.page().unfullscreen_descendant_documents(document.descendant_navigables());
}

void web_page_take_held_viewport_size(Page& page)
{
    if (page.has_local_traversable())
        page.local_traversable()->take_held_viewport_size();
}

// Called by Bindings/Rust/src/page/translation.rs.
void web_page_did_change_translator_of(DOM::Document& document)
{
    document.update_has_mutation_listener();
}
}

NonnullRefPtr<Camera::CaptureStream::CreatePromise> PageClient::create_camera_capture_stream(StringView, Camera::StreamRequest)
{
    return Camera::CaptureStream::CreatePromise::rejected(Error::from_errno(EIO));
}

NonnullRefPtr<Audio::RecordStream::CreatePromise> PageClient::create_audio_record_stream(StringView, Audio::RecordStream::RecordCallback)
{
    VERIFY_NOT_REACHED();
}

void Page::set_listen_for_dom_mutations(bool listen_for_dom_mutations)
{
    m_listen_for_dom_mutations = listen_for_dom_mutations;
    update_documents_with_mutation_listeners();
}

void Page::set_accessibility_interested(bool accessibility_interested)
{
    m_accessibility_interested = accessibility_interested;
    update_documents_with_mutation_listeners();
}

void Page::update_documents_with_mutation_listeners()
{
    auto documents = HTML::main_thread_event_loop().documents_in_this_event_loop_matching([&](auto& document) {
        return &document.page() == this;
    });
    for (auto& document : documents)
        document->update_has_mutation_listener();
}

void DOM::RustFFI::web_page_keyboard_scroll_event_path_changed(DOM::Node* document, DOM::EventTarget* target)
{
    as<DOM::Document>(*document).page().keyboard_scroll_event_path_changed(*target);
}

void DOM::RustFFI::web_page_invalidate_compositor_wheel_event_listener_state(DOM::Node* document)
{
    auto& node_document = as<DOM::Document>(*document);
    node_document.page().invalidate_compositor_wheel_event_listener_state(node_document);
}

void DOM::RustFFI::web_page_request_rendering_update(DOM::Node* document)
{
    auto& node_document = as<DOM::Document>(*document);
    set_rendering_pending(node_document, RenderingPendingReason::NeedsRenderingUpdate, 1);
    node_document.page().client().request_frame();
}

void DOM::RustFFI::web_page_update_needs_beforeunload_check(DOM::Node* document)
{
    if (auto navigable = as<DOM::Document>(*document).navigable())
        navigable->page().update_needs_beforeunload_check();
}

}
