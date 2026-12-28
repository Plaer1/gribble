/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibGfx/Bitmap.h>
#include <AK/AnyOf.h>
#include <AK/HashMap.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/SearchEngine.h>
#include <LibWebView/Settings.h>
#include <LibWebView/URL.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/ContextMenus.h>
#include <UI/Qt/BrowserCommandDispatcher.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/DownloadPickerDialog.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/CopyWithoutTracking.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/WebContentView.h>

#include <AK/JsonArray.h>
#include <AK/StringBuilder.h>
#include <QActionGroup>
#include <QApplication>
#include <QMessageBox>
#include <QStatusBar>
#include <QGuiApplication>
#include <QMenu>
#include <QPointer>

namespace Ladybird {

using WebView::ContextMenuKind;
using WebView::ContextMenuMediaAction;
using WebView::ContextMenuNavigationAction;
using WebView::ContextMenuNavigationTarget;
using WebView::ContextMenuRequest;

static void show_search_error(StringView message)
{
    QMessageBox::warning(QApplication::activeWindow(), QObject::tr("Image search"), translated_ui_text(message));
}

// NB: A shown menu can outlive its view, so its actions find the view again when the user picks them.
template<typename Callback>
static Function<void()> on_view(u64 view_id, Callback callback)
{
    return [view_id, callback = move(callback)]() mutable {
        if (auto* view = RemoteView::find(view_id))
            callback(*view);
    };
}

// The application actions follow keyboard focus or the active tab. The popup's commands follow the view that opened it.
template<typename Callback>
static QAction& add_view_action(QMenu& menu, QAction const& application_action, ActionID id, u64 view_id, Callback callback)
{
    auto* action = menu.addAction(application_action.text(), &menu, on_view(view_id, move(callback)));
    action->setShortcutVisibleInContextMenu(application_action.isShortcutVisibleInContextMenu());
    set_shortcut_hint(*action, application_action);
    set_radial_action_id(*action, id);
    return *action;
}

static void copy_text(ByteString const& text)
{
    if (!text.is_empty())
        Application::the().set_clipboard_text(MUST(String::from_byte_string(text)));
}

static void add_copy_url_action(QMenu& menu, StringView text, URL::URL const& url)
{
    add_menu_action(menu, text, ActionID::CopyURL, [url]() {
        copy_text(WebView::url_text_to_copy(url));
    });
}

static void add_clean_copy_action(QMenu& menu, URL::URL const& url, StringView label = "Copy without tracking"sv)
{
    if (!url.scheme().is_one_of("http"sv, "https"sv))
        return;
    add_menu_action(menu, label, [url] {
        auto address = qstring_from_ak_string(url.serialize());
        Application::the().set_clipboard_text(ak_string_from_qstring(url_without_tracking(address)));
    });
}

static Function<void()> do_navigation_action(u64 view_id, u64 context_menu_id, ContextMenuNavigationTarget target, ContextMenuNavigationAction action)
{
    return [view_id, context_menu_id, target, action]() {
        HubConnection::the().async_view_do_context_menu_navigation_action(view_id, context_menu_id, target, action);
    };
}

static BrowserWindow* browser_window_for_view(RemoteView& view)
{
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = qobject_cast<BrowserWindow*>(widget);
        if (window && window->tab_for_view(view))
            return window;
    }
    return nullptr;
}

static void add_queue_selection_action(QMenu& menu, u64 view_id)
{
    add_menu_action(menu, "Collect Links from Selection…"sv, ActionID::QueueLinkedFileInDownloadCenter, on_view(view_id, [](RemoteView& source_view) {
        auto* window = browser_window_for_view(source_view);
        if (!window)
            return;
        DownloadPickerDialog::open_selection_for(*window, source_view.view_id(), source_view.is_private());
    }));
}


// Selection-aware bulk actions: copy, open and download everything the selection (or box select) contains.
static void collect_selection_candidates(u64 view_id, Function<void(JsonArray)> callback)
{
    RemoteDownloadCenter::the().collect(view_id, true, true, [callback = move(callback)](JsonValue result) mutable {
        if (!result.is_object())
            return;
        auto const& object = result.as_object();
        if (!object.get_bool("ok"sv).value_or(false))
            return;
        auto candidates = object.get_array("candidates"sv);
        if (!candidates.has_value())
            return;
        callback(*candidates);
    });
}

static Vector<String> selection_urls_of_kinds(JsonArray const& candidates, ReadonlySpan<StringView> kinds)
{
    Vector<String> urls;
    HashTable<String> seen;
    for (auto const& entry : candidates.values()) {
        if (!entry.is_object())
            continue;
        auto const& item = entry.as_object();
        auto kind = item.get_string("kind"sv).value_or(String {});
        bool matches = false;
        for (auto wanted : kinds) {
            if (kind == wanted) {
                matches = true;
                break;
            }
        }
        if (!matches)
            continue;
        auto url = item.get_string("url"sv).value_or(String {});
        if (url.is_empty() || seen.contains(url))
            continue;
        seen.set(url);
        urls.append(move(url));
    }
    return urls;
}

static void copy_urls_to_clipboard(Vector<String> const& urls)
{
    if (urls.is_empty())
        return;
    StringBuilder builder;
    for (size_t i = 0; i < urls.size(); ++i) {
        if (i)
            builder.append('\n');
        builder.append(urls[i]);
    }
    Application::the().set_clipboard_text(MUST(builder.to_string()));
}

