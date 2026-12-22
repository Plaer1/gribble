/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/BuddyWidget.h>
#include <UI/Qt/OpenClankAccents.h>
#include <UI/Qt/RadialMenuWidget.h>
#include <UI/Qt/SystemAppearance.h>

#include <AK/Assertions.h>
#include <AK/Format.h>
#include <AK/Platform.h>
#include <AK/Utf16String.h>
#include <LibWebCommon/Interaction/BrowserCommandCatalog.h>
#include <LibWebView/ContextMenuRequest.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>
#if defined(AK_OS_LINUX)
#    include <UI/Qt/X11Window.h>
#endif
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Menu.h>

#include <QAction>
#include <QApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QHideEvent>
#include <QFontMetrics>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPainterPathStroker>
#include <QRegion>
#include <QScreen>
#include <QWheelEvent>
#include <QStyleHints>
#include <algorithm>
#include <cmath>
#include <limits>

#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#    include <QAccessibilityHints>
#endif

namespace Ladybird {

static constexpr qreal pi = 3.14159265358979323846;
static QPolygonF hexagon(QPointF center, qreal radius, qreal start_angle)
{
    QPolygonF points;
    for (int i = 0; i < 6; ++i) {
        auto angle = (start_angle + i * 60) * pi / 180;
        points.append(center + QPointF(std::cos(angle), std::sin(angle)) * radius);
    }
    return points;
}

static QPolygonF hex_cell(QPointF center, qreal width, qreal start_angle)
{
    return hexagon(center, width / std::sqrt(3.0), start_angle + 30);
}

static bool wheel_hit(QPointF offset, qreal width, Web::Interaction::RadialMenuConfiguration const& options)
{
    if (options.style == Web::Interaction::RadialMenuStyle::HexRadial)
        return hex_cell({}, width, options.start_angle).containsPoint(offset, Qt::OddEvenFill);
    return QLineF({}, offset).length() <= width / 2;
}

static constexpr int page_previous = -4;
static constexpr int page_next = -5;

static QIcon command_icon(StringView command_id)
{
    auto filename = qstring_from_ak_string(command_id);
    if (filename.startsWith(QStringLiteral("COMMAND_")))
        filename.remove(0, 8);
    filename = filename.toLower().replace(QLatin1Char('_'), QLatin1Char('-'));
    auto uri = QStringLiteral("resource://ladybird/icons/commands/%1.svg").arg(filename).toUtf8();
    return load_icon_from_uri({ uri.constData(), static_cast<size_t>(uri.size()) });
}

static QIcon fallback_icon(StringView name)
{
    auto filename = qstring_from_ak_string(name);
    if (filename.endsWith(QStringLiteral(".svg")))
        filename.chop(4);
    auto uri = QStringLiteral("resource://ladybird/icons/commands/%1.svg").arg(filename).toUtf8();
    return load_icon_from_uri({ uri.constData(), static_cast<size_t>(uri.size()) });
}

void RadialMenuWidget::paint_palette_icon(QPainter& painter, qsizetype node_index, QIcon const& icon, QRect icon_rect, QColor color)
{
    auto& cached = m_tinted_icons[node_index];
    auto ratio = devicePixelRatioF();
    if (cached.source_key != icon.cacheKey() || cached.size != icon_rect.size() || cached.color != color || cached.ratio != ratio) {
        cached.source_key = icon.cacheKey();
        cached.size = icon_rect.size();
        cached.color = color;
        cached.ratio = ratio;
        cached.pixmap = icon.pixmap(cached.size, ratio);
        if (!cached.pixmap.isNull()) {
            QPainter tint(&cached.pixmap);
            tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
            tint.fillRect(QRectF(QPointF {}, cached.pixmap.deviceIndependentSize()), color);
        }
    }
    painter.drawPixmap(icon_rect, cached.pixmap);
}

static bool context_matches(RadialMenuWidget::Shortcut const& shortcut, WebView::ContextMenuRequest const& request)
{
    if (shortcut.contexts.is_empty())
        return true;
    for (auto const& context : shortcut.contexts) {
        if (context == "all"_string)
            return true;
        if (context == "page"_string && request.kind == WebView::ContextMenuKind::Page)
            return true;
        if (context == "link"_string && request.kind == WebView::ContextMenuKind::Link)
            return true;
        if (context == "image"_string && request.kind == WebView::ContextMenuKind::Image)
            return true;
        if (context == "media"_string && request.kind == WebView::ContextMenuKind::Media)
            return true;
        if (context == "editable"_string && request.is_editable)
            return true;
        if (context == "selection"_string && request.selected_text.has_value())
            return true;
    }
    return false;
}

static QString qstring_from_shortcut_label(RadialMenuWidget::Shortcut const& entry)
{
    if (!entry.label.is_empty()) {
        // A user may have renamed even a built-in shortcut.
        static auto const defaults = Web::Interaction::default_mouse_configuration();
        for (auto const& preset : defaults.radial.entries) {
            if (entry.id == preset.id && entry.command == preset.command && entry.label == preset.label)
                return translated_ui_text(entry.label);
        }
        return qstring_from_ak_string(entry.label);
    }
    if (!entry.command.is_empty())
        return qstring_from_ak_string(entry.command);
    return qstring_from_ak_string(entry.url);
}

static bool style_flattens_menu(Web::Interaction::RadialMenuStyle style)
{
    return style == Web::Interaction::RadialMenuStyle::FullTrueRadial;
}

static QRectF caption_surface(QRectF bounds, QString const& label, QFontMetrics const& metrics)
{
    auto center = bounds.center();
    bounds.setWidth(std::min(bounds.width(), metrics.horizontalAdvance(label) + 16.0));
    bounds.moveCenter(center);
    return bounds;
}

RadialMenuWidget::RadialMenuWidget(QWidget& owner, QMenu& native_menu, Web::Interaction::RadialMenuConfiguration options,
    Vector<Shortcut> shortcuts, WebView::ContextMenuRequest request, bool custom_actions_allowed,
    Function<void(QAction*)> on_native_action, Function<void(Shortcut const&)> on_shortcut,
    Function<void()> on_cancel)
    : QWidget(&owner, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
    , m_current_native_menu(&native_menu)
    , m_options(AK::move(options))
    , m_shortcuts(AK::move(shortcuts))
    , m_request(AK::move(request))
    , m_custom_actions_allowed(custom_actions_allowed)
    , m_on_native_action(AK::move(on_native_action))
    , m_on_shortcut(AK::move(on_shortcut))
    , m_on_cancel(AK::move(on_cancel))
{
    setAttribute(Qt::WA_TranslucentBackground);
#if defined(AK_OS_LINUX)
    enable_dynamic_translucent_window_shape(*this);
#endif
    setAttribute(Qt::WA_NoMouseReplay);
    setAttribute(Qt::WA_ShowWithoutActivating, false);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setWindowFlag(Qt::WindowDoesNotAcceptFocus, false);
    auto popup_palette = Theme::chrome_palette(owner);
    auto const& panel = Theme::panel();
    auto set_panel_palette = [&](QColor const& surface, QColor const& page, QColor const& control, QColor const& text,
                                 QColor const& separator) {
        popup_palette.setColor(QPalette::Window, surface);
        popup_palette.setColor(QPalette::Base, page);
        popup_palette.setColor(QPalette::AlternateBase, control);
        popup_palette.setColor(QPalette::Button, control);
        popup_palette.setColor(QPalette::Text, text);
        popup_palette.setColor(QPalette::WindowText, text);
        popup_palette.setColor(QPalette::ButtonText, text);
        popup_palette.setColor(QPalette::Mid, separator);
        popup_palette.setColor(QPalette::Highlight, Theme::accent_fill());
        popup_palette.setColor(QPalette::HighlightedText, Qt::white);
        popup_palette.setColor(QPalette::ToolTipBase, surface);
        popup_palette.setColor(QPalette::ToolTipText, text);
    };
    if (Theme::is_private(popup_palette)) {
        auto const& private_chrome = Theme::chrome(popup_palette);
        set_panel_palette(private_chrome.toolbar, private_chrome.strip, private_chrome.hover, private_chrome.text,
            private_chrome.separator);
    } else {
        set_panel_palette(panel.surface, panel.page, panel.control, panel.text, panel.separator);
    }
    setPalette(popup_palette);
    setAccessibleName(tr("Radial context menu"));
    m_buddy = new BuddyWidget(*this, m_options.motion_enabled);

    m_submenu_timer.setSingleShot(true);
    m_submenu_timer.setInterval(static_cast<int>(m_options.submenu_delay_ms));
    QObject::connect(&m_submenu_timer, &QTimer::timeout, this, [this] { submenu_dwell_timeout(); });

    m_motion_timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&m_motion_timer, &QTimer::timeout, this, [this] { advance_spring(); });
    QObject::connect(&SystemAppearance::the(), &SystemAppearance::motion_preference_changed, this, [this] {
        if (should_use_motion())
            return;
        std::fill(m_offsets.begin(), m_offsets.end(), QPointF {});
        std::fill(m_velocities.begin(), m_velocities.end(), QPointF {});
        m_motion_timer.stop();
        update_translucent_silhouette_mask();
        update();
    });
#if defined(AK_OS_LINUX)
    m_silhouette_mask_timer.setSingleShot(true);
    QObject::connect(&m_silhouette_mask_timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            refresh_translucent_silhouette_mask_now();
    });
#endif
    rebuild_items();
}

RadialMenuWidget::~RadialMenuWidget()
{
    m_submenu_timer.stop();
    m_motion_timer.stop();
    refresh_action_connections();
}

void RadialMenuWidget::open_at(QPoint global_anchor)
{
    m_global_anchor = global_anchor;
    m_last_pointer = global_anchor;
    m_selection_anchor = global_anchor;
    m_parent_node_center = global_anchor;
    m_parent_origin = global_anchor;
    m_levels.clear();
    m_web_layers.clear();
    m_current_shortcuts = nullptr;
    m_current_home = {};
    m_current_branch_title.clear();
    m_page = 0;
    m_hovered_item = -1;
    m_pointer_moved_since_anchor = false;
    rebuild_items();
    rebuild_geometry();
    seed_open_offsets(m_global_anchor);
    if (m_geometry.bounds.isEmpty()) {
        cancel();
        return;
    }
    auto top_left = m_geometry.bounds.topLeft().toPoint();
    auto size = m_geometry.bounds.size().toSize();
    setGeometry(QRect(top_left, size));
    show();
    raise();
    setFocus(Qt::PopupFocusReason);
    start_spring();
}

void RadialMenuWidget::replace_native_menu(QMenu& native_menu)
{
    m_current_native_menu = &native_menu;
    m_current_shortcuts = nullptr;
    m_current_home = {};
    m_current_branch_title.clear();
    m_levels.clear();
    m_web_layers.clear();
    m_page = 0;
    m_hovered_item = -1;
    m_submenu_timer.stop();
    m_selection_anchor = m_last_pointer;
    m_pointer_moved_since_anchor = false;
    rebuild_items();
    rebuild_geometry();
    update();
}

void RadialMenuWidget::cancel()
{
    m_submenu_timer.stop();
    m_motion_timer.stop();
    auto on_cancel = AK::exchange(m_on_cancel, Function<void()> {});
    hide();
    if (on_cancel)
        on_cancel();
}

void RadialMenuWidget::enter_native_menu(
    QMenu& menu, QString branch_title, QPointF parent_node_center, QPointF parent_origin)
{
    QPointer<QMenu> guard(&menu);
    QMetaObject::invokeMethod(&menu, "aboutToShow", Qt::DirectConnection);
    if (!guard)
        return;
    m_levels.append({ m_current_native_menu, m_current_shortcuts, m_current_home, m_current_branch_title, m_page,
        m_parent_node_center, m_parent_origin });
    m_parent_node_center = parent_node_center;
    m_parent_origin = parent_origin;
    m_current_native_menu = guard;
    m_current_shortcuts = nullptr;
    m_current_home = {};
    if (branch_title.isEmpty())
        branch_title = menu.title();
    m_current_branch_title = branch_title.isEmpty() ? tr("Context") : AK::move(branch_title);
    m_page = 0;
    m_hovered_item = -1;
    m_submenu_timer.stop();
    m_selection_anchor = m_last_pointer;
    m_pointer_moved_since_anchor = false;
    rebuild_items();
    rebuild_geometry();
    seed_open_offsets(parent_node_center);
    start_spring();
    update();
}

void RadialMenuWidget::enter_shortcut_menu(
    Vector<Shortcut> const& shortcuts, QString branch_title, QPointF parent_node_center, QPointF parent_origin)
{
    m_levels.append({ m_current_native_menu, m_current_shortcuts, m_current_home, m_current_branch_title, m_page,
        m_parent_node_center, m_parent_origin });
    m_parent_node_center = parent_node_center;
    m_parent_origin = parent_origin;
    m_current_native_menu = nullptr;
    m_current_shortcuts = &shortcuts;
    m_current_home = {};
    m_current_branch_title = AK::move(branch_title);
    m_page = 0;
    m_hovered_item = -1;
    m_submenu_timer.stop();
    m_selection_anchor = m_last_pointer;
    m_pointer_moved_since_anchor = false;
    rebuild_items();
    rebuild_geometry();
    seed_open_offsets(parent_node_center);
    start_spring();
    update();
}

static Optional<ActionID> radial_action_id(QAction const& action)
{
    bool ok = false;
    auto value = action.property(RADIAL_ACTION_ID_PROPERTY).toInt(&ok);
    if (!ok)
        return {};
    return static_cast<ActionID>(value);
}

