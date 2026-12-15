/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/BuddyWidget.h>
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

#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#    include <QAccessibilityHints>
#endif

namespace Ladybird {

static constexpr qreal pi = 3.14159265358979323846;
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
    if (!entry.label.is_empty())
        return qstring_from_ak_string(entry.label);
    if (!entry.command.is_empty())
        return qstring_from_ak_string(entry.command);
    return qstring_from_ak_string(entry.url);
}

static bool style_flattens_menu(Web::Interaction::RadialMenuStyle style)
{
    return style == Web::Interaction::RadialMenuStyle::FullWeb
        || style == Web::Interaction::RadialMenuStyle::FullTrueRadial;
}

static QString elide_at_word_boundary(QFontMetrics const& metrics, QString const& text, int width)
{
    auto elided = metrics.elidedText(text, Qt::ElideRight, width, Qt::TextHideMnemonic);
    if (!elided.endsWith(QChar(0x2026)))
        return elided;

    auto prefix = elided.chopped(1).trimmed();
    auto last_space = prefix.lastIndexOf(QChar::Space);
    if (last_space <= 0)
        return elided;
    return prefix.left(last_space).trimmed() + QChar(0x2026);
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
            if (!action || action->isSeparator())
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

        auto const& descriptor = radial_home_descriptor(home.id);
        Item item;
        item.kind = ItemKind::Category;
        item.home = home.id;
        auto plain_title = qstring_from_ak_string(descriptor.title);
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
    } else if (m_current_native_menu && m_options.include_chrome_menus) {
        append_native_menu_items(m_items, *m_current_native_menu);
    } else if (m_current_shortcuts) {
        for (auto const& shortcut : *m_current_shortcuts)
            append_shortcut_item(m_items, shortcut);
    }

    refresh_action_connections();
}