static void add_selection_bulk_actions(QMenu& menu, RemoteView& view, bool has_selected_text)
{
    if (!has_selected_text)
        return;
    auto view_id = view.view_id();
    auto* window = browser_window_for_view(view);

    menu.addSeparator();
    auto* selection_menu = menu.addMenu(QObject::tr("Selection"));

    add_menu_action(*selection_menu, "Copy All Links"sv, ActionID::CopyAllLinksFromSelection, on_view(view_id, [](RemoteView& source_view) {
        collect_selection_candidates(source_view.view_id(), [](JsonArray candidates) {
            constexpr StringView kinds[] = { "link"sv };
            copy_urls_to_clipboard(selection_urls_of_kinds(candidates, kinds));
        });
    }));

    add_menu_action(*selection_menu, "Copy All Media URLs"sv, ActionID::CopyAllMediaURLsFromSelection, on_view(view_id, [](RemoteView& source_view) {
        collect_selection_candidates(source_view.view_id(), [](JsonArray candidates) {
            constexpr StringView kinds[] = { "media"sv };
            copy_urls_to_clipboard(selection_urls_of_kinds(candidates, kinds));
        });
    }));

    add_menu_action(*selection_menu, "Open All Links in New Tabs"sv, ActionID::OpenAllLinksFromSelection, on_view(view_id, [](RemoteView& source_view) {
        collect_selection_candidates(source_view.view_id(), [view_id = source_view.view_id()](JsonArray candidates) {
            constexpr StringView kinds[] = { "link"sv };
            auto urls = selection_urls_of_kinds(candidates, kinds);
            // A runaway paste of a huge page should not open hundreds of tabs.
            constexpr size_t max_tabs = 32;
            for (size_t i = 0; i < urls.size() && i < max_tabs; ++i) {
                auto* live = RemoteView::find(view_id);
                if (!live)
                    continue;
                auto parsed = URL::Parser::basic_parse(urls[i]);
                if (parsed.has_value())
                    live->open_url_in_new_tab(*parsed, Web::HTML::ActivateTab::No);
            }
        });
    }));

    if (window) {
        QPointer<BrowserWindow> source_window = window;
        add_menu_action(*selection_menu, "Download All Linked Files…"sv, ActionID::DownloadAllFilesFromSelection, [source_window, view_id, is_private = view.is_private()] {
            if (source_window)
                DownloadPickerDialog::open_selection_for(*source_window, view_id, is_private, DownloadPickerDialog::SelectionKind::Files);
        });
        add_menu_action(*selection_menu, "Download All Media…"sv, ActionID::DownloadAllMediaFromSelection, [source_window, view_id, is_private = view.is_private()] {
            if (source_window)
                DownloadPickerDialog::open_selection_for(*source_window, view_id, is_private, DownloadPickerDialog::SelectionKind::Media);
        });
    }

}

// Box-selection support. The boxed payload lives in the page as window.__gribbleBoxSelection.{html,text}.
static void show_status_for_view(RemoteView& view, char const* message)
{
    if (auto* window = browser_window_for_view(view))
        window->statusBar()->showMessage(QObject::tr(message), 8000);
}

static void dispatch_selection_command(RemoteView& source_view, StringView command_id, char const* failure_message)
{
    auto* window = browser_window_for_view(source_view);
    auto* tab = window ? window->tab_for_view(source_view) : nullptr;
    if (!tab || !BrowserCommandDispatcher::dispatch(*tab, command_id, {}))
        show_status_for_view(source_view, failure_message);
}

// The page's copy hook supplies the boxed payload when the native copy event arrives.
static void copy_box_selection(RemoteView& view, bool with_formatting)
{
    view.run_javascript(with_formatting
            ? "if (window.__gribbleBoxSelection) window.__gribbleBoxSelection.copyPlainUntil = 0;"_string
            : "if (window.__gribbleBoxSelection) window.__gribbleBoxSelection.copyPlainUntil = Date.now() + 5000;"_string);

    // Ctrl+C is the page's own copy path, with a user trigger, so the copy event reaches the clipboard.
    Web::KeyEvent key_down { Web::KeyEvent::Type::KeyDown, Web::UIEvents::KeyCode::Key_C, Web::UIEvents::Mod_PlatformCtrl, 0, false, false, {} };
    Web::KeyEvent key_up { Web::KeyEvent::Type::KeyUp, Web::UIEvents::KeyCode::Key_C, Web::UIEvents::Mod_PlatformCtrl, 0, false, false, {} };
    view.enqueue_input_event(move(key_down));
    view.enqueue_input_event(move(key_up));
}

// The boxed region of the visible page becomes an image through the native screenshot save flow.
static void convert_box_selection_to_screenshot(RemoteView& view, QRect const& box_rect)
{
    // NB: The pending callback is stored on the view itself, so the view outlives it.
    auto scale = view.device_pixel_ratio();
    view.take_frame_snapshot([&view, box_rect, scale](Optional<Gfx::ShareableBitmap> snapshot) {
        if (!snapshot.has_value() || !snapshot->is_valid()) {
            show_status_for_view(view, "Could not capture the page image for a screenshot.");
            return;
        }
        auto const* bitmap = snapshot->bitmap();
        QImage image(bitmap->scanline_u8(0), bitmap->width(), bitmap->height(), bitmap->pitch(), QImage::Format_RGB32);
        // The selection rect is in widget coordinates, the frame in device pixels.
        QRect frame_rect { qRound(box_rect.x() * scale), qRound(box_rect.y() * scale), qRound(box_rect.width() * scale), qRound(box_rect.height() * scale) };
        frame_rect = frame_rect.intersected(image.rect());
        if (frame_rect.isEmpty()) {
            show_status_for_view(view, "The box selection does not overlap the visible page image.");
            return;
        }
        auto cropped = image.copy(frame_rect).convertToFormat(QImage::Format_ARGB32);
        auto wrapped = Gfx::Bitmap::create_wrapper(Gfx::BitmapFormat::BGRA8888, Gfx::AlphaType::Unpremultiplied, { cropped.width(), cropped.height() }, cropped.bytesPerLine(), cropped.bits());
        if (wrapped.is_error()) {
            show_status_for_view(view, "Could not prepare the selection screenshot.");
            return;
        }
        view.save_screenshot(*wrapped.release_value());
    });
}