void RadialMenuWidget::append_native_menu_items(Vector<Item>& destination, QMenu& menu)
{
    for (auto* action : menu.actions()) {
        if (!action || action->isSeparator())
            continue;
        Item item;
        item.action = action;
        item.submenu = action->menu();
        auto hidden = !action->isVisible() || (!m_options.show_disabled && !action->isEnabled());
        if (item.submenu && style_flattens_menu(m_options.style)) {
            // Flattened styles show no submenu entries: walk straight to the leaves.
            if (!hidden)
                append_native_menu_items(destination, *item.submenu);
            else {
                Item hidden_slot;
                hidden_slot.hidden_slot = true;
                hidden_slot.enabled = false;
                destination.append(AK::move(hidden_slot));
            }
            continue;
        }
        item.kind = item.submenu ? ItemKind::NativeSubmenu : ItemKind::NativeAction;
        item.enabled = !hidden && action->isEnabled();
        item.hidden_slot = hidden;
        item.checked = action->isChecked();
        item.checkable = action->isCheckable();
        if (!hidden) {
            item.label = action->text();
            item.tooltip = action->toolTip();
            item.icon = action->icon();
            item.tint_icon = item.icon.isNull();
            if (item.icon.isNull()) {
                auto semantic_icon = action->property(RADIAL_ICON_RESOURCE_PROPERTY).toString();
                if (!semantic_icon.isEmpty()) {
                    auto icon_name = semantic_icon.toUtf8();
                    item.icon = fallback_icon({ icon_name.constData(), static_cast<size_t>(icon_name.size()) });
                } else {
                    item.icon = item.submenu ? fallback_icon("folder.svg"sv) : fallback_icon("browser-action.svg"sv);
                }
            }
        }
        destination.append(AK::move(item));
    }
}

void RadialMenuWidget::append_shortcut_item(Vector<Item>& destination, Shortcut const& shortcut)
{
    if (!context_matches(shortcut, m_request)) {
        Item hidden_slot;
        hidden_slot.hidden_slot = true;
        hidden_slot.enabled = false;
        destination.append(AK::move(hidden_slot));
        return;
    }

    if (shortcut.kind == Web::Interaction::RadialEntryKind::Submenu && style_flattens_menu(m_options.style)) {
        // Flattened styles show no submenu entries: every reachable leaf command goes in flat.
        for (auto const& child : shortcut.children)
            append_shortcut_item(destination, child);
        return;
    }

    Item item;
    item.shortcut = &shortcut;
    item.label = qstring_from_shortcut_label(shortcut);
    item.enabled = true;
    switch (shortcut.kind) {
    case Web::Interaction::RadialEntryKind::Command: {
        item.kind = ItemKind::ShortcutCommand;
        auto command = Web::Interaction::browser_command_by_id(shortcut.command.bytes_as_string_view());
        item.enabled = command.has_value();
        item.icon = command.has_value() ? command_icon(shortcut.command.bytes_as_string_view())
                                        : fallback_icon("browser-action.svg"sv);
        if (command.has_value()) {
            auto required = command->required_contexts;
            if ((required & (Web::Interaction::BrowserCommandWindow | Web::Interaction::BrowserCommandActiveTab))
                && !m_custom_actions_allowed)
                item.enabled = false;
            if ((required & Web::Interaction::BrowserCommandHoveredLink) && !m_request.link_navigation.has_value())
                item.enabled = false;
            if ((required & Web::Interaction::BrowserCommandSelectedText) && !m_request.selected_text.has_value())
                item.enabled = false;
            if ((required & Web::Interaction::BrowserCommandImage) && m_request.kind != WebView::ContextMenuKind::Image)
                item.enabled = false;
            if ((required & Web::Interaction::BrowserCommandMedia) && m_request.kind != WebView::ContextMenuKind::Media)
                item.enabled = false;
        }
        break;
    }
    case Web::Interaction::RadialEntryKind::URL:
        item.kind = ItemKind::ShortcutURL;
        item.icon = fallback_icon("external-link.svg"sv);
        break;
    case Web::Interaction::RadialEntryKind::Submenu:
        item.kind = ItemKind::ShortcutSubmenu;
        item.icon = fallback_icon("folder.svg"sv);
        break;
    }

    if (!m_options.show_disabled && !item.enabled) {
        item.label.clear();
        item.tooltip.clear();
        item.icon = {};
        item.hidden_slot = true;
        item.enabled = false;
        item.shortcut = nullptr;
    }
    destination.append(AK::move(item));
}

void RadialMenuWidget::rebuild_home_items(RadialHome home)
{
    auto home_iterator = m_homes.begin();
    for (; home_iterator != m_homes.end(); ++home_iterator) {
        if (home_iterator->id == home)
            break;
    }
    if (home_iterator == m_homes.end())
        return;

    home_iterator->items.clear();

    Vector<ActionID> native_action_ids;
    if (m_current_native_menu && m_options.include_chrome_menus) {
        for (auto* action : m_current_native_menu->actions()) {
            if (!action || action->isSeparator() || !action->isVisible() || (!m_options.show_disabled && !action->isEnabled()))
                continue;
            if (auto id = radial_action_id(*action); id.has_value())
                native_action_ids.append(*id);
        }
    }

    for (auto const& shortcut : m_shortcuts) {
        auto builtin_home = radial_home_for_builtin_entry(shortcut.id.bytes_as_string_view(),
            shortcut.command.bytes_as_string_view(), shortcut.kind == Web::Interaction::RadialEntryKind::Command);
        auto shortcut_home = builtin_home.value_or(RadialHome::Shortcuts);
        if (shortcut_home != home)
            continue;
        auto native_equivalent_is_present = false;
        for (auto native_id : native_action_ids) {
            if (radial_builtin_alias_matches_native_action(shortcut.id.bytes_as_string_view(),
                    shortcut.command.bytes_as_string_view(),
                    shortcut.kind == Web::Interaction::RadialEntryKind::Command, native_id)) {
                native_equivalent_is_present = true;
                break;
            }
        }
        if (native_equivalent_is_present)
            continue;
        append_shortcut_item(home_iterator->items, shortcut);
    }

    // Extend the built-in Tabs branch without rewriting saved menus or
    // duplicating commands the user already placed elsewhere.
    if (home == RadialHome::TabsAndStacks
        && (!home_iterator->items.is_empty() || (m_options.include_chrome_menus && m_custom_actions_allowed))) {
        static Shortcut const actions[] {
            { .id = "tabs-new"_string, .label = ak_string_from_qstring(QObject::tr("New tab")), .command = "COMMAND_NEW_TAB"_string, .contexts = {}, .children = {} },
            { .id = "tabs-reopen"_string, .label = ak_string_from_qstring(QObject::tr("Reopen closed tab")), .command = "COMMAND_TAB_REOPEN_RECENTLY_CLOSED"_string, .contexts = {}, .children = {} },
            { .id = "tabs-duplicate"_string, .label = ak_string_from_qstring(QObject::tr("Duplicate tab")), .command = "COMMAND_TAB_DUPLICATE"_string, .contexts = {}, .children = {} },
            { .id = "tabs-pin"_string, .label = ak_string_from_qstring(QObject::tr("Toggle pin")), .command = "COMMAND_TAB_TOGGLE_PIN"_string, .contexts = {}, .children = {} },
            { .id = "tabs-mute"_string, .label = ak_string_from_qstring(QObject::tr("Toggle mute")), .command = "COMMAND_TAB_TOGGLE_MUTE"_string, .contexts = {}, .children = {} },
            { .id = "tabs-rename"_string, .label = ak_string_from_qstring(QObject::tr("Rename tab")), .command = "COMMAND_TAB_RENAME"_string, .contexts = {}, .children = {} },
            { .id = "tabs-create-stack"_string, .label = ak_string_from_qstring(QObject::tr("Create stack")), .command = "COMMAND_TAB_CREATE_STACK"_string, .contexts = {}, .children = {} },
        };
        for (auto const& action : actions) {
            if (!std::any_of(m_shortcuts.begin(), m_shortcuts.end(), [&](auto const& entry) { return entry.command == action.command && context_matches(entry, m_request); }))
                append_shortcut_item(home_iterator->items, action);
        }
    }
}

void RadialMenuWidget::rebuild_root_items()
{
    m_items.clear();
    m_homes.clear();
    for (size_t index = 0; index < radial_home_count(); ++index)
        m_homes.append({ radial_home_descriptor(index).id, {} });

    for (auto const& home : m_homes)
        rebuild_home_items(home.id);

    if (m_current_native_menu && m_options.include_chrome_menus)
        append_native_menu_items(m_items, *m_current_native_menu);

    auto has_visible_items = [](Vector<Item> const& items) {
        for (auto const& child : items) {
            if (!child.hidden_slot)
                return true;
        }
        return false;
    };

    if (style_flattens_menu(m_options.style)) {
        // Flattened styles show no category/folder nodes: every command is reachable flat.
        for (auto const& home : m_homes) {
            if (!has_visible_items(home.items))
                continue;
            for (auto const& child : home.items)
                m_items.append(child);
        }
        append_browser_controls();
        return;
    }

    for (auto& home : m_homes) {
        auto has_visible_item = false;
        for (auto const& child : home.items) {
            if (!child.hidden_slot) {
                has_visible_item = true;
                break;
            }
        }
        if (!has_visible_item)
            continue;

        if ((m_options.style == Web::Interaction::RadialMenuStyle::Web || m_options.style == Web::Interaction::RadialMenuStyle::HexRadial) && home.id != RadialHome::TabsAndStacks) {
            for (auto const& child : home.items)
                m_items.append(child);
            continue;
        }
        auto const& descriptor = radial_home_descriptor(home.id);
        Item item;
        item.kind = ItemKind::Category;
        item.home = home.id;
        auto plain_title = translated_ui_text(descriptor.title);
        item.label = plain_title;
        item.label.replace(QLatin1Char('&'), QStringLiteral("&&"));
        item.tooltip = plain_title;
        item.icon = fallback_icon(descriptor.icon);
        item.enabled = false;
        for (auto const& child : home.items) {
            if (!child.hidden_slot) {
                item.enabled = true;
                break;
            }
        }
        m_items.append(AK::move(item));
    }
    append_browser_controls();
}

