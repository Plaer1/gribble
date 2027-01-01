/*
 * Copyright (c) 2022, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022, Matthew Costa <ucosty@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/String.h>
#include <AK/Variant.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibCompositing/Types.h>
#include <LibWakeLock/DisplaySleepInhibitor.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebCommon/Page/ScreenWakeLockState.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/Settings.h>
#include <LibWebView/SingleWordHostLookup.h>
#include <LibWebView/TabPerformanceStats.h>
#include <UI/Qt/FindInPageWidget.h>
#include <UI/Qt/GestureInputFilter.h>
#include <UI/Qt/LocationEdit.h>
#include <UI/Qt/NotificationBar.h>
#include <UI/Qt/PageDialogs.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/WebContentView.h>

#include <QBoxLayout>
#include <QElapsedTimer>
#include <QLabel>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QToolButton>
#include <QWidget>

class QAction;
class QTimer;
class QVariantAnimation;

namespace Ladybird {

class ZoomHud;
class BookmarkPopover;
class BrowserWindow;
class BrowserCommandDispatcher;
enum class ChromeIcon;
class MessagePopover;
class PagePrompts;

class HyperlinkLabel final : public QLabel {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit HyperlinkLabel(QWidget* parent = nullptr)
        : QLabel(parent, Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint | Qt::WindowTransparentForInput)
    {
        setAttribute(Qt::WA_ShowWithoutActivating);
    }
};

// What a tab that waits to load shows until it loads, such as a restored tab, or one of many tabs that the user opened
// in the background: It has no view, and so no WebContent process, until then.
struct DeferredTab {
    // NB: A tab that the user just opened has no ID yet, as the window registers the tab with the session store.
    Optional<SessionTabId> session_tab_id;
    URL::URL url;
    QString title;
    QIcon favicon;
    // The history of a discarded tab, which it restores once it is selected, and the state the Hub keeps for it.
    Optional<WebView::SessionHistorySnapshot> history {};
    Optional<u64> discarded_tab_state_id {};
    bool allow_scripts_to_close { false };
    // A tab that the user just opened has no history yet, so it goes to its URL, or starts the navigation that opened
    // it, instead.
    Variant<Empty, URL::URL, TabNavigation> first_load {};
};

class Popover;
class SiteSettingsPopover;
class SiteCustomizationsPopover;
class Tab final
    : public QWidget
    , public WebView::SettingsObserver {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    Tab(BrowserWindow* window, Optional<u64> hub_view_id = {}, Optional<SessionTabId> session_tab_id = {});
    Tab(BrowserWindow* window, DeferredTab);
    virtual ~Tab() override;

    WebContentView& view()
    {
        VERIFY(m_view);
        return *m_view;
    }
    WebContentView const& view() const
    {
        VERIFY(m_view);
        return *m_view;
    }

    bool is_loaded() const { return m_view != nullptr; }
    WebContentView& detach_view_for_tile(QWidget* parent);
    void restore_view_from_tile();
    bool is_pointer_over_link() const { return !m_hover_text.isEmpty(); }
    // Builds the tab's view and toolbar, and restores its history, if it hasn't loaded yet.
    void ensure_loaded();
    void restore_native_session_history(Optional<WebView::SessionHistorySnapshot>, URL::URL const& fallback_url);

    URL::URL url() const;

    // The Hub keeps a discarded tab's state under the ID of its last view.
    Optional<u64> last_view_id() const { return is_loaded() ? Optional<u64> { view().view_id() } : m_deferred_tab->discarded_tab_state_id; }

    Optional<SessionTabId> session_tab_id() const;
    void set_session_tab_id(SessionTabId);
    void clear_session_tab_id();
    WebView::SessionTabId logical_tab_id() const { return m_session_tab_id.value_or(0); }
    void set_logical_tab_id(WebView::SessionTabId id) { m_session_tab_id = id; }

    // A page that has never had a real size must be sized while hidden, so that it doesn't load into Qt's placeholder
    // geometry. Once it has had one, it keeps its size while hidden and takes the window's when it is shown again.
    bool has_had_real_size() const { return m_has_had_real_size; }
    void did_get_real_size() { m_has_had_real_size = true; }

    void navigate(URL::URL const&);
    Optional<URL::URL> pending_initial_get_for_hibernation() const;

    void open_file();

    void show_find_in_page();
    void find_previous();
    void find_next();

    enum class CloseDecision {
        Approved,
        Refused,
        Interrupted,
    };
    // With a callback, the caller receives the close decision and removes the tab on approval.
    void request_close(Function<void(Tab&, CloseDecision)> on_decision = {});
    void clear_close_decision_callback()
    {
        ++m_close_generation;
        m_on_close_decision = {};
    }
    bool has_pending_close_request() const;
    void request_window_close_preflight(Function<void(bool)> on_complete, bool allow_background_prompt = false);
    bool is_window_close_preflight_current() const;
    void cancel_window_close_preflight();
    Function<void()> prepare_for_window_close();

    QIcon favicon() const;
    QIcon favicon_on_panel() const;
    QIcon tab_icon() const;
    bool is_loading() const { return m_is_loading; }
    // Whether the page being loaded has yet to respond.
    bool is_waiting_for_response() const { return m_is_loading && m_is_waiting_for_response; }
    // How strongly the tab's loading ring shows: fully while the tab loads, then fading out once it has loaded.
    qreal loading_ring_opacity() const;
    // How far the favicon has shrunk to sit inside the loading ring: it shrinks as the tab starts loading, and grows back
    // as the ring fades out. The favicon of a tab that isn't loaded sits shrunk inside its dashed ring.
    qreal loading_favicon_shrink() const;
    // A newly opened background tab or a background tab with a post-load title change has news until selected.
    bool needs_attention() const { return m_needs_attention; }
    void mark_unread();
    void clear_attention() { m_needs_attention = false; }
    void set_needs_attention(bool needs_attention) { m_needs_attention = needs_attention; }
    QString title() const;
    QString document_title() const { return m_title; }
    void set_display_title_override(Optional<String>);

    QMenu* context_menu() const { return m_context_menu; }

    LocationEdit& location_edit() { return *m_location_edit; }
    WebView::TabPerformanceStats const& performance_stats() const { return m_performance_stats; }
    Optional<Compositing::CompositorLayersDescription> const& compositor_layers() const { return m_compositor_layers; }

    void set_window(BrowserWindow&);
    void update_hover_label();

    void enter_report_review(Tab* tab_to_activate_on_close, Optional<QString> title = {});
    bool is_in_report_review() const { return m_report_review_navigation_listener.has_value(); }
    // Whether the UI lets the tab be discarded, as a tab that reviews a report would lose the report, which only its page
    // holds, and one with an unfinished edit of its address would lose the edit.
    bool may_be_discarded() const
    {
        return is_loaded() && !m_is_pinned && !has_pending_close_request() && !m_page_dialogs->is_asking_user_to_leave()
            && !is_in_report_review() && !location_edit_with_parked_editing() && m_session_tab_id.has_value();
    }
    // Another tab stands in for one that was discarded, and takes its place wherever this tab refers to it.
    void did_replace_tab(Tab const& old_tab, Tab& new_tab);

    bool is_pinned() const { return m_is_pinned; }
    bool can_be_pinned() const;
    // BrowserWindow pins and unpins tabs, since it keeps each window's pinned tabs at the start of its strip.
    void set_pinned(bool);

    // Activity facts that protect a background page from hibernation. They are conservative: input typed into an
    // editable field or a granted/pending permission holds until the next top-level navigation.
    bool has_unsaved_user_input() const { return m_has_unsaved_user_input; }
    bool has_capture_permission_activity() const;
    bool has_open_dialog() const;
    void set_hibernation_fenced(bool);

    void rewind_to_first_page_of_site();
    void fast_forward_to_next_page();

    bool url_is_hidden() const { return m_location_edit->url_is_hidden(); }
    void set_url_is_hidden(bool url_is_hidden) { m_location_edit->set_url_is_hidden(url_is_hidden); }

public:
    enum class FocusRingTransition : u8 {
        FadeIn,
        Immediate,
    };
    void show_private_session_popover();
    void show_site_settings_popover(QWidget* anchor = nullptr);
    void show_site_customizations_popover(QWidget* anchor = nullptr, bool emphasize_styles = false);
    void update_site_customizations_activity_button();
    void refresh_site_settings_popover();
    void show_translation_menu();
    void show_bookmark_popover();
    void close_popovers();

public slots:
    void focus_location_editor(FocusRingTransition = FocusRingTransition::FadeIn);
    void park_location_editing();
    LocationEdit* location_edit_with_parked_editing() const { return is_loaded() && m_location_edit->has_parked_editing_session() ? m_location_edit : nullptr; }

signals:
    void url_changed();
    void title_changed(int id, QString const&);
    void favicon_changed(int id, QIcon const&);
    void audio_state_changed(int id);
    void capture_in_use_changed();
    void loading_changed();
    void performance_stats_changed();
    void content_blocking_changed();
    void loaded();

private:
    friend class BackgroundTabLoader;
    friend class BrowserCommandDispatcher;

    void create_tab_shell();
    void create_tab_context_menu();
    void initialize(Optional<u64> hub_view_id);
    FindInPageWidget& ensure_find_in_page();

    void did_start_user_navigation();
    void dismiss_location_bar_notification();
    void show_location_bar_notification(QString const&, Vector<NotificationBar::Button>, Function<void()> on_link = {});
    void show_host_suggestion(URL::URL const&);
    void show_location_bar_error(QString const&);
    void location_edit_return_pressed(String input, WebView::OmniboxDestination);
    virtual void resizeEvent(QResizeEvent*) override;
    virtual void hideEvent(QHideEvent*) override;
    virtual void showEvent(QShowEvent*) override;
    virtual bool event(QEvent*) override;
    virtual bool eventFilter(QObject*, QEvent*) override;

    virtual void tab_settings_changed() override;
    virtual void gesture_settings_changed() override;
    virtual void mouse_settings_changed() override;
    virtual void config_variable_changed(WebView::ConfigVariableID) override;

    void show_content_blocking_popover();
    void show_force_dark_popover();
    void show_zoom_popover(QAction& zoom_level);
    void show_zoom_hud();
    void describe_display_sharing();
    void show_display_sharing_menu();

    void update_chrome_style();
    void update_tab_title();
    void leave_report_review();
    void position_private_session_popover();
    QWidget& site_settings_anchor() const;
    void hide_hover_label();
    // The user sees the address of the page while answering what the browser asks for it.
    void leave_fullscreen_to_ask_user();
    bool hover_text_belongs_on_right(QPoint pointer) const;
    QImage render_hover_text(QString const&) const;
    void set_loading(bool);
    void update_tab_icon();
    int tab_index();
    void set_screen_wake_lock_state(Web::ScreenWakeLockState);

    QPointer<MessagePopover> m_private_session_popover;
    QPointer<SiteSettingsPopover> m_site_settings_popover;
    QPointer<SiteCustomizationsPopover> m_site_customizations_popover;
    QPointer<QWidget> m_site_settings_popover_anchor;
    // The site the open popover shows, which its changes apply to whatever the tab shows by then.
    Optional<URL::Origin> m_site_settings_popover_origin;
    String m_site_settings_popover_url;
    u64 m_site_customization_request_id { 0 };
    u64 m_site_activity_revision { 0 };
    u32 m_executed_script_count { 0 };
    u32 m_active_style_count { 0 };
    bool m_site_activity_complete { false };
    String m_site_customizations_popover_url;
    QTimer* m_content_blocking_update_timer { nullptr };
    QPointer<Popover> m_zoom_popover;
    QPointer<QMenu> m_translation_menu;
    QPointer<QMenu> m_display_sharing_menu;
    QPointer<BookmarkPopover> m_bookmark_popover;
    QPointer<Tab> m_tab_to_activate_on_close;
    QPointer<LocationEdit> m_location_edit;
    WebContentView* m_view { nullptr };
    QPointer<PageHost> m_page_host_before_tiling;
    struct SingleWordSearch {
        URL::URL search_url;
        String input;
    };
    Optional<SingleWordSearch> m_single_word_search;
    WebView::SingleWordHostLookup m_host_lookup;
    NotificationBar* m_location_bar_notification { nullptr };
    FindInPageWidget* m_find_in_page { nullptr };
    Optional<WakeLock::DisplaySleepInhibitor> m_screen_display_sleep_inhibitor;
    BrowserWindow* m_window { nullptr };
    QString m_title;
    Optional<QString> m_fixed_title;
    Optional<String> m_display_title_override;
    Optional<u64> m_report_review_navigation_listener;
    bool m_has_loaded_report_review_page { false };
    HyperlinkLabel* m_hover_label { nullptr };
    // The address of the hovered link, which shows over the bottom corner of the page that the pointer is not over.
    QString m_hover_text;
    bool m_hover_text_is_on_right { false };
    // Whether the view stacks the hover text above the page itself, in place of the hover label.
    bool m_hover_text_is_over_page { false };
    QIcon m_favicon;
    bool m_has_started_first_load { false };
    bool m_checking_initial_document { false };
    bool m_is_loading { false };
    Optional<URL::URL> m_initial_get_url;
    bool m_needs_attention { false };
    bool m_is_waiting_for_response { false };
    // A tab that was not loaded keeps its favicon shrunk until its first load ends, as the loading ring takes the place
    // of the dashed ring.
    bool m_favicon_shrunk_until_loaded { false };
    QElapsedTimer m_load_started_clock;
    QElapsedTimer m_load_finished_clock;
    bool m_has_had_real_size { false };
    bool m_is_updating_chrome_style { false };

    QMenu* m_context_menu { nullptr };
    QMenu* m_select_dropdown { nullptr };

    QAction* m_navigate_back_action { nullptr };
    QAction* m_navigate_forward_action { nullptr };
    QAction* m_reload_action { nullptr };
    QAction* m_reload_bypassing_cache_action { nullptr };
    QAction* m_stop_action { nullptr };
    void update_gesture_input_filter();
    void connect_radial_tab_change();
    QPointer<class ContentBlockingPopover> m_content_blocking_popover;
    QPointer<class ForceDarkPopover> m_force_dark_popover;
    QTimer* m_site_customization_refresh_timer { nullptr };
    ZoomHud* m_zoom_hud { nullptr };
    GestureInputFilter* m_gesture_input_filter { nullptr };
    QMetaObject::Connection m_radial_tab_change_connection;
    Optional<URL::URL> m_gesture_hovered_link;
    QAction* m_pin_tab_action { nullptr };
    WebView::TabPerformanceStats m_performance_stats;
    Optional<Compositing::CompositorLayersDescription> m_compositor_layers;

    PageDialogs* m_page_dialogs { nullptr };
    OwnPtr<PagePrompts> m_page_prompts;

    bool m_has_unsaved_user_input { false };
    Function<void(Tab&, CloseDecision)> m_on_close_decision;
    u64 m_close_generation { 0 };
    bool m_window_is_closing { false };
    bool m_is_pinned { false };
    bool m_hibernation_fenced { false };

    Optional<SessionTabId> m_session_tab_id;
    Optional<DeferredTab> m_deferred_tab;
};

}