static QMenu& create_box_selection_context_menu(WebContentView& view, QRect const& box_rect)
{
    auto view_id = view.view_id();
    auto* menu = new QMenu(QObject::tr("Box Selection Context Menu"), &view);

    add_menu_action(*menu, "Open All Links in Background Tabs"sv, ActionID::OpenAllLinksFromSelection, on_view(view_id, [](RemoteView& source_view) {
        dispatch_selection_command(source_view, "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"sv, "Could not open the selection's links.");
    }));
    add_menu_action(*menu, "Copy All Links"sv, ActionID::CopyAllLinksFromSelection, on_view(view_id, [](RemoteView& source_view) {
        dispatch_selection_command(source_view, "COMMAND_COPY_ALL_LINKS_FROM_SELECTION"sv, "Could not copy the selection's links.");
    }));
    add_menu_action(*menu, "Download All Linked Files…"sv, ActionID::DownloadAllFilesFromSelection, on_view(view_id, [](RemoteView& source_view) {
        dispatch_selection_command(source_view, "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"sv, "Could not start downloading the selection's files.");
    }));
    add_menu_action(*menu, "Download All Media…"sv, ActionID::DownloadAllMediaFromSelection, on_view(view_id, [](RemoteView& source_view) {
        dispatch_selection_command(source_view, "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION"sv, "Could not start downloading the selection's media.");
    }));
    menu->addSeparator();
    add_menu_action(*menu, "Copy Selection with Formatting"sv, ActionID::CopySelection, on_view(view_id, [](RemoteView& source_view) {
        copy_box_selection(source_view, true);
    }));
    add_menu_action(*menu, "Copy Selection without Formatting"sv, ActionID::CopySelection, on_view(view_id, [](RemoteView& source_view) {
        copy_box_selection(source_view, false);
    }));
    menu->addSeparator();
    add_menu_action(*menu, "Convert Selection to Screenshot"sv, ActionID::TakeScreenshot, on_view(view_id, [box_rect](RemoteView& source_view) {
        convert_box_selection_to_screenshot(source_view, box_rect);
    }));
    add_menu_action(*menu, "Save Selection as MHTML…"sv, ActionID::TakeScreenshot, on_view(view_id, [box_rect](RemoteView& source_view) {
        auto scale = source_view.device_pixel_ratio();
        auto left = qRound(box_rect.x() * scale);
        auto top = qRound(box_rect.y() * scale);
        auto right = qRound((box_rect.x() + box_rect.width()) * scale);
        auto bottom = qRound((box_rect.y() + box_rect.height()) * scale);
        source_view.take_and_save_svg_screenshot(RemoteView::ScreenshotType::Visible, Gfx::IntRect { left, top, right - left, bottom - top }, WebView::ScreenshotFormat::MHTML, {});
    }));
    return *menu;
}

static void add_link_actions(QMenu& menu, RemoteView& view, ContextMenuRequest const& request)
{
    auto view_id = view.view_id();
    auto const& url = *request.link_url;
    auto copy_url_text = [&] {
        switch (WebView::url_type(url)) {
        case WebView::URLType::Email:
            return "Copy Email Address"sv;
        case WebView::URLType::Telephone:
            return "Copy Phone Number"sv;
        case WebView::URLType::Other:
            return "Copy Link"sv;
        }
        VERIFY_NOT_REACHED();
    }();

    add_menu_action(menu, "Open Link in New Tab"sv, ActionID::OpenInNewTab, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Link, ContextMenuNavigationAction::OpenInNewTab));
    if (view.is_private() == WebView::IsPrivate::No)
        add_menu_action(menu, "Open Link in New Window"sv, ActionID::OpenInNewWindow, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Link, ContextMenuNavigationAction::OpenInNewWindow));
    if (Application::the().supports_private_browsing_windows())
        add_menu_action(menu, "Open Link in Private Window"sv, ActionID::OpenInNewPrivateWindow, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Link, ContextMenuNavigationAction::OpenInPrivateWindow));
    menu.addSeparator();
    add_copy_url_action(menu, copy_url_text, url);
    add_clean_copy_action(menu, url);
    add_menu_action(menu, "Download Linked File"sv, ActionID::DownloadLinkedFile, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Link, ContextMenuNavigationAction::Download));
    add_menu_action(menu, "Save Link As…"sv, ActionID::DownloadLinkedFileAs, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Link, ContextMenuNavigationAction::SaveAs));
    add_menu_action(menu, "Queue Link in Download Center…"sv, ActionID::QueueLinkedFileInDownloadCenter, on_view(view.view_id(), [url](RemoteView& source_view) {
        auto* window = browser_window_for_view(source_view);
        if (!window)
            return;
        JsonObject candidate;
        candidate.set("kind"sv, "link"_string);
        candidate.set("url"sv, url.serialize());
        candidate.set("sourceUrl"sv, source_view.url().serialize());
        DownloadPickerDialog::open_for_candidate(*window, source_view.view_id(), source_view.is_private(), move(candidate));
    }));
}

