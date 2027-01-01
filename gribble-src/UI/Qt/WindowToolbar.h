/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <AK/NonnullOwnPtr.h>
#include <LibWebView/Omnibox.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/Forward.h>
#include <LibWebView/Settings.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/RemoteDownloads.h>

#include <QMargins>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QWidget>

class QAction;
class QHBoxLayout;
class QBoxLayout;
class QLineEdit;
class QToolButton;
class QCompleter;
class QStringListModel;

namespace Ladybird {

class BrowserWindow;
class DownloadsButton;
class DownloadsPopover;
class ExtensionPopover;
class FeedbackButton;
class FeedbackPopover;
class SiteCustomizationsButton;
class LocationEdit;
class PerformanceMonitorWidget;
class ReloadButton;
class FieldPanel;
class RemoteView;
class Tab;

enum class ToolbarArrangement : u8 {
    // One row above the page.
    Row,
    // In the open sidebar: the toolbar holds the address field, and the sidebar shows the navigation buttons in its top
    // row and the toolbar's other buttons in the sidebar footer at its bottom.
    Sidebar,
};

// A window has one toolbar, which shows the tab that is selected. Each tab keeps its own address field, which the
// toolbar holds while that tab is shown.
class WindowToolbar final
    : public QWidget
    , public RemoteDownloadsObserver
    , public WebView::SettingsObserver {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    WindowToolbar(WebView::IsPrivate, QWidget* parent);
    virtual ~WindowToolbar() override;

    static int toolbar_height(bool window_controls_visible);

    void bind(Tab*);
    QAction& zoom_level_action() const { return m_zoom_level_action.action(); }
    void release_location_edit(Tab&);

    // While the sidebar is collapsed, the toolbar holds its toggle here; All Tabs follows the window controls.
    QWidget& sidebar_slot() { return *m_sidebar_slot; }
    // The right sidebar's all-tabs button and toggle sit before any right-side window controls.
    QWidget& trailing_sidebar_slot() { return *m_trailing_sidebar_slot; }
    void restore_trailing_sidebar_slot();
    int trailing_sidebar_slot_right_inset(bool window_controls_visible) const;
    QWidget& window_controls() { return *m_window_controls; }
    void set_window_controls_visible(bool);
    int lead_beside_collapsed_sidebar(QWidget const& ladybird_buttons, QSize sidebar_toggle_size, bool window_controls_visible) const;
    void set_menu_button(QWidget*);
    void set_all_tabs_button(QWidget*, bool visible);
    void refresh_chrome_controls();
    void set_leading_room(int);
    void activate_layout();
    void update_window_control_icons();
    void set_vertical_tabs_enabled(bool);
    void set_bookmarks_bar_below(bool);
    // Moves the single brand band into a horizontal strip layout, or restores it to the toolbar when host is null.
    void set_brand_band_host(QBoxLayout* host, int index = -1);

    ToolbarArrangement arrangement() const { return m_arrangement; }
    // The sidebar's own margin plus the given inset keeps the toolbar's contents clear of the sidebar's edges.
    void set_arrangement(ToolbarArrangement, bool window_controls_on_left, int sidebar_inset = 0);
    QWidget& sidebar_footer() { return *m_sidebar_footer; }
    QWidget& navigation_buttons() { return *m_navigation_buttons; }
    static int navigation_buttons_width_in_sidebar();
    static int sidebar_footer_height();
    // What lies over the start of the sidebar footer, which its buttons keep clear of.
    void set_sidebar_footer_leading_room(int);
    // The row of its own that the tab performance monitor shows in, which ends the page column in every layout.
    QWidget& performance_monitor_row() { return *m_performance_monitor_row; }
    // The toolbar's height in either arrangement, whichever it is in now.
    int height_in_row() const;
    int height_in_sidebar() const;
    // While the sidebar opens or closes, the toolbar's contents fade out of one arrangement and into the other.
    void set_contents_opacity(qreal);
    // While the sidebar opens or closes, the field's panel shows only within this part of the window, as the page and the
    // sidebar slide under it.
    void set_field_clip(Optional<QRect>);

    enum class TakesKeyboard : u8 {
        No,
        Yes,
    };
    void show_downloads_popover(TakesKeyboard = TakesKeyboard::No);
    void update_downloads_button();
    void update_feedback_button();
    void update_home_button();
    void update_extensions_button();
    void open_extension_popup(RemoteView const& owner_view, u64 view_id, String const& extension_id, QString const& extension_name, Gfx::IntSize page_size);

    void set_update_button_label(Optional<QString> const&);
    void show_update_popover(QString const& title, QString const& text, Optional<MessagePopover::Action> link, Optional<MessagePopover::Action> dismiss, MessagePopover::Action accept);
    void show_update_check_result_popover(QString const& title, QString const& text, Optional<MessagePopover::Action> dismiss, MessagePopover::Action accept = { "OK", {} });
    void set_site_customizations_activity(u32 executed_scripts, u32 active_styles, bool site_supported, bool activity_complete);

private:
    void click_extension_action(String const& extension_id, bool sidebar = false);
    void show_extension_button_menu(String const& extension_id);
    void show_extensions_menu();
    void update_extensions_menu_rows(Optional<u64> tab_id);
    QToolButton& extension_popup_anchor() const;

    void update_update_button_corner();
    void open_update_popover(QWidget& anchor, QString const& title, QString const& text, Optional<MessagePopover::Action> link, Optional<MessagePopover::Action> dismiss, MessagePopover::Action accept);
    virtual bool event(QEvent*) override;
    virtual bool eventFilter(QObject*, QEvent*) override;

    virtual void appearance_changed() override;
    virtual void tab_settings_changed() override;
    virtual void search_engine_settings_changed() override;
    virtual void config_variable_changed(WebView::ConfigVariableID) override;

    virtual void download_added(WebView::FileDownloader::Download const&) override;
    virtual void download_updated(WebView::FileDownloader::Download const&) override;
    virtual void download_removed(u64, WebView::IsPrivate) override;

    BrowserWindow& browser_window() const;
    void show_tab(Tab&);
    void show_identity_menu();
    void show_location_edit(LocationEdit*);
    void update_location_leading_controls();
    void place_menu_button();
    QToolButton* create_navigation_history_toolbar_button(QWidget& parent, QAction&, int direction);
    void recreate_icons();
    void update_chrome_style();
    JsonValue compact_downloads_snapshot();
    void schedule_downloads_refresh();
    void download_action(StringView, String const& id = {});
    void update_downloads_popover();
    void position_downloads_popover();
    void show_feedback_popover();
    void fit_feedback_popover();
    void move_popover_to_button(Popover&, QWidget& button, Optional<QRect> button_rect = {});
    int room_for_popover_at_button(Popover const&, QWidget const& button) const;
    void size_navigation_buttons(QSize, int spacing);
    void lay_out_as_row();
    void lay_out_in_sidebar();
    void create_field_panel();
    QWidget& field_slot();
    QMargins field_margins_at_rest() const;
    void host_field_in_panel();
    bool field_panel_should_expand() const;
    void update_field_panel();
    void raise_field_panel();
    void apply_contents_opacity();
    void update_performance_monitor_row();
    void update_search_field();
    void submit_search_field();
    void query_search_field_suggestions(QString const&);

    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };
    QPointer<Tab> m_tab;
    // The tab whose history a back or forward button's menu lists, which stays the same while the menu is open.
    QPointer<Tab> m_history_menu_tab;

