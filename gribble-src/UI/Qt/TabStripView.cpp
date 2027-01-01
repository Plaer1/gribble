/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/TorrentPicker.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/TabStripView.h>
#include <UI/Qt/Motion.h>
#include <UI/Qt/OpenClankAccents.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Theme.h>

#include <AK/NumericLimits.h>
#include <LibWebView/TabModel.h>

#include <QAbstractSpinBox>
#include <QAccessible>
#include <QAccessibleWidget>
#include <QApplication>
#include <QColor>
#include <QCursor>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QFrame>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygon>
#include <QPlainTextEdit>
#include <QPointer>
#include <QResizeEvent>
#include <QRectF>
#include <QScrollBar>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QTextEdit>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace Ladybird {

static constexpr int MINIMUM_HORIZONTAL_WIDTH_WITH_CLOSE = 72;
static constexpr int TAB_ICON_SLOT = 16;
static constexpr int COMPACT_TAB_WIDTH = 64;
static constexpr auto tab_drag_mime_type = "application/x-ladybird-tab-drag";

static QString show_on_screen_action()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    return QAccessibleActionInterface::showOnScreenAction();
#else
    return QObject::tr("Show on Screen");
#endif
}

class TabStripItemAccessible final : public QAccessibleInterface
    , public QAccessibleActionInterface {
public:
    TabStripItemAccessible(TabStripView& view, WebView::ModelItemId item)
        : m_view(view)
        , m_item(item)
        , m_accessible_object(new QObject)
    {
        QAccessible::registerAccessibleInterface(this);
    }

    virtual ~TabStripItemAccessible() override
    {
        delete m_accessible_object;
    }

    WebView::ModelItemId item_id() const { return m_item; }
    bool belongs_to(TabStripView const& view) const { return &m_view == &view; }

    bool isValid() const override { return m_view.index_of(m_item).has_value(); }
    QObject* object() const override { return m_accessible_object; }
    QWindow* window() const override
    {
        auto* parent_interface = QAccessible::queryAccessibleInterface(&m_view);
        return parent_interface ? parent_interface->window() : nullptr;
    }
    QAccessibleInterface* childAt(int x, int y) const override
    {
        auto item = m_view.accessible_item_at_global_position({ x, y });
        auto index = m_view.index_of(m_item);
        if (!item.has_value() || !index.has_value())
            return nullptr;
        auto child_index = m_view.index_of(item.value());
        if (!child_index.has_value() || m_view.m_projection[child_index.value()].parent_projection_index != index)
            return nullptr;
        return m_view.accessible_item(item.value());
    }

    QAccessibleInterface* parent() const override
    {
        auto index = m_view.index_of(m_item);
        if (index.has_value()) {
            auto parent_index = m_view.m_projection[index.value()].parent_projection_index;
            if (parent_index.has_value())
                return m_view.accessible_item(m_view.m_projection[parent_index.value()].id);
        }
        return QAccessible::queryAccessibleInterface(&m_view);
    }

    QAccessibleInterface* child(int child_index) const override
    {
        auto index = m_view.index_of(m_item);
        if (!index.has_value() || child_index < 0)
            return nullptr;
        auto const& children = m_view.m_projection[index.value()].child_projection_indexes;
        if (static_cast<size_t>(child_index) >= children.size())
            return nullptr;
        return m_view.accessible_item(m_view.m_projection[children[static_cast<size_t>(child_index)]].id);
    }

    QAccessibleInterface* focusChild() const override
    {
        auto index = m_view.index_of(m_item);
        if (!index.has_value() || !m_view.m_focus_id.has_value())
            return nullptr;
        auto focused_index = m_view.index_of(m_view.m_focus_id.value());
        if (!focused_index.has_value() || m_view.m_projection[focused_index.value()].parent_projection_index != index)
            return nullptr;
        return m_view.accessible_item(m_view.m_focus_id.value());
    }
    int childCount() const override
    {
        auto index = m_view.index_of(m_item);
        return index.has_value() ? static_cast<int>(m_view.m_projection[index.value()].child_projection_indexes.size()) : 0;
    }

    int indexOfChild(QAccessibleInterface const* child_interface) const override
    {
        auto* child_item = dynamic_cast<TabStripItemAccessible const*>(child_interface);
        auto index = m_view.index_of(m_item);
        if (!index.has_value() || !child_item || !child_item->belongs_to(m_view))
            return -1;
        auto child_index = m_view.index_of(child_item->item_id());
        if (!child_index.has_value())
            return -1;
        auto const& children = m_view.m_projection[index.value()].child_projection_indexes;
        auto found = children.find_first_index(child_index.value());
        return found.has_value() ? static_cast<int>(found.value()) : -1;
    }
    void setText(QAccessible::Text, QString const&) override { }

    QString text(QAccessible::Text text_type) const override
    {
        if (text_type != QAccessible::Name || !isValid())
            return {};
        if (m_item.kind == WebView::ModelItemId::Kind::Stack) {
            auto* stack = m_view.m_model.stack({ m_item.value });
            if (!stack)
                return {};
            if (!stack->name.is_empty() && stack->name != " "sv)
                return qstring_from_string(stack->name);
            return QObject::tr("Tab stack");
        }
        auto* tab = m_view.m_model.tab(m_item.value);
        if (!tab)
            return {};
        auto const& display_title = tab->display_title_override.has_value() ? tab->display_title_override.value() : tab->title;
        auto name = qstring_from_string(display_title);
        if (name.trimmed().isEmpty())
            name = tab->title.is_empty() ? qstring_from_string(tab->url.serialize()) : qstring_from_string(tab->title);
        if (m_view.m_presentation_options.show_unread_indicators && m_view.m_attention_provider && m_view.m_attention_provider(tab->id))
            name.append(QObject::tr(", unread"));
        if (auto audio = m_view.audio_state_for(m_item); audio.has_value() && !audio->accessible_state.isEmpty())
            name.append(QStringLiteral(", ") + audio->accessible_state);
        return name;
    }

    QRect rect() const override
    {
        auto index = m_view.index_of(m_item);
        if (!index.has_value())
            return {};
        auto local_rect = m_view.item_rect(index.value());
        return { m_view.viewport()->mapToGlobal(local_rect.topLeft()), local_rect.size() };
    }

    QAccessible::Role role() const override
    {
        if (m_view.m_axis == TabStripView::Axis::Horizontal && m_item.kind == WebView::ModelItemId::Kind::Tab)
            return QAccessible::PageTab;
        return QAccessible::TreeItem;
    }

    QAccessible::State state() const override
    {
        QAccessible::State state;
        state.disabled = !m_view.isEnabled();
        state.invisible = !m_view.isVisible();
        state.focusable = true;
        state.selectable = true;
        state.selected = m_view.m_selected == m_item || (m_item.kind == WebView::ModelItemId::Kind::Tab && m_view.m_multi_selection.contains(m_item.value));
        state.focused = m_view.hasFocus() && m_view.m_focus_id == m_item;
        auto index = m_view.index_of(m_item);
        state.offscreen = !index.has_value();
        if (index.has_value()) {
            auto row = m_view.item_rect(index.value());
            state.offscreen = !row.intersects(m_view.viewport()->rect());
        }
        if (m_item.kind == WebView::ModelItemId::Kind::Stack && index.has_value()) {
            state.expandable = !m_view.m_projection[index.value()].child_projection_indexes.is_empty();
            state.expanded = state.expandable;
        }
        return state;
    }

    void* interface_cast(QAccessible::InterfaceType type) override
    {
        if (type == QAccessible::ActionInterface)
            return static_cast<QAccessibleActionInterface*>(this);
        return nullptr;
    }

    QStringList actionNames() const override
    {
        if (m_item.kind == WebView::ModelItemId::Kind::Stack)
            return { QAccessibleActionInterface::pressAction(), QAccessibleActionInterface::setFocusAction(), show_on_screen_action() };
        auto actions = QStringList { QAccessibleActionInterface::pressAction(), QObject::tr("Close tab"), QAccessibleActionInterface::setFocusAction(), show_on_screen_action() };
        if (m_view.audio_state_for(m_item).has_value())
            actions.append(QObject::tr("Toggle tab audio"));
        return actions;
    }

    void doAction(QString const& action_name) override
    {
        if (!isValid())
            return;
        if (action_name == QAccessibleActionInterface::setFocusAction()) {
            m_view.setFocus(Qt::OtherFocusReason);
            m_view.set_selected(m_item);
        } else if (action_name == show_on_screen_action()) {
            m_view.ensure_visible(m_item);
            QAccessibleEvent event(this, QAccessible::LocationChanged);
            QAccessible::updateAccessibility(&event);
        } else if (action_name == QAccessibleActionInterface::pressAction()) {
            if (m_view.m_on_activate)
                m_view.m_on_activate(m_item);
        } else if (action_name == QObject::tr("Close tab") && m_item.kind == WebView::ModelItemId::Kind::Tab) {
            if (m_view.m_on_close_requested)
                m_view.m_on_close_requested(m_item);
        } else if (action_name == QObject::tr("Toggle tab audio") && m_item.kind == WebView::ModelItemId::Kind::Tab && m_view.audio_state_for(m_item).has_value()) {
            auto* tab = m_view.m_model.tab(m_item.value);
            if (tab && tab->window_id == m_view.m_window_id && m_view.m_on_audio_toggle)
                m_view.m_on_audio_toggle(tab->id);
        }
    }

    QStringList keyBindingsForAction(QString const&) const override { return {}; }

private:
    static QString qstring_from_string(String const& string)
    {
        auto bytes = string.bytes_as_string_view();
        return QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length()));
    }

    TabStripView& m_view;
    WebView::ModelItemId m_item;
    QObject* m_accessible_object { nullptr };
};

class TabStripViewAccessible final : public QAccessibleWidget {
public:
    explicit TabStripViewAccessible(TabStripView* view)
        : QAccessibleWidget(view, view->m_axis == TabStripView::Axis::Vertical ? QAccessible::Tree : QAccessible::PageTabList)
    {
    }

    int childCount() const override
    {
        auto* view = static_cast<TabStripView*>(widget());
        return view ? static_cast<int>(view->m_root_projection_indexes.size()) : 0;
    }

    QAccessibleInterface* child(int index) const override
    {
        auto* view = static_cast<TabStripView*>(widget());
        if (!view || index < 0 || static_cast<size_t>(index) >= view->m_root_projection_indexes.size())
            return nullptr;
        auto projection_index = view->m_root_projection_indexes[static_cast<size_t>(index)];
        return view->accessible_item(view->m_projection[projection_index].id);
    }

    QAccessibleInterface* childAt(int x, int y) const override
    {
        auto* view = static_cast<TabStripView*>(widget());
        if (!view)
            return nullptr;
        auto item = view->accessible_item_at_global_position({ x, y });
        return item.has_value() ? view->accessible_item(item.value()) : nullptr;
    }

    int indexOfChild(QAccessibleInterface const* child_interface) const override
    {
        auto* view = static_cast<TabStripView*>(widget());
        auto* item = dynamic_cast<TabStripItemAccessible const*>(child_interface);
        if (!view || !item || !item->belongs_to(*view))
            return -1;
        auto index = view->index_of(item->item_id());
        if (!index.has_value() || view->m_projection[index.value()].parent_projection_index.has_value())
            return -1;
        auto root_index = view->m_root_projection_indexes.find_first_index(index.value());
        return root_index.has_value() ? static_cast<int>(root_index.value()) : -1;
    }

    QAccessibleInterface* focusChild() const override
    {
        auto* view = static_cast<TabStripView*>(widget());
        if (!view || !view->m_focus_id.has_value())
            return nullptr;
        auto index = view->index_of(view->m_focus_id.value());
        if (!index.has_value())
            return nullptr;
        while (view->m_projection[index.value()].parent_projection_index.has_value())
            index = view->m_projection[index.value()].parent_projection_index;
        return view->accessible_item(view->m_projection[index.value()].id);
    }

    QAccessible::Role role() const override
    {
        auto* view = static_cast<TabStripView*>(widget());
        return view && view->m_axis == TabStripView::Axis::Vertical ? QAccessible::Tree : QAccessible::PageTabList;
    }
};

static QAccessibleInterface* tab_strip_accessibility_factory(QString const&, QObject* object)
{
    if (auto* view = dynamic_cast<TabStripView*>(object))
        return new TabStripViewAccessible(view);
    return nullptr;
}

static void install_tab_strip_accessibility_factory()
{
    static bool installed = false;
    if (!installed) {
        QAccessible::installFactory(tab_strip_accessibility_factory);
        installed = true;
    }
}

static constexpr size_t PAINT_OVERSCAN_ITEMS = 2;
static constexpr size_t MAX_ACTIVE_TAB_TITLE_WIDTH = 300;
static constexpr size_t MAX_TREE_DEPTH = 64;

static u64 accessible_key(WebView::ModelItemId item)
{
    return (static_cast<u64>(item.value) << 1) | static_cast<u64>(item.kind == WebView::ModelItemId::Kind::Stack);
}

TabStripView::TabStripView(WebView::TabModel const& model, WebView::SessionWindowId window_id, QWidget* parent)
    : QAbstractScrollArea(parent)
    , m_model(model)
    , m_window_id(window_id)
{
    install_tab_strip_accessibility_factory();
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    viewport()->setMouseTracking(true);
    viewport()->setAcceptDrops(true);
    setFrameShape(QFrame::NoFrame);
    setAccessibleDescription(QObject::tr("Tab strip. Use the wheel or Left and Right keys to reveal more tabs; click the edge arrows to page through the strip."));
    m_loading_activity_timer = new QTimer(this);
    m_loading_activity_timer->setInterval(90);
    QObject::connect(m_loading_activity_timer, &QTimer::timeout, this, [this] {
        if (!isVisible() || SystemAppearance::prefers_reduced_motion() || !m_loading_provider) {
            m_loading_activity_timer->stop();
            return;
        }
        QRegion loading_items;
        auto range = visible_range();
        for (size_t index = range.first; index < range.end; ++index) {
            auto const& item = m_projection[index];
            if (item.id.kind == WebView::ModelItemId::Kind::Tab && m_loading_provider(item.id.value))
                loading_items += item_rect(index);
        }
        if (loading_items.isEmpty()) {
            m_loading_activity_timer->stop();
            return;
        }
        m_loading_activity_phase = static_cast<u8>((m_loading_activity_phase + 1) % 16);
        viewport()->update(loading_items);
    });
    QObject::connect(&SystemAppearance::the(), &SystemAppearance::motion_preference_changed, this, [this] {
        // The strip's activity indicator uses a timer rather than a QVariantAnimation; re-evaluate it when
        // Low motion or the platform accessibility preference changes so it can stop and resume with the page.
        refresh_loading_activity();
    });
    m_hover_preview_timer = new QTimer(this);
    m_hover_preview_timer->setSingleShot(true);
    m_hover_preview_timer->setInterval(350);
    QObject::connect(m_hover_preview_timer, &QTimer::timeout, this, &TabStripView::refresh_hover_preview);
    rebuild_projection();
}

TabStripView::~TabStripView()
{
    invalidate_all_accessible_items();
}

void TabStripView::set_projection(Axis axis, Optional<WebView::StackId> root, bool expand_nested)
{
    if (m_axis == axis && m_root_stack == root && m_expand_nested == expand_nested && m_horizontal_nesting == expand_nested)
        return;
    if (m_axis != axis)
        restore_close_alignment();
    auto old_selection = m_selected;
    auto old_focus = m_focus_id;
    m_axis = axis;
    m_root_stack = root;
    m_expand_nested = expand_nested;
    m_horizontal_nesting = expand_nested;
    setAccessibleDescription(axis == Axis::Horizontal
            ? QStringLiteral("Tab strip. Use the wheel, Shift+wheel, or Left and Right keys to reveal more tabs; click the edge arrows to page through the strip.")
            : QObject::tr("Tab list. Use the wheel or Up and Down keys to reveal more tabs."));
    rebuild_projection();
    notify_accessible_structure_changed();
    if (old_selection != m_selected || old_focus != m_focus_id)
        notify_accessible_selection_changed();
}

void TabStripView::set_horizontal_nesting(bool nesting, Optional<Vector<WebView::StackId>> expanded_stacks)
{
    if (m_horizontal_nesting == nesting && m_inline_expanded_stacks == expanded_stacks)
        return;
    m_horizontal_nesting = nesting;
    m_inline_expanded_stacks = AK::move(expanded_stacks);
    if (m_axis != Axis::Horizontal)
        return;
    auto old_selection = m_selected;
    rebuild_projection();
    notify_accessible_structure_changed();
    if (old_selection != m_selected)
        notify_accessible_selection_changed();
}

void TabStripView::set_stack_headers_show_active_tab(bool show)
{
    if (m_stack_headers_show_active_tab == show)
        return;
    m_stack_headers_show_active_tab = show;
    update_scrollbars();
    viewport()->update();
}