// Text can be edited only in a field, and copied only where there is some.
static void add_text_edit_actions(QMenu& menu, u64 view_id, bool is_editable, bool has_selected_text)
{
    auto& application = Application::the();
    if (is_editable)
        add_view_action(menu, *application.cut_selection_action(), ActionID::CutSelection, view_id, [](RemoteView& view) { view.cut_selection(); });
    if (is_editable || has_selected_text)
        add_view_action(menu, *application.copy_selection_action(), ActionID::CopySelection, view_id, [](RemoteView& view) { view.copy_selection(); });
    if (is_editable) {
        add_view_action(menu, *application.paste_action(), ActionID::Paste, view_id, [](RemoteView& view) { view.paste(Web::Clipboard::PasteMode::AllMimeTypes); });
        add_view_action(menu, *application.paste_and_match_style_action(), ActionID::PasteAndMatchStyle, view_id, [](RemoteView& view) { view.paste(Web::Clipboard::PasteMode::PlainTextOnly); });
        add_view_action(menu, *application.select_all_action(), ActionID::SelectAll, view_id, [](RemoteView& view) { view.select_all(); });
    }
}

static void add_look_up_action(QMenu& menu, u64 view_id, ContextMenuRequest const& request)
{
    if (!request.dictionary_lookup.has_value())
        return;

    add_menu_action(menu, "Look Up"sv, ActionID::LookUpSelectedText, on_view(view_id, [lookup = *request.dictionary_lookup, position = request.dictionary_lookup_position](RemoteView& view) {
        if (view.on_request_dictionary_lookup)
            view.on_request_dictionary_lookup(lookup, position);
    }));
}

static void add_search_action(QMenu& menu, RemoteView& source_view, Optional<String> const& selected_text)
{
    if (!selected_text.has_value())
        return;
    auto resolved = Application::settings().resolve_search_query(source_view.is_private(), selected_text->bytes_as_string_view());
    if (!resolved.has_value())
        return;
    auto navigation = WebView::prepare_search_navigation(resolved->engine, resolved->query);
    if (navigation.is_error())
        return;

    auto view_id = source_view.view_id();
    auto label = resolved->engine.format_search_query_for_display(resolved->query);
    auto engine = resolved->engine;
    auto remember_engine = resolved->used_nickname;
    auto activate = Application::settings().search_engine_settings().search_selection_in_background ? Web::HTML::ActivateTab::No : Web::HTML::ActivateTab::Yes;
    auto* action = add_menu_action(menu, label, ActionID::SearchSelectedText, on_view(view_id, [navigation = navigation.release_value(), engine = move(engine), remember_engine, activate](RemoteView& view) {
        if (remember_engine)
            Application::settings().remember_search_engine_use(engine);
        view.open_navigation_in_new_tab(navigation, activate);
    }));
    action->setText(escape_ampersands(action->text()));
}

static void add_spelling_actions(QMenu& menu, u64 view_id, ContextMenuRequest const& request)
{
    if (!request.misspelled_word.has_value())
        return;

    for (auto const& guess : request.spelling_guesses) {
        add_menu_action(menu, MUST(guess.utf16_view().to_utf8()), ActionID::SpellingGuess, [view_id, guess]() {
            HubConnection::the().async_view_replace_context_menu_misspelling(view_id, guess);
        });
    }
    if (request.spelling_guesses.is_empty()) {
        auto* no_guesses_action = add_menu_action(menu, "No Guesses Found"sv, ActionID::NoSpellingGuesses);
        no_guesses_action->setEnabled(false);
    }
    menu.addSeparator();
    add_menu_action(menu, "Ignore Spelling"sv, ActionID::IgnoreSpelling, [view_id, word = *request.misspelled_word]() {
        HubConnection::the().async_view_ignore_misspelling(view_id, word);
    });
    add_menu_action(menu, "Learn Spelling"sv, ActionID::LearnSpelling, [view_id, word = *request.misspelled_word]() {
        HubConnection::the().async_view_learn_misspelling(view_id, word);
    });
}

static void add_content_blocking_actions(QMenu& menu, RemoteView& view)
{
    auto snapshot = view.content_blocking_snapshot();
    if (!snapshot.site.has_value() || !snapshot.enabled())
        return;
    auto view_id = view.view_id();
    menu.addSeparator();
    add_menu_action(menu, "Block element on this site…"sv, ActionID::BlockElement, on_view(view_id, [](RemoteView& current_view) {
        current_view.start_content_blocker_element_picker(0);
    }));
    add_menu_action(menu, "Temporarily hide element…"sv, ActionID::TemporarilyHideElement, on_view(view_id, [](RemoteView& current_view) {
        current_view.start_content_blocker_element_picker(1);
    }));
}

static void add_copy_link_to_highlight_action(QMenu& menu, RemoteView& view, ContextMenuRequest const& request)
{
    if (request.makes_link_to_highlight) {
        set_radial_action_id(view.copy_link_to_highlight_action(), ActionID::CopyLinkToHighlight);
        menu.addAction(&view.copy_link_to_highlight_action());
    }
}

// The element is the one under the cursor when the context menu opened, so a page that changes while the menu is open
// still has the element the user clicked on.
static void add_inspect_element_action(QMenu& menu, u64 view_id, ContextMenuRequest const& request)
{
    menu.addSeparator();
    auto* inspect = menu.addMenu(QObject::tr("Inspect"));
    auto* element = add_menu_action(*inspect, "Element"sv, ActionID::InspectElement, [view_id]() {
        HubConnection::the().async_view_inspect_context_menu_element(view_id);
    });
    element->setEnabled(request.can_inspect_element);
    add_menu_action(*inspect, "Page"sv, ActionID::InspectPage, [view_id] {
        Application::the().open_devtools_inspector(view_id);
    });
}