void RadialMenuWidget::append_browser_controls()
{
    if (!m_options.include_chrome_menus || !m_custom_actions_allowed)
        return;

    if (parentWidget() && parentWidget()->window()->findChild<QMenu*>("LadybirdMenu")) {
        Item menu;
        menu.kind = ItemKind::MainMenu;
        menu.label = tr("Main menu");
        menu.icon = command_icon("COMMAND_TOGGLE_MENU_BAR"sv);
        m_items.append(AK::move(menu));
    }

    // Items reference these immutable shortcuts for the lifetime of the popup.
    static Shortcut const extras[] {
        { .id = "menu-open_downloads"_string, .label = ak_string_from_qstring(QObject::tr("Downloads")), .command = "COMMAND_OPEN_DOWNLOADS"_string, .contexts = {}, .children = {} },
        { .id = "menu-quick_download"_string, .label = ak_string_from_qstring(QObject::tr("Quick download")), .command = "COMMAND_QUICK_DOWNLOAD"_string, .contexts = {}, .children = {} },
        { .id = "menu-page_find"_string, .label = ak_string_from_qstring(QObject::tr("Find in page")), .command = "COMMAND_PAGE_FIND"_string, .contexts = {}, .children = {} },
        { .id = "menu-page_toggle_bookmark"_string, .label = ak_string_from_qstring(QObject::tr("Toggle bookmark")), .command = "COMMAND_PAGE_TOGGLE_BOOKMARK"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_history"_string, .label = ak_string_from_qstring(QObject::tr("History")), .command = "COMMAND_OPEN_HISTORY"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_bookmarks"_string, .label = ak_string_from_qstring(QObject::tr("Bookmarks")), .command = "COMMAND_OPEN_BOOKMARKS"_string, .contexts = {}, .children = {} },
        { .id = "menu-page_zoom_in"_string, .label = ak_string_from_qstring(QObject::tr("Zoom in")), .command = "COMMAND_PAGE_ZOOM_IN"_string, .contexts = {}, .children = {} },
        { .id = "menu-page_zoom_out"_string, .label = ak_string_from_qstring(QObject::tr("Zoom out")), .command = "COMMAND_PAGE_ZOOM_OUT"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_customizations"_string, .label = ak_string_from_qstring(QObject::tr("Scripts && styles")), .command = "COMMAND_OPEN_CUSTOMIZATIONS"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_task_manager"_string, .label = ak_string_from_qstring(QObject::tr("Task manager")), .command = "COMMAND_OPEN_TASK_MANAGER"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_new_window"_string, .label = ak_string_from_qstring(QObject::tr("New window")), .command = "COMMAND_OPEN_NEW_WINDOW"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_new_private_window"_string, .label = ak_string_from_qstring(QObject::tr("Private window")), .command = "COMMAND_OPEN_NEW_PRIVATE_WINDOW"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_magic_box"_string, .label = ak_string_from_qstring(QObject::tr("Magic box")), .command = "COMMAND_OPEN_MAGIC_BOX"_string, .contexts = {}, .children = {} },
        { .id = "menu-page_toggle_force_dark"_string, .label = ak_string_from_qstring(QObject::tr("Force dark mode")), .command = "COMMAND_PAGE_TOGGLE_FORCE_DARK"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_blocking_settings"_string, .label = ak_string_from_qstring(QObject::tr("Ad blocking")), .command = "COMMAND_OPEN_BLOCKING_SETTINGS"_string, .contexts = {}, .children = {} },
        { .id = "menu-site_toggle_content_blocker"_string, .label = ak_string_from_qstring(QObject::tr("Toggle blocker")), .command = "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"_string, .contexts = {}, .children = {} },
        { .id = "menu-site_toggle_userscripts"_string, .label = ak_string_from_qstring(QObject::tr("Toggle scripts")), .command = "COMMAND_SITE_TOGGLE_USERSCRIPTS"_string, .contexts = {}, .children = {} },
        { .id = "menu-site_toggle_user_styles"_string, .label = ak_string_from_qstring(QObject::tr("Toggle styles")), .command = "COMMAND_SITE_TOGGLE_USER_STYLES"_string, .contexts = {}, .children = {} },
        { .id = "menu-page_zoom_reset"_string, .label = ak_string_from_qstring(QObject::tr("Reset zoom")), .command = "COMMAND_PAGE_ZOOM_RESET"_string, .contexts = {}, .children = {} },
        { .id = "menu-add_bookmark_all_tabs"_string, .label = ak_string_from_qstring(QObject::tr("Bookmark all tabs")), .command = "COMMAND_ADD_BOOKMARK_ALL_TABS"_string, .contexts = {}, .children = {} },
        { .id = "menu-toggle_bookmarks_bar"_string, .label = ak_string_from_qstring(QObject::tr("Bookmarks bar")), .command = "COMMAND_TOGGLE_BOOKMARKS_BAR"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_settings"_string, .label = ak_string_from_qstring(QObject::tr("Settings")), .command = "COMMAND_OPEN_SETTINGS"_string, .contexts = {}, .children = {} },
        { .id = "menu-open_permissions_settings"_string, .label = ak_string_from_qstring(QObject::tr("Permissions")), .command = "COMMAND_OPEN_PERMISSIONS_SETTINGS"_string, .contexts = {}, .children = {} },
        { .id = "menu-page_site_settings"_string, .label = ak_string_from_qstring(QObject::tr("Site settings")), .command = "COMMAND_PAGE_SITE_SETTINGS"_string, .contexts = {}, .children = {} },
        { .id = "menu-toggle_fullscreen"_string, .label = ak_string_from_qstring(QObject::tr("Fullscreen")), .command = "COMMAND_TOGGLE_FULLSCREEN"_string, .contexts = {}, .children = {} },
        { .id = "menu-toggle_devtools"_string, .label = ak_string_from_qstring(QObject::tr("Developer tools")), .command = "COMMAND_TOGGLE_DEVTOOLS"_string, .contexts = {}, .children = {} },
        { .id = "menu-hibernate_background_tabs"_string, .label = ak_string_from_qstring(QObject::tr("Hibernate others")), .command = "COMMAND_HIBERNATE_BACKGROUND_TABS"_string, .contexts = {}, .children = {} },
        { .id = "menu-toggle_sidebar"_string, .label = ak_string_from_qstring(QObject::tr("Sidebar")), .command = "COMMAND_TOGGLE_SIDEBAR"_string, .contexts = {}, .children = {} },
        { .id = "menu-toggle_menu_bar"_string, .label = ak_string_from_qstring(QObject::tr("Menu bar")), .command = "COMMAND_TOGGLE_MENU_BAR"_string, .contexts = {}, .children = {} },
        { .id = "menu-collect_links_from_selection"_string, .label = ak_string_from_qstring(QObject::tr("Collect links")), .command = "COMMAND_COLLECT_LINKS_FROM_SELECTION"_string, .contexts = { "selection"_string }, .children = {} },
        { .id = "menu-download_all_files_from_selection"_string, .label = ak_string_from_qstring(QObject::tr("Download files")), .command = "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"_string, .contexts = { "selection"_string }, .children = {} },
        { .id = "menu-download_all_media_from_selection"_string, .label = ak_string_from_qstring(QObject::tr("Download media")), .command = "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION"_string, .contexts = { "selection"_string }, .children = {} },
        { .id = "menu-copy_all_links_from_selection"_string, .label = ak_string_from_qstring(QObject::tr("Copy links")), .command = "COMMAND_COPY_ALL_LINKS_FROM_SELECTION"_string, .contexts = { "selection"_string }, .children = {} },
        { .id = "menu-copy_all_media_urls_from_selection"_string, .label = ak_string_from_qstring(QObject::tr("Copy media URLs")), .command = "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION"_string, .contexts = { "selection"_string }, .children = {} },
        { .id = "menu-open_all_links_from_selection"_string, .label = ak_string_from_qstring(QObject::tr("Open links")), .command = "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"_string, .contexts = { "selection"_string }, .children = {} },
        { .id = "menu-download_hovered_link"_string, .label = ak_string_from_qstring(QObject::tr("Download link")), .command = "COMMAND_DOWNLOAD_HOVERED_LINK"_string, .contexts = { "link"_string }, .children = {} },
        { .id = "menu-save_hovered_link_as"_string, .label = ak_string_from_qstring(QObject::tr("Save link as")), .command = "COMMAND_SAVE_HOVERED_LINK_AS"_string, .contexts = { "link"_string }, .children = {} },
    };
    for (auto const& extra : extras) {
        if (!context_matches(extra, m_request))
            continue;
        auto native_id = radial_native_action_for_command(extra.command.bytes_as_string_view());
        if (native_id.has_value() && std::any_of(m_items.begin(), m_items.end(), [&](auto const& item) {
                return !item.hidden_slot && item.action && radial_action_id(*item.action) == native_id;
            }))
            continue;
        if (std::none_of(m_shortcuts.begin(), m_shortcuts.end(), [&](auto const& entry) { return entry.command == extra.command && context_matches(entry, m_request); }))
            append_shortcut_item(m_items, extra);
    }
}

// Keep custom shortcuts and native actions where the user placed them.
// Folder children are copies of available built-ins, never saved to the profile.
void RadialMenuWidget::group_web_controls()
{
    struct Group {
        StringView title;
        Vector<StringView> commands;
    };
    static Group const groups[] {
        { "Downloads"sv, { "COMMAND_OPEN_DOWNLOADS"sv, "COMMAND_QUICK_DOWNLOAD"sv, "COMMAND_COLLECT_LINKS_FROM_SELECTION"sv, "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"sv, "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION"sv, "COMMAND_DOWNLOAD_HOVERED_LINK"sv, "COMMAND_SAVE_HOVERED_LINK_AS"sv } },
        { "Bookmarks"sv, { "COMMAND_OPEN_BOOKMARKS"sv, "COMMAND_PAGE_TOGGLE_BOOKMARK"sv, "COMMAND_ADD_BOOKMARK_ALL_TABS"sv, "COMMAND_TOGGLE_BOOKMARKS_BAR"sv } },
        { "Zoom"sv, { "COMMAND_PAGE_ZOOM_IN"sv, "COMMAND_PAGE_ZOOM_OUT"sv, "COMMAND_PAGE_ZOOM_RESET"sv } },
        { "Site controls"sv, { "COMMAND_PAGE_SITE_SETTINGS"sv, "COMMAND_OPEN_PERMISSIONS_SETTINGS"sv, "COMMAND_OPEN_BLOCKING_SETTINGS"sv, "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"sv } },
        { "Scripts && styles"sv, { "COMMAND_OPEN_CUSTOMIZATIONS"sv, "COMMAND_SITE_TOGGLE_USERSCRIPTS"sv, "COMMAND_SITE_TOGGLE_USER_STYLES"sv } },
        { "Windows"sv, { "COMMAND_OPEN_NEW_WINDOW"sv, "COMMAND_OPEN_NEW_PRIVATE_WINDOW"sv, "COMMAND_TOGGLE_FULLSCREEN"sv, "COMMAND_TOGGLE_SIDEBAR"sv, "COMMAND_TOGGLE_MENU_BAR"sv } },
        { "Tools"sv, { "COMMAND_OPEN_TASK_MANAGER"sv, "COMMAND_TOGGLE_DEVTOOLS"sv, "COMMAND_HIBERNATE_BACKGROUND_TABS"sv } },
        { "Selection"sv, { "COMMAND_COPY_ALL_LINKS_FROM_SELECTION"sv, "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION"sv, "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"sv } },
    };
    m_web_folders.clear_with_capacity();
    m_web_folders.ensure_capacity(std::size(groups));
    for (auto const& group : groups) {
        Shortcut folder;
        folder.kind = Web::Interaction::RadialEntryKind::Submenu;
        folder.id = MUST(String::from_utf8(group.commands.first()));
        folder.label = ak_string_from_qstring(translated_ui_text(group.title));
        for (auto command : group.commands) {
            for (size_t i = 0; i < m_items.size(); ++i) {
                auto const* entry = m_items[i].shortcut;
                if (!entry || entry->kind != Web::Interaction::RadialEntryKind::Command
                    || entry->command.bytes_as_string_view() != command)
                    continue;
                auto id = entry->id.bytes_as_string_view();
                if (!id.starts_with("menu-"sv) && !radial_home_for_builtin_entry(id, command, true).has_value())
                    continue;
                folder.children.append(*entry);
                m_items.remove(i);
                break;
            }
        }
        if (folder.children.is_empty())
            continue;
        m_web_folders.append(AK::move(folder));
        auto const& stored = m_web_folders.last();
        if (stored.children.size() == 1) {
            append_shortcut_item(m_items, stored.children.first());
            continue;
        }
        append_shortcut_item(m_items, stored);
        m_items.last().icon = command_icon(group.commands.first());
    }
}

void RadialMenuWidget::rebuild_items()
{
    m_items.clear();
    if (m_current_home.has_value()) {
        rebuild_home_items(*m_current_home);
        for (auto const& home : m_homes) {
            if (home.id == *m_current_home) {
                m_items = home.items;
                break;
            }
        }
    } else if (m_levels.is_empty()) {
        rebuild_root_items();
        if ((m_options.style == Web::Interaction::RadialMenuStyle::Web || m_options.style == Web::Interaction::RadialMenuStyle::HexRadial) && m_options.include_chrome_menus && m_custom_actions_allowed)
            group_web_controls();
    } else if (m_current_native_menu && m_options.include_chrome_menus) {
        append_native_menu_items(m_items, *m_current_native_menu);
    } else if (m_current_shortcuts) {
        for (auto const& shortcut : *m_current_shortcuts)
            append_shortcut_item(m_items, shortcut);
    }

    m_items.remove_all_matching([](auto const& item) { return item.hidden_slot; });
    refresh_action_connections();
}

// Keep the root in place while navigating a branch. Deeper branches reuse
// the outer track, so nesting never grows the popup beyond the screen.
void RadialMenuWidget::layout_outer_ring(QRectF const& safe)
{
    auto limit = std::min(safe.width(), safe.height()) / 2;
    bool hex = m_options.style == Web::Interaction::RadialMenuStyle::HexRadial;
    auto depth = hex ? 124.0 : std::clamp(m_options.node_size + 44.0, 84.0, 128.0);
    auto outer = std::min(limit, m_root_wheel.wheel_radius + depth);
    auto inner = outer - depth;
    if (inner < std::max(80.0, m_options.dead_zone + 36.0))
        return; // Keep the compact replacement layout on tiny screens.

    // Large custom folders already have a complete wheel. Use it when
    // the outer track cannot fit readable sectors.
    auto count = static_cast<int>(m_items.size());
    if (count > (hex ? static_cast<int>(6 * (inner + depth / 2) / 132) : std::max(4, static_cast<int>(2 * pi * inner / 92))))
        return;
    m_inner_radius = inner;
    m_geometry = {};
    m_geometry.wheel_radius = outer;
    auto anchor = m_root_wheel.center;
    m_geometry.center = { std::clamp(anchor.x(), safe.left() + outer, safe.right() - outer),
        std::clamp(anchor.y(), safe.top() + outer, safe.bottom() - outer) };
    m_geometry.bounds = QRectF(m_geometry.center - QPointF(outer, outer), QSizeF(2 * outer, 2 * outer));
    m_geometry.page_size = count;
    auto step = (m_options.clockwise ? 360.0 : -360.0) / count;
    auto sweep = count == 1 ? 90.0 : step;
    QRectF outside(-outer, -outer, outer * 2, outer * 2);
    QRectF inside(-inner, -inner, inner * 2, inner * 2);
    for (int i = 0; i < count; ++i) {
        auto angle = m_options.start_angle + i * step;
        auto radians = angle * pi / 180;
        auto target = m_geometry.center + QPointF(std::cos(radians), std::sin(radians)) * (inner + depth / 2);
        if (hex) {
            // Discrete satellites, with space between their hit regions.
            auto axis = (angle + 30) * pi / 180;
            auto point = QPointF(std::cos(axis), std::sin(axis)) * (inner + depth / 2);
            QPainterPath cell;
            cell.addPolygon(hex_cell(point, 104, m_options.start_angle));
            cell.closeSubpath();
            m_sectors.append(cell);
            target = m_geometry.center + point;
        }
        auto size = std::min(depth - 8, 96.0);
        QRectF rect(0, 0, size, size);
        rect.moveCenter(target);
        m_geometry.nodes.append({ i, rect, target, angle });
        if (hex)
            continue;
        QPainterPath sector;
        sector.arcMoveTo(outside, -angle + sweep / 2);
        sector.arcTo(outside, -angle + sweep / 2, -sweep);
        sector.arcTo(inside, -angle - sweep / 2, sweep);
        sector.closeSubpath();
        m_sectors.append(sector);
    }
}

void RadialMenuWidget::paint_outer_ring(QPainter& painter, QPointF center)
{
    painter.save();
    painter.translate(center);
    auto text = palette().color(QPalette::WindowText);
    auto accent = Theme::accent();
    auto button = palette().color(QPalette::Button);
    auto surface = palette().color(QPalette::Window);
    bool hex = m_options.style == Web::Interaction::RadialMenuStyle::HexRadial;
    auto scale = m_inner_radius / m_root_wheel.wheel_radius;
    qreal previous = -1;
    for (qsizetype i = 0; i < m_root_wheel.nodes.size(); ++i) {
        auto const& node = m_root_wheel.nodes[i];
        auto const& item = m_root_items[node.item_index];
        if (item.hidden_slot)
            continue;
        auto point = (node.target_center - m_root_wheel.center) * scale;
        auto distance = QLineF(QPointF(), point).length();
        if (!hex && m_options.show_connections && std::abs(previous - distance) > .5) {
            painter.setPen(QPen(palette().color(QPalette::Mid), 1));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QPointF(), distance, distance);
            previous = distance;
        }
        bool selected = node.item_index == m_root_branch;
        auto radius = node.rect.width() * scale * .5;
        painter.setPen(QPen(selected ? accent : palette().color(QPalette::Mid), selected ? 2.5 : 1.0));
        painter.setBrush(surface);
        if (hex)
            painter.drawPolygon(hex_cell(point, radius * 2, m_options.start_angle));
        else
            painter.drawEllipse(point, radius, radius);
        painter.setBrush(button);
        if (hex)
            painter.drawPolygon(hex_cell(point, radius * 2, m_options.start_angle));
        else
            painter.drawEllipse(point, radius, radius);
        if (!hex && !selected && item.enabled) {
            painter.setPen(QPen(QColor::fromRgb(open_clank_accents[node.item_index % open_clank_accents.size()]), 2));
            painter.drawArc(QRectF(point - QPointF(radius, radius), QSizeF(radius * 2, radius * 2)), 35 * 16, 110 * 16);
        }
        auto ink = selected ? accent : text;
        if (!selected)
            ink.setAlpha(item.enabled ? 175 : 90);
        QRectF glyph(0, 0, radius, radius);
        glyph.moveCenter(point);
        if (radial_shows_icons() && !item.icon.isNull())
            paint_palette_icon(painter, m_geometry.nodes.size() + i, item.icon, glyph.toAlignedRect(), ink);
        else {
            painter.setPen(ink);
            painter.drawText(glyph.adjusted(-radius / 2, 0, radius / 2, 0), Qt::AlignCenter,
                painter.fontMetrics().elidedText(item.label, Qt::ElideRight, qRound(2 * radius)));
        }
    }

    for (qsizetype i = 0; i < m_sectors.size(); ++i) {
        auto const& node = m_geometry.nodes[i];
        auto const& item = m_items[node.item_index];
        bool active = node.item_index == m_hovered_item && item.enabled;
        auto ink = item.enabled ? text : palette().color(QPalette::Disabled, QPalette::WindowText);
        auto edge = hex ? QColor::fromRgb(open_clank_accents[i % open_clank_accents.size()]) : palette().color(QPalette::Mid);
        painter.setPen(QPen(edge, hex ? 3 : 1));
        painter.setBrush(active ? palette().color(QPalette::Highlight) : hex ? surface : button);
        painter.drawPath(m_sectors[i]);
        if (active)
            ink = palette().color(QPalette::HighlightedText);
        painter.save();
        painter.setClipPath(m_sectors[i], Qt::IntersectClip);
        auto point = node.target_center - m_geometry.center;
        auto show_icon = radial_shows_icons() && !item.icon.isNull();
        auto show_label = radial_shows_labels() || !show_icon;
        if (show_icon) {
            QRectF glyph(0, 0, 24, 24);
            glyph.moveCenter(point - QPointF(0, show_label ? 17 : 0));
            paint_palette_icon(painter, i, item.icon, glyph.toAlignedRect(), ink);
        }
        painter.setPen(ink);
        if (show_label) {
            auto label = item.label;
            if (item.checked)
                label.prepend(QStringLiteral("✓ "));
            if (item.submenu || item.kind == ItemKind::ShortcutSubmenu)
                label.append(QStringLiteral(" ›"));
            auto box = node.rect.translated(-m_geometry.center);
            box.setHeight(show_icon ? 40 : 60);
            box.moveCenter(point + QPointF(0, show_icon ? 16 : 0));
            painter.drawText(box, Qt::AlignCenter | Qt::TextWordWrap | Qt::TextHideMnemonic, label);
        } else if (item.checked || item.submenu || item.kind == ItemKind::ShortcutSubmenu) {
            painter.drawText(node.rect.translated(-m_geometry.center), Qt::AlignHCenter | Qt::AlignBottom,
                item.checked ? QStringLiteral("✓") : QStringLiteral("›"));
        }
        painter.restore();
    }
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(accent, 2));
    if (!hex)
        painter.drawEllipse(QPointF(), m_inner_radius, m_inner_radius);
    painter.restore();
}

// Each expansion prepends its children. Resolve edges against the displaced
// nodes, including the branches that were already open before this one.
int RadialMenuWidget::web_parent_index(int index) const
{
    if (!m_web_children)
        return -1;
    auto offset = m_web_children;
    if (index < offset)
        return offset + m_root_branch;
    for (size_t i = m_web_layers.size(); i > 0; --i) {
        auto const& layer = m_web_layers[i - 1];
        offset += layer.children;
        if (index < offset)
            return offset + layer.branch;
    }
    return -1;
}

void RadialMenuWidget::layout_web(QRectF const& safe)
{
    auto branch = !m_levels.is_empty();
    if (!branch) {
        m_root_branch = -1;
        m_root_items = m_items;
        m_root_wheel = m_geometry;
    }
    if (m_items.is_empty() || (branch && (m_root_branch < 0
        || m_root_wheel.nodes.size() != static_cast<int>(m_root_items.size()))))
        return;
    auto options = m_options;
    options.show_labels = radial_shows_labels();
    auto count = static_cast<int>(m_items.size());
    auto total = count + (branch ? static_cast<int>(m_root_items.size()) : 0);
    auto radius = std::max(16.0, options.dead_zone) + 4;
    if (safe.width() < 2 * radius || safe.height() < 2 * radius)
        return;

    RadialLayoutGeometry grid;
    grid.center = { std::clamp<qreal>(m_global_anchor.x(), safe.left() + radius, safe.right() - radius),
        std::clamp<qreal>(m_global_anchor.y(), safe.top() + radius, safe.bottom() - radius) };
    grid.bounds = QRectF(grid.center - QPointF(radius, radius), QSizeF(radius * 2, radius * 2));
    // A deterministic spiral keeps frequent actions close to the cursor. Test
    // the orb and its actual caption separately so short labels can interlock.
    if (!branch) {
        auto size = std::max(24.0, options.node_size);
        auto gap = std::max(5.0, (options.ring_gap - size) * .35);
        auto turn = (options.clockwise ? 1 : -1) * pi * (3 - std::sqrt(5.0));
        auto metrics = fontMetrics();
        QVector<QRectF> occupied { grid.bounds.adjusted(-gap, -gap, gap, gap) };
        auto fits = [&](QRectF const& rect) {
            return safe.contains(rect) && std::none_of(occupied.begin(), occupied.end(), [&](auto const& other) { return rect.intersects(other); });
        };
        auto first = std::max(radius + size / 2 + gap, options.radius * .76);
        for (int i = 0; i < count; ++i) {
            auto label_width = std::min(std::max(size, options.label_width), metrics.horizontalAdvance(m_items[i].label) + 16.0);
            // Golden-angle samples progress from the hub outwards. Offset
            // each search to keep longer spokes out of nearer buttons.
            for (int k = 0; k < 1600; ++k) {
                auto angle = options.start_angle * pi / 180 + (k + i * 5) * turn;
                auto distance = std::sqrt(first * first + k * size * size * .25);
                auto point = grid.center + QPointF(1.19 * std::cos(angle), std::sin(angle)) * distance;
                QRectF orb(0, 0, size, size);
                orb.moveCenter(point);
                if (!fits(orb))
                    continue;
                QRectF caption(point.x() - label_width / 2, orb.bottom() + 3, label_width, 24);
                if (options.show_labels && !fits(caption))
                    continue;
                occupied.append(orb.adjusted(-gap, -gap, gap, gap));
                grid.bounds = grid.bounds.united(orb);
                if (options.show_labels) {
                    occupied.append(caption.adjusted(-6, -5, 6, 5));
                    grid.bounds = grid.bounds.united(caption);
                }
                grid.nodes.append({ i, orb, point, angle * 180 / pi });
                break;
            }
            if (grid.nodes.size() <= i)
                break;
        }
        if (grid.nodes.size() == count) {
            grid.page_size = count;
            grid.bounds = grid.bounds.adjusted(-options.label_width / 2, -8, options.label_width / 2, 8).intersected(safe);
            m_geometry = AK::move(grid);
            m_root_wheel = m_geometry;
            return;
        }
    }

    // Dense fallback and spare slots for displaced ancestors. Shrink labels
    // before buttons and remove the old 72-slot ceiling.
    auto hub = branch ? m_root_wheel.center : grid.center;
    grid.center = hub;
    grid.bounds = QRectF(hub - QPointF(radius, radius), QSizeF(radius * 2, radius * 2));
    for (auto scale : { 1.0, .85, .7, .55, .4 }) {
        grid.nodes.clear();
        auto size = std::max(24.0, options.node_size * scale);
        auto width = options.show_labels ? std::max(size, options.label_width * scale) : size;
        auto dx = width + 10;
        auto dy = size + (options.show_labels ? 35 : 8);
        for (auto y = safe.top() + 4; y + dy <= safe.bottom(); y += dy) {
            for (auto x = safe.left() + 4; x + dx <= safe.right(); x += dx) {
                if (QRectF(x, y, dx, dy).intersects(grid.bounds))
                    continue;
                QPointF point(x + dx / 2, y + size / 2);
                QRectF rect(0, 0, size, size);
                rect.moveCenter(point);
                grid.nodes.append({ 0, rect, point, 0 });
            }
        }
        if (grid.nodes.size() >= total) {
            options.node_size = size;
            if (options.show_labels)
                m_options.label_width = options.label_width = width;
            break;
        }
    }
    if (grid.nodes.size() < total)
        return;
    auto nearest = [](QPointF point, qreal weight) {
        auto distance = [point, weight](auto const& node) {
            auto delta = node.target_center - point;
            return std::hypot(delta.x(), delta.y() * weight);
        };
        return [distance](auto const& a, auto const& b) {
            return distance(a) < distance(b);
        };
    };
    std::stable_sort(grid.nodes.begin(), grid.nodes.end(), nearest(grid.center, 1.45));
    auto footprint = [&](RadialNodeGeometry const& node) {
        auto rect = node.rect;
        if (options.show_labels) {
            rect.setWidth(std::max(options.label_width, rect.width()));
            rect.moveCenter(node.target_center);
            rect.setBottom(rect.bottom() + 27);
        }
        return rect.adjusted(-4, -3, 4, 3);
    };
    if (branch) {
        auto roots = m_root_wheel.nodes;
        for (auto& root : roots) {
            root.rect.setSize(grid.nodes.first().rect.size());
            root.rect.moveCenter(root.target_center);
        }
        auto parent = m_parent_node_center;
        auto direction = parent - grid.center;
        auto angle = std::atan2(direction.y(), direction.x());
        auto metrics = fontMetrics();
        auto measured = [&](RadialNodeGeometry const& node, Item const& item) {
            auto bounds = footprint(node);
            if (options.show_labels) {
                auto width = metrics.horizontalAdvance(item.label) + 24.0;
                bounds.setWidth(std::min(bounds.width(), std::max(width, node.rect.width() + 8)));
                bounds.moveCenter({ node.target_center.x(), bounds.center().y() });
            }
            return bounds;
        };
        auto root_bounds = [&](RadialNodeGeometry const& node) { return measured(node, m_root_items[node.item_index]); };
        auto leaf_bounds = [&](RadialNodeGeometry const& node) { return measured(node, m_items[node.item_index]); };
        auto occupied = [&](QRectF const& rect, auto const& nodes) {
            return std::any_of(nodes.begin(), nodes.end(), [&](auto const& node) {
                return leaf_bounds(node).adjusted(-6, -5, 6, 5).intersects(rect);
            });
        };

        // Test a few outward arcs, turning away from screen edges. Reserve
        // the hub and parent first. Only displaced neighbours have to move.
        QVector<RadialNodeGeometry> leaves;
        auto step = std::min(pi / 3, 2 * pi / std::max(8, count));
        auto size = std::max(24.0, options.node_size);
        auto distance = std::max(size + 10, options.submenu_distance * .68);
        // Start tight and grow only when captions or the hub need room.
        for (auto scale : { 1.0, 1.16, 1.34, 1.55, 1.8 }) {
            for (int turn : { 0, 1, -1, 2, -2, 3, -3, 4 }) {
                leaves.clear();
                for (int i = 0; i < count; ++i) {
                    auto theta = angle + turn * pi / 4 + (i - (count - 1) / 2.0) * step;
                    auto node = grid.nodes[i];
                    node.item_index = i;
                    node.target_center = parent + QPointF((options.show_labels ? 1.32 : 1) * std::cos(theta), std::sin(theta)) * (distance * scale);
                    node.rect.moveCenter(node.target_center);
                    auto rect = leaf_bounds(node);
                    if (!safe.contains(rect) || rect.intersects(grid.bounds)
                        || rect.intersects(root_bounds(roots[m_root_branch]))
                        || std::any_of(leaves.begin(), leaves.end(), [&](auto const& leaf) { return rect.intersects(leaf_bounds(leaf)); }))
                        break;
                    leaves.append(node);
                }
                if (leaves.size() == count)
                    break;
            }
            if (leaves.size() == count)
                break;
        }
        if (leaves.size() == count) {
            // Keep initial positions as spring origins. Find the closest
            // vacant slot beyond each impacted node, away from the parent.
            for (auto& root : roots) {
                if (root.item_index == m_root_branch || !occupied(root_bounds(root), leaves))
                    continue;
                auto best = std::numeric_limits<qreal>::max();
                QPointF target;
                auto outward = root.target_center - parent;
                auto consider = [&](RadialNodeGeometry const& slot) {
                    auto movement = slot.target_center - root.target_center;
                    auto score = std::hypot(movement.x(), movement.y());
                    if (QPointF::dotProduct(movement, outward) < 0)
                        score *= 4;
                    if (score >= best)
                        return;
                    auto rect = measured(slot, m_root_items[root.item_index]);
                    if (!safe.contains(rect) || rect.intersects(grid.bounds) || occupied(rect, leaves))
                        return;
                    for (auto const& other : roots) {
                        if (&root != &other && rect.intersects(root_bounds(other)))
                            return;
                    }
                    best = score;
                    target = slot.target_center;
                };
                for (auto const& slot : grid.nodes)
                    consider(slot);
                // Look for smaller displacements between lattice sites.
                for (int j = 0; j < 12; ++j) {
                    auto theta = j * pi / 6;
                    for (int distance = 24; distance < best && distance <= 192; distance += 24) {
                        auto slot = root;
                        slot.target_center += QPointF(std::cos(theta), std::sin(theta)) * distance;
                        slot.rect.moveCenter(slot.target_center);
                        consider(slot);
                    }
                }
                if (best == std::numeric_limits<qreal>::max()) {
                    leaves.clear();
                    break;
                }
                root.target_center = target;
                root.rect.moveCenter(target);
            }
        }
        if (leaves.size() != count) {
            // Repack displaced ancestors into distinct slots, preserving the
            // branch first. Slicing off the first N slots loses that invariant
            // after the first expansion.
            auto free = grid.nodes;
            auto place = [&](auto& root) {
                auto slot = std::min_element(free.begin(), free.end(), nearest(root.target_center, 1.0));
                root.target_center = slot->target_center;
                root.rect = slot->rect;
                free.erase(slot);
            };
            place(roots[m_root_branch]);
            for (auto& root : roots) {
                if (root.item_index != m_root_branch)
                    place(root);
            }
            std::stable_sort(free.begin(), free.end(), nearest(parent, 1.0));
            leaves = free.first(count);
        }
        grid.nodes = AK::move(leaves);
        grid.nodes.append(roots);
        grid.bounds = grid.bounds.united(m_root_wheel.bounds);
        m_web_children = count;
        // Measure settled targets once. Spring motion must not move the exit boundary.
        auto origin = roots[m_root_branch].target_center;
        m_web_reach = 0;
        for (int i = 0; i < count; ++i) {
            auto const& node = grid.nodes[i];
            m_web_reach = std::max(m_web_reach, QLineF(origin, node.target_center).length() + node.rect.width() / 2);
        }
        m_web_reach += m_options.hysteresis;
        for (auto const& root : m_root_items)
            m_items.append(root);
    } else {
        grid.nodes.resize(count);
    }
    grid.page_size = total;
    int index = 0;
    for (auto& node : grid.nodes) {
        node.item_index = index++;
        grid.bounds = grid.bounds.united(footprint(node));
    }
    grid.bounds = grid.bounds.adjusted(-5, -6, 5, 6).intersected(safe);
    m_geometry = AK::move(grid);
    if (!branch)
        m_root_wheel = m_geometry;
}

void RadialMenuWidget::rebuild_geometry()
{
    m_web_children = 0;
    m_tinted_icons.clear();
    m_targets.clear();
    m_connection_paths.clear();
    auto* screen = QGuiApplication::screenAt(m_global_anchor);
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen) {
        m_geometry = {};
        return;
    }
    auto safe = QRectF(screen->availableGeometry());
    auto geometry_options = m_options;
    geometry_options.show_labels = radial_shows_labels();
    if (!m_web_children && !m_levels.is_empty() && !m_current_branch_title.isEmpty() && m_options.style != Web::Interaction::RadialMenuStyle::HexRadial) {
        auto title_width = std::clamp<qreal>(QFontMetrics(font()).horizontalAdvance(m_current_branch_title) + 18, 72.0, 220.0);
        auto center_radius = std::max<qreal>(16.0, m_options.dead_zone);
        auto title_bottom = center_radius + 2.0 + 19.0;
        geometry_options.dead_zone = std::max(geometry_options.dead_zone, std::hypot(title_width / 2.0, title_bottom));
    }
    m_geometry = RadialMenuGeometry::calculate(safe, m_global_anchor, static_cast<int>(m_items.size()),
        geometry_options, m_page, !m_levels.is_empty(), m_parent_node_center, m_parent_origin);
    m_pressed_item = -1;
    m_sectors.clear();
    if (m_options.style == Web::Interaction::RadialMenuStyle::Web)
        layout_web(safe);
    if (m_options.style == Web::Interaction::RadialMenuStyle::TrueRadial || m_options.style == Web::Interaction::RadialMenuStyle::HexRadial) {
        if (m_levels.is_empty()) {
            m_root_wheel = m_geometry;
            m_root_items = m_items;
            m_root_branch = -1;
        } else if (m_root_wheel.wheel_radius > 0 && !m_items.is_empty()) {
            layout_outer_ring(safe);
        }
    }
    m_tinted_icons.resize(m_geometry.nodes.size() + (m_sectors.isEmpty() ? 0 : m_root_wheel.nodes.size()));
    if (!m_web_children && m_sectors.isEmpty() && m_options.show_connections)
        m_connection_paths = RadialMenuGeometry::connection_paths(m_geometry, m_options);
    if (m_geometry.page_size > 0)
        m_page = m_geometry.first_visible_index / m_geometry.page_size;
    if (!m_web_children && !m_levels.is_empty() && !m_current_branch_title.isEmpty() && m_options.style != Web::Interaction::RadialMenuStyle::HexRadial)
        m_geometry.bounds = m_geometry.bounds.united(branch_title_global_rect());
    if (m_geometry.bounds.isEmpty())
        m_geometry.bounds = safe;
    setGeometry(QRect(m_geometry.bounds.topLeft().toPoint(), m_geometry.bounds.size().toSize()));

    auto radius = std::max(16.0, m_options.dead_zone);
    bool paged = m_geometry.page_size > 0 && static_cast<int>(m_items.size()) > m_geometry.page_size;
    auto diameter = qRound(radius * (paged ? 1.25 : 1.75));
    auto center = m_geometry.center.toPoint() - geometry().topLeft();
    QRect buddy_bounds(0, 0, diameter, diameter);
    buddy_bounds.moveCenter(center - QPoint(0, paged ? qRound(radius * .20) : 0));
    m_buddy->setGeometry(buddy_bounds);
    setAccessibleDescription(center_label());

    m_offsets.clear();
    m_velocities.clear();
    for (qsizetype index = 0; index < m_geometry.nodes.size(); ++index) {
        m_offsets.append(QPointF(0, 0));
        m_velocities.append(QPointF(0, 0));
    }
    update_translucent_silhouette_mask();
}