    ToolbarArrangement m_arrangement { ToolbarArrangement::Row };
    QWidget* m_toolbar { nullptr };
    QWidget* m_brand_band { nullptr };
    QBoxLayout* m_toolbar_container_layout { nullptr };
    QBoxLayout* m_brand_band_layout { nullptr };
    bool m_brand_band_visible { false };
    bool m_brand_band_in_toolbar { true };
    QWidget* m_navigation_buttons { nullptr };
    QWidget* m_location_edit_container { nullptr };
    QHBoxLayout* m_field_row_layout { nullptr };
    QPointer<QWidget> m_menu_button;
    QPointer<QWidget> m_all_tabs_button;
    QWidget* m_search_field_container { nullptr };
    QWidget* m_menu_drag_region { nullptr };
    QLineEdit* m_search_field { nullptr };
    QCompleter* m_search_field_completer { nullptr };
    QAction* m_search_field_engine_icon_action { nullptr };
    QStringListModel* m_search_field_suggestion_model { nullptr };
    Vector<WebView::AutocompleteSuggestion> m_search_field_suggestions;
    NonnullOwnPtr<WebView::OmniboxSuggestionProvider> m_search_field_suggestion_provider;
    WebView::AutocompleteQueryID m_search_field_suggestion_query_id { 0 };
    QToolButton* m_search_field_button { nullptr };
    bool m_search_field_is_expanded { false };
    QWidget* m_sidebar_footer { nullptr };
    // The field's container floats in this panel over the field's slot, and grows while it lists suggestions.
    QPointer<FieldPanel> m_field_panel;
    QWidget* m_field_slot { nullptr };
    QWidget* m_suggestions_area { nullptr };
    bool m_window_controls_visible { false };
    bool m_window_controls_on_left { false };
    int m_sidebar_inset { 0 };
    int m_sidebar_footer_leading_room { 0 };
    qreal m_contents_opacity { 1 };
    Optional<QRect> m_field_clip;
    // NB: The fields of the tabs shown so far share this layout, which leaves room around them for the focus ring.
    QHBoxLayout* m_location_edit_layout { nullptr };
    QWidget* m_location_leading_controls { nullptr };
    SiteCustomizationsButton* m_site_customizations_button { nullptr };
    QPointer<LocationEdit> m_location_edit;
    QWidget* m_performance_monitor_row { nullptr };
    PerformanceMonitorWidget* m_performance_monitor { nullptr };
    QWidget* m_window_controls_separator { nullptr };
    QWidget* m_sidebar_slot { nullptr };
    QWidget* m_trailing_sidebar_slot { nullptr };
    QWidget* m_window_controls { nullptr };
    QToolButton* m_minimize_window_button { nullptr };
    QToolButton* m_maximize_window_button { nullptr };
    QToolButton* m_close_window_button { nullptr };