// Radial menus consume these same actions. Preferences apply to the profile.
static void add_media_enhancements(QMenu& parent, u32 mask, bool video)
{
    auto* menu = parent.addMenu(video ? QObject::tr("Video enhancements (all sites)") : QObject::tr("Canvas upscaling (all sites)"));
    auto* group = new QActionGroup(menu);
    using Mode = WebView::UpscalingAlgorithm;
    auto const& current = Application::settings().appearance();
    auto selected = video ? current.video_upscaling : current.canvas_upscaling;
    auto add = [&](StringView title, Mode mode) {
        bool supported = mask & (1u << to_underlying(mode));
        auto* action = add_checkable_menu_action(*menu, title, [video, mode](bool checked) {
            if (!checked)
                return;
            auto appearance = Application::settings().appearance();
            (video ? appearance.video_upscaling : appearance.canvas_upscaling) = mode;
            Application::settings().set_appearance(move(appearance));
        }, group);
        action->setEnabled(supported);
        action->setChecked(mode == selected || (mode == Mode::Off && !(mask & (1u << to_underlying(selected)))));
    };
    add("Off"sv, Mode::Off);
    add("FSR 1"sv, Mode::Fsr1);
    add("FSR 1 with sharpening"sv, Mode::Fsr1Rcas);
    add("NVIDIA Image Scaling"sv, Mode::NvidiaImageScaling);
    if (mask & (1u << to_underlying(Mode::MetalFxSpatial)))
        add("MetalFX Spatial"sv, Mode::MetalFxSpatial);
    if (!video)
        return;
    if (mask & (1u << to_underlying(Mode::RtxVideo)))
        add("RTX Video (Windows hardware decoding)"sv, Mode::RtxVideo);
    menu->addSeparator();
    auto* interpolation = add_checkable_menu_action(*menu, "Motion interpolation (2×)"sv, [](bool enabled) {
        auto appearance = Application::settings().appearance();
        appearance.video_frame_generation = enabled;
        Application::settings().set_appearance(move(appearance));
    });
    interpolation->setChecked(current.video_frame_generation);
}

static QMenu& create_page_context_menu(WebContentView& view, ContextMenuRequest const& request)
{
    auto& application = Application::the();
    auto view_id = view.view_id();

    // The page's own items are left out where the menu is about the text.
    auto is_about_page = !request.is_editable && !request.has_selection;

    auto* menu = new QMenu(QObject::tr("Page Context Menu"), &view);
    add_spelling_actions(*menu, view_id, request);
    menu->addSeparator();
    add_look_up_action(*menu, view_id, request);
    if (is_about_page) {
        set_radial_action_id(view.navigate_back_action(), ActionID::NavigateBack);
        menu->addAction(&view.navigate_back_action());
        set_radial_action_id(view.navigate_forward_action(), ActionID::NavigateForward);
        menu->addAction(&view.navigate_forward_action());
        add_view_action(*menu, *application.reload_action(), ActionID::Reload, view_id, [](RemoteView& view) {
            view.reload();
            if (auto* active_tab = Application::the().active_tab())
                active_tab->view().setFocus();
        });
    }
    menu->addSeparator();
    add_text_edit_actions(*menu, view_id, request.is_editable, request.has_selection);
    menu->addSeparator();
    add_search_action(*menu, view, request.selected_text);
    add_selection_bulk_actions(*menu, view, request.selected_text.has_value());
    if (request.selected_text.has_value())
        add_queue_selection_action(*menu, view_id);
    add_copy_link_to_highlight_action(*menu, view, request);
    add_content_blocking_actions(*menu, view);
    menu->addSeparator();
    if (is_about_page) {
        auto& view_source_action = add_view_action(*menu, *application.view_source_action(), ActionID::ViewSource, view_id, [](RemoteView& view) { view.view_source(); });
        view_source_action.setEnabled(view.can_view_source());
    }
    set_radial_action_id(view.reset_zoom_action(), ActionID::ResetZoom);
    menu->addAction(&view.reset_zoom_action());
    auto& report_website_issue_action = add_view_action(*menu, *application.report_website_issue_action(), ActionID::ReportWebsiteIssue, view_id, [](RemoteView& view) { view.report_website_issue(); });
    report_website_issue_action.setEnabled(view.can_report_website_issue());
    menu->addSeparator();
    if (is_about_page) {
        add_media_enhancements(*menu, request.upscaling_mask, false);
        add_menu_action(*menu, "Take Screenshot…"sv, ActionID::TakeScreenshot, on_view(view_id, [](RemoteView& view) {
            if (view.on_request_screenshot)
                view.on_request_screenshot();
        }));
    }
    add_inspect_element_action(*menu, view_id, request);
    return *menu;
}

static QMenu& create_selected_text_link_context_menu(WebContentView& view, ContextMenuRequest const& request, URL::URL const& url)
{
    auto view_id = view.view_id();

    auto* menu = new QMenu(QObject::tr("Selected Text Link Context Menu"), &view);
    add_look_up_action(*menu, view_id, request);
    // NB: The user selected the URL as text, so it's opened from the browser's UI rather than from the page.
    add_menu_action(*menu, "Open Link in New Tab"sv, ActionID::OpenInNewTab, on_view(view_id, [url](RemoteView& view) {
        view.open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
    }));
    if (view.is_private() == WebView::IsPrivate::No) {
        add_menu_action(*menu, "Open Link in New Window"sv, ActionID::OpenInNewWindow, on_view(view_id, [url](RemoteView& view) {
            view.open_url_in_new_window(url, WebView::IsPrivate::No);
        }));
    }
    if (Application::the().supports_private_browsing_windows()) {
        add_menu_action(*menu, "Open Link in Private Window"sv, ActionID::OpenInNewPrivateWindow, on_view(view_id, [url](RemoteView& view) {
            view.open_url_in_new_window(url, WebView::IsPrivate::Yes);
        }));
    }
    menu->addSeparator();
    add_text_edit_actions(*menu, view_id, request.is_editable, true);
    menu->addSeparator();
    add_search_action(*menu, view, request.selected_text);
    add_selection_bulk_actions(*menu, view, request.selected_text.has_value());
    if (request.selected_text.has_value())
        add_queue_selection_action(*menu, view_id);
    add_copy_link_to_highlight_action(*menu, view, request);
    add_inspect_element_action(*menu, view_id, request);
    return *menu;
}