void RadialMenuWidget::refresh_action_connections()
{
    for (auto const& connection : m_action_connections)
        QObject::disconnect(connection);
    m_action_connections.clear();
    QVector<QAction*> observed_actions;
    auto observe = [&](Item const& item) {
        if (!item.action || observed_actions.contains(item.action))
            return;
        observed_actions.append(item.action);
        m_action_connections.append(QObject::connect(item.action, &QAction::changed, this, [this] {
            rebuild_items();
            rebuild_geometry();
            m_hovered_item = -1;
            m_submenu_timer.stop();
            m_selection_anchor = m_last_pointer;
            m_pointer_moved_since_anchor = false;
            update();
        }));
        m_action_connections.append(QObject::connect(item.action, &QObject::destroyed, this, [this] {
            rebuild_items();
            rebuild_geometry();
            m_hovered_item = -1;
            m_submenu_timer.stop();
            m_selection_anchor = m_last_pointer;
            m_pointer_moved_since_anchor = false;
            update();
        }));
    };
    for (auto const& home : m_homes) {
        for (auto const& item : home.items)
            observe(item);
    }
    for (auto const& item : m_items)
        observe(item);
}

void RadialMenuWidget::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    auto clipped_to_opaque = ChromeStyle::shows_opaque_pixels_only(*this);
    auto dynamic_silhouette = property("ladybird_dynamic_translucent_window_shape").toBool();
    auto opaque_card_fallback = clipped_to_opaque && !dynamic_silhouette;
    auto opaque_silhouette_fallback = clipped_to_opaque && dynamic_silhouette;

    painter.setCompositionMode(QPainter::CompositionMode_Source);
    auto clear_color = opaque_card_fallback ? palette().color(QPalette::Window) : QColor(Qt::transparent);
    if (opaque_card_fallback)
        clear_color.setAlpha(255);
    painter.fillRect(rect(), clear_color);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

    painter.setRenderHint(QPainter::Antialiasing, !opaque_card_fallback);
    painter.setRenderHint(QPainter::TextAntialiasing, !opaque_card_fallback);
    painter.setOpacity((opaque_card_fallback || opaque_silhouette_fallback) ? 1.0 : m_options.menu_opacity);

    auto center = m_geometry.center - QPointF(geometry().topLeft());
    auto paint_rim = [&](qreal radius) {
        painter.save();
        painter.setBrush(Qt::NoBrush);
        auto r = radius - 2;
        auto span = 360.0 / open_clank_accents.size();
        auto gap = 180.0 / r;
        for (size_t i = 0; i < open_clank_accents.size(); ++i) {
            painter.setPen(QPen(QColor::fromRgb(open_clank_accents[i]), 2, Qt::SolidLine, Qt::RoundCap));
            painter.drawArc(QRectF(center.x() - r, center.y() - r, 2 * r, 2 * r), qRound(i * span * 16), qRound((span - gap) * 16));
        }
        painter.restore();
    };
    if (m_geometry.wheel_radius > 0) {
        painter.setPen(QPen(palette().color(QPalette::Mid), 1));
        painter.setBrush(palette().color(QPalette::Window));
        bool hex = m_options.style == Web::Interaction::RadialMenuStyle::HexRadial;
        if (!hex)
            painter.drawEllipse(center, m_geometry.wheel_radius - 0.5, m_geometry.wheel_radius - 0.5);
        painter.setBrush(Qt::NoBrush);
        if (!m_sectors.isEmpty()) {
            paint_outer_ring(painter, center);
        } else if (!hex && m_options.show_connections) {
            qreal previous_radius = -1;
            for (auto const& node : m_geometry.nodes) {
                auto radius = QLineF(m_geometry.center, node.target_center).length();
                if (std::abs(radius - previous_radius) < 0.5)
                    continue;
                painter.drawEllipse(center, radius, radius);
                previous_radius = radius;
            }
        }
        if (!hex)
            paint_rim(m_geometry.wheel_radius);
    } else if (m_options.show_connections) {
        QPainterPath tether;
        tether.moveTo(center);
        tether.lineTo(QPointF(m_global_anchor - geometry().topLeft()));
        painter.setPen(QPen(palette().color(QPalette::Highlight), 1.4));
        painter.drawPath(tether);
    }

    if (m_web_children && m_options.show_connections) {
        for (int pass = 0; pass < 2; ++pass) {
            painter.setPen(QPen(pass ? QColor(255, 188, 54) : palette().color(QPalette::Mid),
                opaque_silhouette_fallback ? 5.0 : (pass ? 2.2 : 1.4), Qt::SolidLine, Qt::RoundCap));
            for (qsizetype i = 0; i < m_geometry.nodes.size(); ++i) {
                bool child = i < m_web_children;
                if ((child || i == m_web_children + m_root_branch) != (pass == 1))
                    continue;
                auto source = web_parent_index(i);
                painter.drawLine(source >= 0 ? targets_for_node(source).rendered_node.center() : center, targets_for_node(i).rendered_node.center());
            }
        }
    }
    if (!m_web_children && !m_geometry.wheel_radius && opaque_silhouette_fallback && m_options.show_connections && !m_geometry.nodes.isEmpty()) {
        painter.setPen(QPen(palette().color(QPalette::Mid), 5.0, Qt::SolidLine, Qt::RoundCap));
        for (qsizetype index = 0; index < m_geometry.nodes.size(); ++index) {
            if (is_hidden_slot(m_geometry.nodes[index].item_index))
                continue;
            auto target_rect = targets_for_node(index).rendered_node;
            QPainterPath connector;
            connector.moveTo(center);
            connector.lineTo(target_rect.center());
            painter.drawPath(connector);
        }
    } else if (!m_web_children && !m_geometry.wheel_radius && m_options.show_connections && m_options.layout == Web::Interaction::RadialMenuLayout::Petals
        && !m_geometry.nodes.isEmpty()) {
        painter.setPen(QPen(palette().color(QPalette::Mid), 1.2));
        for (qsizetype index = 0; index < m_geometry.nodes.size(); ++index) {
            if (is_hidden_slot(m_geometry.nodes[index].item_index))
                continue;
            auto target_rect = targets_for_node(index).rendered_node;
            painter.drawLine(center, target_rect.center());
        }
    } else if (!m_connection_paths.isEmpty()) {
        painter.save();
        painter.translate(center);
        auto wheel = m_options.layout == Web::Interaction::RadialMenuLayout::Wheel;
        painter.setPen(QPen(palette().color(QPalette::Mid), wheel ? 0.8 : 1.2));
        for (qsizetype index = 0; index < m_connection_paths.size(); ++index) {
            if (is_hidden_slot(m_geometry.nodes[index].item_index))
                continue;
            if (wheel) {
                auto shade = palette().color(index % 2 ? QPalette::Button : QPalette::AlternateBase);
                shade.setAlpha(opaque_card_fallback ? 255 : 210);
                painter.setBrush(shade);
            }
            painter.drawPath(m_connection_paths[index]);
        }
        painter.restore();
    } else if (!m_web_children && !m_geometry.wheel_radius && m_options.show_connections && m_options.layout == Web::Interaction::RadialMenuLayout::Spiral
        && m_geometry.nodes.size() > 1) {
        QPainterPath spiral;
        spiral.moveTo(center);
        for (auto const& node : m_geometry.nodes) {
            if (!is_hidden_slot(node.item_index))
                spiral.lineTo(node.target_center - QPointF(geometry().topLeft()));
        }
        painter.setPen(QPen(palette().color(QPalette::Mid), 1.2));
        painter.drawPath(spiral);
    }

    struct Caption {
        QRectF rect;
        QString text;
        QColor color;
        QColor background;
    };
    Vector<Caption> captions;

    for (qsizetype i = 0; m_sectors.isEmpty() && i < m_geometry.nodes.size(); ++i) {
        auto const& geometry = m_geometry.nodes[i];
        auto content_index = geometry.item_index;
        if (is_hidden_slot(content_index))
            continue;
        if (content_index < 0 || static_cast<size_t>(content_index) >= m_items.size())
            continue;
        auto const& targets = targets_for_node(i);
        auto node_rect = targets.rendered_node;
        auto hovered = content_index == m_hovered_item;

        auto enabled = true;
        auto checked = false;
        QString label;
        QString tooltip;
        QIcon icon;
        auto const& item = m_items[content_index];
        if (item.hidden_slot)
            continue;
        label = item.label;
        tooltip = item.tooltip;
        icon = item.icon;
        enabled = item.enabled;
        checked = item.checked;

        auto surface = palette().color(QPalette::Window);
        auto composite_on_surface = [&](QColor color) {
            auto alpha = color.alphaF();
            auto base = surface;
            return QColor::fromRgbF(color.redF() * alpha + base.redF() * (1 - alpha),
                color.greenF() * alpha + base.greenF() * (1 - alpha),
                color.blueF() * alpha + base.blueF() * (1 - alpha), 1.0);
        };
        auto accent = QColor::fromRgb(open_clank_accents[std::max(0, content_index - m_web_children) % open_clank_accents.size()]);
        bool parent = m_web_children && content_index == m_web_children + m_root_branch;
        if (parent || content_index < m_web_children)
            accent = QColor(255, 188, 54);
        auto active = hovered && enabled;
        auto ink = QColor(28, 30, 35);
        auto background = active ? accent : composite_on_surface(palette().color(QPalette::Button));
        auto rim = enabled ? accent : palette().color(QPalette::Mid);
        auto labels_only = m_options.view_mode == Web::Interaction::RadialMenuViewMode::Labels;
        if (!labels_only) {
            painter.setPen(QPen(surface, 2));
            painter.setBrush(background);
            auto track = node_rect.adjusted(3, 3, -3, -3);
            bool hex = m_options.style == Web::Interaction::RadialMenuStyle::HexRadial;
            if (hex) {
                painter.setPen(QPen(active ? ink : rim, checked ? 3 : 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawPolygon(hex_cell(node_rect.center(), node_rect.width(), m_options.start_angle));
            } else {
                painter.drawEllipse(node_rect.adjusted(1, 1, -1, -1));
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(palette().color(QPalette::Mid), 1));
                painter.drawEllipse(track);
            }
            if (enabled) {
                if (!hex) {
                    painter.setPen(QPen(active ? ink : rim, checked ? 3 : 2, Qt::SolidLine, Qt::RoundCap));
                    if (checked || active || parent)
                        painter.drawEllipse(track);
                    else
                        painter.drawArc(track, 35 * 16, 110 * 16);
                }
            }
            if (item.submenu || item.kind == ItemKind::Category || item.kind == ItemKind::ShortcutSubmenu) {
                painter.save();
                auto size = node_rect.width();
                painter.translate(node_rect.center() + QPointF(size * .27, size * .27));
                painter.scale(size / 54, size / 54);
                painter.setPen(QPen(surface, 1.5));
                painter.setBrush(rim);
                painter.drawEllipse(QPointF(), 6.0, 6.0);
                painter.setPen(QPen(ink, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                QPointF marks[] { { -1, -2.5 }, { 1.5, 0 }, { -1, 2.5 } };
                painter.drawPolyline(marks, 3);
                painter.restore();
            }
        }
        auto muted_text_color = [&](QColor const& background_color) {
            auto color = palette().color(QPalette::Disabled, QPalette::WindowText);
            if (std::abs(color.lightnessF() - background_color.lightnessF()) < 0.28)
                color = palette().color(QPalette::WindowText);
            color.setAlphaF(std::min<qreal>(color.alphaF(), 0.78));
            return color;
        };
        if (!labels_only && radial_shows_icons() && !icon.isNull()) {
            auto icon_rect = node_rect.adjusted(node_rect.width() * 0.24, node_rect.height() * 0.24,
                -node_rect.width() * 0.24, -node_rect.height() * 0.24);
            if (item.tint_icon || active) {
                auto icon_color = palette().color(QPalette::ButtonText);
                if (!enabled)
                    icon_color = muted_text_color(background);
                else if (active)
                    icon_color = ink;
                paint_palette_icon(painter, i, icon, icon_rect.toAlignedRect(), icon_color);
            } else {
                painter.save();
                if (!enabled)
                    painter.setOpacity(painter.opacity() * 0.68);
                icon.paint(&painter, icon_rect.toAlignedRect());
                painter.restore();
            }
        }
        if (shows_caption(content_index) && !label.isEmpty()) {
            auto label_rect = caption_surface(targets.rendered_caption, label, painter.fontMetrics());
            auto elided_label = painter.fontMetrics().elidedText(label, Qt::ElideRight,
                std::max(0, static_cast<int>(label_rect.width()) - 10), Qt::TextHideMnemonic);
            auto caption_background = active ? accent : surface;
            if (checked && !hovered)
                caption_background = composite_on_surface(palette().color(QPalette::AlternateBase));
            auto text_color = palette().color(QPalette::WindowText);
            if (!enabled)
                text_color = muted_text_color(caption_background);
            else if (active)
                text_color = ink;
            captions.append(Caption { label_rect, AK::move(elided_label), text_color, caption_background });
        }
    }

    // Caption pills are part of the menu surface on both composited and
    // opaque-X11 paths. Paint every backing before any text so neighboring
    // targets cannot cut through a caption.
    for (auto const& caption : captions) {
        painter.setPen(QPen(palette().color(QPalette::Mid), 0.8));
        painter.setBrush(caption.background);
        painter.drawRoundedRect(caption.rect.adjusted(-3, -1, 3, 1), 12, 12);
    }
    for (auto const& caption : captions) {
        painter.setPen(caption.color);
        painter.drawText(caption.rect, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextHideMnemonic,
            caption.text);
    }

    auto center_radius = std::max(16.0, m_options.dead_zone);
    painter.setPen(QPen(palette().color(QPalette::Highlight), 1.4));
    painter.setBrush(palette().color(QPalette::Window));
    if (m_options.style == Web::Interaction::RadialMenuStyle::HexRadial && !m_geometry.nodes.isEmpty()) {
        auto width = m_sectors.isEmpty() ? m_geometry.nodes.first().rect.width()
                                         : m_root_wheel.nodes.first().rect.width() * m_inner_radius / m_root_wheel.wheel_radius;
        painter.drawPolygon(hex_cell(center, width, m_options.start_angle));
    } else {
        painter.drawEllipse(center, center_radius, center_radius);
        paint_rim(center_radius);
    }
    painter.setPen(palette().color(QPalette::WindowText));
    if (!m_web_children && !m_levels.is_empty() && !m_current_branch_title.isEmpty() && m_options.style != Web::Interaction::RadialMenuStyle::HexRadial) {
        auto title_rect = branch_title_global_rect().translated(-QPointF(geometry().topLeft()));
        auto title_color = palette().color(QPalette::Window);
        title_color.setAlpha(255);
        painter.setPen(QPen(palette().color(QPalette::Mid), 0.8));
        painter.setBrush(title_color);
        painter.drawRoundedRect(title_rect, 6, 6);
        painter.setPen(palette().color(QPalette::WindowText));
        auto title = painter.fontMetrics().elidedText(
            m_current_branch_title, Qt::ElideRight, static_cast<int>(title_rect.width() - 10), Qt::TextHideMnemonic);
        painter.drawText(title_rect.adjusted(5, 0, -5, 0), Qt::AlignCenter | Qt::TextHideMnemonic, title);
    }
    if (m_geometry.page_size > 0) {
        auto page_count = (static_cast<int>(m_items.size()) + m_geometry.page_size - 1) / m_geometry.page_size;
        if (page_count > 1) {
            painter.save();
            auto page_font = painter.font();
            page_font.setPixelSize(qMin(painter.fontMetrics().height(), qRound(center_radius * .48)));
            painter.setFont(page_font);
            painter.drawText(QRectF(center.x() - center_radius, center.y() + center_radius * .36, center_radius * 2, center_radius * .55),
                Qt::AlignCenter, center_label());
            painter.restore();
            painter.drawText(
                QRectF(center.x() - center_radius, center.y() - 11, 14, 22), Qt::AlignCenter, QStringLiteral("‹"));
            painter.drawText(
                QRectF(center.x() + center_radius - 14, center.y() - 11, 14, 22), Qt::AlignCenter, QStringLiteral("›"));
        }
    }
}

void RadialMenuWidget::mouseMoveEvent(QMouseEvent* event)
{
    m_last_pointer = event->globalPosition();
    // A single fast move can leave several nested flyouts. Keep the root
    // open and remap the pointer after each change to the popup bounds.
    while (m_web_children && !m_levels.is_empty()) {
        auto parent = m_web_children + m_root_branch;
        auto delta = m_last_pointer - m_geometry.nodes[parent].target_center;
        if (QPointF::dotProduct(delta, delta) <= m_web_reach * m_web_reach)
            break;
        auto hit = hit_test(mapFromGlobal(m_last_pointer));
        if (hit == parent || (hit >= 0 && hit < m_web_children))
            break;
        return_to_parent();
    }
    auto local = mapFromGlobal(m_last_pointer);
    m_buddy->look_at(local);
    if ((event->globalPosition() - m_selection_anchor).manhattanLength()
        >= std::max(4, QApplication::startDragDistance() / 2))
        m_pointer_moved_since_anchor = true;
    auto next_hover = hit_test(local);
    set_hovered_item(next_hover);
    event->accept();
}

void RadialMenuWidget::mousePressEvent(QMouseEvent* event)
{
    m_pressed_item = hit_test(event->position());
    // Crossing the root on the way to a wedge must never switch branches.
    // An explicit click can still select another visible root action.
    if (event->button() == Qt::MouseButton::LeftButton && !m_sectors.isEmpty()
        && m_options.selection_mode != Web::Interaction::RadialSelectionMode::Release) {
        auto point = (event->globalPosition() - m_geometry.center) * (m_root_wheel.wheel_radius / m_inner_radius);
        for (auto const& node : m_root_wheel.nodes) {
            auto const& item = m_root_items[node.item_index];
            if (!item.hidden_slot && item.enabled && wheel_hit(point - (node.target_center - m_root_wheel.center), node.rect.width(), m_options)) {
                m_pressed_item = -6 - node.item_index;
                break;
            }
        }
    }
    if (event->button() == Qt::MouseButton::LeftButton)
        event->accept();
    else if (event->button() == Qt::MouseButton::RightButton)
        event->accept();
    else
        event->ignore();
}

void RadialMenuWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MouseButton::LeftButton && m_pressed_item <= -6 && !m_sectors.isEmpty()) {
        auto index = -6 - m_pressed_item;
        m_pressed_item = -1;
        auto point = (event->globalPosition() - m_geometry.center) * (m_root_wheel.wheel_radius / m_inner_radius);
        for (auto const& node : m_root_wheel.nodes) {
            if (node.item_index != index || !wheel_hit(point - (node.target_center - m_root_wheel.center), node.rect.width(), m_options))
                continue;
            auto previous = m_root_items[index];
            auto collapse = index == m_root_branch;
            m_levels.shrink(1);
            return_to_parent();
            if (!collapse && static_cast<size_t>(index) < m_items.size()) {
                auto const& current = m_items[index];
                if (current.kind == previous.kind && current.home == previous.home && current.action == previous.action
                    && current.shortcut == previous.shortcut && !current.hidden_slot)
                    activate_item(index);
            }
            break;
        }
        event->accept();
        return;
    }
    auto released_item = hit_test(event->position());
    if (event->button() == Qt::MouseButton::RightButton) {
        if (m_pointer_moved_since_anchor
            && (released_item == page_previous || released_item == page_next || released_item == -3)) {
            activate_item(released_item);
        } else if (m_options.selection_mode != Web::Interaction::RadialSelectionMode::Click) {
            if (released_item >= 0 && m_pointer_moved_since_anchor)
                activate_item(released_item);
        }
    } else if (event->button() == Qt::MouseButton::LeftButton
        && m_options.selection_mode != Web::Interaction::RadialSelectionMode::Release) {
        if (released_item == page_previous || released_item == page_next || released_item == -3
            || (released_item >= 0 && released_item == m_pressed_item))
            activate_item(released_item);
    }
    m_pressed_item = -1;
    event->accept();
}