void TabStripView::set_presentation_options(PresentationOptions options)
{
    options.active_tab_minimum_width = clamp(options.active_tab_minimum_width, 60, 480);
    options.preferred_horizontal_item_width = max(options.show_close_button ? MINIMUM_HORIZONTAL_WIDTH_WITH_CLOSE : 36, options.preferred_horizontal_item_width);
    if (options.maximum_horizontal_item_width.has_value()) {
        options.maximum_horizontal_item_width = max(72, options.maximum_horizontal_item_width.value());
        options.preferred_horizontal_item_width = min(options.preferred_horizontal_item_width, options.maximum_horizontal_item_width.value());
    }
    options.vertical_item_height = clamp(options.vertical_item_height, 24, 96);
    options.horizontal_row_height = clamp(options.horizontal_row_height, 24, 96);
    options.tab_thumbnail_height = clamp(options.tab_thumbnail_height, 24, 48);
    if (options.show_tab_thumbnails) {
        options.horizontal_row_height = max(options.horizontal_row_height, options.tab_thumbnail_height + 8);
        options.vertical_item_height = max(options.vertical_item_height, options.tab_thumbnail_height + 8);
    }
    options.stacking_drop_delay_ms = clamp(options.stacking_drop_delay_ms, static_cast<u64>(100), static_cast<u64>(2000));
    if (m_presentation_options.show_close_button == options.show_close_button
        && m_presentation_options.reserve_close_space == options.reserve_close_space
        && m_presentation_options.close_button_policy == options.close_button_policy
        && m_presentation_options.close_button_side == options.close_button_side
        && m_presentation_options.overflow_mode == options.overflow_mode
        && m_presentation_options.active_tab_minimum_width == options.active_tab_minimum_width
        && m_presentation_options.compact_tab_style == options.compact_tab_style
        && m_presentation_options.compact_tab_titles == options.compact_tab_titles
        && m_presentation_options.hide_pinned_tab_titles == options.hide_pinned_tab_titles
        && m_presentation_options.preferred_horizontal_item_width == options.preferred_horizontal_item_width
        && m_presentation_options.maximum_horizontal_item_width == options.maximum_horizontal_item_width
        && m_presentation_options.expand_horizontal_items == options.expand_horizontal_items
        && m_presentation_options.horizontal_alignment == options.horizontal_alignment
        && m_presentation_options.vertical_item_height == options.vertical_item_height
        && m_presentation_options.horizontal_row_height == options.horizontal_row_height
        && m_presentation_options.align_next_close_button == options.align_next_close_button
        && m_presentation_options.remove_tab_spacing_when_maximized == options.remove_tab_spacing_when_maximized
        && m_presentation_options.tabs_on_top == options.tabs_on_top
        && m_presentation_options.stacking_enabled == options.stacking_enabled
        && m_presentation_options.stacking_drop_delay_ms == options.stacking_drop_delay_ms
        && m_presentation_options.dim_hibernated_tabs == options.dim_hibernated_tabs
        && m_presentation_options.reduced_emojis == options.reduced_emojis
        && m_presentation_options.show_unread_indicators == options.show_unread_indicators
        && m_presentation_options.unread_indicator_style == options.unread_indicator_style
        && m_presentation_options.show_tab_thumbnails == options.show_tab_thumbnails
        && m_presentation_options.show_tab_preview_popup == options.show_tab_preview_popup
        && m_presentation_options.show_tab_memory_usage == options.show_tab_memory_usage
        && m_presentation_options.tab_thumbnail_height == options.tab_thumbnail_height
        && m_presentation_options.selection_enabled == options.selection_enabled
        && m_presentation_options.include_active_tab_in_initial_selection == options.include_active_tab_in_initial_selection
        && m_presentation_options.load_progress_mode == options.load_progress_mode
        && m_presentation_options.switch_tabs_by_scrolling == options.switch_tabs_by_scrolling)
        return;
    if (m_presentation_options.switch_tabs_by_scrolling != options.switch_tabs_by_scrolling) {
        m_wheel_tab_switch_accumulator = 0;
        m_wheel_accumulator_uses_pixels = false;
    }
    m_presentation_options = options;
    rebuild_short_widths();
    m_inline_thumbnail_cache.clear();
    if (!options.show_tab_preview_popup) {
        hide_hover_preview();
    } else if (m_hovered.has_value() && m_hovered->kind == WebView::ModelItemId::Kind::Tab) {
        schedule_hover_preview();
    }
    if (!options.align_next_close_button)
        restore_close_alignment();
    if (!options.selection_enabled)
        clear_multi_selection();
    m_close_button_pressed.clear();
    m_close_button_hovered.clear();
    setToolTip(QString {});
    update_scrollbars();
    if (m_selected.has_value())
        ensure_visible(m_selected.value());
    refresh_loading_activity();
    viewport()->update();
}

void TabStripView::refresh_loading_activity()
{
    if (!m_loading_activity_timer || !m_loading_provider
        || (m_presentation_options.load_progress_mode != WebView::TabLoadProgressMode::ProgressBar
            && m_presentation_options.load_progress_mode != WebView::TabLoadProgressMode::FaviconProgress
            && m_presentation_options.load_progress_mode != WebView::TabLoadProgressMode::FaviconSpinner)
        || SystemAppearance::prefers_reduced_motion() || !isVisible()) {
        if (m_loading_activity_timer)
            m_loading_activity_timer->stop();
        return;
    }
    auto range = visible_range();
    for (size_t index = range.first; index < range.end; ++index) {
        auto const& item = m_projection[index];
        if (item.id.kind == WebView::ModelItemId::Kind::Tab && m_loading_provider(item.id.value)) {
            if (!m_loading_activity_timer->isActive())
                m_loading_activity_timer->start();
            return;
        }
    }
    m_loading_activity_timer->stop();
}

void TabStripView::refresh(WebView::TabModelDelta const& delta)
{
    auto old_selection = m_selected;
    auto old_focus = m_focus_id;
    bool has_structural_change = !delta.inserted.is_empty() || !delta.removed.is_empty() || !delta.moved.is_empty();
    if (has_structural_change) {
        rebuild_projection();
        m_inline_thumbnail_cache.remove_all_matching([&](auto tab_id, auto const&) {
            return !m_tab_indexes.contains(tab_id);
        });
        for (auto const* changed_items : { &delta.updated, &delta.inserted }) {
            for (auto item : *changed_items) {
                if (item.kind == WebView::ModelItemId::Kind::Tab)
                    m_inline_thumbnail_cache.remove(item.value);
            }
        }
        if (m_hovered.has_value() && !index_of(m_hovered.value()).has_value()) {
            m_hovered.clear();
            hide_hover_preview();
        }
        prune_multi_selection();
        notify_accessible_structure_changed();
        if (old_selection != m_selected || old_focus != m_focus_id)
            notify_accessible_selection_changed();
        refresh_loading_activity();
        return;
    }

    for (auto item : delta.updated) {
        if (m_root_stack.has_value() && item.kind == WebView::ModelItemId::Kind::Stack && item.value == m_root_stack->value) {
            auto* root = m_model.stack(m_root_stack.value());
            if (!root || root->window_id != m_window_id) {
                has_structural_change = true;
                break;
            }
        }
        if (item.kind == WebView::ModelItemId::Kind::Stack) {
            auto stack_index = m_stack_indexes.find(item.value);
            if (stack_index == m_stack_indexes.end())
                continue;
            auto* stack = m_model.stack({ item.value });
            if (!stack) {
                has_structural_change = true;
                break;
            }
            auto& row = m_projection[stack_index->value];
            row.leaf_count = stack->descendant_count;
        } else if (item.kind != WebView::ModelItemId::Kind::Tab) {
            has_structural_change = true;
            break;
        }
    }
    if (has_structural_change) {
        rebuild_projection();
        prune_multi_selection();
        notify_accessible_structure_changed();
        if (delta.updated.size() <= 8) {
            for (auto item : delta.updated)
                notify_accessible_item_name_changed(item);
        } else if (!delta.updated.is_empty()) {
            QAccessibleEvent event(this, QAccessible::VisibleDataChanged);
            QAccessible::updateAccessibility(&event);
        }
        if (old_selection != m_selected || old_focus != m_focus_id)
            notify_accessible_selection_changed();
        refresh_loading_activity();
        return;
    }
    prune_multi_selection();
    if (!delta.updated.is_empty()) {
        rebuild_short_widths();
        update_scrollbars();
        if (m_selected.has_value() && !m_close_alignment_geometry_frozen)
            ensure_visible(m_selected.value());
        viewport()->update();
    }
    for (auto item : delta.updated) {
        if (item.kind == WebView::ModelItemId::Kind::Tab)
            m_inline_thumbnail_cache.remove(item.value);
        if (auto index = index_of(item); index.has_value())
            viewport()->update(item_rect(index.value()));
    }
    if (delta.updated.size() <= 8) {
        for (auto item : delta.updated)
            notify_accessible_item_name_changed(item);
    } else {
        QAccessibleEvent event(this, QAccessible::VisibleDataChanged);
        QAccessible::updateAccessibility(&event);
    }
    refresh_loading_activity();
}

void TabStripView::prune_multi_selection()
{
    Vector<WebView::SessionTabId> stale;
    for (auto const& entry : m_multi_selection) {
        auto* record = m_model.tab(entry.key);
        if (!record || record->window_id != m_window_id || record->pinned || !index_of(WebView::ModelItemId::tab(entry.key)).has_value())
            stale.append(entry.key);
    }
    for (auto id : stale)
        m_multi_selection.remove(id);
}

void TabStripView::set_selected(Optional<WebView::ModelItemId> item)
{
    auto old_selection = m_selected;
    auto old_focus = m_focus_id;
    if (item.has_value()) {
        auto* tab = item->kind == WebView::ModelItemId::Kind::Tab ? m_model.tab(item->value) : nullptr;
        auto* stack = item->kind == WebView::ModelItemId::Kind::Stack ? m_model.stack({ item->value }) : nullptr;
        auto valid_item = (tab && tab->window_id == m_window_id) || (stack && stack->window_id == m_window_id);
        if (!valid_item)
            item.clear();
    }
    m_selected = item;
    m_focus_id = item;
    update_scrollbars();
    if (item.has_value()) {
        if (!index_of(item.value()).has_value())
            repair_selection();
        ensure_visible(item.value());
    }
    if (old_selection != m_selected || old_focus != m_focus_id)
        notify_accessible_selection_changed();
    viewport()->update();
}

Vector<WebView::SessionTabId> TabStripView::selected_tab_ids() const
{
    Vector<WebView::SessionTabId> selected;
    for (auto const& row : m_projection) {
        if (row.id.kind == WebView::ModelItemId::Kind::Tab && m_multi_selection.contains(row.id.value))
            selected.append(row.id.value);
    }
    return selected;
}

void TabStripView::clear_multi_selection()
{
    if (m_multi_selection.is_empty())
        return;
    m_multi_selection.clear();
    notify_accessible_selection_changed();
    viewport()->update();
}

void TabStripView::select_range_to(WebView::ModelItemId target)
{
    if (target.kind != WebView::ModelItemId::Kind::Tab)
        return;
    auto* target_record = m_model.tab(target.value);
    auto fall_back_to_target = [&] {
        m_selection_anchor = target;
        m_multi_selection.clear();
        if (target_record && target_record->window_id == m_window_id && !target_record->pinned)
            m_multi_selection.set(target.value, true);
        notify_accessible_selection_changed();
    };
    auto eligible_index = [&](Optional<WebView::ModelItemId> candidate) -> Optional<size_t> {
        if (!candidate.has_value() || candidate->kind != WebView::ModelItemId::Kind::Tab || !target_record
            || target_record->window_id != m_window_id || target_record->pinned)
            return {};
        auto* record = m_model.tab(candidate->value);
        if (!record || record->window_id != m_window_id || record->pinned || record->parent_stack != target_record->parent_stack)
            return {};
        return index_of(candidate.value());
    };
    auto start = eligible_index(m_selection_anchor);
    if (!start.has_value())
        start = eligible_index(m_selected);
    if (!start.has_value()) {
        if (auto active = m_model.active_tab(m_window_id); active.has_value())
            start = eligible_index(WebView::ModelItemId::tab(active.value()));
    }
    auto end = eligible_index(target);
    if (!start.has_value() || !end.has_value()) {
        fall_back_to_target();
        return;
    }
    m_selection_anchor = m_projection[start.value()].id;
    auto first = min(start.value(), end.value());
    auto last = max(start.value(), end.value());
    HashMap<WebView::SessionTabId, bool> range;
    for (size_t index = first; index <= last; ++index) {
        auto item = m_projection[index].id;
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto const* record = m_model.tab(item.value);
            if (!record || record->parent_stack != target_record->parent_stack)
                continue;
            if (record->pinned) {
                fall_back_to_target();
                return;
            }
            range.set(item.value, true);
        }
    }
    m_multi_selection = AK::move(range);
    notify_accessible_selection_changed();
}

void TabStripView::ensure_visible(WebView::ModelItemId item)
{
    // Explicit navigation takes ownership of the viewport; a pending or completed close
    // alignment must not later restore an older scroll position over this request.
    if (m_close_alignment_original_scroll_value.has_value())
        discard_close_alignment();
    auto index = index_of(item);
    if (!index.has_value())
        return;
    auto start = m_axis == Axis::Horizontal ? horizontal_item_start(index.value()) : index.value() * static_cast<size_t>(m_presentation_options.vertical_item_height);
    auto extent = m_axis == Axis::Horizontal ? horizontal_item_extent_at(index.value()) : static_cast<size_t>(m_presentation_options.vertical_item_height);
    auto end = start + extent;
    auto* scrollbar = m_axis == Axis::Horizontal ? horizontalScrollBar() : verticalScrollBar();
    auto current = static_cast<size_t>(max(scrollbar->value(), 0));
    auto page = viewport_extent();
    if (start < current)
        scrollbar->setValue(static_cast<int>(start));
    else if (end > current + page)
        scrollbar->setValue(static_cast<int>(end - page));
}

TabStripView::VisibleRange TabStripView::visible_range() const
{
    if (m_projection.is_empty() || viewport_extent() == 0)
        return {};
    auto* scrollbar = m_axis == Axis::Horizontal ? horizontalScrollBar() : verticalScrollBar();
    auto effective_offset = scrollbar->value() + (m_axis == Axis::Horizontal ? m_close_alignment_transient_offset : 0);
    auto offset = static_cast<size_t>(max(effective_offset, 0));
    auto end_offset = static_cast<size_t>(max(effective_offset + static_cast<int>(viewport_extent()), 0));
    auto item_start = [&](size_t index) {
        return m_axis == Axis::Horizontal ? horizontal_item_start(index) : index * static_cast<size_t>(m_presentation_options.vertical_item_height);
    };
    auto item_end = [&](size_t index) {
        return item_start(index) + (m_axis == Axis::Horizontal ? horizontal_item_extent_at(index) : static_cast<size_t>(m_presentation_options.vertical_item_height));
    };
    size_t low = 0;
    size_t high = m_projection.size();
    while (low < high) {
        auto middle = low + (high - low) / 2;
        if (item_end(middle) <= offset)
            low = middle + 1;
        else
            high = middle;
    }
    auto first = low;
    low = first;
    high = m_projection.size();
    while (low < high) {
        auto middle = low + (high - low) / 2;
        if (item_start(middle) < end_offset)
            low = middle + 1;
        else
            high = middle;
    }
    return { first, low };
}

Optional<WebView::ModelItemId> TabStripView::item_at(QPoint position) const
{
    if (!viewport()->rect().contains(position))
        return {};
    auto coordinate = m_axis == Axis::Horizontal ? position.x() : position.y();
    if (coordinate < 0)
        return {};
    auto* scrollbar = m_axis == Axis::Horizontal ? horizontalScrollBar() : verticalScrollBar();
    auto effective_absolute = scrollbar->value() + (m_axis == Axis::Horizontal ? m_close_alignment_transient_offset : 0) + coordinate;
    if (effective_absolute < 0)
        return {};
    auto absolute = static_cast<size_t>(effective_absolute);
    size_t index;
    if (m_axis == Axis::Horizontal) {
        size_t low = 0;
        size_t high = m_projection.size();
        while (low < high) {
            auto middle = low + (high - low) / 2;
            auto start = horizontal_item_start(middle);
            if (absolute < start)
                high = middle;
            else if (absolute >= start + horizontal_item_extent_at(middle))
                low = middle + 1;
            else
                return m_projection[middle].id;
        }
        return {};
    }
    index = absolute / static_cast<size_t>(m_presentation_options.vertical_item_height);
    if (index >= m_projection.size())
        return {};
    return m_projection[index].id;
}

void TabStripView::set_append_drop_feedback(bool enabled)
{
    if (m_append_drop_feedback == enabled)
        return;
    m_append_drop_feedback = enabled;
    viewport()->update();
}

Optional<WebView::ModelItemId> TabStripView::item_at_global(QPoint global_position) const
{
    if (!isVisible())
        return {};
    auto viewport_position = viewport()->mapFromGlobal(global_position);
    return item_at(viewport_position);
}

Optional<QRect> TabStripView::item_rect_global(WebView::ModelItemId item) const
{
    if (!isVisible())
        return {};
    auto index = index_of(item);
    if (!index.has_value())
        return {};
    auto rect = item_rect(index.value());
    if (!rect.intersects(viewport()->rect()))
        return {};
    return QRect(viewport()->mapToGlobal(rect.topLeft()), rect.size());
}

void TabStripView::set_drag_feedback(Optional<WebView::ModelItemId> item, Optional<DragFeedback> feedback, double group_progress, QString hint)
{
    group_progress = clamp(group_progress, 0.0, 1.0);
    if (item == m_drag_feedback_item && feedback == m_drag_feedback && group_progress == m_drag_group_progress && hint == m_drag_feedback_hint)
        return;
    update_item(m_drag_feedback_item);
    m_drag_feedback_item = item;
    m_drag_feedback = feedback;
    m_drag_group_progress = group_progress;
    m_drag_feedback_hint = AK::move(hint);
    update_item(m_drag_feedback_item);
}

