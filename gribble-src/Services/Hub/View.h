/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <Hub/HubClientEndpoint.h>
#include <LibIPC/ReplyScope.h>
#include <LibWebView/ViewImplementation.h>

namespace Hub {

// A tab's view. It holds the tab's pages and everything else about them, and leaves showing them to its ViewHost.
class View final : public WebView::ViewImplementation {
public:
    AK_ALLOC_WITH_KMALLOC;

    struct InitialState {
        WebView::IsPrivate is_private { WebView::IsPrivate::No };
        double device_pixel_ratio { 1.0 };
        double maximum_frames_per_second { 60.0 };
        Optional<u64> display_id;
        Optional<float> high_dynamic_range_headroom;
        Core::AnonymousBuffer system_theme;
        Optional<ScreenRects> screen_rects;
        Optional<u64> owner_view_id;
        // The page host that the view belongs to from the start, so that its page never presents frames for anything
        // else first.
        Optional<u64> page_host_id;
        bool websites_prefer_dark { false };
        // The view of a tab can open others and ask the user about things, unlike that of a Picture-in-Picture window.
        bool is_tab { true };
        Optional<WebView::LogicalTabIdentity> logical_tab_identity;
        Optional<WebView::SessionWindowId> logical_window_id;
        bool requires_logical_tab_identity_binding { false };
        WebView::TabRestoreDisposition tab_restore_disposition { WebView::TabRestoreDisposition::NativeSessionRestore };
        String restore_failure_message {};
        bool scales_frames_to_fit { false };
        bool is_extension_popup { false };
        Optional<u64> extension_sidebar_window {};
    };

    explicit View(InitialState);
    virtual ~View() override;

    ErrorOr<void> initialize(Optional<WebView::CanonicalTraversable&>);
    InitialState initial_state_for_related_view() const;

    bool start_pairing_navigation(u64 request_id, Web::HTML::CrossProcessId, URL::URL);
    Web::HTML::CrossProcessId pairing_document() const;
    virtual void did_pairing_page(WebView::WebContentPage&, u64 request_id, Web::HTML::CrossProcessId, String) override;
    ViewState current_state() const;
    virtual Optional<WebView::LogicalTabIdentity> logical_tab_identity() const override { return m_logical_tab_identity; }
    virtual Optional<WebView::SessionWindowId> logical_window_id() const override { return m_logical_window_id; }
    bool bind_logical_tab_identity(WebView::LogicalTabIdentity const&, WebView::SessionWindowId, WebView::TabRestoreDisposition, String restore_failure_message = {});
    bool update_logical_tab_window(WebView::LogicalTabIdentity const&, WebView::SessionWindowId expected_window_id, WebView::SessionWindowId new_window_id);
    WebView::TabRestoreDisposition tab_restore_disposition() const { return m_tab_restore_disposition; }
    void set_tab_restore_disposition(WebView::TabRestoreDisposition, String restore_failure_message);
    void set_candidate_wake_retry_ready(bool);
    void start_native_node_picker(u64 generation);
    void stop_native_node_picker(u64 generation);
    void cancel_native_node_capture(u64 generation);
    void capture_native_node_screenshot(u64 generation, Web::UniqueNodeID);
    void set_initial_session_storage(NonnullOwnPtr<WebView::StorageJar> storage) { m_initial_session_storage = move(storage); }
    void set_hibernation_status(Optional<u64> operation_nonce, HibernationStatus, String message = {});
    bool allows_session_storage_mutation() const { return m_hibernation_status == HibernationStatus::Idle && m_tab_restore_disposition != WebView::TabRestoreDisposition::FailedClosed && !m_candidate_wake_retry_ready; }

    // Tells the UI where the view has changed, which it must hear of before anything that makes it look.
    void push_state_to_ui();

    Gfx::IntSize screen_size() const;

    void set_viewport(Web::DevicePixelSize, double device_pixel_ratio);
    void set_system_theme(Core::AnonymousBuffer);
    void set_screen_rects(ScreenRects);
    void did_install_backing_stores_in_ui();

    // Whether the view is that of a tab, rather than of a window that is part of one.
    bool is_tab() const { return m_is_tab; }