void RadialMenuWidget::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape) {
        cancel();
        event->accept();
        return;
    }
    if (event->modifiers().testFlag(Qt::ControlModifier) && event->key() == Qt::Key_Left) {
        page_by(-1);
        event->accept();
        return;
    }
    if (event->modifiers().testFlag(Qt::ControlModifier) && event->key() == Qt::Key_Right) {
        page_by(1);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Back || event->key() == Qt::Key_Left) {
        if (!m_levels.is_empty())
            return_to_parent();
        else
            cancel();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space) {
        if (m_hovered_item == page_previous || m_hovered_item == page_next || m_hovered_item == -3
            || m_hovered_item >= 0)
            activate_item(m_hovered_item);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Right && m_hovered_item >= 0) {
        if (static_cast<size_t>(m_hovered_item) < m_items.size()) {
            auto const& item = m_items[m_hovered_item];
            if (item.kind == ItemKind::Category || item.submenu || (item.kind == ItemKind::ShortcutSubmenu && item.shortcut))
                activate_item(m_hovered_item);
        }
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_PageDown) {
        page_by(1);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_PageUp) {
        page_by(-1);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab || event->key() == Qt::Key_Down
        || event->key() == Qt::Key_Up) {
        if (!m_geometry.nodes.isEmpty()) {
            auto backwards = event->key() == Qt::Key_Up || event->key() == Qt::Key_Backtab
                || (event->key() == Qt::Key_Tab && event->modifiers().testFlag(Qt::ShiftModifier));
            qsizetype current = -1;
            for (qsizetype index = 0; index < m_geometry.nodes.size(); ++index) {
                if (m_geometry.nodes[index].item_index == m_hovered_item) {
                    current = index;
                    break;
                }
            }
            auto count = m_geometry.nodes.size();
            auto next = current < 0 ? (backwards ? count - 1 : 0) : (current + (backwards ? count - 1 : 1)) % count;
            for (qsizetype visited = 0; visited < count; ++visited) {
                auto item_index = m_geometry.nodes[next].item_index;
                if (item_index >= 0 && static_cast<size_t>(item_index) < m_items.size()
                    && m_items[item_index].enabled) {
                    set_hovered_item(item_index);
                    break;
                }
                next = (next + (backwards ? count - 1 : 1)) % count;
            }
        }
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void RadialMenuWidget::wheelEvent(QWheelEvent* event)
{
    auto delta = event->angleDelta().y();
    if (delta != 0)
        page_by(delta < 0 ? 1 : -1);
    event->accept();
}

void RadialMenuWidget::hideEvent(QHideEvent* event)
{
    m_motion_timer.stop();
    m_submenu_timer.stop();
    m_pressed_item = -1;
    m_silhouette_mask_timer.stop();
    m_last_silhouette_mask = {};
    m_has_silhouette_blend_state = false;
#if defined(AK_OS_LINUX)
    clear_dynamic_translucent_window_shape(*this);
#endif
    QWidget::hideEvent(event);
}

bool RadialMenuWidget::event(QEvent* event)
{
    if (event->type() == QEvent::ThemeChange || event->type() == QEvent::StyleChange)
        m_tinted_icons.fill({}, m_geometry.nodes.size());
    if (event->type() == QEvent::KeyPress) {
        auto* key_event = static_cast<QKeyEvent*>(event);
        if (key_event->key() == Qt::Key_Tab || key_event->key() == Qt::Key_Backtab) {
            keyPressEvent(key_event);
            return true;
        }
    }
    if (event->type() == QEvent::UngrabMouse && isVisible()) {
        // A popup takes the grab from the originating view on purpose. The
        // controller owns cancellation policy.
        event->accept();
        return true;
    }
    return QWidget::event(event);
}

void RadialMenuWidget::set_hovered_item(int index)
{
    if (index == m_hovered_item)
        return;
    m_hovered_item = index;
    if (index >= 0 && static_cast<size_t>(index) < m_items.size()) {
        auto accessible_label = m_items[index].label;
        if (m_items[index].kind == ItemKind::Category)
            accessible_label.replace(QStringLiteral("&&"), QStringLiteral("&"));
        setAccessibleDescription(accessible_label);
        if (m_options.style == Web::Interaction::RadialMenuStyle::Web && shows_caption(index)
            && fontMetrics().horizontalAdvance(accessible_label) + 16 <= m_options.label_width)
            setToolTip({});
        else
            setToolTip(m_items[index].tooltip.isEmpty() ? accessible_label : m_items[index].tooltip);
    } else if (index == -3) {
        setAccessibleDescription(center_label());
        setToolTip(center_label());
    } else if (index == page_previous) {
        setAccessibleDescription(tr("Previous page"));
    } else if (index == page_next) {
        setAccessibleDescription(tr("Next page"));
    }
    schedule_submenu_if_needed(index);
    start_spring();
    update_translucent_silhouette_mask();
    update();
}

bool RadialMenuWidget::radial_shows_icons() const
{
    return m_options.view_mode != Web::Interaction::RadialMenuViewMode::Labels;
}

bool RadialMenuWidget::radial_shows_labels() const
{
    return m_options.view_mode != Web::Interaction::RadialMenuViewMode::Icons;
}

bool RadialMenuWidget::shows_caption(int item_index) const
{
    return radial_shows_labels() && (!m_geometry.wheel_radius || !m_options.hover_ring_labels
        || m_options.view_mode == Web::Interaction::RadialMenuViewMode::Labels || item_index == m_hovered_item);
}

bool RadialMenuWidget::is_hidden_slot(qsizetype item_index) const
{
    return item_index < 0 || static_cast<size_t>(item_index) >= m_items.size() || m_items[item_index].hidden_slot;
}

int RadialMenuWidget::hit_test(QPointF point) const
{
    auto local = point - (m_geometry.center - QPointF(geometry().topLeft()));
    for (qsizetype i = 0; i < m_sectors.size(); ++i) {
        if (m_sectors[i].contains(local))
            return m_geometry.nodes[i].item_index;
    }
    for (qsizetype index = m_geometry.nodes.size() - 1; m_sectors.isEmpty() && index >= 0; --index) {
        auto const& targets = targets_for_node(index);
        auto animated = m_options.animated_hit_targets || (m_web_children && m_motion_timer.isActive());
        auto const& target_rect = animated ? targets.rendered_node : targets.logical_node;
        auto const& caption = animated ? targets.rendered_caption : targets.logical_caption;
        auto item_index = m_geometry.nodes[index].item_index;
        if (item_index < 0 || static_cast<size_t>(item_index) >= m_items.size())
            continue;

        auto labels_only = m_options.view_mode == Web::Interaction::RadialMenuViewMode::Labels;
        auto hits_node = !labels_only && (m_geometry.wheel_radius > 0
                ? wheel_hit(point - target_rect.center(), target_rect.width(), m_options)
                : target_rect.contains(point));
        auto label_target = m_options.style == Web::Interaction::RadialMenuStyle::Web ? caption_surface(caption, m_items[item_index].label, fontMetrics()) : caption;
        auto hits_caption = shows_caption(item_index) && !m_items[item_index].label.isEmpty()
            && label_target.adjusted(-3, -1, 3, 1).contains(point);
        if (!hits_node && !hits_caption)
            continue;
        if (m_items[item_index].hidden_slot || (!m_geometry.wheel_radius && !m_items[item_index].enabled))
            return -1;
        return item_index;
    }
    auto center = m_geometry.center - QPointF(geometry().topLeft());
    auto page_count = m_geometry.page_size > 0
        ? (static_cast<int>(m_items.size()) + m_geometry.page_size - 1) / m_geometry.page_size
        : 1;
    if (page_count > 1) {
        auto radius = std::max(16.0, m_options.dead_zone);
        if (QRectF(center.x() - radius, center.y() - 11, 14, 22).contains(point))
            return page_previous;
        if (QRectF(center.x() + radius - 14, center.y() - 11, 14, 22).contains(point))
            return page_next;
    }
    if (QLineF(point, center).length() <= m_options.dead_zone)
        return -3;
    return -1;
}

void RadialMenuWidget::activate_item(int item_index)
{
    if (item_index == page_previous) {
        page_by(-1);
        return;
    }
    if (item_index == page_next) {
        page_by(1);
        return;
    }
    if (item_index == -3) {
        if (m_options.center_action == Web::Interaction::RadialCenterAction::Back)
            return_to_parent();
        else
            cancel();
        return;
    }
    if (item_index < 0 || static_cast<size_t>(item_index) >= m_items.size())
        return;

    if (m_web_children && item_index >= m_web_children) {
        auto root = item_index - m_web_children;
        auto previous = m_items[item_index];
        auto collapse = root == m_root_branch;
        return_to_parent();
        if (!collapse && static_cast<size_t>(root) < m_items.size()) {
            auto const& current = m_items[root];
            if (current.kind == previous.kind && current.home == previous.home && current.action == previous.action
                && current.shortcut == previous.shortcut)
                activate_item(root);
        }
        return;
    }
    auto const& item = m_items[item_index];
    if (!item.enabled)
        return;
    if (item.kind == ItemKind::MainMenu) {
        if (auto* menu = parentWidget()->window()->findChild<QMenu*>("LadybirdMenu"))
            QTimer::singleShot(0, menu, [menu, anchor = m_global_anchor] { menu->popup(anchor); });
        cancel();
        return;
    }
    if (m_levels.is_empty()) {
        m_root_branch = item_index;
    } else if (m_web_children && (item.submenu || item.kind == ItemKind::ShortcutSubmenu)) {
        m_web_layers.append({ AK::move(m_root_wheel), AK::move(m_root_items), m_root_branch, m_web_children });
        m_root_items = m_items;
        m_root_wheel = m_geometry;
        m_root_branch = item_index;
    }
    if (item.kind == ItemKind::Category && item.home.has_value()) {
        auto selected_home = item.home;
        auto selected_title = item.label;
        QPointF selected_center = m_geometry.center;
        for (auto const& node : m_geometry.nodes) {
            if (node.item_index == item_index) {
                selected_center = node.target_center;
                break;
            }
        }
        m_levels.append({ m_current_native_menu, m_current_shortcuts, m_current_home, m_current_branch_title, m_page,
            m_parent_node_center, m_parent_origin });
        m_current_home = selected_home;
        m_parent_node_center = selected_center;
        m_parent_origin = m_geometry.center;
        m_current_shortcuts = nullptr;
        m_current_branch_title = selected_title;
        m_page = 0;
        m_hovered_item = -1;
        m_submenu_timer.stop();
        m_selection_anchor = m_last_pointer;
        m_pointer_moved_since_anchor = false;
        rebuild_items();
        rebuild_geometry();
        seed_open_offsets(selected_center);
        start_spring();
        update();
        return;
    }
    QPointF selected_center = m_geometry.center;
    for (auto const& node : m_geometry.nodes) {
        if (node.item_index == item_index) {
            selected_center = node.target_center;
            break;
        }
    }
    if (item.submenu) {
        enter_native_menu(*item.submenu, item.label, selected_center, m_geometry.center);
        return;
    }
    if (item.kind == ItemKind::ShortcutSubmenu && item.shortcut) {
        enter_shortcut_menu(item.shortcut->children, item.label, selected_center, m_geometry.center);
        return;
    }
    if (item.kind == ItemKind::Back) {
        return_to_parent();
        return;
    }
    if (item.kind == ItemKind::Cancel) {
        cancel();
        return;
    }

    auto action = item.action;
    auto shortcut = item.shortcut ? Optional<Shortcut> { *item.shortcut } : Optional<Shortcut> {};
    QPointer<RadialMenuWidget> guard(this);
    m_motion_timer.stop();
    hide();
    if (!guard)
        return;
    if (action) {
        QTimer::singleShot(0, this, [guard, action] {
            if (!guard || !action || !action->isEnabled() || !guard->m_on_native_action)
                return;
            // A modal action can run deferred deletion of this widget before it returns.
            auto dispatch = AK::move(guard->m_on_native_action);
            dispatch(action.data());
        });
    } else if (shortcut.has_value()) {
        QTimer::singleShot(0, this, [guard, shortcut = shortcut.release_value()] {
            if (!guard || !guard->m_on_shortcut)
                return;
            auto dispatch = AK::move(guard->m_on_shortcut);
            dispatch(shortcut);
        });
    }
}

void RadialMenuWidget::return_to_parent()
{
    if (m_levels.is_empty()) {
        cancel();
        return;
    }
    auto previous = m_web_children ? m_geometry.nodes.sliced(m_web_children) : QVector<RadialNodeGeometry> {};
    auto level = m_levels.take_last();
    if (!m_web_layers.is_empty() && m_levels.size() == m_web_layers.size()) {
        auto layer = m_web_layers.take_last();
        m_root_wheel = AK::move(layer.geometry);
        m_root_items = AK::move(layer.items);
        m_root_branch = layer.branch;
    }
    m_selection_anchor = m_last_pointer;
    m_pointer_moved_since_anchor = false;
    m_hovered_item = -1;
    m_submenu_timer.stop();
    m_current_native_menu = level.native_menu;
    m_current_shortcuts = level.shortcuts;
    m_current_home = level.home;
    m_current_branch_title = level.branch_title;
    m_page = level.page;
    m_parent_node_center = level.parent_node_center;
    m_parent_origin = level.parent_origin;
    rebuild_items();
    rebuild_geometry();
    if (!previous.isEmpty() && previous.size() == m_geometry.nodes.size()) {
        for (qsizetype i = 0; i < previous.size(); ++i)
            m_offsets[i] = previous[i].target_center - m_geometry.nodes[i].target_center;
    } else {
        seed_open_offsets(m_parent_node_center);
    }
    start_spring();
    update();
}

void RadialMenuWidget::page_by(int delta)
{
    auto page_capacity = std::max(1, m_geometry.page_size);
    auto page_count = std::max(1, (static_cast<int>(m_items.size()) + page_capacity - 1) / page_capacity);
    auto next = std::clamp(m_page + delta, 0, page_count - 1);
    if (next == m_page)
        return;
    m_page = next;
    m_selection_anchor = m_last_pointer;
    m_pointer_moved_since_anchor = false;
    m_hovered_item = -1;
    m_submenu_timer.stop();
    rebuild_geometry();
    seed_open_offsets(m_global_anchor);
    start_spring();
    update();
}

void RadialMenuWidget::schedule_submenu_if_needed(int item_index)
{
    m_submenu_timer.stop();
    m_submenu_candidate = -1;
    if (item_index < 0 || static_cast<size_t>(item_index) >= m_items.size())
        return;
    auto const& item = m_items[item_index];
    if (!item.enabled || !(item.submenu || item.kind == ItemKind::Category || item.kind == ItemKind::ShortcutSubmenu))
        return;

    // Crossing an open ancestor must not toggle it closed. Other folders
    // use the same delayed activation as an unopened Web, even inside reach.
    if (m_web_children) {
        for (int ancestor = web_parent_index(0); ancestor >= 0; ancestor = web_parent_index(ancestor)) {
            if (item_index == ancestor)
                return;
        }
    }
    m_submenu_candidate = item_index;
    m_submenu_timer.start(static_cast<int>(m_options.submenu_delay_ms));
}

void RadialMenuWidget::submenu_dwell_timeout()
{
    if (m_submenu_candidate != m_hovered_item)
        return;
    activate_item(m_submenu_candidate);
}

void RadialMenuWidget::seed_open_offsets(QPointF origin)
{
    for (qsizetype index = 0; index < m_geometry.nodes.size() && index < m_offsets.size(); ++index) {
        if (m_web_children && index >= m_web_children) {
            m_offsets[index] = m_root_wheel.nodes[index - m_web_children].target_center - m_geometry.nodes[index].target_center;
            continue;
        }
        auto delta = origin - m_geometry.nodes[index].target_center;
        auto length = std::hypot(delta.x(), delta.y());
        if (length < 0.001) {
            auto angle = m_geometry.nodes[index].angle_degrees * pi / 180.0;
            delta = { std::cos(angle), std::sin(angle) };
            length = 1.0;
        }
        m_offsets[index] = delta / length * std::min<qreal>(m_web_children ? 42.0 : 36.0, length);
        m_velocities[index] = {};
    }
    update_translucent_silhouette_mask();
}

void RadialMenuWidget::start_spring()
{
    if (!should_use_motion()) {
        std::fill(m_offsets.begin(), m_offsets.end(), QPointF(0, 0));
        std::fill(m_velocities.begin(), m_velocities.end(), QPointF(0, 0));
        m_motion_timer.stop();
        refresh_translucent_silhouette_mask_now();
        update();
        return;
    }
    if (m_motion_timer.isActive())
        return;
    auto refresh_rate = screen() ? screen()->refreshRate() : 60.0;
    if (!std::isfinite(refresh_rate) || refresh_rate <= 0)
        refresh_rate = 60.0;
    auto frame_interval_ms = 1000.0 / std::clamp(refresh_rate, 30.0, 240.0);
    m_motion_clock.start();
    m_motion_timer.start(static_cast<int>(std::ceil(frame_interval_ms)));
}

void RadialMenuWidget::advance_spring()
{
    if (!isVisible() || m_offsets.isEmpty()) {
        m_motion_timer.stop();
        return;
    }
    auto web = m_options.style == Web::Interaction::RadialMenuStyle::Web;
    auto dt = std::clamp(m_motion_clock.restart() / 1000.0, 0.001, 0.04);
    if (web)
        dt *= 2;
    auto mass = std::max(0.2, m_options.mass);
    auto substeps = std::clamp(static_cast<int>(std::ceil(dt / 0.001)), 1, 40);
    auto step = dt / substeps;
    bool unsettled = false;
    for (qsizetype i = 0; i < m_offsets.size(); ++i) {
        auto offset = m_offsets[i];
        auto velocity = m_velocities[i];
        auto pointer = m_last_pointer - m_geometry.nodes[i].target_center;
        auto pointer_distance = std::hypot(pointer.x(), pointer.y());
        auto distance = std::max<qreal>(1, pointer_distance);
        bool leaf = i < m_web_children;
        auto stiffness = std::max(1.0, m_options.stiffness) * (leaf ? 1.65 : 1.0);
        QPointF equilibrium_offset;
        auto influence_radius = std::max<qreal>(1.0, m_options.node_size * 1.5);
        if (pointer_distance < influence_radius) {
            auto proximity = 1.0 - pointer_distance / influence_radius;
            auto displacement
                = std::clamp(m_options.attraction * 40.0 - m_options.repulsion * 32.0, -48.0, 48.0) * proximity;
            equilibrium_offset = pointer / distance * displacement;
        }
        auto interaction_force = equilibrium_offset * stiffness;
        for (int substep = 0; substep < substeps; ++substep) {
            auto acceleration = (-offset * stiffness - velocity * m_options.damping + interaction_force) / mass;
            if (!std::isfinite(acceleration.x()) || !std::isfinite(acceleration.y())) {
                offset = {};
                velocity = {};
                break;
            }
            velocity += acceleration * step;
            auto speed = std::hypot(velocity.x(), velocity.y());
            auto speed_limit = web ? 3600.0 : 1200.0;
            if (speed > speed_limit)
                velocity *= speed_limit / speed;
            offset += velocity * step;
            auto displacement = std::hypot(offset.x(), offset.y());
            auto limit = web ? 480.0 : 48.0;
            if (displacement > limit)
                offset *= limit / displacement;
        }
        m_velocities[i] = velocity;
        m_offsets[i] = offset;
        auto equilibrium_error = offset - equilibrium_offset;
        if (std::hypot(equilibrium_error.x(), equilibrium_error.y()) > 0.25
            || std::hypot(velocity.x(), velocity.y()) > 0.25)
            unsettled = true;
    }
    update_translucent_silhouette_mask();
    update();
    if (!unsettled) {
        m_motion_timer.stop();
        if (web)
            refresh_translucent_silhouette_mask_now();
    }
}

bool RadialMenuWidget::should_use_motion() const
{
    if (!m_sectors.isEmpty() || SystemAppearance::user_prefers_reduced_motion() || !m_options.motion_enabled)
        return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    if (m_options.respect_reduced_motion
        && QGuiApplication::styleHints()->accessibility()->motionPreference() == Qt::MotionPreference::ReducedMotion)
        return false;
#endif
    return true;
}

RadialMenuWidget::NodeTargets const& RadialMenuWidget::targets_for_node(qsizetype index) const
{
    auto viewport = geometry();
    if (m_targets.size() != m_geometry.nodes.size() || m_target_viewport != viewport) {
        m_target_viewport = viewport;
        m_targets.resize(m_geometry.nodes.size());
        for (qsizetype i = 0; i < m_targets.size(); ++i) {
            auto& target = m_targets[i];
            target.logical_node = m_geometry.nodes[i].rect.translated(-QPointF(viewport.topLeft()));
            target.logical_caption = rendered_caption_rect(target.logical_node);
            target.valid = false;
        }
    }
    auto& target = m_targets[index];
    auto offset = index < m_offsets.size() ? m_offsets[index] : QPointF {};
    auto hovered = m_geometry.nodes[index].item_index == m_hovered_item;
    if (target.valid && target.offset == offset && target.hovered == hovered)
        return target;
    target.offset = offset;
    target.hovered = hovered;
    target.valid = true;
    auto node_rect = target.logical_node.translated(offset);
    if (hovered) {
        auto scaled_size = node_rect.size() * m_options.hover_scale;
        auto node_center = node_rect.center();
        node_rect = QRectF(node_center.x() - scaled_size.width() / 2, node_center.y() - scaled_size.height() / 2,
            scaled_size.width(), scaled_size.height());
    }

    auto local_bounds = QRectF(rect());
    auto clamp_center = [](qreal center, qreal minimum, qreal maximum) {
        return minimum <= maximum ? std::clamp(center, minimum, maximum) : (minimum + maximum) / 2.0;
    };
    auto center = node_rect.center();
    center.setX(clamp_center(
        center.x(), local_bounds.left() + node_rect.width() / 2.0, local_bounds.right() - node_rect.width() / 2.0));
    center.setY(clamp_center(
        center.y(), local_bounds.top() + node_rect.height() / 2.0, local_bounds.bottom() - node_rect.height() / 2.0));
    node_rect.moveCenter(center);
    target.rendered_node = node_rect;
    target.rendered_caption = rendered_caption_rect(node_rect);
    return target;
}

QRectF RadialMenuWidget::rendered_caption_rect(QRectF const& node_rect) const
{
    auto label_width = std::max(node_rect.width(), m_options.label_width);
    label_width = std::min(label_width, static_cast<qreal>(std::max(0, width() - 8)));
    auto local_bounds = QRectF(rect());
    if (label_width <= 0 || local_bounds.height() < 24)
        return {};
    // Web already reserved the measured caption at its orb's center.
    // Clamping an imaginary full-width label would shift it into its neighbour.
    auto minimum_x = local_bounds.left() + label_width / 2.0;
    auto maximum_x = local_bounds.right() - label_width / 2.0;
    auto center_x
        = minimum_x <= maximum_x ? std::clamp(node_rect.center().x(), minimum_x, maximum_x) : local_bounds.center().x();
    if (m_options.style == Web::Interaction::RadialMenuStyle::Web)
        center_x = node_rect.center().x();
    auto top = m_options.view_mode == Web::Interaction::RadialMenuViewMode::Labels ? node_rect.center().y() - 12.0
                                                                                   : node_rect.bottom() + 3.0;
    top = std::clamp(top, local_bounds.top(), local_bounds.bottom() - 24.0);
    return QRectF(center_x - label_width / 2.0, top, label_width, 24.0);
}

QRegion RadialMenuWidget::opaque_silhouette_region() const
{
    QPainterPath silhouette;
    // Every component is opaque in the fallback mask. Overlapping paths must
    // therefore combine as a union rather than cancel under even-odd filling.
    silhouette.setFillRule(Qt::WindingFill);
    auto local_center = m_geometry.center - QPointF(geometry().topLeft());
    auto center_radius = std::max<qreal>(16.0, m_options.dead_zone);
    silhouette.addEllipse(local_center, center_radius, center_radius);
    if (!m_web_children && !m_levels.is_empty() && !m_current_branch_title.isEmpty() && m_options.style != Web::Interaction::RadialMenuStyle::HexRadial)
        silhouette.addRoundedRect(branch_title_global_rect().translated(-QPointF(geometry().topLeft())), 6, 6);

    QPainterPathStroker connector_stroker;
    connector_stroker.setCapStyle(Qt::RoundCap);
    connector_stroker.setWidth(5.0);
    if (m_geometry.wheel_radius > 0) {
        if (m_options.style == Web::Interaction::RadialMenuStyle::HexRadial) {
            auto const& wheel = m_sectors.isEmpty() ? m_geometry : m_root_wheel;
            if (wheel.nodes.isEmpty())
                return {};
            auto scale = m_sectors.isEmpty() ? 1.0 : m_inner_radius / wheel.wheel_radius;
            silhouette.addPolygon(hex_cell(local_center, wheel.nodes.first().rect.width() * scale, m_options.start_angle));
            for (auto const& cell : m_sectors)
                silhouette.addPath(cell.translated(local_center));
            if (!m_sectors.isEmpty()) {
                for (auto const& node : wheel.nodes)
                    silhouette.addPolygon(hex_cell(local_center + (node.target_center - wheel.center) * scale, node.rect.width() * scale, m_options.start_angle));
            }
        } else
            silhouette.addEllipse(local_center, m_geometry.wheel_radius, m_geometry.wheel_radius);
        if (!m_sectors.isEmpty())
            return QRegion(silhouette.toFillPolygon().toPolygon(), Qt::WindingFill);
    } else if (m_options.show_connections) {
        QPainterPath tether;
        tether.moveTo(local_center);
        tether.lineTo(QPointF(m_global_anchor - geometry().topLeft()));
        silhouette.addPath(connector_stroker.createStroke(tether));
    }

    for (qsizetype index = 0; index < m_geometry.nodes.size(); ++index) {
        auto const& node = m_geometry.nodes[index];
        if (is_hidden_slot(node.item_index))
            continue;
        auto const& targets = targets_for_node(index);
        auto node_rect = targets.rendered_node;
        if (m_options.view_mode != Web::Interaction::RadialMenuViewMode::Labels) {
            if (m_options.style == Web::Interaction::RadialMenuStyle::HexRadial)
                silhouette.addPolygon(hex_cell(node_rect.center(), node_rect.width(), m_options.start_angle));
            else
                silhouette.addEllipse(node_rect);
        }

        if (shows_caption(node.item_index) && node.item_index >= 0 && static_cast<size_t>(node.item_index) < m_items.size()
            && !m_items[node.item_index].label.isEmpty()) {
            auto label_rect = caption_surface(targets.rendered_caption, m_items[node.item_index].label, fontMetrics());
            silhouette.addRoundedRect(label_rect.adjusted(-3, -1, 3, 1), 12, 12);
        }

        if (!m_geometry.wheel_radius && m_options.show_connections) {
            QPainterPath connector;
            auto source = web_parent_index(index);
            connector.moveTo(source >= 0 ? targets_for_node(source).rendered_node.center() : local_center);
            connector.lineTo(node_rect.center());
            silhouette.addPath(connector_stroker.createStroke(connector));
        }
    }

    QRegion region;
    for (auto const& polygon : silhouette.toFillPolygons())
        region += QRegion(polygon.toPolygon(), Qt::WindingFill);
    return region;
}

void RadialMenuWidget::update_translucent_silhouette_mask()
{
#if defined(AK_OS_LINUX)
    constexpr int minimum_mask_update_interval_ms = 16;
    if (!isVisible() || !m_silhouette_mask_clock.isValid()
        || m_silhouette_mask_clock.elapsed() >= minimum_mask_update_interval_ms) {
        m_silhouette_mask_timer.stop();
        refresh_translucent_silhouette_mask_now();
        return;
    }

    // Physics can tick at 4ms, but native mask changes and compositor checks are
    // coalesced to at most about 60Hz.
    if (!m_silhouette_mask_timer.isActive())
        m_silhouette_mask_timer.start(
            std::max(1, minimum_mask_update_interval_ms - static_cast<int>(m_silhouette_mask_clock.elapsed())));
#endif
}

void RadialMenuWidget::refresh_translucent_silhouette_mask_now()
{
#if defined(AK_OS_LINUX)
    auto blends_with_background = translucent_window_blends_with_background(*this);
    QRegion shape;
    if (!blends_with_background)
        shape = opaque_silhouette_region();

    if (!m_has_silhouette_blend_state || blends_with_background != m_silhouette_blends_with_background
        || (!blends_with_background && shape != m_last_silhouette_mask)) {
        update_dynamic_translucent_window_shape(*this, shape, blends_with_background);
        m_silhouette_blends_with_background = blends_with_background;
        m_has_silhouette_blend_state = true;
        m_last_silhouette_mask = shape;
    }
    if (m_silhouette_mask_clock.isValid())
        m_silhouette_mask_clock.restart();
    else
        m_silhouette_mask_clock.start();
#endif
}

QRectF RadialMenuWidget::branch_title_global_rect() const
{
    auto width = std::clamp<qreal>(QFontMetrics(font()).horizontalAdvance(m_current_branch_title) + 18, 72.0, 220.0);
    auto center_radius = std::max<qreal>(16.0, m_options.dead_zone);
    return QRectF(m_geometry.center.x() - width / 2, m_geometry.center.y() + center_radius + 2, width, 19);
}

QString RadialMenuWidget::center_label() const
{
    if (m_geometry.page_size > 0) {
        auto page_count = (static_cast<int>(m_items.size()) + m_geometry.page_size - 1) / m_geometry.page_size;
        if (page_count > 1)
            return QStringLiteral("%1/%2").arg(m_page + 1).arg(page_count);
    }
    if (m_options.center_action == Web::Interaction::RadialCenterAction::Cancel)
        return tr("Cancel");
    if (!m_levels.is_empty())
        return tr("Back");
    return tr("Close");
}

} // namespace Ladybird
