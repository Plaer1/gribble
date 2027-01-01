/*
 * Copyright (c) 2022, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2023, Linus Groh <linusg@serenityos.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/Array.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/Optional.h>
#include <AK/ScopeGuard.h>
#include <AK/kmalloc.h>
#include <Hub/HubClientEndpoint.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/ActivateTab.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Forward.h>
#include <LibWebView/Settings.h>
#include <LibWebView/SessionIds.h>
#include <LibWebView/TabHibernationPolicy.h>
#include <UI/Qt/FullscreenDebounce.h>
#include <UI/Qt/HubWindow.h>
#include <UI/Qt/MacWindow.h>
#include <UI/Qt/PageCard.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/BookmarkStackPlan.h>
#include <UI/Qt/BrowserImport.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/TabBar.h>
#include <UI/Qt/WindowCloseCoordinator.h>
#include <UI/Qt/WindowScreenObserver.h>

#include <QMainWindow>
#include <QPushButton>

class QShortcut;
class QIcon;
class QFrame;
class QLabel;
class QListWidget;
class QMenu;
class QMenuBar;
class QPropertyAnimation;
class QTimer;
class QToolButton;
class QWidget;
class QWindow;

namespace Ladybird {

class AlbumCoverSwitcher;
class ExtensionSidePanel;
class MenuZoomRow;

class Tab;
class Application;
class LadybirdButton;
class WebContentView;
class BrowserWindow;
class LocationEdit;
class TabStripAddressEditor;
class TabStripView;
class BrowserCommandDispatcher;
class RadialHoldTimer;
class RadialMenuWidget;
class DevToolsBanner;

// Whether a press of the left button at the position, on the widget itself, moves the widget's window.
bool left_press_moves_window(QWidget const&, QPoint);

// A toast at the top of the page that says which site went full screen or has control of the pointer, and how to take
// it back.
class ExclusiveAccessToast : public QPushButton {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    enum class Notice : u8 {
        Fullscreen,
        PointerLock,
        FullscreenAndPointerLock,
    };

    ExclusiveAccessToast(QWidget* parent = nullptr);
    ~ExclusiveAccessToast() override = default;
    // Shows the toast at the top of the anchor, or of the window.
    void animate_show(QWidget const* anchor = nullptr);
    // The site that the toast names, and what it has.
    void set_notice(QString host, Notice);
    Notice notice() const { return m_notice; }

    virtual QSize sizeHint() const override;

private:
    virtual void paintEvent(QPaintEvent*) override;
    QString message() const;
    QString action() const;

    QString m_host;
    Notice m_notice { Notice::Fullscreen };
    QPropertyAnimation* m_widget_animation;
    QTimer* m_hide_timer { nullptr };
};

// Handles Qt UI state related to when Ladybird has entered fullscreen,
// like displaying an exit button, listening for escape key presses and so on
class FullscreenMode : public QObject {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr int button_animation_time() { return 750; }
    explicit FullscreenMode(BrowserWindow* window, ExclusiveAccessToast* toast);

    enum class ExitInitiatedBy {
        UI,
        WebContent,
    };

    // A page asking to leave names its tab, so a tab that already lost fullscreen can't end another tab's.
    void exit(ExitInitiatedBy, Tab const* requesting_tab = nullptr);
    void enter(Tab* tab);
    // Called after a window change event that has identifed the current window state to be fullscreen. Tells the tab
    // that asked for fullscreen that it has it.
    void entered_fullscreen();
    bool is_api_fullscreen() const;
    // The host that the toast names for the page that went full screen.
    QString host() const;
    // The toast's notice for full screen, and for the pointer lock if the page has the pointer locked too.
    void update_toast_notice();
    void tab_destroyed(Tab*);
signals:
    void on_exit_fullscreen();

protected:
    // FullscreenMode's eventFilter is responsible for things that need to happen when a document
    // is in "fullscreen API fullscreen", like exiting when pushing escape, showing the exit button
    virtual bool eventFilter(QObject* obj, QEvent* event) override;

private:
    // Called when in fullscreen. Displays exit fullscreen button if mouse comes close to the top of the screen.
    void maybe_animate_show_exit_button(QPointF pos);
    BrowserWindow* m_window;
    ExclusiveAccessToast* m_toast;
    // Never access this directly. First check m_window->tab_index(m_fullscreen_tab) != -1, to verify it's liveness.
    QPointer<Tab> m_fullscreen_tab;
    FullscreenDebounce m_debounce;
};

class BrowserWindow
    : public QMainWindow
    , public WebView::SettingsObserver
    , public HubWindow {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    enum class IsPopupWindow {
        No,
        Yes,
    };
    class TabLocation {
        friend class BrowserWindow;

    private:
        enum class Kind {
            End,
            RootRow,
            AfterCurrentTab,
            AfterTab,
            AfterRelatedTab,
            AtIndex,
            RelatedTab,
        };

    public:
        static TabLocation end() { return { Kind::End, nullptr }; }
        static TabLocation root_row() { return { Kind::RootRow, nullptr }; }
        static TabLocation after_current_tab() { return { Kind::AfterCurrentTab, nullptr }; }
        static TabLocation after_tab(Tab& tab) { return { Kind::AfterTab, &tab }; }
        static TabLocation after_related_tab(WebView::SessionTabId id) { return { Kind::AfterRelatedTab, nullptr, 0, id }; }
        static TabLocation at_index(int index) { return { Kind::AtIndex, nullptr, index }; }
        static TabLocation related_to(WebView::SessionTabId id) { return { Kind::RelatedTab, nullptr, 0, id }; }

    private:
        Kind kind() const { return m_kind; }
        Tab* tab() const { return m_tab; }
        int index() const { return m_index; }
        Optional<WebView::SessionTabId> related_tab_id() const { return m_related_tab_id; }

        TabLocation(Kind kind, Tab* tab, int index = 0, Optional<WebView::SessionTabId> related_tab_id = {})
            : m_kind(kind)
            , m_tab(tab)
            , m_index(index)
            , m_related_tab_id(related_tab_id)
        {
        }

        Kind m_kind;
        Tab* m_tab { nullptr };
        int m_index { 0 };
        Optional<WebView::SessionTabId> m_related_tab_id;
    };

    BrowserWindow(Vector<URL::URL> const& initial_urls, IsPopupWindow is_popup_window = IsPopupWindow::No, WebView::IsPrivate = WebView::IsPrivate::No, Optional<u64> hub_view_id = {}, Optional<SessionWindowId> restored_session_window_id = {});
    virtual ~BrowserWindow() override;

    WebContentView& view() const { return m_current_tab->view(); }
    WebView::IsPrivate is_private() const { return m_is_private; }
    SessionStore& session() const;
    QIcon favicon_for_unloaded_tab(URL::URL const&, Optional<WebView::HistoryEntry> const&) const;
    Optional<SessionWindowId> session_window_id() const { return m_session_window_id; }
    Tab* try_create_new_tab(Web::HTML::ActivateTab, TabLocation);
    Tab* try_new_tab_from_url(URL::URL const&, Web::HTML::ActivateTab, TabLocation);
    Optional<WebView::HistoryEntry> history_entry_for_url(URL::URL const&) const;
    bool activate_local_tab_suggestion(WebView::LocalTabSuggestionTarget const&);

    int tab_count() const { return static_cast<int>(m_tabs_container->count()); }
    int tab_index(Tab*);
    Tab* tab_at(int index) const;
    URL::URL logical_tab_url_at(int index) const;
    String logical_tab_title_at(int index) const;
    bool logical_tab_is_pinned_at(int index) const;
    ExtensionSidePanel* extension_side_panel(u64 view_id) const { return m_extension_side_panels.get(view_id).value_or(nullptr); }
    ExtensionSidePanel& open_extension_side_panel(Optional<u64> hub_view_id, String extension_id);
    static QList<QKeySequence> window_shortcuts();
    void update_extension_shortcuts();
    void activate_extension_command(String const&);
    void update_extension_side_panel_header();
    void set_extension_side_panel_visible(ExtensionSidePanel&, bool);
    void close_extension_side_panel(ExtensionSidePanel&);
    TabWidget& tab_widget() const { return *m_tabs_container; }
    WindowToolbar& toolbar() const { return m_tabs_container->toolbar(); }
    QMenuBar& application_menu_bar() const { return *m_application_menu_bar; }
    BookmarksBar& bookmarks_bar() const { return m_tabs_container->bookmarks_bar(); }
    // Closes a tab that isn't worth reopening, such as an empty tab that other tabs took the place of.
    void close_tab_without_keeping_it(int index);

    enum class TabsToClose {
        Other,
        Following,
    };
    void request_to_close_tabs(Tab& reference_tab, TabsToClose);
    void discard_tab(Tab&, u64 generation);
    // If the user may unload the tab, the views of the other tabs unloaded along with it.
    Optional<Vector<u64>> other_tabs_to_unload_with(Tab&);
    void unload_tab(Tab&);

    // Pinned tabs always fill the start of the strip: indices [0, pinned_tab_count()).
    int pinned_tab_count() const;
    // The tab joins the end of the pinned group, or the place in it that pinned_index gives.
    void pin_tab(Tab&, Optional<int> pinned_index = {});
    // The tab joins the start of the unpinned group.
    void unpin_tab(Tab&);
    void activate_first_unpinned_tab();

    Tab& create_new_tab(Web::HTML::ActivateTab activate_tab, TabLocation, Optional<SessionStore::ReopenedTab> = {});
    // A tab opened in the background waits to load until it's selected, or until the background tab loader gets to it.
    Tab& create_deferred_tab(Variant<URL::URL, TabNavigation> first_load, TabLocation);
    Tab* try_create_deferred_tab(Variant<URL::URL, TabNavigation> first_load, TabLocation, Optional<WebView::SessionHistorySnapshot> history = {});
    void duplicate_tab_at(int index);
    void open_bookmark_folder_as_stack(String const& folder_id, BookmarkStackPlan::OpenMode);
    ErrorOr<void> open_bookmark_folder_as_stack_from_dashboard(WebView::LogicalTabIdentity const& expected_owner, String const& folder_id, bool foreground);
    void duplicate_tab(Tab&, Web::HTML::ActivateTab = Web::HTML::ActivateTab::Yes, Optional<i32> history_step = {});
    void open_history_entry_in_new_tab(Tab&, int delta, Web::HTML::ActivateTab);
    void update_tab_audio_button(Tab&);
    // Opens a window's restored tabs, keeping the session rows the store re-adopted for them.
    void restore_tabs(Vector<RestoredSessionTab> const&, i64 active_tab_index);
    Tab* current_tab() const { return m_current_tab; }
    Vector<u64> loaded_download_view_ids() const;

    enum class PageCardSlot : u8 {
        RestoreSession,
        RebuildNeeded,
    };
    void show_page_card(PageCardSlot, QString const& title, QString const& text, Vector<PageCard::Button>);
    void reposition_page_cards();
    Tab* activate_tab_with_url(URL::URL const&, URL::ExcludeFragment);
    virtual void request_window_close(Function<void(bool closed)> on_complete) override;
    virtual void request_close_preflight(Function<void(bool approved)> on_complete) override;
    // Brings the window forward for a page's beforeunload prompt during an application-wide close check.
    void show_tab_for_close_prompt(Tab&);
    // The tab showing this view, if it's one of this window's.
    Tab* tab_for_view(RemoteView const&) const;
    Tab& create_new_tab(Web::HTML::ActivateTab, Optional<u64> hub_view_id, TabLocation = TabLocation::end());
    virtual bool is_window_close_approved() const override;
    bool is_deciding_on_downloads() const { return m_is_deciding_on_downloads; }
    void report_activation_to_session_store();
    virtual void cancel_window_close_preflight() override;
    void on_tab_load_start(Tab&);
    void on_tab_navigated_by_user(Tab&);
    FullscreenMode& fullscreen_mode();
    void did_change_pointer_lock(Tab&);
    // The host of the page of the current tab that has the pointer locked, if one has.
    Optional<QString> pointer_lock_host() const;

    LadybirdButton& ladybird_button() const { return m_tabs_container->ladybird_button(); }
    static bool has_chrome_in_titlebar();
    void window_control_buttons_changed();

    void show_window_context_menu(QPoint global_position);
    bool try_execute_chrome_radial_context_menu(QMenu&, QPoint global_position, QWidget* source = nullptr, QAction** selected_action = nullptr, bool stack_local_menu = false);

    template<typename Callback>
    void for_each_tab(Callback&& callback)
    {
        for (int i = 0; i < tab_count(); ++i) {
            // A tab that hasn't loaded has no view or toolbar to update, and it picks up the window's toolbar and
            // tab-bar state when it loads.
            if (auto* tab = tab_at(i); tab && tab->is_loaded())
                callback(*tab);
        }
    }

    void update_tabs_display();
    bool is_sidebar_expanded() const { return m_sidebar_expanded; }
    void toggle_sidebar();

    void rebuild_bookmarks_menu();
    void on_devtools_enabled();
    void on_devtools_disabled();
    enum class DetachedWindowFollowsPointer : bool {
        No,
        Yes,
    };
    BrowserWindow& detach_tab_to_new_window(int index, QPoint global_position, DetachedWindowFollowsPointer = DetachedWindowFollowsPointer::No);
    void move_tab_to_window(int index, BrowserWindow& target_window, int target_index, Web::HTML::ActivateTab = Web::HTML::ActivateTab::Yes);
    void move_root_stack_to_window(WebView::StackId, BrowserWindow& target_window);

    // A download that failed marks the downloads button until the downloads are looked at.
    void set_failed_download_count(size_t);
    void acknowledge_failed_downloads();
    bool has_unseen_failed_downloads() const { return m_failed_download_count > m_acknowledged_failed_download_count; }

    double refresh_rate() const { return m_screen_observer->refresh_rate(); }
    Optional<u64> display_id() const { return m_screen_observer->display_id(); }
    Optional<float> high_dynamic_range_headroom() const { return m_screen_observer->high_dynamic_range_headroom(); }


    // Returns the rect made no larger than the bounds, and moved to be inside them.
    static QRect rect_fitted_into(QRect, QRect const& bounds);
    void place_popup_window(Web::HTML::WebViewHints const&, QScreen const& opener_screen);
    bool close_tab_for_extension(int index);
    // Opens the window that a page asked for with window.open(), for the view of the page in it.
    static BrowserWindow& open_popup_window(Web::HTML::WebViewHints const&, WebView::IsPrivate, u64 hub_view_id, QScreen const& opener_screen);

    // Hibernation releases a background page's WebContent host while its logical tab keeps its title, URL, favicon and
    // committed history; activating the tab restores that history into one new host.
    enum class HibernationRequest : u8 {
        Manual,
        Automatic,
    };
    enum class TabReleaseOutcome : u8 {
        Released,
        Refused,
        Failed,
    };
    enum class TabCloseKind : u8 {
        User,
        Page,
        Internal,
        Extension,
    };
    struct HibernationBatchResult {
        struct Issue {
            WebView::SessionTabId tab_id { 0 };
            QString title;
            String details;
            bool requires_persistent_status { false };
        };
        size_t hibernated { 0 };
        size_t already_asleep { 0 };
        Vector<Issue> issues;
    };
    WebView::TabHibernationPolicy::Reason hibernate_tab(WebView::SessionTabId, HibernationRequest);
    void hibernate_tabs(Vector<WebView::SessionTabId> const&, HibernationRequest);
    WebView::TabHibernationPolicy::Reason hibernation_eligibility(WebView::SessionTabId, HibernationRequest) const;
    // Hibernates every eligible live tab in this window except the current one, and reports what was kept awake.
    void hibernate_background_tabs();

public slots:
    void tab_title_changed(int index, QString const&);
    void tab_favicon_changed(int index, QIcon const& icon);
    void tab_audio_state_changed(int index);
    Tab& new_tab_from_url(URL::URL const&, Web::HTML::ActivateTab, TabLocation);
    void open_new_tab(TabLocation = TabLocation::end(), bool allow_scripts_to_close = false);
    QAction* open_customizations_action() const { return m_open_customizations_action; }
    void activate_tab(int index);
    bool activate_logical_tab(WebView::SessionTabId);
    bool definitely_close_tab(int index, TabCloseKind = TabCloseKind::User);
    void move_tab(int old_index, int new_index);
    void request_to_close_tab(int index);
    void request_to_close_current_tab();
    void edit_tab_address(WebView::SessionTabId);
    void rename_tab(WebView::SessionTabId);
    // Inline stack-name editor on the stack header (Enter / click-out commits, Escape cancels).
    void start_stack_name_edit(WebView::StackId);
    void commit_stack_name_edit();
    void cancel_stack_name_edit();
    void cancel_inline_tab_address_editor(Optional<WebView::SessionTabId>);
    void open_next_tab();
    void open_previous_tab();
    void show_all_tabs();
    void show_magic_box();
    void move_focus_between_chrome_and_page();
    void open_file();
    void show_find_in_page();
    void enter_fullscreen();
    void exit_fullscreen();

public:
    enum class HostStackGrouping : u8 {
        // Exact host of the right-clicked tab (no subdomains).
        ThisHost,
        // Host + first path folder of the right-clicked tab.
        HostAndFolder,
        // Host + two path folders of the right-clicked tab.
        HostAndTwoFolders,
        // This registrable domain and its subdomains (*.example.com/*).
        DomainWildcard,
    };
    // Stacks free tabs whose URL matches the right-clicked tab under `grouping`.
    ErrorOr<size_t> stack_tabs_matching_context(WebView::SessionTabId context_tab, HostStackGrouping grouping);
    // Groups unpinned siblings of the right-clicked tab by exact host.
    ErrorOr<size_t> stack_tabs_by_host(WebView::SessionTabId context_tab);
    // Holds the reports of the window back while one action makes several changes to its tabs, such as an insertion and
    // a selection, and sends one report of all of them as the guard goes, so that the Hub never sees the steps between.
    [[nodiscard]] auto batch_reports_to_hub()
    {
        ++m_hub_report_batch_depth;
        return ScopeGuard([this] {
            if (--m_hub_report_batch_depth == 0 && m_hub_report_is_held_back) {
                m_hub_report_is_held_back = false;
                report_window_to_hub(exchange(m_held_back_moved_view_id, {}));
            }
        });
    }

private:
    void update_pointer_lock_toast();
    friend class Application;
    friend class Tab;
    friend class TabBar;
    friend class BrowserWindowTabTestHarness;
    friend class BackgroundTabLoader;
    friend class BrowserCommandDispatcher;
    friend QString apply_browser_import(BrowserWindow&, QJsonObject const&, QString const&);

    bool close_tab(int index, SessionStore::KeepForReopening, TabCloseKind);
    void request_close_stack(WebView::StackId);
    void handle_plain_leaf_click(WebView::SessionTabId);
    bool inline_address_target_is_current(WebView::SessionTabId, WebView::LogicalTabIdentity const&, u64 generation, LocationEdit const*) const;
    bool prune_pending_stack_closes();
    bool prune_empty_stack_subtree(WebView::StackId);
    Vector<WebView::StackId> stack_ancestors(Optional<WebView::StackId>) const;
    bool normalize_stack_ancestors_after_membership_change(Vector<WebView::StackId> const&);
    bool stack_has_protected_tabs(WebView::StackId) const;
    ErrorOr<WebView::StackId> wrap_stack_in_stack(WebView::StackId, String name);
    bool move_stack_to_window_from_context(WebView::StackId, BrowserWindow& target_window);
    class TabCloseOperation;
    virtual bool event(QEvent*) override;
    virtual bool eventFilter(QObject*, QEvent*) override;
    virtual void resizeEvent(QResizeEvent*) override;
    virtual void changeEvent(QEvent* event) override;
    virtual void moveEvent(QMoveEvent*) override;
    virtual void paintEvent(QPaintEvent*) override;
    virtual void wheelEvent(QWheelEvent*) override;
    virtual void closeEvent(QCloseEvent*) override;

    virtual void appearance_changed() override;
    virtual void new_tab_page_url_changed() override;
    virtual void config_variable_changed(WebView::ConfigVariableID) override;

    Optional<WebView::SessionTabId> create_logical_tab_record(URL::URL const&, String title, bool pinned, bool active, Optional<WebView::SessionTabId> existing_id = {}, Optional<WebView::SessionTabId>* persisted_id = nullptr, Optional<WebView::StackId> parent_stack = {}, Optional<SessionStore::ReopenedTab> reopened = {});
    struct TabInsertionPlacement {
        Optional<WebView::StackId> parent_stack;
        size_t sibling_index { 0 };
        Optional<WebView::SessionTabId> source_tab;
        Optional<WebView::SessionTabId> create_stack_with_source;
        Optional<WebView::StackId> created_stack;
    };
    size_t new_tab_row_index(Optional<WebView::StackId>) const;
    TabInsertionPlacement resolve_tab_insertion_placement(TabLocation, Web::HTML::ActivateTab);
    TabInsertionPlacement finish_related_tab_placement(TabInsertionPlacement, Vector<WebView::ModelItemId> const&, TabLocation, Web::HTML::ActivateTab);
    void complete_tab_insertion_placement(TabInsertionPlacement&, WebView::SessionTabId);
    void maybe_open_stack_name_editor(WebView::StackId, bool foreground);
    Optional<size_t> flat_model_index(WebView::SessionTabId) const;
    void apply_tab_presentation_settings();
    void handle_leaf_double_click(WebView::SessionTabId);
    void request_close_tabs(Vector<WebView::SessionTabId>, Optional<WebView::SessionTabId> retained_tab = {});
    bool begin_tab_host_materialization(WebView::SessionTabId, bool allow_failed_retry = false);
    void update_tab_lifecycle_from_view(Tab&);
    Tab& materialize_tab(WebView::SessionTabId);
    Tab* try_materialize_tab(WebView::SessionTabId);
    Tab* wake_hibernated_tab(WebView::SessionTabId);
    bool retry_candidate_wake(WebView::SessionTabId);
    Tab* tab_host_for_id(WebView::SessionTabId) const;
    Optional<WebView::SessionTabId> tab_id_at_index(int) const;
    int current_tab_index() const;
    void persist_tab_model_snapshot();
    void flush_tab_model_snapshot();
    ErrorOr<void> flush_live_tab_model_snapshot();
    WebView::TabHibernationPolicy::Reason evaluate_hibernation(WebView::SessionTabId, HibernationRequest, bool revalidate_current_operation = false, Optional<WebView::SessionHistorySnapshot>* snapshot_out = nullptr, URL::URL* restore_url = nullptr) const;
    bool begin_hibernation_operation(WebView::SessionTabId, HibernationRequest, Function<void(TabReleaseOutcome, String)> on_complete = {}, String* start_error = nullptr);
    bool hibernation_tab_is_blocked(WebView::SessionTabId) const;
    void continue_hibernation_batch();
    void finish_hibernation_batch();
    void finish_hibernation_ui_state(WebView::SessionTabId, u64 operation_epoch, TabReleaseOutcome, String message);
    void report_hibernation_batch(HibernationBatchResult const&);
    void update_automatic_hibernation_timer();
    void materialize_next_background_restore_batch();
    void schedule_background_restore_batch();
    void evaluate_background_restore_slot(WebView::SessionTabId);
    void finish_background_restore_slot(WebView::SessionTabId);
    void poll_background_restore_slots();
    void schedule_background_restore_slot_poll();
    void run_automatic_hibernation();
    void note_tab_entered_background(WebView::SessionTabId);
    // Buffered user-activity record for the auto-hibernate timer; evaluated on the hibernation tick.
    void note_hibernation_user_activity();
    Vector<WebView::SessionTabId> live_tab_ids_in(Optional<WebView::StackId>) const;
    void add_hibernate_submenu(QMenu&, Optional<WebView::SessionTabId>, Optional<WebView::StackId>);
    void add_stack_presentation_submenu(QMenu&);
    void apply_stack_presentation_setting();
    void update_audio_policy();
    void begin_tab_cycler(int direction);
    void advance_tab_cycler(int direction);
    void refresh_tab_cycler_filter(bool only_inactive);
    void rebuild_tab_cycler_list();
    void update_tab_cycler();
    void update_tab_cycler_chrome();
    void position_tab_cycler_popup();
    bool can_switch_to_tab(Tab const&) const;
    bool can_switch_to_tab(WebView::SessionTabId) const;
    Vector<WebView::SessionTabId> model_tab_order() const;
    Vector<WebView::SessionTabId> ordered_tab_ids(bool recently_used, Optional<WebView::SessionTabId> anchor = {}) const;
    Optional<WebView::SessionTabId> close_return_target(Tab const&, Vector<WebView::StackId> const&) const;
    void cycle_tab(int direction);
    void activate_previous_usable_tab();
    void finish_tab_cycler(bool commit);
    virtual void tab_settings_changed() override;
    virtual void mouse_settings_changed() override;
    void show_model_item_context_menu(WebView::ModelItemId, QPoint);
    bool show_tab_context_menu(Tab&, QPoint);
    void reorder_tab_by_keyboard(WebView::ModelItemId, int direction);
    void handle_tab_stack_drop_intent(TabStackDragIntent::DropIntent const&);
    ErrorOr<WebView::StackId> create_stack_for_tab(WebView::SessionTabId, String name);
    ErrorOr<WebView::StackId> create_stack_from_tabs(Vector<WebView::SessionTabId>, String name);
    void show_stack_name_editor(WebView::StackId, bool retry_after_layout);
    ErrorOr<WebView::StackId> create_nested_stack(WebView::StackId parent, String name);
    ErrorOr<WebView::SessionTabId> create_tab_in_stack(WebView::StackId, bool activate);
    ErrorOr<Vector<BookmarkItem::Bookmark>> bookmark_data_for_stack(WebView::StackId) const;
    ErrorOr<String> stack_urls_for_copy(WebView::StackId) const;
    void bookmark_stack_as_folder(WebView::StackId);
    ErrorOr<void> import_bookmark_folder_as_stack(String const& folder_id, BookmarkStackPlan::OpenMode);
    Optional<WebView::StackId> unused_stack_id() const;
    void persist_stack_mutation();
    Tab& create_restored_tab(RestoredSessionTab const&, int index, bool defer);
    void initialize_tab(Tab*);
    void initialize_tab_view(Tab*);
    void uninitialize_tab(Tab*);
    virtual void title_preface_changed() override;
    void update_window_title(QString const&);
    void register_window_with_session_store();
    void sync_session_tab_order();
    // Sends the Hub a complete report of the window, as each change of its tabs, its state or its focus does, with the
    // view of the tab that the user moved, if a move made the report.
    void report_window_to_hub(Optional<u64> moved_view_id = {});
    bool close_after_preflight();
    Function<void()> confirm_stopping_downloads();
    void begin_window_close_preflight(Function<void(bool approved)> on_complete = {});

    void set_current_tab(Tab* tab);
    Qt::Edges resize_edges_for_position(QPoint const&) const;
    Optional<Qt::CursorShape> resize_cursor_for_edges(Qt::Edges) const;
    void update_resize_cursor(QPoint const&);
    void refresh_resize_cursor(QPoint const&);
    void clear_resize_cursor();
    void set_client_side_decoration_flags(bool);
#if defined(AK_OS_WINDOWS)
    void give_frameless_window_native_frame_styles();
    QMargins maximized_window_overhang() const;
#endif
    bool should_draw_window_border() const;
    QColor window_background() const;
    void update_window_border();
    void report_session_window_geometry();

    void initialize_application_actions();
    void open_customizations();
    void initialize_application_menu();
    void initialize_ladybird_menu();
    void update_user_script_commands_menu();
    void initialize_window_context_menu();

    void update_chrome_style();

    int constrain_insertion_index(int index, bool pinned) const;
    void pinned_state_changed(Tab&);

    QIcon icon_for_page_mute_state(Tab&) const;
    QString tool_tip_for_page_mute_state(Tab&) const;
    void initialize_tab_buttons(Tab*);
    TabBarButton* create_tab_close_button(Tab&);
    void update_tab_close_button(Tab&);
    void update_tab_button_icons();

    void create_menu_bar_window_controls();
    void handle_menu_bar_event(QWidget&, QEvent&);
    void reveal_menu_bar_temporarily();
    void hide_temporary_menu_bar();
    void update_menu_bar_visibility();
    bool page_is_fullscreen() const;
    void update_menu_bar_window_control_icons();

    void update_window_decoration_state();
    static bool uses_client_side_decorations();
    void toggle_window_maximized();
    bool start_window_move();
    void set_always_on_top(bool);

    WindowScreenObserver* m_screen_observer { nullptr };

    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };
    // This opaque session scope is process-local only; drag tickets never serialize it.
    u64 tab_drag_session_id() const { return static_cast<u64>(reinterpret_cast<FlatPtr>(m_session)); }

    SessionStore* m_session { nullptr };
    TabWidget* m_tabs_container { nullptr };
    RadialHoldTimer* m_chrome_radial_hold_timer { nullptr };
    QPointer<QWidget> m_chrome_radial_press_source;
    QPoint m_chrome_radial_press_position;
    QPoint m_suppressed_context_position;
    bool m_chrome_radial_hold_fired { false };
    bool m_chrome_radial_gesture_cancelled { false };
    bool m_force_chrome_radial_menu { false };
    QEvent* m_replayed_chrome_context_event { nullptr };
    QPointer<RadialMenuWidget> m_active_chrome_radial_popup;
    QPointer<QWidget> m_suppressed_context_source;

    bool handle_chrome_radial_input(QObject*, QEvent*);
    void dispatch_chrome_radial_press(bool radial);
    bool is_chrome_context_source(QWidget const&) const;
    HashMap<Tab*, WebView::SessionTabId> m_logical_id_by_tab;
    QPointer<Tab> m_current_tab;
    QPointer<TabStripAddressEditor> m_inline_tab_address_editor;
    QPointer<QLineEdit> m_stack_name_editor;
    Optional<WebView::StackId> m_stack_name_edit_target;
    Optional<WebView::SessionTabId> m_inline_tab_address_target;
    Optional<WebView::LogicalTabIdentity> m_inline_tab_address_identity;
    Optional<WebView::StackId> m_inline_tab_address_parent_stack;
    u64 m_inline_tab_address_generation { 0 };
    bool m_tab_cycler_active { false };
    Qt::KeyboardModifier m_tab_cycler_modifier { Qt::ControlModifier };
    Vector<WebView::SessionTabId> m_tab_cycler_snapshot;
    Vector<WebView::SessionTabId> m_tab_cycler_all_tabs;
    HashMap<WebView::SessionTabId, int> m_tab_cycler_row_by_id;
    Optional<WebView::SessionTabId> m_tab_cycler_current;
    QPointer<QFrame> m_tab_cycler_popup;
    QPointer<QToolButton> m_tab_cycler_only_inactive;
    QPointer<QListWidget> m_tab_cycler_list;
    QPointer<AlbumCoverSwitcher> m_tab_cycler_covers;
    QPointer<QLabel> m_tab_cycler_status;
    QPointer<QLabel> m_tab_cycler_preview;
    bool m_tab_cycler_inactive_only { false };
    Vector<QPointer<Tab>> m_background_tabs_from_current_tab;
    HashMap<WebView::SessionTabId, Vector<WebView::SessionTabId>> m_background_tabs_from_related_tab;
    Vector<WebView::SessionTabId> m_recently_used_tab_ids;
    HashMap<WebView::SessionTabId, WebView::SessionTabId> m_opener_by_tab;

    QMenuBar* m_application_menu_bar { nullptr };
    HashMap<u64, ExtensionSidePanel*> m_extension_side_panels;
    Vector<QShortcut*> m_extension_shortcuts;
    HashTable<String> m_extension_digit_shortcuts;

    struct SidebarLayout {
        bool vertical_tabs_enabled { false };
        bool everything_in_sidebar { false };
        WebView::VerticalTabsPosition position { WebView::VerticalTabsPosition::Left };
        bool operator==(SidebarLayout const&) const = default;
    };
    Optional<SidebarLayout> m_sidebar_layout;
    bool m_sidebar_expanded { true };
    Array<QPointer<PageCard>, 2> m_page_cards;
    QPointer<WebContentView> m_page_cards_view;

    QWidget* m_menu_bar_window_controls { nullptr };
    QToolButton* m_menu_bar_minimize_window_button { nullptr };
    QToolButton* m_menu_bar_maximize_window_button { nullptr };
    QToolButton* m_menu_bar_close_window_button { nullptr };
    QPointer<QWidget> m_focus_before_menu_bar;
    bool m_alt_key_pressed_alone { false };
    bool m_menu_bar_temporarily_visible { false };

    QMenu* m_ladybird_menu { nullptr };
    MenuZoomRow* m_ladybird_menu_zoom_row { nullptr };

    QMenu* m_window_context_menu { nullptr };
    QMenu* m_user_script_commands_menu { nullptr };
    QAction* m_reopen_closed_tab_action { nullptr };
    QAction* m_always_on_top_action { nullptr };
    QAction* m_open_customizations_action { nullptr };
    QAction* m_magic_box_action { nullptr };
    QActionGroup* m_tab_layout_actions { nullptr };

    IsPopupWindow m_is_popup_window { IsPopupWindow::No };

    Optional<SessionWindowId> m_session_window_id;
    SessionWindowId m_logical_window_id { 0 };
    Optional<WebView::TabModel::ChangeObserverId> m_tab_model_observer_id;
    HashMap<WebView::SessionTabId, bool> m_untracked_tab_ids;
    // Whether the window closes, which its last report to the Hub tells.
    bool m_closing_for_hub { false };
    bool m_reported_closing_to_hub { false };
    u32 m_hub_report_batch_depth { 0 };
    bool m_hub_report_is_held_back { false };
    Optional<u64> m_held_back_moved_view_id;
    size_t m_failed_download_count { 0 };
    size_t m_acknowledged_failed_download_count { 0 };
    Optional<i64> m_window_close_active_tab_index;
    bool m_window_was_fullscreen_before_page { false };
    bool m_window_was_maximized_before_page { false };
    QPointer<Tab> m_window_close_original_active_tab;
    QPointer<Tab> m_window_close_current_preflight_tab;
    Vector<QPointer<Tab>> m_window_close_approved_tabs;
    WindowCloseCoordinator m_window_close_coordinator;
    Function<void(bool approved)> m_window_close_preflight_on_complete;
    bool m_window_close_approved { false };
    bool m_close_many_tabs_confirmation_in_progress { false };
    bool m_close_many_tabs_confirmed { false };
    bool m_is_deciding_on_downloads { false };
    QPointer<TabCloseOperation> m_tab_close_operation;

    ExclusiveAccessToast* m_toast { nullptr };
    DevToolsBanner* m_devtools_banner { nullptr };
    FullscreenMode* m_fullscreen_mode { nullptr };
    static constexpr int TAB_MODEL_SNAPSHOT_COALESCE_INTERVAL_MS = 250;
    bool m_tab_model_snapshot_flush_pending { false };
    bool m_tab_model_snapshot_writes_closed { false };
    // A corrupt/stale hierarchy DTO may have contained keep-awake preferences. Until it is reconciled, automatic
    // hibernation and metadata rewrites must not treat those preferences as known-false.
    bool m_stack_protection_metadata_available { true };

    // One timer per window drives automatic hibernation over its materialized tabs only; dormant records have no timer.
    QTimer* m_automatic_hibernation_timer { nullptr };
    Vector<WebView::SessionTabId> m_background_restore_queue;
    size_t m_background_restore_queue_cursor { 0 };
    HashMap<WebView::SessionTabId, QPointer<Tab>> m_background_restore_in_flight;
    HashMap<WebView::SessionTabId, bool> m_background_restore_phase_ready;
    HashMap<WebView::SessionTabId, bool> m_background_restore_load_started;
    bool m_background_restore_batch_callback_pending { false };
    bool m_background_restore_poll_pending { false };
    HashMap<WebView::SessionTabId, MonotonicTime> m_background_since;
    MonotonicTime m_hibernation_last_activity { MonotonicTime::now() };

    Optional<WebView::SessionTabId> m_hibernation_operation_tab_id;
    bool m_hibernation_operation_pending { false };
    bool m_close_after_hibernation { false };
    u64 m_hibernation_operation_epoch { 0 };
    struct PendingHibernationBatch {
        Vector<WebView::SessionTabId> tab_ids;
        size_t next_index { 0 };
        HibernationBatchResult result;
        HibernationRequest request { HibernationRequest::Manual };
    };
    Optional<PendingHibernationBatch> m_pending_hibernation_batch;
    struct PendingStackClose {
        WebView::StackId stack_id;
        Vector<WebView::SessionTabId> tab_ids;
    };
    Vector<PendingStackClose> m_pending_stack_closes;
    bool m_automatic_hibernation_backlog { false };
    static constexpr size_t AUTOMATIC_HIBERNATIONS_PER_TICK = 4;
    // Favicons outlive a tab's live host so a hibernated or dormant tab keeps its icon in the strip.
    HashMap<WebView::SessionTabId, QIcon> m_tab_favicons;
    QIcon m_tab_favicon_fallback;
    // The widget the last left button press in the window landed on, so a double click can tell whether its first
    // click landed on the same widget as its second.
    QPointer<QWidget> m_last_left_press_widget;
    QPointer<QWidget> m_last_left_press_tab_strip;
    Optional<WebView::ModelItemId> m_last_left_press_tab_strip_item;
    u64 m_last_tab_strip_press_timestamp { 0 };
    bool m_have_tab_strip_press_timestamp { false };
    u64 m_last_left_press_timestamp { 0 };
    u64 m_last_double_click_timestamp { 0 };
    bool m_double_click_started_elsewhere { false };
#if defined(AK_OS_MACOS)
    Optional<AppKitWindowChromeSnapshots> m_window_chrome_snapshots;
#endif
};

}