    ActionBinding m_navigate_back_action { *this };
    ActionBinding m_navigate_forward_action { *this };
    ActionBinding m_zoom_level_action { *this };
    QAction* m_reload_action { nullptr };
    QAction* m_reload_bypassing_cache_action { nullptr };
    QAction* m_stop_action { nullptr };
    ReloadButton* m_reload_button { nullptr };
    QAction* m_home_action { nullptr };
    QToolButton* m_home_button { nullptr };

    QToolButton* m_identity_button { nullptr };
    QPointer<QMenu> m_identity_menu;

    DownloadsButton* m_downloads_button { nullptr };
    QPointer<DownloadsPopover> m_downloads_popover;
    size_t m_completed_download_count { 0 };
    u64 m_download_center_observer { 0 };
    JsonObject m_queue_summary;
    QTimer* m_download_refresh_timer { nullptr };

    FeedbackButton* m_feedback_button { nullptr };
    bool m_feedback_button_enabled { false };
    QPointer<FeedbackPopover> m_feedback_popover;

    // The toolbar buttons of the extensions that are in the toolbar, next to the extensions button, which has the menu
    // of the others.
    QWidget* m_extension_buttons_bar { nullptr };
    Vector<QToolButton*> m_extension_buttons;
    QToolButton* m_extensions_button { nullptr };
    QMenu* m_extensions_menu { nullptr };
    QPointer<ExtensionPopover> m_extension_popover;
    // The extension whose popup is open, which hangs from its button, or from the extensions button if it has none.
    Optional<String> m_extension_popover_extension_id;

    QPushButton* m_update_button { nullptr };
    QMargins m_update_button_margins;
    QPointer<MessagePopover> m_update_popover;

    bool m_is_updating_chrome_style { false };
};

}