static QMenu& create_link_context_menu(WebContentView& view, ContextMenuRequest const& request)
{
    auto view_id = view.view_id();

    auto* menu = new QMenu(QObject::tr("Link Context Menu"), &view);
    add_link_actions(*menu, view, request);
    menu->addSeparator();
    add_text_edit_actions(*menu, view_id, false, request.has_selection);
    menu->addSeparator();
    add_search_action(*menu, view, request.selected_text);
    add_copy_link_to_highlight_action(*menu, view, request);
    add_content_blocking_actions(*menu, view);
    add_inspect_element_action(*menu, view_id, request);
    return *menu;
}

static QMenu& create_image_context_menu(WebContentView& view, ContextMenuRequest const& request)
{
    auto view_id = view.view_id();
    auto const& url = *request.resource_url;

    auto* menu = new QMenu(QObject::tr("Image Context Menu"), &view);
    auto* copy_image_action = create_action(*menu, "Copy Image"sv, [view_id]() {
        HubConnection::the().async_view_copy_context_menu_image(view_id);
    });
    set_radial_action_id(*copy_image_action, ActionID::CopyImage);
    copy_image_action->setEnabled(request.image_can_be_copied);

    if (request.link_url.has_value()) {
        add_link_actions(*menu, view, request);
        menu->addSeparator();
    }
    add_menu_action(*menu, "Open Image in New Tab"sv, ActionID::OpenInNewTab, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Resource, ContextMenuNavigationAction::OpenInNewTab));
    add_menu_action(*menu, "Open Image"sv, ActionID::OpenImage, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Resource, ContextMenuNavigationAction::Open));
    menu->addSeparator();
    menu->addAction(copy_image_action);
    add_copy_url_action(*menu, "Copy Image Address"sv, url);
    add_menu_action(*menu, "Save Image As…"sv, ActionID::SaveImage, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Resource, ContextMenuNavigationAction::SaveAs));
    add_menu_action(*menu, "Queue Image in Download Center…"sv, ActionID::QueueLinkedFileInDownloadCenter, on_view(view_id, [url, image_mime_type = request.image_mime_type](RemoteView& source_view) {
        auto* window = browser_window_for_view(source_view);
        if (!window)
            return;
        JsonObject candidate;
        candidate.set("kind"sv, "media"_string);
        candidate.set("url"sv, url.serialize());
        candidate.set("sourceUrl"sv, source_view.url().serialize());
        if (image_mime_type.has_value())
            candidate.set("mime"sv, *image_mime_type);
        DownloadPickerDialog::open_for_candidate(*window, source_view.view_id(), source_view.is_private(), move(candidate));
    }));
    auto image_engine = Application::settings().image_search_engine();
    if (image_engine.has_value()) {
        auto engine = image_engine.release_value();
        auto requires_image_data = engine.image_search.has_value()
            && (engine.image_search->action_url.contains("{{imageDataBase64}}"sv)
                || any_of(engine.image_search->parameters, [](auto const& parameter) { return parameter.value_template.contains("{{imageDataBase64}}"sv); }));
        auto label = ak_string_from_qstring(ui_formatted("Search {} for Image", engine.name));
        auto* image_search = add_menu_action(*menu, move(label), ActionID::SearchImage, on_view(view_id, [url, menu_id = request.image_menu_id, requires_image_data, engine = move(engine)](RemoteView& view) {
            auto search = [view_id = view.view_id(), url, engine, requires_image_data](Optional<ByteBuffer> png) {
                auto* source = RemoteView::find(view_id);
                if (!source)
                    return;
                if (requires_image_data && !png.has_value()) {
                    show_search_error("The selected image is unavailable or exceeds the image search limit"sv);
                    return;
                }
                auto prepared = WebView::prepare_image_search_navigation(engine, url, png);
                if (prepared.is_error()) {
                    show_search_error(prepared.error().string_literal());
                    return;
                }
                source->open_navigation_in_new_tab(prepared.release_value(), Web::HTML::ActivateTab::Yes);
            };
            if (requires_image_data)
                view.get_context_menu_image_png(menu_id, url, move(search));
            else
                search({});
        }));
        image_search->setEnabled((!requires_image_data || request.image_can_be_copied) && url.scheme().is_one_of("http"sv, "https"sv) && url.username().is_empty() && url.password().is_empty());
    }
    add_inspect_element_action(*menu, view_id, request);
    return *menu;
}