void TabStripView::rebuild_projection()
{
    m_projection.clear();
    m_root_projection_indexes.clear();
    m_tab_indexes.clear();
    m_stack_indexes.clear();
    auto roots = m_root_stack.has_value() ? m_model.children(m_window_id, m_root_stack) : m_model.children(m_window_id);
    if (m_root_stack.has_value()) {
        auto* root = m_model.stack(m_root_stack.value());
        if (!root || root->window_id != m_window_id) {
            roots.clear();
        } else {
        }
    }

    struct PendingItem {
        WebView::ModelItemId id;
        size_t depth { 0 };
        Optional<size_t> parent_projection_index {};
    };
    Vector<PendingItem> pending;
    pending.ensure_capacity(roots.size());
    for (size_t index = roots.size(); index > 0; --index)
        pending.append({ roots[index - 1], 0, {} });

    while (!pending.is_empty()) {
        auto current = pending.take_last();
        if (current.depth > MAX_TREE_DEPTH)
            continue;
        ProjectionItem projected { .id = current.id, .depth = current.depth, .parent_projection_index = current.parent_projection_index };
        if (current.id.kind == WebView::ModelItemId::Kind::Tab) {
            auto* record = m_model.tab(current.id.value);
            if (!record || record->window_id != m_window_id)
                continue;
        } else if (current.id.kind == WebView::ModelItemId::Kind::Stack) {
            auto* stack = m_model.stack({ current.id.value });
            if (!stack || stack->window_id != m_window_id)
                continue;
            projected.leaf_count = stack->descendant_count;
        } else {
            continue;
        }

        auto index = m_projection.size();
        m_projection.append(projected);
        if (current.parent_projection_index.has_value())
            m_projection[current.parent_projection_index.value()].child_projection_indexes.append(index);
        else
            m_root_projection_indexes.append(index);
        if (current.id.kind == WebView::ModelItemId::Kind::Tab)
            m_tab_indexes.set(current.id.value, index);
        else
            m_stack_indexes.set(current.id.value, index);

        bool expands_nested = m_axis == Axis::Vertical ? m_expand_nested : m_horizontal_nesting;
        if (!expands_nested || current.id.kind != WebView::ModelItemId::Kind::Stack || current.depth >= MAX_TREE_DEPTH)
            continue;
        if (m_axis == Axis::Horizontal && m_inline_expanded_stacks.has_value()
            && !m_inline_expanded_stacks->contains_slow(WebView::StackId { current.id.value }))
            continue;
        auto children = m_model.children(m_window_id, WebView::StackId { current.id.value });
        for (size_t child_index = children.size(); child_index > 0; --child_index)
            pending.append({ children[child_index - 1], current.depth + 1, index });
    }

    rebuild_short_widths();
    ++m_projection_rebuild_count;
    if (m_close_button_pressed.has_value() && !index_of(m_close_button_pressed.value()).has_value())
        m_close_button_pressed.clear();
    if (m_close_button_hovered.has_value() && !index_of(m_close_button_hovered.value()).has_value())
        m_close_button_hovered.clear();
    if (m_audio_button_pressed.has_value() && !index_of(m_audio_button_pressed.value()).has_value())
        m_audio_button_pressed.clear();
    if (m_audio_button_hovered.has_value() && !index_of(m_audio_button_hovered.value()).has_value())
        m_audio_button_hovered.clear();
    if (m_hovered.has_value() && !index_of(m_hovered.value()).has_value())
        m_hovered.clear();
    bool close_target_was_removed = m_close_alignment_waiting_for_removal.has_value() && !index_of(m_close_alignment_waiting_for_removal.value()).has_value();
    if (close_target_was_removed && m_close_alignment_frozen_base_extent.has_value() && m_close_alignment_removed_index.has_value()
        && m_close_alignment_preclose_next_item.has_value()) {
        auto next_index = index_of(m_close_alignment_preclose_next_item.value());
        if (next_index.has_value() && next_index.value() == m_close_alignment_removed_index.value()
            && m_projection[next_index.value()].id.kind == WebView::ModelItemId::Kind::Tab) {
            m_close_alignment_following_item = m_close_alignment_preclose_next_item.value();
            m_close_alignment_geometry_frozen = true;
        }
    }
    if (close_target_was_removed && m_close_alignment_frozen_base_extent.has_value() && !m_close_alignment_geometry_frozen) {
        // There is no next leaf in this projection, so there is no close target to hold beneath the pointer.
        restore_close_alignment();
    }
    repair_selection();
    update_scrollbars();
    invalidate_removed_accessible_items();
    viewport()->update();
    if (close_target_was_removed) {
        auto global_position = m_close_alignment_global_position.value_or(QPoint {});
        m_close_alignment_waiting_for_removal.clear();
        QTimer::singleShot(0, this, [this, global_position] {
            align_next_close_target(global_position);
        });
    }
}

void TabStripView::clear_close_alignment_state()
{
    m_close_alignment_transient_offset = 0;
    m_close_alignment_frozen_base_extent.clear();
    m_close_alignment_frozen_offset = 0;
    m_close_alignment_frozen_title_width = 0;
    m_close_alignment_frozen_target_extent.clear();
    m_close_alignment_removed_index.clear();
    m_close_alignment_target_start.clear();
    m_close_alignment_following_item.clear();
    m_close_alignment_preclose_next_item.clear();
    m_close_alignment_preclose_selected.clear();
    m_close_alignment_geometry_frozen = false;
    m_close_alignment_waiting_for_removal.clear();
    m_close_alignment_global_position.clear();
    m_close_alignment_original_scroll_value.clear();
}

void TabStripView::restore_close_alignment()
{
    if (!m_close_alignment_original_scroll_value.has_value() && !m_close_alignment_global_position.has_value())
        return;
    auto original_scroll_value = m_close_alignment_original_scroll_value;
    bool close_target_remains = m_close_alignment_waiting_for_removal.has_value() && index_of(m_close_alignment_waiting_for_removal.value()).has_value();
    clear_close_alignment_state();
    update_scrollbars();
    if (original_scroll_value.has_value() && !close_target_remains) {
        auto* bar = m_axis == Axis::Horizontal ? horizontalScrollBar() : verticalScrollBar();
        bar->setValue(original_scroll_value.value());
    }
    viewport()->update();
}

void TabStripView::discard_close_alignment()
{
    clear_close_alignment_state();
    update_scrollbars();
    viewport()->update();
}

void TabStripView::align_next_close_target(QPoint global_position)
{
    if (!m_close_alignment_original_scroll_value.has_value())
        return;
    if (QCursor::pos() != global_position) {
        restore_close_alignment();
        return;
    }
    auto point = viewport()->mapFromGlobal(global_position);
    auto item = m_close_alignment_geometry_frozen ? m_close_alignment_following_item : item_at(point);
    if (!item.has_value() || item->kind != WebView::ModelItemId::Kind::Tab) {
        restore_close_alignment();
        return;
    }
    auto index = index_of(item.value());
    if (!index.has_value()) {
        restore_close_alignment();
        return;
    }
    m_hovered = item.value();
    m_close_button_hovered = item.value();
    auto close_rect = close_button_rect(index.value());
    auto delta = m_axis == Axis::Horizontal ? close_rect.center().x() - point.x() : close_rect.center().y() - point.y();
    auto* bar = m_axis == Axis::Horizontal ? horizontalScrollBar() : verticalScrollBar();
    if (!m_close_alignment_geometry_frozen) {
        auto desired_scroll = bar->value() + (m_axis == Axis::Horizontal ? m_close_alignment_transient_offset : 0) + delta;
        bar->setValue(desired_scroll);
        if (m_axis == Axis::Horizontal)
            m_close_alignment_transient_offset = desired_scroll - bar->value();
    }
    viewport()->update();
}

void TabStripView::update_scrollbars()
{
    update_selected_title_width();
    auto content = min(projection_content_extent(), static_cast<size_t>(NumericLimits<int>::max()));
    if (m_axis == Axis::Horizontal) {
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        horizontalScrollBar()->setPageStep(viewport()->width());
        horizontalScrollBar()->setRange(0, max(0, static_cast<int>(content) - viewport()->width()));
        verticalScrollBar()->setRange(0, 0);
    } else {
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        verticalScrollBar()->setPageStep(viewport()->height());
        verticalScrollBar()->setRange(0, max(0, static_cast<int>(content) - viewport()->height()));
        horizontalScrollBar()->setRange(0, 0);
    }
    update_trailing_action_button_geometry();
}

void TabStripView::repair_selection()
{
    auto repair_focus = [&] {
        auto& item = m_focus_id;
        if (!item.has_value() || index_of(item.value()).has_value())
            return;
        auto candidate = item.value();
        for (size_t depth = 0; depth < MAX_TREE_DEPTH; ++depth) {
            Optional<WebView::StackId> parent;
            if (candidate.kind == WebView::ModelItemId::Kind::Tab) {
                auto* tab = m_model.tab(candidate.value);
                if (tab)
                    parent = tab->parent_stack;
            } else if (candidate.kind == WebView::ModelItemId::Kind::Stack) {
                auto* stack = m_model.stack({ candidate.value });
                if (stack)
                    parent = stack->parent_stack;
            }
            if (!parent.has_value())
                break;
            candidate = WebView::ModelItemId::stack(parent.value());
            if (index_of(candidate).has_value()) {
                item = candidate;
                return;
            }
        }
        if (!m_projection.is_empty())
            item = m_projection[0].id;
        else
            item.clear();
    };
    if (m_selected.has_value()) {
        auto id = m_selected.value();
        auto* tab = id.kind == WebView::ModelItemId::Kind::Tab ? m_model.tab(id.value) : nullptr;
        auto* stack = id.kind == WebView::ModelItemId::Kind::Stack ? m_model.stack({ id.value }) : nullptr;
        if ((!tab || tab->window_id != m_window_id) && (!stack || stack->window_id != m_window_id))
            m_selected.clear();
    }
    repair_focus();
}

void TabStripView::invalidate_removed_accessible_items()
{
    Vector<u64> stale_keys;
    for (auto it = m_accessible_items.begin(); it != m_accessible_items.end(); ++it) {
        if (!index_of(it->value->item_id()).has_value())
            stale_keys.append(it->key);
    }
    for (auto key : stale_keys) {
        auto it = m_accessible_items.find(key);
        if (it == m_accessible_items.end())
            continue;
        auto* accessible = it->value;
        m_accessible_items.remove(key);
        QAccessible::deleteAccessibleInterface(QAccessible::uniqueId(accessible));
    }
}

void TabStripView::invalidate_all_accessible_items()
{
    Vector<u64> keys;
    keys.ensure_capacity(m_accessible_items.size());
    for (auto it = m_accessible_items.begin(); it != m_accessible_items.end(); ++it)
        keys.append(it->key);
    for (auto key : keys) {
        auto it = m_accessible_items.find(key);
        if (it == m_accessible_items.end())
            continue;
        auto* accessible = it->value;
        m_accessible_items.remove(key);
        QAccessible::deleteAccessibleInterface(QAccessible::uniqueId(accessible));
    }
}

void TabStripView::notify_accessible_structure_changed()
{
    QAccessibleEvent event(this, QAccessible::ObjectReorder);
    QAccessible::updateAccessibility(&event);
}

void TabStripView::notify_accessible_selection_changed()
{
    QAccessibleEvent selection_event(this, QAccessible::Selection);
    QAccessible::updateAccessibility(&selection_event);
    if (!hasFocus())
        return;
    if (m_focus_id.has_value()) {
        auto it = m_accessible_items.find(accessible_key(m_focus_id.value()));
        if (it != m_accessible_items.end()) {
            QAccessibleEvent focus_event(it->value, QAccessible::Focus);
            QAccessible::updateAccessibility(&focus_event);
            return;
        }
    }
    QAccessibleEvent focus_event(this, QAccessible::Focus);
    QAccessible::updateAccessibility(&focus_event);
}

void TabStripView::notify_accessible_item_name_changed(WebView::ModelItemId item)
{
    auto it = m_accessible_items.find(accessible_key(item));
    if (it == m_accessible_items.end())
        return;
    QAccessibleEvent event(it->value, QAccessible::NameChanged);
    QAccessible::updateAccessibility(&event);
}

TabStripItemAccessible* TabStripView::accessible_item(WebView::ModelItemId item)
{
    if (!index_of(item).has_value())
        return nullptr;
    auto key = accessible_key(item);
    if (auto it = m_accessible_items.find(key); it != m_accessible_items.end())
        return it->value;
    auto* accessible = new TabStripItemAccessible(*this, item);
    m_accessible_items.set(key, accessible);
    return accessible;
}

Optional<WebView::ModelItemId> TabStripView::accessible_item_at_global_position(QPoint position) const
{
    auto viewport_position = viewport()->mapFromGlobal(position);
    if (!viewport()->rect().contains(viewport_position))
        return {};
    return item_at(viewport_position);
}

Optional<size_t> TabStripView::index_of(WebView::ModelItemId item) const
{
    if (item.kind == WebView::ModelItemId::Kind::Tab) {
        auto it = m_tab_indexes.find(item.value);
        if (it != m_tab_indexes.end())
            return it->value;
    } else if (item.kind == WebView::ModelItemId::Kind::Stack) {
        auto it = m_stack_indexes.find(item.value);
        if (it != m_stack_indexes.end())
            return it->value;
    }
    return {};
}

QRect TabStripView::item_rect(size_t index) const
{
    if (m_axis == Axis::Horizontal) {
        auto extent = horizontal_item_extent_at(index);
        auto x = static_cast<int>(horizontal_item_start(index)) - horizontalScrollBar()->value() - m_close_alignment_transient_offset;
        return { x, 0, static_cast<int>(extent), viewport()->height() };
    }
    auto y = static_cast<int>(index * static_cast<size_t>(m_presentation_options.vertical_item_height)) - verticalScrollBar()->value();
    return { 0, y, viewport()->width(), m_presentation_options.vertical_item_height };
}

// In a crowded strip, even a blank or pinned tab must give up its padded width.
// Keep starts and extents on the same uniform grid without scanning the tabs.
bool TabStripView::uses_dense_horizontal_layout() const
{
    if (m_presentation_options.overflow_mode == OverflowMode::FixedWidthScroll || m_projection.is_empty())
        return false;
    auto available = viewport_extent();
    auto count = m_projection.size();
    if (projected_horizontal_index(m_selected).has_value()) {
        available -= min(available, m_selected_title_width);
        --count;
    }
    return count && available / count < COMPACT_TAB_WIDTH;
}

size_t TabStripView::horizontal_item_extent() const
{
    if (m_close_alignment_geometry_frozen && m_close_alignment_frozen_base_extent.has_value())
        return m_close_alignment_frozen_base_extent.value();
    auto preferred = static_cast<size_t>(m_presentation_options.preferred_horizontal_item_width);
    auto available = viewport_extent();
    if (m_projection.is_empty() || available == 0)
        return preferred;
    auto dense = uses_dense_horizontal_layout();
    auto count = m_projection.size() - (dense ? 0 : m_short_count_prefix.last());
    if (!count)
        return preferred;
    auto short_width = dense ? 0 : m_short_width_prefix.last();
    available -= min(available, short_width);
    auto selected_index = projected_horizontal_index(m_selected);
    auto selected_width = selected_index.has_value() && (dense || m_short_widths[selected_index.value()] == 0)
        ? min(m_selected_title_width, available)
        : 0;
    auto fit_width = available / count;
    if (count > 1 && selected_width > fit_width)
        fit_width = (available - selected_width) / (count - 1);
    if (m_presentation_options.overflow_mode == OverflowMode::FixedWidthScroll)
        return m_presentation_options.expand_horizontal_items ? max(preferred, fit_width) : preferred;
    auto minimum_unselected_width = static_cast<size_t>(m_presentation_options.show_close_button && m_presentation_options.reserve_close_space ? 2 * TAB_ICON_SLOT : TAB_ICON_SLOT);
    auto width = m_presentation_options.expand_horizontal_items ? fit_width : min(preferred, fit_width);
    return max(minimum_unselected_width, width);
}

size_t TabStripView::active_horizontal_extent(size_t base, size_t title_width) const
{
    auto minimum = m_presentation_options.active_tab_minimum_width;
    if (m_presentation_options.maximum_horizontal_item_width.has_value())
        minimum = min(minimum, m_presentation_options.maximum_horizontal_item_width.value());
    return max(max(base, static_cast<size_t>(minimum)), title_width);
}

Optional<size_t> TabStripView::projected_horizontal_index(Optional<WebView::ModelItemId> const& item) const
{
    if (m_axis != Axis::Horizontal || !item.has_value())
        return {};
    if (auto direct_index = index_of(item.value()); direct_index.has_value())
        return direct_index;
    if (item->kind != WebView::ModelItemId::Kind::Tab)
        return {};

    auto* tab = m_model.tab(item->value);
    if (!tab)
        return {};
    auto parent = tab->parent_stack;
    for (size_t depth = 0; parent.has_value() && depth < MAX_TREE_DEPTH; ++depth) {
        if (auto projected_parent = index_of(WebView::ModelItemId::stack(parent.value())); projected_parent.has_value())
            return projected_parent;
        auto* stack = m_model.stack(parent.value());
        if (!stack)
            break;
        parent = stack->parent_stack;
    }
    return {};
}

bool TabStripView::horizontal_item_is_active(size_t index) const
{
    if (m_axis != Axis::Horizontal || index >= m_projection.size())
        return false;
    return projected_horizontal_index(m_selected) == index || projected_horizontal_index(m_hovered) == index;
}