    using ViewImplementation::rect_fitting_frame;
    using ViewImplementation::set_page_background_color_to_system_canvas;

private:
    // ^WebView::ViewImplementation
    virtual void prepare_page_for_navigable(WebView::WebContentPage&) override;
    virtual Core::AnonymousBuffer system_theme() override { return m_system_theme; }
    virtual Optional<ScreenRects> screen_rects() const override { return m_screen_rects; }
    virtual void update_zoom() override;
    virtual void did_change_state() override { push_state_to_ui(); }
    virtual void did_unregister_view_id() override;
    virtual bool supports_discarding() const override { return m_is_tab; }
    virtual void did_request_discard(u64 generation) override;
    virtual Web::DevicePixelSize viewport_size() const override { return m_viewport_size; }
    virtual Gfx::IntPoint to_content_position(Gfx::IntPoint widget_position) const override { return widget_position; }
    virtual Gfx::IntPoint to_widget_position(Gfx::IntPoint content_position) const override { return content_position; }
    virtual void did_request_context_menu(WebView::ContextMenuRequest) override;
    virtual bool should_begin_navigation(Web::HTML::PreparedNavigationDescriptor&, WebView::WebContentPage::NavigationInitiator&, WebView::ShowPendingURL show_pending_url) override;
    virtual void did_make_link_to_highlight(Optional<URL::URL>) override;
    virtual void did_change_session_history(WebView::SessionHistorySnapshot const&, URL::URL const&) override;
    virtual void did_visit_page(URL::URL const&, Optional<String> const& title, WebView::HistoryVisitTransition) override;
    virtual void did_change_visited_page_title(URL::URL const&, String const&) override;
    virtual void read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)>) const override;
    virtual void did_accept_presented_backing_store(i32 bitmap_id, Gfx::IntRect damage_rect) override;
    // NB: The UI hands a backing store back, once it no longer shows what is in it.
    virtual void release_backing_store(i32) override { }
    virtual void did_change_how_page_host_shows_view() override;
    virtual void did_present_frame_in_remote_layer(Gfx::IntSize, double device_pixel_ratio) override;

    void forward_callbacks_to_ui(bool is_tab);

    Core::AnonymousBuffer m_system_theme;
    Optional<ScreenRects> m_screen_rects;
    Web::DevicePixelSize m_viewport_size;
    bool m_websites_prefer_dark { false };
    Optional<WebView::LogicalTabIdentity> m_logical_tab_identity;
    Optional<WebView::SessionWindowId> m_logical_window_id;
    bool m_requires_logical_tab_identity_binding { false };
    struct PendingNavigation {
        Web::HTML::PreparedNavigationDescriptor descriptor;
        WebView::WebContentPage::NavigationInitiator source;
        WebView::BlobURLHandle blob_url;
        WebView::ShowPendingURL show_pending_url;
    };
    Optional<PendingNavigation> m_navigation_waiting_for_logical_identity;
    WebView::TabRestoreDisposition m_tab_restore_disposition { WebView::TabRestoreDisposition::NativeSessionRestore };
    String m_restore_failure_message;
    Optional<NonnullOwnPtr<WebView::StorageJar>> m_initial_session_storage;
    Optional<u64> m_hibernation_operation_nonce;
    HibernationStatus m_hibernation_status { HibernationStatus::Idle };
    String m_hibernation_status_message;
    bool m_candidate_wake_retry_ready { false };
    u64 m_native_node_capture_generation { 0 };
    bool m_is_tab { true };
    Optional<Utf16String> m_loading_navigation_id;
    IPC::ReplyScope m_replies;
    IPC::ReplyScope m_dialog_replies;
    IPC::ReplyScope m_file_picker_replies;
    IPC::ReplyScope m_date_picker_replies;
    IPC::ReplyScope m_permission_replies;
    IPC::ReplyScope m_authentication_reply;
    IPC::ReplyScope m_display_capture_choice;
    IPC::ReplyScope m_paste_confirmation;
    IPC::ReplyScope m_select_dropdown;
    IPC::ReplyScope m_security_key_prompt;
};

}