void RadialMenuWidget::rebuild_geometry()
{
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
    if (!m_levels.is_empty() && !m_current_branch_title.isEmpty()) {
        auto title_width = std::clamp<qreal>(QFontMetrics(font()).horizontalAdvance(m_current_branch_title) + 18, 72.0, 220.0);
        auto center_radius = std::max<qreal>(16.0, m_options.dead_zone);
        auto title_bottom = center_radius + 2.0 + 19.0;
        geometry_options.dead_zone = std::max(geometry_options.dead_zone, std::hypot(title_width / 2.0, title_bottom));
    }
    m_geometry = RadialMenuGeometry::calculate(safe, m_global_anchor, static_cast<int>(m_items.size()),
        geometry_options, m_page, !m_levels.is_empty(), m_parent_node_center, m_parent_origin);
    m_tinted_icons.resize(m_geometry.nodes.size());
    if (m_options.show_connections)
        m_connection_paths = RadialMenuGeometry::connection_paths(m_geometry, m_options);
    if (m_geometry.page_size > 0)
        m_page = m_geometry.first_visible_index / m_geometry.page_size;
    if (!m_levels.is_empty() && !m_current_branch_title.isEmpty())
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
    if (m_geometry.wheel_radius > 0) {
        painter.setPen(QPen(palette().color(QPalette::Mid), 1));
        painter.setBrush(palette().color(QPalette::Window));
        painter.drawEllipse(center, m_geometry.wheel_radius - 0.5, m_geometry.wheel_radius - 0.5);
        painter.setBrush(Qt::NoBrush);
        if (m_options.show_connections) {
            qreal previous_radius = -1;
            for (auto const& node : m_geometry.nodes) {
                auto radius = QLineF(m_geometry.center, node.target_center).length();
                if (std::abs(radius - previous_radius) < 0.5)
                    continue;
                painter.drawEllipse(center, radius, radius);
                previous_radius = radius;
            }
        }
    } else if (m_options.show_connections) {
        QPainterPath tether;
        tether.moveTo(center);
        tether.lineTo(QPointF(m_global_anchor - geometry().topLeft()));
        painter.setPen(QPen(palette().color(QPalette::Highlight), 1.4));
        painter.drawPath(tether);
    }

    if (!m_geometry.wheel_radius && opaque_silhouette_fallback && m_options.show_connections && !m_geometry.nodes.isEmpty()) {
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
    } else if (!m_geometry.wheel_radius && m_options.show_connections && m_options.layout == Web::Interaction::RadialMenuLayout::Petals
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
    } else if (!m_geometry.wheel_radius && m_options.show_connections && m_options.layout == Web::Interaction::RadialMenuLayout::Spiral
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

    for (qsizetype i = 0; i < m_geometry.nodes.size(); ++i) {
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
        QColor background = composite_on_surface(palette().color(QPalette::Button));
        if (!enabled)
            background = composite_on_surface(palette().color(QPalette::Mid));
        if (hovered && enabled)
            background = composite_on_surface(palette().color(QPalette::Highlight));
        auto labels_only = m_options.view_mode == Web::Interaction::RadialMenuViewMode::Labels;
        if (!labels_only) {
            painter.setPen(QPen(palette().color(QPalette::Mid), 1));
            painter.setBrush(background);
            if (!m_geometry.wheel_radius && m_options.layout == Web::Interaction::RadialMenuLayout::Petals)
                painter.drawRoundedRect(node_rect, node_rect.width() * 0.32, node_rect.height() * 0.32);
            else
                painter.drawEllipse(node_rect);
            if (checked) {
                painter.setPen(QPen(palette().color(QPalette::Highlight), 2));
                painter.setBrush(Qt::NoBrush);
                painter.drawEllipse(node_rect.adjusted(3, 3, -3, -3));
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
            if (item.tint_icon) {
                auto icon_color = palette().color(QPalette::ButtonText);
                if (!enabled)
                    icon_color = muted_text_color(background);
                else if (hovered)
                    icon_color = palette().color(QPalette::HighlightedText);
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
            auto label_rect = targets.rendered_caption;
            auto elided_label
                = elide_at_word_boundary(painter.fontMetrics(), label, static_cast<int>(label_rect.width()));
            auto caption_background
                = hovered ? palette().color(QPalette::Highlight) : palette().color(QPalette::Window);
            if (checked && !hovered)
                caption_background = composite_on_surface(palette().color(QPalette::AlternateBase));
            auto text_color = palette().color(QPalette::WindowText);
            if (!enabled)
                text_color = muted_text_color(caption_background);
            else if (hovered)
                text_color = palette().color(QPalette::HighlightedText);
            captions.append(Caption { label_rect, AK::move(elided_label), text_color, caption_background });
        }
    }

    // Caption pills are part of the menu surface on both composited and
    // opaque-X11 paths. Paint every backing before any text so neighboring
    // targets cannot cut through a caption.
    for (auto const& caption : captions) {
        painter.setPen(QPen(palette().color(QPalette::Mid), 0.8));
        painter.setBrush(caption.background);
        painter.drawRoundedRect(caption.rect.adjusted(-3, -1, 3, 1), 5, 5);
    }
    for (auto const& caption : captions) {
        painter.setPen(caption.color);
        painter.drawText(caption.rect, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextHideMnemonic,
            caption.text);
    }

    auto center_radius = std::max(16.0, m_options.dead_zone);
    painter.setPen(QPen(palette().color(QPalette::Highlight), 1.4));
    painter.setBrush(palette().color(QPalette::Window));
    painter.drawEllipse(center, center_radius, center_radius);
    painter.setPen(palette().color(QPalette::WindowText));
    if (!m_levels.is_empty() && !m_current_branch_title.isEmpty()) {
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
    m_buddy->look_at(event->position());
    if ((event->globalPosition() - m_selection_anchor).manhattanLength()
        >= std::max(4, QApplication::startDragDistance() / 2))
        m_pointer_moved_since_anchor = true;
    auto next_hover = hit_test(event->position());
    set_hovered_item(next_hover);
    event->accept();
}

void RadialMenuWidget::mousePressEvent(QMouseEvent* event)
{
    m_pressed_item = hit_test(event->position());
    if (event->button() == Qt::MouseButton::LeftButton)
        event->accept();
    else if (event->button() == Qt::MouseButton::RightButton)
        event->accept();
    else
        event->ignore();
}

void RadialMenuWidget::mouseReleaseEvent(QMouseEvent* event)
{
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
            if (item.submenu || (item.kind == ItemKind::ShortcutSubmenu && item.shortcut))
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
    for (qsizetype index = m_geometry.nodes.size() - 1; index >= 0; --index) {
        auto const& targets = targets_for_node(index);
        auto const& target_rect = m_options.animated_hit_targets ? targets.rendered_node : targets.logical_node;
        auto const& caption = m_options.animated_hit_targets ? targets.rendered_caption : targets.logical_caption;
        auto item_index = m_geometry.nodes[index].item_index;
        if (item_index < 0 || static_cast<size_t>(item_index) >= m_items.size())
            continue;

        auto labels_only = m_options.view_mode == Web::Interaction::RadialMenuViewMode::Labels;
        auto hits_node = !labels_only && (m_geometry.wheel_radius > 0
            ? QLineF(point, target_rect.center()).length() <= target_rect.width() / 2
            : target_rect.contains(point));
        auto hits_caption = shows_caption(item_index) && !m_items[item_index].label.isEmpty()
            && caption.adjusted(-3, -1, 3, 1).contains(point);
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

    auto const& item = m_items[item_index];
    if (!item.enabled)
        return;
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
    auto level = m_levels.take_last();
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
    seed_open_offsets(m_parent_node_center);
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
    m_submenu_candidate = item_index;
    if (item_index >= 0 && static_cast<size_t>(item_index) < m_items.size()
        && (m_items[item_index].submenu || m_items[item_index].kind == ItemKind::Category
            || m_items[item_index].kind == ItemKind::ShortcutSubmenu))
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
        auto delta = origin - m_geometry.nodes[index].target_center;
        auto length = std::hypot(delta.x(), delta.y());
        if (length < 0.001) {
            auto angle = m_geometry.nodes[index].angle_degrees * pi / 180.0;
            delta = { std::cos(angle), std::sin(angle) };
            length = 1.0;
        }
        m_offsets[index] = delta / length * std::min<qreal>(36.0, length);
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
    auto dt = std::clamp(m_motion_clock.restart() / 1000.0, 0.001, 0.04);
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
        auto stiffness = std::max(1.0, m_options.stiffness);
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
            if (speed > 1200)
                velocity *= 1200 / speed;
            offset += velocity * step;
            auto displacement = std::hypot(offset.x(), offset.y());
            if (displacement > 48)
                offset *= 48 / displacement;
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
    if (!unsettled)
        m_motion_timer.stop();
}

bool RadialMenuWidget::should_use_motion() const
{
    if (SystemAppearance::user_prefers_reduced_motion() || !m_options.motion_enabled)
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
    auto minimum_x = local_bounds.left() + label_width / 2.0;
    auto maximum_x = local_bounds.right() - label_width / 2.0;
    auto center_x
        = minimum_x <= maximum_x ? std::clamp(node_rect.center().x(), minimum_x, maximum_x) : local_bounds.center().x();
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
    if (!m_levels.is_empty() && !m_current_branch_title.isEmpty())
        silhouette.addRoundedRect(branch_title_global_rect().translated(-QPointF(geometry().topLeft())), 6, 6);

    QPainterPathStroker connector_stroker;
    connector_stroker.setCapStyle(Qt::RoundCap);
    connector_stroker.setWidth(5.0);
    if (m_geometry.wheel_radius > 0) {
        silhouette.addEllipse(local_center, m_geometry.wheel_radius, m_geometry.wheel_radius);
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
            if (!m_geometry.wheel_radius && m_options.layout == Web::Interaction::RadialMenuLayout::Petals)
                silhouette.addRoundedRect(node_rect, node_rect.width() * 0.32, node_rect.height() * 0.32);
            else
                silhouette.addEllipse(node_rect);
        }

        if (shows_caption(node.item_index) && node.item_index >= 0 && static_cast<size_t>(node.item_index) < m_items.size()
            && !m_items[node.item_index].label.isEmpty()) {
            auto label_rect = targets.rendered_caption;
            silhouette.addRoundedRect(label_rect.adjusted(-3, -1, 3, 1), 5, 5);
        }

        if (!m_geometry.wheel_radius && m_options.show_connections) {
            QPainterPath connector;
            connector.moveTo(local_center);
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