size_t TabStripView::horizontal_item_extent_at(size_t index) const
{
    auto base = horizontal_item_extent();
    if (m_close_alignment_geometry_frozen && m_close_alignment_following_item == m_projection[index].id && m_close_alignment_frozen_target_extent.has_value())
        return m_close_alignment_frozen_target_extent.value();
    if (m_short_widths[index] != 0 && !uses_dense_horizontal_layout())
        return m_short_widths[index];
    if (m_close_alignment_geometry_frozen) {
        if (projected_horizontal_index(m_close_alignment_preclose_selected) == index)
            return active_horizontal_extent(base, m_close_alignment_frozen_title_width);
        return base;
    }
    if (projected_horizontal_index(m_selected) != index)
        return base;
    return active_horizontal_extent(base, min(m_selected_title_width, viewport_extent()));
}

size_t TabStripView::horizontal_alignment_offset() const
{
    if (m_close_alignment_geometry_frozen)
        return m_close_alignment_frozen_offset;
    if (m_presentation_options.horizontal_alignment == WebView::HorizontalTabAlignment::Left)
        return 0;
    auto available = viewport_extent();
    auto extent = projection_content_extent();
    if (extent >= available)
        return 0;
    auto slack = available - extent;
    return m_presentation_options.horizontal_alignment == WebView::HorizontalTabAlignment::Center ? slack / 2 : slack;
}

size_t TabStripView::horizontal_item_start(size_t index) const
{
    return unaligned_horizontal_item_start(index) + horizontal_alignment_offset();
}

size_t TabStripView::unaligned_horizontal_item_start(size_t index) const
{
    auto base = horizontal_item_extent();
    auto dense = uses_dense_horizontal_layout();
    auto start = dense ? index * base : (index - m_short_count_prefix[index]) * base + m_short_width_prefix[index];
    auto nominal_extent = [&](size_t row) { return !dense && m_short_widths[row] ? m_short_widths[row] : base; };
    auto const& selected_for_geometry = m_close_alignment_geometry_frozen ? m_close_alignment_preclose_selected : m_selected;
    if (auto selected_index = projected_horizontal_index(selected_for_geometry); selected_index.has_value() && *selected_index < index
        && (!m_close_alignment_geometry_frozen || selected_for_geometry != m_close_alignment_following_item))
        start = start - nominal_extent(*selected_index) + horizontal_item_extent_at(*selected_index);
    if (m_close_alignment_geometry_frozen && m_close_alignment_following_item.has_value() && m_close_alignment_frozen_target_extent.has_value()) {
        auto target_index = index_of(m_close_alignment_following_item.value());
        if (target_index.has_value()) {
            if (target_index.value() < index)
                start = start - nominal_extent(target_index.value()) + m_close_alignment_frozen_target_extent.value();
            else if (target_index.value() == index && m_close_alignment_target_start.has_value())
                return m_close_alignment_target_start.value();
        }
    }
    return start;
}

QRect TabStripView::close_button_rect(size_t index) const
{
    auto rect = item_rect(index);
    if (m_axis == Axis::Horizontal && rect.width() < COMPACT_TAB_WIDTH) {
        if (rect.width() < 2 * TAB_ICON_SLOT)
            return {};
        auto left = m_presentation_options.close_button_side == CloseButtonSide::Right ? rect.right() - TAB_ICON_SLOT + 1 : rect.left();
        return { left, rect.center().y() - 8, TAB_ICON_SLOT, TAB_ICON_SLOT };
    }
    auto edge = m_presentation_options.close_button_side == CloseButtonSide::Right ? rect.right() - 26 : rect.left() + 8;
    return { edge, rect.center().y() - 9, 18, 18 };
}

QRect TabStripView::audio_button_rect(size_t index) const
{
    auto rect = item_rect(index);
    if (m_axis == Axis::Horizontal && rect.width() < COMPACT_TAB_WIDTH)
        return {};
    if (rect.width() < 18 || rect.height() < 16)
        return {};
    auto audio_left = rect.right() - 23;
    // When a right-side close target fits, keep the audio target just before it. Otherwise
    // keep the audio target inside the row; close_button_visible() suppresses any overlap.
    if (m_presentation_options.show_close_button && m_presentation_options.close_button_side == CloseButtonSide::Right) {
        auto close_rect = close_button_rect(index);
        if (close_rect.left() - rect.left() >= 20)
            audio_left = close_rect.left() - 20;
    }
    audio_left = clamp(audio_left, rect.left() + 2, max(rect.left() + 2, rect.right() - 17));
    return { audio_left, rect.center().y() - 8, 16, 16 };
}

Optional<TabStripView::AudioState> TabStripView::audio_state_for(WebView::ModelItemId item) const
{
    if (item.kind != WebView::ModelItemId::Kind::Tab || !m_audio_provider)
        return {};
    auto const* record = m_model.tab(item.value);
    if (!record || record->window_id != m_window_id)
        return {};
    return m_audio_provider(record->id);
}

bool TabStripView::close_button_visible(WebView::ModelItemId item) const
{
    if (!m_presentation_options.show_close_button || item.kind != WebView::ModelItemId::Kind::Tab)
        return false;
    bool visible = m_presentation_options.close_button_policy == CloseButtonPolicy::Always
        || m_selected == item || m_hovered == item || m_close_button_hovered == item || m_close_button_pressed == item;
    if (!visible)
        return false;
    auto index = index_of(item);
    if (!index.has_value() || close_button_rect(index.value()).isEmpty())
        return false;
    if (audio_state_for(item).has_value() && close_button_rect(index.value()).intersects(audio_button_rect(index.value())))
        return false;
    return true;
}

size_t TabStripView::viewport_extent() const
{
    return static_cast<size_t>(max(0, m_axis == Axis::Horizontal ? viewport()->width() : viewport()->height()));
}

size_t TabStripView::projection_content_extent() const
{
    if (m_axis != Axis::Horizontal)
        return m_projection.size() * static_cast<size_t>(m_presentation_options.vertical_item_height);
    if (!m_close_alignment_geometry_frozen)
        return m_projection.is_empty() ? 0 : unaligned_horizontal_item_start(m_projection.size());

    size_t extent = 0;
    for (size_t index = 0; index < m_projection.size(); ++index)
        extent += horizontal_item_extent_at(index);
    return extent + m_close_alignment_frozen_offset;
}

size_t TabStripView::preferred_projection_content_extent() const
{
    if (m_axis != Axis::Horizontal || m_projection.is_empty())
        return projection_content_extent();

    auto base = static_cast<size_t>(m_presentation_options.preferred_horizontal_item_width);
    auto extent = (m_projection.size() - m_short_count_prefix.last()) * base + m_short_width_prefix.last();
    if (auto index = projected_horizontal_index(m_selected); index.has_value() && !m_short_widths[index.value()])
        extent += active_horizontal_extent(base, m_selected_title_width) - base;
    return extent;
}

static QString label_from_string(String const& text)
{
    auto view = text.bytes_as_string_view();
    return QString::fromUtf8(view.characters_without_null_termination(), static_cast<qsizetype>(view.length()));
}

QString TabStripView::label_for(ProjectionItem const& item) const
{
    if (item.id.kind == WebView::ModelItemId::Kind::Tab) {
        if (auto const* tab = m_model.tab(item.id.value)) {
            auto label = label_from_string(tab->display_title_override.value_or(tab->title));
            return label.isEmpty() ? label_from_string(tab->url.serialize()) : label;
        }
        return {};
    }

    auto const* stack = m_model.stack({ item.id.value });
    if (!stack)
        return {};
    auto label = QStringLiteral("%1 (%2)").arg(label_from_string(stack->name), QString::number(item.leaf_count));
    if (m_stack_headers_show_active_tab && stack->last_active_tab.has_value()) {
        if (auto const* tab = m_model.tab(stack->last_active_tab.value()); tab && tab->window_id == m_window_id) {
            label.append(QStringLiteral(": "));
            label.append(label_from_string(tab->display_title_override.value_or(tab->title)));
        }
    }
    return label;
}

QString TabStripView::painted_label_for(ProjectionItem const& item) const
{
    if (item.id.kind == WebView::ModelItemId::Kind::Tab) {
        if (auto const* tab = m_model.tab(item.id.value)) {
            if ((tab->pinned && m_presentation_options.hide_pinned_tab_titles)
                || (tab->display_title_override.has_value() && *tab->display_title_override == " "sv))
                return {};
        }
    } else if (auto const* stack = m_model.stack({ item.id.value }); stack && stack->name == " "sv) {
        return {};
    }
    return label_for(item);
}

void TabStripView::rebuild_short_widths()
{
    m_short_widths.clear();
    m_short_width_prefix.clear();
    m_short_count_prefix.clear();
    m_short_width_prefix.append(0);
    m_short_count_prefix.append(0);
    auto metrics = fontMetrics();
    auto ordinary_minimum = m_presentation_options.show_close_button ? MINIMUM_HORIZONTAL_WIDTH_WITH_CLOSE : 36;
    for (auto const& item : m_projection) {
        auto label = painted_label_for(item);
        auto width = 38 + metrics.horizontalAdvance(label);
        if (item.id.kind == WebView::ModelItemId::Kind::Tab && m_presentation_options.show_close_button)
            width += 26;
        if (m_model.is_pinned(item.id))
            width += 13;
        if (audio_state_for(item.id).has_value())
            width += 20;
        auto compact_width = label.isEmpty() || width < ordinary_minimum ? static_cast<size_t>(width) : 0;
        m_short_widths.append(compact_width);
        m_short_width_prefix.append(m_short_width_prefix.last() + compact_width);
        m_short_count_prefix.append(m_short_count_prefix.last() + (compact_width != 0 ? 1 : 0));
    }
}

bool TabStripView::update_selected_title_width()
{
    size_t width = 0;
    if (auto index = projected_horizontal_index(m_selected); index.has_value()) {
        auto const& item = m_projection[index.value()];
        auto is_tab = item.id.kind == WebView::ModelItemId::Kind::Tab;
        if (is_tab || m_stack_headers_show_active_tab) {
            // Allow space for text padding, the leading favicon, and the audio and close targets.
            auto padding = 18 + 22;
            if (is_tab) {
                padding += 20;
                if (m_presentation_options.show_close_button)
                    padding += 25;
                if (m_presentation_options.show_tab_thumbnails)
                    padding += m_presentation_options.tab_thumbnail_height * 16 / 9 + 6;
            } else if (item.depth > 0) {
                padding += 10;
            }
            auto label = painted_label_for(item);
            if (label != m_measured_title) {
                m_measured_title_advance = fontMetrics().horizontalAdvance(label);
                m_measured_title = AK::move(label);
            }
            if (!m_measured_title.isEmpty())
                width = min(MAX_ACTIVE_TAB_TITLE_WIDTH, static_cast<size_t>(max(0, m_measured_title_advance)) + padding);
        }
    }
    if (m_selected_title_width == width)
        return false;
    m_selected_title_width = width;
    return true;
}