static QMenu& create_media_context_menu(WebContentView& view, ContextMenuRequest const& request)
{
    auto view_id = view.view_id();
    auto const& media = *request.media;

    auto send = [view_id](ContextMenuMediaAction action) {
        return [view_id, action]() {
            HubConnection::the().async_view_do_context_menu_media_action(view_id, action);
        };
    };

    auto* menu = new QMenu(QObject::tr("Media Context Menu"), &view);
    if (media.is_playing)
        add_menu_action(*menu, "Pause"sv, ActionID::PauseMedia, send(ContextMenuMediaAction::TogglePlay));
    else
        add_menu_action(*menu, "Play"sv, ActionID::PlayMedia, send(ContextMenuMediaAction::TogglePlay));
    if (media.is_muted)
        add_menu_action(*menu, "Unmute"sv, ActionID::UnmuteMedia, send(ContextMenuMediaAction::ToggleMute));
    else
        add_menu_action(*menu, "Mute"sv, ActionID::MuteMedia, send(ContextMenuMediaAction::ToggleMute));
    if (media.has_user_agent_controls)
        add_menu_action(*menu, "Hide Controls"sv, ActionID::HideControls, send(ContextMenuMediaAction::ToggleControls));
    else
        add_menu_action(*menu, "Show Controls"sv, ActionID::ShowControls, send(ContextMenuMediaAction::ToggleControls));
    auto* loop_action = add_checkable_menu_action(*menu, "Loop"sv, [toggle_loop = send(ContextMenuMediaAction::ToggleLoop)](bool) { toggle_loop(); });
    set_radial_action_id(*loop_action, ActionID::ToggleMediaLoopState);
    loop_action->setChecked(media.is_looping);
    if (media.playback_rate.has_value()) {
        auto set_playback_rate = [view_id] {
            return [view_id](double playback_rate) {
                HubConnection::the().async_view_set_context_menu_media_playback_rate(view_id, playback_rate);
            };
        };
        auto* speed_row = new MenuPlaybackSpeedRow(*menu, media.playback_rate.value(), set_playback_rate());
        menu->addAction(speed_row);
#if defined(AK_OS_MACOS)
        use_native_playback_speed_view(*menu, *speed_row, media.playback_rate.value(), set_playback_rate());
#endif
    }
    if (media.is_video)
        add_media_enhancements(*menu, request.upscaling_mask, true);
    if (media.is_video && Application::settings().config_variable_as_bool(WebView::ConfigVariableID::ShowAdvancedDebugMenu)) {
        auto* statistics_action = add_checkable_menu_action(*menu, "Statistics"sv, [toggle_statistics = send(ContextMenuMediaAction::ToggleStatistics)](bool) { toggle_statistics(); });
        statistics_action->setChecked(media.is_showing_statistics);
    }
    menu->addSeparator();
    if (media.is_picture_in_picture)
        add_menu_action(*menu, "Exit Picture in Picture"sv, ActionID::ExitPictureInPicture, send(ContextMenuMediaAction::TogglePictureInPicture));
    else if (media.can_enter_picture_in_picture)
        add_menu_action(*menu, "Picture in Picture"sv, ActionID::EnterPictureInPicture, send(ContextMenuMediaAction::TogglePictureInPicture));
    if (media.is_video && media.is_fullscreen)
        add_menu_action(*menu, "Exit Full Screen"sv, ActionID::ExitFullscreen, send(ContextMenuMediaAction::ToggleFullscreen));
    else if (media.is_video)
        add_menu_action(*menu, "Full Screen"sv, ActionID::EnterFullscreen, send(ContextMenuMediaAction::ToggleFullscreen));
    menu->addSeparator();
    if (media.media_url.has_value()) {
        auto url = *media.media_url;
        // NB: The page controls the media URL, so it's opened only as a navigation from the page.
        if (request.resource_url.has_value()) {
            add_menu_action(*menu, media.is_video ? "Open Video in New Tab"sv : "Open Audio in New Tab"sv, ActionID::OpenInNewTab, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Resource, ContextMenuNavigationAction::OpenInNewTab));
            add_menu_action(*menu, media.is_video ? "Open Video"sv : "Open Audio"sv, media.is_video ? ActionID::OpenVideo : ActionID::OpenAudio, do_navigation_action(view_id, request.id, ContextMenuNavigationTarget::Resource, ContextMenuNavigationAction::Open));
        }
        add_copy_url_action(*menu, media.is_video ? "Copy Video Address"sv : "Copy Audio Address"sv, url);
        add_menu_action(*menu, media.is_video ? "Queue Video in Download Center…"sv : "Queue Audio in Download Center…"sv, ActionID::QueueLinkedFileInDownloadCenter, on_view(view_id, [url, is_video = media.is_video](RemoteView& source_view) {
            auto* window = browser_window_for_view(source_view);
            if (!window)
                return;
            JsonObject candidate;
            candidate.set("kind"sv, "media"_string);
            candidate.set("url"sv, url.serialize());
            candidate.set("sourceUrl"sv, source_view.url().serialize());
            candidate.set("mediaKind"sv, is_video ? "video"_string : "audio"_string);
            DownloadPickerDialog::open_for_candidate(*window, source_view.view_id(), source_view.is_private(), move(candidate));
        }));
    }
    add_inspect_element_action(*menu, view_id, request);
    return *menu;
}

static void add_extension_menu_items(QMenu& menu, u64 view_id, Vector<WebView::ExtensionMenuItem> const& items)
{
    HashMap<u64, QMenu*> submenus;
    for (auto const& item : items) {
        auto* target = item.parent_id.has_value() ? submenus.get(*item.parent_id).value_or(nullptr) : &menu;
        if (!target)
            continue;
        if (item.type == "separator"sv) {
            target->addSeparator();
            continue;
        }
        auto has_children = any_of(items, [&](auto const& other) { return other.parent_id == item.id; });
        if (has_children) {
            auto* submenu = target->addMenu(qstring_from_ak_string(item.title));
            submenu->setEnabled(item.enabled);
            submenus.set(item.id, submenu);
            continue;
        }
        auto* action = add_menu_action(*target, item.title, [view_id, item_id = item.id] {
            // NB: The window system is asked, as an open menu may keep Qt from seeing keys that were pressed meanwhile.
            auto modifiers = get_modifiers_from_qt_keyboard_modifiers(QGuiApplication::queryKeyboardModifiers());
            HubConnection::the().async_view_click_extension_menu_item(view_id, item_id, modifiers);
        });
        action->setEnabled(item.enabled);
        if (item.type.is_one_of("checkbox"sv, "radio"sv)) {
            action->setCheckable(true);
            action->setChecked(item.checked);
        }
    }
}