void TabStripView::paintEvent(QPaintEvent* event)
{
    QPainter painter(viewport());
    painter.setFont(font());
    painter.fillRect(event->rect(), palette().brush(QPalette::Base));
    m_last_painted_count = 0;
    auto reduced_emojis = m_presentation_options.reduced_emojis;
    auto horizontal = m_axis == Axis::Horizontal;
    auto hangs_below_edge = horizontal && (m_horizontal_tabs_at_bottom || !m_presentation_options.tabs_on_top);
    auto range = visible_range();
    auto first = range.first > PAINT_OVERSCAN_ITEMS ? range.first - PAINT_OVERSCAN_ITEMS : 0;
    auto end = min(m_projection.size(), range.end + PAINT_OVERSCAN_ITEMS);
    for (size_t index = first; index < end; ++index) {
        auto rect = item_rect(index);
        if (!event->region().intersects(rect))
            continue;
        ++m_last_painted_count;
        auto const& item = m_projection[index];
        bool selected = m_selected == item.id || (item.id.kind == WebView::ModelItemId::Kind::Tab && m_multi_selection.contains(item.id.value));
        bool is_stack_header = item.id.kind == WebView::ModelItemId::Kind::Stack;
        bool selected_stack_header = selected && is_stack_header;
        bool hovered = m_hovered == item.id;
        auto background = selected && !selected_stack_header ? palette().brush(QPalette::Highlight) : hovered || selected_stack_header ? palette().brush(QPalette::AlternateBase)
                                                                                                                                         : palette().brush(QPalette::Base);
        auto foreground = selected && !selected_stack_header ? palette().color(QPalette::HighlightedText) : palette().color(QPalette::Text);
        bool compact_icon = m_axis == Axis::Horizontal && rect.width() < COMPACT_TAB_WIDTH;
        auto horizontal_spacing = m_axis == Axis::Horizontal && (compact_icon || m_presentation_options.remove_tab_spacing_when_maximized) ? 0 : 2;
        auto inset = rect.adjusted(horizontal_spacing, 2, -horizontal_spacing, -2);
        painter.setPen(Qt::NoPen);
        painter.setBrush(background);
        auto card_radius = Theme::chrome_corner_radius(4);
        auto card = inset;
        if (hangs_below_edge)
            card.setTop(rect.top());
        auto draw_card = [&](QRectF bounds) {
            if (!hangs_below_edge) {
                painter.drawRoundedRect(bounds, card_radius, card_radius);
                return;
            }
            auto radius = min(static_cast<qreal>(card_radius), min(bounds.width(), bounds.height()) / 2);
            QPainterPath shape;
            shape.moveTo(bounds.topLeft());
            shape.lineTo(bounds.topRight());
            shape.lineTo(bounds.right(), bounds.bottom() - radius);
            shape.quadTo(bounds.bottomRight(), QPointF(bounds.right() - radius, bounds.bottom()));
            shape.lineTo(bounds.left() + radius, bounds.bottom());
            shape.quadTo(bounds.bottomLeft(), QPointF(bounds.left(), bounds.bottom() - radius));
            shape.closeSubpath();
            painter.drawPath(shape);
        };
        draw_card(card);
        if (selected_stack_header) {
            auto outline = palette().color(QPalette::Highlight);
            outline.setAlpha(110);
            painter.setPen(QPen(outline, 1));
            painter.setBrush(Qt::NoBrush);
            draw_card(card.adjusted(1, 0, -1, -1));
            painter.setPen(Qt::NoPen);
        }
        if (m_is_dragging && m_left_pressed_item == item.id) {
            auto placeholder = palette().color(QPalette::Highlight);
            placeholder.setAlpha(34);
            painter.fillRect(inset, placeholder);
            auto outline = palette().color(QPalette::Highlight);
            outline.setAlpha(150);
            auto pen = QPen(outline, 1, Qt::DashLine);
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            draw_card(card.adjusted(1, 0, -1, -1));
        }
        auto stack_color = [&](WebView::StackId id) {
            auto* stack = m_model.stack(id);
            if (stack) {
                auto bytes = stack->color.bytes_as_string_view();
                auto color = QColor(QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length())));
                if (color.isValid())
                    return color;
            }
            return palette().color(QPalette::Highlight);
        };
        if (m_axis == Axis::Horizontal && m_inline_expanded_stacks.has_value()) {
            Optional<WebView::StackId> accent_stack;
            if (is_stack_header && m_inline_expanded_stacks->contains_slow(WebView::StackId { item.id.value }))
                accent_stack = WebView::StackId { item.id.value };
            else if (item.parent_projection_index.has_value())
                accent_stack = WebView::StackId { m_projection[*item.parent_projection_index].id.value };
            if (accent_stack.has_value()) {
                auto color = stack_color(*accent_stack);
                if (!selected || is_stack_header) {
                    auto tint = color;
                    tint.setAlpha(42);
                    painter.setBrush(tint);
                    draw_card(card);
                }
                painter.fillRect(QRect { inset.left(), inset.bottom() - 2, inset.width(), 3 }, color);
            }
        }
        painter.setPen(foreground);

        auto label = painted_label_for(item);
        QIcon icon;
        bool hibernated = false;
        bool loading = false;
        QColor stack_accent;
        if (item.id.kind == WebView::ModelItemId::Kind::Stack) {
            auto* stack = m_model.stack({ item.id.value });
            if (!stack)
                continue;
            // A stack header stands in for its last active tab when the group is collapsed.
            // Mirror that tab's sleep cue so the state remains visible without expanding the stack.
            if (stack->last_active_tab.has_value()) {
                if (auto const* active = m_model.tab(stack->last_active_tab.value()); active && active->window_id == m_window_id)
                    hibernated = active->lifecycle == WebView::TabLifecycle::Hibernated || active->lifecycle == WebView::TabLifecycle::Dormant;
            }
            stack_accent = stack_color(stack->id);
            // This bounded model lookup validates the cached last-active ID as a descendant and never materializes a tab.
            if (m_icon_provider) {
                auto representative = m_model.preferred_descendant(stack->id, 64);
                if (!representative.is_error() && representative.value().has_value())
                    icon = m_icon_provider(representative.value().value());
            }
        } else {
            auto* tab = m_model.tab(item.id.value);
            if (!tab)
                continue;
            hibernated = tab->lifecycle == WebView::TabLifecycle::Hibernated || tab->lifecycle == WebView::TabLifecycle::Dormant;
            loading = m_loading_provider && m_loading_provider(tab->id);
            if (m_icon_provider)
                icon = m_icon_provider(tab->id);
        }
        auto audio_state = audio_state_for(item.id);
        if (m_axis == Axis::Vertical)
            inset.adjust(static_cast<int>(item.depth * 16), 0, 0, 0);
        auto text_rect = inset.adjusted(8, 0, -6, 0);
        if (item.id.kind == WebView::ModelItemId::Kind::Stack && item.depth > 0)
            text_rect.adjust(10, 0, 0, 0);
        bool reserve_close_space = item.id.kind == WebView::ModelItemId::Kind::Tab
            && (m_axis == Axis::Horizontal ? m_presentation_options.show_close_button : close_button_visible(item.id));
        if (reserve_close_space) {
            if (m_presentation_options.close_button_side == CloseButtonSide::Right)
                text_rect.setRight(close_button_rect(index).left() - 4);
            else
                text_rect.setLeft(close_button_rect(index).right() + 4);
        }
        if (compact_icon) {
            text_rect = rect;
            if (reserve_close_space && rect.width() >= 2 * TAB_ICON_SLOT) {
                if (m_presentation_options.close_button_side == CloseButtonSide::Right)
                    text_rect.adjust(0, 0, -TAB_ICON_SLOT, 0);
                else
                    text_rect.adjust(TAB_ICON_SLOT, 0, 0, 0);
            }
            text_rect.setLeft(text_rect.left() + (text_rect.width() - TAB_ICON_SLOT) / 2);
            label.clear();
            audio_state.clear();
        }
        if (audio_state.has_value()) {
            auto audio_rect = audio_button_rect(index);
            if (audio_rect.left() > text_rect.left())
                text_rect.setRight(min(text_rect.right(), audio_rect.left() - 4));
        }
        auto item_drag_feedback = m_drag_feedback_item == item.id ? m_drag_feedback : Optional<DragFeedback> {};
        auto is_docking_feedback = item_drag_feedback.has_value()
            && (item_drag_feedback.value() == DragFeedback::GroupPending || item_drag_feedback.value() == DragFeedback::Group);
        QRect docking_glyph_rect;
        // Reserve a small, separate trailing slot so the docking cue never paints over the tab title or close target.
        if (is_docking_feedback && text_rect.width() >= 78) {
            docking_glyph_rect = QRect(text_rect.right() - 15, text_rect.center().y() - 7, 14, 14);
            text_rect.setRight(docking_glyph_rect.left() - 3);
        }
        constexpr int icon_size = 16;
        if (!compact_icon && m_model.is_pinned(item.id)) {
            QRect pin_rect { text_rect.left(), text_rect.center().y() - 7, 14, 14 };
            static auto const emoji_family = []() -> QString {
                auto families = QFontDatabase::families();
                for (auto const& name : { QStringLiteral("Apple Color Emoji"), QStringLiteral("Segoe UI Emoji"), QStringLiteral("Noto Color Emoji"), QObject::tr("Noto Emoji"), QObject::tr("Twemoji Mozilla") }) {
                    if (families.contains(name))
                        return name;
                }
                return {};
            }();
            auto pin_font = painter.font();
            if (!emoji_family.isEmpty())
                pin_font.setFamily(emoji_family);
            pin_font.setPixelSize(13);
            if (QFontMetrics(pin_font).inFontUcs4(0x1F4CC)) {
                painter.save();
                painter.setFont(pin_font);
                painter.drawText(pin_rect, Qt::AlignCenter, QStringLiteral("📌"));
                painter.restore();
            } else {
                painter.save();
                painter.translate(pin_rect.center());
                painter.rotate(45);
                painter.setBrush(foreground);
                painter.drawRect(QRect(-3, -5, 6, 2));
                painter.drawRect(QRect(-2, -3, 4, 5));
                painter.drawLine(QPoint(-3, 2), QPoint(3, 2));
                painter.drawLine(QPoint(0, 2), QPoint(0, 6));
                painter.restore();
            }
            text_rect.adjust(13, 0, 0, 0);
        }
        bool draw_sleep_indicator = hibernated;
        bool draw_favicon = !icon.isNull() || item.id.kind == WebView::ModelItemId::Kind::Tab;
        bool overlay_sleep_indicator = draw_sleep_indicator && draw_favicon;
        bool draw_stack_fallback = is_stack_header && icon.isNull();
        painter.save();
        painter.setClipRect(rect);
        if (draw_sleep_indicator || draw_favicon || draw_stack_fallback || (loading && (m_presentation_options.load_progress_mode == WebView::TabLoadProgressMode::FaviconProgress
                                             || m_presentation_options.load_progress_mode == WebView::TabLoadProgressMode::FaviconSpinner))) {
            QRect icon_rect { text_rect.left(), text_rect.center().y() - icon_size / 2, icon_size, icon_size };
            if (draw_favicon) {
                auto shown = icon;
                if (shown.isNull()) {
                    // Icon-only tabs without a site favicon still need a mark, or the card is empty.
                    shown = create_chrome_icon(ChromeIcon::Globe, Theme::chrome_palette(*this));
                }
                shown.paint(&painter, icon_rect, Qt::AlignCenter, hibernated && m_presentation_options.dim_hibernated_tabs && !selected ? QIcon::Disabled : QIcon::Normal);
            } else if (draw_sleep_indicator) {
                // Without a favicon, use the leading icon slot so the cue remains visible in narrow rows.
                painter.setPen(foreground);
                painter.drawText(icon_rect, Qt::AlignCenter, reduced_emojis ? QStringLiteral("zZ") : QStringLiteral("💤"));
            } else if (draw_stack_fallback) {
                painter.save();
                painter.setPen(QPen(palette().color(QPalette::Mid), 1.3));
                painter.setBrush(palette().color(QPalette::Base));
                painter.drawRoundedRect(icon_rect.adjusted(2, 3, -2, -2), 2, 2);
                painter.drawRoundedRect(icon_rect.adjusted(5, 1, -1, -4), 2, 2);
                painter.restore();
            }
            if (loading && (m_presentation_options.load_progress_mode == WebView::TabLoadProgressMode::FaviconProgress
                               || m_presentation_options.load_progress_mode == WebView::TabLoadProgressMode::FaviconSpinner)) {
                auto ring_color = selected ? palette().color(QPalette::HighlightedText) : palette().color(QPalette::Highlight);
                painter.setPen(QPen(ring_color, m_presentation_options.load_progress_mode == WebView::TabLoadProgressMode::FaviconSpinner ? 2 : 1));
                painter.setBrush(Qt::NoBrush);
                auto start_angle = SystemAppearance::prefers_reduced_motion() ? 30 : static_cast<int>(m_loading_activity_phase) * 22;
                auto span = m_presentation_options.load_progress_mode == WebView::TabLoadProgressMode::FaviconSpinner ? 245 : 110;
                painter.drawArc(icon_rect.adjusted(1, 1, -1, -1), start_angle * 16, span * 16);
            }
            if (overlay_sleep_indicator) {
                auto sleep_rect = icon_rect.adjusted(-2, -3, 2, 2);
                painter.save();
                auto badge_font = painter.font();
                badge_font.setPixelSize(reduced_emojis ? 14 : 18);
                painter.setFont(badge_font);
                painter.setPen(foreground);
                painter.drawText(sleep_rect, Qt::AlignCenter, reduced_emojis ? QStringLiteral("zZ") : QStringLiteral("💤"));
                painter.restore();
            }
            if (draw_favicon || draw_sleep_indicator || draw_stack_fallback)
                text_rect.adjust(icon_size + 6, 0, 0, 0);
        }
        if (item.id.kind == WebView::ModelItemId::Kind::Tab && !compact_icon && m_presentation_options.show_tab_thumbnails && !m_short_widths[index]) {
            auto desired_thumbnail_size = QSize(m_presentation_options.tab_thumbnail_height * 16 / 9, m_presentation_options.tab_thumbnail_height);
            auto available_width = max(0, text_rect.width() - 6);
            auto thumbnail_width = min(desired_thumbnail_size.width(), available_width);
            // Small active-tab widths can leave less room than the preview aspect ratio. Suppress tiny
            // images rather than paint under the close button or obscure the tab label.
            if (thumbnail_width >= 16) {
                auto thumbnail_height = min(desired_thumbnail_size.height(), max(9, thumbnail_width * 9 / 16));
                auto thumbnail_size = QSize(thumbnail_width, thumbnail_height);
                auto thumbnail_rect = QRect(text_rect.left(), inset.center().y() - thumbnail_size.height() / 2, thumbnail_size.width(), thumbnail_size.height());
                auto thumbnail = m_inline_thumbnail_cache.find(item.id.value);
                if (thumbnail != m_inline_thumbnail_cache.end() && thumbnail->value.requested_size != thumbnail_size) {
                    m_inline_thumbnail_cache.remove(item.id.value);
                    thumbnail = m_inline_thumbnail_cache.end();
                }
                if (thumbnail == m_inline_thumbnail_cache.end() && index >= range.first && index < range.end && m_thumbnail_provider) {
                    if (auto pixmap = m_thumbnail_provider(item.id.value, thumbnail_size * 2); pixmap.has_value() && !pixmap->isNull()) {
                        if (m_inline_thumbnail_cache.size() >= 128) {
                            auto oldest = m_inline_thumbnail_cache.begin()->key;
                            m_inline_thumbnail_cache.remove(oldest);
                        }
                        m_inline_thumbnail_cache.set(item.id.value, CachedInlineThumbnail { thumbnail_size, pixmap->scaled(thumbnail_size, Qt::KeepAspectRatio, Qt::SmoothTransformation) });
                        thumbnail = m_inline_thumbnail_cache.find(item.id.value);
                    }
                }
                if (thumbnail != m_inline_thumbnail_cache.end()) {
                    painter.save();
                    painter.setClipRect(text_rect);
                    painter.drawPixmap(thumbnail_rect, thumbnail->value.pixmap);
                    painter.restore();
                } else if (hibernated) {
                    painter.setPen(palette().color(QPalette::Mid));
                    painter.setBrush(palette().color(QPalette::AlternateBase));
                    painter.drawRoundedRect(thumbnail_rect, 3, 3);
                    painter.setPen(foreground);
                    painter.drawText(thumbnail_rect, Qt::AlignCenter, QObject::tr("Sleeping"));
                }
                text_rect.adjust(thumbnail_size.width() + 6, 0, 0, 0);
            }
        }
        if (hibernated && m_presentation_options.dim_hibernated_tabs && !selected) {
            auto dimmed = foreground;
            dimmed.setAlphaF(0.6f);
            painter.setPen(dimmed);
        }
        // Horizontal tabs and stack headers keep their icon when the space left for text is too narrow.
        constexpr int minimum_title_width = 24;
        bool compact_inactive_tab = !is_stack_header && m_presentation_options.compact_tab_titles && !horizontal_item_is_active(index);
        if (m_axis == Axis::Horizontal && (compact_inactive_tab
                || (text_rect.width() < minimum_title_width && painter.fontMetrics().horizontalAdvance(label) > text_rect.width())))
            label.clear();
        if (!label.isEmpty()) {
            auto elided = painter.fontMetrics().elidedText(label, Qt::ElideRight, text_rect.width());
            // A lone "…" is not a title; the icon already identifies the tab.
            if (elided == QStringLiteral("…") || elided == QStringLiteral("..."))
                elided.clear();
            if (!elided.isEmpty())
                painter.drawText(text_rect, Qt::AlignVCenter | Qt::AlignLeft, elided);
        }
        if (audio_state.has_value() && !audio_state->icon.isNull()) {
            auto audio_rect = audio_button_rect(index);
            if (m_audio_button_hovered == item.id) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(palette().color(QPalette::Button));
                painter.drawEllipse(audio_rect.adjusted(-1, -1, 1, 1));
            }
            audio_state->icon.paint(&painter, audio_rect, Qt::AlignCenter);
        }
        if (item.id.kind == WebView::ModelItemId::Kind::Tab && m_presentation_options.show_unread_indicators
            && m_attention_provider && m_attention_provider(item.id.value)) {
            auto indicator_color = selected ? palette().color(QPalette::HighlightedText) : palette().color(QPalette::Highlight);
            painter.setPen(QPen(indicator_color, 2));
            painter.setBrush(indicator_color);
            switch (m_presentation_options.unread_indicator_style) {
            case WebView::TabUnreadIndicatorStyle::Dot:
                painter.setPen(Qt::NoPen);
                painter.drawEllipse(QRect(inset.right() - 8, inset.top() + 5, 6, 6));
                break;
            case WebView::TabUnreadIndicatorStyle::Corner:
                {
                    QPolygon corner_marker;
                    corner_marker << QPoint { inset.right() - 2, inset.top() + 2 }
                                  << QPoint { inset.right() - 10, inset.top() + 2 }
                                  << QPoint { inset.right() - 2, inset.top() + 10 };
                    painter.drawPolygon(corner_marker);
                }
                break;
            case WebView::TabUnreadIndicatorStyle::Underline:
                painter.drawLine(inset.left() + 5, inset.bottom() - 2, inset.right() - 5, inset.bottom() - 2);
                break;
            }
        }
        if (loading && m_presentation_options.load_progress_mode == WebView::TabLoadProgressMode::ProgressBar) {
            auto bar = QRect { inset.left() + 2, inset.bottom() - 3, max(0, inset.width() - 4), 2 };
            painter.fillRect(bar, palette().color(QPalette::Mid));
            auto activity_width = max(8, bar.width() / 3);
            auto travel = max(0, bar.width() - activity_width);
            auto x = bar.left() + (travel * m_loading_activity_phase / 15);
            if (SystemAppearance::prefers_reduced_motion())
                x = bar.left() + travel / 2;
            painter.fillRect(QRect { x, bar.top(), min(activity_width, bar.right() - x + 1), bar.height() }, palette().color(QPalette::Highlight));
        }
        painter.restore();
        painter.setPen(palette().color(QPalette::Mid));
        if (hangs_below_edge)
            painter.drawLine(rect.topLeft(), rect.topRight());
        else
            painter.drawLine(rect.bottomLeft(), rect.bottomRight());

        auto accent_y = hangs_below_edge ? card.bottom() - 3 : rect.bottom() - 3;
        if (stack_accent.isValid()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(stack_accent);
            if (m_axis == Axis::Horizontal)
                painter.drawRect(QRect { rect.left() + 5, accent_y, max(0, rect.width() - 10), 3 });
            else
                painter.drawRect(QRect { rect.left() + 3, rect.top() + 5, 3, max(0, rect.height() - 10) });
        } else if (m_axis == Axis::Horizontal && m_selected == item.id && item.id.kind == WebView::ModelItemId::Kind::Tab) {
            painter.fillRect(QRect { rect.left() + 5, accent_y, max(0, rect.width() - 10), 3 }, palette().color(QPalette::Highlight));
        }
        if (m_drag_feedback_item == item.id && m_drag_feedback.has_value()) {
            auto feedback = m_drag_feedback.value();
            painter.save();
            painter.setClipRect(rect);
            painter.setRenderHint(QPainter::Antialiasing, true);
            if (feedback == DragFeedback::GroupPending || feedback == DragFeedback::Group) {
                auto const& chrome = Theme::chrome(palette());
                auto is_brand_theme = chrome.brand_edge.isValid();
                auto is_private_theme = Theme::is_private(palette());
                auto accent = is_brand_theme ? chrome.brand_edge : (is_private_theme ? chrome.icon : Theme::accent());
                auto secondary = is_brand_theme && chrome.brand_secondary.isValid()
                    ? chrome.brand_secondary
                    : (is_private_theme ? chrome.muted : accent.lighter(118));
                bool reduced_motion = SystemAppearance::prefers_reduced_motion();
                auto progress = clamp(m_drag_group_progress, 0.0, 1.0);
                auto eased = reduced_motion ? 1.0 : Motion::move_easing().valueForProgress(progress);

                // Pending feedback is a pair of small cards easing together. Reduced motion uses
                // the settled silhouette from the start; the dwell timer and drop semantics are unchanged.
                if (!docking_glyph_rect.isEmpty()) {
                    qreal separation = reduced_motion ? 0.0 : (1.0 - eased) * 3.0;
                    QRectF back_card(docking_glyph_rect.left() + 2.0 - separation, docking_glyph_rect.top() + 2.0, 9.0, 10.0);
                    QRectF front_card(docking_glyph_rect.left() + 3.0 + separation, docking_glyph_rect.top(), 9.0, 11.0);
                    auto back_fill = secondary;
                    auto front_fill = accent;
                    back_fill.setAlpha(feedback == DragFeedback::Group ? 170 : 105);
                    front_fill.setAlpha(feedback == DragFeedback::Group ? 220 : 145);
                    painter.setPen(QPen(secondary, 1));
                    painter.setBrush(back_fill);
                    painter.drawRoundedRect(back_card, Theme::chrome_corner_radius(3), Theme::chrome_corner_radius(3));
                    painter.setPen(QPen(accent, 1));
                    painter.setBrush(front_fill);
                    painter.drawRoundedRect(front_card, Theme::chrome_corner_radius(3), Theme::chrome_corner_radius(3));
                    if (is_brand_theme) {
                        auto stripe_width = 2;
                        auto stripe_x = docking_glyph_rect.left() + 2;
                        for (size_t accent_index = 0; accent_index < open_clank_accents.size(); ++accent_index)
                            painter.fillRect(QRect(stripe_x + static_cast<int>(accent_index) * stripe_width, docking_glyph_rect.bottom() - 2, stripe_width - 1, 1), QColor::fromRgb(open_clank_accents[accent_index]));
                    }
                }

                auto outline = feedback == DragFeedback::Group || !is_brand_theme ? accent : secondary;
                outline.setAlpha(feedback == DragFeedback::Group ? 235 : (is_brand_theme ? 110 + qRound(35 * eased) : 220));
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(outline, feedback == DragFeedback::Group ? 2 : 1.5));
                auto outline_inset = inset.adjusted(1, 1, -1, -1);
                painter.drawRoundedRect(outline_inset, Theme::chrome_corner_radius(6), Theme::chrome_corner_radius(6));
                if (feedback == DragFeedback::Group && is_brand_theme) {
                    auto marker = chrome.brand_secondary.isValid() ? chrome.brand_secondary : secondary;
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(marker);
                    auto marker_size = max(0, min(4, min(outline_inset.width(), outline_inset.height())));
                    if (marker_size > 0)
                        painter.drawEllipse(QRect(outline_inset.right() - marker_size - 2, outline_inset.top() + 2, marker_size, marker_size));
                }
            } else {
                painter.setPen(QPen(palette().color(QPalette::Highlight), 3));
                if (m_axis == Axis::Horizontal) {
                    auto x = feedback == DragFeedback::ReorderBefore ? rect.left() + 1 : rect.right() - 1;
                    painter.drawLine(x, rect.top() + 3, x, rect.bottom() - 3);
                } else {
                    auto y = feedback == DragFeedback::ReorderBefore ? rect.top() + 1 : rect.bottom() - 1;
                    painter.drawLine(rect.left() + 3, y, rect.right() - 3, y);
                }
            }
            painter.restore();
        }

        if (close_button_visible(item.id)) {
            auto close_rect = close_button_rect(index);
            auto hovered_close = m_close_button_hovered == item.id;
            auto pressed_close = m_close_button_pressed == item.id;
            auto focused_close = hasFocus() && m_focus_id == item.id;
            painter.save();
            painter.setPen(Qt::NoPen);
            if (pressed_close)
                painter.setBrush(palette().color(QPalette::Highlight));
            else if (hovered_close)
                painter.setBrush(palette().color(QPalette::Button));
            else
                painter.setBrush(Qt::NoBrush);
            if (pressed_close || hovered_close)
                painter.drawEllipse(close_rect);
            if (focused_close) {
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(palette().color(QPalette::Highlight), 1.5));
                painter.drawEllipse(close_rect.adjusted(-2, -2, 2, 2));
                painter.setPen(QPen(pressed_close ? palette().color(QPalette::HighlightedText) : foreground, 1.5, Qt::SolidLine, Qt::RoundCap));
            }
            auto glyph = pressed_close ? palette().color(QPalette::HighlightedText) : foreground;
            painter.setPen(QPen(glyph, 1.5, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(close_rect.topLeft() + QPoint(5, 5), close_rect.bottomRight() - QPoint(5, 5));
            painter.drawLine(close_rect.topRight() + QPoint(-5, 5), close_rect.bottomLeft() + QPoint(5, -5));
            painter.restore();
        }
    }

    if (m_axis == Axis::Horizontal && horizontalScrollBar()->maximum() > 0) {
        auto width = min(16, viewport()->width() / 4);
        if (horizontalScrollBar()->value() > 0) {
            QLinearGradient fade(0, 0, width, 0);
            auto base = palette().color(QPalette::Base);
            base.setAlpha(235);
            fade.setColorAt(0, base);
            base.setAlpha(0);
            fade.setColorAt(1, base);
            painter.fillRect(QRect(0, 0, width, viewport()->height()), fade);
            painter.setPen(palette().color(QPalette::Mid));
            painter.drawText(QRect(0, 0, width, viewport()->height()), Qt::AlignCenter, QStringLiteral("‹"));
        }
        if (horizontalScrollBar()->value() < horizontalScrollBar()->maximum()) {
            QLinearGradient fade(viewport()->width() - width, 0, viewport()->width(), 0);
            auto base = palette().color(QPalette::Base);
            base.setAlpha(0);
            fade.setColorAt(0, base);
            base.setAlpha(235);
            fade.setColorAt(1, base);
            painter.fillRect(QRect(viewport()->width() - width, 0, width, viewport()->height()), fade);
            painter.setPen(palette().color(QPalette::Mid));
            painter.drawText(QRect(viewport()->width() - width, 0, width, viewport()->height()), Qt::AlignCenter, QStringLiteral("›"));
        }
    }
    if (m_append_drop_feedback) {
        painter.save();
        painter.setPen(QPen(palette().color(QPalette::Highlight), 3));
        if (m_axis == Axis::Horizontal) {
            auto content_end = static_cast<int>(projection_content_extent()) - horizontalScrollBar()->value();
            auto x = clamp(content_end, 1, max(1, viewport()->width() - 2));
            painter.drawLine(x, 3, x, max(3, viewport()->height() - 3));
        } else {
            auto content_end = static_cast<int>(projection_content_extent()) - verticalScrollBar()->value();
            auto y = clamp(content_end, 1, max(1, viewport()->height() - 2));
            painter.drawLine(3, y, max(3, viewport()->width() - 3), y);
        }
        painter.restore();
    }
}

void TabStripView::set_trailing_action_button(QToolButton* button)
{
    if (m_trailing_action_button != button) {
        if (m_trailing_action_button)
            m_trailing_action_button->hide();
        m_trailing_action_button = button;
    }
    if (!button) {
        if (m_trailing_action_reserved_width != 0) {
            m_trailing_action_reserved_width = 0;
            setViewportMargins(0, 0, 0, 0);
            update_scrollbars();
            viewport()->update();
        }
        return;
    }
    button->setParent(this);
    if (m_trailing_action_reserved_width != button->width()) {
        m_trailing_action_reserved_width = button->width();
        setViewportMargins(0, 0, m_trailing_action_reserved_width, 0);
        update_scrollbars();
        viewport()->update();
    }
    button->show();
    update_trailing_action_button_geometry();
}

int TabStripView::visible_horizontal_content_end() const
{
    if (m_axis != Axis::Horizontal || m_projection.is_empty())
        return 0;
    auto last_index = m_projection.size() - 1;
    auto logical_end = horizontal_item_start(last_index) + horizontal_item_extent_at(last_index);
    auto bounded_end = static_cast<int>(min(logical_end, static_cast<size_t>(NumericLimits<int>::max())));
    return clamp(bounded_end - horizontalScrollBar()->value() - m_close_alignment_transient_offset, 0, viewport()->width());
}

void TabStripView::update_trailing_action_button_geometry()
{
    auto content_end = visible_horizontal_content_end();
    if (content_end != m_last_visible_horizontal_content_end) {
        m_last_visible_horizontal_content_end = content_end;
        if (m_on_horizontal_content_end_changed)
            m_on_horizontal_content_end_changed();
    }
    if (!m_trailing_action_button)
        return;
    auto* button = m_trailing_action_button.data();

    constexpr int gap_after_last_item = 7;
    auto viewport_geometry = viewport()->geometry();
    auto reserved_edge = viewport_geometry.right() + 1;
    auto x_after_content = viewport_geometry.left() + content_end + gap_after_last_item;
    auto x = min(x_after_content, reserved_edge);
    x = min(x, width() - frameWidth() - button->width());
    auto y = max(frameWidth(), (height() - button->height()) / 2);
    button->move(x, y);
    button->raise();
}

bool TabStripView::trailing_action_button_contains_global(QPoint global_position) const
{
    if (!m_trailing_action_button || !m_trailing_action_button->isVisible())
        return false;
    auto* button = m_trailing_action_button.data();
    return QRect(button->mapToGlobal(QPoint {}), button->size()).contains(global_position);
}

void TabStripView::changeEvent(QEvent* event)
{
    QAbstractScrollArea::changeEvent(event);
    if (event->type() != QEvent::FontChange)
        return;
    m_measured_title.clear();
    m_measured_title_advance = 0;
    rebuild_short_widths();
    if (m_selected.has_value()) {
        update_scrollbars();
        ensure_visible(m_selected.value());
        viewport()->update();
    }
}

void TabStripView::resizeEvent(QResizeEvent* event)
{
    QAbstractScrollArea::resizeEvent(event);
    m_inline_thumbnail_cache.clear();
    update_scrollbars();
    refresh_loading_activity();
    if (!m_is_dragging && !m_native_drag_active && m_selected.has_value())
        ensure_visible(m_selected.value());
    if (m_on_geometry_changed)
        m_on_geometry_changed();
}

void TabStripView::scrollContentsBy(int, int)
{
    hide_hover_preview();
    m_hovered.clear();
    update_trailing_action_button_geometry();
    m_inline_thumbnail_cache.clear();
    refresh_loading_activity();
    viewport()->update();
    if (m_on_geometry_changed)
        m_on_geometry_changed();
}

void TabStripView::mousePressEvent(QMouseEvent* event)
{
    hide_hover_preview();
    // A lost release can leave a previous drag active. Cancel it before this
    // press replaces the source so the shared two-row controller is cleared.
    cancel_pointer_drag();
    if (event->button() == Qt::LeftButton && m_axis == Axis::Horizontal) {
        constexpr int edge_width = 12;
        auto x = event->position().toPoint().x();
        if (x < edge_width && horizontalScrollBar()->value() > 0) {
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() - max(48, horizontalScrollBar()->pageStep() * 3 / 4));
            event->accept();
            return;
        }
        if (x >= viewport()->width() - edge_width && horizontalScrollBar()->value() < horizontalScrollBar()->maximum()) {
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() + max(48, horizontalScrollBar()->pageStep() * 3 / 4));
            event->accept();
            return;
        }
    }
    auto item = item_at(event->position().toPoint());
    if (!item.has_value()) {
        if (event->button() == Qt::LeftButton && m_axis == Axis::Horizontal) {
            constexpr int edge_width = 12;
            auto x = event->position().toPoint().x();
            if (x < edge_width && horizontalScrollBar()->value() > 0) {
                horizontalScrollBar()->setValue(horizontalScrollBar()->value() - max(48, horizontalScrollBar()->pageStep() * 3 / 4));
                event->accept();
                return;
            }
            if (x >= viewport()->width() - edge_width && horizontalScrollBar()->value() < horizontalScrollBar()->maximum()) {
                horizontalScrollBar()->setValue(horizontalScrollBar()->value() + max(48, horizontalScrollBar()->pageStep() * 3 / 4));
                event->accept();
                return;
            }
        }
        QAbstractScrollArea::mousePressEvent(event);
        return;
    }
    setFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::LeftButton && item->kind == WebView::ModelItemId::Kind::Tab) {
        auto index = index_of(item.value());
        if (index.has_value() && audio_state_for(item.value()).has_value() && audio_button_rect(index.value()).contains(event->position().toPoint())) {
            m_audio_button_pressed = item.value();
            m_audio_button_hovered = item.value();
            viewport()->update(item_rect(index.value()));
            event->accept();
            return;
        }
    }
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier && item->kind == WebView::ModelItemId::Kind::Tab) {
        auto index = index_of(item.value());
        if (index.has_value() && close_button_visible(item.value()) && close_button_rect(index.value()).contains(event->position().toPoint())) {
            m_close_button_pressed = item.value();
            m_close_button_hovered = item.value();
            viewport()->update(item_rect(index.value()));
            event->accept();
            return;
        }
    }
    if (event->button() == Qt::RightButton) {
        if (m_on_context_requested)
            m_on_context_requested(item.value(), event->globalPosition().toPoint());
    } else if (event->button() == Qt::MiddleButton) {
        if (m_on_close_requested)
            m_on_close_requested(item.value());
    } else if (event->button() == Qt::LeftButton) {
        m_left_pressed_item = item.value();
        m_left_press_position = event->position().toPoint();
        m_left_press_was_unmodified = event->modifiers() == Qt::NoModifier;
        m_selection_gesture_only = m_presentation_options.selection_enabled && (event->modifiers().testFlag(Qt::ControlModifier) || event->modifiers().testFlag(Qt::ShiftModifier));
        if (item->kind == WebView::ModelItemId::Kind::Tab && m_selection_gesture_only) {
            auto old_focus = m_focus_id;
            m_focus_id = item.value();
            bool selection_notified = false;
            if (event->modifiers().testFlag(Qt::ShiftModifier)) {
                select_range_to(item.value());
                selection_notified = true;
            } else {
                auto* record = m_model.tab(item->value);
                if (record && record->window_id == m_window_id && !record->pinned) {
                    Optional<WebView::SessionTabId> initial_active;
                    if (m_multi_selection.is_empty() && m_presentation_options.include_active_tab_in_initial_selection) {
                        auto active_tab = m_model.active_tab(m_window_id);
                        auto* active_record = active_tab.has_value() ? m_model.tab(active_tab.value()) : nullptr;
                        if (active_tab.has_value() && active_record && active_record->window_id == m_window_id
                            && active_record->parent_stack == record->parent_stack && !active_record->pinned
                            && index_of(WebView::ModelItemId::tab(active_tab.value())).has_value()) {
                            initial_active = active_tab;
                            m_multi_selection.set(active_tab.value(), true);
                        }
                    }
                    if (m_multi_selection.contains(item->value) && (!initial_active.has_value() || initial_active.value() != item->value))
                        m_multi_selection.remove(item->value);
                    else if (!m_multi_selection.contains(item->value))
                        m_multi_selection.set(item->value, true);
                    m_selection_anchor = initial_active.has_value() ? WebView::ModelItemId::tab(initial_active.value()) : item.value();
                    notify_accessible_selection_changed();
                    selection_notified = true;
                }
            }
            if (old_focus != m_focus_id && !selection_notified && hasFocus()) {
                auto it = m_accessible_items.find(accessible_key(m_focus_id.value()));
                if (it != m_accessible_items.end()) {
                    QAccessibleEvent focus_event(it->value, QAccessible::Focus);
                    QAccessible::updateAccessibility(&focus_event);
                } else {
                    QAccessibleEvent focus_event(this, QAccessible::Focus);
                    QAccessible::updateAccessibility(&focus_event);
                }
            }
            viewport()->update();
        } else {
            // Keep a selected tab's siblings available until we know whether this press starts a drag.
            if (item->kind != WebView::ModelItemId::Kind::Tab || !m_multi_selection.contains(item->value))
                clear_multi_selection();
            m_selection_anchor = item.value();
            set_selected(item);
        }
    }
    event->accept();
}

void TabStripView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_left_pressed_item.has_value())
        m_last_drag_global_position = event->globalPosition().toPoint();
    if (m_left_pressed_item.has_value() && !m_selection_gesture_only && event->buttons().testFlag(Qt::LeftButton)) {
        auto current_position = event->position().toPoint();
        if (!m_is_dragging && (current_position - m_left_press_position).manhattanLength() >= 8) {
            m_is_dragging = true;
            hide_hover_preview();
            if (m_on_drag_event)
                m_on_drag_event({ .kind = DragEvent::Kind::Started, .source = m_left_pressed_item.value(), .global_position = event->globalPosition().toPoint() });
            if (start_native_drag(m_left_pressed_item.value())) {
                event->accept();
                return;
            }
            if (m_on_drag_event)
                m_on_drag_event({ .kind = DragEvent::Kind::FallbackStarted, .source = m_left_pressed_item.value(), .global_position = event->globalPosition().toPoint() });
        }
        if (m_is_dragging && m_drag_autoscroll_enabled) {
            // Near either end of the strip, scroll so drop targets beyond the viewport stay reachable.
            constexpr int autoscroll_margin = 24;
            constexpr int autoscroll_step = 16;
            auto* bar = m_axis == Axis::Horizontal ? horizontalScrollBar() : verticalScrollBar();
            auto coordinate = m_axis == Axis::Horizontal ? current_position.x() : current_position.y();
            auto extent = m_axis == Axis::Horizontal ? viewport()->width() : viewport()->height();
            if (coordinate < autoscroll_margin)
                bar->setValue(bar->value() - autoscroll_step);
            else if (coordinate > extent - autoscroll_margin)
                bar->setValue(bar->value() + autoscroll_step);
        }
        if (m_is_dragging && m_on_drag_event)
            m_on_drag_event({ .kind = DragEvent::Kind::Moved, .source = m_left_pressed_item.value(), .global_position = event->globalPosition().toPoint() });
    }
    auto item = item_at(event->position().toPoint());
    if (item != m_hovered) {
        update_item(m_hovered);
        m_hovered = item;
        update_item(m_hovered);
        hide_hover_preview();
        schedule_hover_preview();
    }
    Optional<WebView::ModelItemId> audio_hovered;
    if (item.has_value() && item->kind == WebView::ModelItemId::Kind::Tab) {
        auto index = index_of(item.value());
        if (index.has_value() && audio_state_for(item.value()).has_value() && audio_button_rect(index.value()).contains(event->position().toPoint()))
            audio_hovered = item.value();
    }
    if (audio_hovered != m_audio_button_hovered) {
        update_item(m_audio_button_hovered);
        m_audio_button_hovered = audio_hovered;
        update_item(m_audio_button_hovered);
    }
    Optional<WebView::ModelItemId> close_hovered;
    if (item.has_value() && item->kind == WebView::ModelItemId::Kind::Tab && close_button_visible(item.value())) {
        auto index = index_of(item.value());
        if (index.has_value() && close_button_rect(index.value()).contains(event->position().toPoint()))
            close_hovered = item.value();
    }
    if (close_hovered != m_close_button_hovered) {
        update_item(m_close_button_hovered);
        m_close_button_hovered = close_hovered;
        update_item(m_close_button_hovered);
    }

    auto pointer = event->position().toPoint();
    if (close_hovered.has_value())
        setToolTip(QObject::tr("Close tab"));
    else if (audio_hovered.has_value()) {
        if (auto state = audio_state_for(audio_hovered.value()); state.has_value())
            setToolTip(state->tooltip);
    }
    else if (m_axis == Axis::Horizontal && horizontalScrollBar()->maximum() > 0
        && pointer.x() < 12 && horizontalScrollBar()->value() > 0)
        setToolTip(QObject::tr("Scroll to earlier tabs"));
    else if (m_axis == Axis::Horizontal && horizontalScrollBar()->maximum() > 0
        && pointer.x() >= viewport()->width() - 12 && horizontalScrollBar()->value() < horizontalScrollBar()->maximum())
        setToolTip(QObject::tr("Scroll to later tabs"));
    else
        setToolTip(QString {});
    if (m_close_alignment_original_scroll_value.has_value()) {
        auto point = event->position().toPoint();
        auto index = item.has_value() ? index_of(item.value()) : Optional<size_t> {};
        bool pointer_over_close = item.has_value() && item->kind == WebView::ModelItemId::Kind::Tab
            && close_button_visible(item.value()) && index.has_value() && close_button_rect(index.value()).contains(point);
        if (!pointer_over_close) {
            bool close_target_remains = m_close_alignment_waiting_for_removal.has_value() && index_of(m_close_alignment_waiting_for_removal.value()).has_value();
            if (close_target_remains)
                discard_close_alignment();
            else
                restore_close_alignment();
        }
    }
    QAbstractScrollArea::mouseMoveEvent(event);
}