// A page menu groups multiple top-level items under the extension's name. The menu of the extension's
// own toolbar button shows them directly after the browser's actions.
static QList<QAction*> add_extension_menu(QMenu& menu, u64 view_id, bool for_button, WebView::ExtensionMenu const& extension_menu)
{
    auto start = menu.actions().size();
    menu.addSeparator();
    size_t top_level_count = 0;
    for (auto const& item : extension_menu.items)
        top_level_count += item.parent_id.has_value() ? 0 : 1;
    auto* target = !for_button && top_level_count > 1 ? menu.addMenu(escape_ampersands(qstring_from_ak_string(extension_menu.extension_name))) : &menu;
    add_extension_menu_items(*target, view_id, extension_menu.items);
    return menu.actions().sliced(start);
}

static void remove_extension_actions(QMenu& menu, QList<QAction*> const& actions)
{
    for (auto* action : actions) {
        menu.removeAction(action);
        if (auto* submenu = action->menu())
            submenu->deleteLater();
        else
            action->deleteLater();
    }
}

u64 allocate_browser_menu_request_id()
{
    // Page menus use ViewImplementation's request IDs, which start at 1. Allocate browser
    // menus from the upper half so Qt knows the ID even if the reply is too large to send.
    static u64 s_next_request_id = 1ull << 63;
    return s_next_request_id++;
}

void add_extension_menus(QMenu& menu, RemoteView& view, ExtensionMenuLocation location, Vector<WebView::ExtensionMenu> const& menus, u64 request_id, Optional<String> overriding_extension)
{
    auto view_id = view.view_id();
    auto start = menu.actions().size();
    auto add_items = [view_id, location, overriding_extension = move(overriding_extension)](QMenu& menu, WebView::ExtensionMenu const& extension_menu) {
        if (overriding_extension != extension_menu.extension_id)
            return add_extension_menu(menu, view_id, location == ExtensionMenuLocation::Button, extension_menu);
        // An extension that supplied the context of its menu puts its own items first, ungrouped.
        auto start = menu.actions().size();
        add_extension_menu_items(menu, view_id, extension_menu.items);
        menu.addSeparator();
        auto added = menu.actions().sliced(start);
        if (start)
            menu.insertActions(menu.actions().first(), added);
        return added;
    };
    HashMap<String, QList<QAction*>> actions;
    for (auto const& extension_menu : menus)
        actions.set(extension_menu.extension_id, add_items(menu, extension_menu));

    view.extension_menu_request_id = request_id;
    view.on_refresh_extension_menu = [menu = QPointer<QMenu>(&menu), add_items = move(add_items), actions = move(actions)](WebView::ExtensionMenu const& extension_menu) mutable {
        if (!menu)
            return;

        // Leave the other extensions' actions and any open submenus in place.
        QAction* next = nullptr;
        if (auto old = actions.take(extension_menu.extension_id); old.has_value()) {
            auto current = menu->actions();
            next = current.value(current.indexOf(old->last()) + 1);
            remove_extension_actions(*menu, *old);
        }
        if (!extension_menu.items.is_empty()) {
            auto added = add_items(*menu, extension_menu);
            if (next)
                menu->insertActions(next, added);
            actions.set(extension_menu.extension_id, move(added));
        }
        if (menu->isVisible())
            menu->adjustSize();
    };
    auto on_hide = [&menu, start, view_id, request_id, location] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_view_hide_extension_menu(view_id, request_id);
        if (auto* view = RemoteView::find(view_id); view && view->extension_menu_request_id == request_id)
            view->on_refresh_extension_menu = nullptr;
        // The tab strip reuses its QMenu. Drop the extension entries before the next opening.
        if (location == ExtensionMenuLocation::Tab)
            remove_extension_actions(menu, menu.actions().sliced(start));
    };
    QObject::connect(&menu, &QMenu::aboutToHide, &menu, move(on_hide), Qt::SingleShotConnection);
}

static QMenu& create_menu_for_request(WebContentView& view, ContextMenuRequest const& request)
{
    if (view.has_box_selection())
        return create_box_selection_context_menu(view, view.box_selection_rect());

    switch (request.kind) {
    case ContextMenuKind::Page:
        if (request.selected_text.has_value()) {
            if (auto url = WebView::url_from_text(*request.selected_text); url.has_value())
                return create_selected_text_link_context_menu(view, request, *url);
        }
        return create_page_context_menu(view, request);
    case ContextMenuKind::Link:
        if (request.link_url.has_value())
            return create_link_context_menu(view, request);
        break;
    case ContextMenuKind::Image:
        if (request.resource_url.has_value())
            return create_image_context_menu(view, request);
        break;
    case ContextMenuKind::Media:
        if (request.media.has_value())
            return create_media_context_menu(view, request);
        break;
    }
    return create_page_context_menu(view, request);
}

QMenu& create_context_menu(WebContentView& view, ContextMenuRequest const& request)
{
    auto& menu = request.hide_default_items ? *new QMenu(&view) : create_menu_for_request(view, request);
    add_extension_menus(menu, view, ExtensionMenuLocation::Page, request.extension_menus, request.id, request.overriding_extension);
    if (request.hide_default_items)
        return menu;
    menu.addSeparator();
    add_menu_action(menu, "Copy Page URL"sv, ActionID::CopyPageURL, [page_url = view.url()] {
        copy_text(WebView::url_text_to_copy(page_url));
    });
    add_clean_copy_action(menu, view.url(), request.link_url.has_value() ? "Copy page without tracking"sv : "Copy without tracking"sv);
    return menu;
}

}