void TabStripView::mouseReleaseEvent(QMouseEvent* event)
{
    // QDrag::exec() owns release/drop processing. If Qt also forwards the initiating
    // release to this widget, do not dispatch the legacy synthetic Dropped event.
    if (m_native_drag_active) {
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_audio_button_pressed.has_value()) {
        auto target = m_audio_button_pressed.value();
        auto index = index_of(target);
        bool activate_audio = index.has_value() && item_at(event->position().toPoint()) == target
            && audio_button_rect(index.value()).contains(event->position().toPoint())
            && audio_state_for(target).has_value();
        m_audio_button_pressed.clear();
        viewport()->update();
        if (activate_audio && m_on_audio_toggle)
            m_on_audio_toggle(target.value);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_close_button_pressed.has_value()) {
        auto target = m_close_button_pressed.value();
        auto index = index_of(target);
        bool activate_close = index.has_value() && item_at(event->position().toPoint()) == target
            && close_button_rect(index.value()).contains(event->position().toPoint());
        m_close_button_pressed.clear();
        viewport()->update();
        if (activate_close && m_on_close_requested) {
            if (m_presentation_options.align_next_close_button) {
                if (!m_close_alignment_original_scroll_value.has_value()) {
                    auto* bar = m_axis == Axis::Horizontal ? horizontalScrollBar() : verticalScrollBar();
                    m_close_alignment_original_scroll_value = bar->value();
                }
                if (m_axis == Axis::Horizontal && (m_close_alignment_geometry_frozen || horizontalScrollBar()->maximum() == 0)) {
                    if (!m_close_alignment_frozen_base_extent.has_value())
                        m_close_alignment_frozen_base_extent = horizontal_item_extent();
                    m_close_alignment_frozen_target_extent = horizontal_item_extent_at(index.value());
                    m_close_alignment_removed_index = index.value();
                    m_close_alignment_target_start = unaligned_horizontal_item_start(index.value());
                    if (!m_close_alignment_geometry_frozen) {
                        m_close_alignment_frozen_offset = horizontal_alignment_offset();
                        m_close_alignment_frozen_title_width = min(m_selected_title_width, viewport_extent());
                        m_close_alignment_preclose_selected = m_selected;
                                        }
                    m_close_alignment_preclose_next_item = index.value() + 1 < m_projection.size()
                        ? Optional<WebView::ModelItemId> { m_projection[index.value() + 1].id }
                        : Optional<WebView::ModelItemId> {};
                }
                m_close_alignment_waiting_for_removal = target;
                m_close_alignment_global_position = viewport()->mapToGlobal(event->position().toPoint());
            }
            m_on_close_requested(target);
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_left_pressed_item.has_value()) {
        auto source = m_left_pressed_item.value();
        auto was_dragging = m_is_dragging;
        auto selection_only = m_selection_gesture_only;
        auto plain_press = m_left_press_was_unmodified;
        m_left_press_was_unmodified = false;
        m_left_pressed_item.clear();
        m_is_dragging = false;
        m_selection_gesture_only = false;
        if (!was_dragging && !selection_only)
            clear_multi_selection();
        if (was_dragging && m_on_drag_event)
            m_on_drag_event({ .kind = DragEvent::Kind::Dropped, .source = source, .global_position = event->globalPosition().toPoint() });
        else if (!was_dragging && !selection_only && m_on_activate) {
            auto release_item = item_at(event->position().toPoint());
            auto is_plain_leaf_click = plain_press && event->modifiers() == Qt::NoModifier
                && release_item.has_value() && release_item.value() == source
                && source.kind == WebView::ModelItemId::Kind::Tab;
            QPointer<TabStripView> self(this);
            m_on_activate(source);
            if (self && is_plain_leaf_click && self->m_on_plain_leaf_clicked)
                self->m_on_plain_leaf_clicked(source.value);
        }
        event->accept();
        return;
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
}

void TabStripView::mouseDoubleClickEvent(QMouseEvent* event)
{
    auto item = item_at(event->position().toPoint());
    bool unmodified = event->modifiers() == Qt::NoModifier;
    bool is_leaf = item.has_value() && item->kind == WebView::ModelItemId::Kind::Tab;
    bool close_glyph = false;
    if (is_leaf && m_presentation_options.show_close_button) {
        auto index = index_of(item.value());
        close_glyph = index.has_value() && close_button_rect(index.value()).contains(event->position().toPoint());
    }
    if (unmodified && is_leaf && !close_glyph && m_on_leaf_double_clicked) {
        m_on_leaf_double_clicked(item.value());
        event->accept();
        return;
    }
    // A stack header's double-click still has its existing disclosure behavior, and close glyphs are
    // never reinterpreted as a tab action.
    QAbstractScrollArea::mouseDoubleClickEvent(event);
}

void TabStripView::cancel_pointer_drag()
{
    // QDrag itself releases the source viewport's implicit grab. That transition is
    // expected and must not cancel the shared intent while a native drag is active.
    if (m_native_drag_active)
        return;
    auto source = m_left_pressed_item;
    auto was_dragging = m_is_dragging;
    auto global_position = m_last_drag_global_position;
    if (global_position.isNull())
        global_position = mapToGlobal(m_left_press_position);
    m_left_pressed_item.clear();
    m_is_dragging = false;
    m_selection_gesture_only = false;
    if (was_dragging && source.has_value() && m_on_drag_event)
        m_on_drag_event({ .kind = DragEvent::Kind::Canceled, .source = source.value(), .global_position = global_position });
}

bool TabStripView::start_native_drag(WebView::ModelItemId source)
{
    if (!m_native_drag_ticket_callback || QGuiApplication::platformName() == "offscreen")
        return false;

    auto ticket = m_native_drag_ticket_callback(source);
    if (!ticket.has_value())
        return false;

    m_native_drag_active = true;
    QPointer<TabStripView> self(this);
    auto* drag = new QDrag(this);
    QPointer<QDrag> guarded_drag(drag);
    auto* mime_data = new QMimeData;
    auto ticket_bytes = ticket->bytes();
    mime_data->setData(tab_drag_mime_type, QByteArray(reinterpret_cast<char const*>(ticket_bytes.data()), static_cast<qsizetype>(ticket_bytes.size())));
    drag->setMimeData(mime_data);
    QPoint hot_spot;
    auto preview = drag_preview(source, hot_spot);
    drag->setPixmap(preview);
    // hot_spot is in widget-logical coordinates, matching QDrag's pixmap-relative
    // hotspot even when the pixmap carries a high-DPI device-pixel ratio.
    drag->setHotSpot(hot_spot);
    auto action = drag->exec(Qt::MoveAction, Qt::MoveAction);
    // A successful cross-window move can close the last-tab source window while the
    // native drag loop is nested. The source owns QDrag, so both objects are guarded
    // across exec() and nothing is dereferenced after either has been destroyed.
    if (self.isNull())
        return true;
    if (guarded_drag.isNull()) {
        m_native_drag_active = false;
        if (m_native_drag_finish_callback)
            m_native_drag_finish_callback(ticket->bytes_as_string_view(), false);
        cancel_pointer_drag();
        return true;
    }
    delete drag;
    m_native_drag_active = false;
    bool accepted = action == Qt::MoveAction;
    if (m_native_drag_finish_callback)
        m_native_drag_finish_callback(ticket->bytes_as_string_view(), accepted);

    if (!accepted) {
        cancel_pointer_drag();
    } else {
        m_left_pressed_item.clear();
        m_is_dragging = false;
        m_selection_gesture_only = false;
    }
    return true;
}

QPixmap TabStripView::drag_preview(WebView::ModelItemId source, QPoint& hot_spot) const
{
    constexpr int preview_width = 248;
    constexpr int preview_height = 48;
    auto dpr = devicePixelRatioF();
    QPixmap pixmap(QSize(qRound(preview_width * dpr), qRound(preview_height * dpr)));
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    auto card = QRect(1, 1, preview_width - 2, preview_height - 2);
    auto border = palette().color(QPalette::Mid);
    border.setAlpha(220);
    painter.setPen(QPen(border, 1));
    auto face = palette().color(QPalette::Base);
    face.setAlpha(160);
    painter.setBrush(face);
    auto card_radius = Theme::chrome_corner_radius(9);
    painter.drawRoundedRect(card, card_radius, card_radius);

    QString title;
    QIcon icon;
    size_t count = 1;
    if (source.kind == WebView::ModelItemId::Kind::Stack) {
        if (auto* stack = m_model.stack({ source.value })) {
            auto bytes = stack->name.bytes_as_string_view();
            title = bytes.is_empty() ? QObject::tr("Tab stack") : QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length()));
            if (stack->last_active_tab.has_value()) {
                if (auto* active = m_model.tab(stack->last_active_tab.value()); active && m_icon_provider)
                    icon = m_icon_provider(active->id);
            }
        }
        if (auto index = index_of(source); index.has_value())
            count = m_projection[index.value()].leaf_count;
    } else if (auto* tab = m_model.tab(source.value)) {
        auto const& display_title = tab->display_title_override.has_value() ? tab->display_title_override.value() : tab->title;
        auto bytes = display_title.bytes_as_string_view();
        if (display_title.is_empty()) {
            auto serialized = tab->url.serialize();
            auto url_bytes = serialized.bytes_as_string_view();
            title = QString::fromUtf8(url_bytes.characters_without_null_termination(), static_cast<qsizetype>(url_bytes.length()));
        } else {
            title = QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length()));
        }
        if (m_icon_provider)
            icon = m_icon_provider(tab->id);
        if (m_multi_selection.contains(tab->id))
            count = m_multi_selection.size();
    }
    if (title.isEmpty())
        title = QObject::tr("Tab");
    if (!icon.isNull())
        icon.paint(&painter, QRect(12, 12, 24, 24), Qt::AlignCenter);
    auto text_left = icon.isNull() ? 14 : 44;
    auto badge_width = count > 1 ? 30 : 0;
    auto text_right = preview_width - 12 - badge_width;
    painter.setPen(palette().color(QPalette::Text));
    painter.drawText(QRect(text_left, 7, max(0, text_right - text_left), 34), Qt::AlignVCenter | Qt::AlignLeft,
        painter.fontMetrics().elidedText(title, Qt::ElideRight, max(0, text_right - text_left)));
    if (count > 1) {
        auto badge = QRect(preview_width - 42, 13, 28, 22);
        painter.setPen(Qt::NoPen);
        painter.setBrush(palette().color(QPalette::Highlight));
        auto badge_radius = Theme::chrome_corner_radius(11);
        painter.drawRoundedRect(badge, badge_radius, badge_radius);
        painter.setPen(palette().color(QPalette::HighlightedText));
        painter.drawText(badge, Qt::AlignCenter, QString::number(count));
    }
    painter.end();
    auto index = index_of(source);
    auto source_rect = index.has_value() ? item_rect(index.value()) : QRect {};
    hot_spot = { clamp(m_left_press_position.x() - source_rect.left(), 0, preview_width - 1), clamp(m_left_press_position.y() - source_rect.top(), 0, preview_height - 1) };

    // Keep the pointer position anchored in transparent space above the card. This makes
    // grouping feedback at the actual pointer visible during both QDrag and the local ghost.
    constexpr int preview_below_pointer_gap = 48;
    auto preview_top_padding = hot_spot.y() + preview_below_pointer_gap;
    QPixmap offset_preview(QSize(qRound(preview_width * dpr), qRound((preview_height + preview_top_padding) * dpr)));
    offset_preview.setDevicePixelRatio(dpr);
    offset_preview.fill(Qt::transparent);
    QPainter offset_painter(&offset_preview);
    offset_painter.drawPixmap(0, preview_top_padding, pixmap);
    return offset_preview;
}

Optional<String> TabStripView::ticket_from_drag_payload(QObject const* source, QMimeData const& mime_data)
{
    // QDropEvent::source() is non-null for an in-process QDrag. The random registry
    // nonce remains the authority; this also avoids copying arbitrary external MIME data.
    if (!dynamic_cast<TabStripView const*>(source) || !mime_data.hasFormat(tab_drag_mime_type))
        return {};
    auto bytes = mime_data.data(tab_drag_mime_type);
    if (bytes.isEmpty() || bytes.size() > 64)
        return {};
    auto parsed = String::from_utf8(StringView { bytes.constData(), static_cast<size_t>(bytes.size()) });
    if (parsed.is_error())
        return {};
    return parsed.release_value();
}

bool TabStripView::dispatch_native_drag_payload(QObject const* source, QMimeData const& mime_data, QPoint global_position, Optional<WebView::ModelItemId> target, bool is_drop)
{
    auto ticket = ticket_from_drag_payload(source, mime_data);
    return ticket.has_value() && m_native_drag_event_callback
        && m_native_drag_event_callback(ticket->bytes_as_string_view(), global_position, target, is_drop);
}

void TabStripView::dragEnterEvent(QDragEnterEvent* event)
{
    if (handle_torrent_drop(*this, *event))
        return;
    hide_hover_preview();
    auto local = event->position().toPoint();
    auto global = viewport()->mapToGlobal(local);
    auto target = item_at(local);
    if (dispatch_native_drag_payload(event->source(), *event->mimeData(), global, target, false))
        event->acceptProposedAction();
    else
        event->ignore();
}

void TabStripView::dragMoveEvent(QDragMoveEvent* event)
{
    if (handle_torrent_drop(*this, *event))
        return;
    hide_hover_preview();
    auto local = event->position().toPoint();
    auto global = viewport()->mapToGlobal(local);
    auto target = item_at(local);
    if (dispatch_native_drag_payload(event->source(), *event->mimeData(), global, target, false))
        event->acceptProposedAction();
    else
        event->ignore();
}

void TabStripView::dragLeaveEvent(QDragLeaveEvent* event)
{
    QAbstractScrollArea::dragLeaveEvent(event);
}

void TabStripView::dropEvent(QDropEvent* event)
{
    if (handle_torrent_drop(*this, *event))
        return;
    auto local = event->position().toPoint();
    auto global = viewport()->mapToGlobal(local);
    auto target = item_at(local);
    if (dispatch_native_drag_payload(event->source(), *event->mimeData(), global, target, true))
        event->acceptProposedAction();
    else
        event->ignore();
}

bool TabStripView::viewportEvent(QEvent* event)
{
    if (event->type() == QEvent::Leave)
        clear_hover_state();
    if (event->type() == QEvent::UngrabMouse) {
        cancel_pointer_drag();
        m_close_button_pressed.clear();
        viewport()->update();
    }
    return QAbstractScrollArea::viewportEvent(event);
}

void TabStripView::focusOutEvent(QFocusEvent* event)
{
    cancel_pointer_drag();
    clear_hover_state();
    m_close_button_pressed.clear();
    viewport()->update();
    QAbstractScrollArea::focusOutEvent(event);
}

void TabStripView::hideEvent(QHideEvent* event)
{
    cancel_pointer_drag();
    hide_hover_preview();
    m_inline_thumbnail_cache.clear();
    QAbstractScrollArea::hideEvent(event);
}

bool TabStripView::event(QEvent* event)
{
    if (event->type() == QEvent::Show)
        refresh_loading_activity();
    if (event->type() == QEvent::WindowDeactivate || event->type() == QEvent::ApplicationDeactivate) {
        cancel_pointer_drag();
        clear_hover_state();
        m_close_button_pressed.clear();
        m_close_button_hovered.clear();
        viewport()->update();
    }
    return QAbstractScrollArea::event(event);
}

void TabStripView::leaveEvent(QEvent* event)
{
    clear_hover_state();
    QAbstractScrollArea::leaveEvent(event);
}

void TabStripView::update_item(Optional<WebView::ModelItemId> item)
{
    if (item.has_value()) {
        if (auto index = index_of(*item); index.has_value())
            viewport()->update(item_rect(*index));
    }
}

void TabStripView::clear_hover_state()
{
    restore_close_alignment();
    update_item(m_hovered);
    update_item(m_close_button_hovered);
    update_item(m_audio_button_hovered);
    update_item(m_audio_button_pressed);
    m_hovered.clear();
    hide_hover_preview();
    m_close_button_hovered.clear();
    m_audio_button_hovered.clear();
    m_audio_button_pressed.clear();
    setToolTip(QString {});
}

bool TabStripView::hover_preview_interaction_is_blocked() const
{
    auto* active_popup = QApplication::activePopupWidget();
    auto* active_modal = QApplication::activeModalWidget();
    return m_is_dragging || m_native_drag_active || m_left_pressed_item.has_value()
        || QApplication::mouseButtons() != Qt::NoButton
        || (active_popup && active_popup != m_hover_preview_popup)
        || (active_modal && active_modal != m_hover_preview_popup);
}

void TabStripView::schedule_hover_preview()
{
    if (hover_preview_interaction_is_blocked()) {
        hide_hover_preview();
        return;
    }
    if (m_hover_preview_timer)
        m_hover_preview_timer->stop();
    if (!m_hovered.has_value() || m_hovered->kind != WebView::ModelItemId::Kind::Tab)
        return;
    if (m_presentation_options.show_tab_preview_popup && m_hover_preview_timer)
        m_hover_preview_timer->start();
}

void TabStripView::refresh_hover_preview()
{
    auto cursor_position = viewport()->mapFromGlobal(QCursor::pos());
    if (hover_preview_interaction_is_blocked() || !viewport()->rect().contains(cursor_position)) {
        hide_hover_preview();
        return;
    }
    if (!m_presentation_options.show_tab_preview_popup || !m_hovered.has_value() || m_hovered->kind != WebView::ModelItemId::Kind::Tab)
        return;
    auto tab_id = m_hovered->value;
    auto const* record = m_model.tab(tab_id);
    if (!record || record->window_id != m_window_id)
        return;
    if (!m_hover_preview_popup) {
        m_hover_preview_popup = new QFrame(this, Qt::ToolTip | Qt::FramelessWindowHint);
        m_hover_preview_popup->setObjectName(QStringLiteral("TabStripHoverPreview"));
        m_hover_preview_popup->setAccessibleName(QObject::tr("Tab preview"));
        m_hover_preview_popup->setFrameShape(QFrame::StyledPanel);
        auto* layout = new QVBoxLayout(m_hover_preview_popup);
        layout->setContentsMargins(8, 8, 8, 8);
        layout->setSpacing(4);
        m_hover_preview_image = new QLabel(m_hover_preview_popup);
        m_hover_preview_image->setAccessibleName(QObject::tr("Page thumbnail"));
        m_hover_preview_image->setAlignment(Qt::AlignCenter);
        m_hover_preview_image->setMinimumSize(160, 90);
        m_hover_preview_image->setMaximumSize(240, 135);
        m_hover_preview_image->hide();
        layout->addWidget(m_hover_preview_image);
        m_hover_preview_text = new QLabel(m_hover_preview_popup);
        m_hover_preview_text->setAccessibleName(QObject::tr("Tab title, address, and memory estimate"));
        m_hover_preview_text->setWordWrap(true);
        m_hover_preview_text->setMaximumWidth(260);
        layout->addWidget(m_hover_preview_text);
    }

    auto const& title = record->display_title_override.value_or(record->title);
    auto title_bytes = title.bytes_as_string_view();
    auto title_text = QString::fromUtf8(title_bytes.characters_without_null_termination(), static_cast<qsizetype>(title_bytes.length()));
    auto serialized_url = record->url.serialize();
    auto url_bytes = serialized_url.bytes_as_string_view();
    auto details = QString::fromUtf8(url_bytes.characters_without_null_termination(), static_cast<qsizetype>(url_bytes.length()));
    if (m_presentation_options.show_tab_memory_usage && m_memory_details_provider) {
        auto memory = m_memory_details_provider(tab_id);
        if (!memory.isEmpty())
            details.append(QStringLiteral("\n%1").arg(memory));
        else
            details.append(QObject::tr("\nMemory estimate unavailable"));
    }
    m_hover_preview_text->setText(QStringLiteral("%1\n%2").arg(title_text, details));
    auto preview = m_thumbnail_provider ? m_thumbnail_provider(tab_id, { 480, 270 }) : Optional<QPixmap> {};
    if (preview.has_value() && !preview->isNull()) {
        m_hover_preview_image->setPixmap(preview->scaled({ 240, 135 }, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        m_hover_preview_image->show();
    } else {
        m_hover_preview_image->clear();
        m_hover_preview_image->hide();
        if (record->lifecycle == WebView::TabLifecycle::Dormant || record->lifecycle == WebView::TabLifecycle::Hibernated)
            m_hover_preview_text->setText(QObject::tr("%1\n%2\nSleeping tab; no live thumbnail is available.").arg(title_text, details));
    }

    m_hover_preview_popup->adjustSize();
    auto item_index = index_of(m_hovered.value());
    if (!item_index.has_value())
        return;
    auto anchor = item_rect(*item_index);
    anchor.moveTopLeft(viewport()->mapToGlobal(anchor.topLeft()));
    auto position = QPoint(anchor.left(), anchor.bottom() + 4);
    if (auto* screen = QGuiApplication::screenAt(anchor.center())) {
        auto bounds = screen->availableGeometry();
        if (position.y() + m_hover_preview_popup->height() > bounds.bottom())
            position.setY(anchor.top() - m_hover_preview_popup->height() - 4);
        position.setX(clamp(position.x(), bounds.left(), bounds.right() - m_hover_preview_popup->width()));
        position.setY(clamp(position.y(), bounds.top(), bounds.bottom() - m_hover_preview_popup->height()));
    }
    m_hover_preview_popup->move(position);
    m_hover_preview_popup->show();
}

void TabStripView::hide_hover_preview()
{
    if (m_hover_preview_timer)
        m_hover_preview_timer->stop();
    if (m_hover_preview_popup)
        m_hover_preview_popup->hide();
}

void TabStripView::keyPressEvent(QKeyEvent* event)
{
    hide_hover_preview();
    auto is_keyboard_context_menu = (event->key() == Qt::Key_F10 && event->modifiers() == Qt::ShiftModifier)
        || (event->key() == Qt::Key_Menu && event->modifiers() == Qt::NoModifier);
    if (is_keyboard_context_menu)
        hide_hover_preview();
    if (is_keyboard_context_menu) {
        auto* focused_widget = QApplication::focusWidget();
        if (qobject_cast<QLineEdit*>(focused_widget)
            || qobject_cast<QAbstractSpinBox*>(focused_widget)
            || qobject_cast<QPlainTextEdit*>(focused_widget)
            || qobject_cast<QTextEdit*>(focused_widget)) {
            QAbstractScrollArea::keyPressEvent(event);
            return;
        }

        if (m_focus_id.has_value() && m_on_context_requested) {
            auto item = m_focus_id.value();
            auto index = index_of(item);
            bool belongs_to_window = false;
            if (index.has_value()) {
                if (item.kind == WebView::ModelItemId::Kind::Tab) {
                    auto const* record = m_model.tab(item.value);
                    belongs_to_window = record && record->window_id == m_window_id;
                } else {
                    auto const* record = m_model.stack(WebView::StackId { item.value });
                    belongs_to_window = record && record->window_id == m_window_id;
                }
            }
            if (belongs_to_window) {
                // Keyboard focus can remain on a projected row after scrolling.
                // Make its accessible anchor visible before opening the menu.
                ensure_visible(item);
                auto row_rect = item_rect_global(item);
                if (row_rect.has_value()) {
                    auto viewport_rect = QRect(viewport()->mapToGlobal(QPoint { 0, 0 }), viewport()->size());
                    auto visible_anchor = row_rect->intersected(viewport_rect);
                    if (!visible_anchor.isEmpty())
                        m_on_context_requested(item, visible_anchor.center());
                }
            }
        }
        event->accept();
        return;
    }
    auto const reorder_modifiers = Qt::ControlModifier | Qt::ShiftModifier;
    if ((event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown) && event->modifiers() == reorder_modifiers) {
        auto* focused_widget = QApplication::focusWidget();
        if (qobject_cast<QLineEdit*>(focused_widget)
            || qobject_cast<QAbstractSpinBox*>(focused_widget)
            || qobject_cast<QPlainTextEdit*>(focused_widget)
            || qobject_cast<QTextEdit*>(focused_widget)) {
            QAbstractScrollArea::keyPressEvent(event);
            return;
        }

        if (m_focus_id.has_value() && m_focus_id->kind == WebView::ModelItemId::Kind::Tab
            && index_of(m_focus_id.value()).has_value()) {
            auto* record = m_model.tab(m_focus_id->value);
            if (record && record->window_id == m_window_id && !record->pinned && m_on_reorder_requested)
                m_on_reorder_requested(m_focus_id.value(), event->key() == Qt::Key_PageUp ? -1 : 1);
        }
        // Consume the chord on the strip even when the item is pinned, stale,
        // or at a sibling boundary. Ctrl+PageUp/Down without Shift still switch tabs.
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        auto* focused_widget = QApplication::focusWidget();
        if (qobject_cast<QLineEdit*>(focused_widget)
            || qobject_cast<QAbstractSpinBox*>(focused_widget)
            || qobject_cast<QPlainTextEdit*>(focused_widget)
            || qobject_cast<QTextEdit*>(focused_widget)) {
            QAbstractScrollArea::keyPressEvent(event);
            return;
        }

        if (m_is_dragging) {
            cancel_pointer_drag();
            event->accept();
            return;
        }
        if (!m_multi_selection.is_empty()) {
            clear_multi_selection();
            event->accept();
            return;
        }
    }
    if ((event->key() == Qt::Key_W && event->modifiers().testFlag(Qt::ControlModifier)) || event->key() == Qt::Key_Delete) {
        if (m_selected.has_value() && m_on_close_requested)
            m_on_close_requested(m_selected.value());
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Enter || event->key() == Qt::Key_Return) {
        if (m_focus_id.has_value() && m_on_activate)
            m_on_activate(m_focus_id.value());
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Space && event->modifiers().testFlag(Qt::ControlModifier)
        && !event->modifiers().testFlag(Qt::ShiftModifier) && !event->modifiers().testFlag(Qt::AltModifier)
        && !event->modifiers().testFlag(Qt::MetaModifier)) {
        if (m_presentation_options.selection_enabled && m_focus_id.has_value() && m_focus_id->kind == WebView::ModelItemId::Kind::Tab) {
            auto id = m_focus_id->value;
            auto* record = m_model.tab(id);
            if (record && record->window_id == m_window_id && !record->pinned) {
                Optional<WebView::SessionTabId> initial_active;
                if (m_multi_selection.is_empty() && m_presentation_options.include_active_tab_in_initial_selection) {
                    auto active_tab = m_model.active_tab(m_window_id);
                    auto* active_record = active_tab.has_value() ? m_model.tab(active_tab.value()) : nullptr;
                    if (active_tab.has_value() && active_record && active_record->window_id == m_window_id
                        && active_record->parent_stack == record->parent_stack && !active_record->pinned
                        && index_of(WebView::ModelItemId::tab(active_tab.value())).has_value()) {
                        initial_active = active_tab;
                        m_multi_selection.set(active_tab.value(), true);
                    }
                }
                if (m_multi_selection.contains(id) && (!initial_active.has_value() || initial_active.value() != id))
                    m_multi_selection.remove(id);
                else if (!m_multi_selection.contains(id))
                    m_multi_selection.set(id, true);
                m_selection_anchor = initial_active.has_value() ? WebView::ModelItemId::tab(initial_active.value()) : WebView::ModelItemId::tab(id);
                notify_accessible_selection_changed();
                viewport()->update();
            }
        }
        // Ctrl+Space is reserved for leaf selection. It is intentionally a no-op
        // for stack focus; stack rows open through their normal activation action.
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_A && event->modifiers() == Qt::ControlModifier) {
        auto* focused_widget = QApplication::focusWidget();
        if (qobject_cast<QLineEdit*>(focused_widget)
            || qobject_cast<QAbstractSpinBox*>(focused_widget)
            || qobject_cast<QPlainTextEdit*>(focused_widget)
            || qobject_cast<QTextEdit*>(focused_widget)) {
            QAbstractScrollArea::keyPressEvent(event);
            return;
        }

        // Select only visible direct siblings of the focused leaf. This keeps a
        // single selection eligible for the existing atomic create-stack action,
        // even when the projection also contains nested stack headers/children.
        if (m_presentation_options.selection_enabled && m_focus_id.has_value()
            && m_focus_id->kind == WebView::ModelItemId::Kind::Tab
            && index_of(m_focus_id.value()).has_value()) {
            auto* anchor = m_model.tab(m_focus_id->value);
            if (anchor && anchor->window_id == m_window_id && !anchor->pinned) {
                HashMap<WebView::SessionTabId, bool> selected_siblings;
                auto active_tab = m_model.active_tab(m_window_id);
                for (auto const& row : m_projection) {
                    if (row.id.kind != WebView::ModelItemId::Kind::Tab)
                        continue;
                    auto* candidate = m_model.tab(row.id.value);
                    if (!candidate || candidate->window_id != m_window_id || candidate->pinned
                        || candidate->parent_stack != anchor->parent_stack)
                        continue;
                    if (!m_presentation_options.include_active_tab_in_initial_selection && active_tab.has_value() && active_tab.value() == candidate->id)
                        continue;
                    selected_siblings.set(candidate->id, true);
                }
                m_multi_selection = AK::move(selected_siblings);
                m_selection_anchor = m_focus_id;
                notify_accessible_selection_changed();
                viewport()->update();
            }
        }
        event->accept();
        return;
    }
    if (m_projection.is_empty()) {
        QAbstractScrollArea::keyPressEvent(event);
        return;
    }
    auto current = m_focus_id.has_value() ? index_of(m_focus_id.value()).value_or(0) : 0;
    Optional<size_t> destination;
    if (event->key() == Qt::Key_Home)
        destination = 0;
    else if (event->key() == Qt::Key_End)
        destination = m_projection.size() - 1;
    else if (m_axis == Axis::Horizontal && event->key() == Qt::Key_Left)
        destination = current > 0 ? current - 1 : 0;
    else if (m_axis == Axis::Horizontal && event->key() == Qt::Key_Right)
        destination = min(current + 1, m_projection.size() - 1);
    else if (m_axis == Axis::Vertical && event->key() == Qt::Key_Up)
        destination = current > 0 ? current - 1 : 0;
    else if (m_axis == Axis::Vertical && event->key() == Qt::Key_Down)
        destination = min(current + 1, m_projection.size() - 1);
    if (destination.has_value()) {
        auto target = m_projection[destination.value()].id;
        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
            if (m_multi_selection.is_empty() && m_presentation_options.include_active_tab_in_initial_selection
                && target.kind == WebView::ModelItemId::Kind::Tab) {
                auto active_tab = m_model.active_tab(m_window_id);
                auto* active_record = active_tab.has_value() ? m_model.tab(active_tab.value()) : nullptr;
                auto* target_record = m_model.tab(target.value);
                if (active_tab.has_value() && active_record && target_record && active_record->window_id == m_window_id
                    && active_record->parent_stack == target_record->parent_stack && !active_record->pinned
                    && index_of(WebView::ModelItemId::tab(active_tab.value())).has_value())
                    m_selection_anchor = WebView::ModelItemId::tab(active_tab.value());
            }
            select_range_to(target);
        } else {
            clear_multi_selection();
            m_selection_anchor = target;
        }
        set_selected(target);
        event->accept();
        return;
    }
    QAbstractScrollArea::keyPressEvent(event);
}

void TabStripView::wheelEvent(QWheelEvent* event)
{
    if (m_close_alignment_original_scroll_value.has_value())
        discard_close_alignment();
    else
        restore_close_alignment();
    auto modifiers = event->modifiers();
    bool explicit_cycle = modifiers.testFlag(Qt::AltModifier) || event->buttons().testFlag(Qt::RightButton);
    bool shift_scroll = modifiers.testFlag(Qt::ShiftModifier);
    if (!shift_scroll && m_cycle_callback && (m_presentation_options.switch_tabs_by_scrolling || explicit_cycle)) {
        auto delta_for_axis = [&](QPoint delta) {
            if (m_axis == Axis::Vertical)
                return delta.y();
            return qAbs(delta.x()) > qAbs(delta.y()) ? delta.x() : delta.y();
        };
        auto pixel_delta = delta_for_axis(event->pixelDelta());
        auto angle_delta = delta_for_axis(event->angleDelta());
        if (pixel_delta != 0) {
            if (!m_wheel_accumulator_uses_pixels)
                m_wheel_tab_switch_accumulator = 0;
            m_wheel_accumulator_uses_pixels = true;
            m_wheel_tab_switch_accumulator += pixel_delta;
            constexpr int TRACKPAD_TAB_SWITCH_DISTANCE = 48;
            while (qAbs(m_wheel_tab_switch_accumulator) >= TRACKPAD_TAB_SWITCH_DISTANCE) {
                auto direction = m_wheel_tab_switch_accumulator > 0 ? -1 : 1;
                m_cycle_callback(direction);
                m_wheel_tab_switch_accumulator += direction > 0 ? -TRACKPAD_TAB_SWITCH_DISTANCE : TRACKPAD_TAB_SWITCH_DISTANCE;
            }
            event->accept();
            return;
        }
        if (angle_delta != 0) {
            if (m_wheel_accumulator_uses_pixels)
                m_wheel_tab_switch_accumulator = 0;
            m_wheel_accumulator_uses_pixels = false;
            m_wheel_tab_switch_accumulator += angle_delta;
            while (qAbs(m_wheel_tab_switch_accumulator) >= 120) {
                auto direction = m_wheel_tab_switch_accumulator > 0 ? -1 : 1;
                m_cycle_callback(direction);
                m_wheel_tab_switch_accumulator += direction > 0 ? -120 : 120;
            }
            event->accept();
            return;
        }
    }
    m_wheel_tab_switch_accumulator = 0;
    m_wheel_accumulator_uses_pixels = false;
    if (m_axis == Axis::Horizontal) {
        auto delta = event->pixelDelta().x() != 0 ? event->pixelDelta().x() : event->angleDelta().x() / 2;
        if (delta == 0)
            delta = event->pixelDelta().y() != 0 ? event->pixelDelta().y() : event->angleDelta().y() / 2;
        if (delta != 0) {
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta);
            event->accept();
            return;
        }
    }
    QAbstractScrollArea::wheelEvent(event);
}

}
