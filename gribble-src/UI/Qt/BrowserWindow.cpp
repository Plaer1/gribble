/*
 * Copyright (c) 2022-2023, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022, Matthew Costa <ucosty@gmail.com>
 * Copyright (c) 2022, Filiph Sandström <filiph.sandstrom@filfatstudios.com>
 * Copyright (c) 2023, Linus Groh <linusg@serenityos.org>
 * Copyright (c) 2024-2026, Sam Atkins <sam@ladybird.org>
 * Copyright (c) 2025, Simon Farre <simon.farre.cx@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NeverDestroyed.h>
#include <AK/Checked.h>
#include <AK/HashMap.h>
#include <AK/Platform.h>
#include <AK/QuickSort.h>
#include <AK/StdLibExtras.h>
#include <AK/StringBuilder.h>
#include <AK/TypeCasts.h>
#include <AK/Vector.h>
#include <LibCore/BrowserVersion.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Resource.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebCommon/Interaction/BrowserCommandCatalog.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/Application.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/TabModelSnapshot.h>
#include <LibWebView/URL.h>
#include <UI/Qt/AlbumCoverSwitcher.h>
#include <UI/Qt/BookmarkStackImport.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/PairingClient.h>
#include <UI/Qt/BackgroundTabLoader.h>
#include <UI/Qt/DevToolsBanner.h>
#include <UI/Qt/BookmarkDialog.h>
#include <UI/Qt/BookmarksBar.h>
#include <UI/Qt/BrowserCommandDispatcher.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeLayout.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/OpenClankAccents.h>
#include <UI/Qt/CloseFade.h>
#include <UI/Qt/ExtensionPopover.h>
#include <UI/Qt/ExtensionShortcut.h>
#include <UI/Qt/ExtensionSidePanel.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/LadybirdButton.h>
#include <UI/Qt/LocationEdit.h>
#include <UI/Qt/MagicBoxDialog.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/Motion.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/RadialHoldTimer.h>
#include <UI/Qt/RadialMenuWidget.h>
#include <UI/Qt/RemoteDownloads.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/TabStripAddressEditor.h>
#include <UI/Qt/TabStripView.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#if defined(AK_OS_MACOS)
#    include <UI/Qt/MacWindow.h>
#endif
#include <UI/Qt/TabWindowDragRegistry.h>
#include <UI/Qt/Theme.h>
#include <UI/Qt/TileHost.h>
#include <UI/Qt/WebContentView.h>
#include <UI/Qt/WheelInput.h>
#include <UI/Qt/WindowControlButton.h>

#include <type_traits>

#include <QAbstractButton>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QCursor>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QHash>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QSurfaceFormat>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>
#include <QWindow>

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>
#    include <dwmapi.h>
#endif

namespace Ladybird {

static constexpr int MENU_BAR_LEADING_ROOM = 8;
static BrowserWindow* s_resize_cursor_owner;

static constexpr int LADYBIRD_MENU_WIDTH = 280;
static constexpr int WINDOW_CORNER_RADIUS = 10;
static constexpr int WINDOW_RESIZE_BORDER_WIDTH = 6;
static constexpr int WINDOW_RESIZE_CORNER_WIDTH = WINDOW_RESIZE_BORDER_WIDTH * 2;

static StringView hibernation_reason_for_user(WebView::TabHibernationPolicy::Reason reason)
{
    if (reason == WebView::TabHibernationPolicy::Reason::IncompleteSignals || reason == WebView::TabHibernationPolicy::Reason::CaptureUnavailable)
        return "page has activity or state that cannot yet be saved safely"sv;
    return WebView::TabHibernationPolicy::reason_description(reason);
}

static bool stack_membership_matches(WebView::TabModelStackSnapshot const& snapshot, ReadonlySpan<WebView::LogicalTabIdentity> identities)
{
    if (snapshot.tabs.size() != identities.size())
        return false;
    HashMap<SessionTabId, WebView::LogicalTabIdentity> live;
    for (auto const& identity : identities)
        live.set(identity.tab_id, identity);
    for (auto const& tab : snapshot.tabs) {
        auto it = live.find(tab.identity.tab_id);
        if (it == live.end() || it->value != tab.identity)
            return false;
    }
    return true;
}

static bool normalize_root_pinned_tab_order(WebView::TabModelStackSnapshot& snapshot, Vector<RestoredSessionTab> const& native_tabs)
{
    Vector<WebView::ModelItemId> native_pinned_roots;
    HashTable<SessionTabId> native_pinned_ids;
    for (auto const& tab : native_tabs) {
        if (!tab.pinned)
            continue;
        if (native_pinned_ids.contains(tab.tab_id))
            return false;
        native_pinned_ids.set(tab.tab_id);
        native_pinned_roots.append(WebView::ModelItemId::tab(tab.tab_id));
    }
    if (native_pinned_roots.is_empty())
        return false;

    HashTable<SessionTabId> found_root_pinned_ids;
    Vector<WebView::ModelItemId> non_pinned_roots;
    for (auto item : snapshot.root_children) {
        if (item.kind == WebView::ModelItemId::Kind::Tab && native_pinned_ids.contains(item.value)) {
            if (found_root_pinned_ids.contains(item.value))
                return false;
            found_root_pinned_ids.set(item.value);
        } else {
            non_pinned_roots.append(item);
        }
    }
    if (found_root_pinned_ids.size() != native_pinned_ids.size())
        return false;
    for (auto const& tab : snapshot.tabs) {
        if (native_pinned_ids.contains(tab.identity.tab_id) && tab.parent_stack.has_value())
            return false;
    }

    Vector<WebView::ModelItemId> normalized_roots;
    normalized_roots.ensure_capacity(snapshot.root_children.size());
    for (auto item : native_pinned_roots)
        normalized_roots.append(item);
    for (auto item : non_pinned_roots)
        normalized_roots.append(item);
    snapshot.root_children = AK::move(normalized_roots);
    return true;
}

static ErrorOr<void> set_tab_pin_in_current_strip(WebView::TabModel& model, WebView::SessionWindowId window_id, WebView::SessionTabId tab_id, bool pinned, Optional<int> requested_pinned_index = {})
{
    auto const* record = model.tab(tab_id);
    if (!record || record->window_id != window_id)
        return Error::from_string_literal("Pinned tab is not in this window");
    Optional<size_t> position;
    if (requested_pinned_index.has_value())
        position = static_cast<size_t>(max(0, requested_pinned_index.value()));
    return model.set_item_pinned(WebView::ModelItemId::tab(tab_id), pinned, position);
}

// The widget in a tab that takes the focus when the tab is shown: an address being edited, or else whatever had the focus
// in the tab, or else the page.
static QWidget& focus_widget_for_tab(Tab& tab)
{
    if (auto* location_edit = tab.location_edit_with_parked_editing())
        return *location_edit;
    if (auto* tab_focus_widget = tab.focusWidget(); tab_focus_widget && tab.isAncestorOf(tab_focus_widget))
        return *tab_focus_widget;
    return tab.view();
}

// Whether the focus is in the address field of one of the window's tabs, whose focus ring then shows.
static bool focus_is_in_location_edit_of(QWidget const& window)
{
    auto* focus_widget = QApplication::focusWidget();
    return focus_widget && focus_widget->window() == &window && is<LocationEdit>(*focus_widget);
}

static bool is_empty_window_drag_region(QWidget const& widget, QPoint position)
{
    return widget.property(WINDOW_DRAG_REGION_PROPERTY).toBool() && widget.childAt(position) == nullptr;
}

bool left_press_moves_window(QWidget const& widget, QPoint position)
{
    if (widget.childAt(position) != nullptr)
        return false;
    if (auto const* tab_bar = as_if<TabBar>(widget))
        return !tab_bar->has_tab_at(position);
    return widget.property(WINDOW_DRAG_REGION_PROPERTY).toBool() || widget.property(MOVES_WINDOW_ON_PRESS_PROPERTY).toBool();
}

FullscreenMode::FullscreenMode(BrowserWindow* window, ExclusiveAccessToast* toast)
    : QObject(window)
    , m_window(window)
    , m_toast(toast)
{
    connect(m_toast, &QPushButton::clicked, this, [this]() {
        exit(ExitInitiatedBy::UI);
    });
}

void FullscreenMode::exit(ExitInitiatedBy initiated_by, Tab const* requesting_tab)
{
    if (!is_api_fullscreen() || (requesting_tab && requesting_tab != m_fullscreen_tab))
        return;

    qApp->removeEventFilter(this);
    // NB: The tab is let go of first, so the window leaving full screen below doesn't end it a second time.
    auto* tab = exchange(m_fullscreen_tab, nullptr).data();
    // NB: The tab that went full screen is told it left, even when another tab is current by now.
    if (m_window->tab_index(tab) != -1) {
        if (initiated_by == ExitInitiatedBy::UI)
            tab->view().exit_fullscreen();
        tab->view().set_is_fullscreen(Web::ViewportIsFullscreen::No);
    }
    emit on_exit_fullscreen();
}

void FullscreenMode::enter(Tab* tab)
{
    // NB: One tab holds fullscreen at a time, and the window's state is restored for it before the next one takes it.
    if (m_fullscreen_tab && m_fullscreen_tab != tab)
        exit(ExitInitiatedBy::UI);

    // NB: Another request from the tab that holds fullscreen, such as from another of its frames, keeps the window
    //     state saved for the first one.
    if (m_fullscreen_tab == tab) {
        if (m_window->isFullScreen())
            entered_fullscreen();
        return;
    }

    qApp->installEventFilter(this);
    m_fullscreen_tab = tab;
    auto window_was_fullscreen = m_window->isFullScreen();
    m_window->enter_fullscreen();
    // NB: A window the user already made full screen has no state change to report, so the page gets it at once.
    if (window_was_fullscreen)
        entered_fullscreen();
}

void FullscreenMode::entered_fullscreen()
{
    // NB: The toast is only for a page that went full screen: Esc and a click on it leave the page's full screen, and
    //     neither leaves a window the user made full screen.
    if (!m_fullscreen_tab || m_window->tab_index(m_fullscreen_tab) == -1)
        return;
    m_fullscreen_tab->view().set_is_fullscreen(Web::ViewportIsFullscreen::Yes);
    update_toast_notice();
    // Let button float in place for 3 times the time it takes to animate it in place.
    m_debounce.start(*this, button_animation_time() * 3);
    m_toast->animate_show();
}

bool FullscreenMode::is_api_fullscreen() const
{
    return m_fullscreen_tab;
}

QString FullscreenMode::host() const
{
    if (!m_fullscreen_tab || m_window->tab_index(m_fullscreen_tab) == -1 || !m_fullscreen_tab->url().host().has_value())
        return {};
    return qstring_from_ak_string(m_fullscreen_tab->url().serialized_host());
}

void FullscreenMode::update_toast_notice()
{
    if (auto pointer_lock_host = m_window->pointer_lock_host(); pointer_lock_host.has_value())
        m_toast->set_notice(*pointer_lock_host, ExclusiveAccessToast::Notice::FullscreenAndPointerLock);
    else
        m_toast->set_notice(host(), ExclusiveAccessToast::Notice::Fullscreen);
}

void FullscreenMode::tab_destroyed(Tab* tab)
{
    if (m_fullscreen_tab != tab)
        return;
    qApp->removeEventFilter(this);
    m_fullscreen_tab = nullptr;
    emit on_exit_fullscreen();
}

void FullscreenMode::maybe_animate_show_exit_button(QPointF pos)
{
    u64 const mouse_y = static_cast<u64>(pos.y());
    u64 const threshold = static_cast<u64>(m_window->height() * 0.01);

    if (m_debounce.is_active()) {
        return;
    }

    // Display the button if the mouse is 1% from the top
    if (mouse_y <= threshold) {
        if (!m_toast->isVisible()) {
            m_debounce.start(*this, button_animation_time() * 3);
            m_toast->animate_show();
        }
    } else if (mouse_y > (threshold * 10) && m_toast->isVisible()) {
        // if the button has floated in, we want to hide it when leaving the top 10%
        m_toast->hide();
    }
}

bool FullscreenMode::eventFilter(QObject* obj, QEvent* event)
{
    ASSERT(is_api_fullscreen());
    // NB: A locked pointer has no cursor to bring to the top of the screen, or to take away from there.
    if (event->type() == QEvent::MouseMove && !m_window->pointer_lock_host().has_value()) {
        QMouseEvent* mouse_event = static_cast<QMouseEvent*>(event);
        maybe_animate_show_exit_button(m_window->mapFromGlobal(mouse_event->globalPosition().toPoint()));
    }

    return QObject::eventFilter(obj, event);
}

// NB: Clicking the toast leaves full screen too. A locked pointer has no cursor to click it with.
static constexpr int FULLSCREEN_TOAST_HEIGHT = 38;
static constexpr int FULLSCREEN_TOAST_TOP = 28;
static constexpr int FULLSCREEN_TOAST_PADDING = 18;
static constexpr int FULLSCREEN_TOAST_GAP = 10;
static constexpr int FULLSCREEN_TOAST_VISIBLE_MS = 3000;

static QFont fullscreen_toast_font(QFont font, QFont::Weight weight = QFont::Normal)
{
    font.setPixelSize(13);
    font.setWeight(weight);
    return font;
}

ExclusiveAccessToast::ExclusiveAccessToast(QWidget* parent)
    : QPushButton(parent)
{
#if defined(AK_OS_MACOS)
    // The web content view is a native QRhiWidget on macOS, so this overlay must also be native to remain above it.
    setAttribute(Qt::WA_NativeWindow);
#endif
    setAttribute(Qt::WA_TranslucentBackground);
    setAccessibleName(QObject::tr("Exit full screen"));
    setCursor(Qt::PointingHandCursor);
    hide();
    cast_floating_shadow(*this, FULLSCREEN_TOAST_HEIGHT / 2.0, FloatingShadowTone::Dark);
    m_widget_animation = new QPropertyAnimation(this, "pos", this);
    m_hide_timer = new QTimer(this);
    m_hide_timer->setSingleShot(true);
    m_hide_timer->setInterval(FULLSCREEN_TOAST_VISIBLE_MS);
    // NB: A toast under the pointer stays until the pointer leaves it, rather than for good.
    QObject::connect(m_hide_timer, &QTimer::timeout, this, [this] {
        if (underMouse())
            m_hide_timer->start();
        else
            hide();
    });
}

void ExclusiveAccessToast::set_notice(QString host, Notice notice)
{
    m_host = AK::move(host);
    m_notice = notice;
    setAccessibleName(notice == Notice::PointerLock ? QObject::tr("Pointer locked") : QObject::tr("Exit full screen"));
    // NB: A toast on display keeps its center as its text changes, as when the pointer lock ends while it shows.
    auto old_width = width();
    resize(sizeHint());
    if (isVisible() && m_widget_animation->state() != QAbstractAnimation::Running)
        move(x() + ((old_width - width()) / 2), y());
    else if (m_widget_animation->state() == QAbstractAnimation::Running)
        m_widget_animation->setEndValue(m_widget_animation->endValue().toPoint() + QPoint((old_width - width()) / 2, 0));
    update();
}

// What the site has, which follows its host if the toast names one.
QString ExclusiveAccessToast::message() const
{
    switch (m_notice) {
    case Notice::Fullscreen:
        return m_host.isEmpty() ? QObject::tr("Full screen") : QObject::tr(" is now full screen");
    case Notice::PointerLock:
        return m_host.isEmpty() ? QObject::tr("This page has control of your pointer") : QObject::tr(" has control of your pointer");
    case Notice::FullscreenAndPointerLock:
        return m_host.isEmpty() ? QObject::tr("This page is full screen and has control of your pointer") : QObject::tr(" is full screen and has control of your pointer");
    }
    VERIFY_NOT_REACHED();
}

QString ExclusiveAccessToast::action() const
{
    return m_notice == Notice::PointerLock ? QObject::tr("Press Esc to show your cursor") : QObject::tr("Press Esc to exit");
}

QSize ExclusiveAccessToast::sizeHint() const
{
    auto host_width = m_host.isEmpty() ? 0 : QFontMetrics(fullscreen_toast_font(font(), QFont::DemiBold)).horizontalAdvance(m_host);
    auto text_width = host_width + QFontMetrics(fullscreen_toast_font(font())).horizontalAdvance(message());
    auto action_width = QFontMetrics(fullscreen_toast_font(font())).horizontalAdvance(action());
    auto width = (2 * FULLSCREEN_TOAST_PADDING) + text_width + (2 * FULLSCREEN_TOAST_GAP) + 1 + action_width;
    // NB: The toast stays inside the window, see paintEvent().
    if (parentWidget())
        width = min(width, parentWidget()->width());
    return { width, FULLSCREEN_TOAST_HEIGHT };
}

void ExclusiveAccessToast::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    QRectF pill = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(QColor(255, 255, 255, 26), 1));
    painter.setBrush(QColor(28, 28, 30));
    painter.drawRoundedRect(pill, pill.height() / 2, pill.height() / 2);

    auto x = FULLSCREEN_TOAST_PADDING;
    auto draw_text = [&](QString const& text, QFont const& font, QColor const& color) {
        painter.setFont(font);
        painter.setPen(color);
        auto width = QFontMetrics(font).horizontalAdvance(text);
        painter.drawText(QRect(x, 0, width, height()), Qt::AlignVCenter | Qt::AlignLeft, text);
        x += width;
    };
    // NB: A toast narrower than its notice elides the host, then the message, so that the action stays in view. The host
    //     keeps up to half of the room, so that the toast still names the site.
    auto host_font = fullscreen_toast_font(font(), QFont::DemiBold);
    auto text_font = fullscreen_toast_font(font());
    auto text_width = width() - (2 * FULLSCREEN_TOAST_PADDING) - (2 * FULLSCREEN_TOAST_GAP) - 1 - QFontMetrics(text_font).horizontalAdvance(action());
    auto message = this->message();
    auto host = m_host;
    auto full_host_width = QFontMetrics(host_font).horizontalAdvance(host);
    auto full_message_width = QFontMetrics(text_font).horizontalAdvance(message);
    if (text_width < full_host_width + full_message_width) {
        auto host_width = max(text_width - full_message_width, min(full_host_width, text_width / 2));
        host = QFontMetrics(host_font).elidedText(host, Qt::ElideMiddle, max(0, host_width));
        message = QFontMetrics(text_font).elidedText(message, Qt::ElideRight, max(0, text_width - QFontMetrics(host_font).horizontalAdvance(host)));
    }
    if (!host.isEmpty())
        draw_text(host, host_font, Qt::white);
    draw_text(message, text_font, Qt::white);

    x += FULLSCREEN_TOAST_GAP;
    painter.fillRect(QRect(x, (height() - 14) / 2, 1, 14), QColor(255, 255, 255, 64));
    x += 1 + FULLSCREEN_TOAST_GAP;
    draw_text(action(), fullscreen_toast_font(font()), QColor(0xd0, 0xd0, 0xd6));
}

void ExclusiveAccessToast::animate_show(QWidget const* anchor)
{
    auto container = parentWidget() ? parentWidget()->rect() : (screen() ? QRect({}, screen()->geometry().size()) : QRect {});
    if (anchor && parentWidget())
        container = QRect(anchor->mapTo(parentWidget(), QPoint(0, 0)), anchor->size());
    // NB: The toast is centered by the width it has for its notice, within what it is centered in.
    resize(min(sizeHint().width(), container.width()), FULLSCREEN_TOAST_HEIGHT);
    int const destination_x = container.x() + ((container.width() - width()) / 2);
    int const destination_y = container.y() + FULLSCREEN_TOAST_TOP;

    // NB: A toast already on display takes on its new notice where it is, and stays as long as a new one.
    if (isVisible()) {
        m_widget_animation->stop();
        move(destination_x, destination_y);
        m_hide_timer->start();
        return;
    }

    show();
    raise();
#if defined(AK_OS_MACOS)
    // NB: A native child can't show the page through its corners, so its view is rounded instead.
    round_appkit_view_corners(*this, FULLSCREEN_TOAST_HEIGHT / 2.0, QColor(255, 255, 255, 26));
#endif
    m_hide_timer->start();

    // The toast slides down into place, unless the system asks for less motion.
    m_widget_animation->stop();
    m_widget_animation->setDuration(SystemAppearance::prefers_reduced_motion() ? 0 : Motion::BASE);
    m_widget_animation->setStartValue(QPoint(destination_x, container.y() - height()));
    m_widget_animation->setEndValue(QPoint(destination_x, destination_y));
    m_widget_animation->setEasingCurve(Motion::enter_easing());
    m_widget_animation->start();
}

// Private windows have a dark icon of their own, so they are easy to tell apart in the taskbar.
static QIcon const& app_icon(WebView::IsPrivate is_private)
{
    static QIcon icon;
    static QIcon private_icon;
    auto& cached_icon = is_private == WebView::IsPrivate::Yes ? private_icon : icon;
    if (cached_icon.isNull()) {
        QPixmap pixmap;
        pixmap.load(is_private == WebView::IsPrivate::Yes ? ":/Icons/gribble-private.png" : ":/Icons/gribble.png");
        cached_icon = QIcon(pixmap);
    }
    return cached_icon;
}

BrowserWindow::BrowserWindow(Vector<URL::URL> const& initial_urls, IsPopupWindow is_popup_window, WebView::IsPrivate is_private, Optional<u64> hub_view_id, Optional<SessionWindowId> restored_session_window_id)
    : WebView::SettingsObserver(Application::settings())
    , HubWindow(static_cast<QWidget&>(*this))
    , m_is_private(is_private)
    , m_session(&Application::session_store(is_private))
    , m_tabs_container(new TabWidget(is_private, this))
    , m_is_popup_window(is_popup_window)
{
    m_tabs_container->set_tile_materializer([this](WebView::SessionTabId id) {
        return try_materialize_tab(id);
    });
    // NB: The toolbar is made before the rest of the window, so it learns of the session's downloads once it is all here.
    toolbar().update_downloads_button();

    // A restored window keeps the session row the store re-adopted for it.
    if (restored_session_window_id.has_value())
        m_session_window_id = m_logical_window_id = *restored_session_window_id;
    else
        register_window_with_session_store();
    if (m_session_window_id.has_value())
        m_logical_window_id = *m_session_window_id;
    if (m_logical_window_id > 0) {
        auto stack_model = m_tabs_container->bind_stack_model(session().tab_model(), m_logical_window_id);
        if (stack_model.is_error())
            dbgln("Unable to attach the tab stack view: {}", stack_model.error());
        connect(m_tabs_container, &TabWidget::tile_layout_changed, this, [this] {
            update_audio_policy();
        });
        auto observer = session().tab_model().add_change_observer([this](WebView::TabModelDelta const& delta) {
            if (m_inline_tab_address_target.has_value()) {
                auto target = m_inline_tab_address_target.value();
                auto removed = delta.removed.contains_slow(WebView::ModelItemId::tab(target));
                auto moved = delta.moved.contains_slow(WebView::ModelItemId::tab(target));
                auto stack_path_changed = any_of(delta.moved, [](auto item) { return item.kind == WebView::ModelItemId::Kind::Stack; })
                    || any_of(delta.removed, [](auto item) { return item.kind == WebView::ModelItemId::Kind::Stack; });
                auto const* record = session().tab_model().tab(target);
                if (removed || moved || stack_path_changed || !record || record->window_id != m_logical_window_id
                    || record->parent_stack != m_inline_tab_address_parent_stack)
                    cancel_inline_tab_address_editor(Optional<WebView::SessionTabId> { target });
            }
            if (delta.inserted.is_empty() && delta.removed.is_empty() && delta.moved.is_empty())
                return;
            if (m_tab_cycler_active && (!delta.removed.is_empty() || !delta.moved.is_empty())) {
                // Keep the original order. Never admit newly opened tabs into this cycle.
                m_tab_cycler_all_tabs.remove_all_matching([&](auto id) {
                    auto const* record = session().tab_model().tab(id);
                    return !record || record->window_id != m_logical_window_id;
                });
                refresh_tab_cycler_filter(m_tab_cycler_inactive_only);
            }
            sync_session_tab_order();
        });
        if (observer.is_error())
            dbgln("Unable to observe the tab stack model: {}", observer.error());
        else
            m_tab_model_observer_id = observer.release_value();
    }
    auto* stack_strip = m_tabs_container->tab_stack_strip();
    auto find_tab_for_model_id = [this](WebView::SessionTabId id) -> Tab* {
        for (int index = 0; index < m_tabs_container->count(); ++index) {
            auto* tab = m_tabs_container->tab(index);
            if (tab && tab->session_tab_id() == id)
                return tab;
        }
        return nullptr;
    };
    if (stack_strip) {
        stack_strip->set_on_new_tab_in_stack([this](WebView::StackId stack_id) {
            auto const* stack = session().tab_model().stack(stack_id);
            if (!stack || stack->window_id != m_logical_window_id) {
                statusBar()->showMessage(QObject::tr("That stack is no longer available in this window"), 5000);
                return;
            }
            auto created = create_tab_in_stack(stack_id, true);
            if (created.is_error()) {
                statusBar()->showMessage(ui_formatted("Unable to create a tab in this stack: {}", created.error()), 8000);
                return;
            }
            auto const* tab = session().tab_model().tab(created.value());
            if (!tab || tab->window_id != m_logical_window_id || tab->parent_stack != stack_id)
                statusBar()->showMessage(QObject::tr("The new tab could not be confirmed in its selected stack"), 8000);
        });
        stack_strip->set_cycle_callback([this](int direction) { cycle_tab(direction); });
    stack_strip->set_on_activate([this, find_tab_for_model_id](auto id) {
        auto* tab = find_tab_for_model_id(id);
        if (!tab)
            return;
        if (Application::settings().tab_settings().minimize_active_tab && m_current_tab == tab) {
            activate_previous_usable_tab();
            return;
        }
        auto focus_was_in_location_edit = focus_is_in_location_edit_of(*this);
        set_current_tab(tab);
        auto& focus_widget = focus_widget_for_tab(*tab);
#if defined(AK_OS_MACOS)
        make_appkit_window_first_responder(focus_widget);
#endif
        focus_widget.setFocus();
        if (auto* location_edit = as_if<LocationEdit>(focus_widget); location_edit && focus_was_in_location_edit)
            location_edit->show_focus_ring_at_once();
        fullscreen_mode().exit(FullscreenMode::ExitInitiatedBy::UI);
    });
    stack_strip->set_on_leaf_double_clicked([this](auto id) { handle_leaf_double_click(id); });
    stack_strip->set_on_plain_leaf_clicked([this](auto id) { handle_plain_leaf_click(id); });
    stack_strip->set_on_geometry_changed([this] {
        if (m_inline_tab_address_target.has_value())
            cancel_inline_tab_address_editor(m_inline_tab_address_target);
    });
    stack_strip->set_on_close_requested([this](auto item) {
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            for (int index = 0; index < m_tabs_container->count(); ++index) {
                auto* tab = m_tabs_container->tab(index);
                if (tab && tab->session_tab_id() == item.value) {
                    request_to_close_tab(index);
                    return;
                }
            }
        } else if (item.kind == WebView::ModelItemId::Kind::Stack) {
            request_close_stack({ item.value });
        }
    });
    stack_strip->set_on_context_requested([this](auto item, auto position) {
        show_model_item_context_menu(item, position);
    });
    stack_strip->set_on_reorder_requested([this](auto item, int direction) {
        reorder_tab_by_keyboard(item, direction);
    });
    stack_strip->set_on_drop_requested([this](auto const& intent) {
        handle_tab_stack_drop_intent(intent);
    });
    stack_strip->set_native_drag_callbacks(
        [this](WebView::ModelItemId item) -> Optional<String> {
            if (item.value <= 0)
                return {};
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                auto* record = session().tab_model().tab(item.value);
                    if (!record || record->window_id != m_logical_window_id)
                    return {};
            } else if (item.kind == WebView::ModelItemId::Kind::Stack) {
                auto* record = session().tab_model().stack({ item.value });
                if (!record || record->window_id != m_logical_window_id)
                    return {};
            } else {
                return {};
            }
            Vector<WebView::SessionTabId> selected_tabs;
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                auto selected = m_tabs_container->tab_strip().selected_tab_ids();
                if (selected.find_first_index(static_cast<WebView::SessionTabId>(item.value)).has_value())
                    selected_tabs = AK::move(selected);
            }
            auto ticket = TabWindowDragRegistry::the().begin(*this, tab_drag_session_id(), m_logical_window_id, item, AK::move(selected_tabs));
            if (ticket.is_error())
                return {};
            return ticket.release_value().nonce;
        },
        [this](StringView nonce, bool consume) -> Optional<TabWindowDragRegistry::Source> {
            auto nonce_string = String::from_utf8(nonce);
            if (nonce_string.is_error())
                return {};
            TabWindowDragRegistry::Ticket ticket { nonce_string.release_value() };
            auto validate = [this](QObject& owner, WebView::SessionWindowId source_window_id, WebView::ModelItemId source_item) {
                auto* source_window = qobject_cast<BrowserWindow*>(&owner);
                if (!source_window || &source_window->session() != &session() || source_window->is_private() != this->is_private())
                    return false;
            if (source_window->m_logical_window_id != source_window_id)
                    return false;
                if (source_item.kind == WebView::ModelItemId::Kind::Tab) {
                    auto* record = source_window->session().tab_model().tab(source_item.value);
                        return record && record->window_id == source_window_id && (!record->pinned || source_window == this);
                }
                if (source_item.kind == WebView::ModelItemId::Kind::Stack) {
                    auto* record = source_window->session().tab_model().stack({ source_item.value });
                    return record && record->window_id == source_window_id
                        && (source_window == this || !record->parent_stack.has_value());
                }
                return false;
            };
            if (consume)
                return TabWindowDragRegistry::the().consume(ticket, tab_drag_session_id(), AK::move(validate));
            return TabWindowDragRegistry::the().inspect(ticket, tab_drag_session_id(), AK::move(validate));
        },
        [this](TabWindowDragRegistry::Source const& source, QPoint, bool is_primary, bool is_drop) {
            if (!is_primary || source.owner.isNull() || source.owner == this)
                return false;
            auto* source_window = qobject_cast<BrowserWindow*>(source.owner.data());
            if (!source_window || &source_window->session() != &session() || source_window->is_private() != this->is_private())
                return false;
            if (source_window->m_logical_window_id != source.window_id)
                return false;
            if (source.item.kind == WebView::ModelItemId::Kind::Tab) {
                auto* record = source_window->session().tab_model().tab(source.item.value);
                if (!record || record->window_id != source.window_id || record->parent_stack.has_value() || record->pinned)
                    return false;
            } else if (source.item.kind == WebView::ModelItemId::Kind::Stack) {
                auto* record = source_window->session().tab_model().stack({ source.item.value });
                if (!record || record->window_id != source.window_id || record->parent_stack.has_value())
                    return false;
            } else {
                return false;
            }
            if (!is_drop)
                return true;
            if (source.item.kind == WebView::ModelItemId::Kind::Tab) {
                if (!source.selected_tabs.is_empty()) {
                    Vector<WebView::SessionTabId> ids;
                    Vector<int> original_indices;
                    for (auto id : source.selected_tabs) {
                        auto const* record = source_window->session().tab_model().tab(id);
                        if (!record || record->window_id != source.window_id || record->parent_stack.has_value() || record->pinned)
                            return false;
                        int source_index = -1;
                        for (int index = 0; index < source_window->tab_count(); ++index) {
                            if (source_window->tab_id_at_index(index) == id) {
                                source_index = index;
                                break;
                            }
                        }
                        if (source_index < 0 || source_window->hibernation_tab_is_blocked(id))
                            return false;
                        ids.append(id);
                        original_indices.append(source_index);
                    }
                    if (!ids.find_first_index(static_cast<WebView::SessionTabId>(source.item.value)).has_value())
                        return false;

                    QPointer<BrowserWindow> guarded_source = source_window;
                    size_t moved_count = 0;
                    for (auto id : ids) {
                        if (guarded_source.isNull())
                            return false;
                        int source_index = -1;
                        for (int index = 0; index < guarded_source->tab_count(); ++index) {
                            if (guarded_source->tab_id_at_index(index) == id) {
                                source_index = index;
                                break;
                            }
                        }
                        if (source_index < 0)
                            return false;
                        guarded_source->move_tab_to_window(source_index, *this, tab_count());
                        auto const* moved = session().tab_model().tab(id);
                        if (!moved || moved->window_id != m_logical_window_id) {
                            if (!guarded_source.isNull()) {
                                for (size_t rollback = 0; rollback < moved_count; ++rollback) {
                                    auto moved_id = ids[rollback];
                                    int target_index = -1;
                                    for (int index = 0; index < tab_count(); ++index) {
                                        if (tab_id_at_index(index) == moved_id) {
                                            target_index = index;
                                            break;
                                        }
                                    }
                                    if (target_index >= 0)
                                        move_tab_to_window(target_index, *guarded_source, original_indices[rollback]);
                                    auto const* restored = session().tab_model().tab(moved_id);
                                    if (!restored || restored->window_id != guarded_source->m_logical_window_id) {
                                        statusBar()->showMessage(QObject::tr("A grouped tab move failed and could not be fully rolled back"), 10000);
                                        return false;
                                    }
                                }
                            }
                            return false;
                        }
                        ++moved_count;
                    }
                    return true;
                }
                int source_index = -1;
                for (int index = 0; index < source_window->tab_count(); ++index) {
                    if (source_window->tab_id_at_index(index) == source.item.value) {
                        source_index = index;
                        break;
                    }
                }
                if (source_index < 0)
                    return false;
                source_window->move_tab_to_window(source_index, *this, tab_count());
                auto* moved = session().tab_model().tab(source.item.value);
                return moved && moved->window_id == m_logical_window_id;
            }
            source_window->move_root_stack_to_window(WebView::StackId { source.item.value }, *this);
            auto* moved = session().tab_model().stack({ source.item.value });
            return moved && moved->window_id == m_logical_window_id && !moved->parent_stack.has_value();
        },
        [](StringView nonce, bool) {
            auto ticket_string = String::from_utf8(nonce);
            if (!ticket_string.is_error())
                TabWindowDragRegistry::the().cancel({ ticket_string.release_value() });
            },
            [this](TabWindowDragRegistry::Source const& source, QPoint global_position, bool is_drop) {
                if (source.owner.isNull())
                    return false;
                auto* source_window = qobject_cast<BrowserWindow*>(source.owner.data());
                if (!source_window || &source_window->session() != &session() || source_window->is_private() != this->is_private())
                    return false;
                if (source_window != this) {
                    if (is_drop)
                        statusBar()->showMessage(QObject::tr("Split view accepts tabs from this window only. Drop on the tab strip to move between windows."), 6000);
                    return true;
                }
                if (source.item.kind != WebView::ModelItemId::Kind::Tab) {
                    if (is_drop)
                        statusBar()->showMessage("Drag an individual tab into a split pane; moving a stack into a pane is not supported.", 6000);
                    return true;
                }
                auto id = static_cast<WebView::SessionTabId>(source.item.value);
                auto const* record = session().tab_model().tab(id);
                if (!record || record->window_id != m_logical_window_id || record->pinned)
                    return false;
                if (!Application::settings().tab_settings().tiling_enabled) {
                    if (is_drop)
                        statusBar()->showMessage(QObject::tr("Enable Drag and Drop Tiling in tab settings to drop a tab into split view."), 6000);
                    return true;
                }
                auto target = m_tabs_container->tile_drop_target_at(global_position, id);
                if (!target.has_value())
                    return false;
                if (!m_tabs_container->can_add_tab_to_tile_group(id, target->tab_id)) {
                    if (is_drop) {
                        auto visible_tiles = m_tabs_container->visible_tile_tab_ids();
                        auto message = visible_tiles.contains_slow(id)
                            ? QObject::tr("That tab is already in split view")
                            : visible_tiles.size() >= TileHost::MAX_PANES
                            ? ui_formatted("Split view is limited to {} panes", TileHost::MAX_PANES)
                            : QObject::tr("That pane could not take another split tab");
                        statusBar()->showMessage(message, 6000);
                    }
                    return true;
                }
                if (!is_drop)
                    return true;
                if (!m_tabs_container->add_tab_to_tile_group(id, target->orientation, target->tab_id))
                    statusBar()->showMessage(QObject::tr("That pane could not be split at its current size"), 6000);
                return true;
        });
    stack_strip->set_icon_provider([this](WebView::SessionTabId id) -> QIcon {
        if (auto icon = m_tab_favicons.get(id); icon.has_value())
            return icon.value();
        // A sleeping tab with no saved favicon still gets the browser's local globe
        // icon. This provider never looks up history or materializes the tab.
        return m_tab_favicon_fallback;
    });
    stack_strip->set_audio_provider([this](WebView::SessionTabId id) -> Optional<TabStripView::AudioState> {
        auto* tab = tab_host_for_id(id);
        if (!tab || !tab->is_loaded())
            return {};
        bool shows_playing_audio = tab->view().tab_indicator_visible(WebView::TabIndicator::PlayingAudio);
        auto mute_state = tab->view().page_mute_state();
        bool is_policy_muted = tab->view().audio_policy_suppressed() && mute_state != Web::HTML::MuteState::Muted;
        if (!shows_playing_audio && !is_policy_muted && mute_state == Web::HTML::MuteState::Unmuted)
            return {};
        bool is_muted = is_policy_muted || mute_state == Web::HTML::MuteState::Muted;
        auto icon = create_chrome_icon(is_muted ? ChromeIcon::VolumeMuted : ChromeIcon::Volume, Theme::chrome_palette(*this));
        auto state = is_muted ? QObject::tr("Muted") : QObject::tr("Playing audio");
        return TabStripView::AudioState { .icon = AK::move(icon), .tooltip = tool_tip_for_page_mute_state(*tab), .accessible_state = state };
    });
    stack_strip->set_on_audio_toggle([this](WebView::SessionTabId id) {
        auto* tab = tab_host_for_id(id);
        if (!tab || !tab->is_loaded())
            return;
        auto current_id = tab->session_tab_id();
        if (!current_id.has_value() || current_id.value() != id)
            return;
        tab->view().toggle_page_mute_state();
    });
    stack_strip->set_loading_provider([this](WebView::SessionTabId id) {
        auto* tab = tab_host_for_id(id);
        return tab && tab->is_loading();
    });
    stack_strip->set_attention_provider([this](WebView::SessionTabId id) {
        auto* tab = tab_host_for_id(id);
        return Application::settings().tab_settings().show_unread_indicators
            && tab && tab->needs_attention() && (!m_current_tab || m_current_tab->logical_tab_id() != id);
    });
    stack_strip->set_thumbnail_provider([this](WebView::SessionTabId id, QSize maximum_size) -> Optional<QPixmap> {
        auto* tab = tab_host_for_id(id);
        if (!tab || !tab->is_loaded())
            return {};
        return tab->view().tab_preview_pixmap(maximum_size);
    });
    stack_strip->set_memory_details_provider([this](WebView::SessionTabId id) {
        auto* tab = tab_host_for_id(id);
        if (!tab || !tab->is_loaded())
            return QString {};
        auto const& stats = tab->performance_stats();
        if (!stats.memory_bytes.has_value())
            return QString {};
        auto memory = WebView::format_performance_bytes(stats.memory_bytes.value());
        if (stats.other_tabs_sharing_processes > 0)
            return QStringLiteral("Estimated memory: %1; shared with %2 other tabs").arg(qstring_from_ak_string(memory)).arg(stats.other_tabs_sharing_processes);
        return QObject::tr("Estimated memory: %1").arg(qstring_from_ak_string(memory));
    });
    apply_stack_presentation_setting();
    }
    connect(m_tabs_container->tab_bar(), &QTabBar::tabBarClicked, this, [this](int index) {
        auto const& settings = Application::settings().tab_settings();
        if (!settings.minimize_active_tab || !m_current_tab || index < 0 || index >= m_tabs_container->count())
            return;
        if (m_tabs_container->tab(index) == m_current_tab)
            activate_previous_usable_tab();
    });

#if defined(AK_OS_MACOS)
    setWindowFlag(Qt::ExpandedClientAreaHint);
    setWindowFlag(Qt::NoTitleBarBackgroundHint);
    setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
#else
    set_client_side_decoration_flags(uses_client_side_decorations());

    // Wayland uses the window mask for input only, so the corners also need a transparent background.
    if (QGuiApplication::platformName().startsWith("wayland"))
        setAttribute(Qt::WA_TranslucentBackground);
#endif
    setAttribute(Qt::WA_OpaquePaintEvent, !testAttribute(Qt::WA_TranslucentBackground));
#if defined(AK_OS_MACOS)
    // NB: Qt would otherwise keep up to three window-sized surfaces for this window, and copy each whole surface from
    //     the previous one, while the page's own layer covers nearly all of them. With one surface, Qt repaints what
    //     the window server is reading, so the chrome above the page is shown from snapshots of the surface.
    setAttribute(Qt::WA_NativeWindow);
    auto surface_format = windowHandle()->format();
    surface_format.setSwapBehavior(QSurfaceFormat::SingleBuffer);
    windowHandle()->setFormat(surface_format);
    m_window_chrome_snapshots.emplace(*this, [this] {
        auto* tab = current_tab();
        return tab && tab->view().isVisible() ? tab->view().mapTo(this, QPoint {}).y() : 0;
    });
#endif
    setWindowIcon(app_icon(is_private));
    qApp->installEventFilter(this);
    update_window_border();

    m_tabs_container->on_vertical_tabs_toggle_requested = [this] {
        toggle_sidebar();
    };
    update_tabs_display();

    m_screen_observer = new WindowScreenObserver(*this);
    m_screen_observer->on_device_pixel_ratio_change = [this] {
        for (auto const& [_, panel] : m_extension_side_panels)
            panel->view().set_device_pixel_ratio(m_screen_observer->device_pixel_ratio());
        for_each_tab([this](auto& tab) {
            tab.view().set_device_pixel_ratio(m_screen_observer->device_pixel_ratio());
        });
    };
    m_screen_observer->on_display_metadata_change = [this] {
        for (auto const& [_, panel] : m_extension_side_panels)
            panel->view().set_display_metadata(display_id(), refresh_rate(), high_dynamic_range_headroom());
        for_each_tab([this](auto& tab) {
            tab.view().set_display_metadata(m_screen_observer->display_id(), m_screen_observer->refresh_rate(), m_screen_observer->high_dynamic_range_headroom());
        });
    };

    initialize_application_actions();
    initialize_application_menu();
    initialize_ladybird_menu();
    initialize_window_context_menu();
    m_chrome_radial_hold_timer = new RadialHoldTimer(this);
    QObject::connect(m_chrome_radial_hold_timer, &QTimer::timeout, this, [this] {
        if (!m_chrome_radial_press_source)
            return;
        m_chrome_radial_hold_fired = true;
        dispatch_chrome_radial_press(true);
    });
    update_extension_shortcuts();
    update_chrome_style();
    m_tabs_container->set_brand_band_below_tabs(Application::settings().appearance().brand_band_below_tabs);

    m_toast = new ExclusiveAccessToast { this };
    m_fullscreen_mode = new FullscreenMode { this, m_toast };
    connect(m_fullscreen_mode, &FullscreenMode::on_exit_fullscreen, this, &BrowserWindow::exit_fullscreen);
    // NB: A page that keeps the pointer locked as it leaves full screen still tells of the lock.
    connect(m_fullscreen_mode, &FullscreenMode::on_exit_fullscreen, this, [this] {
        m_toast->hide();
        update_pointer_lock_toast();
    });

    QObject::connect(m_tabs_container, &TabWidget::current_tab_changed, this, [this](int index) {
        auto* tab = index >= 0 && index < m_tabs_container->count() ? m_tabs_container->tab(index) : nullptr;
        if (tab)
            update_window_title(tab->title());

        auto focus_was_in_location_edit = focus_is_in_location_edit_of(*this);
        set_current_tab(tab);
        // Moving the current tab changes its index too. Its address field lives in the toolbar,
        // so looking for focus inside the tab in that case would give it to the page.
        if (tab && focusWidget() != &tab->location_edit()) {
            auto& focus_widget = focus_widget_for_tab(*tab);
#if defined(AK_OS_MACOS)
            make_appkit_window_first_responder(focus_widget);
#endif
            focus_widget.setFocus();
            if (auto* location_edit = as_if<LocationEdit>(focus_widget); location_edit && focus_was_in_location_edit)
                location_edit->show_focus_ring_at_once();
        }
        fullscreen_mode().exit(FullscreenMode::ExitInitiatedBy::UI);
    });
    QObject::connect(m_tabs_container, &TabWidget::tile_layout_changed, this, [this] {
        persist_tab_model_snapshot();
    });
    QObject::connect(m_tabs_container, &TabWidget::tab_close_requested, this, &BrowserWindow::request_to_close_tab);
    QObject::connect(m_tabs_container->tab_bar(), &QTabBar::tabMoved, this, [this](int from, int to) {
        move_tab(from, to);
        // NB: The tab widget moved the tab before this, as it connected first.
        auto* tab = m_tabs_container->tab(to);
        report_window_to_hub(tab && tab->is_loaded() && tab->view().view_id() ? Optional<u64> { tab->view().view_id() } : Optional<u64> {});
    });
    QObject::connect(m_tabs_container, &TabWidget::tabs_changed, this, [this] {
        report_window_to_hub();
    });

    if (hub_view_id.has_value()) {
        create_new_tab(Web::HTML::ActivateTab::Yes, hub_view_id);
    } else {
        for (size_t i = 0; i < initial_urls.size(); ++i)
            create_new_tab((i == 0) ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No, TabLocation::end());
    }
    m_tabs_container->set_new_tab_action(Application::the().new_tab_action());
    connect(m_tabs_container, &TabWidget::root_new_tab_requested, this, [this] {
        open_new_tab(TabLocation::root_row());
    });
    apply_tab_presentation_settings();

    auto* main_widget = new QWidget(this);
    auto* main_layout = new QVBoxLayout(main_widget);
    main_layout->setContentsMargins(0, 0, 0, 0);
    main_layout->setSpacing(0);
    main_layout->addWidget(m_tabs_container, 1);

    m_devtools_banner = new DevToolsBanner(main_widget);
    connect(m_devtools_banner, &DevToolsBanner::help_requested, this, [this] {
        static AK::NeverDestroyed<URL::URL> url = URL::Parser::basic_parse("https://github.com/LadybirdBrowser/ladybird/blob/master/Documentation/DevTools.md"sv).release_value();
        new_tab_from_url(*url, Web::HTML::ActivateTab::Yes, TabLocation::after_current_tab());
    });
    connect(m_devtools_banner, &DevToolsBanner::launch_client_requested, this, [] {
        Application::the().open_devtools_inspector();
    });
    connect(m_devtools_banner, &DevToolsBanner::disable_requested, this, [] {
        HubConnection::the().async_toggle_devtools_enabled();
    });
    m_devtools_banner->hide();
    main_layout->addWidget(m_devtools_banner);
    if (Application::the().devtools_port().has_value())
        on_devtools_enabled();

    setCentralWidget(main_widget);
    setContextMenuPolicy(Qt::PreventContextMenu);

    // The first tab was made current before the tabs were in the window, so its focus never reached the window. Without
    // it, the window would give the focus to its first focusable widget once it is activated, rather than to the page.
    if (m_current_tab)
        focus_widget_for_tab(*m_current_tab).setFocus();

}

BrowserWindow::~BrowserWindow()
{
    // Tabs are descendants of m_tabs_container, whose QObject teardown happens after BrowserWindow's C++ members have
    // been destroyed. Don't let their synchronous destroyed() signals call window callbacks during that base teardown.
    for (auto* tab : m_tabs_container->findChildren<Tab*>())
        QObject::disconnect(tab, &QObject::destroyed, this, nullptr);

    qApp->removeEventFilter(this);
    flush_tab_model_snapshot();
    if (m_tab_model_observer_id.has_value())
        session().tab_model().remove_change_observer(*m_tab_model_observer_id);
    clear_resize_cursor();

    // NB: A window that goes away without a close event tells the Hub that it closes too, before its tabs do.
    m_closing_for_hub = true;
    report_window_to_hub();

    // NB: A window that goes away while a caller waits on its close check stands in the way of no close.
    if (auto on_complete = AK::move(m_window_close_preflight_on_complete)) {
        Core::deferred_invoke([on_complete = AK::move(on_complete)] {
            on_complete(true);
        });
    }
}

#if defined(AK_OS_MACOS)
static constexpr auto minimize_shortcut = Qt::CTRL | Qt::Key_M;
#endif

static void for_each_tab_shortcut(Function<void(QKeySequence const&, Optional<int>)> const& visit)
{
    // On Linux, Alt+number is the conventional shortcut for selecting a tab.
    Vector<Qt::KeyboardModifier, 2> tab_selection_modifiers { Qt::ControlModifier };
#if !defined(AK_OS_MACOS) && !defined(AK_OS_WINDOWS)
    tab_selection_modifiers.append(Qt::AltModifier);
#endif

    for (auto modifier : tab_selection_modifiers) {
        for (int i = 0; i < 8; ++i)
            visit(QKeySequence(modifier | static_cast<Qt::Key>(Qt::Key_1 + i)), i);
        visit(QKeySequence(modifier | Qt::Key_9), {});
    }
}

QList<QKeySequence> BrowserWindow::window_shortcuts()
{
    QList<QKeySequence> shortcuts;
    for_each_tab_shortcut([&](auto const& key, auto) { shortcuts.append(key); });
#if defined(AK_OS_MACOS)
    shortcuts.append(minimize_shortcut);
#endif
    return shortcuts;
}

void BrowserWindow::initialize_application_actions()
{
    // The window needs its own shortcuts when the system menu bar is hidden.
    Application::the().add_global_application_actions(*this);

    for_each_tab_shortcut([this](auto const& key, Optional<int> index) {
        new QShortcut(key, this, [this, index] {
            int last = m_tabs_container->count() - 1;
            if (last > 0)
                m_tabs_container->set_current_index(min(index.value_or(last), last));
        });
    });
}

void BrowserWindow::update_extension_shortcuts()
{
    for (auto* shortcut : m_extension_shortcuts)
        delete shortcut;
    m_extension_shortcuts.clear();
    m_extension_digit_shortcuts.clear();
    auto* hub = HubConnection::the_if_connected();
    if (!hub)
        return;
    auto const& keys = hub->extension_shortcuts(is_private() == WebView::IsPrivate::Yes);
    if (keys.is_empty())
        return;
    auto reserved = Application::the().shortcuts_for_window(*this);
    for (auto const& key : keys) {
        auto sequence = key_sequence_for_extension_shortcut(qstring_from_ak_string(key));
        if (sequence.isEmpty() || reserved.contains(sequence))
            continue;
        if (sequence[0].key() >= Qt::Key_0 && sequence[0].key() <= Qt::Key_9) {
            m_extension_digit_shortcuts.set(key);
            continue;
        }
        auto* shortcut = new QShortcut(sequence, this, [this, key] { activate_extension_command(key); });
        shortcut->setAutoRepeat(false);
        m_extension_shortcuts.append(shortcut);
    }
}

void BrowserWindow::activate_extension_command(String const& key)
{
    if (m_current_tab && m_current_tab->is_loaded())
        HubConnection::the().async_extension_command_activated(view().view_id(), key);
}

void BrowserWindow::initialize_application_menu()
{
    m_application_menu_bar = Application::the().create_application_menu_bar(Application::ForBrowserWindow::Yes);
    m_application_menu_bar->setObjectName("LadybirdMenuBar");
    if constexpr (show_menu_bar_option_available())
        m_application_menu_bar->setNativeMenuBar(false);
    if constexpr (show_menu_bar_option_available()) {
        // The in-window menu bar belongs between the address toolbar and tab strip, so TabWidget places it in its chrome
        // layout rather than QMainWindow's fixed top-menu slot.
        m_tabs_container->set_embedded_menu_bar(m_application_menu_bar, Application::settings().appearance().show_menu_bar);
    } else {
        // Keep the native macOS menu bar owned by QMainWindow/the platform.
        setMenuBar(m_application_menu_bar);
    }

#if defined(AK_OS_MACOS)
    // Like any Mac app's Window menu, this one sits before the Help menu, and AppKit adds its own window commands to it.
    auto* window_menu = new QMenu(QObject::tr("&Window"), menuBar());
    menuBar()->insertMenu(Application::the().help_menu()->menuAction(), window_menu);

    auto* minimize_action = window_menu->addAction(QObject::tr("Minimize"));
    minimize_action->setShortcut(minimize_shortcut);
    connect(minimize_action, &QAction::triggered, this, [this] { showMinimized(); });

    auto* zoom_action = window_menu->addAction(QObject::tr("Zoom"));
    connect(zoom_action, &QAction::triggered, this, [this] { toggle_window_maximized(); });

    register_windows_menu(*window_menu, *this);
#endif

    create_menu_bar_window_controls();
    update_menu_bar_visibility();
}

// The Ladybird menu holds what a window's own button is for: new tabs and windows, history, bookmarks and downloads,
// settings, and Ladybird itself. On macOS the menu bar holds everything else. Elsewhere the menu holds the rest too.
void BrowserWindow::initialize_ladybird_menu()
{
    auto& application = Application::the();

    m_ladybird_menu = new QMenu(this);
    m_ladybird_menu->setObjectName("LadybirdMenu");
    m_ladybird_menu->setMinimumWidth(LADYBIRD_MENU_WIDTH);

    m_ladybird_menu->addAction(application.new_tab_action());
    m_ladybird_menu->addAction(application.new_window_action());
    m_ladybird_menu->addAction(application.new_private_window_action());
    m_ladybird_menu->addAction(application.reopen_recently_closed_tab_action());
    m_ladybird_menu->addAction(m_magic_box_action);
    if (m_is_private == WebView::IsPrivate::Yes) {
        auto* restart_private_session_action = m_ladybird_menu->addAction(QObject::tr("Start a Fresh Private Session…"));
        QObject::connect(restart_private_session_action, &QAction::triggered, this, [this] {
            if (m_current_tab)
                m_current_tab->show_private_session_popover();
        });
    }
    m_ladybird_menu->addSeparator();

    m_ladybird_menu->addMenu(application.history_menu());
    m_ladybird_menu->addMenu(application.bookmarks_menu());
    m_ladybird_menu->addAction(application.open_downloads_action());
    m_ladybird_menu->addAction(application.open_extensions_action());
    m_ladybird_menu->addSeparator();

    m_ladybird_menu_zoom_row = new MenuZoomRow(*m_ladybird_menu, *application.zoom_out_action(), *application.reset_zoom_action(), *application.zoom_in_action(), toolbar().zoom_level_action());
    m_ladybird_menu->addAction(m_ladybird_menu_zoom_row);
    m_ladybird_menu->addAction(application.find_in_page_action());
    m_ladybird_menu->addSeparator();

    m_ladybird_menu->addAction(application.open_settings_action());
    if (m_is_private == WebView::IsPrivate::No) {
        auto& client = application.pairing_client();
        add_menu_action(*m_ladybird_menu, "Local browser control…"sv, [this, &client] { client.show_dialog(this); });
    }
    m_ladybird_menu->addAction(m_open_customizations_action);
    m_user_script_commands_menu = m_ladybird_menu->addMenu(QObject::tr("User Script Commands"));
    m_user_script_commands_menu->setObjectName("UserScriptCommandsMenu");
    QObject::connect(m_user_script_commands_menu, &QMenu::aboutToShow, this, &BrowserWindow::update_user_script_commands_menu);
    m_ladybird_menu->addMenu(application.inspect_menu());
    m_ladybird_menu->addMenu(application.debug_menu());
    m_ladybird_menu->addMenu(application.help_menu());
    // Share the menu bar's existing QMenus, actions and dynamic providers. This keeps every menu-bar command available
    // from the primary toolbar button without registering a second shortcut or handler.
    for (auto* menu_bar_action : m_application_menu_bar->actions()) {
        auto* menu = menu_bar_action->menu();
        if (!menu)
            continue;
        auto already_present = any_of(m_ladybird_menu->actions(), [&](auto* action) { return action->menu() == menu; });
        if (!already_present)
            m_ladybird_menu->addMenu(menu);
    }
    // NB: On macOS, the application menu has Quit.
#if !defined(AK_OS_MACOS)
    m_ladybird_menu->addAction(application.quit_action());
#endif
    m_tabs_container->ladybird_button().setMenu(m_ladybird_menu);
}

void BrowserWindow::update_user_script_commands_menu()
{
    if (!m_user_script_commands_menu)
        return;
    m_user_script_commands_menu->clear();

    auto add_empty_row = [&] {
        auto* empty = m_user_script_commands_menu->addAction(QObject::tr("No commands for this page"));
        empty->setEnabled(false);
    };
    if (!m_current_tab) {
        add_empty_row();
        return;
    }

    auto expected_view_id = m_current_tab->view().view_id();
    auto expected_tab_id = m_current_tab->logical_tab_id();
    auto command_result = m_current_tab->view().user_script_menu_commands();
    if (command_result.is_error()) {
        auto* unavailable = m_user_script_commands_menu->addAction(QObject::tr("Commands are unavailable for this page"));
        unavailable->setEnabled(false);
        return;
    }
    auto commands = command_result.release_value();
    if (commands.rows.is_empty() && commands.omitted_count == 0) {
        add_empty_row();
        return;
    }

    for (auto const& command : commands.rows) {
        auto label = qstring_from_ak_string(command.script_name) + QStringLiteral(": ") + qstring_from_ak_string(command.name);
        auto* action = m_user_script_commands_menu->addAction(label);
        auto token = command.token;
        auto command_id = command.command_id;
        QObject::connect(action, &QAction::triggered, this, [this, expected_view_id, expected_tab_id, token, command_id] {
            // A menu can remain open while the user changes tabs or navigates. Re-check the
            // exact invoking view before dispatch; the Hub also revalidates the current page.
            if (!m_current_tab || m_current_tab->logical_tab_id() != expected_tab_id
                || m_current_tab->view().view_id() != expected_view_id)
                return;
            auto invoked = m_current_tab->view().invoke_user_script_menu_command(token, command_id);
            if (invoked.is_error())
                statusBar()->showMessage(QObject::tr("This userscript command is no longer available."), 5000);
        });
    }
    if (commands.omitted_count > 0) {
        m_user_script_commands_menu->addSeparator();
        auto omission_text = MUST(String::formatted("{} additional commands omitted by display limits", commands.omitted_count));
        auto* omitted = m_user_script_commands_menu->addAction(qstring_from_ak_string(omission_text));
        omitted->setEnabled(false);
    }
}

void BrowserWindow::open_customizations()
{
    auto url = URL::Parser::basic_parse("about:customization"sv);
    VERIFY(url.has_value());
    (void)try_new_tab_from_url(url.release_value(), Web::HTML::ActivateTab::Yes, TabLocation::after_current_tab());
}

static QIcon magic_box_command_icon(StringView command_id)
{
    auto filename = qstring_from_ak_string(command_id);
    if (filename.startsWith(QStringLiteral("COMMAND_")))
        filename.remove(0, 8);
    filename = filename.toLower().replace(QLatin1Char('_'), QLatin1Char('-'));
    auto uri = QStringLiteral("resource://ladybird/icons/commands/%1.svg").arg(filename).toUtf8();
    auto resource = Core::Resource::load_from_uri({ uri.constData(), static_cast<size_t>(uri.size()) });
    if (resource.is_error()) {
        // A missing icon must not prevent the command picker from opening.
        resource = Core::Resource::load_from_uri("resource://ladybird/icons/commands/browser-action.svg"sv);
    }
    return QIcon { qstring_from_ak_string(resource.value()->filesystem_path()) };
}

static QHash<QString, QString> magic_box_command_shortcuts(BrowserWindow const& window)
{
    QHash<QString, QString> shortcuts;
    for (auto* action : window.findChildren<QAction*>()) {
        auto sequence = action->shortcut();
        if (sequence.isEmpty())
            continue;
        auto action_title = action->text();
        action_title.remove(QLatin1Char('&'));
        action_title.remove(QStringLiteral("…"));
        action_title = action_title.trimmed();
        if (!action_title.isEmpty())
            shortcuts.insert(action_title.toCaseFolded(), sequence.toString(QKeySequence::NativeText));
    }
    return shortcuts;
}

void BrowserWindow::show_magic_box()
{
    auto* initial_tab = current_tab();
    if (!initial_tab)
        return;

    QVector<MagicBoxDialog::Item> items;
    auto& model = session().tab_model();
    QHash<qint64, QIcon> live_tab_icons;
    for (int index = 0; index < m_tabs_container->count(); ++index) {
        if (auto* tab = m_tabs_container->tab(index))
            live_tab_icons.insert(tab->logical_tab_id(), tab->tab_icon());
    }
    auto current_record = model.tab(initial_tab->logical_tab_id());
    auto command_shortcuts = magic_box_command_shortcuts(*this);
    u16 available_contexts = Web::Interaction::BrowserCommandWindow | Web::Interaction::BrowserCommandActiveTab;
    if (current_record && current_record->parent_stack.has_value())
        available_contexts |= Web::Interaction::BrowserCommandStack;
    auto current_url = initial_tab->view().url();
    if (current_url.scheme().is_one_of("http"sv, "https"sv))
        available_contexts |= Web::Interaction::BrowserCommandSiteHost;

    for (auto const& command : Web::Interaction::browser_command_catalog()) {
        if ((command.required_contexts & available_contexts) != command.required_contexts)
            continue;
        MagicBoxDialog::Item item;
        item.kind = MagicBoxDialog::ItemKind::Command;
        item.id = qstring_from_ak_string(command.id);
        item.title = translated_ui_text(command.label);
        item.detail = translated_ui_text(command.category);
        item.shortcut = command_shortcuts.value(item.title.toCaseFolded());
        item.icon = magic_box_command_icon(command.id);
        items.append(AK::move(item));
    }

    struct TreePage {
        Optional<WebView::StackId> parent;
        size_t offset { 0 };
    };
    Vector<TreePage> pending_pages;
    pending_pages.append({ {}, 0 });
    constexpr size_t page_size = 64;
    constexpr size_t maximum_model_items = 10000;
    size_t visited_items = 0;
    while (!pending_pages.is_empty() && visited_items < maximum_model_items) {
        auto page_state = pending_pages.take_last();
        auto page = model.children_page(m_logical_window_id, page_state.parent, page_state.offset, page_size);
        for (auto const& model_item : page.items) {
            if (++visited_items > maximum_model_items)
                break;
            if (model_item.kind == WebView::ModelItemId::Kind::Tab) {
                WebView::SessionTabId tab_id { model_item.value };
                auto const* record = model.tab(tab_id);
                if (!record)
                    continue;

                MagicBoxDialog::Item item;
                item.kind = MagicBoxDialog::ItemKind::Tab;
                item.id = QString::number(tab_id);
                auto const& display_title = record->display_title_override.has_value() ? *record->display_title_override : record->title;
                item.title = display_title.is_empty() ? qstring_from_ak_string(record->url.serialize()) : qstring_from_ak_string(display_title);
                item.detail = qstring_from_ak_string(record->url.serialize());
                item.icon = live_tab_icons.value(tab_id, QIcon::fromTheme(QStringLiteral("web-browser")));
                items.append(AK::move(item));
            } else {
                WebView::StackId stack_id { model_item.value };
                auto const* stack = model.stack(stack_id);
                if (!stack)
                    continue;

                MagicBoxDialog::Item item;
                item.kind = MagicBoxDialog::ItemKind::Stack;
                item.id = QString::number(stack_id.value);
                item.title = stack->name.is_empty() ? tr("Unnamed stack") : qstring_from_ak_string(stack->name);
                item.detail = tr("Stack · %1 tabs").arg(static_cast<qulonglong>(stack->descendant_count));
                item.icon = QIcon::fromTheme(QStringLiteral("folder"));
                if (stack->last_active_tab.has_value())
                    item.icon = live_tab_icons.value(*stack->last_active_tab, item.icon);
                items.append(AK::move(item));
                pending_pages.append({ stack_id, 0 });
            }
        }
        if (page.has_more)
            pending_pages.append({ page_state.parent, page_state.offset + page.items.size() });
    }

    QPointer<BrowserWindow> origin_window(this);
    QPointer<Tab> origin_tab(initial_tab);
    auto origin_tab_id = initial_tab->logical_tab_id();
    auto origin_view_id = initial_tab->view().view_id();
    auto origin_identity = initial_tab->view().logical_tab_identity();
    auto origin_url = initial_tab->view().url().serialize();
    QPointer<QWidget> previous_focus(QApplication::focusWidget());
    auto* dialog = new MagicBoxDialog(this, AK::move(items));
    auto available_geometry = screen()->availableGeometry();
    QRect window_client_geometry(mapToGlobal(contentsRect().topLeft()), contentsRect().size());
    auto dialog_bounds = available_geometry.intersected(window_client_geometry);
    if (dialog_bounds.isEmpty()) {
        dialog->deleteLater();
        return;
    }
    auto maximum_size = dialog_bounds.size();
    dialog->setMaximumSize(maximum_size);
    dialog->setMinimumSize(min(600, maximum_size.width()), min(360, maximum_size.height()));
    dialog->resize(min(760, maximum_size.width()), min(500, maximum_size.height()));
    dialog->adjustSize();
    auto dialog_top_left = dialog_bounds.center() - QPoint(dialog->width() / 2, dialog->height() / 2);
    dialog_top_left.setX(qBound(dialog_bounds.left(), dialog_top_left.x(), dialog_bounds.right() - dialog->width() + 1));
    dialog_top_left.setY(qBound(dialog_bounds.top(), dialog_top_left.y(), dialog_bounds.bottom() - dialog->height() + 1));
    dialog->move(dialog_top_left);
    QPointer<MagicBoxDialog> dialog_guard(dialog);
    auto dialog_result = dialog->exec();
    if (!dialog_guard)
        return;
    auto selected = dialog_guard->selected_item();
    auto input = dialog_guard->query();
    dialog_guard->deleteLater();
    if (origin_window && origin_tab && origin_window->current_tab() == origin_tab.data()
        && Application::the().active_window_if_any() == origin_window.data()
        && previous_focus && previous_focus->window() == origin_window.data())
        previous_focus->setFocus(Qt::OtherFocusReason);
    if (dialog_result != QDialog::Accepted || !origin_window || !origin_tab)
        return;

    QTimer::singleShot(0, origin_window.data(), [origin_window, origin_tab, origin_tab_id, origin_view_id, origin_identity, origin_url, selected = AK::move(selected), input = AK::move(input)]() mutable {
        auto origin_is_unchanged = [&] {
            if (!origin_window || !origin_tab || origin_window->current_tab() != origin_tab.data()
                || origin_tab->logical_tab_id() != origin_tab_id
                || origin_tab->view().view_id() != origin_view_id
                || Application::the().active_window_if_any() != origin_window.data()
                || origin_tab->view().url().serialize() != origin_url)
                return false;
            auto identity = origin_tab->view().logical_tab_identity();
            return identity.has_value() == origin_identity.has_value()
                && (!identity.has_value() || *identity == *origin_identity);
        };
        if (!origin_is_unchanged())
            return;

        if (!selected.has_value()) {
            if (!input.isEmpty())
                origin_tab->location_edit().submit_query(ak_string_from_qstring(input));
            return;
        }

        if (selected->kind == MagicBoxDialog::ItemKind::Command) {
            auto command_id = selected->id.toUtf8();
            (void)BrowserCommandDispatcher::dispatch_from_active_modal_owner(*origin_tab,
                { command_id.constData(), static_cast<size_t>(command_id.size()) });
            return;
        }

        Optional<WebView::SessionTabId> target_tab_id;
        if (selected->kind == MagicBoxDialog::ItemKind::Tab) {
            bool ok = false;
            auto id = selected->id.toLongLong(&ok);
            if (ok) {
                WebView::SessionTabId candidate { id };
                if (auto const* record = origin_window->session().tab_model().tab(candidate); record && record->window_id == origin_window->m_logical_window_id)
                    target_tab_id = candidate;
            }
        } else {
            bool ok = false;
            auto id = selected->id.toLongLong(&ok);
            if (ok) {
                WebView::StackId stack_id { id };
                if (auto const* stack = origin_window->session().tab_model().stack(stack_id); stack && stack->window_id == origin_window->m_logical_window_id) {
                    auto preferred = origin_window->session().tab_model().preferred_descendant(stack_id, maximum_model_items);
                    if (!preferred.is_error() && preferred.value().has_value())
                        target_tab_id = preferred.value().value();
                }
            }
        }

        if (!target_tab_id.has_value() || !origin_is_unchanged())
            return;
        QPointer<Tab> target(origin_window->try_materialize_tab(*target_tab_id));
        if (!target || !origin_is_unchanged())
            return;
        auto target_index = origin_window->tab_index(target.data());
        if (target_index >= 0)
            origin_window->activate_tab(target_index);
    });
}

enum class TabLayoutChoice : u8 {
    AlongTheTop,
    AlongTheBottom,
    DownTheLeftSide,
    DownTheRightSide,
    InTheSidebar,
};

static TabLayoutChoice tab_layout_choice(WebView::TabSettings const& tab_settings)
{
    if (tab_settings.everything_in_sidebar)
        return TabLayoutChoice::InTheSidebar;
    switch (tab_settings.tab_bar_position) {
    case WebView::TabBarPosition::Top:
        return TabLayoutChoice::AlongTheTop;
    case WebView::TabBarPosition::Bottom:
        return TabLayoutChoice::AlongTheBottom;
    case WebView::TabBarPosition::Left:
        return TabLayoutChoice::DownTheLeftSide;
    case WebView::TabBarPosition::Right:
        return TabLayoutChoice::DownTheRightSide;
    }
    VERIFY_NOT_REACHED();
}

void BrowserWindow::initialize_window_context_menu()
{
    m_window_context_menu = new QMenu(this);

    auto* new_tab_action = m_window_context_menu->addAction(QObject::tr("New &Tab"));
    QObject::connect(new_tab_action, &QAction::triggered, this, [this] {
        open_new_tab();
    });

    m_reopen_closed_tab_action = m_window_context_menu->addAction(QObject::tr("&Reopen Closed Tab"));
    QObject::connect(m_reopen_closed_tab_action, &QAction::triggered, this, [this] {
        Application::the().reopen_recently_closed_tab(this);
    });

    m_window_context_menu->addSeparator();

    m_always_on_top_action = m_window_context_menu->addAction(QObject::tr("Always on T&op"));
    m_always_on_top_action->setCheckable(true);
    QObject::connect(m_always_on_top_action, &QAction::triggered, this, &BrowserWindow::set_always_on_top);

    m_window_context_menu->addSeparator();

    // The tab layouts of Settings, with the sidebar's side made part of the choice.
    auto* tab_layout_menu = m_window_context_menu->addMenu(QObject::tr("Tab &Layout"));
    m_tab_layout_actions = new QActionGroup(this);
    auto add_tab_layout = [&](char const* text, TabLayoutChoice choice) {
        auto* action = tab_layout_menu->addAction(QObject::tr(text));
        action->setCheckable(true);
        action->setData(to_underlying(choice));
        m_tab_layout_actions->addAction(action);
        QObject::connect(action, &QAction::triggered, this, [choice] {
            auto tab_settings = Application::settings().tab_settings();
            tab_settings.everything_in_sidebar = choice == TabLayoutChoice::InTheSidebar;
            switch (choice) {
            case TabLayoutChoice::AlongTheTop:
                tab_settings.tab_bar_position = WebView::TabBarPosition::Top;
                break;
            case TabLayoutChoice::AlongTheBottom:
                tab_settings.tab_bar_position = WebView::TabBarPosition::Bottom;
                break;
            case TabLayoutChoice::DownTheLeftSide:
                tab_settings.tab_bar_position = WebView::TabBarPosition::Left;
                break;
            case TabLayoutChoice::DownTheRightSide:
                tab_settings.tab_bar_position = WebView::TabBarPosition::Right;
                break;
            case TabLayoutChoice::InTheSidebar:
                tab_settings.tab_bar_position = WebView::TabBarPosition::Left;
                break;
            }
            Application::settings().set_tab_settings(tab_settings);
        });
    };
    add_tab_layout("Along the &Top", TabLayoutChoice::AlongTheTop);
    add_tab_layout("Along the &Bottom", TabLayoutChoice::AlongTheBottom);
    add_tab_layout("Down the &Left Side", TabLayoutChoice::DownTheLeftSide);
    add_tab_layout("Down the &Right Side", TabLayoutChoice::DownTheRightSide);
    add_tab_layout("In the &Sidebar", TabLayoutChoice::InTheSidebar);
}


bool BrowserWindow::is_chrome_context_source(QWidget const& widget) const
{
    if (widget.window() != this)
        return false;
    for (auto* ancestor = &widget; ancestor; ancestor = ancestor->parentWidget()) {
        if (as_if<WebContentView>(ancestor))
            return false;
        if (ancestor == m_tabs_container || ancestor->property(WINDOW_DRAG_REGION_PROPERTY).toBool() || as_if<WindowControlButton>(ancestor))
            return true;
    }
    return &widget == this;
}

bool BrowserWindow::handle_chrome_radial_input(QObject* object, QEvent* event)
{
    if (event == m_replayed_chrome_context_event)
        return false;
    auto* widget = as_if<QWidget>(object);
    if (event->type() == QEvent::ContextMenu) {
        auto* context_event = static_cast<QContextMenuEvent*>(event);
        if (context_event->reason() == QContextMenuEvent::Mouse && widget && m_chrome_radial_press_source
            && is_chrome_context_source(*widget) && widget->window() == m_chrome_radial_press_source->window()) {
            auto related_widget = widget == m_chrome_radial_press_source
                || widget->isAncestorOf(m_chrome_radial_press_source)
                || m_chrome_radial_press_source->isAncestorOf(widget);
            auto near_press = (context_event->globalPos() - m_chrome_radial_press_position).manhattanLength() <= 8;
            if (related_widget && near_press)
                return true;
        }
        if (context_event->reason() == QContextMenuEvent::Mouse && widget && m_active_chrome_radial_popup
            && is_chrome_context_source(*widget))
            return true;
    }
    if (m_active_chrome_radial_popup && m_active_chrome_radial_popup->isVisible()) {
        if (event->type() == QEvent::ApplicationDeactivate || (widget == this && (event->type() == QEvent::Hide || event->type() == QEvent::Close || event->type() == QEvent::Move || event->type() == QEvent::Resize))) {
            m_active_chrome_radial_popup->cancel();
            return false;
        }
        if (event->type() == QEvent::MouseButtonPress) {
            auto* mouse_event = static_cast<QMouseEvent*>(event);
            bool receiver_is_popup = !widget || widget->window() == m_active_chrome_radial_popup;
            bool point_is_inside = m_active_chrome_radial_popup->geometry().contains(mouse_event->globalPosition().toPoint());
            if (!receiver_is_popup || !point_is_inside) {
                m_active_chrome_radial_popup->cancel();
                return true;
            }
        }
    }
    if (!widget)
        return false;

    if (event->type() == QEvent::WindowDeactivate) {
        if (m_chrome_radial_hold_timer)
            m_chrome_radial_hold_timer->stop();
        if (m_chrome_radial_press_source) {
            m_suppressed_context_source = m_chrome_radial_press_source;
            m_suppressed_context_position = m_chrome_radial_press_position;
            QTimer::singleShot(500, this, [this] { m_suppressed_context_source.clear(); });
        }
        m_chrome_radial_press_source.clear();
        return false;
    }

    if (event->type() == QEvent::MouseButtonPress)
        m_suppressed_context_source.clear();

    if (event->type() == QEvent::ContextMenu && m_suppressed_context_source) {
        auto* context_event = static_cast<QContextMenuEvent*>(event);
        bool belongs_to_source = false;
        for (auto* ancestor = widget; ancestor; ancestor = ancestor->parentWidget()) {
            if (ancestor == m_suppressed_context_source) {
                belongs_to_source = true;
                break;
            }
        }
        if (belongs_to_source && context_event->globalPos() == m_suppressed_context_position) {
            m_suppressed_context_source.clear();
            return true;
        }
    }

    if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonRelease && event->type() != QEvent::MouseMove)
        return false;
    if (event->type() == QEvent::MouseMove && !m_chrome_radial_press_source)
        return false;

    auto const& mouse = Application::settings().mouse_settings();
    auto const& radial = mouse.radial;
    auto is_combined = mouse.mode == Web::Interaction::MouseInteractionMode::Combined;
    if ((mouse.mode != Web::Interaction::MouseInteractionMode::Radial && !is_combined) || !radial.include_chrome_menus)
        return false;

    if (event->type() == QEvent::MouseButtonPress) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() != Qt::RightButton || mouse_event->modifiers().testFlag(Qt::ShiftModifier) || !is_chrome_context_source(*widget))
            return false;
        m_chrome_radial_press_source = widget;
        m_chrome_radial_press_position = mouse_event->globalPosition().toPoint();
        m_chrome_radial_hold_fired = false;
        m_chrome_radial_gesture_cancelled = false;
        m_chrome_radial_hold_timer->start_at(*widget, m_chrome_radial_press_position, static_cast<int>(radial.hold_delay_ms));
        return true;
    }

    if (event->type() == QEvent::MouseMove && m_chrome_radial_press_source && !m_chrome_radial_gesture_cancelled) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        m_chrome_radial_hold_timer->follow(mouse_event->globalPosition().toPoint());
        if ((mouse_event->globalPosition().toPoint() - m_chrome_radial_press_position).manhattanLength() > QApplication::startDragDistance()) {
            m_chrome_radial_hold_timer->stop();
            if (is_combined) {
                QPointer<BrowserWindow> window_guard(this);
                auto source = m_chrome_radial_press_source;
                auto global = m_chrome_radial_press_position;
                if (source) {
                    QMouseEvent press(QEvent::MouseButtonPress, source->mapFromGlobal(global), global,
                        Qt::RightButton, Qt::RightButton, Qt::NoModifier);
                    m_replayed_chrome_context_event = &press;
                    QCoreApplication::sendEvent(source, &press);
                    if (!window_guard)
                        return true;
                    m_replayed_chrome_context_event = nullptr;
                }
            }
            if (!is_combined) {
                m_suppressed_context_source = m_chrome_radial_press_source;
                m_suppressed_context_position = m_chrome_radial_press_position;
            }
            m_chrome_radial_gesture_cancelled = true;
        }
        return false;
    }

    if (event->type() == QEvent::MouseButtonRelease && m_chrome_radial_press_source) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() != Qt::RightButton)
            return false;
        m_chrome_radial_hold_timer->stop();
        if (m_chrome_radial_gesture_cancelled) {
            m_chrome_radial_press_source.clear();
            m_chrome_radial_gesture_cancelled = false;
            return !is_combined;
        }
        auto should_open_radial = m_chrome_radial_hold_fired
            || (!is_combined && radial.quick_click == Web::Interaction::RadialQuickClick::Radial);
        QPointer<BrowserWindow> window_guard(this);
        dispatch_chrome_radial_press(should_open_radial);
        if (!window_guard)
            return true;
        m_chrome_radial_press_source.clear();
        m_chrome_radial_hold_fired = false;
        return true;
    }
    return false;
}

void BrowserWindow::dispatch_chrome_radial_press(bool radial)
{
    auto source = m_chrome_radial_press_source;
    auto global_position = m_chrome_radial_press_position;
    m_chrome_radial_hold_timer->stop();
    m_chrome_radial_press_source.clear();
    m_chrome_radial_hold_fired = false;
    if (!source || !is_chrome_context_source(*source))
        return;

    QPointer<BrowserWindow> window_guard(this);
    m_force_chrome_radial_menu = radial;
    auto find_ancestor = [&](auto* tag) -> decltype(tag) {
        using WidgetType = std::remove_pointer_t<decltype(tag)>;
        for (auto* ancestor = source.data(); ancestor; ancestor = ancestor->parentWidget()) {
            if (auto* match = as_if<WidgetType>(ancestor))
                return match;
        }
        return nullptr;
    };
    if (auto* strip_view = find_ancestor(static_cast<TabStripView*>(nullptr))) {
        QPointer<TabStripView> strip_guard(strip_view);
        auto item = strip_view->item_at_global(global_position);
        if (item.has_value())
            show_model_item_context_menu(item.value(), global_position);
        else
            show_window_context_menu(global_position);
        if (window_guard && strip_guard) {
            m_suppressed_context_source = strip_guard;
            m_suppressed_context_position = global_position;
            QTimer::singleShot(500, this, [this] { m_suppressed_context_source.clear(); });
        }
        if (window_guard)
            m_force_chrome_radial_menu = false;
        return;
    }

    if (auto* location_edit = find_ancestor(static_cast<LocationEdit*>(nullptr))) {
        QPointer<LocationEdit> location_guard(location_edit);
        QContextMenuEvent context_event(QContextMenuEvent::Mouse, location_edit->mapFromGlobal(global_position), global_position);
        m_replayed_chrome_context_event = &context_event;
        QCoreApplication::sendEvent(location_edit, &context_event);
        if (window_guard)
            m_replayed_chrome_context_event = nullptr;
        if (window_guard && location_guard) {
            m_suppressed_context_source = location_guard;
            m_suppressed_context_position = global_position;
            QTimer::singleShot(500, this, [this] { m_suppressed_context_source.clear(); });
        }
        if (window_guard)
            m_force_chrome_radial_menu = false;
        return;
    }

    if (auto* tab_bar = find_ancestor(static_cast<TabBar*>(nullptr))) {
        QPointer<TabBar> tab_bar_guard(tab_bar);
        QContextMenuEvent context_event(QContextMenuEvent::Mouse, tab_bar->mapFromGlobal(global_position), global_position);
        m_replayed_chrome_context_event = &context_event;
        QCoreApplication::sendEvent(tab_bar, &context_event);
        if (window_guard)
            m_replayed_chrome_context_event = nullptr;
        if (window_guard && tab_bar_guard) {
            m_suppressed_context_source = tab_bar_guard;
            m_suppressed_context_position = global_position;
            QTimer::singleShot(500, this, [this] { m_suppressed_context_source.clear(); });
        }
        if (window_guard)
            m_force_chrome_radial_menu = false;
        return;
    }

    if (find_ancestor(static_cast<BookmarksBar*>(nullptr))) {
        QPointer<QWidget> source_guard(source);
        QMouseEvent press(QEvent::MouseButtonPress, source->mapFromGlobal(global_position), global_position, Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        m_replayed_chrome_context_event = &press;
        QCoreApplication::sendEvent(source, &press);
        if (window_guard) {
            m_replayed_chrome_context_event = nullptr;
            m_force_chrome_radial_menu = false;
        }
        return;
    }
    QPointer<QWidget> generic_source_guard(source);
    if (generic_source_guard) {
        m_suppressed_context_source = generic_source_guard;
        m_suppressed_context_position = global_position;
        QTimer::singleShot(500, this, [this] { m_suppressed_context_source.clear(); });
    }
    show_window_context_menu(global_position);
    if (window_guard)
        m_force_chrome_radial_menu = false;
}

bool BrowserWindow::try_execute_chrome_radial_context_menu(QMenu& menu, QPoint global_position, QWidget* source, QAction** selected_action, bool stack_local_menu)
{
    if (!m_force_chrome_radial_menu)
        return false;
    if (selected_action)
        *selected_action = nullptr;
    QPointer<BrowserWindow> window_guard(this);
    QPointer<QMenu> menu_guard(&menu);
    QPointer<QWidget> source_guard(source);
    if (stack_local_menu) {
        auto source_palette = source ? source->palette() : palette();
        auto source_font = source ? source->font() : font();
        menu.setPalette(source_palette);
        menu.setFont(source_font);
        menu.setParent(nullptr);
    }

    QMetaObject::invokeMethod(&menu, "aboutToShow", Qt::DirectConnection);
    if (!menu_guard || !window_guard || (source && !source_guard))
        return true;

    QPointer<QAction> selected;
    QEventLoop loop;
    Vector<QPointer<QMenu>> shown_menus;
    shown_menus.append(menu_guard);
    QObject::connect(&menu, &QMenu::aboutToShow, &loop, [&shown_menus, menu_guard] {
        if (menu_guard)
            shown_menus.append(menu_guard);
    });
    auto radial_options = Application::settings().mouse_settings().radial;
    auto* popup = new RadialMenuWidget(*this, menu, AK::move(radial_options), {}, {}, false,
        [&](QAction* action) {
            if (menu_guard && action && action->isEnabled())
                selected = action;
            loop.quit();
        },
        [](auto const&) { },
        [&] { loop.quit(); });
    QPointer<RadialMenuWidget> popup_guard(popup);
    m_active_chrome_radial_popup = popup;
    QObject::connect(this, &QObject::destroyed, &loop, &QEventLoop::quit);
    if (source_guard)
        QObject::connect(source_guard, &QObject::destroyed, popup, [popup] { popup->cancel(); });
    QObject::connect(popup, &QObject::destroyed, &loop, &QEventLoop::quit);
    popup->open_at(global_position);
    loop.exec();
    if (popup_guard) {
        popup->hide();
        delete popup;
    }
    if (window_guard)
        m_active_chrome_radial_popup.clear();
    for (size_t index = shown_menus.size(); index > 0; --index) {
        auto shown_menu = shown_menus[index - 1];
        if (shown_menu)
            QMetaObject::invokeMethod(shown_menu.data(), "aboutToHide", Qt::DirectConnection);
    }
    if (!window_guard)
        return true;
    if (source && (!source_guard || !source_guard->isVisible()))
        return true;
    if (selected && menu_guard && (!source || source_guard)) {
        QPointer<QAction> action_guard(selected);
        m_force_chrome_radial_menu = false;
        selected->trigger();
        if (!window_guard)
            return true;
        if (selected_action && action_guard)
            *selected_action = action_guard.data();
    }
    return true;
}

void BrowserWindow::mouse_settings_changed()
{
    if (m_active_chrome_radial_popup)
        m_active_chrome_radial_popup->cancel();
    if (m_chrome_radial_hold_timer)
        m_chrome_radial_hold_timer->stop();
    if (m_chrome_radial_press_source) {
        m_suppressed_context_source = m_chrome_radial_press_source;
        m_suppressed_context_position = m_chrome_radial_press_position;
        QTimer::singleShot(500, this, [this] { m_suppressed_context_source.clear(); });
    }
    m_chrome_radial_press_source.clear();
    m_chrome_radial_hold_fired = false;
    m_chrome_radial_gesture_cancelled = false;
}

void BrowserWindow::show_window_context_menu(QPoint global_position)
{
    m_reopen_closed_tab_action->setEnabled(session().has_closed_units());
    m_always_on_top_action->setChecked(windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    auto current_tab_layout = to_underlying(tab_layout_choice(Application::settings().tab_settings()));
    for (auto* action : m_tab_layout_actions->actions())
        action->setChecked(action->data().toInt() == current_tab_layout);

    if (!try_execute_chrome_radial_context_menu(*m_window_context_menu, global_position, this))
        execute_context_menu(*m_window_context_menu, global_position);
}

void BrowserWindow::update_tabs_display()
{
    auto const& settings = Application::settings().tab_settings();

    // Each window's sidebar stays open or collapsed as the user left it there. The setting is the state a new window
    // starts in, and every window takes it again when the layout changes, since that can open the sidebar to show it.
    // NB: With everything in the sidebar, the sidebar is on the left, beside the traffic lights.
    auto position = settings.everything_in_sidebar ? WebView::VerticalTabsPosition::Left : settings.vertical_tabs_position;
    SidebarLayout layout { settings.vertical_tabs_enabled, settings.everything_in_sidebar, position };
    if (m_sidebar_layout != layout) {
        m_sidebar_layout = layout;
        m_sidebar_expanded = settings.vertical_tabs_expanded;
        // The window's background follows the layout.
        update();
    }

    m_tabs_container->set_vertical_tabs_enabled(settings.vertical_tabs_enabled);
    m_tabs_container->set_vertical_tabs_expanded(m_sidebar_expanded);
    m_tabs_container->set_vertical_tabs_expand_on_hover(settings.vertical_tabs_expand_on_hover);
    m_tabs_container->set_vertical_tabs_position(position);
    m_tabs_container->set_everything_in_sidebar(settings.everything_in_sidebar);
    m_tabs_container->tab_bar()->set_horizontal_tab_min_width_preset(settings.horizontal_tab_min_width_preset);
}

void BrowserWindow::toggle_sidebar()
{
    m_sidebar_expanded = !m_sidebar_expanded;
    m_tabs_container->set_vertical_tabs_expanded(m_sidebar_expanded);
    Application::the().update_vertical_tabs_action();

    auto tab_settings = Application::settings().tab_settings();
    tab_settings.vertical_tabs_expanded = m_sidebar_expanded;
    Application::settings().set_tab_settings(tab_settings);
}

void BrowserWindow::on_devtools_enabled()
{
    m_devtools_banner->set_port(*Application::the().devtools_port());
    m_devtools_banner->show();
}

void BrowserWindow::on_devtools_disabled()
{
    m_devtools_banner->hide();
}

void BrowserWindow::rebuild_bookmarks_menu()
{
    m_tabs_container->bookmarks_bar().rebuild();
}

Tab& BrowserWindow::new_tab_from_url(URL::URL const& url, Web::HTML::ActivateTab activate_tab, TabLocation location)
{
    auto* tab = try_new_tab_from_url(url, activate_tab, location);
    VERIFY(tab);
    return *tab;
}

Tab* BrowserWindow::try_new_tab_from_url(URL::URL const& url, Web::HTML::ActivateTab activate_tab, TabLocation location)
{
    // Hub-owned windows and non-replayable navigations take the live-view path.
    // Explicit DevTools panels must also exist before they can be tiled.
    if (activate_tab == Web::HTML::ActivateTab::No && url.scheme().is_one_of("http"sv, "https"sv, "file"sv)
        && Application::background_tab_loader().should_defer(*this))
        return try_create_deferred_tab(url, location);
    auto* tab = try_create_new_tab(activate_tab, location);
    if (!tab)
        return nullptr;
    tab->navigate(url);
    return tab;
}

Tab* BrowserWindow::try_create_new_tab(Web::HTML::ActivateTab activate_tab, TabLocation location)
{
    auto& tab = create_new_tab(activate_tab, location);
    return &tab;
}

// A strip button names a model parent. Project the active leaf onto this row,
// so a nested selection anchors the insertion after its containing stack.
size_t BrowserWindow::new_tab_row_index(Optional<WebView::StackId> parent) const
{
    auto const& model = session().tab_model();
    auto siblings = model.children(m_logical_window_id, parent);
    auto position = Application::settings().tab_settings().new_tab_position;
    if (!m_current_tab || position == WebView::NewTabPosition::Last || position == WebView::NewTabPosition::StackRelated)
        return siblings.size();

    auto const* active = model.tab(m_current_tab->logical_tab_id());
    if (!active || active->window_id != m_logical_window_id)
        return siblings.size();
    auto anchor = WebView::ModelItemId::tab(active->id);
    for (auto ancestor : stack_ancestors(active->parent_stack)) {
        if (parent == ancestor)
            break;
        anchor = WebView::ModelItemId::stack(ancestor);
    }
    auto index = siblings.find_first_index(anchor);
    if (!index.has_value())
        return siblings.size();
    auto insertion = index.value() + 1;
    while (insertion < siblings.size() && model.is_pinned(siblings[insertion]))
        ++insertion;
    return insertion;
}

BrowserWindow::TabInsertionPlacement BrowserWindow::resolve_tab_insertion_placement(TabLocation location, Web::HTML::ActivateTab activate_tab)
{
    auto const& model = session().tab_model();
    auto root_children = model.children(m_logical_window_id);
    TabInsertionPlacement placement {
        .parent_stack = {},
        .sibling_index = root_children.size(),
        .source_tab = {},
        .create_stack_with_source = {},
        .created_stack = {},
    };

    if (location.kind() == TabLocation::Kind::RootRow) {
        placement.sibling_index = new_tab_row_index({});
        return placement;
    }
    auto source_id = location.related_tab_id();
    if (!source_id.has_value() && location.kind() == TabLocation::Kind::AfterCurrentTab && m_current_tab)
        source_id = m_current_tab->logical_tab_id();
    if (!source_id.has_value() && location.kind() == TabLocation::Kind::AfterTab && location.tab())
        source_id = location.tab()->logical_tab_id();

    if (location.kind() == TabLocation::Kind::AtIndex) {
        // Recently closed units retain the old native flat index. Resolve that index to the
        // exact next leaf and place the row in that leaf's immediate model parent.
        auto flat_index = clamp(location.index(), 0, tab_count());
        if (flat_index == tab_count()) {
            placement.sibling_index = root_children.size();
            return placement;
        }
        auto target_id = tab_id_at_index(flat_index);
        auto const* target = target_id.has_value() ? model.tab(target_id.value()) : nullptr;
        if (!target || target->window_id != m_logical_window_id) {
            placement.sibling_index = root_children.size();
            return placement;
        }
        placement.parent_stack = target->parent_stack;
        auto siblings = model.children(m_logical_window_id, placement.parent_stack);
        auto sibling_index = siblings.find_first_index(WebView::ModelItemId::tab(target->id));
        placement.sibling_index = sibling_index.value_or(siblings.size());
        if (!placement.parent_stack.has_value())
            placement.sibling_index = max(placement.sibling_index, static_cast<size_t>(pinned_tab_count()));
        return placement;
    }
    if (location.kind() == TabLocation::Kind::End)
        return placement;

    auto const* source = source_id.has_value() ? model.tab(source_id.value()) : nullptr;
    if (!source || source->window_id != m_logical_window_id)
        return placement;
    placement.source_tab = source->id;

    auto position = WebView::NewTabPosition::AfterRelated;
    if (location.kind() == TabLocation::Kind::RelatedTab || location.kind() == TabLocation::Kind::AfterCurrentTab)
        position = Application::settings().tab_settings().new_tab_position;

    if (location.kind() == TabLocation::Kind::RelatedTab || location.kind() == TabLocation::Kind::AfterCurrentTab) {
        if (position == WebView::NewTabPosition::AfterActive) {
            if (auto active = model.active_tab(m_logical_window_id); active.has_value()) {
                auto const* active_record = model.tab(active.value());
                if (active_record && active_record->window_id == m_logical_window_id)
                    source = active_record;
            }
        }
        if (position == WebView::NewTabPosition::Last) {
            placement.sibling_index = root_children.size();
            return placement;
        }
        bool keep_in_related_stack = Application::settings().tab_settings().open_new_tabs_in_current_stack;
        if (position == WebView::NewTabPosition::StackRelated && source->parent_stack.has_value()) {
            placement.parent_stack = source->parent_stack;
            placement.sibling_index = model.children(m_logical_window_id, placement.parent_stack).size();
            return placement;
        }
        if (position == WebView::NewTabPosition::StackRelated && !source->pinned) {
            auto siblings = model.children(m_logical_window_id, source->parent_stack);
            auto source_position = siblings.find_first_index(WebView::ModelItemId::tab(source->id));
            if (source_position.has_value()) {
                placement.create_stack_with_source = source->id;
                placement.sibling_index = source_position.value() + 1;
                return placement;
            }
        }
        if (source->parent_stack.has_value() && keep_in_related_stack)
            placement.parent_stack = source->parent_stack;
        if (source->parent_stack.has_value() && !keep_in_related_stack) {
            auto root_stack = source->parent_stack.value();
            for (;;) {
                auto const* ancestor = model.stack(root_stack);
                if (!ancestor || !ancestor->parent_stack.has_value())
                    break;
                root_stack = ancestor->parent_stack.value();
            }
            auto root_position = root_children.find_first_index(WebView::ModelItemId::stack(root_stack));
            if (root_position.has_value())
                placement.sibling_index = root_position.value() + 1;
            // Continue through the same ordered burst and pinned-prefix rules
            // as a related link opened inside its source stack.
            return finish_related_tab_placement(placement, root_children, location, activate_tab);
        }
    }

    placement.parent_stack = source->parent_stack;
    auto siblings = model.children(m_logical_window_id, placement.parent_stack);
    auto source_position = siblings.find_first_index(WebView::ModelItemId::tab(source->id));
    if (source_position.has_value()) {
        placement.sibling_index = source_position.value() + 1;
    }
    return finish_related_tab_placement(placement, siblings, location, activate_tab);
}

BrowserWindow::TabInsertionPlacement BrowserWindow::finish_related_tab_placement(TabInsertionPlacement placement, Vector<WebView::ModelItemId> const& siblings, TabLocation location, Web::HTML::ActivateTab activate_tab)
{
    if (activate_tab == Web::HTML::ActivateTab::No && location.kind() == TabLocation::Kind::RelatedTab && placement.source_tab.has_value()) {
        auto burst = m_background_tabs_from_related_tab.find(*placement.source_tab);
        while (burst != m_background_tabs_from_related_tab.end() && !burst->value.is_empty()) {
            auto index = siblings.find_first_index(WebView::ModelItemId::tab(burst->value.last()));
            if (index.has_value() && index.value() >= placement.sibling_index) {
                placement.sibling_index = index.value() + 1;
                break;
            }
            burst->value.take_last();
        }
    }
    size_t pinned_prefix = 0;
    for (auto item : siblings) {
        if (!session().tab_model().is_pinned(item))
            break;
        ++pinned_prefix;
    }
    placement.sibling_index = max(placement.sibling_index, pinned_prefix);
    return placement;
}

static bool use_open_clank_stack_colors()
{
    return Application::settings().appearance().color_theme == WebView::ColorTheme::OpenClank;
}

static String new_stack_color(WebView::StackId id)
{
    return use_open_clank_stack_colors() ? open_clank_stack_color(id.value) : String {};
}

void BrowserWindow::complete_tab_insertion_placement(TabInsertionPlacement& placement, WebView::SessionTabId new_tab_id)
{
    if (!placement.create_stack_with_source.has_value())
        return;

    auto source_id = placement.create_stack_with_source.value();
    auto& model = session().tab_model();
    auto const* source = model.tab(source_id);
    auto const* new_tab = model.tab(new_tab_id);
    if (!source || !new_tab || source->window_id != m_logical_window_id || new_tab->window_id != m_logical_window_id
        || source->parent_stack.has_value() || new_tab->parent_stack.has_value() || source->pinned || new_tab->pinned
        || hibernation_tab_is_blocked(source_id)) {
        statusBar()->showMessage(QObject::tr("Could not place the new tab in a related stack"), 6000);
        placement.create_stack_with_source.clear();
        return;
    }

    auto stack_id = unused_stack_id();
    if (!stack_id.has_value()) {
        statusBar()->showMessage(QObject::tr("No stack identifiers are available"), 6000);
        placement.create_stack_with_source.clear();
        return;
    }

    auto stack_name = source->display_title_override.has_value() ? source->display_title_override.value() : source->title;
    if (stack_name.is_empty())
        stack_name = "Related tabs"_string;
    Vector<WebView::SessionTabId> stack_children;
    stack_children.append(source_id);
    stack_children.append(new_tab_id);
    auto created = model.create_stack_with_tabs({ .id = stack_id.value(), .window_id = m_logical_window_id, .name = AK::move(stack_name), .color = new_stack_color(stack_id.value()) }, AK::move(stack_children));
    if (created.is_error()) {
        dbgln("Unable to create the related stack: {}", created.error());
        statusBar()->showMessage(QObject::tr("Could not place the new tab in a related stack"), 6000);
        placement.create_stack_with_source.clear();
        return;
    }

    placement.parent_stack = stack_id.value();
    placement.sibling_index = 1;
    placement.create_stack_with_source.clear();
    placement.created_stack = stack_id.value();
    persist_stack_mutation();
}

void BrowserWindow::maybe_open_stack_name_editor(WebView::StackId stack_id, bool foreground)
{
    auto const& settings = Application::settings().tab_settings();
    if (!settings.auto_open_stack_editor || !foreground || !isActiveWindow())
        return;
    auto const* stack = session().tab_model().stack(stack_id);
    if (!stack || stack->window_id != m_logical_window_id)
        return;

    start_stack_name_edit(stack_id);
}

Optional<size_t> BrowserWindow::flat_model_index(WebView::SessionTabId id) const
{
    auto const& model = session().tab_model();
    size_t flat_index = 0;
    Optional<size_t> result;
    auto visit = [&](auto&& self, Optional<WebView::StackId> parent) -> void {
        for (auto item : model.children(m_logical_window_id, parent)) {
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                if (item.value == id)
                    result = flat_index;
                ++flat_index;
            } else {
                self(self, WebView::StackId { item.value });
            }
            if (result.has_value())
                return;
        }
    };
    visit(visit, {});
    return result;
}

void BrowserWindow::open_new_tab(TabLocation location, bool allow_scripts_to_close)
{
    // NB: With the focus already in the selected tab's address field, its focus ring moves to the new tab's field as it
    //     is, rather than fading in again.
    auto focus_ring_transition = focus_is_in_location_edit_of(*this) ? Tab::FocusRingTransition::Immediate : Tab::FocusRingTransition::FadeIn;
    if (location.kind() == TabLocation::Kind::End && m_current_tab)
        location = TabLocation::related_to(m_current_tab->logical_tab_id());
    auto& tab = create_new_tab(Web::HTML::ActivateTab::Yes, location);
    if (allow_scripts_to_close)
        tab.view().allow_scripts_to_close();
    auto const& configured = Application::settings().new_tab_page_url();
    if (configured == WebView::Settings::default_new_tab_page_url())
        tab.view().load_new_tab_page();
    else
        tab.navigate(configured);
    tab.set_url_is_hidden(true);
    if (Application::settings().tab_settings().focus_page_on_new_tab)
        tab.view().setFocus(Qt::OtherFocusReason);
    else
        tab.focus_location_editor(focus_ring_transition);
}

void BrowserWindow::duplicate_tab(Tab& source_tab, Web::HTML::ActivateTab activate_tab, Optional<i32> history_step)
{
    if (hibernation_tab_is_blocked(source_tab.logical_tab_id()))
        return;
    // A tab that hasn't loaded keeps its history in the session store.
    Optional<WebView::SessionHistorySnapshot> history;
    if (source_tab.is_loaded() && !source_tab.view().deferred_first_load().has_value())
        history = source_tab.view().session_history_snapshot();
    else if (auto session_tab_id = source_tab.session_tab_id(); session_tab_id.has_value())
        history = session().load_tab_history(*session_tab_id);
    auto fallback_url = source_tab.url();

    if (history.has_value() && history_step.has_value()) {
        auto step_index = history->used_steps.find_first_index(*history_step);
        if (!step_index.has_value())
            return;
        history->current_used_step_index = *step_index;

        auto top_level_entry = history->entries.last_matching([&](auto const& entry) { return entry.step <= *history_step; });
        if (top_level_entry.has_value())
            fallback_url = WebView::display_url_for_session_history_entry(*top_level_entry);
    }

    auto location = Application::settings().tab_settings().duplicate_tab_position == WebView::DuplicateTabPosition::Last
        ? TabLocation::end()
        : TabLocation::after_related_tab(source_tab.logical_tab_id());
    if (activate_tab == Web::HTML::ActivateTab::No && m_current_tab && fallback_url.scheme().is_one_of("http"sv, "https"sv, "file"sv)
        && Application::background_tab_loader().should_defer(*this)) {
        (void)try_create_deferred_tab(fallback_url, location, AK::move(history));
        return;
    }
    auto& duplicate = create_new_tab(activate_tab, location);
    duplicate.restore_native_session_history(AK::move(history), fallback_url);
}

void BrowserWindow::duplicate_tab_at(int index)
{
    if (auto* tab = tab_at(index)) {
        duplicate_tab(*tab);
        return;
    }

    auto id = tab_id_at_index(index);
    if (id.has_value() && hibernation_tab_is_blocked(*id))
        return;
    auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
    if (!record)
        return;

    auto source_url = record->url;
    Optional<WebView::SessionHistorySnapshot> history;
    if (!m_untracked_tab_ids.contains(record->id))
        history = m_session->load_tab_history(record->id);
    auto location = Application::settings().tab_settings().duplicate_tab_position == WebView::DuplicateTabPosition::Last
        ? TabLocation::end()
        : TabLocation::after_related_tab(record->id);
    auto& duplicate = create_new_tab(Web::HTML::ActivateTab::Yes, location);
    duplicate.restore_native_session_history(AK::move(history), source_url);
}

void BrowserWindow::open_history_entry_in_new_tab(Tab& source_tab, int delta, Web::HTML::ActivateTab activate_tab)
{
    if (hibernation_tab_is_blocked(source_tab.logical_tab_id()))
        return;
    if (auto step = source_tab.view().history_step_at_delta(delta); step.has_value())
        duplicate_tab(source_tab, activate_tab, *step);
}

void BrowserWindow::restore_tabs(Vector<RestoredSessionTab> const& tabs, i64 active_tab_index)
{
    if (tabs.is_empty())
        return;

    auto active_index = static_cast<size_t>(clamp<i64>(active_tab_index, 0, static_cast<i64>(tabs.size()) - 1));
    auto window_id = m_session_window_id.value_or(m_logical_window_id);
    if (window_id <= 0) {
        dbgln("Skipping session topology restore because the native window has no session identity");
        return;
    }

    auto& model = session().tab_model();
    if (model.child_count(window_id) != 0) {
        dbgln("Skipping session topology restore into a window that already has logical tab records");
        return;
    }

    WebView::TabModelSnapshot native_snapshot;
    native_snapshot.window_id = window_id;
    native_snapshot.selected_tab = tabs[active_index].tab_id;
    native_snapshot.active_tab = tabs[active_index].tab_id;
    native_snapshot.tabs.ensure_capacity(tabs.size());
    native_snapshot.root_children.ensure_capacity(tabs.size());

    Vector<WebView::LogicalTabIdentity> identities;
    identities.ensure_capacity(tabs.size());
    bool all_identities_available = true;
    for (auto const& restored : tabs) {
        auto title = history_entry_for_url(restored.url);
        WebView::TabModelRecord record {
            .id = restored.tab_id,
            .window_id = window_id,
            .title = title.has_value() && title->title.has_value() ? *title->title : restored.url.serialize(),
            .url = restored.url,
            .pinned = restored.pinned,
            .lifecycle = WebView::TabLifecycle::Dormant,
        };
        native_snapshot.tabs.append({ .record = AK::move(record) });
        native_snapshot.root_children.append(WebView::ModelItemId::tab(restored.tab_id));

        auto identity = session().logical_tab_identity(restored.tab_id);
        if (identity.is_error() || !identity.value().has_value()) {
            all_identities_available = false;
            dbgln("The native tab {} has no persisted incarnation; stack metadata will not be restored", restored.tab_id);
            continue;
        }
        identities.append(*identity.value());
    }

    Optional<WebView::TabModelSnapshot> topology_snapshot;
    Optional<WebView::TabModelStackSnapshotTiling> restored_tiling;
    bool stale_membership = false;
    bool protection_metadata_available = all_identities_available;
    if (all_identities_available && m_session_window_id.has_value()) {
        auto serialized = session().load_tab_model_stack_snapshot(*m_session_window_id);
        if (serialized.is_error()) {
            protection_metadata_available = false;
            dbgln("Unable to load saved stack metadata: {}", serialized.error());
        } else if (serialized.value().has_value()) {
            auto decoded = WebView::TabModelStackSnapshot::decode(serialized.value()->bytes_as_string_view());
            if (decoded.is_error() || decoded.value().window_id != window_id) {
                protection_metadata_available = false;
                dbgln("Saved stack metadata is malformed or belongs to another native window");
            } else {
                auto stack_snapshot = decoded.release_value();
                if (stack_snapshot.ordered_tab_ids().is_error()) {
                    protection_metadata_available = false;
                    dbgln("Saved stack tree is incomplete");
                } else if (!stack_membership_matches(stack_snapshot, identities)) {
                    // A stale tree must neither replace newer tabs nor disable all future saves.
                    // Start from the native window and write its validated model after insertion.
                    stale_membership = true;
                } else {
                    // An order-only difference is safe. sync_session_tab_order aligns the hosts.
                    normalize_root_pinned_tab_order(stack_snapshot, tabs);
                    if (stack_snapshot.tiling.has_value() && stack_snapshot.tiling->focused_tab != tabs[active_index].tab_id)
                        stack_snapshot.tiling.clear();

                // Stack IDs are model-global even though their persisted DTO is scoped to one window.
                // Remap only collisions with stacks already restored in this process.
                HashMap<i64, bool> saved_stack_ids;
                for (auto const& stack : stack_snapshot.stacks)
                    saved_stack_ids.set(stack.id.value, true);
                HashMap<i64, WebView::StackId> remapped_stack_ids;
                i64 replacement_candidate = 1;
                bool stack_ids_remapped = true;
                for (auto const& stack : stack_snapshot.stacks) {
                    if (!model.stack(stack.id))
                        continue;
                    while (model.stack({ replacement_candidate })
                        || saved_stack_ids.contains(replacement_candidate)
                        || remapped_stack_ids.contains(replacement_candidate)) {
                        if (replacement_candidate == NumericLimits<i64>::max()) {
                            stack_ids_remapped = false;
                            break;
                        }
                        ++replacement_candidate;
                    }
                    if (!stack_ids_remapped)
                        break;
                    remapped_stack_ids.set(stack.id.value, WebView::StackId { replacement_candidate });
                    if (replacement_candidate == NumericLimits<i64>::max()) {
                        stack_ids_remapped = false;
                        break;
                    }
                    ++replacement_candidate;
                }

                if (stack_ids_remapped) {
                    auto remap_stack_id = [&](WebView::StackId id) {
                        auto it = remapped_stack_ids.find(id.value);
                        return it == remapped_stack_ids.end() ? id : it->value;
                    };
                    for (auto& item : stack_snapshot.root_children) {
                        if (item.kind == WebView::ModelItemId::Kind::Stack)
                            item.value = remap_stack_id({ item.value }).value;
                    }
                    for (auto& stack : stack_snapshot.stacks) {
                        stack.id = remap_stack_id(stack.id);
                        if (stack.parent_stack.has_value())
                            stack.parent_stack = remap_stack_id(*stack.parent_stack);
                        for (auto& child : stack.children) {
                            if (child.kind == WebView::ModelItemId::Kind::Stack)
                                child.value = remap_stack_id({ child.value }).value;
                        }
                    }
                    for (auto& tab : stack_snapshot.tabs) {
                        if (tab.parent_stack.has_value())
                            tab.parent_stack = remap_stack_id(*tab.parent_stack);
                    }
                    auto applied = stack_snapshot.apply_to(native_snapshot, identities);
                    if (applied.is_error()) {
                        protection_metadata_available = false;
                        dbgln("Saved stack metadata does not match the native tab identities or order");
                    } else {
                        topology_snapshot = applied.release_value();
                            restored_tiling = stack_snapshot.tiling;
                    }
                    if (!stack_ids_remapped)
                        protection_metadata_available = false;
                }
                }
            }
        }
    } else if (all_identities_available) {
        protection_metadata_available = false;
    }
    m_stack_protection_metadata_available = protection_metadata_available;

    auto make_tree = [](WebView::TabModelSnapshot const& snapshot) -> ErrorOr<Vector<Variant<WebView::TabModelStack, WebView::TabModelRecord>>> {
        HashMap<i64, WebView::TabModelSnapshotStack const*> stacks_by_id;
        HashMap<SessionTabId, WebView::TabModelSnapshotTab const*> tabs_by_id;
        for (auto const& stack : snapshot.stacks)
            stacks_by_id.set(stack.stack.id.value, &stack);
        for (auto const& tab : snapshot.tabs)
            tabs_by_id.set(tab.record.id, &tab);

        Vector<Variant<WebView::TabModelStack, WebView::TabModelRecord>> tree;
        tree.ensure_capacity(snapshot.stacks.size() + snapshot.tabs.size());
        Vector<WebView::ModelItemId> pending;
        for (auto it = snapshot.root_children.rbegin(); it != snapshot.root_children.rend(); ++it)
            pending.append(*it);
        while (!pending.is_empty()) {
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Stack) {
                auto stack = stacks_by_id.find(item.value);
                if (stack == stacks_by_id.end())
                    return Error::from_string_literal("Stack snapshot references a missing stack");
                auto record = stack->value->stack;
                record.descendant_count = 0;
                tree.append(Variant<WebView::TabModelStack, WebView::TabModelRecord> { AK::move(record) });
                for (auto it = stack->value->children.rbegin(); it != stack->value->children.rend(); ++it)
                    pending.append(*it);
                continue;
            }
            auto tab = tabs_by_id.find(item.value);
            if (tab == tabs_by_id.end())
                return Error::from_string_literal("Stack snapshot references a missing native tab");
            tree.append(Variant<WebView::TabModelStack, WebView::TabModelRecord> { tab->value->record });
        }
        if (tree.size() != snapshot.stacks.size() + snapshot.tabs.size())
            return Error::from_string_literal("Stack snapshot does not describe every native tab and stack");
        return tree;
    };

    auto const& chosen_snapshot = topology_snapshot.has_value() ? topology_snapshot.value() : native_snapshot;
    auto tree = make_tree(chosen_snapshot);
    if (tree.is_error()) {
        dbgln("Unable to build native tab topology: {}", tree.error());
        return;
    }
    auto inserted = model.insert_tree(tree.release_value());
    if (inserted.is_error() && topology_snapshot.has_value()) {
        m_stack_protection_metadata_available = false;
        dbgln("Unable to restore saved stack metadata; restoring native tabs flat: {}", inserted.error());
        tree = make_tree(native_snapshot);
        if (tree.is_error()) {
            dbgln("Unable to build flat native tab topology: {}", tree.error());
            return;
        }
        inserted = model.insert_tree(tree.release_value());
    }
    if (inserted.is_error()) {
        dbgln("Unable to restore native session tabs into the tab model: {}", inserted.error());
        return;
    }
    if (auto result = model.restore_window_state(window_id, tabs[active_index].tab_id, tabs[active_index].tab_id); result.is_error())
        dbgln("Unable to restore the active native tab: {}", result.error());
    if (topology_snapshot.has_value()) {
        for (auto const& stack : topology_snapshot->stacks) {
            if (auto result = model.restore_stack_last_active(stack.stack.id, stack.stack.last_active_tab); result.is_error())
                dbgln("Unable to restore the preferred tab for stack {}: {}", stack.stack.id.value, result.error());
        }
    }

    create_restored_tab(tabs[active_index], 0, false);
    auto lazy_restore = Application::settings().startup_settings().lazy_restore_tabs;
    HashMap<WebView::SessionTabId, bool> tiled_tab_ids;
    Vector<WebView::SessionTabId> tiled_tab_order;
    if (restored_tiling.has_value()) {
        for (auto const& node : restored_tiling->nodes) {
            if (node.tab.has_value()) {
                tiled_tab_ids.set(node.tab.value(), true);
                tiled_tab_order.append(node.tab.value());
            }
        }
    }
    {
        auto insertion_batch = m_tabs_container->defer_expensive_tab_insert_updates();
        for (size_t i = 0; i < tabs.size(); ++i) {
            if (i == active_index)
                continue;
            // Lazy restore keeps every background page, including pinned pages, as a native DeferredTab.
            // With lazy restore off, build the same safe placeholder topology first and then dispatch actual loads
            // through the four-slot queue so a large saved session does not monopolize startup.
            create_restored_tab(tabs[i], static_cast<int>(i), true);
            if (!lazy_restore && !tiled_tab_ids.contains(tabs[i].tab_id))
                m_background_restore_queue.append(tabs[i].tab_id);
        }
        sync_session_tab_order();
    }
    if (restored_tiling.has_value()) {
        bool materialized_all = true;
        for (auto tab_id : tiled_tab_order) {
            if (tab_id == tabs[active_index].tab_id)
                continue;
            if (!try_materialize_tab(tab_id)) {
                materialized_all = false;
                break;
            }
        }
        bool restored = materialized_all && m_tabs_container->restore_tile_layout(restored_tiling.value());
        if (!restored) {
            dbgln("Saved split layout could not be restored; keeping tabs in the native stack");
            for (auto tab_id : tiled_tab_order) {
                if (!lazy_restore && tab_id != tabs[active_index].tab_id && !m_background_restore_queue.contains_slow(tab_id))
                    m_background_restore_queue.append(tab_id);
            }
        }
    }
    if (stale_membership && m_stack_protection_metadata_available)
        persist_tab_model_snapshot();
    if (!m_background_restore_queue.is_empty())
        schedule_background_restore_batch();
}

void BrowserWindow::schedule_background_restore_batch()
{
    if (m_background_restore_batch_callback_pending)
        return;
    m_background_restore_batch_callback_pending = true;
    QTimer::singleShot(0, this, [this] {
        m_background_restore_batch_callback_pending = false;
        materialize_next_background_restore_batch();
    });
}

void BrowserWindow::materialize_next_background_restore_batch()
{
    constexpr size_t maximum_in_flight_restores = 4;
    while (m_background_restore_in_flight.size() < maximum_in_flight_restores
        && m_background_restore_queue_cursor < m_background_restore_queue.size()) {
        auto tab_id = m_background_restore_queue[m_background_restore_queue_cursor++];
        auto* tab = tab_host_for_id(tab_id);
        if (!tab || tab->is_loaded())
            continue;
        // Explicit lazy restore already bypasses this queue. Never schedule the
        // remaining placeholders later just because capacity becomes available.
        if (Application::background_tab_loader().should_defer(*this)) {
            m_background_restore_queue_cursor = m_background_restore_queue.size();
            break;
        }

        m_background_restore_in_flight.set(tab_id, QPointer<Tab>(tab));
        QObject::connect(tab, &Tab::loaded, this, [this, tab_id] {
            // Tab::loaded is emitted just before ensure_loaded() dispatches native history restore.
            // Defer evaluation until that synchronous call stack has returned.
            QTimer::singleShot(0, this, [this, tab_id] {
                m_background_restore_phase_ready.set(tab_id, true);
                evaluate_background_restore_slot(tab_id);
            }); }, Qt::SingleShotConnection);
        QObject::connect(tab, &Tab::loading_changed, this, [this, tab_id] {
            evaluate_background_restore_slot(tab_id);
        });
        QObject::connect(tab, &QObject::destroyed, this, [this, tab_id] {
            finish_background_restore_slot(tab_id);
        });

        auto* materialized_tab = try_materialize_tab(tab_id);
        if (!materialized_tab) {
            finish_background_restore_slot(tab_id);
            continue;
        }
        if (materialized_tab->is_loaded())
            m_background_restore_phase_ready.set(tab_id, true);
        evaluate_background_restore_slot(tab_id);
    }

    if (m_background_restore_queue_cursor >= m_background_restore_queue.size()) {
        m_background_restore_queue.clear();
        m_background_restore_queue_cursor = 0;
    } else if (!m_background_restore_in_flight.is_empty()) {
        schedule_background_restore_slot_poll();
    }
}

void BrowserWindow::evaluate_background_restore_slot(WebView::SessionTabId tab_id)
{
    auto it = m_background_restore_in_flight.find(tab_id);
    if (it == m_background_restore_in_flight.end())
        return;
    auto* tab = it->value.data();
    if (!tab) {
        finish_background_restore_slot(tab_id);
        return;
    }
    if (!m_background_restore_phase_ready.contains(tab_id))
        return;
    if (!tab->is_loaded())
        return;

    auto const* record = session().tab_model().tab(tab_id);
    if ((record && record->lifecycle == WebView::TabLifecycle::Failed)
        || tab->view().tab_restore_disposition() == WebView::TabRestoreDisposition::FailedClosed) {
        finish_background_restore_slot(tab_id);
        return;
    }

    bool page_left_initial_blank = tab->url() != URL::about_blank();
    if (tab->is_loading()) {
        if (page_left_initial_blank)
            m_background_restore_load_started.set(tab_id, true);
        return;
    }

    // Do not count the initial about:blank host as completion while a nonblank saved URL is still pending.
    bool restored_blank_target = record && record->url == URL::about_blank();
    if (m_background_restore_load_started.contains(tab_id) || page_left_initial_blank || restored_blank_target)
        finish_background_restore_slot(tab_id);
}

void BrowserWindow::finish_background_restore_slot(WebView::SessionTabId tab_id)
{
    m_background_restore_in_flight.remove(tab_id);
    m_background_restore_phase_ready.remove(tab_id);
    m_background_restore_load_started.remove(tab_id);
    if (m_background_restore_queue_cursor < m_background_restore_queue.size())
        schedule_background_restore_batch();
}

void BrowserWindow::schedule_background_restore_slot_poll()
{
    if (m_background_restore_poll_pending)
        return;
    m_background_restore_poll_pending = true;
    QTimer::singleShot(500, this, [this] { poll_background_restore_slots(); });
}

void BrowserWindow::poll_background_restore_slots()
{
    m_background_restore_poll_pending = false;
    Vector<WebView::SessionTabId> tracked_tab_ids;
    tracked_tab_ids.ensure_capacity(m_background_restore_in_flight.size());
    for (auto const& entry : m_background_restore_in_flight)
        tracked_tab_ids.append(entry.key);
    for (auto tab_id : tracked_tab_ids)
        evaluate_background_restore_slot(tab_id);
    if (m_background_restore_queue_cursor < m_background_restore_queue.size()
        && !m_background_restore_in_flight.is_empty())
        schedule_background_restore_slot_poll();
    if (m_background_restore_queue_cursor < m_background_restore_queue.size())
        schedule_background_restore_batch();
}

void BrowserWindow::open_bookmark_folder_as_stack(String const& folder_id, BookmarkStackPlan::OpenMode mode)
{
    auto result = import_bookmark_folder_as_stack(folder_id, mode);
    if (result.is_error()) {
        dbgln("Unable to import bookmark folder as a stack: {}", result.error());
        statusBar()->showMessage(ui_formatted("Unable to open bookmark folder as a stack: {}", result.error()), 10000);
    }
}

ErrorOr<void> BrowserWindow::open_bookmark_folder_as_stack_from_dashboard(WebView::LogicalTabIdentity const& expected_owner, String const& folder_id, bool foreground)
{
    if (!expected_owner.is_valid())
        return Error::from_string_literal("The requesting dashboard has no valid logical tab identity");

    auto const* record = session().tab_model().tab(expected_owner.tab_id);
    if (!record || record->window_id != m_logical_window_id)
        return Error::from_string_literal("The requesting dashboard tab is no longer in this window");
    auto persisted_identity = session().logical_tab_identity(expected_owner.tab_id);
    if (persisted_identity.is_error())
        return persisted_identity.release_error();
    if (!persisted_identity.value().has_value() || *persisted_identity.value() != expected_owner)
        return Error::from_string_literal("The requesting dashboard tab identity is stale");

    auto index = m_tabs_container->index_of(expected_owner.tab_id);
    if (!index.has_value() || tab_id_at_index(*index) != expected_owner.tab_id)
        return Error::from_string_literal("The requesting dashboard tab is no longer hosted by this window");

    return import_bookmark_folder_as_stack(folder_id, foreground ? BookmarkStackPlan::OpenMode::Foreground : BookmarkStackPlan::OpenMode::Background);
}

ErrorOr<void> BrowserWindow::import_bookmark_folder_as_stack(String const& folder_id, BookmarkStackPlan::OpenMode mode)
{
    auto folder = Application::bookmark_store().find_item_by_id(folder_id);
    if (!folder.has_value() || !folder->is_folder())
        return Error::from_string_literal("This bookmark folder is no longer available");
    if (!session_window_id().has_value())
        return Error::from_string_literal("This window cannot import bookmark folders into its session");

    // The importer validates the saved topology against the live model, so publish any coalesced write first.
    flush_tab_model_snapshot();
    auto import_mode = mode == BookmarkStackPlan::OpenMode::Foreground
        ? BookmarkStackPlan::OpenMode::Foreground
        : BookmarkStackPlan::OpenMode::Background;
    auto result = TRY(BookmarkStackImport::import_folder(session().tab_model(), session(), m_logical_window_id, folder->folder(), import_mode, {}, use_open_clank_stack_colors()));
    // The native TabWidget owns every tab page, including background imports. The model/store commit above is
    // authoritative; add lightweight deferred widgets only after that transaction succeeds. Batch only the per-widget
    // chrome work; every native tab widget still exists before the import returns.
    if (result.created_tab_ids.is_empty()) {
        sync_session_tab_order();
    } else {
        auto insertion_batch = m_tabs_container->defer_expensive_tab_insert_updates();
        for (auto tab_id : result.created_tab_ids) {
            if (!tab_host_for_id(tab_id))
                (void)materialize_tab(tab_id);
        }
        sync_session_tab_order();
    }
    if (result.skipped_invalid_urls > 0)
        statusBar()->showMessage(qformatted("Created bookmark stack; skipped {} unsupported or invalid URLs", result.skipped_invalid_urls), 8000);
    else if (result.created_tab_ids.is_empty())
        statusBar()->showMessage(QObject::tr("Created an empty bookmark stack"), 5000);

    if (mode != BookmarkStackPlan::OpenMode::Foreground || !result.activation_candidate.has_value()) {
        return {};
    }

    auto candidate = result.activation_candidate.value();
    auto const* record = m_session->tab_model().tab(candidate);
    if (!record || record->window_id != m_logical_window_id) {
        statusBar()->showMessage(QObject::tr("The bookmark stack was created, but its foreground page is unavailable"), 10000);
        return {};
    }
    auto index = m_tabs_container->index_of(candidate);
    if (!index.has_value()) {
        statusBar()->showMessage(QObject::tr("The bookmark stack was created, but its foreground page is not in this window"), 10000);
        return {};
    }
    auto* tab = try_materialize_tab(candidate);
    if (!tab) {
        statusBar()->showMessage(QObject::tr("The bookmark stack was created, but its foreground tab could not be opened safely"), 8000);
        return {};
    }
    set_current_tab(tab);
    return {};
}

SessionStore& BrowserWindow::session() const
{
    return Application::session_store(m_is_private);
}

Optional<WebView::HistoryEntry> BrowserWindow::history_entry_for_url(URL::URL const& url) const
{
    if (m_is_private == WebView::IsPrivate::Yes)
        return {};
    return Application::history_store().entry_for_url(url);
}

// A tab that hasn't loaded shows the favicon that browsing history has for its page, or else the one that the pages of
// its origin most likely share, as the user often opens pages of a site that they haven't visited yet.
QIcon BrowserWindow::favicon_for_unloaded_tab(URL::URL const& url, Optional<WebView::HistoryEntry> const& entry) const
{
    if (m_is_private == WebView::IsPrivate::Yes)
        return {};
    auto favicon_png = entry.has_value() ? entry->favicon_png : Optional<ByteBuffer> {};
    if (!favicon_png.has_value())
        favicon_png = Application::history_store().favicon_for_origin(url);
    if (!favicon_png.has_value())
        return {};
    return favicon_from_png(favicon_png->bytes(), TAB_ICON_SIZE);
}

Tab& BrowserWindow::create_restored_tab(RestoredSessionTab const& restored, int index, bool defer)
{
    auto const* model_record = session().tab_model().tab(restored.tab_id);
    if (defer) {
        // Until the tab loads, it shows what browsing history knows about its page.
        auto entry = history_entry_for_url(restored.url);
        auto restored_title = model_record ? qstring_from_ak_string(model_record->title) : qstring_from_ak_string(restored.url.serialize());
        DeferredTab deferred_tab {
            .session_tab_id = restored.tab_id,
            .url = restored.url,
            .title = entry.has_value() && entry->title.has_value() ? qstring_from_ak_string(*entry->title) : restored_title,
            .favicon = favicon_for_unloaded_tab(restored.url, entry),
            .history = {},
            .discarded_tab_state_id = {},
            .first_load = {},
        };
        auto* tab = new Tab(this, AK::move(deferred_tab));
        tab->set_pinned(restored.pinned);
        tab->set_display_title_override(model_record ? model_record->display_title_override : Optional<String> {});
        m_tabs_container->insert_tab(index, tab, tab->title());
        initialize_tab(tab);
        tab_title_changed(m_tabs_container->index_of(tab), tab->title());
        return *tab;
    }

    VERIFY(begin_tab_host_materialization(restored.tab_id));
    auto* tab = new Tab(this, {}, restored.tab_id);
    tab->set_pinned(restored.pinned);
    tab->set_display_title_override(model_record ? model_record->display_title_override : Optional<String> {});

    m_tabs_container->insert_tab(index, tab, QObject::tr("New Tab"));
    initialize_tab(tab);
    if (!m_current_tab)
        set_current_tab(tab);

    auto history = session().load_tab_history(restored.tab_id);
    tab->restore_native_session_history(AK::move(history), restored.url);
    return *tab;
}

Tab& BrowserWindow::create_new_tab(Web::HTML::ActivateTab activate_tab, Optional<u64> hub_view_id, TabLocation location)
{
    cancel_window_close_preflight();
    if (!hub_view_id.has_value())
        return create_new_tab(activate_tab, location);

    auto placement = resolve_tab_insertion_placement(location, activate_tab);
    auto logical_id = create_logical_tab_record(URL::about_blank(), "New Tab"_string, false, activate_tab == Web::HTML::ActivateTab::Yes, {}, nullptr, placement.parent_stack);
    VERIFY(logical_id.has_value());
    complete_tab_insertion_placement(placement, *logical_id);
    auto siblings = session().tab_model().children(m_logical_window_id, placement.parent_stack);
    auto insertion_sibling_index = min(placement.sibling_index, siblings.size() - 1);
    if (auto result = session().tab_model().reorder(WebView::ModelItemId::tab(*logical_id), insertion_sibling_index); result.is_error())
        dbgln("Unable to place a newly opened tab beside its source: {}", result.error());
    auto insertion_index = flat_model_index(*logical_id).value_or(static_cast<size_t>(tab_count()));
    VERIFY(begin_tab_host_materialization(*logical_id));
    auto* tab = new Tab(this, hub_view_id, *logical_id);
    tab->set_logical_tab_id(*logical_id);
    tab->set_pinned(false);
    m_tabs_container->insert_tab(static_cast<int>(insertion_index), tab, QObject::tr("New Tab"));
    initialize_tab(tab);
    if (m_current_tab == nullptr || activate_tab == Web::HTML::ActivateTab::Yes) {
        set_current_tab(tab);
        if (activate_tab == Web::HTML::ActivateTab::Yes && Application::settings().tab_settings().focus_page_on_new_tab)
            tab->view().setFocus(Qt::OtherFocusReason);
    } else if (activate_tab == Web::HTML::ActivateTab::No) {
        tab->mark_unread();
    }
    if (placement.created_stack.has_value())
        maybe_open_stack_name_editor(placement.created_stack.value(), m_current_tab == tab);
    if (placement.source_tab.has_value()) {
        m_opener_by_tab.set(*logical_id, placement.source_tab.value());
        if (activate_tab == Web::HTML::ActivateTab::No && location.kind() == TabLocation::Kind::RelatedTab)
            m_background_tabs_from_related_tab.ensure(placement.source_tab.value()).append(*logical_id);
    }
    update_audio_policy();
    sync_session_tab_order();
    return *tab;
}

FullscreenMode& BrowserWindow::fullscreen_mode()
{
    return *m_fullscreen_mode;
}

// NB: Only the current tab can have the pointer locked, as the others have no focus.
Optional<QString> BrowserWindow::pointer_lock_host() const
{
    if (!m_current_tab)
        return {};
    return m_current_tab->view().pointer_lock_host();
}

void BrowserWindow::did_change_pointer_lock(Tab& tab)
{
    if (&tab == m_current_tab)
        update_pointer_lock_toast();
}

// NB: The user is told which site has control of the pointer, and how to take it back, as the cursor disappears.
void BrowserWindow::update_pointer_lock_toast()
{
    auto host = pointer_lock_host();
    // NB: A locked pointer has no cursor to click the toast with, so its wheel turns go to the page under the toast.
    m_toast->setAttribute(Qt::WA_TransparentForMouseEvents, host.has_value());
    if (fullscreen_mode().is_api_fullscreen()) {
        fullscreen_mode().update_toast_notice();
        if (host.has_value())
            m_toast->animate_show();
        return;
    }
    if (host.has_value()) {
        m_toast->set_notice(*host, ExclusiveAccessToast::Notice::PointerLock);
        m_toast->animate_show(&m_current_tab->view());
    } else if (m_toast->notice() == ExclusiveAccessToast::Notice::PointerLock) {
        m_toast->hide();
    }
}

bool BrowserWindow::uses_client_side_decorations()
{
    return !uses_macos_titlebar() && Application::settings().config_variable_as_bool(WebView::ConfigVariableID::UseClientSideWindowDecorations);
}

bool BrowserWindow::has_chrome_in_titlebar()
{
    return uses_macos_titlebar() || uses_client_side_decorations();
}

Tab& BrowserWindow::create_new_tab(Web::HTML::ActivateTab activate_tab, TabLocation location, Optional<SessionStore::ReopenedTab> reopened)
{
    cancel_window_close_preflight();
    auto placement = resolve_tab_insertion_placement(location, activate_tab);
    auto logical_id = create_logical_tab_record(reopened.has_value() ? reopened->active_url : URL::about_blank(), "New Tab"_string, false, activate_tab == Web::HTML::ActivateTab::Yes, {}, nullptr, placement.parent_stack, AK::move(reopened));
    VERIFY(logical_id.has_value());
    complete_tab_insertion_placement(placement, *logical_id);
    auto siblings = session().tab_model().children(m_logical_window_id, placement.parent_stack);
    auto insertion_sibling_index = min(placement.sibling_index, siblings.size() - 1);
    if (auto result = session().tab_model().reorder(WebView::ModelItemId::tab(*logical_id), insertion_sibling_index); result.is_error())
        dbgln("Unable to place a newly opened tab beside its source: {}", result.error());
    auto insertion_index = flat_model_index(*logical_id).value_or(static_cast<size_t>(tab_count()));
    VERIFY(begin_tab_host_materialization(*logical_id));
    auto* tab = new Tab(this, {}, *logical_id);
    tab->set_logical_tab_id(*logical_id);
    tab->set_pinned(false);
    m_tabs_container->insert_tab(static_cast<int>(insertion_index), tab, QObject::tr("New Tab"));
    initialize_tab(tab);

    if (placement.source_tab.has_value()) {
        m_opener_by_tab.set(*logical_id, placement.source_tab.value());
        if (activate_tab == Web::HTML::ActivateTab::No && location.kind() == TabLocation::Kind::RelatedTab)
            m_background_tabs_from_related_tab.ensure(placement.source_tab.value()).append(*logical_id);
    }

    if (activate_tab == Web::HTML::ActivateTab::Yes) {
        set_current_tab(tab);
        if (Application::settings().tab_settings().focus_page_on_new_tab)
            tab->view().setFocus(Qt::OtherFocusReason);
    } else {
        tab->mark_unread();
        if (location.kind() == TabLocation::Kind::AfterCurrentTab)
            m_background_tabs_from_current_tab.append(tab);
    }
    if (placement.created_stack.has_value())
        maybe_open_stack_name_editor(placement.created_stack.value(), m_current_tab == tab);
    update_audio_policy();
    sync_session_tab_order();
    return *tab;
}

Tab& BrowserWindow::create_deferred_tab(Variant<URL::URL, TabNavigation> first_load, TabLocation location)
{
    auto* tab = try_create_deferred_tab(AK::move(first_load), location);
    VERIFY(tab);
    return *tab;
}

Tab* BrowserWindow::try_create_deferred_tab(Variant<URL::URL, TabNavigation> first_load, TabLocation location, Optional<WebView::SessionHistorySnapshot> history)
{
    // NB: The first tab of a window becomes its current tab, which loads at once.
    if (!m_current_tab) {
        auto* tab = try_create_new_tab(Web::HTML::ActivateTab::Yes, location);
        if (!tab)
            return nullptr;
        first_load.visit(
            [&](URL::URL const& url) { tab->navigate(url); },
            [&](TabNavigation& navigation) { tab->view().load(AK::move(navigation)); });
        return tab;
    }

    cancel_window_close_preflight();

    auto url = first_load.visit(
        [](URL::URL const& url) { return url; },
        [](TabNavigation const& navigation) { return navigation.descriptor.url; });

    // Until the tab loads, it shows what browsing history knows about its page.
    auto entry = history_entry_for_url(url);
    auto placement = resolve_tab_insertion_placement(location, Web::HTML::ActivateTab::No);
    auto id = create_logical_tab_record(url, url.serialize(), false, false, {}, nullptr, placement.parent_stack);
    if (!id.has_value())
        return nullptr;
    complete_tab_insertion_placement(placement, *id);
    auto const& siblings = session().tab_model().children(m_logical_window_id, placement.parent_stack);
    MUST(session().tab_model().reorder(WebView::ModelItemId::tab(*id), min(placement.sibling_index, siblings.size() - 1)));
    DeferredTab deferred_tab {
        .session_tab_id = *id,
        .url = url,
        .title = entry.has_value() && entry->title.has_value() ? qstring_from_ak_string(*entry->title) : qstring_from_ak_string(url.serialize()),
        .favicon = favicon_for_unloaded_tab(url, entry),
        .history = {},
        .discarded_tab_state_id = {},
        .first_load = AK::move(first_load),
    };
    if (history.has_value()) {
        // A background history jump restores the chosen step, including after restart.
        session().update_tab_state({ .tab_id = *id, .history = AK::move(history), .url = url });
        deferred_tab.first_load = Empty {};
    }
    auto& tab = *new Tab(this, AK::move(deferred_tab));
    m_logical_id_by_tab.set(&tab, *id);
    tab.set_logical_tab_id(*id);
    m_tabs_container->insert_tab(static_cast<int>(flat_model_index(*id).value_or(tab_count())), &tab, tab.title());
    initialize_tab(&tab);
    if (placement.source_tab.has_value())
        m_opener_by_tab.set(*id, *placement.source_tab);
    if (location.kind() == TabLocation::Kind::AfterCurrentTab)
        m_background_tabs_from_current_tab.append(&tab);
    if (placement.source_tab.has_value() && location.kind() == TabLocation::Kind::RelatedTab)
        m_background_tabs_from_related_tab.ensure(*placement.source_tab).append(*id);
    if (placement.created_stack.has_value())
        maybe_open_stack_name_editor(*placement.created_stack, false);
    sync_session_tab_order();
    tab_title_changed(m_tabs_container->index_of(&tab), tab.title());
    tab_favicon_changed(m_tabs_container->index_of(&tab), tab.favicon());
    return &tab;
}

void BrowserWindow::initialize_tab(Tab* tab)
{
    // NB: A tab that had no view, such as a discarded one, has one once it loads.
    QObject::connect(tab, &Tab::loaded, this, [this] {
        // A queued background tab can load during a download prompt. Its page hasn't agreed to close.
        cancel_window_close_preflight();
        report_window_to_hub();
    });

    auto session_tab_id = tab->session_tab_id();
    VERIFY(session_tab_id.has_value());
    auto tab_id = *session_tab_id;
    tab->set_logical_tab_id(tab_id);
    auto const* record = session().tab_model().tab(tab_id);
    VERIFY(record && record->window_id == m_logical_window_id);
    tab->set_display_title_override(record->display_title_override);
    QObject::connect(tab, &QObject::destroyed, this, [this, tab, tab_id] {
        m_logical_id_by_tab.remove(tab);
        m_opener_by_tab.remove(tab_id);
        if (!tab_host_for_id(tab_id))
            m_tab_favicons.remove(tab_id);
        m_background_tabs_from_related_tab.remove(tab_id);
        m_recently_used_tab_ids.remove_all_matching([&](auto candidate) { return candidate == tab_id; });
        fullscreen_mode().tab_destroyed(tab);
        if (m_current_tab != tab)
            return;
        m_current_tab = nullptr;
        m_tabs_container->set_current_index(-1);
        (void)m_session->tab_model().restore_window_state(m_logical_window_id, {}, {});
        Application::the().update_actions_for_active_view();
    });
    QObject::connect(tab, &Tab::title_changed, this, &BrowserWindow::tab_title_changed);
    QObject::connect(tab, &Tab::favicon_changed, this, &BrowserWindow::tab_favicon_changed);
    QObject::connect(tab, &Tab::audio_state_changed, this, &BrowserWindow::tab_audio_state_changed);
    QObject::connect(tab, &Tab::capture_in_use_changed, this, [this] {
        m_tabs_container->tab_bar()->update_capture_indicators();
    });
    QObject::connect(tab, &Tab::loading_changed, this, [this] {
        m_tabs_container->update();
        m_tabs_container->tab_bar()->update_loading_ring_animation();
        for (auto* strip : m_tabs_container->tab_strip().visible_projection_views())
            strip->refresh_loading_activity();
        if (auto* popup = m_tabs_container->tab_strip().compact_stack_popup_strip())
            popup->refresh_loading_activity();
    });

    // Deferred hosts are initialized before insertion and do not emit favicon_changed
    // from their constructor. Seed the projection cache directly so restored and
    // hibernated tabs keep their last known icon while their pages stay asleep.
    if (!tab->tab_icon().isNull())
        m_tab_favicons.set(tab_id, tab->tab_icon());

    if (tab->is_loaded())
        initialize_tab_view(tab);
    else
        QObject::connect(tab, &Tab::loaded, this, [this, tab] { initialize_tab_view(tab); }, Qt::SingleShotConnection);

    initialize_tab_buttons(tab);
}

Optional<WebView::SessionTabId> BrowserWindow::create_logical_tab_record(URL::URL const& url, String title, bool pinned, bool active, Optional<WebView::SessionTabId> existing_id, Optional<WebView::SessionTabId>* persisted_id, Optional<WebView::StackId> parent_stack, Optional<SessionStore::ReopenedTab> reopened)
{
    Optional<WebView::SessionTabId> id = existing_id;
    if (!id.has_value()) {
        if (!m_session_window_id.has_value())
            return {};
        SessionStore::TabOpened opened {
            .window_id = m_session_window_id,
            .initial_url = url,
            .insertion_index = static_cast<i64>(tab_count()),
            .is_active = active ? SessionStore::IsActive::Yes : SessionStore::IsActive::No,
        };
        auto opened_id = session().tab_opened(AK::move(opened), AK::move(reopened));
        if (opened_id.is_error()) {
            dbgln("Unable to register the new tab with the session store: {}", opened_id.error());
            statusBar()->showMessage(QObject::tr("The tab could not be added to this window"), 8000);
            return {};
        }
        id = opened_id.release_value();
    }

    WebView::TabModelRecord record {
        .id = id.value(),
        .window_id = m_logical_window_id,
        .parent_stack = parent_stack,
        .title = AK::move(title),
        .url = url,
        .pinned = pinned,
    };
    if (auto result = session().tab_model().insert_tab(AK::move(record)); result.is_error()) {
        dbgln("Unable to add logical tab record: {}", result.error());
        if (!existing_id.has_value()) {
            SessionStore::TabClosed closed {
                .tab_id = id.value(),
                .closed_at = UnixDateTime::now(),
                .keep_for_reopening = SessionStore::KeepForReopening::No,
            };
            if (auto close_result = session().tab_closed(AK::move(closed)); close_result.is_error())
                dbgln("Unable to roll back the tab session row: {}", close_result.error());
        }
        return {};
    }
    if (!existing_id.has_value())
        persist_tab_model_snapshot();
    if (persisted_id)
        *persisted_id = id;
    return id;
}

void BrowserWindow::persist_tab_model_snapshot()
{
    // NB: The snapshot is the whole window topology, so writing it is O(tabs). Title changes, activation and stack
    //     edits arrive in bursts; coalesce them into one deferred write instead of stalling the UI for every event.
    if (m_tab_model_snapshot_flush_pending)
        return;
    m_tab_model_snapshot_flush_pending = true;
    QTimer::singleShot(TAB_MODEL_SNAPSHOT_COALESCE_INTERVAL_MS, this, [this] {
        flush_tab_model_snapshot();
    });
}

static ErrorOr<String> encode_stack_snapshot_for_window(SessionStore& store, SessionWindowId window_id, Optional<WebView::TabModelStackSnapshotTiling> tiling = {})
{
    auto snapshot = TRY(WebView::TabModelSnapshot::capture(store.tab_model(), window_id));
    Vector<WebView::LogicalTabIdentity> identities;
    identities.ensure_capacity(snapshot.tabs.size());
    for (auto const& row : snapshot.tabs) {
        auto identity = TRY(store.logical_tab_identity(row.record.id));
        if (!identity.has_value())
            return Error::from_string_literal("A native session tab has no stable incarnation");
        identities.append(identity.release_value());
    }
    auto stack_snapshot = TRY(WebView::TabModelStackSnapshot::from_snapshot(snapshot, identities));
    stack_snapshot.tiling = AK::move(tiling);
    return stack_snapshot.encode();
}

struct StackSnapshotMoveResult {
    Vector<WebView::SessionTabId> moved_tab_ids;
};

static ErrorOr<StackSnapshotMoveResult> move_root_item_in_stack_snapshots(WebView::TabModelStackSnapshot& source, WebView::TabModelStackSnapshot& target, WebView::ModelItemId root_item, size_t target_root_index)
{
    if (source.window_id <= 0 || target.window_id <= 0 || source.window_id == target.window_id)
        return Error::from_string_literal("Stack transfer requires distinct saved windows");

    auto root_position = source.root_children.find_first_index(root_item);
    if (!root_position.has_value() || target_root_index > target.root_children.size())
        return Error::from_string_literal("The root item is no longer present in the source snapshot");

    HashMap<i64, WebView::TabModelStackSnapshotStack const*> stacks_by_id;
    for (auto const& stack : source.stacks)
        stacks_by_id.set(stack.id.value, &stack);

    constexpr size_t maximum_transferred_items = 20'000;
    constexpr size_t maximum_stack_depth = 64;
    struct PendingItem {
        WebView::ModelItemId item;
        size_t depth { 0 };
    };
    Vector<PendingItem> pending { { root_item, 0 } };
    HashTable<WebView::StackId> moved_stack_ids;
    HashTable<WebView::SessionTabId> moved_tab_ids;
    while (!pending.is_empty()) {
        auto current = pending.take_last();
        if (pending.size() + moved_stack_ids.size() + moved_tab_ids.size() > maximum_transferred_items || current.depth > maximum_stack_depth)
            return Error::from_string_literal("The stack transfer exceeds the bounded subtree limit");
        if (current.item.kind == WebView::ModelItemId::Kind::Tab) {
            if (moved_tab_ids.set(current.item.value) != AK::HashSetResult::InsertedNewEntry)
                return Error::from_string_literal("The stack snapshot contains a duplicate tab");
            continue;
        }
        WebView::StackId stack_id { current.item.value };
        if (moved_stack_ids.set(stack_id) != AK::HashSetResult::InsertedNewEntry)
            return Error::from_string_literal("The stack snapshot contains a cycle or duplicate stack");
        auto stack = stacks_by_id.find(stack_id.value);
        if (stack == stacks_by_id.end())
            return Error::from_string_literal("The stack snapshot references a missing child stack");
        for (auto child : stack->value->children)
            pending.append({ child, current.depth + 1 });
    }

    StackSnapshotMoveResult result;
    auto source_order = TRY(source.ordered_tab_ids());
    for (auto tab_id : source_order) {
        if (moved_tab_ids.contains(tab_id))
            result.moved_tab_ids.append(tab_id);
    }
    if (result.moved_tab_ids.is_empty())
        return Error::from_string_literal("The root item has no transferable tabs");

    if (source.tiling.has_value()) {
        bool moves_visible_pane = false;
        for (auto const& node : source.tiling->nodes) {
            if (node.tab.has_value() && moved_tab_ids.contains(node.tab.value())) {
                moves_visible_pane = true;
                break;
            }
        }
        if (moves_visible_pane)
            source.tiling.clear();
    }

    source.root_children.remove(*root_position);
    target.root_children.insert(target_root_index, root_item);

    Vector<WebView::TabModelStackSnapshotTab> remaining_source_tabs;
    remaining_source_tabs.ensure_capacity(source.tabs.size() - result.moved_tab_ids.size());
    Vector<WebView::TabModelStackSnapshotTab> moved_tabs;
    moved_tabs.ensure_capacity(result.moved_tab_ids.size());
    for (auto& tab : source.tabs) {
        if (moved_tab_ids.contains(tab.identity.tab_id))
            moved_tabs.append(AK::move(tab));
        else
            remaining_source_tabs.append(AK::move(tab));
    }
    source.tabs = AK::move(remaining_source_tabs);
    target.tabs.extend(AK::move(moved_tabs));

    Vector<WebView::TabModelStackSnapshotStack> remaining_source_stacks;
    remaining_source_stacks.ensure_capacity(source.stacks.size() - moved_stack_ids.size());
    Vector<WebView::TabModelStackSnapshotStack> moved_stacks;
    moved_stacks.ensure_capacity(moved_stack_ids.size());
    for (auto& stack : source.stacks) {
        if (moved_stack_ids.contains(stack.id))
            moved_stacks.append(AK::move(stack));
        else
            remaining_source_stacks.append(AK::move(stack));
    }
    source.stacks = AK::move(remaining_source_stacks);
    target.stacks.extend(AK::move(moved_stacks));

    if (auto encoded = source.encode(); encoded.is_error())
        return encoded.release_error();
    if (auto encoded = target.encode(); encoded.is_error())
        return encoded.release_error();
    return result;
}

ErrorOr<void> BrowserWindow::flush_live_tab_model_snapshot()
{
    m_tab_model_snapshot_flush_pending = false;
    if (m_tab_model_snapshot_writes_closed || !m_stack_protection_metadata_available || !m_session_window_id.has_value() || !m_untracked_tab_ids.is_empty())
        return Error::from_string_literal("Stack metadata is unavailable for this window");
    auto snapshot = TRY(encode_stack_snapshot_for_window(session(), m_logical_window_id, m_tabs_container->tile_layout_snapshot()));
    return session().save_tab_model_stack_snapshot(*m_session_window_id, AK::move(snapshot));
}

void BrowserWindow::flush_tab_model_snapshot()
{
    if (!m_tab_model_snapshot_flush_pending)
        return;
    auto result = flush_live_tab_model_snapshot();
    if (result.is_error()) {
        dbgln("Unable to persist logical tab topology: {}", result.error());
        statusBar()->showMessage(ui_formatted("Unable to save tab stack changes: {}", result.error()), 8000);
    }
}

Optional<WebView::StackId> BrowserWindow::unused_stack_id() const
{
    auto const& model = m_session->tab_model();
    i64 candidate = 1;
    while (model.stack({ candidate })) {
        if (candidate == NumericLimits<i64>::max())
            return {};
        ++candidate;
    }
    return WebView::StackId { candidate };
}

void BrowserWindow::persist_stack_mutation()
{
    sync_session_tab_order();
    persist_tab_model_snapshot();
}

void BrowserWindow::reorder_tab_by_keyboard(WebView::ModelItemId item, int direction)
{
    if (direction != -1 && direction != 1)
        return;
    if (item.kind != WebView::ModelItemId::Kind::Tab)
        return;
    if (hibernation_tab_is_blocked(item.value))
        return;

    auto& model = m_session->tab_model();
    auto const* record = model.tab(item.value);
    if (!record || record->window_id != m_logical_window_id || record->pinned)
        return;

    auto siblings = model.children(m_logical_window_id, record->parent_stack);
    auto source_index = siblings.find_first_index(item);
    if (!source_index.has_value())
        return;
    if ((direction < 0 && source_index.value() == 0)
        || (direction > 0 && source_index.value() + 1 >= siblings.size()))
        return;

    auto target_index = direction < 0 ? source_index.value() - 1 : source_index.value() + 1;
    auto target = siblings[target_index];
    // Keyboard movement is one direct sibling step. It does not jump over a
    // stack header or a pinned tab, and never moves a leaf to another parent.
    if (target.kind != WebView::ModelItemId::Kind::Tab)
        return;
    auto const* target_record = model.tab(target.value);
    if (!target_record || target_record->window_id != m_logical_window_id || target_record->pinned)
        return;

    auto destination_index = target_index;
    auto reordered = model.reorder(item, destination_index);
    if (reordered.is_error()) {
        statusBar()->showMessage(ui_formatted("Unable to reorder the tab: {}", reordered.error()), 8000);
        return;
    }
    if (destination_index != source_index.value())
        persist_stack_mutation();
}

void BrowserWindow::handle_tab_stack_drop_intent(TabStackDragIntent::DropIntent const& intent)
{
    auto& model = m_session->tab_model();
    auto report_rejected = [&](StringView message) {
        statusBar()->showMessage(translated_ui_text(message), 5000);
    };
    if (intent.source_window != m_logical_window_id || intent.target_window != m_logical_window_id) {
        report_rejected("The drag target is no longer in this window"sv);
        return;
    }

    // The effective drag group is the tab strip's multi-selection in projection
    // order when it contains the source tab; otherwise the source alone.
    Vector<WebView::ModelItemId> group;
    if (intent.source.kind == WebView::ModelItemId::Kind::Tab) {
        auto selected_tab_ids = m_tabs_container->tab_strip().selected_tab_ids();
        bool selection_contains_source = false;
        for (auto selected_id : selected_tab_ids) {
            if (selected_id == intent.source.value) {
                selection_contains_source = true;
                break;
            }
        }
        if (!selected_tab_ids.is_empty() && selection_contains_source) {
            for (auto selected_id : selected_tab_ids)
                group.append(WebView::ModelItemId::tab(selected_id));
        }
    }
    if (group.is_empty())
        group.append(intent.source);

    if (intent.kind != TabStackDragIntent::DropKind::Append) {
        for (auto member : group) {
            if (member == intent.target) {
                report_rejected("A tab or stack cannot be moved onto itself"sv);
                return;
            }
        }
    }

    auto parent_of = [&](WebView::ModelItemId item) -> Optional<WebView::StackId> {
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto* record = model.tab(item.value);
            if (!record || record->window_id != m_logical_window_id)
                return {};
            return record->parent_stack;
        }
        if (item.kind == WebView::ModelItemId::Kind::Stack) {
            auto* stack = model.stack({ item.value });
            if (!stack || stack->window_id != m_logical_window_id)
                return {};
            return stack->parent_stack;
        }
        return {};
    };
    auto item_exists = [&](WebView::ModelItemId item) {
        if (item.value <= 0)
            return false;
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto* record = model.tab(item.value);
            return record && record->window_id == m_logical_window_id;
        }
        if (item.kind == WebView::ModelItemId::Kind::Stack) {
            auto* stack = model.stack({ item.value });
            return stack && stack->window_id == m_logical_window_id;
        }
        return false;
    };
    auto item_contains_fenced_tab = [&](WebView::ModelItemId item) {
        if (item.kind == WebView::ModelItemId::Kind::Tab)
            return hibernation_tab_is_blocked(item.value);
        if (item.kind != WebView::ModelItemId::Kind::Stack)
            return false;
        return any_of(live_tab_ids_in(WebView::StackId { item.value }), [&](auto id) { return hibernation_tab_is_blocked(id); });
    };
    if (item_contains_fenced_tab(intent.target) || any_of(group, [&](auto member) { return item_contains_fenced_tab(member); })) {
        report_rejected("A tab being safely released cannot be moved"sv);
        return;
    }
    auto item_has_pinned_leaf = [&](WebView::ModelItemId root) {
        Vector<WebView::ModelItemId> pending { root };
        while (!pending.is_empty()) {
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                auto* record = model.tab(item.value);
                if (record && record->window_id == m_logical_window_id && record->pinned)
                    return true;
                continue;
            }
            if (item.kind != WebView::ModelItemId::Kind::Stack)
                return true;
            auto* stack = model.stack({ item.value });
            if (!stack || stack->window_id != m_logical_window_id)
                return true;
            for (auto child : model.children(m_logical_window_id, stack->id))
                pending.append(child);
        }
        return false;
    };

    if (!item_exists(intent.target) || any_of(group, [&](auto member) { return !item_exists(member); })) {
        report_rejected("A tab or stack in the drag no longer exists"sv);
        return;
    }

    auto source_parent = parent_of(intent.source);
    auto target_parent = parent_of(intent.target);
    if (model.is_pinned(intent.source)) {
        if (intent.kind != TabStackDragIntent::DropKind::Reorder || source_parent != target_parent
            || !model.is_pinned(intent.target))
            return;
        auto siblings = model.children(m_logical_window_id, source_parent);
        auto source = siblings.find_first_index(intent.source);
        auto target = siblings.find_first_index(intent.target);
        if (!source.has_value() || !target.has_value())
            return;
        auto insertion = target.value() + (intent.side == TabStackDragIntent::Side::After ? 1 : 0);
        if (source.value() < insertion)
            --insertion;
        if (insertion == source.value())
            return;
        auto moved = model.reorder(intent.source, insertion);
        if (moved.is_error()) {
            report_rejected("The pinned tab order changed before the drop completed."sv);
            return;
        }
        persist_stack_mutation();
        return;
    }
    if (model.is_pinned(intent.target))
        return;
    // Defensive: a selection that spans parents cannot move as one group.
    if (group.size() > 1 && any_of(group, [&](auto member) { return parent_of(member) != source_parent; })) {
        group.clear();
        group.append(intent.source);
    }
    if (intent.kind == TabStackDragIntent::DropKind::Append) {
        auto current_children = model.children(m_logical_window_id, intent.destination_parent);
        if (current_children.size() != intent.destination_index) {
            report_rejected("The destination row changed before the drop completed"sv);
            return;
        }
        if (intent.destination_parent.has_value()) {
            auto parent_item = WebView::ModelItemId::stack(intent.destination_parent.value());
            auto* parent = model.stack(intent.destination_parent.value());
            if (!parent || parent->window_id != m_logical_window_id) {
                report_rejected("The destination stack is no longer available"sv);
                return;
            }
            if (item_contains_fenced_tab(parent_item)) {
                report_rejected("A tab being safely released cannot be used as a drop destination"sv);
                return;
            }
            if (item_has_pinned_leaf(parent_item)) {
                report_rejected("A row with pinned tabs cannot be used as a stack destination"sv);
                return;
            }
        }
        if (any_of(group, [&](auto member) { return item_has_pinned_leaf(member); })) {
            report_rejected("Pinned tabs cannot be moved by dragging"sv);
            return;
        }
        auto insertion_index = intent.destination_index;
        if (source_parent == intent.destination_parent) {
            size_t members_before_insertion = 0;
            for (auto member : group) {
                auto member_index = current_children.find_first_index(member);
                if (!member_index.has_value()) {
                    report_rejected("The dragged item is no longer in its destination row"sv);
                    return;
                }
                if (member_index.value() < intent.destination_index)
                    ++members_before_insertion;
            }
            insertion_index -= members_before_insertion;
        }
        auto moved = model.move_items(group, m_logical_window_id, intent.destination_parent, insertion_index);
        if (moved.is_error()) {
            statusBar()->showMessage(ui_formatted("Unable to append the item to the row: {}", moved.error()), 8000);
            return;
        }
        persist_stack_mutation();
        return;
    }
    if (intent.kind == TabStackDragIntent::DropKind::Group && intent.target.kind == WebView::ModelItemId::Kind::Stack) {
        WebView::StackId destination { intent.target.value };
        if (item_has_pinned_leaf(intent.target) || any_of(group, [&](auto member) { return item_has_pinned_leaf(member); })) {
            report_rejected("Pinned tabs cannot be moved into or with a stack"sv);
            return;
        }
        auto children = model.children(m_logical_window_id, destination);
        auto insertion_index = children.size();
        if (source_parent.has_value() && source_parent.value() == destination)
            insertion_index -= group.size();
        auto moved = model.move_items(group, m_logical_window_id, destination, insertion_index);
        if (moved.is_error()) {
            statusBar()->showMessage(ui_formatted("Unable to group the item: {}", moved.error()), 8000);
            return;
        }
        persist_stack_mutation();
        return;
    }

    if (intent.kind == TabStackDragIntent::DropKind::Group && intent.target.kind == WebView::ModelItemId::Kind::Tab) {
        // Holding a tab over another tab stacks them together: the target's place becomes a new stack
        // holding the target and then the dragged item.
        if (intent.source.kind != WebView::ModelItemId::Kind::Tab) {
            report_rejected("Only a tab can be grouped onto another tab"sv);
            return;
        }
        if (item_has_pinned_leaf(intent.target) || any_of(group, [&](auto member) { return item_has_pinned_leaf(member); })) {
            report_rejected("Pinned tabs cannot be stacked"sv);
            return;
        }
        auto const* target_record = model.tab(intent.target.value);
        auto name = target_record && !target_record->title.is_empty() ? target_record->title : "Stack"_string;
        auto stack_id = unused_stack_id();
        if (!stack_id.has_value()) {
            report_rejected("No stack identifiers are available"sv);
            return;
        }
        Vector<WebView::SessionTabId> dragged_tab_ids;
        for (auto member : group)
            dragged_tab_ids.append(member.value);
        auto created = model.create_stack_with_dragged_tab({ .id = stack_id.value(), .window_id = m_logical_window_id, .parent_stack = target_record->parent_stack, .name = AK::move(name), .color = new_stack_color(stack_id.value()) }, intent.target.value, dragged_tab_ids);
        if (created.is_error()) {
            statusBar()->showMessage(ui_formatted("Unable to group the tabs: {}", created.error()), 8000);
            return;
        }
        persist_stack_mutation();
        auto active_tab = model.active_tab(m_logical_window_id);
        bool foreground = active_tab.has_value() && (active_tab.value() == intent.target.value || any_of(group, [&](auto member) { return member.value == active_tab.value(); }));
        maybe_open_stack_name_editor(stack_id.value(), foreground);
        return;
    }

    if (item_has_pinned_leaf(intent.target) || any_of(group, [&](auto member) { return item_has_pinned_leaf(member); })) {
        report_rejected("Pinned tabs cannot be reordered by dragging"sv);
        return;
    }
    if (source_parent != target_parent) {
        // Dropping beside an item in another stack (or at the top level) moves the dragged item there, which is how
        // a tab is dragged into or out of a stack. The model rejects moving a stack into its own subtree.
        auto destination_siblings = model.children(m_logical_window_id, target_parent);
        auto destination_target = destination_siblings.find_first_index(intent.target);
        if (!destination_target.has_value()) {
            report_rejected("The drop target moved before the drop completed"sv);
            return;
        }
        auto destination_index = destination_target.value() + (intent.side == TabStackDragIntent::Side::After ? 1 : 0);
        auto moved = model.move_items(group, m_logical_window_id, target_parent, destination_index);
        if (moved.is_error()) {
            statusBar()->showMessage(ui_formatted("Unable to move the item: {}", moved.error()), 8000);
            return;
        }
        persist_stack_mutation();
        return;
    }
    auto siblings = model.children(m_logical_window_id, source_parent);
    auto source_index = siblings.find_first_index(intent.source);
    auto target_index = siblings.find_first_index(intent.target);
    if (!source_index.has_value() || !target_index.has_value()) {
        report_rejected("The sibling order changed before the drop completed"sv);
        return;
    }
    Vector<size_t> group_indices;
    for (auto member : group) {
        auto member_index = siblings.find_first_index(member);
        if (!member_index.has_value()) {
            report_rejected("The sibling order changed before the drop completed"sv);
            return;
        }
        group_indices.append(member_index.value());
    }
    auto first_crossed = target_index.value();
    auto last_crossed = target_index.value();
    for (auto member_index : group_indices) {
        first_crossed = min(first_crossed, member_index);
        last_crossed = max(last_crossed, member_index);
    }
    for (size_t index = first_crossed; index <= last_crossed; ++index) {
        if (item_has_pinned_leaf(siblings[index])) {
            report_rejected("A pinned tab cannot be crossed by a drag reorder"sv);
            return;
        }
    }
    auto raw_insertion = target_index.value() + (intent.side == TabStackDragIntent::Side::After ? 1 : 0);
    if (group.size() == 1) {
        auto destination_index = raw_insertion;
        if (source_index.value() < target_index.value())
            --destination_index;
        if (destination_index == source_index.value())
            return;
        auto reordered = model.reorder(intent.source, destination_index);
        if (reordered.is_error()) {
            statusBar()->showMessage(ui_formatted("Unable to reorder the item: {}", reordered.error()), 8000);
            return;
        }
        persist_stack_mutation();
        return;
    }
    size_t members_before_insertion = 0;
    for (auto member_index : group_indices) {
        if (member_index < raw_insertion)
            ++members_before_insertion;
    }
    auto moved = model.move_items(group, m_logical_window_id, source_parent, raw_insertion - members_before_insertion);
    if (moved.is_error()) {
        statusBar()->showMessage(ui_formatted("Unable to reorder the item: {}", moved.error()), 8000);
        return;
    }
    persist_stack_mutation();
}

ErrorOr<WebView::StackId> BrowserWindow::create_nested_stack(WebView::StackId parent, String name)
{
    auto* parent_record = m_session->tab_model().stack(parent);
    if (!parent_record || parent_record->window_id != m_logical_window_id)
        return Error::from_string_literal("The stack is no longer available in this window");
    if (any_of(live_tab_ids_in(parent), [&](auto id) { return hibernation_tab_is_blocked(id); }))
        return Error::from_string_literal("A tab being safely released cannot change stack membership");
    auto id = unused_stack_id();
    if (!id.has_value())
        return Error::from_string_literal("No stack identifiers are available");
    TRY(m_session->tab_model().create_stack({ .id = id.value(), .window_id = m_logical_window_id, .parent_stack = parent, .name = AK::move(name), .color = new_stack_color(id.value()) }));
    persist_stack_mutation();
    return id.value();
}

ErrorOr<WebView::StackId> BrowserWindow::create_stack_for_tab(WebView::SessionTabId tab_id, String name)
{
    if (hibernation_tab_is_blocked(tab_id))
        return Error::from_string_literal("A tab being safely released cannot change stack membership");
    auto* record = m_session->tab_model().tab(tab_id);
    if (!record || record->window_id != m_logical_window_id || record->pinned)
        return Error::from_string_literal("Only an unpinned tab in this window can be placed in a stack");
    auto siblings = m_session->tab_model().children(m_logical_window_id, record->parent_stack);
    auto original_position = siblings.find_first_index(WebView::ModelItemId::tab(tab_id));
    if (!original_position.has_value())
        return Error::from_string_literal("The tab's current position is unavailable");
    auto id = unused_stack_id();
    if (!id.has_value())
        return Error::from_string_literal("No stack identifiers are available");

    auto created = m_session->tab_model().create_stack({ .id = id.value(), .window_id = m_logical_window_id, .parent_stack = record->parent_stack, .name = AK::move(name), .color = new_stack_color(id.value()) });
    if (created.is_error())
        return created.release_error();
    auto positioned = m_session->tab_model().reorder(WebView::ModelItemId::stack(id.value()), original_position.value());
    if (positioned.is_error()) {
        (void)m_session->tab_model().ungroup_stack(id.value());
        return positioned.release_error();
    }
    auto moved = m_session->tab_model().move_items({ WebView::ModelItemId::tab(tab_id) }, m_logical_window_id, id.value(), 0);
    if (moved.is_error()) {
        (void)m_session->tab_model().ungroup_stack(id.value());
        return moved.release_error();
    }
    persist_stack_mutation();
    return id.value();
}

ErrorOr<WebView::StackId> BrowserWindow::create_stack_from_tabs(Vector<WebView::SessionTabId> tab_ids, String name)
{
    auto& model = m_session->tab_model();
    if (tab_ids.size() < 2)
        return Error::from_string_literal("Select at least two tabs");
    auto const* first = model.tab(tab_ids[0]);
    if (!first || first->window_id != m_logical_window_id || first->pinned)
        return Error::from_string_literal("Selected tabs must be unpinned tabs in this window");
    auto parent = first->parent_stack;
    for (auto id : tab_ids) {
        if (hibernation_tab_is_blocked(id))
            return Error::from_string_literal("A tab being safely released cannot change stack membership");
        auto const* record = model.tab(id);
        if (!record || record->window_id != m_logical_window_id || record->pinned || record->parent_stack != parent)
            return Error::from_string_literal("Selected tabs must be unpinned siblings in this window");
    }
    auto id = unused_stack_id();
    if (!id.has_value())
        return Error::from_string_literal("No stack identifiers are available");
    auto created = model.create_stack_with_tabs({ .id = id.value(), .window_id = m_logical_window_id, .parent_stack = parent, .name = AK::move(name), .color = new_stack_color(id.value()) }, AK::move(tab_ids));
    if (created.is_error())
        return created.release_error();
    persist_stack_mutation();
    return id.value();
}


static String lowercased_host(URL::URL const& url)
{
    if (!url.host().has_value())
        return {};
    return url.serialized_host().to_ascii_lowercase_string();
}

static String host_stack_key(URL::URL const& url, BrowserWindow::HostStackGrouping grouping)
{
    auto host = lowercased_host(url);
    if (host.is_empty())
        return {};
    switch (grouping) {
    case BrowserWindow::HostStackGrouping::ThisHost:
        return host;
    case BrowserWindow::HostStackGrouping::DomainWildcard:
        return url.host()->registrable_domain().value_or(host);
    case BrowserWindow::HostStackGrouping::HostAndFolder:
    case BrowserWindow::HostStackGrouping::HostAndTwoFolders: {
        auto max_folders = grouping == BrowserWindow::HostStackGrouping::HostAndFolder ? 1u : 2u;
        StringBuilder builder;
        builder.append(host);
        for (auto folder : url.path_segments()) {
            builder.append('/');
            builder.append(folder);
            if (--max_folders == 0)
                break;
        }
        return MUST(builder.to_string());
    }
    }
    VERIFY_NOT_REACHED();
}

ErrorOr<size_t> BrowserWindow::stack_tabs_matching_context(WebView::SessionTabId context_tab, HostStackGrouping grouping)
{
    auto const& model = m_session->tab_model();
    auto const* context_record = model.tab(context_tab);
    if (!context_record || context_record->window_id != m_logical_window_id || context_record->pinned)
        return Error::from_string_literal("The stack source must be an unpinned tab in this window");
    auto context_key = host_stack_key(context_record->url, grouping);
    if (context_key.is_empty())
        return Error::from_string_literal("This page has no site host to stack by");

    Vector<WebView::SessionTabId> matching;
    for (auto child : model.children(m_logical_window_id, context_record->parent_stack)) {
        if (child.kind != WebView::ModelItemId::Kind::Tab || hibernation_tab_is_blocked(child.value))
            continue;
        auto const* record = model.tab(child.value);
        if (record && !record->pinned && host_stack_key(record->url, grouping) == context_key)
            matching.append(record->id);
    }
    if (matching.size() < 2)
        return 0u;
    TRY(create_stack_from_tabs(AK::move(matching), AK::move(context_key)));
    return 1u;
}

ErrorOr<size_t> BrowserWindow::stack_tabs_by_host(WebView::SessionTabId context_tab)
{
    auto const& model = m_session->tab_model();
    auto const* context_record = model.tab(context_tab);
    if (!context_record || context_record->window_id != m_logical_window_id)
        return Error::from_string_literal("The stack source tab is not in this window");

    OrderedHashMap<String, Vector<WebView::SessionTabId>> groups;
    for (auto child : model.children(m_logical_window_id, context_record->parent_stack)) {
        if (child.kind != WebView::ModelItemId::Kind::Tab || hibernation_tab_is_blocked(child.value))
            continue;
        auto const* record = model.tab(child.value);
        if (!record || record->pinned)
            continue;
        auto host = lowercased_host(record->url);
        if (!host.is_empty())
            groups.ensure(host).append(record->id);
    }
    size_t stacked = 0;
    for (auto& group : groups) {
        if (group.value.size() < 2)
            continue;
        auto created = create_stack_from_tabs(AK::move(group.value), group.key);
        if (created.is_error()) {
            dbgln("stack_tabs_by_host: skipped group {}: {}", group.key, created.error());
            continue;
        }
        ++stacked;
    }
    return stacked;
}


ErrorOr<WebView::SessionTabId> BrowserWindow::create_tab_in_stack(WebView::StackId stack_id, bool activate)
{
    auto* stack = m_session->tab_model().stack(stack_id);
    if (!stack || stack->window_id != m_logical_window_id)
        return Error::from_string_literal("The stack is no longer available in this window");
    auto url = Application::settings().new_tab_page_url();
    auto insertion = new_tab_row_index(stack_id);
    auto id = create_logical_tab_record(url, "New Tab"_string, false, false, {}, nullptr, stack_id);
    if (!id.has_value())
        return Error::from_string_literal("Unable to add a tab to this stack");
    auto moved = m_session->tab_model().reorder(WebView::ModelItemId::tab(id.value()), insertion);
    if (moved.is_error()) {
        Vector<WebView::SessionTabId> to_remove { id.value() };
        (void)m_session->tab_model().close_snapshot(to_remove);
        if (m_untracked_tab_ids.remove(id.value())) {
            // The untracked identity was never a SessionStore row.
        } else {
            (void)m_session->tab_detached(id.value());
        }
        sync_session_tab_order();
        persist_tab_model_snapshot();
        return moved.release_error();
    }
    (void)materialize_tab(id.value());
    persist_stack_mutation();
    if (!activate && Application::background_tab_loader().should_defer(*this))
        return id.value();
    auto* tab = try_materialize_tab(id.value());
    if (!tab)
        return Error::from_string_literal("Unable to create the new tab host");
    if (activate) {
        set_current_tab(tab);
    }
    return id.value();
}

ErrorOr<Vector<BookmarkItem::Bookmark>> BrowserWindow::bookmark_data_for_stack(WebView::StackId stack_id) const
{
    constexpr size_t max_bookmarks = 100'000;
    constexpr size_t page_size = 64;
    constexpr size_t max_depth = 64;

    auto const& model = m_session->tab_model();
    auto const* root = model.stack(stack_id);
    if (!root || root->window_id != m_logical_window_id)
        return Error::from_string_literal("Stack is no longer available in this window");
    if (root->descendant_count > max_bookmarks)
        return Error::from_string_literal("Stack contains too many tabs to bookmark");
    size_t root_depth = 0;
    auto parent_stack = root->parent_stack;
    while (parent_stack.has_value()) {
        auto const* ancestor = model.stack(parent_stack.value());
        if (!ancestor || ancestor->window_id != m_logical_window_id || ++root_depth > max_depth)
            return Error::from_string_literal("Stack nesting is invalid");
        parent_stack = ancestor->parent_stack;
    }

    struct TraversalFrame {
        WebView::StackId parent_stack;
        size_t next_offset { 0 };
        Vector<WebView::ModelItemId> page;
        size_t page_index { 0 };
    };
    Vector<TraversalFrame> traversal;
    traversal.append({ .parent_stack = stack_id, .next_offset = 0, .page = {}, .page_index = 0 });

    Vector<BookmarkItem::Bookmark> bookmarks;
    bookmarks.ensure_capacity(root->descendant_count);
    Checked<size_t> estimated_serialized_bytes { 0 };
    auto account_string = [&](StringView string) {
        estimated_serialized_bytes += Checked<size_t> { string.bytes().size() } * Checked<size_t> { 6 };
    };
    account_string(root->name);

    while (!traversal.is_empty()) {
        auto& frame = traversal.last();
        if (frame.page_index >= frame.page.size()) {
            auto child_count = model.child_count(m_logical_window_id, frame.parent_stack);
            if (frame.next_offset >= child_count) {
                traversal.take_last();
                continue;
            }

            auto requested = min(page_size, child_count - frame.next_offset);
            auto child_page = model.children_page(m_logical_window_id, frame.parent_stack, frame.next_offset, requested);
            if (child_page.items.is_empty())
                return Error::from_string_literal("Unable to read the stack's ordered tabs");
            frame.next_offset += child_page.items.size();
            frame.page = AK::move(child_page.items);
            frame.page_index = 0;
        }

        auto item = frame.page[frame.page_index++];
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto const* record = model.tab(item.value);
            if (!record || record->window_id != m_logical_window_id || record->parent_stack != frame.parent_stack)
                return Error::from_string_literal("Stack changed while collecting its tabs");
            if (bookmarks.size() == max_bookmarks)
                return Error::from_string_literal("Stack contains too many tabs to bookmark");
            account_string(record->url.serialize());
            if (!record->title.is_empty())
                account_string(record->title);
            estimated_serialized_bytes += 256;
            if (estimated_serialized_bytes.has_overflow() || estimated_serialized_bytes.value() > BookmarkStore::maximum_bulk_folder_serialized_bytes)
                return Error::from_string_literal("Stack bookmark metadata exceeds the export size limit");
            bookmarks.append({
                .url = record->url,
                .title = record->title.is_empty() ? Optional<String> {} : Optional<String> { record->title },
                .favicon_hash = {},
            });
            continue;
        }

        auto child_stack_id = WebView::StackId { item.value };
        auto const* child_stack = model.stack(child_stack_id);
        if (!child_stack || child_stack->window_id != m_logical_window_id || child_stack->parent_stack != frame.parent_stack)
            return Error::from_string_literal("Stack changed while collecting its tabs");
        if (root_depth + traversal.size() - 1 >= max_depth)
            return Error::from_string_literal("Stack nesting is too deep to bookmark");
        traversal.append({ .parent_stack = child_stack_id, .next_offset = 0, .page = {}, .page_index = 0 });
    }

    if (bookmarks.size() != root->descendant_count)
        return Error::from_string_literal("Stack changed while collecting its tabs");
    return bookmarks;
}

ErrorOr<String> BrowserWindow::stack_urls_for_copy(WebView::StackId stack_id) const
{
    constexpr size_t max_urls = 100'000;
    constexpr size_t max_depth = 64;
    constexpr size_t max_output_bytes = 8 * 1024 * 1024;
    constexpr size_t page_size = 64;

    auto const& model = m_session->tab_model();
    auto const* root = model.stack(stack_id);
    if (!root || root->window_id != m_logical_window_id)
        return Error::from_string_literal("Stack is no longer available in this window");
    if (root->descendant_count > max_urls)
        return Error::from_string_literal("Stack contains too many URLs to copy");

    size_t root_depth = 0;
    auto parent_stack = root->parent_stack;
    while (parent_stack.has_value()) {
        auto const* ancestor = model.stack(parent_stack.value());
        if (!ancestor || ancestor->window_id != m_logical_window_id || ++root_depth > max_depth)
            return Error::from_string_literal("Stack nesting is invalid");
        parent_stack = ancestor->parent_stack;
    }

    struct TraversalFrame {
        WebView::StackId parent_stack;
        size_t next_offset { 0 };
        Vector<WebView::ModelItemId> page;
        size_t page_index { 0 };
    };
    Vector<TraversalFrame> traversal;
    traversal.append({ .parent_stack = stack_id, .next_offset = 0, .page = {}, .page_index = 0 });
    StringBuilder output;
    size_t url_count = 0;
    size_t output_bytes = 0;

    while (!traversal.is_empty()) {
        auto& frame = traversal.last();
        if (frame.page_index >= frame.page.size()) {
            auto child_count = model.child_count(m_logical_window_id, frame.parent_stack);
            if (frame.next_offset >= child_count) {
                traversal.take_last();
                continue;
            }
            auto requested = min(page_size, child_count - frame.next_offset);
            auto child_page = model.children_page(m_logical_window_id, frame.parent_stack, frame.next_offset, requested);
            if (child_page.items.is_empty())
                return Error::from_string_literal("Unable to read the stack's ordered tabs");
            frame.next_offset += child_page.items.size();
            frame.page = AK::move(child_page.items);
            frame.page_index = 0;
        }

        auto item = frame.page[frame.page_index++];
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto const* record = model.tab(WebView::SessionTabId { item.value });
            if (!record || record->window_id != m_logical_window_id || record->parent_stack != frame.parent_stack)
                return Error::from_string_literal("Stack changed while collecting its URLs");
            if (url_count == max_urls)
                return Error::from_string_literal("Stack contains too many URLs to copy");

            auto serialized_url = record->url.serialize();
            Checked<size_t> next_output_bytes { output_bytes };
            next_output_bytes += serialized_url.bytes().size();
            if (url_count != 0)
                next_output_bytes += 1;
            if (next_output_bytes.has_overflow() || next_output_bytes.value() > max_output_bytes)
                return Error::from_string_literal("Stack URLs exceed the clipboard size limit");
            if (url_count != 0)
                output.append('\n');
            output.append(serialized_url);
            output_bytes = next_output_bytes.value();
            ++url_count;
            continue;
        }

        auto child_stack_id = WebView::StackId { item.value };
        auto const* child_stack = model.stack(child_stack_id);
        if (!child_stack || child_stack->window_id != m_logical_window_id || child_stack->parent_stack != frame.parent_stack)
            return Error::from_string_literal("Stack changed while collecting its URLs");
        if (root_depth + traversal.size() - 1 >= max_depth)
            return Error::from_string_literal("Stack nesting is too deep to copy");
        traversal.append({ .parent_stack = child_stack_id, .next_offset = 0, .page = {}, .page_index = 0 });
    }

    if (url_count != root->descendant_count)
        return Error::from_string_literal("Stack changed while collecting its URLs");
    return output.to_string();
}

void BrowserWindow::bookmark_stack_as_folder(WebView::StackId stack_id)
{
    auto const* stack = m_session->tab_model().stack(stack_id);
    if (!stack || stack->window_id != m_logical_window_id) {
        statusBar()->showMessage(QObject::tr("The stack is no longer available"), 5000);
        return;
    }

    auto initial_title = stack->name;
    if (initial_title.is_empty())
        initial_title = MUST(UnixDateTime::now().to_string("Stack bookmarks %Y-%m-%d"sv));

    auto expected_window_id = m_logical_window_id;
    auto* expected_session = m_session;
    QPointer<BrowserWindow> guarded_window(this);
    auto& bookmark_store = Application::bookmark_store();
    auto* dialog = new BookmarkDialog(this, BookmarkDialog::Type::AddFolder, {}, initial_title, {}, bookmark_store.root_items());
    QObject::connect(dialog, &QDialog::finished, dialog, [guarded_window, expected_window_id, expected_session, stack_id, dialog = QPointer<BookmarkDialog>(dialog)](int result) {
        if (result != QDialog::Accepted || !guarded_window || !dialog)
            return;
        if (&guarded_window->session() != expected_session || guarded_window->m_logical_window_id != expected_window_id) {
            guarded_window->statusBar()->showMessage(QObject::tr("The original window is no longer available"), 5000);
            return;
        }

        auto bookmarks = guarded_window->bookmark_data_for_stack(stack_id);
        if (bookmarks.is_error()) {
            guarded_window->statusBar()->showMessage(ui_formatted("Unable to bookmark stack: {}", bookmarks.error()), 8000);
            return;
        }

        Optional<String> title;
        if (auto title_text = ak_string_from_qstring(dialog->title()); !title_text.is_empty())
            title = AK::move(title_text);
        Optional<String> target_folder_id;
        if (auto target_text = ak_string_from_qstring(dialog->selected_folder_id()); !target_text.is_empty())
            target_folder_id = AK::move(target_text);

        auto bookmark_count = bookmarks.value().size();
        auto folder_id = Application::bookmark_store().add_folder_with_bookmarks(AK::move(title), bookmarks.release_value(), target_folder_id);
        if (folder_id.is_error()) {
            guarded_window->statusBar()->showMessage(ui_formatted("Unable to save stack bookmarks: {}", folder_id.error()), 10000);
            return;
        }
        guarded_window->statusBar()->showMessage(ui_formatted("Saved {} tabs to a bookmarks folder", bookmark_count), 5000);
    });
    dialog->open();
}

void BrowserWindow::show_model_item_context_menu(WebView::ModelItemId item, QPoint position)
{
    auto& model = m_session->tab_model();
    auto report_error = [&](StringView operation, Error const& error) {
        dbgln("Unable to {}: {}", operation, error);
        statusBar()->showMessage(ui_formatted("Unable to {}: {}", translated_ui_text(operation), error), 8000);
    };

    Vector<WebView::StackId> window_stacks;
    Vector<WebView::ModelItemId> pending;
    auto root_items = model.children(m_logical_window_id);
    for (auto it = root_items.rbegin(); it != root_items.rend(); ++it)
        pending.append(*it);
    while (!pending.is_empty()) {
        auto child = pending.take_last();
        if (child.kind != WebView::ModelItemId::Kind::Stack)
            continue;
        WebView::StackId id { child.value };
        auto* stack = model.stack(id);
        if (!stack || stack->window_id != m_logical_window_id)
            continue;
        window_stacks.append(id);
        auto children = model.children(m_logical_window_id, id);
        for (auto it = children.rbegin(); it != children.rend(); ++it)
            pending.append(*it);
    }

    QMenu menu(this);
    if (item.kind == WebView::ModelItemId::Kind::Stack) {
        WebView::StackId stack_id { item.value };
        auto expected_window_id = m_logical_window_id;
        auto* expected_session = m_session;
        String initial_color;
        Optional<WebView::StackId> initial_stack_parent;
        {
            auto const* stack = model.stack(stack_id);
            if (!stack || stack->window_id != m_logical_window_id)
                return;
            initial_color = stack->color;
            initial_stack_parent = stack->parent_stack;
        }
        auto* foreground = menu.addAction(QObject::tr("New Foreground Tab in Stack"));
        auto* background = menu.addAction(QObject::tr("New Background Tab in Stack"));
        menu.addSeparator();
        auto* nested = menu.addAction(QObject::tr("Create Nested Stack…"));
        auto* rename = menu.addAction(QObject::tr("Rename Stack…"));
        auto* pin_stack = menu.addAction(model.stack(stack_id)->pinned ? QObject::tr("Unpin Stack") : QObject::tr("Pin Stack"));
        pin_stack->setObjectName("PinStackAction");
        auto* copy_stack_urls = menu.addAction(QObject::tr("Copy Stack URLs"));
        copy_stack_urls->setObjectName("CopyStackURLsAction");
        auto is_private_window = is_private() == WebView::IsPrivate::Yes;
        auto* bookmark_stack = menu.addAction(is_private_window ? QObject::tr("Bookmark Stack to Shared Bookmarks…") : QObject::tr("Bookmark Stack as Folder…"));
        bookmark_stack->setObjectName("BookmarkStackAsFolderAction");
        if (is_private_window)
            bookmark_stack->setToolTip(QObject::tr("This explicit action saves to the profile bookmarks shared with regular windows."));
        auto* ungroup = menu.addAction(QObject::tr("Ungroup Stack"));
        auto* close_menu = menu.addMenu(QObject::tr("Close"));
        close_menu->setObjectName("StackCloseSubmenu");
        auto* close_stack = close_menu->addAction(QObject::tr("Close Stack"));
        close_stack->setObjectName("CloseStackAction");
        auto* close_other_tabs = close_menu->addAction(QObject::tr("Close Other Tabs"));
        close_other_tabs->setObjectName("CloseOtherTabsOutsideStackAction");
        close_other_tabs->setEnabled(model.stack(stack_id)->descendant_count < static_cast<size_t>(tab_count()));
        if (!close_other_tabs->isEnabled())
            close_other_tabs->setToolTip(QObject::tr("This stack already contains every tab in the window"));

        auto* move_menu = menu.addMenu(QObject::tr("Move"));
        move_menu->setObjectName("StackMoveSubmenu");
        auto* wrap_in_new_stack = move_menu->addAction(QObject::tr("To New Stack…"));
        wrap_in_new_stack->setObjectName("WrapStackInNewStackAction");
        auto* move_to_existing_stack = move_menu->addMenu(QObject::tr("To Existing Stack"));
        move_to_existing_stack->setObjectName("MoveStackToExistingStackSubmenu");
        auto* to_parent_level = move_menu->addAction(QObject::tr("To Parent Level"));
        to_parent_level->setObjectName("MoveStackToParentLevelAction");
        auto* to_top_level = move_menu->addAction(QObject::tr("To Top Level"));
        to_top_level->setObjectName("MoveStackToTopLevelAction");
        move_menu->addSeparator();
        auto* move_to_new_window = move_menu->addAction(QObject::tr("To New Window"));
        move_to_new_window->setObjectName("MoveStackToNewWindowAction");
        auto* move_to_window_menu = move_menu->addMenu(QObject::tr("To Window"));
        move_to_window_menu->setObjectName("MoveStackToWindowSubmenu");

        struct StackWindowChoice {
            WebView::SessionWindowId window_id;
            QPointer<BrowserWindow> window;
        };
        Vector<StackWindowChoice> move_stack_window_choices;
        Optional<WebView::SessionWindowId> requested_stack_window_id;
        Optional<WebView::StackId> requested_destination_stack;
        bool source_stack_is_protected = stack_has_protected_tabs(stack_id);
        wrap_in_new_stack->setEnabled(!source_stack_is_protected);
        to_parent_level->setEnabled(!source_stack_is_protected && initial_stack_parent.has_value());
        to_top_level->setEnabled(!source_stack_is_protected && initial_stack_parent.has_value());
        move_to_new_window->setEnabled(!source_stack_is_protected && model.stack(stack_id)->descendant_count > 0);
        if (source_stack_is_protected) {
            auto reason = QObject::tr("Pinned tabs or tabs being safely changed cannot move with a stack");
            wrap_in_new_stack->setToolTip(reason);
            to_parent_level->setToolTip(reason);
            to_top_level->setToolTip(reason);
            move_to_new_window->setToolTip(reason);
        } else if (model.stack(stack_id)->descendant_count == 0) {
            move_to_new_window->setToolTip(QObject::tr("An empty stack cannot be transferred between windows"));
        }
        bool has_existing_stack_target = false;
        for (auto candidate_id : window_stacks) {
            if (candidate_id == stack_id || candidate_id == initial_stack_parent.value_or(WebView::StackId {}))
                continue;
            auto const* candidate = model.stack(candidate_id);
            if (!candidate || candidate->window_id != m_logical_window_id || stack_has_protected_tabs(candidate_id))
                continue;
            bool is_descendant = false;
            auto ancestor = candidate->parent_stack;
            while (ancestor.has_value()) {
                if (ancestor.value() == stack_id) {
                    is_descendant = true;
                    break;
                }
                auto const* parent = model.stack(ancestor.value());
                ancestor = parent ? parent->parent_stack : Optional<WebView::StackId> {};
            }
            if (is_descendant)
                continue;
            has_existing_stack_target = true;
            auto* action = move_to_existing_stack->addAction(ui_formatted("{} ({} tabs)", qstring_from_ak_string(candidate->name), candidate->descendant_count));
            action->setData(QVariant::fromValue<qlonglong>(candidate_id.value));
            QObject::connect(action, &QAction::triggered, &menu, [&requested_destination_stack, candidate_id] {
                requested_destination_stack = candidate_id;
            });
        }
        move_to_existing_stack->setEnabled(!source_stack_is_protected && has_existing_stack_target);
        if (!has_existing_stack_target) {
            auto* notice = move_to_existing_stack->addAction(source_stack_is_protected ? QObject::tr("Stack cannot move while pinned or safely changing tabs") : QObject::tr("No eligible destination stacks"));
            notice->setEnabled(false);
        }
        bool has_existing_window_target = false;
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* target_window = as_if<BrowserWindow>(widget);
            if (!target_window || target_window == this || !target_window->isVisible())
                continue;
            if (&target_window->session() != m_session || target_window->is_private() != is_private())
                continue;
            has_existing_window_target = true;
            auto* action = move_to_window_menu->addAction(ui_formatted("Window {} ({} tabs)", target_window->m_logical_window_id, target_window->tab_count()));
            auto target_id = target_window->m_logical_window_id;
            move_stack_window_choices.append({ target_id, QPointer<BrowserWindow>(target_window) });
            QObject::connect(action, &QAction::triggered, &menu, [&requested_stack_window_id, target_id] {
                requested_stack_window_id = target_id;
            });
        }
        move_to_window_menu->setEnabled(!source_stack_is_protected && model.stack(stack_id)->descendant_count > 0 && has_existing_window_target);
        if (!has_existing_window_target) {
            auto* notice = move_to_window_menu->addAction(QObject::tr("No compatible windows are available"));
            notice->setEnabled(false);
        }
        auto* stack_color_menu = menu.addMenu(QObject::tr("Stack Color"));
        stack_color_menu->setObjectName("StackColorSubmenu");
        auto* stack_color_group = new QActionGroup(stack_color_menu);
        stack_color_group->setExclusive(true);
        Optional<String> selected_stack_color;
        auto* clear_stack_color = stack_color_menu->addAction(QObject::tr("No Color"));
        clear_stack_color->setCheckable(true);
        clear_stack_color->setChecked(initial_color.is_empty());
        stack_color_group->addAction(clear_stack_color);
        QObject::connect(clear_stack_color, &QAction::triggered, &menu, [&selected_stack_color] {
            selected_stack_color = String {};
        });
        stack_color_menu->addSeparator();
        struct StackColorChoice {
            char const* label;
            QRgb rgb;
        };
        static constexpr StackColorChoice stack_color_choices[] {
            { "Red", 0xffff6b6b },
            { "Orange", 0xffffa94d },
            { "Yellow", 0xffffd43b },
            { "Green", 0xff51cf66 },
            { "Blue", 0xff4dabf7 },
            { "Purple", 0xffb197fc },
            { "Pink", 0xfff783ac },
            { "Gray", 0xffadb5bd },
        };
        for (auto const& choice : stack_color_choices) {
            auto color = QColor::fromRgb(choice.rgb);
            auto* action = stack_color_menu->addAction(QObject::tr(choice.label));
            auto canonical_color = color.name(QColor::HexRgb);
            action->setCheckable(true);
            stack_color_group->addAction(action);
            auto current_color = QColor(qstring_from_ak_string(initial_color));
            action->setChecked(current_color.isValid() && current_color.name(QColor::HexRgb) == canonical_color);
            QObject::connect(action, &QAction::triggered, &menu, [&selected_stack_color, canonical_color] {
                selected_stack_color = ak_string_from_qstring(canonical_color);
            });
        }
        add_stack_presentation_submenu(menu);
        menu.addSeparator();
        add_hibernate_submenu(menu, {}, stack_id);
        QAction* selected = nullptr;
        QPointer<BrowserWindow> window_guard(this);
        if (!try_execute_chrome_radial_context_menu(menu, position, this, &selected, true))
            selected = menu.exec(position);
        if (!window_guard)
            return;
        // This menu is stack-allocated. Detach it before a move action can close its parent window.
        menu.setParent(nullptr);
        if (any_of(live_tab_ids_in(stack_id), [&](auto id) { return hibernation_tab_is_blocked(id); }))
            return;
        if (selected == pin_stack) {
            auto const* stack = model.stack(stack_id);
            if (!stack || stack->window_id != m_logical_window_id)
                return;
            auto result = model.set_item_pinned(item, !stack->pinned);
            if (result.is_error())
                report_error("change stack pin"sv, result.error());
            else {
                sync_session_tab_order();
                persist_stack_mutation();
            }
        } else if (selected_stack_color.has_value()) {
            auto* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id) {
                statusBar()->showMessage(QObject::tr("The stack is no longer available"), 5000);
                return;
            }
            auto renamed = model.rename_stack(stack_id, current_stack->name, selected_stack_color.release_value());
            if (renamed.is_error())
                report_error("change the stack color"sv, renamed.error());
            else
                persist_tab_model_snapshot();
        } else if (selected == foreground || selected == background) {
            auto result = create_tab_in_stack(stack_id, selected == foreground);
            if (result.is_error())
                report_error("create a tab in the stack"sv, result.error());
        } else if (selected == nested) {
            bool accepted = false;
            auto initial_nested_stack_title = QObject::tr("Stack");
            if (auto* active_tab = current_tab(); active_tab && active_tab->session_tab_id().has_value()) {
                auto const* active_record = model.tab(active_tab->session_tab_id().value());
                if (active_record && !active_record->title.is_empty())
                    initial_nested_stack_title = qstring_from_ak_string(active_record->title);
            }
            auto name = QInputDialog::getText(this, QObject::tr("Create Nested Stack"), QObject::tr("Stack name:"), QLineEdit::Normal, initial_nested_stack_title, &accepted);
            if (accepted && !name.trimmed().isEmpty()) {
                auto result = create_nested_stack(stack_id, ak_string_from_qstring(name.trimmed()));
                if (result.is_error())
                    report_error("create a nested stack"sv, result.error());
            }
        } else if (selected == rename) {
            start_stack_name_edit(stack_id);
        } else if (selected == copy_stack_urls) {
            auto const* current_stack = model.stack(stack_id);
            if (m_session != expected_session || m_logical_window_id != expected_window_id || !current_stack || current_stack->window_id != expected_window_id) {
                statusBar()->showMessage(QObject::tr("The stack is no longer available"), 5000);
                return;
            }
            auto copied_urls = stack_urls_for_copy(stack_id);
            if (copied_urls.is_error()) {
                statusBar()->showMessage(ui_formatted("Unable to copy stack URLs: {}", copied_urls.error()), 8000);
                return;
            }
            QGuiApplication::clipboard()->setText(qstring_from_ak_string(copied_urls.release_value()));
            statusBar()->showMessage(QObject::tr("Copied stack URLs to the clipboard"), 5000);
        } else if (selected == bookmark_stack) {
            // The dialog is non-modal. Keep only the stable stack ID across
            // its event loop; bookmark_stack_as_folder revalidates it after
            // the user accepts the dialog.
            auto const* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id) {
                statusBar()->showMessage(QObject::tr("The stack is no longer available"), 5000);
                return;
            }
            bookmark_stack_as_folder(stack_id);
        } else if (selected == ungroup) {
            auto const* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id)
                return;
            auto changed = model.ungroup_stack(stack_id);
            if (changed.is_error())
                report_error("ungroup the stack"sv, changed.error());
            else
                persist_stack_mutation();
        } else if (selected == close_stack) {
            request_close_stack(stack_id);
        } else if (selected == close_other_tabs) {
            auto const* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id)
                return;
            HashTable<WebView::SessionTabId> included_tabs;
            Vector<WebView::ModelItemId> pending = model.children(m_logical_window_id, stack_id);
            while (!pending.is_empty()) {
                auto child = pending.take_last();
                if (child.kind == WebView::ModelItemId::Kind::Tab) {
                    included_tabs.set(child.value);
                    continue;
                }
                for (auto nested_child : model.children(m_logical_window_id, WebView::StackId { child.value }))
                    pending.append(nested_child);
            }
            Vector<WebView::SessionTabId> targets;
            Optional<WebView::SessionTabId> retained_tab;
            for (int index = 0; index < m_tabs_container->count(); ++index) {
                auto id = m_tabs_container->id_at_index(static_cast<size_t>(index));
                if (!id.has_value())
                    continue;
                if (included_tabs.contains(id.value())) {
                    if (!retained_tab.has_value())
                        retained_tab = id.value();
                } else {
                    targets.append(id.value());
                }
            }
            request_close_tabs(AK::move(targets), retained_tab);
        } else if (selected == wrap_in_new_stack) {
            auto const* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id || stack_has_protected_tabs(stack_id))
                return;
            auto default_name = current_stack->name.is_empty() ? QObject::tr("Stack") : qstring_from_ak_string(current_stack->name);
            bool accepted = false;
            auto name = QInputDialog::getText(this, QObject::tr("Move Stack to New Stack"), QObject::tr("New stack name:"), QLineEdit::Normal, default_name, &accepted);
            if (!accepted || name.trimmed().isEmpty())
                return;
            auto wrapped = wrap_stack_in_stack(stack_id, ak_string_from_qstring(name.trimmed()));
            if (wrapped.is_error())
                report_error("wrap the stack in a new stack"sv, wrapped.error());
        } else if (requested_destination_stack.has_value()) {
            auto const* current_stack = model.stack(stack_id);
            auto destination_id = requested_destination_stack.value();
            auto const* destination = model.stack(destination_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id || !destination || destination->window_id != m_logical_window_id
                || destination_id == stack_id || destination_id == current_stack->parent_stack.value_or(WebView::StackId {})
                || stack_has_protected_tabs(stack_id) || stack_has_protected_tabs(destination_id))
                return;
            bool is_descendant = false;
            auto ancestor = destination->parent_stack;
            while (ancestor.has_value()) {
                if (ancestor.value() == stack_id) {
                    is_descendant = true;
                    break;
                }
                auto const* parent = model.stack(ancestor.value());
                ancestor = parent ? parent->parent_stack : Optional<WebView::StackId> {};
            }
            if (is_descendant)
                return;
            auto result = model.move_items({ WebView::ModelItemId::stack(stack_id) }, m_logical_window_id, destination_id,
                model.child_count(m_logical_window_id, destination_id));
            if (result.is_error())
                report_error("move the stack into another stack"sv, result.error());
            else
                persist_stack_mutation();
        } else if (selected == to_parent_level || selected == to_top_level) {
            auto const* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id || !current_stack->parent_stack.has_value()
                || stack_has_protected_tabs(stack_id))
                return;
            Optional<WebView::StackId> destination_parent;
            size_t destination_index = 0;
            if (selected == to_top_level) {
                destination_index = model.child_count(m_logical_window_id);
            } else {
                auto const* old_parent = model.stack(current_stack->parent_stack.value());
                if (!old_parent || old_parent->window_id != m_logical_window_id)
                    return;
                destination_parent = old_parent->parent_stack;
                auto siblings = model.children(m_logical_window_id, destination_parent);
                auto parent_position = siblings.find_first_index(WebView::ModelItemId::stack(old_parent->id));
                if (!parent_position.has_value())
                    return;
                destination_index = parent_position.value();
            }
            auto result = model.move_items({ WebView::ModelItemId::stack(stack_id) }, m_logical_window_id, destination_parent, destination_index);
            if (result.is_error())
                report_error("move the stack to its parent level"sv, result.error());
            else
                persist_stack_mutation();
        } else if (selected == move_to_new_window) {
            auto& created_window = Application::the().new_window({}, Application::the().configuration_for_new_window(), IsPopupWindow::No, is_private(), {}, ShowWindow::No);
            QPointer<BrowserWindow> target_guard(&created_window);
            if (!move_stack_to_window_from_context(stack_id, created_window)) {
                if (target_guard && target_guard->tab_count() == 0)
                    target_guard->close();
            }
        } else if (requested_stack_window_id.has_value()) {
            auto choice = move_stack_window_choices.find_if([&](auto const& candidate) { return candidate.window_id == requested_stack_window_id.value(); });
            auto* target_window = choice == move_stack_window_choices.end() ? nullptr : choice->window.data();
            if (!target_window || target_window->m_logical_window_id != requested_stack_window_id.value()
                || &target_window->session() != m_session || target_window->is_private() != is_private()) {
                statusBar()->showMessage(QObject::tr("The destination window is no longer available in this session"), 8000);
                return;
            }
            (void)move_stack_to_window_from_context(stack_id, *target_window);
        }
        return;
    }

    if (item.kind != WebView::ModelItemId::Kind::Tab)
        return;
    auto tab_id = WebView::SessionTabId { item.value };
    auto const* context_tab_record = model.tab(tab_id);
    if (!context_tab_record || context_tab_record->window_id != m_logical_window_id)
        return;
    bool pinned = context_tab_record->pinned;
    bool has_parent_stack = context_tab_record->parent_stack.has_value();
    auto initial_display_title = context_tab_record->display_title_override.value_or(context_tab_record->title);
    auto initial_tab_title = initial_display_title.is_empty() ? QObject::tr("Stack") : qstring_from_ak_string(initial_display_title);
    auto selected_tab_ids = m_tabs_container->tab_strip().selected_tab_ids();
    Vector<WebView::SessionTabId> effective_ids;
    bool selection_contains_context_tab = false;
    for (auto selected_id : selected_tab_ids) {
        if (selected_id == tab_id) {
            selection_contains_context_tab = true;
            break;
        }
    }
    if (!selected_tab_ids.is_empty() && selection_contains_context_tab)
        effective_ids = selected_tab_ids;
    else
        effective_ids.append(tab_id);
    bool has_multi_selection = effective_ids.size() >= 2;
    bool selection_can_form_stack = has_multi_selection;
    auto initial_selection_stack_title = initial_tab_title;
    bool found_selection_title = false;
    auto selection_parent = context_tab_record->parent_stack;
    if (selection_can_form_stack) {
        for (auto selected_id : effective_ids) {
            auto const* selected_record = model.tab(selected_id);
            if (!selected_record || selected_record->window_id != m_logical_window_id || selected_record->pinned) {
                selection_can_form_stack = false;
                break;
            }
            if (selection_parent != selected_record->parent_stack) {
                selection_can_form_stack = false;
                break;
            }
            auto selected_display_title = selected_record->display_title_override.value_or(selected_record->title);
            if (!found_selection_title && !selected_display_title.is_empty()) {
                initial_selection_stack_title = qstring_from_ak_string(selected_display_title);
                found_selection_title = true;
            }
        }
    }
    Vector<WebView::SessionTabId> close_left_ids;
    Vector<WebView::SessionTabId> close_right_ids;
    Vector<WebView::SessionTabId> close_other_ids;
    {
        auto initial_target_index = m_tabs_container->index_of(tab_id);
        for (int i = 0; i < m_tabs_container->count(); ++i) {
            auto id = m_tabs_container->id_at_index(static_cast<size_t>(i));
            if (!id.has_value() || id.value() == tab_id)
                continue;
            if (initial_target_index.has_value() && i < initial_target_index.value())
                close_left_ids.append(id.value());
            else
                close_right_ids.append(id.value());
            close_other_ids.append(id.value());
        }
    }
    bool initially_loaded = false;
    if (auto* initial_live_tab = tab_host_for_id(tab_id))
        initially_loaded = initial_live_tab->is_loaded();
    auto* rename_tab_action = menu.addAction(QObject::tr("Rename Tab…"));
    rename_tab_action->setObjectName("RenameTabAction");
    auto* new_right = menu.addAction(QObject::tr("New Tab to the Right"));
    auto* duplicate = menu.addAction(QObject::tr("Duplicate Tab"));
    auto* pin = menu.addAction(pinned ? QObject::tr("Unpin Tab") : QObject::tr("Pin Tab"));
    auto* reload = menu.addAction(QObject::tr("Reload Tab"));
    reload->setEnabled(initially_loaded);
    auto* mute = menu.addAction(QObject::tr("Mute / Unmute Tab"));
    mute->setEnabled(initially_loaded);
    QAction* tile_all = nullptr;
    QAction* split_side_by_side = nullptr;
    QAction* split_above_below = nullptr;
    auto* tile_tab = tab_host_for_id(tab_id);
    auto split_source = tab_id;
    Optional<WebView::SessionTabId> split_target;
    if (effective_ids.size() == 2) {
        split_target = effective_ids[0] == tab_id ? effective_ids[1] : effective_ids[0];
        auto visible_panes = m_tabs_container->visible_tile_tab_ids();
        if (visible_panes.contains_slow(split_source) && !visible_panes.contains_slow(*split_target)) {
            split_source = *split_target;
            split_target = tab_id;
        }
    }
    if (effective_ids.size() >= 3) {
        tile_all = menu.addAction(QObject::tr("Tile All Tabs"));
        tile_all->setEnabled(effective_ids.size() <= TileHost::MAX_PANES);
        if (!tile_all->isEnabled())
            tile_all->setToolTip(ui_formatted("Split view is limited to {} panes", TileHost::MAX_PANES));
    } else {
        split_side_by_side = menu.addAction(QObject::tr("Tile to the Right"));
        split_above_below = menu.addAction(QObject::tr("Tile to the Bottom"));
        bool can_split_tab = m_tabs_container->can_add_tab_to_tile_group(split_source, split_target);
        split_side_by_side->setEnabled(can_split_tab);
        split_above_below->setEnabled(can_split_tab);
        if (!can_split_tab && tile_tab) {
            auto visible_panes = m_tabs_container->visible_tile_tab_ids();
            auto reason = visible_panes.size() >= TileHost::MAX_PANES
                ? ui_formatted("Split view is limited to {} panes", TileHost::MAX_PANES)
                : visible_panes.size() >= 2
                ? QObject::tr("That pane could not take another split tab")
                : QObject::tr("Open another tab before adding a split pane");
            split_side_by_side->setToolTip(reason);
            split_above_below->setToolTip(reason);
        }
    }
    auto* remove_from_split = menu.addAction(QObject::tr("Untile Tab"));
    remove_from_split->setEnabled(tile_tab && m_tabs_container->is_tiled(*tile_tab));
    auto* move = menu.addAction(QObject::tr("Move to New Window"));
    struct MoveToWindowChoice {
        WebView::SessionWindowId window_id;
        QPointer<BrowserWindow> window;
    };
    Vector<MoveToWindowChoice> move_to_window_choices;
    Optional<WebView::SessionWindowId> requested_move_window_id;
    QMenu* move_to_window_menu = nullptr;
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* target_window = as_if<BrowserWindow>(widget);
        if (!target_window || target_window == this || !target_window->isVisible())
            continue;
        if (&target_window->session() != m_session || target_window->is_private() != is_private())
            continue;
        if (!move_to_window_menu) {
            move_to_window_menu = menu.addMenu(QObject::tr("Move to Window"));
            move_to_window_menu->setObjectName("MoveToExistingWindowSubmenu");
        }
        auto target_id = target_window->m_logical_window_id;
        auto* action = move_to_window_menu->addAction(ui_formatted("Window {} ({} tabs)", target_id, target_window->tab_count()));
        action->setObjectName("MoveTabToWindowAction");
        action->setData(QVariant::fromValue<qlonglong>(target_id));
        move_to_window_choices.append({ target_id, QPointer<BrowserWindow>(target_window) });
        QObject::connect(action, &QAction::triggered, &menu, [&requested_move_window_id, target_id] {
            requested_move_window_id = target_id;
        });
    }
    auto* copy = menu.addAction(QObject::tr("Copy Link"));
    QAction* copy_all_addresses = nullptr;
    if (!selected_tab_ids.is_empty()) {
        copy_all_addresses = menu.addAction(QObject::tr("Copy All Addresses"));
        copy_all_addresses->setObjectName("CopyAllAddressesAction");
    }
    auto* add_to_stack = menu.addMenu(QObject::tr("Add to Existing Stack"));
    add_to_stack->setObjectName("AddToExistingStackSubmenu");
    add_to_stack->setEnabled(!pinned && !window_stacks.is_empty());
    bool search_stacks_requested = false;
    auto* search_stacks = add_to_stack->addAction(QObject::tr("Search stacks…"));
    search_stacks->setObjectName("SearchExistingStacksAction");
    QObject::connect(search_stacks, &QAction::triggered, this, [&] { search_stacks_requested = true; });
    add_to_stack->addSeparator();
    auto stack_limit = min(window_stacks.size(), 100u);
    for (size_t i = 0; i < stack_limit; ++i) {
        auto stack_id = window_stacks[i];
        auto const* stack = model.stack(stack_id);
        if (!stack)
            continue;
        auto label = ui_formatted("{} ({} tabs)", qstring_from_ak_string(stack->name), stack->descendant_count);
        auto* action = add_to_stack->addAction(label);
        action->setData(QVariant::fromValue<qlonglong>(stack_id.value));
        QObject::connect(action, &QAction::triggered, this, [this, effective_ids, stack_id, report_error] {
            Vector<WebView::ModelItemId> items;
            for (auto id : effective_ids) {
                auto const* record = m_session->tab_model().tab(id);
                if (!record || record->window_id != m_logical_window_id || record->pinned)
                    continue;
                if (record->parent_stack == stack_id)
                    continue;
                items.append(WebView::ModelItemId::tab(id));
            }
            if (items.is_empty())
                return;
            auto const* destination = m_session->tab_model().stack(stack_id);
            if (!destination || destination->window_id != m_logical_window_id)
                return;
            auto children = m_session->tab_model().children(m_logical_window_id, stack_id);
            auto result = m_session->tab_model().move_items(items, m_logical_window_id, stack_id, children.size());
            if (result.is_error())
                report_error("add the tabs to the stack"sv, result.error());
            else
                persist_stack_mutation();
        });
    }
    if (window_stacks.size() > stack_limit) {
        auto* limit_notice = add_to_stack->addAction(ui_formatted("Showing the first {} of {} stacks", stack_limit, window_stacks.size()));
        limit_notice->setEnabled(false);
    }
    QAction* create_stack = nullptr;
    if (!has_multi_selection) {
        create_stack = menu.addAction(has_parent_stack ? QObject::tr("Create Sub-Stack from This Tab…") : QObject::tr("Create Stack from This Tab…"));
        create_stack->setEnabled(!pinned);
        if (has_parent_stack)
            create_stack->setToolTip(QObject::tr("Creates a nested stack inside the tab's current stack."));
    }
    QAction* create_stack_from_selection = nullptr;
    if (has_multi_selection) {
        create_stack_from_selection = menu.addAction(has_parent_stack ? QObject::tr("Create Sub-Stack from Selected Tabs…") : QObject::tr("Create Stack from Selected Tabs…"));
        create_stack_from_selection->setEnabled(selection_can_form_stack);
        if (selection_can_form_stack && has_parent_stack)
            create_stack_from_selection->setToolTip(QObject::tr("Creates a nested stack inside the current stack."));
        else if (!selection_can_form_stack)
            create_stack_from_selection->setToolTip(QObject::tr("Selected tabs must be unpinned siblings in this window."));
    }
    // URL grouping only moves unpinned tabs at the current level.
    auto context_url = context_tab_record->url;
    auto context_host = lowercased_host(context_url);
    auto context_host_display = qstring_from_ak_string(context_host);
    auto has_site_host = !context_host.is_empty();
    auto* stack_this_site = menu.addAction(ui_formatted("Stack tabs for {}/*", context_host_display));
    stack_this_site->setObjectName("StackTabsForThisSiteAction");
    stack_this_site->setVisible(has_site_host && !has_multi_selection);
    stack_this_site->setEnabled(!pinned);
    stack_this_site->setToolTip(QObject::tr("Stack tabs on this exact host."));

    auto* stack_by_host = menu.addMenu(QObject::tr("Stack by URL"));
    stack_by_host->setObjectName("StackByHostSubmenu");
    stack_by_host->menuAction()->setVisible(!has_multi_selection);

    auto add_url_pattern = [&](QString label, char const* name, QString tooltip, bool available) {
        auto* action = stack_by_host->addAction(label.replace('&', "&&"));
        action->setObjectName(name);
        action->setToolTip(tooltip);
        action->setVisible(has_site_host && available);
        action->setEnabled(!pinned);
        return action;
    };
    auto const domain = host_stack_key(context_url, HostStackGrouping::DomainWildcard);
    auto is_subdomain = context_host != domain;
    auto* stack_by_exact_host = add_url_pattern(qformatted("{}/*", context_host_display),
        is_subdomain ? "StackBySubdomainHostAction" : "StackByExactHostAction", QObject::tr("Exact host only."), true);
    auto* stack_by_domain = add_url_pattern(qformatted("*.{}/*", qstring_from_ak_string(domain)),
        "StackByDomainAction", QObject::tr("The registrable domain and its subdomains."),
        has_site_host && context_url.host()->registrable_domain().has_value());
    auto path_folders = context_url.path_segments();
    auto first_folder = path_folders.begin();
    auto has_first_folder = !path_folders.is_empty() && !(*first_folder).is_empty();
    auto has_second_folder = has_first_folder && ++first_folder != path_folders.end() && !(*first_folder).is_empty();
    auto* stack_by_host_folder = add_url_pattern(qformatted("{}/*", qstring_from_ak_string(host_stack_key(context_url, HostStackGrouping::HostAndFolder))),
        "StackByHostAndFolderAction", QObject::tr("Exact host and first path folder."), has_first_folder);
    auto* stack_by_host_two_folders = add_url_pattern(qformatted("{}/*", qstring_from_ak_string(host_stack_key(context_url, HostStackGrouping::HostAndTwoFolders))),
        "StackByHostAndTwoFoldersAction", QObject::tr("Exact host and first two path folders."), has_first_folder && has_second_folder);
    stack_by_host->addSeparator();
    auto* stack_all_by_host = stack_by_host->addAction(has_parent_stack ? QObject::tr("Group all tabs in this stack by host") : QObject::tr("Group all tabs by host"));
    stack_all_by_host->setObjectName("GroupAllTabsByHostAction");
    stack_all_by_host->setToolTip(QObject::tr("Group unpinned tabs at this level by exact host."));
    auto* remove_stack = menu.addAction(QObject::tr("Remove from Stack"));
    remove_stack->setEnabled(has_parent_stack);
    menu.addSeparator();
    auto* close_menu = menu.addMenu(QObject::tr("Close"));
    close_menu->setObjectName("TabCloseSubmenu");
    auto* close = close_menu->addAction(QObject::tr("Close Tab"));
    auto* close_left = close_menu->addAction(QObject::tr("Close Tabs to the Left"));
    auto* close_right = close_menu->addAction(QObject::tr("Close Tabs to the Right"));
    auto* close_others = close_menu->addAction(QObject::tr("Close Other Tabs"));
    if (has_multi_selection) {
        QAction* single_tab_actions[] {
            rename_tab_action, new_right, duplicate, pin, reload, mute, move, copy, remove_stack, close_menu->menuAction()
        };
        for (auto* action : single_tab_actions)
            action->setVisible(false);
        if (move_to_window_menu)
            move_to_window_menu->menuAction()->setVisible(false);
    } else {
        add_hibernate_submenu(menu, tab_id, {});
    }
    menu.addSeparator();
    auto* reopen_closed = menu.addAction(QObject::tr("Reopen Closed Tab"));
    reopen_closed->setEnabled(m_session->has_closed_units());
    QAction* selected = nullptr;
    QPointer<BrowserWindow> window_guard(this);
    if (!try_execute_chrome_radial_context_menu(menu, position, this, &selected, true))
        selected = menu.exec(position);
    if (!window_guard || (!selected && !search_stacks_requested && !requested_move_window_id.has_value()))
        return;
    auto const* renamed_tab_record = model.tab(tab_id);
    if (selected == rename_tab_action && renamed_tab_record && renamed_tab_record->window_id == m_logical_window_id) {
        rename_tab(tab_id);
        return;
    }
    if (selected == stack_this_site || selected == stack_by_exact_host
        || selected == stack_by_domain || selected == stack_by_host_folder || selected == stack_by_host_two_folders
        || selected == stack_all_by_host) {
        if (selected == stack_all_by_host) {
            auto result = stack_tabs_by_host(tab_id);
            if (result.is_error())
                report_error("group all tabs by host"sv, result.error());
            else if (result.value() == 0)
                statusBar()->showMessage(QObject::tr("No tabs at this level shared an exact host"), 6000);
            else
                statusBar()->showMessage(ui_formatted("Created {} host stacks", result.value()), 5000);
            return;
        }
        auto const* current = model.tab(tab_id);
        if (!current || current->url != context_url)
            return;
        auto grouping = selected == stack_by_domain ? HostStackGrouping::DomainWildcard
            : selected == stack_by_host_folder                                  ? HostStackGrouping::HostAndFolder
            : selected == stack_by_host_two_folders                             ? HostStackGrouping::HostAndTwoFolders
                                                                                : HostStackGrouping::ThisHost;
        auto result = stack_tabs_matching_context(tab_id, grouping);
        if (result.is_error())
            report_error("stack tabs for this site"sv, result.error());
        else if (result.value() == 0)
            statusBar()->showMessage(QObject::tr("No other free tabs match this URL"), 6000);
        else
            statusBar()->showMessage(ui_formatted("Stacked tabs for {}", context_host_display), 5000);
        return;
    }
    if (tile_all && selected == tile_all) {
        for (auto id : effective_ids) {
            auto const* record = model.tab(id);
            if (!record || record->window_id != m_logical_window_id || hibernation_tab_is_blocked(id)
                || !try_materialize_tab(id)) {
                statusBar()->showMessage(QObject::tr("A selected tab could not be loaded for split view"), 5000);
                return;
            }
        }
        if (m_tabs_container->tile_tabs_evenly(effective_ids, tab_id))
            activate_logical_tab(tab_id);
        else
            statusBar()->showMessage(QObject::tr("The selected tabs could not be tiled"), 5000);
        return;
    }
    if (selected && (selected == split_side_by_side || selected == split_above_below)) {
        auto orientation = selected == split_side_by_side ? Qt::Horizontal : Qt::Vertical;
        if (!m_tabs_container->add_tab_to_tile_group(split_source, orientation, split_target))
            statusBar()->showMessage(QObject::tr("This tab or its target pane could not be safely loaded for split view"), 5000);
        return;
    }
    if (hibernation_tab_is_blocked(tab_id)) {
        return;
    }
    auto current_tab_is_present = [&] {
        auto const* current = model.tab(tab_id);
        return current && current->window_id == m_logical_window_id;
    };
    if (selected == new_right && current_tab_is_present()) {
        if (auto current_index = m_tabs_container->index_of(tab_id); current_index.has_value())
            (void)try_new_tab_from_url(Application::settings().new_tab_page_url(), Web::HTML::ActivateTab::Yes, TabLocation::after_related_tab(tab_id));
    } else if (selected == remove_from_split && current_tab_is_present()) {
        if (auto* current = tab_host_for_id(tab_id); current && !m_tabs_container->untile_tab(*current))
            statusBar()->showMessage(QObject::tr("This tab is not in a split view"), 5000);
    } else if (selected == duplicate && current_tab_is_present()) {
        if (auto current_index = m_tabs_container->index_of(tab_id); current_index.has_value())
            duplicate_tab_at(static_cast<int>(current_index.value()));
    } else if (selected == pin) {
        auto const* current_record = model.tab(tab_id);
        if (!current_record || current_record->window_id != m_logical_window_id)
            return;
        bool new_pin_state = !current_record->pinned;
        if (auto* current_live_tab = tab_host_for_id(tab_id)) {
            if (new_pin_state)
                pin_tab(*current_live_tab);
            else
                unpin_tab(*current_live_tab);
        } else {
            auto result = set_tab_pin_in_current_strip(model, m_logical_window_id, tab_id, new_pin_state);
            if (result.is_error())
                report_error("change the tab's pinned state and position"sv, result.error());
            else {
                if (!m_untracked_tab_ids.contains(tab_id))
                    (void)m_session->tab_pinned_changed(tab_id, new_pin_state);
                sync_session_tab_order();
                persist_stack_mutation();
            }
        }
    } else if (selected == reload && current_tab_is_present()) {
        if (auto* current_live_tab = tab_host_for_id(tab_id); current_live_tab && current_live_tab->is_loaded())
            current_live_tab->view().reload();
    } else if (selected == mute && current_tab_is_present()) {
        if (auto* current_live_tab = tab_host_for_id(tab_id); current_live_tab && current_live_tab->is_loaded())
            current_live_tab->view().toggle_page_mute_state();
    } else if (selected == move && current_tab_is_present()) {
        if (auto current_index = m_tabs_container->index_of(tab_id); current_index.has_value())
            detach_tab_to_new_window(static_cast<int>(current_index.value()), QCursor::pos());
    } else if (requested_move_window_id.has_value() && current_tab_is_present()) {
        auto choice = move_to_window_choices.find_if([&](auto const& candidate) { return candidate.window_id == requested_move_window_id.value(); });
        auto* target_window = choice == move_to_window_choices.end() ? nullptr : choice->window.data();
        if (!target_window || target_window->m_logical_window_id != requested_move_window_id.value()
            || &target_window->session() != m_session || target_window->is_private() != is_private()) {
            if (target_window)
            statusBar()->showMessage(QObject::tr("The destination window is no longer available in this session"), 8000);
            return;
        }
        if (auto current_index = m_tabs_container->index_of(tab_id); current_index.has_value()) {
            move_tab_to_window(static_cast<int>(current_index.value()), *target_window, target_window->tab_count());
        } else {
        }
    } else if (requested_move_window_id.has_value()) {
    } else if (selected == copy && current_tab_is_present()) {
        auto const* current_record = model.tab(tab_id);
        if (current_record)
            QGuiApplication::clipboard()->setText(qstring_from_ak_string(current_record->url.serialize()));
    } else if (copy_all_addresses && selected == copy_all_addresses) {
        StringBuilder addresses;
        for (auto selected_id : selected_tab_ids) {
            auto const* selected_record = model.tab(selected_id);
            if (!selected_record || selected_record->window_id != m_logical_window_id)
                continue;
            if (!addresses.is_empty())
                addresses.append('\n');
            addresses.append(selected_record->url.serialize());
        }
        if (addresses.is_empty()) {
            statusBar()->showMessage(QObject::tr("None of the contexted tabs are in this window anymore"), 5000);
            return;
        }
        QGuiApplication::clipboard()->setText(qstring_from_ak_string(MUST(addresses.to_string())));
        statusBar()->showMessage(QObject::tr("Copied addresses to the clipboard"), 5000);
    } else if ((selected == search_stacks || search_stacks_requested) && current_tab_is_present()) {
        QInputDialog search_dialog(this);
        search_dialog.setWindowTitle(QObject::tr("Search Stacks"));
        search_dialog.setLabelText(QObject::tr("Find a stack in this window (up to 256 characters):"));
        search_dialog.setInputMode(QInputDialog::TextInput);
        search_dialog.setTextEchoMode(QLineEdit::Normal);
        if (auto* query_line_edit = search_dialog.findChild<QLineEdit*>())
            query_line_edit->setMaxLength(256);
        if (search_dialog.exec() != QDialog::Accepted)
            return;
        auto query = search_dialog.textValue().trimmed();
        if (query.isEmpty())
            return;
        auto const* search_source = model.tab(tab_id);
        if (!search_source || search_source->window_id != m_logical_window_id || search_source->pinned)
            return;
        auto source_parent = search_source->parent_stack;

        struct StackChoice {
            WebView::StackId id;
            QString label;
        };
        struct SearchFrame {
            Optional<WebView::StackId> parent_stack;
            size_t child_count { 0 };
            size_t next_offset { 0 };
            Vector<WebView::ModelItemId> page_items;
            size_t page_cursor { 0 };
            size_t depth { 0 };
        };
        constexpr size_t maximum_search_results = 100;
        constexpr size_t maximum_search_nodes = 100'000;
        constexpr size_t child_page_size = 64;
        constexpr size_t maximum_stack_depth = 64;
        constexpr size_t maximum_searchable_name_bytes = 4096;
        constexpr size_t maximum_displayed_name_bytes = 512;

        Vector<StackChoice> matches;
        matches.ensure_capacity(maximum_search_results);
        bool more_matches = false;
        bool scan_limit_reached = false;
        bool depth_limit_reached = false;
        bool traversal_incomplete = false;
        bool oversized_name_skipped = false;
        Vector<SearchFrame> traversal;
        traversal.append({
            .parent_stack = {},
            .child_count = model.child_count(m_logical_window_id),
            .page_items = {},
            .page_cursor = 0,
            .depth = 0,
        });
        size_t visited_nodes = 0;
        while (!traversal.is_empty()) {
            auto& frame = traversal.last();
            if (frame.page_cursor >= frame.page_items.size()) {
                frame.page_items.clear();
                frame.page_cursor = 0;
                if (frame.next_offset >= frame.child_count) {
                    traversal.take_last();
                    continue;
                }
                if (visited_nodes >= maximum_search_nodes) {
                    scan_limit_reached = true;
                    break;
                }
                auto page_limit = min(child_page_size, frame.child_count - frame.next_offset);
                auto page = model.children_page(m_logical_window_id, frame.parent_stack, frame.next_offset, page_limit);
                if (page.items.is_empty()) {
                    traversal_incomplete = true;
                    break;
                }
                frame.next_offset += page.items.size();
                frame.page_items = AK::move(page.items);
            }
            if (visited_nodes >= maximum_search_nodes) {
                scan_limit_reached = true;
                break;
            }
            auto child = frame.page_items[frame.page_cursor++];
            ++visited_nodes;
            if (child.kind != WebView::ModelItemId::Kind::Stack)
                continue;
            WebView::StackId candidate_id { child.value };
            auto const* candidate = model.stack(candidate_id);
            if (!candidate || candidate->window_id != m_logical_window_id)
                continue;

            auto name_bytes = candidate->name.bytes();
            if (name_bytes.size() > maximum_searchable_name_bytes) {
                oversized_name_skipped = true;
            } else if (source_parent != candidate_id
                && QString::fromUtf8(reinterpret_cast<char const*>(name_bytes.data()), static_cast<qsizetype>(name_bytes.size())).contains(query, Qt::CaseInsensitive)) {
                if (matches.size() == maximum_search_results) {
                    more_matches = true;
                    break;
                }
                auto display_byte_count = min(name_bytes.size(), maximum_displayed_name_bytes);
                auto display_name = QString::fromUtf8(reinterpret_cast<char const*>(name_bytes.data()), static_cast<qsizetype>(display_byte_count));
                if (name_bytes.size() > maximum_displayed_name_bytes)
                    display_name += QObject::tr("… [name truncated]");
                matches.append({
                    .id = candidate_id,
                    .label = ui_formatted("{} ({} tabs) [#{}]", display_name, candidate->descendant_count, candidate_id.value),
                });
            }

            if (frame.depth >= maximum_stack_depth) {
                if (model.child_count(m_logical_window_id, candidate_id) > 0) {
                    depth_limit_reached = true;
                    break;
                }
                continue;
            }
            auto child_depth = frame.depth + 1;
            traversal.append({
                .parent_stack = candidate_id,
                .child_count = model.child_count(m_logical_window_id, candidate_id),
                .page_items = {},
                .page_cursor = 0,
                .depth = child_depth,
            });
        }

        QMenu matching_stacks(this);
        matching_stacks.setObjectName("MatchingStacksMenu");
        Optional<WebView::StackId> chosen_stack;
        for (auto const& match : matches) {
            auto* action = matching_stacks.addAction(match.label);
            action->setData(QVariant::fromValue<qlonglong>(match.id.value));
            QObject::connect(action, &QAction::triggered, &matching_stacks, [&chosen_stack, id = match.id] { chosen_stack = id; });
        }
        if (matches.is_empty()) {
            StringView notice_text = "No matching stacks"sv;
            if (scan_limit_reached)
                notice_text = "Search stopped at its 100,000-node limit; results may be incomplete"sv;
            else if (depth_limit_reached)
                notice_text = "Search stopped at its maximum supported nesting depth; results may be incomplete"sv;
            else if (traversal_incomplete)
                notice_text = "Search could not complete the current stack traversal"sv;
            auto* notice = matching_stacks.addAction(translated_ui_text(notice_text));
            notice->setEnabled(false);
        }
        if (more_matches) {
            auto* refine_notice = matching_stacks.addAction(QObject::tr("More than 100 matches; refine your search"));
            refine_notice->setEnabled(false);
        }
        if (scan_limit_reached && !matches.is_empty()) {
            auto* scan_limit_notice = matching_stacks.addAction(QObject::tr("Search stopped at its 100,000-node limit; results may be incomplete"));
            scan_limit_notice->setEnabled(false);
        }
        if (depth_limit_reached && !matches.is_empty()) {
            auto* depth_limit_notice = matching_stacks.addAction(QObject::tr("Search stopped at its maximum supported nesting depth; results may be incomplete"));
            depth_limit_notice->setEnabled(false);
        }
        if (traversal_incomplete && !matches.is_empty()) {
            auto* traversal_notice = matching_stacks.addAction(QObject::tr("Search could not complete the current stack traversal"));
            traversal_notice->setEnabled(false);
        }
        if (oversized_name_skipped) {
            auto* name_limit_notice = matching_stacks.addAction(QObject::tr("Some stack names exceeded the 4,096-byte search limit and were skipped"));
            name_limit_notice->setEnabled(false);
        }
        matching_stacks.exec(QCursor::pos());
        if (!chosen_stack.has_value())
            return;

        auto const* destination = model.stack(chosen_stack.value());
        if (!destination || destination->window_id != m_logical_window_id)
            return;
        Vector<WebView::ModelItemId> movable_items;
        for (auto id : effective_ids) {
            auto const* record = model.tab(id);
            if (!record || record->window_id != m_logical_window_id || record->pinned)
                continue;
            if (record->parent_stack == chosen_stack.value())
                continue;
            movable_items.append(WebView::ModelItemId::tab(id));
        }
        if (movable_items.is_empty())
            return;
        auto children = model.children(m_logical_window_id, chosen_stack.value());
        auto moved = model.move_items(movable_items, m_logical_window_id, chosen_stack.value(), children.size());
        if (moved.is_error())
            report_error("add the tab to the searched stack"sv, moved.error());
        else
            persist_stack_mutation();
    } else if (create_stack && selected == create_stack) {
        // No dialog: the stack header is editable; Enter or click-out saves the name.
        auto result = create_stack_for_tab(tab_id, ak_string_from_qstring(initial_tab_title));
        if (result.is_error())
            report_error("create a stack"sv, result.error());
        else
            start_stack_name_edit(result.release_value());
    } else if (create_stack_from_selection && selected == create_stack_from_selection) {
        auto result = create_stack_from_tabs(AK::move(effective_ids), ak_string_from_qstring(initial_selection_stack_title));
        if (result.is_error())
            report_error("create a stack from the selected tabs"sv, result.error());
        else
            start_stack_name_edit(result.release_value());
    } else if (selected == remove_stack) {
        auto const* current_record = model.tab(tab_id);
        if (!current_record || current_record->window_id != m_logical_window_id || !current_record->parent_stack.has_value())
            return;
        auto affected_stack_ancestors = stack_ancestors(current_record->parent_stack);
        auto root_items = model.children(m_logical_window_id);
        auto result = model.move_items({ WebView::ModelItemId::tab(tab_id) }, m_logical_window_id, {}, root_items.size(), true);
        if (result.is_error()) {
            report_error("remove the tab from its stack"sv, result.error());
        } else {
            (void)normalize_stack_ancestors_after_membership_change(affected_stack_ancestors);
            persist_stack_mutation();
        }
    } else if (selected == close && current_tab_is_present()) {
        if (auto current_index = m_tabs_container->index_of(tab_id); current_index.has_value())
            request_to_close_tab(static_cast<int>(current_index.value()));
    } else if (selected == reopen_closed)
        Application::the().reopen_recently_closed_tab(this);
    else if (selected == close_left || selected == close_right || selected == close_others) {
        if (!current_tab_is_present())
            return;
        Vector<WebView::SessionTabId> targets;
        if (selected == close_left)
            targets = AK::move(close_left_ids);
        else if (selected == close_right)
            targets = AK::move(close_right_ids);
        else
            targets = AK::move(close_other_ids);
        request_close_tabs(AK::move(targets), tab_id);
    }
}

bool BrowserWindow::show_tab_context_menu(Tab& tab, QPoint position)
{
    if (tab.window() != this)
        return false;
    auto tab_id = tab.session_tab_id();
    if (!tab_id.has_value())
        return false;
    auto index = m_tabs_container->index_of(*tab_id);
    if (!index.has_value() || m_tabs_container->tab(*index) != &tab)
        return false;
    auto const* record = session().tab_model().tab(*tab_id);
    if (!record || record->window_id != m_logical_window_id)
        return false;
    show_model_item_context_menu(WebView::ModelItemId::tab(*tab_id), position);
    return true;
}

Tab* BrowserWindow::tab_host_for_id(WebView::SessionTabId id) const
{
    auto index = m_tabs_container->index_of(id);
    return index.has_value() ? m_tabs_container->tab(*index) : nullptr;
}

Tab* BrowserWindow::try_materialize_tab(WebView::SessionTabId id)
{
    if (hibernation_tab_is_blocked(id))
        return nullptr;
    auto* tab = tab_host_for_id(id);
    auto const* record = m_session->tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id || !m_session_window_id.has_value())
        return nullptr;
    if (!tab) {
        if (record->lifecycle == WebView::TabLifecycle::Failed)
            return nullptr;
        tab = &materialize_tab(id);
        sync_session_tab_order();
    }
    if (!tab->is_loaded()) {
        if (!begin_tab_host_materialization(id))
            return nullptr;
        tab->ensure_loaded();
    }
    return tab;
}

Tab* BrowserWindow::wake_hibernated_tab(WebView::SessionTabId id)
{
    auto const* record = m_session->tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id || record->lifecycle != WebView::TabLifecycle::Hibernated)
        return nullptr;
    if (hibernation_tab_is_blocked(id)) {
        statusBar()->showMessage(QObject::tr("The tab is already being safely released or restored"), 5000);
        return nullptr;
    }
    return try_materialize_tab(id);
}

bool BrowserWindow::retry_candidate_wake(WebView::SessionTabId id)
{
    auto* failed_tab = tab_host_for_id(id);
    auto const* record = m_session->tab_model().tab(id);
    if (!failed_tab || !failed_tab->is_loaded() || !record || record->window_id != m_logical_window_id
        || record->lifecycle != WebView::TabLifecycle::Failed
        || (hibernation_tab_is_blocked(id) && !failed_tab->view().candidate_wake_retry_ready()))
        return false;

    auto expected_identity = m_session->logical_tab_identity(id);
    if (expected_identity.is_error() || !expected_identity.value().has_value()
        || failed_tab->view().logical_tab_identity() != expected_identity.value())
        return false;
    auto index = m_tabs_container->index_of(id);
    if (!index.has_value())
        return false;
    if (record->generation == NumericLimits<u64>::max())
        return false;
    if (!failed_tab->view().retire_candidate_wake_for_retry())
        return false;
    if (!begin_tab_host_materialization(id, true))
        return false;
    bool was_current = failed_tab == m_current_tab;
    auto title = qstring_from_ak_string(record->title);
    if (title.isEmpty())
        title = qstring_from_ak_string(record->url.serialize());
    DeferredTab deferred {
        .session_tab_id = id,
        .url = record->url,
        .title = title,
        .favicon = failed_tab->favicon(),
    };
    auto* replacement = new Tab(this, AK::move(deferred));
    replacement->set_logical_tab_id(id);
    replacement->set_session_tab_id(id);
    replacement->set_pinned(record->pinned);
    replacement->set_display_title_override(record->display_title_override);
    initialize_tab(replacement);

    if (was_current)
        set_current_tab(nullptr);
    uninitialize_tab(failed_tab);
    auto* retired = m_tabs_container->take_tab(*index);
    VERIFY(retired == failed_tab);
    m_tabs_container->insert_tab(*index, replacement, title);
    retired->deleteLater();

    // The retry is explicit and starts exactly one fresh Hub candidate probe. A failed probe
    // remains FailedClosed and offers Retry Restore again; it never falls back to URL navigation.
    if (was_current)
        set_current_tab(replacement);
    else if (!try_materialize_tab(id))
        return false;
    return true;
}

Optional<WebView::SessionTabId> BrowserWindow::tab_id_at_index(int index) const
{
    if (index < 0)
        return {};
    return m_tabs_container->id_at_index(static_cast<size_t>(index));
}

Tab* BrowserWindow::tab_at(int index) const
{
    if (index < 0 || index >= m_tabs_container->count())
        return nullptr;
    return m_tabs_container->tab(index);
}

URL::URL BrowserWindow::logical_tab_url_at(int index) const
{
    auto id = tab_id_at_index(index);
    auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
    return record ? record->url : URL::URL {};
}

String BrowserWindow::logical_tab_title_at(int index) const
{
    auto id = tab_id_at_index(index);
    auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
    if (!record)
        return {};
    return record->display_title_override.value_or(record->title);
}

bool BrowserWindow::logical_tab_is_pinned_at(int index) const
{
    auto id = tab_id_at_index(index);
    auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
    return record && record->pinned;
}

Tab& BrowserWindow::materialize_tab(WebView::SessionTabId id)
{
    if (auto* existing = tab_host_for_id(id)) {
        return *existing;
    }
    auto const* record = m_session->tab_model().tab(id);
    VERIFY(record && record->window_id == m_logical_window_id);
    auto url = record->url;
    auto title = qstring_from_ak_string(record->title);
    QIcon favicon;
    auto history_entry = history_entry_for_url(url);
    if (history_entry.has_value()) {
        if (history_entry->title.has_value())
            title = qstring_from_ak_string(*history_entry->title);
        if (history_entry->favicon_png.has_value())
            favicon = favicon_from_png(history_entry->favicon_png->bytes(), TAB_ICON_SIZE);
    }
    if (title.isEmpty())
        title = qstring_from_ak_string(url.serialize());
    DeferredTab deferred_tab {
        .session_tab_id = id,
        .url = url,
        .title = title,
        .favicon = favicon,
    };
    auto* tab = new Tab(this, AK::move(deferred_tab));
    tab->set_logical_tab_id(id);
    tab->set_session_tab_id(id);
    tab->set_pinned(record->pinned);
    initialize_tab(tab);
    auto index = tab_count();
    m_tabs_container->insert_tab(index, tab, tab->title());
    tab_title_changed(index, tab->title());
    persist_tab_model_snapshot();
    return *tab;
}

bool BrowserWindow::begin_tab_host_materialization(WebView::SessionTabId id, bool allow_failed_retry)
{
    auto const* record = m_session->tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id) {
        warnln("Tab {} cannot start: {} (window {})", id, record ? "its model row belongs to another window" : "it has no model row", m_logical_window_id);
        return false;
    }
    if (record->lifecycle == WebView::TabLifecycle::Loading || record->lifecycle == WebView::TabLifecycle::Live)
        return true;
    if (record->lifecycle == WebView::TabLifecycle::Hibernating
        || (record->lifecycle == WebView::TabLifecycle::Failed && !allow_failed_retry)) {
        warnln("Tab {} cannot start: its lifecycle is busy ({})", id, static_cast<int>(record->lifecycle));
        return false;
    }
    if (record->lifecycle != WebView::TabLifecycle::Dormant
        && record->lifecycle != WebView::TabLifecycle::Hibernated
        && record->lifecycle != WebView::TabLifecycle::Failed) {
        warnln("Tab {} cannot start: its lifecycle is not a restorable one ({})", id, static_cast<int>(record->lifecycle));
        return false;
    }
    if (record->generation == NumericLimits<u64>::max()) {
        warnln("Tab {} cannot start: its model generation wrapped", id);
        return false;
    }
    auto updated = m_session->tab_model().update_lifecycle(id, WebView::TabLifecycle::Loading, record->generation, record->generation + 1);
    if (updated.is_error()) {
        warnln("Tab {} cannot start: its lifecycle could not be marked loading: {}", id, updated.error());
        return false;
    }
    return true;
}

void BrowserWindow::update_tab_lifecycle_from_view(Tab& tab)
{
    if (!tab.is_loaded() || tab.window() != this)
        return;
    auto id = tab.session_tab_id();
    if (!id.has_value())
        return;
    auto mapped_id = m_logical_id_by_tab.get(&tab);
    auto const* record = m_session->tab_model().tab(*id);
    if (!mapped_id.has_value() || mapped_id.value() != *id || !record || record->window_id != m_logical_window_id)
        return;

    // Terminal hibernation transitions belong to the Hub outcome callback. A late view-state
    // notification from the old source must not resurrect a Hibernating or Hibernated record.
    if (record->lifecycle == WebView::TabLifecycle::Hibernating || record->lifecycle == WebView::TabLifecycle::Hibernated
        || record->lifecycle == WebView::TabLifecycle::Failed)
        return;

    auto identity = m_session->logical_tab_identity(*id);
    auto expected_window_id = m_session_window_id.value_or(m_logical_window_id);
    auto view_window_id = tab.view().logical_window_id();
    bool binding_is_exact = !identity.is_error() && identity.value().has_value()
        && tab.view().logical_tab_identity() == identity.value()
        && view_window_id.has_value() && view_window_id.value() == expected_window_id;
    if (!binding_is_exact || tab.view().tab_restore_disposition() == WebView::TabRestoreDisposition::FailedClosed) {
        if (record->lifecycle == WebView::TabLifecycle::Loading)
            (void)m_session->tab_model().update_lifecycle(*id, WebView::TabLifecycle::Failed, record->generation, record->generation);
        return;
    }

    // The Hub owns candidate wake even after its one-shot initial restore has completed. It is
    // safe to publish Live only once that exact view is idle and still has the checked binding.
    if (tab.view().hibernation_status() != Hub::HibernationStatus::Idle)
        return;
    if (record->lifecycle == WebView::TabLifecycle::Dormant) {
        if (!begin_tab_host_materialization(*id))
            return;
        record = m_session->tab_model().tab(*id);
        if (!record)
            return;
    }
    if (record->lifecycle == WebView::TabLifecycle::Loading)
        (void)m_session->tab_model().update_lifecycle(*id, WebView::TabLifecycle::Live, record->generation, record->generation);
}

void BrowserWindow::initialize_tab_view(Tab* tab)
{
    QObject::connect(&tab->view(), &WebContentView::view_opened_on_retry, this, [this] {
        report_window_to_hub();
    });
    auto session_tab_id = tab->session_tab_id();
    VERIFY(session_tab_id.has_value());
    auto tab_id = session_tab_id.value();
    auto const* record = session().tab_model().tab(tab_id);
    VERIFY(record && record->window_id == m_logical_window_id);
    m_logical_id_by_tab.set(tab, tab_id);
    update_tab_lifecycle_from_view(*tab);

    QObject::connect(&tab->view(), &WebContentView::urls_dropped, this, [this, tab](auto& dropped_urls) {
        if (hibernation_tab_is_blocked(tab->logical_tab_id()))
            return;
        Vector<URL::URL> urls;
        for (auto const& dropped_url : dropped_urls) {
            if (auto url = ak_url_from_qurl(dropped_url); url.has_value())
                urls.append(url.release_value());
        }
        if (urls.is_empty())
            return;

        m_current_tab->view().load_from_user_input(urls[0]);

        for (size_t i = 1; i < urls.size(); ++i) {
            auto const& url = urls[i];
            if (WebView::is_url_handled_internally(url))
                (void)try_new_tab_from_url(url, Web::HTML::ActivateTab::No, TabLocation::end());
            else
                m_current_tab->view().open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
        }
    });

    tab->view().on_open_new_view = [this, tab](auto activate_tab, Web::HTML::WebViewHints hints, u64 hub_view_id) {
        if (hibernation_tab_is_blocked(tab->logical_tab_id()))
            return;
        if (hints.popup) {
            [[maybe_unused]] auto was_fullscreen = isFullScreen();
            fullscreen_mode().exit(FullscreenMode::ExitInitiatedBy::UI, tab);
            [[maybe_unused]] auto& popup_window = open_popup_window(hints, m_is_private, hub_view_id, *screen());
#if defined(AK_OS_MACOS)
            if (was_fullscreen && !isFullScreen())
                raise_window_after_fullscreen_exit(popup_window, *this);
#endif
        } else {
            create_new_tab(activate_tab, hub_view_id, TabLocation::related_to(tab->logical_tab_id()));
        }
    };
}

BrowserWindow& BrowserWindow::open_popup_window(Web::HTML::WebViewHints const& hints, WebView::IsPrivate is_private, u64 hub_view_id, QScreen const& opener_screen)
{
    auto cascaded_configuration = Application::the().configuration_for_new_window();
    WindowConfiguration configuration {
        .x = hints.screen_x.has_value() ? hints.screen_x : cascaded_configuration.x,
        .y = hints.screen_y.has_value() ? hints.screen_y : cascaded_configuration.y,
    };
    return Application::the().new_window({}, configuration, IsPopupWindow::Yes, is_private, hub_view_id, ShowWindow::Yes, {}, [&](BrowserWindow& window) {
        window.place_popup_window(hints, opener_screen);
    });
}

void BrowserWindow::uninitialize_tab(Tab* tab)
{
    m_logical_id_by_tab.remove(tab);
    QObject::disconnect(tab, nullptr, this, nullptr);
    if (tab->is_loaded())
        QObject::disconnect(&tab->view(), nullptr, this, nullptr);
}

void BrowserWindow::move_tab_to_window(int index, BrowserWindow& target_window, int target_index, Web::HTML::ActivateTab activate_tab)
{
    auto batch = batch_reports_to_hub();
    auto target_batch = target_window.batch_reports_to_hub();
    if (index < 0 || index >= tab_count())
        return;

    if (&target_window == this) {
        if (target_index > index)
            --target_index;
        target_index = clamp(target_index, 0, tab_count() - 1);
        move_tab(index, target_index);
        return;
    }
    if (is_private() != target_window.is_private() || &session() != &target_window.session())
        return;
    if (m_logical_window_id != m_tabs_container->window_id()
        || target_window.m_logical_window_id != target_window.m_tabs_container->window_id())
        return;
    if (target_index < 0 || target_index > target_window.tab_count())
        return;
    if (!m_session_window_id.has_value() || !target_window.m_session_window_id.has_value()
        || !m_untracked_tab_ids.is_empty() || !target_window.m_untracked_tab_ids.is_empty())
        return;

    auto id = tab_id_at_index(index);
    if (!id.has_value())
        return;
    if (hibernation_tab_is_blocked(*id) || target_window.hibernation_tab_is_blocked(*id)) {
        statusBar()->showMessage(QObject::tr("This tab is being saved safely and cannot move yet"), 5000);
        return;
    }
    auto& model = m_session->tab_model();
    auto const* source_record = model.tab(*id);
    if (!source_record || source_record->window_id != m_logical_window_id || source_record->parent_stack.has_value() || source_record->pinned)
        return;

    auto source_roots = model.children(m_logical_window_id);
    auto old_root_index = source_roots.find_first_index(WebView::ModelItemId::tab(*id));
    if (!old_root_index.has_value())
        return;
    auto target_roots = model.children(target_window.m_logical_window_id);
    size_t target_pinned_root_count = 0;
    for (auto root : target_roots) {
        if (root.kind != WebView::ModelItemId::Kind::Tab)
            break;
        auto const* record = model.tab(root.value);
        if (!record || !record->pinned)
            break;
        ++target_pinned_root_count;
    }
    Optional<size_t> target_root_index;
    if (target_index == target_window.tab_count()) {
        target_root_index = target_roots.size();
    } else if (target_index == 0) {
        target_root_index = target_pinned_root_count;
    } else {
        auto next_leaf = target_window.tab_id_at_index(target_index);
        if (!next_leaf.has_value())
            return;
        auto const* next_record = model.tab(*next_leaf);
        if (!next_record)
            return;
        Optional<WebView::StackId> next_root_stack = next_record->parent_stack;
        while (next_root_stack.has_value()) {
            auto const* stack = model.stack(*next_root_stack);
            if (!stack)
                return;
            if (!stack->parent_stack.has_value())
                break;
            next_root_stack = stack->parent_stack;
        }
        auto root_item = next_root_stack.has_value() ? WebView::ModelItemId::stack(*next_root_stack) : WebView::ModelItemId::tab(*next_leaf);
        auto root_index = target_roots.find_first_index(root_item);
        if (!root_index.has_value())
            return;
        if (next_root_stack.has_value()) {
            auto previous_leaf = target_window.tab_id_at_index(target_index - 1);
            if (!previous_leaf.has_value())
                return;
            auto const* previous_record = model.tab(*previous_leaf);
            if (!previous_record)
                return;
            Optional<WebView::StackId> previous_root_stack = previous_record->parent_stack;
            while (previous_root_stack.has_value()) {
                auto const* stack = model.stack(*previous_root_stack);
                if (!stack)
                    return;
                if (!stack->parent_stack.has_value())
                    break;
                previous_root_stack = stack->parent_stack;
            }
            if (previous_root_stack == next_root_stack)
                return;
        }
        target_root_index = max(root_index.value(), target_pinned_root_count);
    }

    auto* tab = m_tabs_container->tab(index);
    if (!tab || tab->session_tab_id() != id)
        return;

    if (auto result = flush_live_tab_model_snapshot(); result.is_error()) {
        statusBar()->showMessage(QObject::tr("The source stack metadata could not be saved before tab transfer"), 8000);
        return;
    }
    if (auto result = target_window.flush_live_tab_model_snapshot(); result.is_error()) {
        statusBar()->showMessage(QObject::tr("The destination stack metadata could not be saved before tab transfer"), 8000);
        return;
    }
    auto expected_source_snapshot = m_session->load_tab_model_stack_snapshot(m_logical_window_id);
    auto expected_target_snapshot = m_session->load_tab_model_stack_snapshot(target_window.m_logical_window_id);
    if (expected_source_snapshot.is_error() || expected_target_snapshot.is_error()
        || !expected_source_snapshot.value().has_value() || !expected_target_snapshot.value().has_value()) {
        statusBar()->showMessage(QObject::tr("Persisted stack metadata is unavailable for an atomic tab move"), 8000);
        return;
    }
    auto source_snapshot_result = WebView::TabModelStackSnapshot::decode(expected_source_snapshot.value()->bytes_as_string_view());
    auto target_snapshot_result = WebView::TabModelStackSnapshot::decode(expected_target_snapshot.value()->bytes_as_string_view());
    if (source_snapshot_result.is_error() || target_snapshot_result.is_error()) {
        statusBar()->showMessage(QObject::tr("A window's saved stack metadata is invalid"), 8000);
        return;
    }
    auto source_snapshot = source_snapshot_result.release_value();
    auto target_snapshot = target_snapshot_result.release_value();

    Vector<WebView::SessionTabId> source_tabs_before;
    Vector<WebView::SessionTabId> target_tabs_before;
    source_tabs_before.ensure_capacity(static_cast<size_t>(tab_count()));
    target_tabs_before.ensure_capacity(static_cast<size_t>(target_window.tab_count()));
    for (int tab_index = 0; tab_index < tab_count(); ++tab_index) {
        auto tab_id = tab_id_at_index(tab_index);
        if (!tab_id.has_value())
            return;
        source_tabs_before.append(*tab_id);
    }
    for (int tab_index = 0; tab_index < target_window.tab_count(); ++tab_index) {
        auto tab_id = target_window.tab_id_at_index(tab_index);
        if (!tab_id.has_value())
            return;
        target_tabs_before.append(*tab_id);
    }
    auto native_tab_index = m_tabs_container->index_of(*id);
    if (!native_tab_index.has_value() || m_tabs_container->tab(*native_tab_index) != tab)
        return;
    auto source_snapshot_order = source_snapshot.ordered_tab_ids();
    auto target_snapshot_order = target_snapshot.ordered_tab_ids();
    if (source_snapshot_order.is_error() || target_snapshot_order.is_error()
        || source_snapshot_order.value() != source_tabs_before || target_snapshot_order.value() != target_tabs_before) {
        statusBar()->showMessage(QObject::tr("A window's native order changed while tab transfer was prepared"), 8000);
        return;
    }

    auto moved_snapshot = move_root_item_in_stack_snapshots(source_snapshot, target_snapshot, WebView::ModelItemId::tab(*id), *target_root_index);
    if (moved_snapshot.is_error() || moved_snapshot.value().moved_tab_ids.size() != 1 || moved_snapshot.value().moved_tab_ids[0] != *id) {
        statusBar()->showMessage(QObject::tr("The tab's saved stack metadata could not be moved safely"), 8000);
        return;
    }
    bool activate = activate_tab == Web::HTML::ActivateTab::Yes || !target_window.m_current_tab;
    bool target_tile_layout_was_cleared = false;
    if (activate && target_snapshot.tiling.has_value() && target_snapshot.tiling->focused_tab != *id) {
        target_snapshot.tiling.clear();
        target_tile_layout_was_cleared = true;
    }
    auto source_tabs_after = source_snapshot.ordered_tab_ids();
    auto target_tabs_after = target_snapshot.ordered_tab_ids();
    auto encoded_source = source_snapshot.encode();
    auto encoded_target = target_snapshot.encode();
    if (source_tabs_after.is_error() || target_tabs_after.is_error() || encoded_source.is_error() || encoded_target.is_error()) {
        statusBar()->showMessage(QObject::tr("The resulting tab placement is invalid"), 8000);
        return;
    }
    auto source_order_after = source_tabs_after.release_value();
    auto target_order_after = target_tabs_after.release_value();

    auto source_active_after = model.active_tab(m_logical_window_id);
    bool was_current = tab == m_current_tab;
    if (source_active_after == id) {
        Optional<WebView::SessionTabId> fallback;
        for (auto candidate : source_order_after) {
            if (candidate != *id) {
                fallback = candidate;
                break;
            }
        }
        source_active_after = fallback;
    }
    auto target_active_after = activate ? Optional<WebView::SessionTabId> { *id } : model.active_tab(target_window.m_logical_window_id);
    SessionStore::StackTransfer transfer {
        .source_window_id = m_logical_window_id,
        .target_window_id = target_window.m_logical_window_id,
        .moved_tab_ids = Vector<WebView::SessionTabId> { *id },
        .source_tabs_before = AK::move(source_tabs_before),
        .target_tabs_before = AK::move(target_tabs_before),
        .source_tabs_after = source_order_after,
        .target_tabs_after = target_order_after,
        .source_active_tab_after = source_active_after,
        .target_active_tab_after = target_active_after,
        .expected_source_stack_snapshot = expected_source_snapshot.value(),
        .expected_target_stack_snapshot = expected_target_snapshot.value(),
        .source_stack_snapshot = encoded_source.release_value(),
        .target_stack_snapshot = encoded_target.release_value(),
    };
    if (auto persisted = m_session->transfer_tabs_with_stack_snapshots(AK::move(transfer)); persisted.is_error()) {
        statusBar()->showMessage(ui_formatted("Unable to transfer tab: {}", persisted.error()), 10000);
        return;
    }

    // A managed inspector is a second live tab, with its own drafts. Move it
    // through the normal verified transfer path after its owner has moved.
    QPointer<Tab> companion;
    if (tab->is_loaded() && !tab->url().serialize().starts_with_bytes("about:devtools"sv)) {
        if (auto identity = tab->view().logical_tab_identity(); identity.has_value()) {
            auto prefix = MUST(String::formatted("about:devtools?owner={}&", identity->incarnation));
            for_each_tab([&](Tab& candidate) {
                if (candidate.url().serialize().starts_with_bytes(prefix))
                    companion = &candidate;
            });
        }
    }
    bool redock = companion && m_tabs_container->is_tiled(*companion) && m_tabs_container->is_tiled(*tab);
    if (!source_snapshot.tiling.has_value() && m_tabs_container->tile_layout_snapshot().has_value())
        m_tabs_container->clear_tile_layout();
    if (target_tile_layout_was_cleared)
        target_window.m_tabs_container->clear_tile_layout();

    if (was_current)
        set_current_tab(nullptr);
    m_recently_used_tab_ids.remove_all_matching([&](auto candidate) { return candidate == *id; });
    auto model_move = model.move_items({ WebView::ModelItemId::tab(*id) }, target_window.m_logical_window_id, {}, *target_root_index, activate);
    VERIFY(!model_move.is_error());

    QSignalBlocker source_signals(m_tabs_container->tab_bar());
    QSignalBlocker target_signals(target_window.m_tabs_container->tab_bar());
    auto source_index = m_tabs_container->index_of(*id);
    VERIFY(source_index.has_value());
    tab = m_tabs_container->take_tab(*source_index);
    VERIFY(tab);
    uninitialize_tab(tab);
    if (tab->is_loaded()) {
        auto identity = tab->view().logical_tab_identity().value_or(WebView::LogicalTabIdentity {});
        auto old_window_id = tab->view().logical_window_id().value_or(0);
        if (!tab->view().update_logical_tab_window(identity, old_window_id, target_window.m_logical_window_id))
            statusBar()->showMessage(QObject::tr("The tab moved, but its page window binding needs recovery"), 15000);
    }
    tab->setParent(&target_window);
    tab->set_window(target_window);
    if (tab->is_loaded())
        tab->view().finish_window_move();
    target_window.initialize_tab(tab);
    m_tab_favicons.remove(*id);
    auto new_index = target_order_after.find_first_index(*id);
    VERIFY(new_index.has_value());
    target_window.m_tabs_container->insert_tab(static_cast<int>(*new_index), tab, tab->title());
    VERIFY(!m_tabs_container->sync_tab_order(source_order_after).is_error());
    VERIFY(!target_window.m_tabs_container->sync_tab_order(target_order_after).is_error());
    if (activate)
        target_window.set_current_tab(tab);
    if (was_current && tab_count() > 0)
        this->activate_tab(min(index, tab_count() - 1));

    // As with stack transfers, the final index can be unchanged even though
    // the tab owning the address field has changed in both windows.
    m_tabs_container->refresh_current_tab_bindings();
    target_window.m_tabs_container->refresh_current_tab_bindings();
    source_signals.unblock();
    target_signals.unblock();
    if (companion) {
        QTimer::singleShot(0, this, [this, destination = QPointer<BrowserWindow>(&target_window), page = QPointer<Tab>(tab), companion, redock] {
            if (!destination || !page || !companion || destination->tab_index(page) < 0 || tab_index(companion) < 0)
                return;
            move_tab_to_window(tab_index(companion), *destination, destination->tab_count(), Web::HTML::ActivateTab::No);
            if (destination->tab_index(companion) < 0) {
                statusBar()->showMessage(QObject::tr("DevTools stayed in this window. The inspected tab has moved."), 5000);
                return;
            }
            if (redock && destination->current_tab() == page && page->is_loaded())
                Application::the().open_devtools_inspector(page->view().view_id(), true);
        });
    }
    if (tab_count() == 0)
        close();
}

void BrowserWindow::move_root_stack_to_window(WebView::StackId stack_id, BrowserWindow& target_window)
{
    auto batch = batch_reports_to_hub();
    auto target_batch = target_window.batch_reports_to_hub();
    constexpr size_t maximum_transferred_tabs = 10'000;
    constexpr size_t maximum_visited_items = 20'000;
    constexpr size_t maximum_stack_depth = 64;

    auto reject = [&](char const* reason) {
        statusBar()->showMessage(QObject::tr(reason), 8000);
    };
    if (&target_window == this || is_private() != target_window.is_private() || &session() != &target_window.session()) {
        reject("Moving a stack requires a different window in the same session");
        return;
    }
    if (m_logical_window_id != m_tabs_container->window_id() || target_window.m_logical_window_id != target_window.m_tabs_container->window_id()) {
        reject("A stack window changed while the drag was in progress");
        return;
    }
    if (!m_session_window_id.has_value() || !target_window.m_session_window_id.has_value()
        || !m_untracked_tab_ids.is_empty() || !target_window.m_untracked_tab_ids.is_empty()) {
        reject("Stack transfer requires both windows to be saved in the current session");
        return;
    }

    auto& model = m_session->tab_model();
    auto const* root_stack = model.stack(stack_id);
    if (!root_stack || root_stack->window_id != m_logical_window_id || root_stack->parent_stack.has_value()) {
        reject("Only a current root stack can move to another window");
        return;
    }
    if (root_stack->descendant_count == 0) {
        reject("An empty stack cannot be moved between windows");
        return;
    }
    if (root_stack->descendant_count > maximum_transferred_tabs) {
        reject("This stack is too large to move in one operation");
        return;
    }

    constexpr size_t traversal_page_size = 128;
    auto source_root_count = model.child_count(m_logical_window_id);
    if (source_root_count > maximum_visited_items) {
        reject("This window is too wide to move a stack safely");
        return;
    }
    Optional<size_t> old_root_index;
    for (size_t offset = 0; offset < source_root_count;) {
        auto page = model.children_page(m_logical_window_id, {}, offset, min(traversal_page_size, source_root_count - offset));
        for (size_t index = 0; index < page.items.size(); ++index) {
            if (page.items[index] == WebView::ModelItemId::stack(stack_id)) {
                old_root_index = offset + index;
                break;
            }
        }
        if (old_root_index.has_value() || page.items.is_empty())
            break;
        offset += page.items.size();
    }
    if (!old_root_index.has_value()) {
        reject("The source stack no longer has a root position");
        return;
    }

    struct PendingItem {
        WebView::ModelItemId id;
        size_t depth { 0 };
    };
    Vector<PendingItem> pending { { WebView::ModelItemId::stack(stack_id), 0 } };
    Vector<WebView::SessionTabId> moved_tabs;
    moved_tabs.ensure_capacity(root_stack->descendant_count);
    size_t visited_items = 0;
    size_t scheduled_items = 1;
    while (!pending.is_empty()) {
        auto entry = pending.take_last();
        if (++visited_items > maximum_visited_items || entry.depth > maximum_stack_depth) {
            reject("This stack exceeds the bounded cross-window move limits");
            return;
        }
        if (entry.id.kind == WebView::ModelItemId::Kind::Tab) {
            auto const* record = model.tab(entry.id.value);
            if (!record || record->window_id != m_logical_window_id || record->pinned) {
                reject("The stack contains a stale or pinned tab");
                return;
            }
            if (record->lifecycle == WebView::TabLifecycle::Loading || record->lifecycle == WebView::TabLifecycle::Hibernating || hibernation_tab_is_blocked(record->id)) {
                reject("Wait for loading or hibernation to finish before moving this stack");
                return;
            }
            moved_tabs.append(record->id);
            continue;
        }
        if (entry.id.kind != WebView::ModelItemId::Kind::Stack) {
            reject("The stack contains an invalid model item");
            return;
        }
        auto const* stack = model.stack({ entry.id.value });
        if (!stack || stack->window_id != m_logical_window_id) {
            reject("The stack tree changed during transfer");
            return;
        }
        auto child_count = model.child_count(m_logical_window_id, stack->id);
        if (child_count > maximum_visited_items - scheduled_items) {
            reject("This stack exceeds the bounded cross-window move limits");
            return;
        }
        scheduled_items += child_count;
        auto page_end = child_count;
        while (page_end > 0) {
            auto page_size = min(traversal_page_size, page_end);
            auto page_start = page_end - page_size;
            auto page = model.children_page(m_logical_window_id, stack->id, page_start, page_size);
            if (page.items.size() != page_size) {
                reject("The stack changed while its descendants were being checked");
                return;
            }
            for (size_t index = page.items.size(); index > 0; --index)
                pending.append({ page.items[index - 1], entry.depth + 1 });
            page_end = page_start;
        }
    }
    if (visited_items != scheduled_items || moved_tabs.is_empty() || moved_tabs.size() != root_stack->descendant_count) {
        reject("The stack changed while its descendants were being checked");
        return;
    }

    // The native Qt SessionStore and the two stack-only DTOs are the durable transaction. Nothing in
    // the live model or widget tree moves until both native windows and both DTOs have committed.
    if (auto result = flush_live_tab_model_snapshot(); result.is_error()) {
        reject("The source stack metadata could not be saved before transfer");
        return;
    }
    if (auto result = target_window.flush_live_tab_model_snapshot(); result.is_error()) {
        reject("The destination stack metadata could not be saved before transfer");
        return;
    }
    auto expected_source_snapshot = m_session->load_tab_model_stack_snapshot(m_logical_window_id);
    auto expected_target_snapshot = m_session->load_tab_model_stack_snapshot(target_window.m_logical_window_id);
    if (expected_source_snapshot.is_error() || expected_target_snapshot.is_error()
        || !expected_source_snapshot.value().has_value()) {
        reject("Persisted stack metadata is unavailable for an atomic transfer");
        return;
    }

    auto source_snapshot_result = WebView::TabModelStackSnapshot::decode(expected_source_snapshot.value()->bytes_as_string_view());
    if (source_snapshot_result.is_error()) {
        reject("The source window's saved stack metadata is invalid");
        return;
    }
    auto source_snapshot = source_snapshot_result.release_value();
    auto source_snapshot_order_before_result = source_snapshot.ordered_tab_ids();
    if (source_snapshot_order_before_result.is_error()) {
        reject("The source window's saved tab order is invalid");
        return;
    }
    auto source_snapshot_order_before = source_snapshot_order_before_result.release_value();
    WebView::TabModelStackSnapshot target_snapshot;
    if (expected_target_snapshot.value().has_value()) {
        auto decoded = WebView::TabModelStackSnapshot::decode(expected_target_snapshot.value()->bytes_as_string_view());
        if (decoded.is_error()) {
            reject("The destination window's saved stack metadata is invalid");
            return;
        }
        target_snapshot = decoded.release_value();
    } else {
        if (target_window.tab_count() != 0) {
            reject("The destination window's stack metadata is missing");
            return;
        }
        target_snapshot.window_id = target_window.m_logical_window_id;
    }
    auto target_snapshot_order_before_result = target_snapshot.ordered_tab_ids();
    if (target_snapshot_order_before_result.is_error()) {
        reject("The destination window's saved tab order is invalid");
        return;
    }
    auto target_snapshot_order_before = target_snapshot_order_before_result.release_value();

    auto moved_snapshot = move_root_item_in_stack_snapshots(source_snapshot, target_snapshot, WebView::ModelItemId::stack(stack_id), target_snapshot.root_children.size());
    if (moved_snapshot.is_error() || moved_snapshot.value().moved_tab_ids != moved_tabs) {
        reject("The saved stack subtree no longer matches the live window");
        return;
    }

    Vector<WebView::SessionTabId> source_tabs_before;
    Vector<WebView::SessionTabId> target_tabs_before;
    source_tabs_before.ensure_capacity(static_cast<size_t>(tab_count()));
    target_tabs_before.ensure_capacity(static_cast<size_t>(target_window.tab_count()));
    for (int index = 0; index < tab_count(); ++index) {
        auto id = tab_id_at_index(index);
        if (!id.has_value()) {
            reject("The source window changed while transfer was prepared");
            return;
        }
        source_tabs_before.append(*id);
    }
    for (int index = 0; index < target_window.tab_count(); ++index) {
        auto id = target_window.tab_id_at_index(index);
        if (!id.has_value()) {
            reject("The destination window changed while transfer was prepared");
            return;
        }
        target_tabs_before.append(*id);
    }
    for (auto id : moved_tabs) {
        m_recently_used_tab_ids.remove_all_matching([&](auto candidate) { return candidate == id; });
        auto source_index = m_tabs_container->index_of(id);
        if (!source_index.has_value() || !m_tabs_container->tab(*source_index)
            || m_tabs_container->tab(*source_index)->session_tab_id() != id) {
            reject("A transferred native tab widget is missing from the source window");
            return;
        }
    }
    auto source_tabs_after_result = source_snapshot.ordered_tab_ids();
    auto target_tabs_after_result = target_snapshot.ordered_tab_ids();
    if (source_tabs_after_result.is_error() || target_tabs_after_result.is_error()) {
        reject("The resulting stack order is invalid");
        return;
    }
    auto source_tabs_after = source_tabs_after_result.release_value();
    auto target_tabs_after = target_tabs_after_result.release_value();
    if (source_tabs_before != source_snapshot_order_before || target_tabs_before != target_snapshot_order_before) {
        reject("The source window order changed while transfer was prepared");
        return;
    }
    if (target_tabs_after.size() != target_tabs_before.size() + moved_tabs.size()) {
        reject("The destination stack metadata changed while transfer was prepared");
        return;
    }
    for (size_t index = 0; index < target_tabs_before.size(); ++index) {
        if (target_tabs_after[index] != target_tabs_before[index]) {
            reject("The destination stack metadata changed its existing tab order");
            return;
        }
    }
    for (size_t index = 0; index < moved_tabs.size(); ++index) {
        if (target_tabs_after[target_tabs_before.size() + index] != moved_tabs[index]) {
            reject("The destination stack metadata changed the moved tab order");
            return;
        }
    }

    auto source_active_after = model.active_tab(m_logical_window_id);
    if (source_active_after.has_value() && moved_tabs.contains_slow(*source_active_after))
        source_active_after = source_tabs_after.is_empty() ? Optional<WebView::SessionTabId> {} : Optional<WebView::SessionTabId> { source_tabs_after[0] };
    auto target_active_after = model.active_tab(target_window.m_logical_window_id);
    bool target_tile_layout_was_cleared = false;
    if (target_snapshot.tiling.has_value()
        && (!target_active_after.has_value() || target_snapshot.tiling->focused_tab != target_active_after.value())) {
        target_snapshot.tiling.clear();
        target_tile_layout_was_cleared = true;
    }
    auto encoded_source = source_snapshot.encode();
    auto encoded_target = target_snapshot.encode();
    if (encoded_source.is_error() || encoded_target.is_error()) {
        reject("The transferred stack metadata could not be encoded");
        return;
    }

    SessionStore::StackTransfer transfer {
        .source_window_id = m_logical_window_id,
        .target_window_id = target_window.m_logical_window_id,
        .moved_tab_ids = moved_tabs,
        .source_tabs_before = source_tabs_before,
        .target_tabs_before = target_tabs_before,
        .source_tabs_after = source_tabs_after,
        .target_tabs_after = target_tabs_after,
        .source_active_tab_after = source_active_after,
        .target_active_tab_after = target_active_after,
        .expected_source_stack_snapshot = expected_source_snapshot.value(),
        .expected_target_stack_snapshot = expected_target_snapshot.value(),
        .source_stack_snapshot = encoded_source.release_value(),
        .target_stack_snapshot = encoded_target.release_value(),
    };
    if (auto persisted = m_session->transfer_tabs_with_stack_snapshots(AK::move(transfer)); persisted.is_error()) {
        statusBar()->showMessage(ui_formatted("Unable to transfer stack: {}", persisted.error()), 10000);
        return;
    }

    if (!source_snapshot.tiling.has_value() && m_tabs_container->tile_layout_snapshot().has_value())
        m_tabs_container->clear_tile_layout();
    if (target_tile_layout_was_cleared)
        target_window.m_tabs_container->clear_tile_layout();

    bool was_current = m_current_tab && moved_tabs.contains_slow(m_current_tab->logical_tab_id());
    if (was_current)
        set_current_tab(nullptr);

    auto model_move = model.move_items({ WebView::ModelItemId::stack(stack_id) }, target_window.m_logical_window_id, {}, model.child_count(target_window.m_logical_window_id), true);
    VERIFY(!model_move.is_error());

    QSignalBlocker source_signals(m_tabs_container->tab_bar());
    QSignalBlocker target_signals(target_window.m_tabs_container->tab_bar());
    for (auto id : moved_tabs) {
        m_recently_used_tab_ids.remove_all_matching([&](auto candidate) { return candidate == id; });
        auto source_index = m_tabs_container->index_of(id);
        VERIFY(source_index.has_value());
        auto* tab = m_tabs_container->take_tab(*source_index);
        VERIFY(tab);
        uninitialize_tab(tab);
        if (tab->is_loaded()) {
            auto identity = tab->view().logical_tab_identity().value_or(WebView::LogicalTabIdentity {});
            auto old_window_id = tab->view().logical_window_id().value_or(0);
            if (!tab->view().update_logical_tab_window(identity, old_window_id, target_window.m_logical_window_id)) {
                statusBar()->showMessage(QObject::tr("The stack moved, but a page's window binding needs recovery"), 15000);
            }
        }
        tab->setParent(&target_window);
        tab->set_window(target_window);
        if (tab->is_loaded())
            tab->view().finish_window_move();
        target_window.initialize_tab(tab);
        m_tab_favicons.remove(id);
        auto target_index = target_tabs_after.find_first_index(id);
        VERIFY(target_index.has_value());
        target_window.m_tabs_container->insert_tab(static_cast<int>(*target_index), tab, tab->title());
    }
    VERIFY(!m_tabs_container->sync_tab_order(source_tabs_after).is_error());
    VERIFY(!target_window.m_tabs_container->sync_tab_order(target_tabs_after).is_error());

    if (was_current && tab_count() > 0)
        activate_tab(0);
    if (!target_window.m_current_tab && target_window.tab_count() > 0)
        target_window.activate_tab(0);

    // The blocked insertions may leave either QTabBar on the same numeric current index.
    // Explicitly run the normal binding path once for each final window selection.
    m_tabs_container->refresh_current_tab_bindings();
    target_window.m_tabs_container->refresh_current_tab_bindings();
    source_signals.unblock();
    target_signals.unblock();
    if (tab_count() == 0)
        close();
}

BrowserWindow& BrowserWindow::detach_tab_to_new_window(int index, QPoint global_position, DetachedWindowFollowsPointer follows_pointer)
{
    VERIFY(index >= 0 && index < tab_count());

    // NB: A window that follows the pointer can't be maximized, so it takes the size this window has when restored.
    auto size = follows_pointer == DetachedWindowFollowsPointer::Yes && isMaximized() ? normalGeometry().size() : this->size();
    WindowConfiguration configuration {
        .x = Web::DevicePixels { global_position.x() - 160 },
        .y = Web::DevicePixels { global_position.y() - 18 },
        .width = Web::DevicePixels { size.width() },
        .height = Web::DevicePixels { size.height() },
        .maximized = follows_pointer == DetachedWindowFollowsPointer::No && isMaximized(),
    };

    auto& window = Application::the().new_window({}, configuration, IsPopupWindow::No, m_is_private, {}, ShowWindow::No);
    move_tab_to_window(index, window, 0);

    if (configuration.maximized == true)
        window.showMaximized();
    else
        window.show();

    window.activateWindow();
    window.raise();
    return window;
}

void BrowserWindow::set_failed_download_count(size_t count)
{
    // Failed downloads that are cleared or retried are no longer looked at.
    m_failed_download_count = count;
    m_acknowledged_failed_download_count = min(m_acknowledged_failed_download_count, count);
}

void BrowserWindow::acknowledge_failed_downloads()
{
    m_acknowledged_failed_download_count = m_failed_download_count;
    toolbar().update_downloads_button();
}

void BrowserWindow::set_current_tab(Tab* tab)
{
    if (m_inline_tab_address_target.has_value() && (!tab || tab->logical_tab_id() != m_inline_tab_address_target.value()))
        cancel_inline_tab_address_editor(m_inline_tab_address_target);
    if (tab && hibernation_tab_is_blocked(tab->logical_tab_id()))
        return;
    if (tab == m_current_tab)
        return;

    note_hibernation_user_activity();

    // A restored tab loads only once it's selected.
    if (tab && !tab->is_loaded() && !begin_tab_host_materialization(tab->logical_tab_id())) {
        statusBar()->showMessage(QObject::tr("This saved tab could not start safely"), 8000);
        return;
    }
    // NB: The Hub hears of a tab that loads as it is selected only once it is the current one.
    auto batch = batch_reports_to_hub();

    // A tab that waits to load, such as a restored tab, loads once it's selected.
    if (tab) {
        tab->ensure_loaded();
        Application::background_tab_loader().did_select_tab(*tab);
    }

    // What a tab's toolbar showed belongs to that tab, so it goes away with it however another tab is selected.
    if (m_current_tab) {
        note_tab_entered_background(m_current_tab->logical_tab_id());
        m_current_tab->close_popovers();
        if (!m_tabs_container->is_tiled(*m_current_tab))
            m_current_tab->view().set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
        m_current_tab->view().set_current_tab_of_window(false);
    }

    m_current_tab = tab;
    m_background_tabs_from_current_tab.clear();
    m_tabs_container->show_page_of(tab);
    update_extension_side_panel_header();

    if (m_current_tab) {
        m_current_tab->clear_attention();
        m_current_tab->view().set_system_visibility_state(Web::HTML::VisibilityState::Visible);
        auto id = m_current_tab->logical_tab_id();
        m_recently_used_tab_ids.remove_all_matching([&](auto candidate) { return candidate == id; });
        m_recently_used_tab_ids.append(id);
        m_tabs_container->set_current_tab(m_current_tab);
        (void)m_session->tab_model().select_tab(id);
        (void)m_session->tab_model().activate_tab(id);
        persist_tab_model_snapshot();
        m_current_tab->view().set_current_tab_of_window(true);

        if (auto session_tab_id = m_current_tab->session_tab_id(); session_tab_id.has_value())
            session().active_tab_changed(*session_tab_id);
    } else {
        m_tabs_container->set_current_index(-1);
        (void)session().tab_model().restore_window_state(m_logical_window_id, {}, {});
    }

    update_pointer_lock_toast();
    reposition_page_cards();
    Application::the().report_active_view();
    report_window_to_hub();
    update_audio_policy();
}

bool BrowserWindow::activate_local_tab_suggestion(WebView::LocalTabSuggestionTarget const& target)
{
    if (!m_session_window_id.has_value() || *m_session_window_id != target.window_id)
        return false;
    auto identity = session().logical_tab_identity(target.tab_id);
    if (identity.is_error() || !identity.value().has_value() || *identity.value() != target.tab_identity)
        return false;
    auto const* record = session().tab_model().tab(target.tab_id);
    if (!record || record->window_id != target.window_id || record->lifecycle == WebView::TabLifecycle::Failed || record->lifecycle == WebView::TabLifecycle::Hibernating)
        return false;
    for (int index = 0; index < tab_count(); ++index) {
        if (tab_id_at_index(index) == target.tab_id) {
            activate_tab(index);
            return m_current_tab && m_current_tab->session_tab_id() == target.tab_id;
        }
    }
    // A deferred tab is not required to have a QWidget host yet. Selection is exact and the ordinary native
    // materialization/wake path owns the resulting load.
    (void)session().tab_model().select_tab(target.tab_id);
    auto* tab = try_materialize_tab(target.tab_id);
    if (tab)
        set_current_tab(tab);
    return tab != nullptr;
}

int BrowserWindow::current_tab_index() const
{
    return m_tabs_container->current_index();
}

void BrowserWindow::show_page_card(PageCardSlot slot, QString const& title, QString const& text, Vector<PageCard::Button> buttons)
{
    auto& card = m_page_cards[to_underlying(slot)];
    if (card)
        card->deleteLater();
    card = new PageCard(*m_tabs_container, title, text, AK::move(buttons));
    QObject::connect(card, &QObject::destroyed, this, [this] {
        QTimer::singleShot(0, this, [this] { reposition_page_cards(); });
    });
    if (m_page_cards_view)
        m_page_cards_view->add_floating_surface(*card, WebContentView::FloatingSurfaceStay::UntilDismissed);
    card->show();
    // The shadow of a card follows where the card moves while it is shown, so the card only moves once it is.
    reposition_page_cards();
}

// The cards stack from the top of the page down, in the order of their slots.
void BrowserWindow::reposition_page_cards()
{
    static constexpr int CARD_SPACING = 10;

    // The cards float over the page of the current tab alone.
    auto* view = m_current_tab ? &m_current_tab->view() : nullptr;
    if (m_page_cards_view != view) {
        // NB: The toast floats over the page of the current tab too, so that the page surface steps aside for it.
        if (m_page_cards_view)
            m_page_cards_view->remove_floating_surface(*m_toast);
        if (view)
            view->add_floating_surface(*m_toast);
        for (auto& card : m_page_cards) {
            if (card && m_page_cards_view)
                m_page_cards_view->remove_floating_surface(*card);
            if (card && view)
                view->add_floating_surface(*card, WebContentView::FloatingSurfaceStay::UntilDismissed);
        }
        m_page_cards_view = view;
    }

    int top_offset = 0;
    for (auto& card : m_page_cards) {
        if (!card || !view)
            continue;
        card->reposition(*view, top_offset);
        top_offset += card->height() + CARD_SPACING;
    }
}

void BrowserWindow::activate_tab(int index)
{
    auto* tab = tab_at(index);
    if (!tab || hibernation_tab_is_blocked(tab->logical_tab_id()))
        return;
    set_current_tab(tab);
}

bool BrowserWindow::activate_logical_tab(WebView::SessionTabId id)
{
    auto const* record = session().tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id || !m_session_window_id.has_value() || hibernation_tab_is_blocked(id))
        return false;

    // Keep deferred loading inside set_current_tab's Hub reporting batch.
    auto* tab = tab_host_for_id(id);
    if (!tab) {
        if (record->lifecycle == WebView::TabLifecycle::Failed)
            return false;
        tab = &materialize_tab(id);
        sync_session_tab_order();
    }
    set_current_tab(tab);
    return m_current_tab == tab;
}

Tab* BrowserWindow::activate_tab_with_url(URL::URL const& url, URL::ExcludeFragment exclude_fragment)
{
    for (int index = 0; index < tab_count(); ++index) {
        auto id = tab_id_at_index(index);
        auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
        if (record && record->url.equals(url, exclude_fragment)) {
            activate_tab(index);
            return tab_at(index);
        }
    }
    return nullptr;
}

bool BrowserWindow::definitely_close_tab(int index, TabCloseKind close_kind)
{
    return close_tab(index, SessionStore::KeepForReopening::Yes, close_kind);
}

bool BrowserWindow::close_tab_for_extension(int index)
{
    return close_tab(index, SessionStore::KeepForReopening::Yes, TabCloseKind::Extension);
}

void BrowserWindow::close_tab_without_keeping_it(int index)
{
    (void)close_tab(index, SessionStore::KeepForReopening::No, TabCloseKind::Internal);
}

bool BrowserWindow::close_tab(int index, SessionStore::KeepForReopening keep_for_reopening, TabCloseKind close_kind)
{
    // The window's download prompt runs an event loop. Removing its last tab here
    // would leave an empty window if the user cancels the close.
    if (m_tabs_container->count() == 1 && m_is_deciding_on_downloads)
        return false;

    cancel_window_close_preflight();

    Function<void()> stop_downloads;
    auto preserve_empty_window = close_kind == TabCloseKind::User && Application::settings().tab_settings().keep_window_open_on_last_tab;
    if (m_tabs_container->count() == 1 && !preserve_empty_window) {
        QPointer weak_this { this };
        QPointer<Tab> tab_to_close = m_tabs_container->tab(index);
        stop_downloads = confirm_stopping_downloads();
        if (!stop_downloads || !weak_this || !tab_to_close)
            return false;

        index = tab_index(tab_to_close);
        if (index < 0)
            return false;
    }

    auto* tab = tab_at(index);
    if (!tab)
        return false;
    auto id = tab->session_tab_id();
    VERIFY(id.has_value());
    if (hibernation_tab_is_blocked(*id)) {
        statusBar()->showMessage(QObject::tr("This tab is being saved safely and cannot close yet"), 5000);
        return false;
    }
    auto logical_identity = session().logical_tab_identity(*id);
    if (logical_identity.is_error() || !logical_identity.value().has_value()) {
        statusBar()->showMessage(QObject::tr("This tab's saved identity could not be verified, so it was left open"), 8000);
        return false;
    }
    if (close_kind == TabCloseKind::Extension && (!tab->is_loaded() || tab->has_pending_close_request() || !tab->view().confirm_extension_close()))
        return false;
    auto batch = batch_reports_to_hub();
    bool was_current = tab == m_current_tab;
    auto const* closing_record = session().tab_model().tab(*id);
    auto affected_stack_ancestors = stack_ancestors(closing_record ? closing_record->parent_stack : Optional<WebView::StackId> {});
    // Resolve the successor while the original stack and its ancestors still exist.
    Optional<WebView::SessionTabId> return_target;
    if (was_current)
        return_target = close_return_target(*tab, affected_stack_ancestors);
    if (auto result = session().tab_closed({
            .tab_id = *id,
            .closed_at = UnixDateTime::now(),
            .keep_for_reopening = keep_for_reopening,
        });
        result.is_error()) {
        dbgln("Unable to record the closed tab in the session store: {}", result.error());
        return false;
    }
    if (stop_downloads && m_tabs_container->count() == 1)
        stop_downloads();
    bool forgotten = false;
    forgotten = HubConnection::the().forget_logical_tab_identity(m_is_private, logical_identity.value().value());
    if (!forgotten) {
        dbgln("Unable to forget the closed tab's Hub identity and saved candidate");
        statusBar()->showMessage(QObject::tr("The tab closed, but its saved page cleanup is still pending. It will not be restored into a reused tab ID."), 10000);
    }
    tab->clear_session_tab_id();
    m_tabs_container->begin_close_tab_chrome_transition();
    if (was_current)
        set_current_tab(nullptr);
    uninitialize_tab(tab);
    m_tabs_container->remove_tab(index);
    auto closed = session().tab_model().close_snapshot({ *id });
    if (closed.is_error())
        dbgln("Unable to remove the logical tab record: {}", closed.error());

    bool stack_topology_changed = prune_pending_stack_closes();
    if (!closed.is_error())
        stack_topology_changed |= normalize_stack_ancestors_after_membership_change(affected_stack_ancestors);
    // A pending Close Stack may have been dissolved when its last successful
    // member close left a single leaf. Drop that now-stale bookkeeping record.
    stack_topology_changed |= prune_pending_stack_closes();
    if (stack_topology_changed)
        persist_stack_mutation();
    else
        persist_tab_model_snapshot();
    m_tabs_container->finish_close_tab_chrome_transition();
    Application::the().update_reopen_recently_closed_actions();
    if (auto* hub = HubConnection::the_if_connected(); hub && is_private() == WebView::IsPrivate::No)
        hub->async_closed_tabs_changed();

    if (was_current && (tab_count() > 0 || return_target.has_value())) {
        if (return_target.has_value() && can_switch_to_tab(*return_target))
            activate_logical_tab(*return_target);
        if (!m_current_tab)
            activate_previous_usable_tab();
    }
    m_opener_by_tab.remove(*id);
    m_background_tabs_from_related_tab.remove(*id);
    m_recently_used_tab_ids.remove_all_matching([&](auto candidate) { return candidate == *id; });

    // The replacement tab must become current and finish any deferred initialization
    // before the removed QWidget is destroyed. Close can be reached from its own menu.
    tab->deleteLater();

    if (tab_count() == 0) {
        if (preserve_empty_window)
            open_new_tab();
        else
            close_after_checks();
    }

    return true;
}

static bool pinned_for_automatic_sleep(WebView::TabModel const& model, Tab const& tab)
{
    auto const* record = model.tab(tab.logical_tab_id());
    if (!record || tab.is_pinned() || record->pinned)
        return true;
    for (auto parent = record->parent_stack; parent.has_value();) {
        auto const* stack = model.stack(*parent);
        if (!stack || stack->pinned)
            return true;
        parent = stack->parent_stack;
    }
    return false;
}

// A discarded tab stands in the tab strip as one that a restored session hasn't loaded yet, which it is replaced with.
// Closing the tab's view closes its pages, and so lets the processes that hosted them exit if they host nothing else.
void BrowserWindow::discard_tab(Tab& tab, u64 generation)
{
    // NB: The Hub decides which tabs to discard. The user may have selected or pinned the tab while the request was on
    //     its way, or its window may have stopped keeping its history, which the Hub learns of soon after. A tab that
    //     reviews a report would lose the report, which only its page holds, and one with an unfinished edit of its
    //     address would lose the edit.
    auto index = tab_index(&tab);
    if (!tab.is_loaded())
        return;
    if (index < 0 || &tab == m_current_tab || pinned_for_automatic_sleep(m_session->tab_model(), tab) || !tab.may_be_discarded()) {
        tab.view().decline_discard(generation);
        return;
    }

    // NB: The Hub has the final say, as the tab may have started to do something the user would miss since it asked.
    auto discarded_tab_state_id = tab.view().keep_state_for_discarding(generation);
    if (!discarded_tab_state_id.has_value())
        return;

    auto history = tab.view().session_history_snapshot();
    if (!history.has_value()) {
        WebContentView::forget_state_of_discarded_tab(*discarded_tab_state_id);
        tab.view().decline_discard(generation);
        return;
    }

    DeferredTab deferred_tab {
        .session_tab_id = *tab.session_tab_id(),
        .url = tab.url(),
        .title = tab.title(),
        .favicon = tab.favicon(),
        .history = history.release_value(),
        .discarded_tab_state_id = discarded_tab_state_id,
        .allow_scripts_to_close = tab.view().allows_scripts_to_close(),
        .first_load = {},
    };
    auto* discarded_tab = new Tab(this, AK::move(deferred_tab));
    discarded_tab->set_needs_attention(tab.needs_attention());
    // NB: The tab that stands in for the discarded one takes its place among the tabs that the window and other tabs
    //     refer to, such as the background tabs opened from the current tab, which new ones open after.
    for (auto& background_tab : m_background_tabs_from_current_tab) {
        if (background_tab == &tab)
            background_tab = discarded_tab;
    }
    for (int i = 0; i < m_tabs_container->count(); ++i) {
        if (auto* other_tab = m_tabs_container->tab(i))
            other_tab->did_replace_tab(tab, *discarded_tab);
    }

    uninitialize_tab(&tab);
    {
        auto batch = batch_reports_to_hub();
        m_tabs_container->replace_tab(index, discarded_tab);
        report_window_to_hub();
    }
    initialize_tab(discarded_tab);
    tab_title_changed(index, discarded_tab->title());
    tab_favicon_changed(index, discarded_tab->favicon());
    tab.deleteLater();
}

// The current tab is unloaded once another tab is selected, which must not be one the process also hosts, as the tab
// would keep the process.
// NB: An unloaded tab is never selected for this, as nothing tells which process it would load into.
static Optional<int> tab_to_select_when_unloading(BrowserWindow& window, int index, Vector<u64> const& other_view_ids)
{
    auto is_hosted_elsewhere = [&](int candidate) {
        auto* tab = window.tab_at(candidate);
        return tab->is_loaded() && !other_view_ids.contains_slow(tab->view().view_id());
    };
    for (int distance = 1; distance < window.tab_count(); ++distance) {
        if (index + distance < window.tab_count() && is_hosted_elsewhere(index + distance))
            return index + distance;
        if (index - distance >= 0 && is_hosted_elsewhere(index - distance))
            return index - distance;
    }
    return {};
}

// A tab the process also hosts may be in any window, and is unloaded along with the tab the user picked.
static bool other_tab_may_be_unloaded(u64 view_id)
{
    auto* view = RemoteView::find(view_id);
    if (!view)
        return false;
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = as_if<BrowserWindow>(widget);
        if (!window)
            continue;
        if (auto* tab = window->tab_for_view(*view))
            return tab != window->current_tab() && tab->may_be_discarded();
    }
    return false;
}

Optional<Vector<u64>> BrowserWindow::other_tabs_to_unload_with(Tab& tab)
{
    auto index = tab_index(&tab);
    if (index < 0 || !tab.may_be_discarded())
        return {};
    auto other_view_ids = tab.view().other_tabs_to_unload_with();
    if (!other_view_ids.has_value())
        return {};
    // NB: The Hub doesn't know which tabs the UI keeps, so a peer that declines its discard would keep the process.
    for (auto view_id : *other_view_ids) {
        if (!other_tab_may_be_unloaded(view_id))
            return {};
    }
    if (&tab == m_current_tab && !tab_to_select_when_unloading(*this, index, *other_view_ids).has_value())
        return {};
    return other_view_ids;
}

// The user may unload a tab, and the other tabs of its process with it, to let the process exit. The Hub then discards
// them like the tabs it discards itself.
void BrowserWindow::unload_tab(Tab& tab)
{
    auto other_view_ids = other_tabs_to_unload_with(tab);
    if (!other_view_ids.has_value())
        return;
    if (&tab == m_current_tab)
        activate_tab(*tab_to_select_when_unloading(*this, tab_index(&tab), *other_view_ids));
    tab.view().unload_by_user();
}

void BrowserWindow::move_tab(int old_index, int new_index)
{
    auto id = tab_id_at_index(old_index);
    if (id.has_value() && hibernation_tab_is_blocked(*id))
        return;
    auto* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
    if (!record)
        return;

    auto pinned_count = pinned_tab_count();
    if (record->pinned)
        new_index = clamp(new_index, 0, pinned_count - 1);
    else
        new_index = clamp(new_index, pinned_count, tab_count() - 1);
    if (new_index != old_index)
        if (!m_session->tab_model().reorder(WebView::ModelItemId::tab(id.value()), static_cast<size_t>(new_index)).is_error())
            sync_session_tab_order();
    persist_tab_model_snapshot();
}

int BrowserWindow::pinned_tab_count() const
{
    int count = 0;
    for (int i = 0; i < tab_count(); ++i) {
        auto id = tab_id_at_index(i);
        auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
        if (record && record->pinned)
            ++count;
        else if (count > 0)
            break;
    }
    return count;
}

int BrowserWindow::constrain_insertion_index(int index, bool pinned) const
{
    auto pinned_count = pinned_tab_count();
    if (pinned)
        return clamp(index, 0, pinned_count);
    return clamp(index, pinned_count, tab_count());
}

void BrowserWindow::pin_tab(Tab& tab, Optional<int> pinned_index)
{
    if (hibernation_tab_is_blocked(tab.logical_tab_id()))
        return;
    auto index = tab_index(&tab);
    if (index < 0 || tab.is_pinned() || !tab.can_be_pinned())
        return;
    tab.set_pinned(true);
    auto result = set_tab_pin_in_current_strip(m_session->tab_model(), m_logical_window_id, tab.logical_tab_id(), true, pinned_index);
    if (result.is_error()) {
        tab.set_pinned(false);
        statusBar()->showMessage(ui_formatted("Unable to pin tab in the native tab order: {}", result.error()), 8000);
        return;
    }
    pinned_state_changed(tab);
    sync_session_tab_order();
    persist_tab_model_snapshot();
}

void BrowserWindow::unpin_tab(Tab& tab)
{
    if (hibernation_tab_is_blocked(tab.logical_tab_id()))
        return;
    auto index = tab_index(&tab);
    if (index < 0 || !tab.is_pinned())
        return;

    tab.set_pinned(false);
    auto result = set_tab_pin_in_current_strip(m_session->tab_model(), m_logical_window_id, tab.logical_tab_id(), false);
    if (result.is_error()) {
        tab.set_pinned(true);
        statusBar()->showMessage(ui_formatted("Unable to unpin tab in the native tab order: {}", result.error()), 8000);
        return;
    }
    pinned_state_changed(tab);
    sync_session_tab_order();
    persist_tab_model_snapshot();
}

void BrowserWindow::pinned_state_changed(Tab& tab)
{
    if (auto result = m_session->tab_model().set_pinned(tab.logical_tab_id(), tab.is_pinned()); result.is_error())
        dbgln("Unable to update logical tab pin state: {}", result.error());
    if (auto session_tab_id = tab.session_tab_id(); session_tab_id.has_value()) {
        if (auto result = session().tab_pinned_changed(*session_tab_id, tab.is_pinned()); result.is_error())
            dbgln("Unable to record the tab's pin in the session store: {}", result.error());
    }
    m_tabs_container->update();
}

void BrowserWindow::activate_first_unpinned_tab()
{
    if (auto first_unpinned = pinned_tab_count(); first_unpinned < tab_count())
        activate_tab(first_unpinned);
}

void BrowserWindow::register_window_with_session_store()
{
    auto session_window_id = session().window_opened();
    if (session_window_id.is_error()) {
        dbgln("Unable to register the new window with the session store: {}", session_window_id.error());
        statusBar()->showMessage(QObject::tr("This window cannot be recovered after a crash"), 10000);
        return;
    }

    m_session_window_id = session_window_id.value();
    m_logical_window_id = session_window_id.release_value();
}

Vector<WebView::SessionTabId> BrowserWindow::model_tab_order() const
{
    auto const& model = session().tab_model();
    Vector<SessionTabId> modeled_order;
    modeled_order.ensure_capacity(tab_count());
    auto append_children = [&](auto&& self, Optional<WebView::StackId> parent_stack) -> void {
        for (auto item : model.children(m_logical_window_id, parent_stack)) {
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                modeled_order.append(item.value);
                continue;
            }
            self(self, WebView::StackId { item.value });
        }
    };
    append_children(append_children, {});
    return modeled_order;
}

void BrowserWindow::sync_session_tab_order()
{
    if (!m_session_window_id.has_value())
        return;
    auto modeled_order = model_tab_order();
    if (modeled_order.size() != static_cast<size_t>(tab_count()))
        return;

    if (auto result = m_tabs_container->sync_tab_order(modeled_order); result.is_error()) {
        dbgln("Unable to synchronize native tab pages with the stack model: {}", result.error());
        return;
    }

    Vector<SessionTabId> tab_order;
    tab_order.ensure_capacity(m_tabs_container->count());
    for (int i = 0; i < m_tabs_container->count(); ++i) {
        auto* tab = m_tabs_container->tab(i);
        if (!tab || !tab->session_tab_id().has_value()) {
            dbgln("A native tab page has no session identity; refusing to persist its order");
            return;
        }
        tab_order.append(*tab->session_tab_id());
    }

    SessionStore::TabOrderChanged changed {
        .window_id = *m_session_window_id,
        .ordered_tabs = AK::move(tab_order),
    };
    session().tab_order_changed(AK::move(changed));
}

void BrowserWindow::report_window_to_hub(Optional<u64> moved_view_id)
{
    // NB: A window that closes says nothing after that. The Hub tells of a private window only to the extensions that run
    //     in private windows.
    if (m_reported_closing_to_hub || !m_tabs_container)
        return;
    // NB: A window that is not shown yet has no bounds of its own yet, so it is reported first as it shows.
    if (!isVisible() && !m_closing_for_hub)
        return;
    if (m_hub_report_batch_depth > 0 && !m_closing_for_hub) {
        m_hub_report_is_held_back = true;
        if (moved_view_id.has_value())
            m_held_back_moved_view_id = moved_view_id;
        return;
    }
    auto* hub = HubConnection::the_if_connected();
    if (!hub)
        return;
    auto report = report_without_tabs();
    report.is_popup = m_is_popup_window == IsPopupWindow::Yes;
    report.is_closing = m_closing_for_hub;
    report.is_private = m_is_private == WebView::IsPrivate::Yes;
    // NB: The Hub keeps no more tabs of a window than a report holds, so the report holds those that come first.
    auto count = min(static_cast<size_t>(m_tabs_container->count()), WebView::WindowReport::max_view_count);
    report.view_ids.ensure_capacity(count);
    for (size_t i = 0; i < count; ++i) {
        auto* tab = m_tabs_container->tab(static_cast<int>(i));
        report.view_ids.unchecked_append(tab && tab->is_loaded() && tab->view().view_id() ? Optional<u64> { tab->view().view_id() } : Optional<u64> {});
    }
    if (auto index = m_current_tab ? m_tabs_container->index_of(m_current_tab) : -1; index >= 0 && static_cast<size_t>(index) < count)
        report.current_index = static_cast<u32>(index);
    report.moved_view_id = moved_view_id;
    m_reported_closing_to_hub = m_closing_for_hub;
    hub->async_window_did_report(report);
}

void BrowserWindow::open_file()
{
    m_current_tab->open_file();
}

bool BrowserWindow::stack_has_protected_tabs(WebView::StackId stack_id) const
{
    auto const& model = session().tab_model();
    Vector<WebView::ModelItemId> pending = model.children(m_logical_window_id, stack_id);
    size_t visited = 0;
    while (!pending.is_empty()) {
        if (++visited > 100'000)
            return true;
        auto item = pending.take_last();
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto const* record = model.tab(item.value);
            if (!record || record->window_id != m_logical_window_id || record->pinned || hibernation_tab_is_blocked(item.value))
                return true;
            continue;
        }
        auto const* nested = model.stack({ item.value });
        if (!nested || nested->window_id != m_logical_window_id)
            return true;
        for (auto child : model.children(m_logical_window_id, nested->id))
            pending.append(child);
    }
    return false;
}

bool BrowserWindow::prune_empty_stack_subtree(WebView::StackId stack_id)
{
    auto& model = session().tab_model();
    auto const* stack = model.stack(stack_id);
    if (!stack || stack->window_id != m_logical_window_id || stack->descendant_count != 0)
        return false;

    auto children = model.children(m_logical_window_id, stack_id);
    for (auto child : children) {
        if (child.kind == WebView::ModelItemId::Kind::Tab)
            return false;
        (void)prune_empty_stack_subtree({ child.value });
    }
    if (model.child_count(m_logical_window_id, stack_id) != 0)
        return false;
    if (auto removed = model.ungroup_stack(stack_id); removed.is_error()) {
        dbgln("Unable to remove an empty stack after a membership change: {}", removed.error());
        return false;
    }
    return true;
}

bool BrowserWindow::prune_pending_stack_closes()
{
    bool changed = false;
    auto const& model = session().tab_model();
    m_pending_stack_closes.remove_all_matching([&](auto const& pending) {
        auto const* stack = model.stack(pending.stack_id);
        if (!stack || stack->window_id != m_logical_window_id)
            return true;
        if (any_of(pending.tab_ids, [&](auto id) { return model.tab(id) != nullptr; }))
            return false;
        changed |= prune_empty_stack_subtree(pending.stack_id);
        return true;
    });
    return changed;
}

Vector<WebView::StackId> BrowserWindow::stack_ancestors(Optional<WebView::StackId> stack_id) const
{
    auto const& model = session().tab_model();
    Vector<WebView::StackId> ancestors;
    auto maximum_depth = model.stack_count() + 1;
    while (stack_id.has_value() && ancestors.size() < maximum_depth) {
        auto current_id = stack_id.value();
        if (ancestors.contains_slow(current_id))
            break;
        auto const* stack = model.stack(current_id);
        if (!stack || stack->window_id != m_logical_window_id)
            break;
        ancestors.append(current_id);
        stack_id = stack->parent_stack;
    }
    return ancestors;
}

bool BrowserWindow::normalize_stack_ancestors_after_membership_change(Vector<WebView::StackId> const& ancestors)
{
    auto& model = session().tab_model();
    bool changed = false;
    bool failed = false;
    auto normalize_single_leaf_stack = [&](auto&& self, WebView::StackId stack_id, size_t remaining_depth) -> void {
        if (failed || remaining_depth == 0)
            return;
        auto const* stack = model.stack(stack_id);
        if (!stack || stack->window_id != m_logical_window_id)
            return;
        if (stack->descendant_count == 0) {
            changed |= prune_empty_stack_subtree(stack_id);
            if (model.stack(stack_id)) {
                dbgln("Unable to remove an empty stack after a membership change");
                failed = true;
            }
            return;
        }
        // Multi-leaf ancestors remain meaningful stack structure. Only empty
        // stacks and the single-leaf path are normalized after a membership change.
        if (stack->descendant_count > 1)
            return;

        auto children = model.children(m_logical_window_id, stack_id);
        for (auto child : children) {
            if (child.kind != WebView::ModelItemId::Kind::Stack)
                continue;
            WebView::StackId nested_id { child.value };
            auto const* nested = model.stack(nested_id);
            if (!nested || nested->descendant_count != 0)
                continue;
            changed |= prune_empty_stack_subtree(nested_id);
            if (model.stack(nested_id)) {
                dbgln("Unable to remove an empty nested stack after a membership change");
                failed = true;
                return;
            }
        }

        stack = model.stack(stack_id);
        if (!stack || stack->window_id != m_logical_window_id || stack->descendant_count != 1)
            return;

        if (remaining_depth > 1) {
            for (auto child : model.children(m_logical_window_id, stack_id)) {
                if (child.kind != WebView::ModelItemId::Kind::Stack)
                    continue;
                WebView::StackId nested_id { child.value };
                auto const* nested = model.stack(nested_id);
                if (nested && nested->descendant_count == 1) {
                    self(self, nested_id, remaining_depth - 1);
                    break;
                }
            }
        }
        if (failed)
            return;
        stack = model.stack(stack_id);
        if (!stack || stack->window_id != m_logical_window_id || stack->descendant_count != 1)
            return;
        if (auto ungrouped = model.ungroup_stack(stack_id); ungrouped.is_error()) {
            dbgln("Unable to dissolve a single-tab stack after a membership change: {}", ungrouped.error());
            failed = true;
            return;
        }
        changed = true;
    };

    auto maximum_depth = model.stack_count() + 1;
    for (auto stack_id : ancestors) {
        if (failed)
            break;
        normalize_single_leaf_stack(normalize_single_leaf_stack, stack_id, maximum_depth);
    }
    return changed;
}

void BrowserWindow::request_close_stack(WebView::StackId stack_id)
{
    constexpr size_t maximum_stack_close_tabs = 100'000;
    QPointer<BrowserWindow> source_guard(this);
    auto expected_window_id = m_logical_window_id;
    auto& model = session().tab_model();
    auto collect_tabs = [&](Vector<WebView::SessionTabId>& tab_ids) {
        Vector<WebView::ModelItemId> pending = model.children(expected_window_id, stack_id);
        size_t visited = 0;
        while (!pending.is_empty()) {
            if (++visited > maximum_stack_close_tabs)
                return false;
            auto item = pending.take_last();
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                auto const* record = model.tab(item.value);
                if (!record || record->window_id != expected_window_id)
                    return false;
                tab_ids.append(item.value);
            } else {
                auto const* nested = model.stack({ item.value });
                if (!nested || nested->window_id != expected_window_id)
                    return false;
                for (auto child : model.children(expected_window_id, nested->id))
                    pending.append(child);
            }
        }
        return true;
    };

    auto const* initial_stack = model.stack(stack_id);
    if (!initial_stack || initial_stack->window_id != expected_window_id)
        return;
    Vector<WebView::SessionTabId> tab_ids;
    if (!collect_tabs(tab_ids)) {
        statusBar()->showMessage(QObject::tr("The stack changed or exceeded the safe close limit"), 8000);
        return;
    }
    auto const& settings = Application::settings().tab_settings();
    bool confirmation_shown = !tab_ids.is_empty() && settings.confirm_close_tabs && tab_ids.size() >= settings.confirm_close_tab_threshold;
    HashMap<WebView::SessionTabId, WebView::LogicalTabIdentity> confirmed_identities;
    for (auto id : tab_ids) {
        auto identity = session().logical_tab_identity(id);
        if (identity.is_error() || !identity.value().has_value()) {
            statusBar()->showMessage(QObject::tr("A tab identity could not be verified, so the stack was left unchanged"), 8000);
            return;
        }
        confirmed_identities.set(id, identity.value().value());
    }
    if (confirmation_shown) {
        auto answer = QMessageBox::question(this, QObject::tr("Close Stack"), ui_formatted("Close all {} tabs in this stack?", tab_ids.size()), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (!source_guard || answer != QMessageBox::Yes)
            return;
    }

    // The confirmation is modal. Require the same stack members and exact incarnations the
    // user confirmed; a newly added tab is never included in the old confirmation.
    auto const* current_stack = model.stack(stack_id);
    Vector<WebView::SessionTabId> current_tab_ids;
    if (!source_guard || m_logical_window_id != expected_window_id || !current_stack || current_stack->window_id != expected_window_id || !collect_tabs(current_tab_ids))
        return;
    bool membership_changed = current_tab_ids.size() != tab_ids.size();
    for (auto id : current_tab_ids) {
        if (!confirmed_identities.contains(id)) {
            membership_changed = true;
            continue;
        }
        auto current_identity = session().logical_tab_identity(id);
        if (current_identity.is_error() || !current_identity.value().has_value()
            || current_identity.value().value() != confirmed_identities.get(id).value())
            membership_changed = true;
    }
    if (membership_changed) {
        statusBar()->showMessage("The stack changed while confirmation was open; no tabs were closed", 8000);
        return;
    }

    auto outer_stack_ancestors = stack_ancestors(current_stack->parent_stack);
    m_pending_stack_closes.append({ .stack_id = stack_id, .tab_ids = tab_ids });
    if (tab_ids.is_empty()) {
        bool topology_changed = prune_pending_stack_closes();
        topology_changed |= normalize_stack_ancestors_after_membership_change(outer_stack_ancestors);
        if (topology_changed)
            persist_stack_mutation();
        return;
    }
    for (auto it = tab_ids.rbegin(); it != tab_ids.rend(); ++it) {
        if (auto index = m_tabs_container->index_of(*it); index.has_value())
            request_to_close_tab(*index);
    }
}

ErrorOr<WebView::StackId> BrowserWindow::wrap_stack_in_stack(WebView::StackId stack_id, String name)
{
    auto& model = session().tab_model();
    auto const* source = model.stack(stack_id);
    if (!source || source->window_id != m_logical_window_id)
        return Error::from_string_literal("The stack is no longer available in this window");
    if (stack_has_protected_tabs(stack_id))
        return Error::from_string_literal("A pinned or safely changing tab prevents moving this stack");
    auto siblings = model.children(m_logical_window_id, source->parent_stack);
    auto original_index = siblings.find_first_index(WebView::ModelItemId::stack(stack_id));
    if (!original_index.has_value())
        return Error::from_string_literal("The stack's sibling position is unavailable");
    auto id = unused_stack_id();
    if (!id.has_value())
        return Error::from_string_literal("No stack identifiers are available");
    auto parent = source->parent_stack;
    TRY(model.create_stack({ .id = id.value(), .window_id = m_logical_window_id, .parent_stack = parent, .name = AK::move(name), .color = new_stack_color(id.value()) }));
    auto moved_inside = model.move_items({ WebView::ModelItemId::stack(stack_id) }, m_logical_window_id, id.value(), 0);
    if (moved_inside.is_error()) {
        (void)model.ungroup_stack(id.value());
        return moved_inside.release_error();
    }
    auto positioned = model.move_items({ WebView::ModelItemId::stack(id.value()) }, m_logical_window_id, parent, original_index.value());
    if (positioned.is_error()) {
        auto rollback = model.move_items({ WebView::ModelItemId::stack(stack_id) }, m_logical_window_id, parent, min(original_index.value(), model.child_count(m_logical_window_id, parent)));
        if (rollback.is_error()) {
            // Keep the wrapper intact rather than ungrouping it and risking a second move of the user's subtree.
            persist_stack_mutation();
            return Error::from_string_literal("The new stack could not be positioned; its original stack remains inside the wrapper");
        }
        auto removed = model.ungroup_stack(id.value());
        if (removed.is_error()) {
            persist_stack_mutation();
            return removed.release_error();
        }
        return positioned.release_error();
    }
    persist_stack_mutation();
    return id.value();
}

bool BrowserWindow::move_stack_to_window_from_context(WebView::StackId stack_id, BrowserWindow& target_window)
{
    QPointer<BrowserWindow> source_guard(this);
    QPointer<BrowserWindow> target_guard(&target_window);
    auto& model = session().tab_model();
    auto const* stack = model.stack(stack_id);
    if (!stack || stack->window_id != m_logical_window_id || &session() != &target_window.session()
        || is_private() != target_window.is_private() || target_window.m_logical_window_id == m_logical_window_id)
        return false;
    if (stack->descendant_count == 0) {
        statusBar()->showMessage(QObject::tr("An empty stack cannot be moved between windows"), 6000);
        return false;
    }
    if (stack_has_protected_tabs(stack_id)) {
        statusBar()->showMessage(QObject::tr("A pinned or safely changing tab prevents moving this stack"), 8000);
        return false;
    }
    auto original_parent = stack->parent_stack;
    size_t original_index = 0;
    if (original_parent.has_value()) {
        auto siblings = model.children(m_logical_window_id, original_parent);
        auto index = siblings.find_first_index(WebView::ModelItemId::stack(stack_id));
        if (!index.has_value())
            return false;
        original_index = index.value();
        auto promoted = model.move_items({ WebView::ModelItemId::stack(stack_id) }, m_logical_window_id, {}, model.child_count(m_logical_window_id));
        if (promoted.is_error()) {
            statusBar()->showMessage(ui_formatted("Unable to prepare the nested stack for transfer: {}", promoted.error()), 8000);
            return false;
        }
        persist_stack_mutation();
    }
    move_root_stack_to_window(stack_id, target_window);
    // The transfer may close the now-empty source window. Do not touch either window unless
    // its guarded QObject is still alive, and only roll back while the original owner remains.
    if (!target_guard)
        return false;
    auto const* moved = target_guard->session().tab_model().stack(stack_id);
    if (moved && moved->window_id == target_guard->m_logical_window_id) {
        target_guard->show();
        target_guard->raise();
        target_guard->activateWindow();
        return true;
    }
    if (!source_guard)
        return false;
    if (original_parent.has_value()) {
        auto rollback = model.move_items({ WebView::ModelItemId::stack(stack_id) }, m_logical_window_id, original_parent,
            min(original_index, model.child_count(m_logical_window_id, original_parent)));
        if (rollback.is_error())
            source_guard->statusBar()->showMessage(ui_formatted("The transfer failed and the nested stack could not be restored: {}", rollback.error()), 12000);
        else
            source_guard->persist_stack_mutation();
    }
    return false;
}

class BrowserWindow::TabCloseOperation final : public QObject {
    AK_ALLOC_WITH_KMALLOC;

public:
    TabCloseOperation(TabWidget& widget, Vector<QPointer<Tab>> tabs, Tab& destination_tab)
        : m_remaining_tabs(AK::move(tabs))
        , m_destination_tab(&destination_tab)
    {
        connect(&widget, &TabWidget::tab_replaced, this, &TabCloseOperation::did_replace_tab);
        connect(widget.tab_bar(), &TabBar::selection_changed, this, [this] { m_should_restore_selection = false; });
    }

    static void start(BrowserWindow& window, Vector<QPointer<Tab>> tabs, Tab& fallback)
    {
        if (tabs.is_empty())
            return;

        if (auto* operation = window.m_tab_close_operation.data()) {
            for (auto& tab : tabs) {
                if (!tab->has_pending_close_request() && !operation->m_remaining_tabs.contains_slow(tab))
                    operation->m_remaining_tabs.append(tab);
            }
            return;
        }

        auto* active_tab = window.current_tab();
        auto& destination_tab = !active_tab || tabs.contains_slow(active_tab) ? fallback : *active_tab;
        auto operation = make<TabCloseOperation>(window.tab_widget(), AK::move(tabs), destination_tab);
        window.m_tab_close_operation = operation.ptr();
        run(window, AK::move(operation));
    }

private:
    static void run(BrowserWindow& window, NonnullOwnPtr<TabCloseOperation> operation)
    {
        if (window.m_tab_close_operation != operation.ptr())
            return;

        // A tab close takes over from any pending window close. Clear the saved active tab
        // so canceling the window close keeps the current tab and selection.
        window.m_window_close_original_active_tab = nullptr;
        window.cancel_window_close_preflight();
        auto& tab_widget = window.tab_widget();

        while (!operation->m_remaining_tabs.is_empty()) {
            auto tab = operation->m_remaining_tabs.take_last();
            if (!tab || window.tab_index(tab) < 0 || tab->has_pending_close_request())
                continue;

            // A tab can be pinned while another page is asking to stay.
            auto const* record = window.session().tab_model().tab(tab->logical_tab_id());
            if (!record || record->pinned || record->keep_awake || tab->is_pinned() || window.hibernation_tab_is_blocked(tab->logical_tab_id()))
                continue;
            window.cancel_inline_tab_address_editor(tab->session_tab_id());

            if (!tab->is_loaded() || !tab->view().needs_beforeunload_check()) {
                if (tab == window.current_tab() && operation->m_destination_tab)
                    tab_widget.set_current_tab(operation->m_destination_tab);
                tab->request_close();
                continue;
            }

            // Only a visible page can ask to stay.
            tab_widget.set_current_tab(tab);
            operation->m_should_restore_selection = true;

            tab->request_close([window = QPointer { &window }, operation = AK::move(operation)](Tab& tab, Tab::CloseDecision decision) mutable {
                if (!window || window->m_tab_close_operation != operation.ptr())
                    return;
                auto* selected = window->current_tab();
                if (selected && selected != &tab && (selected->is_pinned() || !operation->m_remaining_tabs.contains_slow(selected)))
                    operation->m_destination_tab = selected;

                if (decision == Tab::CloseDecision::Interrupted) {
                    // Finish handling the crash or moving all the tabs before closing any more of them.
                    QTimer::singleShot(0, window, [window, operation = AK::move(operation)]() mutable {
                        run(*window, AK::move(operation));
                    });
                    return;
                }

                if (decision == Tab::CloseDecision::Approved) {
                    auto const* record = window->session().tab_model().tab(tab.logical_tab_id());
                    if (record && !record->pinned && !record->keep_awake && !tab.is_pinned() && !window->hibernation_tab_is_blocked(tab.logical_tab_id())) {
                        operation->restore_selection(*window);
                        if (!window->definitely_close_tab(window->tab_index(&tab)) || !window)
                            return;
                    }
                }
                run(*window, AK::move(operation));
            });
            return;
        }
    }

    void did_replace_tab(Tab& old_tab, Tab& new_tab)
    {
        if (m_destination_tab == &old_tab)
            m_destination_tab = &new_tab;
        if (auto it = m_remaining_tabs.find(&old_tab); it != m_remaining_tabs.end())
            *it = &new_tab;
    }

    void restore_selection(BrowserWindow& window)
    {
        if (m_should_restore_selection && m_destination_tab && window.tab_index(m_destination_tab) >= 0)
            window.tab_widget().set_current_tab(m_destination_tab);
    }

    Vector<QPointer<Tab>> m_remaining_tabs;
    QPointer<Tab> m_destination_tab;
    bool m_should_restore_selection { false };
};

void BrowserWindow::request_close_tabs(Vector<WebView::SessionTabId> requested_ids, Optional<WebView::SessionTabId> retained_tab)
{
    auto const& model = session().tab_model();
    Vector<WebView::SessionTabId> targets;
    HashTable<WebView::SessionTabId> seen;
    for (auto id : requested_ids) {
        if (seen.contains(id))
            continue;
        seen.set(id);
        auto const* record = model.tab(id);
        if (!record || record->window_id != m_logical_window_id || record->pinned || record->keep_awake || hibernation_tab_is_blocked(id))
            continue;
        targets.append(id);
    }
    if (targets.is_empty())
        return;

    auto const& settings = Application::settings().tab_settings();
    if (settings.confirm_close_tabs && targets.size() >= settings.confirm_close_tab_threshold) {
        QPointer weak_this { this };
        auto answer = QMessageBox::question(this, QObject::tr("Close Tabs"), ui_formatted("Close {} tabs?", targets.size()), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (!weak_this || answer != QMessageBox::Yes)
            return;
    }

    // The accepted dialog runs a nested event loop. Revalidate all identities before changing
    // selection or starting close requests; tabs may have moved/closed while it was open.
    targets.remove_all_matching([&](auto id) {
        auto const* record = model.tab(id);
        return !record || record->window_id != m_logical_window_id || record->pinned || record->keep_awake || hibernation_tab_is_blocked(id);
    });
    if (targets.is_empty())
        return;

    auto active_id = m_current_tab ? Optional<WebView::SessionTabId> { m_current_tab->logical_tab_id() } : Optional<WebView::SessionTabId> {};
    bool active_will_close = active_id.has_value() && targets.find_first_index(active_id.value()).has_value();
    if (active_will_close && retained_tab.has_value()) {
        auto const* retained = model.tab(retained_tab.value());
        if (retained && retained->window_id == m_logical_window_id && !targets.find_first_index(retained_tab.value()).has_value() && !hibernation_tab_is_blocked(retained_tab.value())) {
            if (auto survivor_index = m_tabs_container->index_of(retained_tab.value()); survivor_index.has_value())
                activate_tab(static_cast<int>(survivor_index.value()));
        }
    }

    Vector<QPointer<Tab>> tabs;
    for (auto id : targets) {
        if (auto* target = tab_host_for_id(id))
            tabs.append(target);
    }
    if (m_current_tab)
        TabCloseOperation::start(*this, AK::move(tabs), *m_current_tab);
}

void BrowserWindow::request_to_close_tab(int index)
{
    auto* tab = tab_at(index);
    if (tab && m_inline_tab_address_target == tab->session_tab_id())
        cancel_inline_tab_address_editor(tab->session_tab_id());
    if (tab && hibernation_tab_is_blocked(tab->logical_tab_id())) {
        statusBar()->showMessage(QObject::tr("Tab closing is paused while a page is being safely released"), 5000);
        return;
    }
    if (tab)
        tab->request_close();
    else
        (void)definitely_close_tab(index);
}

void BrowserWindow::request_to_close_current_tab()
{
    request_to_close_tab(current_tab_index());
}

void BrowserWindow::request_to_close_tabs(Tab& tab, TabsToClose which)
{
    auto index = tab_index(&tab);
    if (index < 0)
        return;
    auto first = which == TabsToClose::Following ? index + 1 : 0;
    Vector<WebView::SessionTabId> tabs;
    for (int i = first; i < tab_count(); ++i) {
        if (i == index)
            continue;
        if (auto id = tab_id_at_index(i); id.has_value())
            tabs.append(*id);
    }
    request_close_tabs(AK::move(tabs), tab.logical_tab_id());
}

int BrowserWindow::tab_index(Tab* tab)
{
    if (!tab)
        return -1;
    return m_tabs_container->index_of(tab);
}

void BrowserWindow::title_preface_changed()
{
    if (m_current_tab)
        update_window_title(m_current_tab->title());
    report_window_to_hub();
}

void BrowserWindow::update_window_title(QString const& title)
{
    char const* format = is_private() == WebView::IsPrivate::Yes
        ? "%1 - " BROWSER_PRODUCT_NAME " (Private)"
        : "%1 - " BROWSER_PRODUCT_NAME;
    setWindowTitle(qstring_from_ak_string(title_preface()) + QString(format).arg(title));
}

void BrowserWindow::tab_title_changed(int index, QString const& title)
{
    if (auto* tab = tab_at(index); tab && hibernation_tab_is_blocked(tab->logical_tab_id()))
        return;
    if (auto* tab = tab_at(index))
        (void)m_session->tab_model().set_tab_metadata(tab->logical_tab_id(), ak_string_from_qstring(tab->document_title()), tab->url());
    persist_tab_model_snapshot();

    if (current_tab_index() == index)
        update_window_title(title);
}

void BrowserWindow::handle_plain_leaf_click(WebView::SessionTabId)
{
    // A single click keeps its normal activation behavior. Inline editing is a double-click action.
}

bool BrowserWindow::inline_address_target_is_current(WebView::SessionTabId id, WebView::LogicalTabIdentity const& identity, u64 generation, LocationEdit const* original_field) const
{
    if (generation != m_inline_tab_address_generation || m_inline_tab_address_target != id
        || !m_inline_tab_address_identity.has_value() || m_inline_tab_address_identity.value() != identity
        || !m_current_tab || m_current_tab->logical_tab_id() != id || !m_current_tab->is_loaded()
        || &m_current_tab->location_edit() != original_field)
        return false;
    auto const* record = session().tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id || record->parent_stack != m_inline_tab_address_parent_stack)
        return false;
    auto current_identity = session().logical_tab_identity(id);
    return !current_identity.is_error() && current_identity.value().has_value() && current_identity.value().value() == identity;
}

void BrowserWindow::edit_tab_address(WebView::SessionTabId id)
{
    if (!Application::settings().tab_settings().inline_address_editing || hibernation_tab_is_blocked(id))
        return;
    auto const* record = session().tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id)
        return;
    auto index = m_tabs_container->index_of(id);
    if (!index.has_value())
        return;
    auto* target = m_tabs_container->tab(static_cast<int>(index.value()));
    if (!target || target != m_current_tab || !target->is_loaded() || target->logical_tab_id() != id)
        return;
    auto identity_result = session().logical_tab_identity(id);
    if (identity_result.is_error() || !identity_result.value().has_value() || !identity_result.value().value().is_valid())
        return;
    auto identity = identity_result.value().value();

    Optional<QRect> anchor;
    if (auto* strip = m_tabs_container->tab_stack_strip()) {
        for (auto* view : strip->visible_projection_views()) {
            anchor = view->item_rect_global(WebView::ModelItemId::tab(id));
            if (anchor.has_value())
                break;
        }
    }
    if (!anchor.has_value())
        return;

    auto client_rect = QRect(mapToGlobal(contentsRect().topLeft()), contentsRect().size());
    auto* screen = QGuiApplication::screenAt(anchor->center());
    if (!screen)
        return;
    auto bounds = client_rect.intersected(screen->availableGeometry());
    if (bounds.isEmpty())
        return;

    if (m_inline_tab_address_target.has_value())
        cancel_inline_tab_address_editor(m_inline_tab_address_target);
    if (!m_inline_tab_address_editor)
        m_inline_tab_address_editor = new TabStripAddressEditor(*this, is_private(), m_session_window_id);
    auto* original_field = &target->location_edit();
    auto generation = ++m_inline_tab_address_generation;
    m_inline_tab_address_target = id;
    m_inline_tab_address_identity = identity;
    m_inline_tab_address_parent_stack = record->parent_stack;
    QPointer<BrowserWindow> window(this);
    QPointer<LocationEdit> original(original_field);
    auto is_current = [window, original, id, identity, generation] {
        return window && original && window->inline_address_target_is_current(id, identity, generation, original.data());
    };
    m_inline_tab_address_editor->on_focus_lost = [window, id, generation] {
        if (window && window->m_inline_tab_address_generation == generation)
            window->cancel_inline_tab_address_editor(Optional<WebView::SessionTabId> { id });
    };
    auto& editor_field = m_inline_tab_address_editor->location_edit();
    editor_field.on_navigation = [is_current, window, original, id](String input, WebView::OmniboxDestination destination) mutable {
        if (!is_current() || !original->on_navigation)
            return;
        window->cancel_inline_tab_address_editor(Optional<WebView::SessionTabId> { id });
        if (original && original->on_navigation)
            original->on_navigation(AK::move(input), AK::move(destination));
    };
    editor_field.on_local_tab_suggestion_activated = [is_current, window, original, id](WebView::LocalTabSuggestionTarget const& suggestion) {
        if (!is_current() || !original->on_local_tab_suggestion_activated)
            return;
        window->cancel_inline_tab_address_editor(Optional<WebView::SessionTabId> { id });
        if (original && original->on_local_tab_suggestion_activated)
            original->on_local_tab_suggestion_activated(suggestion);
    };
    editor_field.on_local_scope_submitted_without_result = [is_current, window, original, id] {
        if (!is_current() || !original->on_local_scope_submitted_without_result)
            return;
        window->cancel_inline_tab_address_editor(Optional<WebView::SessionTabId> { id });
        if (original && original->on_local_scope_submitted_without_result)
            original->on_local_scope_submitted_without_result();
    };
    m_inline_tab_address_editor->begin_editing(target->url(), m_logical_window_id, id, anchor.value(), bounds);
}

void BrowserWindow::cancel_inline_tab_address_editor(Optional<WebView::SessionTabId> requested_id)
{
    if (!requested_id.has_value() || !m_inline_tab_address_target.has_value() || m_inline_tab_address_target.value() != requested_id.value())
        return;
    ++m_inline_tab_address_generation;
    m_inline_tab_address_target.clear();
    m_inline_tab_address_identity.clear();
    m_inline_tab_address_parent_stack.clear();
    if (m_inline_tab_address_editor)
        m_inline_tab_address_editor->cancel();
}

void BrowserWindow::handle_leaf_double_click(WebView::SessionTabId id)
{
    auto const& settings = Application::settings().tab_settings();
    auto const* record = session().tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id || hibernation_tab_is_blocked(id))
        return;

    if (settings.inline_address_editing) {
        edit_tab_address(id);
        return;
    }
    if (settings.leaf_double_click_action == WebView::LeafDoubleClickAction::Ignore)
        return;
    if (settings.leaf_double_click_action == WebView::LeafDoubleClickAction::Close) {
        if (auto index = m_tabs_container->index_of(id); index.has_value())
            request_to_close_tab(index.value());
        return;
    }

    rename_tab(id);
}

void BrowserWindow::start_stack_name_edit(WebView::StackId stack_id)
{
    show_stack_name_editor(stack_id, true);
}

void BrowserWindow::show_stack_name_editor(WebView::StackId stack_id, bool retry_after_layout)
{
    auto* stack = m_session->tab_model().stack(stack_id);
    if (!stack || stack->window_id != m_logical_window_id)
        return;
    Optional<QRect> anchor_global;
    if (m_tabs_container) {
        auto item = WebView::ModelItemId::stack(stack_id);
        auto& strip_host = m_tabs_container->tab_strip();
        Vector<TabStripView*> views;
        views.append(&strip_host.primary_strip());
        auto intermediate_count = strip_host.intermediate_strip_count();
        for (size_t i = 0; i < intermediate_count; ++i) {
            if (auto* intermediate = strip_host.intermediate_strip_at(i))
                views.append(intermediate);
        }
        views.append(&strip_host.secondary_strip());
        if (auto* popup = strip_host.compact_stack_popup_strip())
            views.append(popup);
        for (auto* view : views) {
            if (!view->projects(item))
                continue;
            view->ensure_visible(item);
            anchor_global = view->item_rect_global(item);
            if (anchor_global.has_value() && anchor_global->height() > 4)
                break;
            anchor_global.clear();
        }
    }
    if (!anchor_global.has_value()) {
        // A new intermediate row in TwoLevel starts at zero height while it expands.
        if (retry_after_layout) {
            QTimer::singleShot(Motion::BASE + 16, this, [this, stack_id] {
                if (!m_stack_name_editor)
                    show_stack_name_editor(stack_id, false);
            });
        }
        return;
    }

    if (m_stack_name_editor) {
        m_stack_name_editor->disconnect(this);
        m_stack_name_editor->deleteLater();
    }
    auto* editor = new QLineEdit(this);
    m_stack_name_editor = editor;
    m_stack_name_edit_target = stack_id;
    editor->setObjectName("LadybirdStackNameEditor");
    editor->setText(qstring_from_ak_string(stack->name));
    editor->selectAll();
    QRect local_rect(mapFromGlobal(anchor_global->topLeft()), anchor_global->size());
    editor->setGeometry(local_rect.adjusted(4, 2, -4, -2));
    editor->show();
    editor->raise();
    editor->setFocus();
    QObject::connect(editor, &QLineEdit::returnPressed, this, [this] { commit_stack_name_edit(); });
    QObject::connect(editor, &QLineEdit::editingFinished, this, [this] { commit_stack_name_edit(); });
}

void BrowserWindow::commit_stack_name_edit()
{
    auto* editor = m_stack_name_editor.data();
    if (!editor)
        return;
    auto stack_id = m_stack_name_edit_target;
    m_stack_name_editor = nullptr;
    m_stack_name_edit_target.clear();
    auto text = editor->text();
    if (text != QStringLiteral(" "))
        text = text.trimmed();
    editor->deleteLater();
    if (text.isEmpty() || !stack_id.has_value())
        return;
    auto* current = m_session->tab_model().stack(*stack_id);
    if (!current || current->window_id != m_logical_window_id)
        return;
    auto renamed = m_session->tab_model().rename_stack(*stack_id, ak_string_from_qstring(text), current->color);
    if (!renamed.is_error())
        persist_stack_mutation();
}

void BrowserWindow::cancel_stack_name_edit()
{
    auto* editor = m_stack_name_editor.data();
    m_stack_name_editor = nullptr;
    m_stack_name_edit_target.clear();
    if (!editor)
        return;
    editor->disconnect(this);
    editor->deleteLater();
}

void BrowserWindow::rename_tab(WebView::SessionTabId id)
{
    cancel_inline_tab_address_editor(Optional<WebView::SessionTabId> { id });
    auto const* record = session().tab_model().tab(id);
    if (!record || record->window_id != m_logical_window_id
        || record->lifecycle == WebView::TabLifecycle::Hibernating
        || (m_hibernation_operation_pending && m_hibernation_operation_tab_id == id))
        return;
    auto identity = session().logical_tab_identity(id);
    if (identity.is_error() || !identity.value().has_value())
        return;
    auto display_title = record->display_title_override.value_or(record->title);
    if (display_title.is_empty())
        display_title = record->url.serialize();
    QInputDialog dialog(this);
    dialog.setWindowTitle(QObject::tr("Rename Tab"));
    dialog.setLabelText(QObject::tr("Tab name:"));
    dialog.setInputMode(QInputDialog::TextInput);
    dialog.setTextEchoMode(QLineEdit::Normal);
    dialog.setTextValue(qstring_from_ak_string(display_title));
    if (auto* line_edit = dialog.findChild<QLineEdit*>())
        line_edit->setMaxLength(256);
    if (dialog.exec() != QDialog::Accepted)
        return;

    auto const* current = session().tab_model().tab(id);
    auto current_identity = session().logical_tab_identity(id);
    if (!current || current->window_id != m_logical_window_id || current->lifecycle == WebView::TabLifecycle::Hibernating
        || (m_hibernation_operation_pending && m_hibernation_operation_tab_id == id) || current_identity.is_error()
        || !current_identity.value().has_value() || current_identity.value().value() != identity.value().value())
        return;
    auto name = dialog.textValue();
    if (name != QStringLiteral(" "))
        name = name.trimmed();
    Optional<String> override;
    if (!name.isEmpty())
        override = ak_string_from_qstring(name);
    if (auto result = session().tab_model().set_display_title_override(id, override); result.is_error()) {
        statusBar()->showMessage(ui_formatted("Unable to rename tab: {}", result.error()), 8000);
        return;
    }
    if (auto* live_tab = tab_host_for_id(id))
        live_tab->set_display_title_override(override);
    persist_tab_model_snapshot();
}

void BrowserWindow::tab_favicon_changed(int index, QIcon const& icon)
{
    Q_UNUSED(index);
    auto* tab = qobject_cast<Tab*>(sender());
    if (!tab || tab->logical_tab_id() <= 0)
        return;
    if (icon.isNull())
        m_tab_favicons.remove(tab->logical_tab_id());
    else
        m_tab_favicons.set(tab->logical_tab_id(), icon);
    m_tabs_container->tab_strip().update();
    for (auto* strip : m_tabs_container->tab_strip().visible_projection_views())
        strip->viewport()->update();
}

void BrowserWindow::update_chrome_style()
{
    auto const& chrome_palette = Theme::chrome_palette(*this);
    auto const& chrome = Theme::chrome(chrome_palette);
    m_tab_favicon_fallback = create_chrome_icon(ChromeIcon::Globe, chrome_palette);
    statusBar()->setVisible(Application::settings().appearance().show_status_bar);
    auto status_palette = statusBar()->palette();
    status_palette.setColor(QPalette::Window, chrome.toolbar);
    status_palette.setColor(QPalette::WindowText, chrome.text);
    status_palette.setColor(QPalette::Text, chrome.text);
    statusBar()->setPalette(status_palette);
    statusBar()->setAutoFillBackground(true);
    if (m_application_menu_bar)
        m_application_menu_bar->setStyleSheet(ChromeStyle::menu_bar_style_sheet(Theme::chrome_palette(*this)));
    for (auto* button : { m_menu_bar_minimize_window_button, m_menu_bar_maximize_window_button, m_menu_bar_close_window_button }) {
        if (button)
            button->update();
    }
    update_tab_cycler_chrome();
    if (m_tabs_container) {
        for (auto* strip : m_tabs_container->tab_strip().visible_projection_views())
            strip->viewport()->update();
    }
    if (auto* panel = m_tabs_container->extension_side_panel())
        panel->update_chrome_style();
    if (m_ladybird_menu_zoom_row)
        m_ladybird_menu_zoom_row->update_style();
}

void BrowserWindow::initialize_tab_buttons(Tab* tab)
{
    auto index = m_tabs_container->index_of(tab);
    m_tabs_container->set_tab_icon(index, tab->tab_icon());

    // A pinned tab has no close button.
    m_tabs_container->tab_bar()->set_tab_close_button(index, tab->is_pinned() ? nullptr : create_tab_close_button(*tab));
    m_tabs_container->update_tab_button_visibility();
    update_tab_audio_button(*tab);
}

TabBarButton* BrowserWindow::create_tab_close_button(Tab& tab)
{
    auto* close_button = new TabBarButton(create_chrome_icon(ChromeIcon::TabClose, Theme::chrome_palette(*this)), TabBarButton::Role::Close);
    close_button->setToolTip(QObject::tr("Close Tab"));
    connect(close_button, &QPushButton::clicked, this, [this, tab = &tab]() {
        m_tabs_container->tab_bar()->lock_tab_widths();
        request_to_close_tab(m_tabs_container->index_of(tab));
    });
    return close_button;
}

void BrowserWindow::update_tab_close_button(Tab& tab)
{
    auto index = m_tabs_container->index_of(&tab);
    if (index < 0)
        return;

    m_tabs_container->tab_bar()->set_tab_close_button(index, tab.is_pinned() ? nullptr : create_tab_close_button(tab));
    m_tabs_container->update_tab_button_visibility();
}

void BrowserWindow::update_tab_button_icons()
{
    m_tabs_container->update();
}

void BrowserWindow::create_menu_bar_window_controls()
{
    if constexpr (show_menu_bar_option_available()) {
        auto window_control_buttons = create_window_control_buttons(*m_application_menu_bar, "LadybirdMenuBarWindowControls", { 16, 16 }, { 34, 30 });
        m_menu_bar_window_controls = window_control_buttons.container;
        m_menu_bar_minimize_window_button = window_control_buttons.minimize;
        m_menu_bar_maximize_window_button = window_control_buttons.maximize;
        m_menu_bar_close_window_button = window_control_buttons.close;
        auto* leading_room = new QWidget(m_application_menu_bar);
        auto* leading_room_layout = new QHBoxLayout(leading_room);
        leading_room_layout->setContentsMargins(MENU_BAR_LEADING_ROOM, 0, 0, 0);
        leading_room_layout->setSpacing(0);
        m_application_menu_bar->setCornerWidget(leading_room, Qt::TopLeftCorner);
        window_control_buttons_changed();
        connect(m_menu_bar_minimize_window_button, &QToolButton::clicked, this, [this] {
            showMinimized();
        });
        connect(m_menu_bar_maximize_window_button, &QToolButton::clicked, this, [this] {
            toggle_window_maximized();
        });
        connect(m_menu_bar_close_window_button, &QToolButton::clicked, this, [this] {
            close();
        });

        update_menu_bar_window_control_icons();
    }
}

void BrowserWindow::handle_menu_bar_event(QWidget& widget, QEvent& event)
{
    switch (event.type()) {
    case QEvent::ShortcutOverride:
    case QEvent::KeyPress: {
        // WebContentView sends unhandled keys to its parent after the page has seen them.
        if (!event.spontaneous())
            break;

        auto const& key_event = static_cast<QKeyEvent const&>(event);
        if (key_event.key() != Qt::Key_Alt) {
            // A shortcut can consume the key press, so cancel the Alt tap on ShortcutOverride as well.
            m_alt_key_pressed_alone = false;
        } else if (event.type() == QEvent::KeyPress && !key_event.isAutoRepeat()) {
            m_alt_key_pressed_alone = key_event.modifiers() == Qt::AltModifier && !QApplication::activePopupWidget();
        }

        break;
    }

    case QEvent::KeyRelease: {
        if (!event.spontaneous())
            break;

        auto const& key_event = static_cast<QKeyEvent const&>(event);
        if (key_event.key() != Qt::Key_Alt || key_event.isAutoRepeat() || !exchange(m_alt_key_pressed_alone, false))
            break;
        if (key_event.modifiers() != Qt::NoModifier)
            break;

        if (m_menu_bar_temporarily_visible) {
            QTimer::singleShot(0, this, &BrowserWindow::hide_temporary_menu_bar);
        } else if (m_application_menu_bar->isHidden()) {
            // Qt has already chosen the recipient of this release. Focus the bar before it routes the next key.
            reveal_menu_bar_temporarily();
        }

        break;
    }

    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        m_alt_key_pressed_alone = false;
        if (m_menu_bar_temporarily_visible && &widget != m_application_menu_bar && !m_application_menu_bar->isAncestorOf(&widget))
            QTimer::singleShot(0, this, &BrowserWindow::hide_temporary_menu_bar);
        break;

    case QEvent::FocusOut:
        if (m_menu_bar_temporarily_visible && &widget == m_application_menu_bar && static_cast<QFocusEvent const&>(event).reason() != Qt::PopupFocusReason)
            QTimer::singleShot(0, this, &BrowserWindow::hide_temporary_menu_bar);
        break;

    default:
        break;
    }
}

void BrowserWindow::reveal_menu_bar_temporarily()
{
    if (!isActiveWindow() || isFullScreen() || page_is_fullscreen() || QApplication::activePopupWidget() || !m_application_menu_bar->isHidden() || m_application_menu_bar->isNativeMenuBar())
        return;

    m_focus_before_menu_bar = focusWidget();
    m_menu_bar_temporarily_visible = true;
    update_menu_bar_visibility();

    // Qt only tracks Alt while the menu bar is visible. Replay the events it uses to enter keyboard navigation.
    QKeyEvent shortcut_override(QEvent::ShortcutOverride, Qt::Key_Alt, Qt::NoModifier);
    QApplication::sendEvent(this, &shortcut_override);
    QKeyEvent key_release(QEvent::KeyRelease, Qt::Key_Alt, Qt::AltModifier);
    QApplication::sendEvent(this, &key_release);
}

void BrowserWindow::hide_temporary_menu_bar()
{
    if (!exchange(m_menu_bar_temporarily_visible, false))
        return;

    if (auto previous_focus = exchange(m_focus_before_menu_bar, {}); previous_focus && previous_focus->window() == this && focusWidget() == m_application_menu_bar)
        previous_focus->setFocus(Qt::MenuBarFocusReason);

    update_menu_bar_visibility();
}

void BrowserWindow::update_menu_bar_visibility()
{
    if (!m_application_menu_bar)
        return;
    auto show_menu_bar = !page_is_fullscreen() && (!show_menu_bar_option_available() || Application::settings().appearance().show_menu_bar || m_menu_bar_temporarily_visible);
    auto show_menu_controls = show_menu_bar && uses_client_side_decorations() && !isFullScreen() && m_menu_bar_window_controls;
    if (m_menu_bar_window_controls)
        m_menu_bar_window_controls->setVisible(show_menu_controls);
    if constexpr (show_menu_bar_option_available())
        m_tabs_container->set_embedded_menu_bar(m_application_menu_bar, show_menu_bar);
    else
        m_application_menu_bar->setVisible(show_menu_bar);
    // AppKit can reveal the traffic lights over our toolbar in browser full screen.
    // Keep their space stable even while the native menu bar is hidden.
    auto reserve_titlebar = uses_macos_titlebar() || (uses_client_side_decorations() && !isFullScreen());
    m_tabs_container->set_window_controls_visible(!show_menu_controls && reserve_titlebar && !page_is_fullscreen());
}

bool BrowserWindow::page_is_fullscreen() const
{
    return m_fullscreen_mode && m_fullscreen_mode->is_api_fullscreen();
}

void BrowserWindow::update_menu_bar_window_control_icons()
{
    if (!m_menu_bar_minimize_window_button || !m_menu_bar_maximize_window_button || !m_menu_bar_close_window_button)
        return;

    auto is_maximized = this->isMaximized();
    m_menu_bar_minimize_window_button->setIcon(create_chrome_icon(ChromeIcon::WindowMinimize, Theme::chrome_palette(*this)));
    m_menu_bar_maximize_window_button->setIcon(create_chrome_icon(is_maximized ? ChromeIcon::WindowRestore : ChromeIcon::WindowMaximize, Theme::chrome_palette(*this)));
    m_menu_bar_maximize_window_button->setToolTip(is_maximized ? QObject::tr("Restore") : QObject::tr("Maximize"));
    m_menu_bar_close_window_button->setIcon(create_chrome_icon(ChromeIcon::WindowClose, Theme::chrome_palette(*this)));
}

void BrowserWindow::window_control_buttons_changed()
{
    if (m_menu_bar_window_controls) {
        auto on_left = window_controls_on_left();
        auto* leading_room = m_application_menu_bar->cornerWidget(Qt::TopLeftCorner);
        auto* leading_layout = leading_room ? leading_room->layout() : nullptr;
        if (leading_layout && on_left && leading_layout->indexOf(m_menu_bar_window_controls) < 0) {
            m_application_menu_bar->setCornerWidget(nullptr, Qt::TopRightCorner);
            leading_layout->addWidget(m_menu_bar_window_controls);
            leading_layout->setContentsMargins(0, 0, MENU_BAR_LEADING_ROOM, 0);
        } else if (leading_layout && !on_left && m_application_menu_bar->cornerWidget(Qt::TopRightCorner) != m_menu_bar_window_controls) {
            leading_layout->removeWidget(m_menu_bar_window_controls);
            leading_layout->setContentsMargins(MENU_BAR_LEADING_ROOM, 0, 0, 0);
            m_application_menu_bar->setCornerWidget(m_menu_bar_window_controls, Qt::TopRightCorner);
        }
        set_window_control_button_order(*m_menu_bar_window_controls, on_left);
        m_menu_bar_window_controls->setProperty("windowControlsOnLeft", on_left);
        update_menu_bar_visibility();
    }
    m_tabs_container->window_control_buttons_changed();
}

void BrowserWindow::update_window_decoration_state()
{
    clear_resize_cursor();

    auto should_be_frameless = uses_client_side_decorations();
    auto is_frameless = windowFlags().testFlag(Qt::FramelessWindowHint);

    if (is_frameless != should_be_frameless) {
        auto was_visible = isVisible();
        auto was_fullscreen = isFullScreen();
        auto was_maximized = isMaximized();

        set_client_side_decoration_flags(should_be_frameless);

        if (was_visible) {
            if (was_fullscreen)
                showFullScreen();
            else if (was_maximized)
                showMaximized();
            else
                show();
        }
    }

    update_menu_bar_visibility();
    update_window_border();
}

void BrowserWindow::toggle_window_maximized()
{
    if (isMaximized())
        showNormal();
    else
        showMaximized();
}

bool BrowserWindow::start_window_move()
{
    auto* handle = windowHandle();
    if (!handle)
        return false;
#if defined(AK_OS_MACOS)
    if (start_appkit_window_drag(*this))
        return true;
#endif
    return handle->startSystemMove();
}

void BrowserWindow::set_always_on_top(bool always_on_top)
{
    auto flags = windowFlags();
    flags.setFlag(Qt::WindowStaysOnTopHint, always_on_top);

    // NB: setWindowFlags() hides the window, so update the flags of the existing native window instead.
    overrideWindowFlags(flags);
    if (auto* handle = windowHandle())
        handle->setFlags(flags);
#if defined(AK_OS_WINDOWS)
    // Qt gives the native window the styles of the flags, which leave out the frame's.
    give_frameless_window_native_frame_styles();
#endif
}

void BrowserWindow::tab_audio_state_changed(int index)
{
    if (index < 0)
        return;
    if (auto* tab = tab_at(index))
        update_tab_audio_button(*tab);
    update_audio_policy();
}

void BrowserWindow::update_audio_policy()
{
    Tab* policy_active_tab = m_current_tab;
    if (auto focused_tile = m_tabs_container->focused_tile_tab_id(); focused_tile.has_value()) {
        if (auto* focused_tab = tab_host_for_id(focused_tile.value()))
            policy_active_tab = focused_tab;
    }
    bool active_is_audible = policy_active_tab && policy_active_tab->is_loaded() && policy_active_tab->view().is_playing_audio();
    bool active_is_manually_muted = policy_active_tab && policy_active_tab->is_loaded()
        && policy_active_tab->view().page_mute_state() == Web::HTML::MuteState::Muted;
    auto const& settings = Application::settings().tab_settings();

    for (int index = 0; index < tab_count(); ++index) {
        auto* tab = tab_at(index);
        if (!tab || !tab->is_loaded())
            continue;
        bool suppress = tab != policy_active_tab && settings.suppresses_background_audio(active_is_audible, active_is_manually_muted);
        tab->view().set_audio_policy_suppressed(suppress);
        update_tab_audio_button(*tab);
    }
    if (auto* strip = m_tabs_container->tab_stack_strip())
        strip->refresh_audio_state();
}

// The tab is shown playing audio, muted or not, while the view shows it playing audio. A muted tab keeps its button, as
// that is the only way to unmute it.
void BrowserWindow::update_tab_audio_button(Tab& tab)
{
    auto index = tab_index(&tab);
    if (index < 0)
        return;
    auto* tab_bar = m_tabs_container->tab_bar();
    auto shows_playing_audio = tab.is_loaded() && tab.view().tab_indicator_visible(WebView::TabIndicator::PlayingAudio);

    auto* button = tab_bar->tab_audio_button(index);
    if (!tab.is_loaded() || (!shows_playing_audio && !tab.view().audio_policy_suppressed() && tab.view().page_mute_state() == Web::HTML::MuteState::Unmuted)) {
        if (button) {
            tab_bar->set_tab_audio_button(index, nullptr);
            m_tabs_container->update_tab_button_visibility();
        }
        return;
    }

    if (!button) {
        button = new TabBarButton(icon_for_page_mute_state(tab), TabBarButton::Role::Audio);
        button->setObjectName("LadybirdAudioState");
        connect(button, &QPushButton::clicked, this, [&tab]() {
            tab.view().toggle_page_mute_state();
        });
        tab_bar->set_tab_audio_button(index, button);
        m_tabs_container->update_tab_button_visibility();
    }
    button->setIcon(icon_for_page_mute_state(tab));
    button->setToolTip(tool_tip_for_page_mute_state(tab));
}

QIcon BrowserWindow::icon_for_page_mute_state(Tab& tab) const
{
    auto state = tab.view().audio_policy_suppressed() ? Web::HTML::MuteState::Muted : tab.view().page_mute_state();
    switch (state) {
    case Web::HTML::MuteState::Muted:
        return create_chrome_icon(ChromeIcon::VolumeMuted, Theme::chrome_palette(*this));
    case Web::HTML::MuteState::Unmuted:
        return create_chrome_icon(ChromeIcon::Volume, Theme::chrome_palette(*this));
    }

    VERIFY_NOT_REACHED();
}

QString BrowserWindow::tool_tip_for_page_mute_state(Tab& tab) const
{
    if (tab.view().audio_policy_suppressed() && tab.view().page_mute_state() != Web::HTML::MuteState::Muted) {
        switch (Application::settings().tab_settings().audio_policy) {
        case WebView::TabAudioPolicy::OnlyActive:
            return QObject::tr("Audio paused by the Only Active tab setting. Click to mute this tab manually.");
        case WebView::TabAudioPolicy::PrioritizeActive:
            return QObject::tr("Audio paused while the active tab is playing. Click to mute this tab manually.");
        case WebView::TabAudioPolicy::PlayAll:
            break;
        }
    }
    switch (tab.view().page_mute_state()) {
    case Web::HTML::MuteState::Muted:
        return QObject::tr("Unmute tab");
    case Web::HTML::MuteState::Unmuted:
        return QObject::tr("Mute tab");
    }

    VERIFY_NOT_REACHED();
}

void BrowserWindow::show_all_tabs()
{
    m_tabs_container->show_all_tabs();
}

void BrowserWindow::move_focus_between_chrome_and_page()
{
    if (!m_current_tab)
        return;
    if (m_current_tab->view().hasFocus())
        m_current_tab->focus_location_editor();
    else
        m_current_tab->view().setFocus(Qt::ShortcutFocusReason);
}

void BrowserWindow::open_next_tab()
{
    if (m_tab_cycler_active) {
        advance_tab_cycler(1);
        return;
    }
    auto modifiers = QGuiApplication::keyboardModifiers();
    if (modifiers.testFlag(Qt::ControlModifier) || modifiers.testFlag(Qt::MetaModifier)) {
        begin_tab_cycler(1);
        return;
    }

    cycle_tab(1);
}

void BrowserWindow::open_previous_tab()
{
    if (m_tab_cycler_active) {
        advance_tab_cycler(-1);
        return;
    }
    auto modifiers = QGuiApplication::keyboardModifiers();
    if (modifiers.testFlag(Qt::ControlModifier) || modifiers.testFlag(Qt::MetaModifier)) {
        begin_tab_cycler(-1);
        return;
    }

    cycle_tab(-1);
}

bool BrowserWindow::can_switch_to_tab(Tab const& tab) const
{
    auto id = tab.session_tab_id();
    if (!id.has_value() || tab.has_pending_close_request())
        return false;
    auto const* record = session().tab_model().tab(*id);
    if (!record || record->window_id != m_logical_window_id || record->lifecycle == WebView::TabLifecycle::Failed || record->lifecycle == WebView::TabLifecycle::Hibernating)
        return false;
    if (m_hibernation_operation_pending && m_hibernation_operation_tab_id == *id)
        return false;
    return !tab.is_loaded() || tab.view().hibernation_status() == Hub::HibernationStatus::Idle;
}

bool BrowserWindow::can_switch_to_tab(WebView::SessionTabId id) const
{
    if (auto* tab = tab_host_for_id(id))
        return can_switch_to_tab(*tab);
    auto const* record = session().tab_model().tab(id);
    return record && record->window_id == m_logical_window_id && (record->lifecycle == WebView::TabLifecycle::Dormant || record->lifecycle == WebView::TabLifecycle::Hibernated);
}

Vector<WebView::SessionTabId> BrowserWindow::ordered_tab_ids(bool recently_used, Optional<WebView::SessionTabId> anchor) const
{
    // A restored row need not have a QWidget yet. Scan the hosts just once,
    // then filter the model order without materializing any missing rows.
    HashTable<WebView::SessionTabId> blocked;
    for (int index = 0; index < tab_count(); ++index) {
        auto* tab = tab_at(index);
        if (tab && !can_switch_to_tab(*tab))
            blocked.set(tab->logical_tab_id());
    }
    auto const& model = session().tab_model();
    auto ids = model_tab_order();
    ids.remove_all_matching([&](auto id) {
        auto const* record = model.tab(id);
        return anchor != id && (blocked.contains(id) || !record || record->lifecycle == WebView::TabLifecycle::Failed || record->lifecycle == WebView::TabLifecycle::Hibernating);
    });
    if (!recently_used)
        return ids;

    HashMap<WebView::SessionTabId, size_t> positions;
    for (size_t i = 0; i < ids.size(); ++i)
        positions.set(ids[i], i);

    // Committed activations have an exact order even when several share a
    // timestamp. Use the saved time and then strip order for restored tabs.
    HashMap<WebView::SessionTabId, size_t> recency;
    for (size_t i = 0; i < m_recently_used_tab_ids.size(); ++i)
        recency.set(m_recently_used_tab_ids[i], i + 1);
    quick_sort(ids, [&](auto left, auto right) {
        auto left_rank = recency.get(left).value_or(0);
        auto right_rank = recency.get(right).value_or(0);
        if (left_rank != right_rank)
            return left_rank > right_rank;
        auto left_time = model.tab(left)->last_active;
        auto right_time = model.tab(right)->last_active;
        if (left_time != right_time)
            return left_time > right_time;
        return positions.get(left).value() < positions.get(right).value();
    });
    return ids;
}

Optional<WebView::SessionTabId> BrowserWindow::close_return_target(Tab const& closing, Vector<WebView::StackId> const& ancestors) const
{
    if (closing.is_loaded() && closing.view().tab_successor().has_value()) {
        auto successor = *closing.view().tab_successor();
        for (int i = 0; i < tab_count(); ++i) {
            auto* tab = tab_at(i);
            if (tab && tab != &closing && tab->last_view_id() == successor && can_switch_to_tab(*tab))
                return tab->logical_tab_id();
        }
    }

    auto const& settings = Application::settings().tab_settings();
    auto const& model = session().tab_model();
    auto related = settings.activate_related_tab_on_close;
    auto opener = m_opener_by_tab.get(closing.logical_tab_id());
    auto policy = settings.close_tab_activation_policy;

    // The first candidate in policy order wins within its scope. An opener
    // can override that order, but never a nearer group. Resolve collapsed
    // stacks by logical descendants without loading them.
    Optional<WebView::SessionTabId> best;
    auto best_scope = ancestors.size() + 1;
    auto consider = [&](WebView::SessionTabId id) {
        if (id == closing.logical_tab_id())
            return;
        size_t scope = ancestors.size();
        if (related && !ancestors.is_empty()) {
            for (auto parent : stack_ancestors(model.tab(id)->parent_stack)) {
                if (auto common = ancestors.find_first_index(parent); common.has_value()) {
                    scope = common.value();
                    break;
                }
            }
        }
        if (scope < best_scope || (scope == best_scope && related && opener == id)) {
            best_scope = scope;
            best = id;
        }
    };

    if (policy == WebView::CloseTabActivationPolicy::RecentlyUsed) {
        for (auto id : ordered_tab_ids(true))
            consider(id);
    } else {
        auto ids = ordered_tab_ids(false, closing.logical_tab_id());
        auto index = ids.find_first_index(closing.logical_tab_id());
        if (!index.has_value())
            return {};
        auto direction = policy == WebView::CloseTabActivationPolicy::RightInTabOrder ? 1 : -1;
        for (auto step : { direction, -direction }) {
            for (int i = static_cast<int>(*index) + step; i >= 0 && static_cast<size_t>(i) < ids.size(); i += step)
                consider(ids[i]);
        }
    }
    return best;
}

void BrowserWindow::cycle_tab(int direction)
{
    auto ids = ordered_tab_ids(Application::settings().tab_settings().cycle_order == WebView::TabCycleOrder::RecentlyUsed);
    if (!m_current_tab || ids.is_empty())
        return;
    auto current = ids.find_first_index(m_current_tab->logical_tab_id());
    auto index = current.value_or(direction > 0 ? ids.size() - 1 : 0);
    auto next = direction > 0 ? (index + 1) % ids.size() : (index == 0 ? ids.size() - 1 : index - 1);
    if (ids[next] != m_current_tab->logical_tab_id())
        activate_logical_tab(ids[next]);
}

void BrowserWindow::activate_previous_usable_tab()
{
    for (auto id : ordered_tab_ids(true)) {
        if (m_current_tab && m_current_tab->logical_tab_id() == id)
            continue;
        if (activate_logical_tab(id))
            return;
    }
}

void BrowserWindow::begin_tab_cycler(int direction)
{
    auto const& settings = Application::settings().tab_settings();
    m_tab_cycler_snapshot.clear();
    m_tab_cycler_all_tabs = ordered_tab_ids(settings.cycle_order == WebView::TabCycleOrder::RecentlyUsed);
    if (m_tab_cycler_all_tabs.size() < 2)
        return;

    auto modifiers = QGuiApplication::keyboardModifiers();
    m_tab_cycler_modifier = modifiers.testFlag(Qt::MetaModifier) ? Qt::MetaModifier : Qt::ControlModifier;
    m_tab_cycler_active = true;
    auto active = session().tab_model().active_tab(m_logical_window_id);
    m_tab_cycler_current = active.has_value() ? active : Optional<WebView::SessionTabId> { m_tab_cycler_all_tabs.first() };

    if (!settings.show_tab_cycler) {
        m_tab_cycler_inactive_only = false;
        m_tab_cycler_snapshot = m_tab_cycler_all_tabs;
        advance_tab_cycler(direction);
        return;
    }

    if (!m_tab_cycler_popup) {
        auto* popup = new QFrame(this);
        popup->setObjectName("TabCyclerPopup");
        // Keep the cycler in browser-local coordinates instead of asking the desktop window manager to place a Tool
        // window. A native child surface also lets it stack above the page compositor without activating itself.
        popup->setAttribute(Qt::WA_DontCreateNativeAncestors);
        popup->setAttribute(Qt::WA_NativeWindow);
        popup->setAttribute(Qt::WA_ShowWithoutActivating);
        popup->setFrameShape(QFrame::StyledPanel);
        popup->setFocusPolicy(Qt::NoFocus);
        auto* layout = new QVBoxLayout(popup);
        layout->setContentsMargins(10, 10, 10, 10);
        layout->setSpacing(8);
        auto* list = new QListWidget(popup);
        list->setObjectName("TabCyclerList");
        list->setAccessibleName(QObject::tr("Open tabs"));
        list->setFocusPolicy(Qt::NoFocus);
        list->setSelectionMode(QAbstractItemView::SingleSelection);
        list->setWordWrap(true);
        list->setUniformItemSizes(false);
        QObject::connect(list, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
            if (!item)
                return;
            auto id = static_cast<WebView::SessionTabId>(item->data(Qt::UserRole).toLongLong());
            if (!m_tab_cycler_row_by_id.contains(id))
                return;
            m_tab_cycler_current = id;
            // Finish after Qt dispatches itemClicked; clearing the clicked item
            // synchronously would destroy it while the view is still handling the event.
            QTimer::singleShot(0, this, [this] {
                if (m_tab_cycler_active)
                    finish_tab_cycler(true);
            });
        });
        auto* inactive_only = new QToolButton(popup);
        inactive_only->setObjectName("TabCyclerOnlyInactive");
        inactive_only->setToolButtonStyle(Qt::ToolButtonTextOnly);
        inactive_only->setCheckable(true);
        inactive_only->setFocusPolicy(Qt::NoFocus);
        inactive_only->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        inactive_only->setText(QObject::tr("Only inactive tabs (%1 days)").arg(static_cast<int>(Application::settings().tab_settings().inactive_tab_days)));
        inactive_only->setAccessibleDescription(QObject::tr("Filters by saved last-active time. Sleeping tabs are not loaded."));
        layout->addWidget(inactive_only);
        layout->addWidget(list);
        auto* covers = new AlbumCoverSwitcher(popup);
        covers->hide();
        covers->loaded_view = [this](WebView::SessionTabId id) -> WebContentView* {
            auto* tab = tab_host_for_id(id);
            return tab && tab->is_loaded() ? &tab->view() : nullptr;
        };
        covers->on_step = [this](int step) {
            if (m_tab_cycler_active && !m_tab_cycler_snapshot.is_empty())
                advance_tab_cycler(step);
        };
        covers->on_choose = [this](WebView::SessionTabId id) {
            if (!m_tab_cycler_active || !m_tab_cycler_snapshot.contains_slow(id) || !can_switch_to_tab(id))
                return;
            m_tab_cycler_current = id;
            finish_tab_cycler(true);
        };
        layout->addWidget(covers, 1);
        m_tab_cycler_covers = covers;
        auto* status = new QLabel(popup);
        status->setObjectName("TabCyclerStatus");
        status->setWordWrap(true);
        status->hide();
        layout->addWidget(status);
        auto* preview = new QLabel(popup);
        preview->setObjectName("TabCyclerPreview");
        preview->setAlignment(Qt::AlignCenter);
        preview->setMinimumHeight(90);
        preview->setMaximumHeight(220);
        preview->hide();
        layout->addWidget(preview);
        m_tab_cycler_popup = popup;
        m_tab_cycler_only_inactive = inactive_only;
        m_tab_cycler_list = list;
        m_tab_cycler_status = status;
        m_tab_cycler_preview = preview;
        QObject::connect(inactive_only, &QToolButton::toggled, this, [this](bool checked) {
            refresh_tab_cycler_filter(checked);
        });
    }

    m_tab_cycler_only_inactive->setText(QObject::tr("Only inactive tabs (%1 days)").arg(static_cast<int>(settings.inactive_tab_days)));
    if (m_tab_cycler_only_inactive->isChecked() != m_tab_cycler_inactive_only)
        m_tab_cycler_only_inactive->setChecked(m_tab_cycler_inactive_only);
    else
        refresh_tab_cycler_filter(m_tab_cycler_inactive_only);
    if (!m_tab_cycler_snapshot.is_empty()) {
        auto active = session().tab_model().active_tab(m_logical_window_id);
        if (active.has_value() && !m_tab_cycler_snapshot.contains_slow(active.value()))
            m_tab_cycler_current = active;
        advance_tab_cycler(direction);
    }
    if (m_tab_cycler_popup) {
        update_tab_cycler_chrome();
        position_tab_cycler_popup();
        m_tab_cycler_popup->show();
        m_tab_cycler_popup->raise();
    }
}

void BrowserWindow::update_tab_cycler_chrome()
{
    if (!m_tab_cycler_popup)
        return;

    auto palette = Theme::chrome_palette(*this);
    auto const& chrome = Theme::chrome(palette);
    auto surface = chrome.toolbar;
    auto alternate_surface = chrome.strip;
    auto text = chrome.text;
    auto disabled_text = chrome.disabled;
    auto border = chrome.divider;
    auto selected = Theme::accent_fill();

    for (auto group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled }) {
        palette.setColor(group, QPalette::Window, surface);
        palette.setColor(group, QPalette::WindowText, group == QPalette::Disabled ? disabled_text : text);
        palette.setColor(group, QPalette::Base, alternate_surface);
        palette.setColor(group, QPalette::AlternateBase, surface);
        palette.setColor(group, QPalette::Text, group == QPalette::Disabled ? disabled_text : text);
        palette.setColor(group, QPalette::Button, surface);
        palette.setColor(group, QPalette::ButtonText, group == QPalette::Disabled ? disabled_text : text);
        palette.setColor(group, QPalette::Highlight, selected);
        palette.setColor(group, QPalette::HighlightedText, Qt::white);
    }

    m_tab_cycler_popup->setPalette(palette);
    m_tab_cycler_popup->setFont(QApplication::font());
    m_tab_cycler_popup->setAutoFillBackground(true);
    if (m_tab_cycler_list) {
        m_tab_cycler_list->setPalette(palette);
        m_tab_cycler_list->setFont(QApplication::font());
        m_tab_cycler_list->viewport()->setPalette(palette);
        m_tab_cycler_list->viewport()->setAutoFillBackground(true);
        m_tab_cycler_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    if (m_tab_cycler_only_inactive) {
        m_tab_cycler_only_inactive->setPalette(palette);
        m_tab_cycler_only_inactive->setFont(QApplication::font());
    }
    if (m_tab_cycler_status) {
        m_tab_cycler_status->setPalette(palette);
        m_tab_cycler_status->setFont(QApplication::font());
    }
    if (m_tab_cycler_preview) {
        m_tab_cycler_preview->setPalette(palette);
        m_tab_cycler_preview->setFont(QApplication::font());
        m_tab_cycler_preview->setAutoFillBackground(true);
    }

    auto css = QStringLiteral(
        "QFrame#TabCyclerPopup { background-color: %1; color: %2; border: 1px solid %3; }"
        "QListWidget#TabCyclerList { background-color: %4; color: %2; border: 1px solid %3; outline: none; }"
        "QListWidget#TabCyclerList::item { padding: 6px 8px; border-radius: 4px; }"
        "QListWidget#TabCyclerList::item:selected { background-color: %5; color: #ffffff; }"
        "QListWidget#TabCyclerList::item:selected:focus { border: 1px solid %6; }"
        "QToolButton#TabCyclerOnlyInactive { background-color: %4; color: %2; border: 1px solid %3; border-radius: 4px; padding: 5px 8px; text-align: left; }"
        "QToolButton#TabCyclerOnlyInactive:checked { background-color: %5; color: #ffffff; border-color: %5; }"
        "QToolButton#TabCyclerOnlyInactive:hover, QToolButton#TabCyclerOnlyInactive:focus { border-color: %6; }"
        "QToolButton#TabCyclerOnlyInactive:disabled { color: %7; }"
        "QLabel#TabCyclerStatus, QLabel#TabCyclerPreview { color: %2; }"
        "QLabel#TabCyclerPreview { background-color: %4; border: 1px solid %3; }")
                   .arg(ChromeStyle::style_sheet_color(surface),
                       ChromeStyle::style_sheet_color(text),
                       ChromeStyle::style_sheet_color(border),
                       ChromeStyle::style_sheet_color(alternate_surface),
                       ChromeStyle::style_sheet_color(selected),
                       ChromeStyle::style_sheet_color(Theme::focus_edge()),
                       ChromeStyle::style_sheet_color(disabled_text));
    m_tab_cycler_popup->setStyleSheet(css);
    if (m_tab_cycler_popup->isVisible())
        position_tab_cycler_popup();
}

void BrowserWindow::position_tab_cycler_popup()
{
    if (!m_tab_cycler_popup)
        return;

    auto horizontal_inset = min(16, width() / 4);
    auto vertical_inset = min(16, height() / 4);
    auto bounds = rect().adjusted(horizontal_inset, vertical_inset, -horizontal_inset, -vertical_inset);
    if (bounds.isEmpty())
        bounds = rect();
    if (bounds.isEmpty())
        return;

    bool album = m_tab_cycler_covers && !m_tab_cycler_covers->isHidden();
    auto max_width = min(album ? 880 : 640, bounds.width());
    auto max_height = min(max(260, height() * 2 / 3), bounds.height());
    m_tab_cycler_popup->setMinimumSize(min(360, max_width), min(200, max_height));
    m_tab_cycler_popup->setMaximumSize(max_width, max_height);
    m_tab_cycler_popup->adjustSize();
    auto popup_size = album ? QSize(max_width, min(max_height, 470)) : m_tab_cycler_popup->size().boundedTo(bounds.size());
    popup_size = popup_size.expandedTo(QSize(min(360, bounds.width()), min(200, bounds.height())));
    m_tab_cycler_popup->resize(popup_size);
    m_tab_cycler_popup->move(bounds.center() - QPoint { popup_size.width() / 2, popup_size.height() / 2 });
}

void BrowserWindow::refresh_tab_cycler_filter(bool only_inactive)
{
    m_tab_cycler_inactive_only = only_inactive;
    auto previous = m_tab_cycler_current;
    auto old_index = previous.has_value() ? m_tab_cycler_snapshot.find_first_index(*previous) : Optional<size_t> {};
    m_tab_cycler_snapshot.clear();
    auto now_ms = UnixDateTime::now().milliseconds_since_epoch();
    auto inactive_threshold_ms = static_cast<i64>(Application::settings().tab_settings().inactive_tab_days) * 24 * 60 * 60 * 1000;
    for (auto id : m_tab_cycler_all_tabs) {
        auto const* record = session().tab_model().tab(id);
        if (!record || record->window_id != m_logical_window_id)
            continue;
        auto last_active_ms = record->last_active.milliseconds_since_epoch();
        bool is_inactive = last_active_ms > 0 && now_ms >= last_active_ms && now_ms - last_active_ms >= inactive_threshold_ms;
        if (!only_inactive || is_inactive)
            m_tab_cycler_snapshot.append(id);
    }
    if (previous.has_value() && m_tab_cycler_snapshot.contains_slow(previous.value())) {
        m_tab_cycler_current = previous;
    } else if (!m_tab_cycler_snapshot.is_empty()) {
        m_tab_cycler_current = m_tab_cycler_snapshot[min(old_index.value_or(0), m_tab_cycler_snapshot.size() - 1)];
    } else {
        m_tab_cycler_current.clear();
    }
    rebuild_tab_cycler_list();
}

void BrowserWindow::advance_tab_cycler(int direction)
{
    if (m_tab_cycler_snapshot.is_empty()) {
        finish_tab_cycler(false);
        return;
    }
    auto current_index = m_tab_cycler_current.has_value() ? m_tab_cycler_snapshot.find_first_index(m_tab_cycler_current.value()) : Optional<size_t> {};
    auto index = current_index.value_or(direction > 0 ? m_tab_cycler_snapshot.size() - 1 : 0);
    for (size_t attempt = 0; attempt < m_tab_cycler_snapshot.size(); ++attempt) {
        if (direction > 0)
            index = (index + 1) % m_tab_cycler_snapshot.size();
        else
            index = index == 0 ? m_tab_cycler_snapshot.size() - 1 : index - 1;
        auto id = m_tab_cycler_snapshot[index];
        if (can_switch_to_tab(id)) {
            m_tab_cycler_current = id;
            update_tab_cycler();
            return;
        }
    }
    finish_tab_cycler(false);
}

void BrowserWindow::rebuild_tab_cycler_list()
{
    if (!m_tab_cycler_list || !m_tab_cycler_popup || !m_tab_cycler_status)
        return;
    QSignalBlocker block_list_signals(m_tab_cycler_list);
    m_tab_cycler_list->clear();
    m_tab_cycler_row_by_id.clear();
    auto const& settings = Application::settings().tab_settings();
    if (settings.cycler_presentation == WebView::TabCyclerPresentation::AlbumCover) {
        update_tab_cycler();
        return;
    }
    auto now_ms = UnixDateTime::now().milliseconds_since_epoch();
    auto inactive_threshold_ms = static_cast<i64>(settings.inactive_tab_days) * 24 * 60 * 60 * 1000;
    for (auto id : m_tab_cycler_snapshot) {
        auto const* record = session().tab_model().tab(id);
        if (!record || record->window_id != m_logical_window_id)
            continue;
        auto const& title = record->display_title_override.value_or(record->title);
        auto* item = new QListWidgetItem(m_tab_favicons.get(id).value_or(QIcon {}), qstring_from_ak_string(title), m_tab_cycler_list);
        item->setData(Qt::UserRole, QVariant::fromValue<qlonglong>(id));
        m_tab_cycler_row_by_id.set(id, m_tab_cycler_list->row(item));
        Vector<String> details;
        auto last_active_ms = record->last_active.milliseconds_since_epoch();
        if (last_active_ms > 0 && now_ms >= last_active_ms && now_ms - last_active_ms >= inactive_threshold_ms) {
            auto age_days = (now_ms - last_active_ms) / (24 * 60 * 60 * 1000);
            details.append(MUST(String::formatted("Inactive for {} days", age_days)));
        }
        if (settings.show_tab_memory_usage) {
            bool memory_reported = false;
            if (auto* tab = tab_host_for_id(id); tab && tab->is_loaded()) {
                auto const& stats = tab->performance_stats();
                if (stats.memory_bytes.has_value()) {
                    auto memory = WebView::format_performance_bytes(stats.memory_bytes.value());
                    if (stats.other_tabs_sharing_processes > 0)
                        details.append(MUST(String::formatted("Estimated memory: {}; shared with {} other tabs", memory, stats.other_tabs_sharing_processes)));
                    else
                        details.append(MUST(String::formatted("Estimated memory: {}", memory)));
                    memory_reported = true;
                }
            }
            if (!memory_reported)
                details.append("Memory estimate unavailable"_string);
        }
        if (!details.is_empty()) {
            StringBuilder detail_text;
            for (size_t index = 0; index < details.size(); ++index) {
                if (index > 0)
                    detail_text.append(" · "sv);
                detail_text.append(details[index]);
            }
            auto details_string = detail_text.to_string_without_validation();
            item->setToolTip(qstring_from_ak_string(details_string));
            item->setData(Qt::AccessibleDescriptionRole, qstring_from_ak_string(details_string));
            item->setText(QStringLiteral("%1\n%2").arg(qstring_from_ak_string(title), qstring_from_ak_string(details_string)));
            item->setSizeHint(QSize(600, m_tab_cycler_list->fontMetrics().height() * 3 + 12));
        }
    }
    update_tab_cycler();
}

void BrowserWindow::update_tab_cycler()
{
    if (!m_tab_cycler_list || !m_tab_cycler_popup || !m_tab_cycler_status)
        return;
    QSignalBlocker block_list_signals(m_tab_cycler_list);
    auto const& settings = Application::settings().tab_settings();
    if (!settings.show_tab_cycler)
        return;
    bool no_results = m_tab_cycler_snapshot.is_empty();
    m_tab_cycler_status->setText(no_results
            ? QObject::tr("No tabs have been inactive for at least %1 days.").arg(static_cast<int>(settings.inactive_tab_days))
            : QObject::tr("%1 tabs in this window").arg(static_cast<qulonglong>(m_tab_cycler_snapshot.size())));
    m_tab_cycler_status->setVisible(no_results);
    bool album = settings.cycler_presentation == WebView::TabCyclerPresentation::AlbumCover;
    m_tab_cycler_list->setVisible(!album);
    m_tab_cycler_covers->setVisible(album && !no_results);
    if (album) {
        m_tab_cycler_preview->hide();
        auto index = m_tab_cycler_current.has_value() ? m_tab_cycler_snapshot.find_first_index(*m_tab_cycler_current) : Optional<size_t> {};
        if (!index.has_value()) {
            m_tab_cycler_covers->clear();
            return;
        }
        int selected = static_cast<int>(*index);
        int count = static_cast<int>(m_tab_cycler_snapshot.size());
        QList<AlbumCoverSwitcher::Cover> covers;
        // Reserve the extra slot on the right for even counts, avoiding duplicate IDs.
        for (int offset = -min(2, (count - 1) / 2); offset <= min(2, count / 2); ++offset) {
            auto id = m_tab_cycler_snapshot[(selected + count + offset) % count];
            auto const* record = session().tab_model().tab(id);
            if (!record || record->window_id != m_logical_window_id)
                continue;
            auto title = qstring_from_ak_string(record->display_title_override.value_or(record->title));
            QStringList details;
            if (record->url.host().has_value())
                details.append(qstring_from_ak_string(record->url.serialized_host()));
            if (record->parent_stack.has_value()) {
                if (auto const* stack = session().tab_model().stack(*record->parent_stack))
                    details.append(stack->name.is_empty() ? tr("Unnamed stack") : qstring_from_ak_string(stack->name));
            }
            auto* tab = tab_host_for_id(id);
            bool loaded = tab && tab->is_loaded();
            if (record->muted || (loaded && (tab->view().audio_policy_suppressed() || tab->view().page_mute_state() == Web::HTML::MuteState::Muted)))
                details.append(tr("Muted"));
            else if (loaded && tab->view().is_playing_audio())
                details.append(tr("Playing audio"));
            if (!loaded)
                details.append(tr("Unloaded"));
            covers.append(AlbumCoverSwitcher::Cover {
                .id = id,
                .offset = offset,
                .icon = m_tab_favicons.get(id).value_or(m_tab_favicon_fallback),
                .title = title.isEmpty() ? tr("Untitled tab") : title,
                .detail = details.join(QStringLiteral(" · ")),
            });
        }
        m_tab_cycler_covers->set_covers(AK::move(covers), selected + 1, count);
        return;
    }
    Optional<int> selected_row;
    if (m_tab_cycler_current.has_value()) {
        if (auto row = m_tab_cycler_row_by_id.get(m_tab_cycler_current.value()); row.has_value())
            selected_row = row.value();
    }
    if (selected_row.has_value() && selected_row.value() < m_tab_cycler_list->count()) {
        m_tab_cycler_list->setCurrentRow(selected_row.value());
        if (auto* item = m_tab_cycler_list->item(selected_row.value()))
            m_tab_cycler_list->scrollToItem(item, QAbstractItemView::EnsureVisible);
    } else {
        m_tab_cycler_list->setCurrentRow(-1);
    }

    if (!m_tab_cycler_preview)
        return;
    if (no_results) {
        m_tab_cycler_preview->hide();
        return;
    }
    if (Application::settings().tab_settings().cycler_presentation != WebView::TabCyclerPresentation::Thumbnails) {
        m_tab_cycler_preview->hide();
        return;
    }
    m_tab_cycler_preview->show();
    m_tab_cycler_preview->clear();
    if (m_tab_cycler_current.has_value()) {
        if (auto* tab = tab_host_for_id(m_tab_cycler_current.value()); tab && tab->is_loaded()) {
            if (auto thumbnail = tab->view().tab_preview_pixmap({ 360, 200 }); thumbnail.has_value()) {
                m_tab_cycler_preview->setPixmap(*thumbnail);
                return;
            }
        }
    }
    m_tab_cycler_preview->setText(QObject::tr("A thumbnail is not available for this tab."));
}

void BrowserWindow::finish_tab_cycler(bool commit)
{
    auto target = m_tab_cycler_current;
    m_tab_cycler_active = false;
    m_tab_cycler_current.clear();
    m_tab_cycler_snapshot.clear();
    m_tab_cycler_all_tabs.clear();
    m_tab_cycler_row_by_id.clear();
    if (m_tab_cycler_popup)
        m_tab_cycler_popup->hide();
    if (m_tab_cycler_list)
        m_tab_cycler_list->clear();
    if (m_tab_cycler_covers)
        m_tab_cycler_covers->clear();
    if (commit && target.has_value() && can_switch_to_tab(*target))
        activate_logical_tab(*target);
}

void BrowserWindow::show_find_in_page()
{
    if (!m_current_tab)
        return;

    m_current_tab->show_find_in_page();
}

QRect BrowserWindow::rect_fitted_into(QRect rect, QRect const& bounds)
{
    rect.setSize(rect.size().boundedTo(bounds.size()));
    rect.moveLeft(clamp(rect.left(), bounds.left(), bounds.right() - rect.width() + 1));
    rect.moveTop(clamp(rect.top(), bounds.top(), bounds.bottom() - rect.height() + 1));
    return rect;
}

void BrowserWindow::place_popup_window(Web::HTML::WebViewHints const& hints, QScreen const& opener_screen)
{
    // NB: The window must be shown, as Qt does not lay out a hidden window, so the size of the tab bar and toolbar is not
    //     known before that.
    VERIFY(isVisible());

    // A page asks for the position of the window's frame, as that is the position it sees.
    auto position = pos();
    if (hints.screen_x.has_value())
        position.setX(hints.screen_x->value());
    if (hints.screen_y.has_value())
        position.setY(hints.screen_y->value());

    // NB: A Wayland compositor decides where a window goes and does not tell where that is. The window is then taken to
    //     be on the screen of the window it was opened from.
    static bool const is_wayland = QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    auto const* target_screen = is_wayland ? nullptr : QGuiApplication::screenAt(position);
    if (!target_screen)
        target_screen = &opener_screen;
    auto available_geometry = target_screen->availableGeometry();

    // A page asks for the size of its viewport, so the window is larger than that by the size of what is around the
    // viewport. A size of 0 leaves the size of the window as it is.
    auto size_around_viewport = size() - view().size();
    auto frame_size = frameGeometry().size() - size();
    auto window_size = size();
    if (hints.width.has_value() && hints.width->value() > 0)
        window_size.setWidth(min(hints.width->value(), available_geometry.width()) + size_around_viewport.width());
    if (hints.height.has_value() && hints.height->value() > 0)
        window_size.setHeight(min(hints.height->value(), available_geometry.height()) + size_around_viewport.height());
    resize(window_size.boundedTo(available_geometry.size() - frame_size));

    move(rect_fitted_into({ position, frameGeometry().size() }, available_geometry).topLeft());
}

void BrowserWindow::enter_fullscreen()
{
    m_tabs_container->set_tab_bar_visible(false);
    update_menu_bar_visibility();

    // The window comes back in the state it had: A window the user already made full screen stays so after the page
    // leaves full screen, and a maximized one is maximized again.
    m_window_was_fullscreen_before_page = isFullScreen();
    m_window_was_maximized_before_page = isMaximized();
    setWindowState(windowState() | Qt::WindowFullScreen);
    m_tabs_container->update_bookmarks_bar_visibility();
}

void BrowserWindow::exit_fullscreen()
{
    if (!current_tab())
        return;
    m_tabs_container->set_tab_bar_visible(true);
    update_menu_bar_visibility();

    // A full-screen window is no longer maximized, so it has to ask to be maximized again. On macOS, the window is
    // zoomed again as it leaves full screen, and asking for the normal state would then unzoom it.
    if (!m_window_was_fullscreen_before_page) {
        auto state = windowState() & ~Qt::WindowFullScreen;
        if (m_window_was_maximized_before_page)
            state |= Qt::WindowMaximized;
        setWindowState(state);
    }

    m_tabs_container->update_bookmarks_bar_visibility();
}

bool BrowserWindow::event(QEvent* event)
{
    if (event->type() == QEvent::Show)
        report_window_to_hub();
#if defined(AK_OS_WINDOWS)
    if (event->type() == QEvent::WinIdChange)
        give_frameless_window_native_frame_styles();
#endif
#if defined(AK_OS_MACOS)
    if (event->type() == QEvent::Show) {
        hide_appkit_window_title(*this);
        offset_appkit_window_controls(*this, 3, 3);
    }
    if (event->type() == QEvent::PlatformSurface
        && static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated) {
        QTimer::singleShot(0, this, [this] {
            if (!internalWinId())
                return;
            hide_appkit_window_title(*this);
            offset_appkit_window_controls(*this, 3, 3);
        });
    }
#endif

    // NB: Qt activates the window that gains the focus before it deactivates the one that loses it, so the Hub never
    //     sees the focus leave the browser as it moves between two of its windows.
    if (event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate)
        report_window_to_hub();

    if (event->type() == QEvent::WindowActivate) {
        Application::the().set_active_window(*this);
        Application::the().report_active_view();
        // A quit raises and closes windows in its own order, so the restore order keeps how they were used before it.
        if (!Application::the().is_quit_in_progress())
            report_activation_to_session_store();
        auto refresh_cursor = [this] { refresh_resize_cursor(mapFromGlobal(QCursor::pos())); };
        QTimer::singleShot(0, this, refresh_cursor);
        QTimer::singleShot(50, this, refresh_cursor);
    } else if (event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide) {
        clear_resize_cursor();
        m_alt_key_pressed_alone = false;
        hide_temporary_menu_bar();
    }

    return QMainWindow::event(event);
}

bool BrowserWindow::eventFilter(QObject* object, QEvent* event)
{
    if (handle_chrome_radial_input(object, event))
        return true;
    if (m_stack_name_editor && object == m_stack_name_editor.data() && event->type() == QEvent::KeyPress) {
        auto* key_event = static_cast<QKeyEvent*>(event);
        if (key_event->key() == Qt::Key_Escape) {
            cancel_stack_name_edit();
            return true;
        }
    }
    auto* widget = as_if<QWidget>(object);
    if (widget && s_resize_cursor_owner) {
        if ((event->type() == QEvent::Show && widget->windowType() == Qt::Popup)
            || (event->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton)
            || ((event->type() == QEvent::Enter || event->type() == QEvent::MouseMove) && widget->window() != s_resize_cursor_owner))
            s_resize_cursor_owner->clear_resize_cursor();
    }
    if (!widget || widget->window() != this)
        return QMainWindow::eventFilter(object, event);
    if (m_tab_cycler_active) {
        // Keep cycler navigation ahead of page and window shortcuts while Ctrl is held.
        if (event->type() == QEvent::ShortcutOverride) {
            auto key = static_cast<QKeyEvent const&>(*event).key();
            if (key == Qt::Key_Escape || (m_tab_cycler_covers && m_tab_cycler_covers->isVisible()
                    && (key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Return || key == Qt::Key_Enter))) {
                event->accept();
                return true;
            }
        }
        if (event->type() == QEvent::WindowDeactivate && widget == this) {
            finish_tab_cycler(false);
        } else if (event->type() == QEvent::KeyRelease || event->type() == QEvent::KeyPress) {
            auto const& key = static_cast<QKeyEvent const&>(*event);
            if (event->type() == QEvent::KeyPress && m_tab_cycler_covers && m_tab_cycler_covers->isVisible()) {
                if (key.key() == Qt::Key_Left || key.key() == Qt::Key_Right) {
                    advance_tab_cycler(key.key() == Qt::Key_Left ? -1 : 1);
                    return true;
                }
                if (key.key() == Qt::Key_Return || key.key() == Qt::Key_Enter) {
                    finish_tab_cycler(true);
                    return true;
                }
            }
            auto modifier_key = m_tab_cycler_modifier == Qt::MetaModifier ? Qt::Key_Meta : Qt::Key_Control;
            if (event->type() == QEvent::KeyRelease && key.key() == modifier_key && !key.isAutoRepeat()) {
                finish_tab_cycler(true);
                return true;
            }
            if (event->type() == QEvent::KeyPress && key.key() == Qt::Key_Escape) {
                finish_tab_cycler(false);
                return true;
            }
        }
    }
    if constexpr (show_menu_bar_option_available())
        handle_menu_bar_event(*widget, *event);
    if (!m_extension_digit_shortcuts.is_empty() && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)
        && widget == QApplication::focusWidget() && !qobject_cast<WebContentView*>(widget)) {
        auto const& key_event = static_cast<QKeyEvent const&>(*event);
        auto shortcut = extension_digit_shortcut(key_event);
        if (m_extension_digit_shortcuts.contains(shortcut)) {
            event->accept();
            if (event->type() == QEvent::KeyPress && !key_event.isAutoRepeat())
                activate_extension_command(shortcut);
            return true;
        }
    }
    if (!has_chrome_in_titlebar())
        return QMainWindow::eventFilter(object, event);

    // A double click whose first click landed on another widget, such as the sidebar's toggle, which then moved away
    // from under the pointer, is no double click on what is under the pointer now. On the empty chrome, it does not
    // toggle whether the window is maximized. Other widgets still get it, as it is their only event for that click.
    // NB: Widgets get the second click of a double click only as a double click, not as a press. An event that a
    //     widget ignores goes on to its parent, and is seen here again with the same timestamp. Only the widget it
    //     first went to counts.
    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() == Qt::LeftButton) {
            if (event->type() == QEvent::MouseButtonPress && mouse_event->timestamp() != m_last_left_press_timestamp) {
                m_last_left_press_widget = widget;
                m_last_left_press_timestamp = mouse_event->timestamp();
            } else if (event->type() == QEvent::MouseButtonDblClick && mouse_event->timestamp() != m_last_double_click_timestamp) {
                m_last_double_click_timestamp = mouse_event->timestamp();
                m_double_click_started_elsewhere = m_last_left_press_widget != widget;
                m_last_left_press_widget = widget;
                m_last_left_press_timestamp = mouse_event->timestamp();
            }
        }
    }

    if (event->type() == QEvent::ContextMenu) {
        if (widget->contextMenuPolicy() == Qt::PreventContextMenu)
            return QMainWindow::eventFilter(object, event);

        auto* context_menu_event = static_cast<QContextMenuEvent*>(event);
        auto position = context_menu_event->pos();
        auto is_empty_menu_bar_area = widget == m_application_menu_bar && m_application_menu_bar->actionAt(position) == nullptr;
        if (!is_empty_window_drag_region(*widget, position) && !is_empty_menu_bar_area)
            return QMainWindow::eventFilter(object, event);

        show_window_context_menu(context_menu_event->globalPos());
        return true;
    }

    if (event->type() == QEvent::Leave) {
        if (widget == this)
            clear_resize_cursor();
        else if (s_resize_cursor_owner == this)
            update_resize_cursor(mapFromGlobal(QCursor::pos()));
        return QMainWindow::eventFilter(object, event);
    }

    if (event->type() == QEvent::MouseButtonRelease) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->buttons() == Qt::NoButton && !QApplication::overrideCursor())
            refresh_resize_cursor(mapFromGlobal(mouse_event->globalPosition().toPoint()));
        return QMainWindow::eventFilter(object, event);
    }

    auto is_press = event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick;
    if (!is_press && event->type() != QEvent::Enter && event->type() != QEvent::MouseMove)
        return QMainWindow::eventFilter(object, event);

    auto position = widget->mapTo(this, static_cast<QSinglePointEvent*>(event)->position().toPoint());
    auto is_button = qobject_cast<QAbstractButton*>(object) != nullptr;

    // The window controls run to the window's edge. While the window can be resized, that edge still resizes it.
    if (is_button && uses_client_side_decorations() && !isMaximized() && !isFullScreen()) {
        if (auto edges = resize_edges_for_position(position); edges & (Qt::LeftEdge | Qt::RightEdge)) {
            // NB: Even if the resize does not start, a press here must not reach the button and close the window.
            if (is_press) {
                auto* handle = windowHandle();
                if (handle && event->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton)
                    handle->startSystemResize(edges);
                return true;
            }
            is_button = false;
        }
    }

    if (!is_press) {
        if (is_button)
            clear_resize_cursor();
        else
            update_resize_cursor(position);
        return QMainWindow::eventFilter(object, event);
    }

    if (is_button)
        return QMainWindow::eventFilter(object, event);

    auto* mouse_event = static_cast<QMouseEvent*>(event);
    if (mouse_event->button() != Qt::LeftButton)
        return QMainWindow::eventFilter(object, event);

    auto edges = uses_client_side_decorations() ? resize_edges_for_position(position) : Qt::Edges {};
    if (event->type() == QEvent::MouseButtonPress && !isMaximized() && !isFullScreen()) {
        if (edges != Qt::Edges {}) {
            auto* handle = windowHandle();
            if (handle && handle->startSystemResize(edges))
                return true;
        }
    }

    if (is_empty_window_drag_region(*widget, mouse_event->position().toPoint()) && !isFullScreen()) {
        if (event->type() == QEvent::MouseButtonDblClick) {
            if (!m_double_click_started_elsewhere)
                toggle_window_maximized();
            return true;
        }

        if (start_window_move())
            return true;
    }

    if (isFullScreen() || widget != m_application_menu_bar || m_application_menu_bar->actionAt(mouse_event->position().toPoint()) != nullptr)
        return QMainWindow::eventFilter(object, event);

    if (event->type() == QEvent::MouseButtonDblClick) {
        if (!m_double_click_started_elsewhere)
            toggle_window_maximized();
        return true;
    }

    if (start_window_move())
        return true;

    return QMainWindow::eventFilter(object, event);
}

Qt::Edges BrowserWindow::resize_edges_for_position(QPoint const& position) const
{
    Qt::Edges edges;
    auto in_left_resize_edge = position.x() <= WINDOW_RESIZE_BORDER_WIDTH;
    auto in_right_resize_edge = position.x() >= width() - WINDOW_RESIZE_BORDER_WIDTH;
    auto in_top_resize_edge = position.y() <= WINDOW_RESIZE_BORDER_WIDTH;
    auto in_bottom_resize_edge = position.y() >= height() - WINDOW_RESIZE_BORDER_WIDTH;
    auto in_left_resize_corner = position.x() <= WINDOW_RESIZE_CORNER_WIDTH;
    auto in_right_resize_corner = position.x() >= width() - WINDOW_RESIZE_CORNER_WIDTH;
    auto in_top_resize_corner = position.y() <= WINDOW_RESIZE_CORNER_WIDTH;
    auto in_bottom_resize_corner = position.y() >= height() - WINDOW_RESIZE_CORNER_WIDTH;

    if (in_left_resize_edge || (in_left_resize_corner && (in_top_resize_corner || in_bottom_resize_corner)))
        edges |= Qt::LeftEdge;
    if (in_right_resize_edge || (in_right_resize_corner && (in_top_resize_corner || in_bottom_resize_corner)))
        edges |= Qt::RightEdge;
    if (in_top_resize_edge || (in_top_resize_corner && (in_left_resize_corner || in_right_resize_corner)))
        edges |= Qt::TopEdge;
    if (in_bottom_resize_edge || (in_bottom_resize_corner && (in_left_resize_corner || in_right_resize_corner)))
        edges |= Qt::BottomEdge;

    return edges;
}

Optional<Qt::CursorShape> BrowserWindow::resize_cursor_for_edges(Qt::Edges edges) const
{
    if (edges == Qt::Edges {})
        return {};

    if ((edges & Qt::TopEdge && edges & Qt::LeftEdge) || (edges & Qt::BottomEdge && edges & Qt::RightEdge))
        return Qt::SizeFDiagCursor;
    if ((edges & Qt::TopEdge && edges & Qt::RightEdge) || (edges & Qt::BottomEdge && edges & Qt::LeftEdge))
        return Qt::SizeBDiagCursor;
    if (edges & Qt::LeftEdge || edges & Qt::RightEdge)
        return Qt::SizeHorCursor;
    if (edges & Qt::TopEdge || edges & Qt::BottomEdge)
        return Qt::SizeVerCursor;

    return {};
}

void BrowserWindow::update_resize_cursor(QPoint const& position)
{
    if (!uses_client_side_decorations() || isMaximized() || isFullScreen() || !rect().contains(position)
        || QApplication::activePopupWidget() || QApplication::mouseButtons() != Qt::NoButton) {
        clear_resize_cursor();
        return;
    }

    auto cursor_shape = resize_cursor_for_edges(resize_edges_for_position(position));
    if (!cursor_shape.has_value()) {
        clear_resize_cursor();
        return;
    }

    if (s_resize_cursor_owner == this) {
        QApplication::changeOverrideCursor(*cursor_shape);
    } else if (!QApplication::overrideCursor()) {
        s_resize_cursor_owner = this;
        QApplication::setOverrideCursor(*cursor_shape);
    }
}

void BrowserWindow::refresh_resize_cursor(QPoint const& position)
{
    if (!isActiveWindow() || !isVisible() || !underMouse() || (s_resize_cursor_owner && s_resize_cursor_owner != this))
        return;

    clear_resize_cursor();
    auto* child = childAt(position);
    for (auto* object = child; object; object = qobject_cast<QWidget*>(object->parent())) {
        if (qobject_cast<QAbstractButton*>(object) && !(resize_edges_for_position(position) & (Qt::LeftEdge | Qt::RightEdge)))
            return;
    }

    update_resize_cursor(position);
}

void BrowserWindow::clear_resize_cursor()
{
    if (s_resize_cursor_owner != this)
        return;

    s_resize_cursor_owner = nullptr;
    QApplication::restoreOverrideCursor();
}

ExtensionSidePanel& BrowserWindow::open_extension_side_panel(Optional<u64> hub_view_id, String extension_id)
{
    auto* panel = new ExtensionSidePanel(*this, hub_view_id, AK::move(extension_id));
    m_extension_side_panels.set(panel->view().view_id(), panel);
    set_extension_side_panel_visible(*panel, true);
    return *panel;
}

void BrowserWindow::set_extension_side_panel_visible(ExtensionSidePanel& panel, bool visible)
{
    if (visible) {
        panel.set_panel_width(Application::settings().tab_settings().extension_side_panel_width.value_or(ExtensionSidePanel::default_width));
        panel.update_chrome_style();
        m_tabs_container->set_extension_side_panel(&panel);
        update_extension_side_panel_header();
    } else if (m_tabs_container->extension_side_panel() == &panel) {
        m_tabs_container->set_extension_side_panel(nullptr);
    }
}

void BrowserWindow::update_extension_side_panel_header()
{
    auto* panel = m_tabs_container->extension_side_panel();
    if (!panel)
        return;
    Hub::ExtensionAction const* sidebar = nullptr;
    for (auto const& action : extension_actions()) {
        if (action.extension_id != panel->extension_id())
            continue;
        sidebar = &action;
        if (action.is_sidebar)
            break;
    }
    if (!sidebar)
        return;
    auto tab_id = m_current_tab ? Optional<u64> { m_current_tab->view().view_id() } : Optional<u64> {};
    auto const& state = extension_action_state(*sidebar, tab_id);
    panel->set_header(qstring_from_ak_string(state.title), icon_of_extension_action(state));
}

void BrowserWindow::close_extension_side_panel(ExtensionSidePanel& panel)
{
    m_extension_side_panels.remove(panel.view().view_id());
    set_extension_side_panel_visible(panel, false);
    panel.deleteLater();
}

void BrowserWindow::resizeEvent(QResizeEvent* event)
{
    if (m_inline_tab_address_target.has_value())
        cancel_inline_tab_address_editor(m_inline_tab_address_target);
    if (auto* panel = m_tabs_container->extension_side_panel())
        panel->update_width();
    QWidget::resizeEvent(event);
    update_window_border();
    if (m_tab_cycler_popup && m_tab_cycler_popup->isVisible())
        position_tab_cycler_popup();

    for_each_tab([&](auto& tab) {
        tab.view().set_window_size({ width(), height() });
    });
    for (auto const& [_, panel] : m_extension_side_panels)
        panel->view().set_window_size({ width(), height() });

    report_session_window_geometry();
    report_window_to_hub();
}

void BrowserWindow::changeEvent(QEvent* event)
{
    // NB: The chrome's colors follow the color scheme as well as the palette, and a color scheme change can leave the
    //     palette as it was, so that only a ThemeChange arrives.
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::ThemeChange) {
        update_chrome_style();
        update_tab_button_icons();
        update_menu_bar_window_control_icons();
    } else if (event->type() == QEvent::WindowStateChange) {
        if (isMaximized() || isFullScreen())
            clear_resize_cursor();
        if (isFullScreen()) {
            m_alt_key_pressed_alone = false;
            hide_temporary_menu_bar();
        }
        update_menu_bar_visibility();
        update_tab_button_icons();
        update_menu_bar_window_control_icons();
        update_window_border();
        report_session_window_geometry();
        report_window_to_hub();

        QWindowStateChangeEvent* stateChangeEvent = static_cast<QWindowStateChangeEvent*>(event);
        bool was_fullscreen = stateChangeEvent->oldState() & Qt::WindowFullScreen;
        bool is_fullscreen = windowState() & Qt::WindowFullScreen;

        if (is_fullscreen && !was_fullscreen) {
            m_fullscreen_mode->entered_fullscreen();
        } else if (!is_fullscreen && was_fullscreen) {
            // NB: A window that leaves full screen without the page asking, such as from the window's own controls,
            //     takes the page out of full screen too.
            m_fullscreen_mode->exit(FullscreenMode::ExitInitiatedBy::UI);
        }
    }
    QWidget::changeEvent(event);
}

void BrowserWindow::appearance_changed()
{
    auto const& appearance = Application::settings().appearance();
    Theme::set_chrome_roundness(appearance.effective_chrome_roundness());
    update_window_border();
#if defined(AK_OS_WINDOWS)
    give_frameless_window_native_frame_styles();
#endif
    SystemAppearance::set_user_prefers_reduced_motion(appearance.low_motion);
    SystemAppearance::the().apply_interface_theme(appearance.interface_theme);
    SystemAppearance::the().apply_color_theme(appearance.color_theme);
    update_menu_bar_visibility();
    update_chrome_style();
    auto application_font = QApplication::font();
    m_tabs_container->setFont(application_font);
    statusBar()->setFont(application_font);
    auto has_browser_font_override = appearance.effective_browser_font_family().has_value() || appearance.browser_font_size.has_value();
    statusBar()->setMinimumHeight(has_browser_font_override ? QFontMetrics(statusBar()->font()).height() + 8 : 0);
    statusBar()->updateGeometry();

    if (m_menu_bar_window_controls && m_menu_bar_window_controls->property("windowControlsOnLeft").toBool() != window_controls_on_left())
        window_control_buttons_changed();
    m_tabs_container->update_toolbar_button_visibility();
    m_tabs_container->update_bookmarks_bar_visibility();
    apply_tab_presentation_settings();
    m_tabs_container->set_brand_band_below_tabs(appearance.brand_band_below_tabs);
    for_each_tab([](Tab& tab) {
        tab.view().update_palette();
    });
    m_tabs_container->refresh_chrome_style();
    m_tabs_container->tab_strip().update();
    for (auto* strip : m_tabs_container->tab_strip().visible_projection_views())
        strip->viewport()->update();
}

void BrowserWindow::new_tab_page_url_changed()
{
    if (Application::settings().appearance().show_bookmarks_bar == WebView::ShowBookmarksBar::OnNewTabPage)
        m_tabs_container->update_bookmarks_bar_visibility();
}

void BrowserWindow::config_variable_changed(WebView::ConfigVariableID variable)
{
    if (variable == WebView::ConfigVariableID::UseClientSideWindowDecorations)
        update_window_decoration_state();
}

void BrowserWindow::set_client_side_decoration_flags(bool enabled)
{
    setWindowFlag(Qt::FramelessWindowHint, enabled);
#if defined(AK_OS_WINDOWS)
    give_frameless_window_native_frame_styles();
#endif
}

#if defined(AK_OS_WINDOWS)
// Windows gives a window with the styles of a resizable frame its shadow and its rounded corners. Qt leaves those
// styles off a frameless window, but answers for it that the whole window is its client area, so that there is no
// frame to see: the window keeps Qt's geometry, and the chrome still finds the edges to resize the window by itself.
void BrowserWindow::give_frameless_window_native_frame_styles()
{
    if (!windowFlags().testFlag(Qt::FramelessWindowHint) || internalWinId() == 0)
        return;
    auto window = reinterpret_cast<HWND>(internalWinId());
    static constexpr LONG_PTR frame_styles = WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    auto style = GetWindowLongPtrW(window, GWL_STYLE);
    if ((style & frame_styles) != frame_styles) {
        SetWindowLongPtrW(window, GWL_STYLE, style | frame_styles);
        SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    // A window that started out as a popup is not rounded unless it asks to be.
    auto roundness = Theme::chrome_roundness();
    DWM_WINDOW_CORNER_PREFERENCE corner_preference = roundness == 0 ? DWMWCP_DONOTROUND : (roundness <= 50 ? DWMWCP_ROUNDSMALL : DWMWCP_ROUND);
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner_preference, sizeof(corner_preference));
}

// A maximized window with the styles of a resizable frame hangs past the edges of the work area by as much as the frame
// would be thick. With no frame there to hide, the contents stay inside the work area. A full screen window covers the
// whole screen instead, though it stays maximized as well.
QMargins BrowserWindow::maximized_window_overhang() const
{
    if (!windowFlags().testFlag(Qt::FramelessWindowHint) || !isMaximized() || isFullScreen() || internalWinId() == 0)
        return {};
    auto window = reinterpret_cast<HWND>(internalWinId());
    RECT window_rect {};
    MONITORINFO monitor_info {};
    monitor_info.cbSize = sizeof(monitor_info);
    if (!GetWindowRect(window, &window_rect) || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor_info))
        return {};
    auto const& work_area = monitor_info.rcWork;
    auto to_logical = [&](LONG overhang) { return qCeil(max<LONG>(overhang, 0) / devicePixelRatioF()); };
    return QMargins(to_logical(work_area.left - window_rect.left), to_logical(work_area.top - window_rect.top),
        to_logical(window_rect.right - work_area.right), to_logical(window_rect.bottom - work_area.bottom));
}
#endif

bool BrowserWindow::should_draw_window_border() const
{
#if defined(AK_OS_WINDOWS)
    // Windows draws the border of the window itself.
    return false;
#else
    return windowFlags().testFlag(Qt::FramelessWindowHint) && !isFullScreen() && !isMaximized();
#endif
}

// The window's background shows between its outline and its contents. It continues the chrome at the window's edges, as
// the system's palette may not match the interface theme, the color theme or a private window.
QColor BrowserWindow::window_background() const
{
    auto palette = Theme::chrome_palette(*this);
    if (m_sidebar_layout.has_value() && m_sidebar_layout->vertical_tabs_enabled)
        return ChromeStyle::chrome_sidebar_background(palette);
    return ChromeStyle::chrome_tab_strip_background(palette);
}

void BrowserWindow::update_window_border()
{
#if defined(AK_OS_WINDOWS)
    // A minimized window lies far off the screen, so it would seem to hang far past the work area. It keeps the margins
    // it had.
    if (isMinimized())
        return;
#endif
    auto draw_border = should_draw_window_border();

    // The rectangular contents must fit inside the inner edge of the rounded outline. Child widgets paint after us,
    // and native page surfaces on Wayland are not clipped by the window mask.
    auto radius = Theme::chrome_corner_radius(WINDOW_CORNER_RADIUS);
    auto contents_inset = draw_border ? qCeil(radius - ((radius - 1) / AK::sqrt(2.0))) : 0;
    auto contents_margins = QMargins(contents_inset, contents_inset, contents_inset, contents_inset);
#if defined(AK_OS_WINDOWS)
    contents_margins += maximized_window_overhang();
#endif
    setContentsMargins(contents_margins);

    if (draw_border && radius > 0) {
        QPainterPath outline;
        outline.addRoundedRect(QRectF(rect()), radius, radius);
        setMask(QRegion(outline.toFillPolygon().toPolygon()));
    } else {
        clearMask();
    }

    update();
}

void BrowserWindow::paintEvent(QPaintEvent* event)
{
    // WA_OpaquePaintEvent promises that every damaged pixel is repainted. Fill the damaged
    // background so transparent chrome and native page surfaces cannot expose stale backing-store
    // contents while the child widgets paint over it.
    {
        QPainter painter(this);
        painter.fillRect(event->rect(), Theme::chrome(*this).toolbar);
    }
    QMainWindow::paintEvent(event);

    QPainter painter(this);
    if (!should_draw_window_border()) {
#if !defined(AK_OS_MACOS)
        painter.fillRect(rect(), window_background());
#endif
        return;
    }

    auto background = window_background();
    if (testAttribute(Qt::WA_OpaquePaintEvent))
        painter.fillRect(rect(), background);
    painter.setRenderHint(QPainter::Antialiasing);

    auto color = ChromeStyle::chrome_window_outline(Theme::chrome_palette(*this));
    painter.setPen(QPen(color, 1));
    painter.setBrush(background);
    auto radius = max(0.0, Theme::chrome_corner_radius(WINDOW_CORNER_RADIUS) - 0.5);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
}

void BrowserWindow::moveEvent(QMoveEvent* event)
{
    if (m_inline_tab_address_target.has_value())
        cancel_inline_tab_address_editor(m_inline_tab_address_target);
    QWidget::moveEvent(event);

    for_each_tab([&](auto& tab) {
        tab.view().set_window_position({ x(), y() });
    });
    for (auto const& [_, panel] : m_extension_side_panels)
        panel->view().set_window_position({ x(), y() });

    report_session_window_geometry();
    report_window_to_hub();
}

void BrowserWindow::wheelEvent(QWheelEvent* event)
{
    if (!m_current_tab)
        return;

    if (wheel_event_scrolls_continuously(*event))
        return;

    if ((event->modifiers() & Qt::ControlModifier) != 0) {
        if (event->angleDelta().y() > 0)
            m_current_tab->view().zoom_in();
        else if (event->angleDelta().y() < 0)
            m_current_tab->view().zoom_out();
    }
}

void BrowserWindow::closeEvent(QCloseEvent* event)
{
    if (m_hibernation_operation_pending) {
        m_close_after_hibernation = true;
        event->ignore();
        statusBar()->showMessage(QObject::tr("Window closing is waiting for a page's safe save to finish"), 5000);
        return;
    }
    if (!m_window_close_approved) {
        if (m_window_close_coordinator.is_running()) {
            event->ignore();
            return;
        }

        auto const& tab_settings = Application::settings().tab_settings();
        if (m_close_many_tabs_confirmation_in_progress) {
            event->ignore();
            return;
        }
        if (tab_settings.confirm_close_tabs && !m_close_many_tabs_confirmed
            && static_cast<size_t>(tab_count()) >= tab_settings.confirm_close_tab_threshold) {
            m_close_many_tabs_confirmation_in_progress = true;
            QPointer<BrowserWindow> weak_this = this;
            auto* confirmation = new QMessageBox(QMessageBox::Question, QObject::tr("Close Tabs"), ui_formatted("Close this window and its {} tabs?", tab_count()), QMessageBox::Yes | QMessageBox::Cancel, this);
            confirmation->setDefaultButton(QMessageBox::Cancel);
            auto* never_ask_again = new QCheckBox(QObject::tr("Never ask me again"));
            confirmation->setCheckBox(never_ask_again);
            auto response = confirmation->exec();
            if (!weak_this)
                return;
            auto disable_future_confirmations = never_ask_again->isChecked();
            delete confirmation;
            weak_this->m_close_many_tabs_confirmation_in_progress = false;
            if (response != QMessageBox::Yes) {
                event->ignore();
                return;
            }
            if (disable_future_confirmations) {
                auto updated_tab_settings = Application::settings().tab_settings();
                updated_tab_settings.confirm_close_tabs = false;
                Application::settings().set_tab_settings(updated_tab_settings);
            }
            weak_this->m_close_many_tabs_confirmed = true;
        }
    }
    if (m_is_deciding_on_downloads) {
        event->ignore();
        return;
    }
    if (!is_closing_after_checks()) {
        event->ignore();
        // The pages can agree synchronously, before the next turn asks about downloads.
        if (!m_window_close_approved && !m_window_close_coordinator.is_running())
            begin_window_close_preflight();
        return;
    }

    // Cover the tab-strip teardown flash: fade the window to black before any
    // views are torn down. Look and duration come from the CloseFade seam.
    run_close_fade(*this);
    // NB: The Hub hears that the window closes before its tabs do, so that it tells extensions why they closed.
    m_closing_for_hub = true;
    report_window_to_hub();

    Vector<Function<void()>> close_requests;
    for_each_tab([&](auto& tab) {
        close_requests.append(tab.prepare_for_window_close());
    });
    for (auto& close_request : close_requests)
        close_request();

    clear_resize_cursor();

    auto active_tab_index = m_window_close_active_tab_index.value_or(static_cast<i64>(max(current_tab_index(), 0)));

    if (m_is_private == WebView::IsPrivate::No) {
        if (m_is_popup_window == IsPopupWindow::No) {
            Application::settings().set_window_settings({
                .position = Gfx::IntPoint { pos().x(), pos().y() },
                .size = Gfx::IntSize { width(), height() },
                .maximized = isMaximized(),
            });
        }
    }

    QObject::deleteLater();

    QMainWindow::closeEvent(event);

    if (event->isAccepted()) {
        flush_tab_model_snapshot();
        // The store closes this window's row below; later model changes during teardown are not persisted.
        m_tab_model_snapshot_writes_closed = true;
    }
    Vector<WebView::SessionTabId> ids;
    if (event->isAccepted()) {
        ids.ensure_capacity(tab_count());
        for (int index = 0; index < tab_count(); ++index) {
            if (auto id = tab_id_at_index(index); id.has_value())
                ids.append(id.value());
        }
    }
    if (event->isAccepted() && m_session_window_id.has_value()) {
        SessionStore::WindowClosing closing {
            .window_id = *m_session_window_id,
            .active_tab_index = active_tab_index,
            .closed_at = UnixDateTime::now(),
        };
        if (auto result = session().window_closing(AK::move(closing)); result.is_error())
            dbgln("Unable to record the closing window in the session store: {}", result.error());
        for (int i = 0; i < m_tabs_container->count(); ++i)
            m_tabs_container->tab(i)->clear_session_tab_id();
        Application::the().update_reopen_recently_closed_actions();
        if (auto* hub = HubConnection::the_if_connected(); hub && is_private() == WebView::IsPrivate::No)
            hub->async_closed_tabs_changed();
    }
    if (event->isAccepted()) {
        set_current_tab(nullptr);
        auto& model = m_session->tab_model();
        if (!ids.is_empty())
            (void)model.close_snapshot(ids);

        // close_snapshot keeps empty groups for individual tab closes. This
        // window's saved tree owns them now, and undo reuses its window ID.
        for (;;) {
            auto root = model.children_page(m_logical_window_id, {}, 0, 1);
            if (root.items.is_empty() || root.items.first().kind != WebView::ModelItemId::Kind::Stack)
                break;
            if (model.ungroup_stack({ root.items.first().value }).is_error())
                break;
        }
    }
}

void BrowserWindow::request_window_close(Function<void(bool)> on_complete)
{
    if (m_is_deciding_on_downloads) {
        on_complete(false);
        return;
    }
    request_close_preflight([weak_this = QPointer { this }, on_complete = AK::move(on_complete)](bool approved) mutable {
        if (!approved) {
            on_complete(false);
            return;
        }
        // Ask about downloads outside the page's reply, once we know which window closes last.
        QTimer::singleShot(0, qApp, [weak_this, on_complete = AK::move(on_complete)] {
            on_complete(!weak_this || weak_this->close_after_preflight());
        });
    });
}

Function<void()> BrowserWindow::confirm_stopping_downloads()
{
    QPointer weak_this { this };
    m_is_deciding_on_downloads = true;
    auto stop_downloads = prepare_to_stop_downloads_on_close();
    if (weak_this)
        m_is_deciding_on_downloads = false;
    return stop_downloads;
}

bool BrowserWindow::close_after_preflight()
{
    if (m_is_deciding_on_downloads || !m_window_close_approved)
        return false;

    // Another window may have closed, or a download started, while the pages were deciding.
    QPointer weak_this { this };
    auto stop_downloads = confirm_stopping_downloads();
    if (!weak_this)
        return true;

    // The prompt runs an event loop in which a navigation can withdraw the approval.
    if (!m_window_close_approved)
        return false;
    if (!stop_downloads || !is_window_close_approved()) {
        cancel_window_close_preflight();
        return false;
    }
    stop_downloads();
    return close_after_checks();
}

bool BrowserWindow::is_window_close_approved() const
{
    if (!m_window_close_approved)
        return false;
    for (auto const& tab : m_window_close_approved_tabs) {
        if (tab && !tab->is_window_close_preflight_current())
            return false;
    }
    return true;
}

void BrowserWindow::request_close_preflight(Function<void(bool approved)> on_complete)
{
    if (is_window_close_approved()) {
        on_complete(true);
        return;
    }

    // A close the user already started on this window gives way to the caller's check, which asks every page again.
    if (m_window_close_coordinator.is_running() || m_window_close_approved)
        cancel_window_close_preflight();

    begin_window_close_preflight(AK::move(on_complete));
}

void BrowserWindow::show_tab_for_close_prompt(Tab& tab)
{
    if (!m_window_close_coordinator.is_running() || m_window_close_current_preflight_tab != &tab)
        return;

    // The dialog lives inside the page. Show its tab only when the page actually prompts.
    if (auto index = tab_index(&tab); index >= 0)
        activate_tab(index);
    if (m_window_close_preflight_on_complete)
        bring_to_front();
}

Tab* BrowserWindow::tab_for_view(RemoteView const& view) const
{
    for (int index = 0; index < m_tabs_container->count(); ++index) {
        // A restored tab that hasn't loaded yet has no view, so it can't be the tab of this one.
        auto* tab = m_tabs_container->tab(index);
        if (tab && tab->is_loaded() && &tab->view() == &view)
            return tab;
    }
    return nullptr;
}

Vector<u64> BrowserWindow::loaded_download_view_ids() const
{
    Vector<u64> view_ids;
    for (int index = 0; index < tab_count(); ++index) {
        auto* tab = tab_at(index);
        if (tab && tab->is_loaded())
            view_ids.append(tab->view().view_id());
    }
    return view_ids;
}

void BrowserWindow::report_activation_to_session_store()
{
    if (m_session_window_id.has_value())
        session().window_activated(*m_session_window_id);
}

void BrowserWindow::report_session_window_geometry()
{
    if (!m_session_window_id.has_value())
        return;

    // Entering full screen clears the maximized state, and the window then fills the screen — so the last report from
    // before it, with its normal rect and maximized flag, stands as the window's saved geometry.
    if (isFullScreen())
        return;

    // A maximized window keeps the geometry it had before, for when it's restored.
    auto rect = isMaximized() ? normalGeometry() : geometry();
    SessionWindowGeometry window_geometry {
        .x = rect.x(),
        .y = rect.y(),
        .width = rect.width(),
        .height = rect.height(),
        .maximized = isMaximized(),
    };
    session().window_geometry_changed(*m_session_window_id, window_geometry);
}

void BrowserWindow::begin_window_close_preflight(Function<void(bool approved)> on_complete)
{
    m_tab_close_operation.clear();
    m_window_close_active_tab_index = static_cast<i64>(max(current_tab_index(), 0));
    m_window_close_original_active_tab = m_current_tab;
    m_window_close_current_preflight_tab = nullptr;
    m_window_close_approved_tabs.clear();

    Vector<QPointer<Tab>> tabs;
    if (m_current_tab)
        tabs.append(m_current_tab);
    for_each_tab([&](auto& tab) {
        tab.clear_close_decision_callback();
        if (&tab != m_current_tab)
            tabs.append(&tab);
    });

    Vector<WindowCloseCoordinator::Preflight> preflights;
    preflights.ensure_capacity(tabs.size());
    for (auto tab : tabs) {
        preflights.append([this, tab](Function<void(bool)> on_complete) mutable {
            if (!tab) {
                on_complete(true);
                return;
            }

            auto index = tab_index(tab);
            if (index < 0) {
                on_complete(true);
                return;
            }

            // A page only prompts while it's shown, so only tabs whose pages listen for beforeunload are switched to.
            if (tab->is_loaded() && tab->view().needs_beforeunload_check())
                activate_tab(index);
            m_window_close_current_preflight_tab = tab;
            auto weak_this = QPointer<BrowserWindow>(this);
            auto generation = m_window_close_coordinator.generation();
            tab->request_window_close_preflight([weak_this, tab, generation, on_complete = AK::move(on_complete)](bool approved) mutable {
                if (!weak_this || generation != weak_this->m_window_close_coordinator.generation())
                    return;
                if (weak_this->m_window_close_current_preflight_tab == tab)
                    weak_this->m_window_close_current_preflight_tab = nullptr;
                if (approved && tab && !any_of(weak_this->m_window_close_approved_tabs, [&](auto const& approved_tab) { return approved_tab == tab; }))
                    weak_this->m_window_close_approved_tabs.append(tab);
                on_complete(approved);
            }, true);
        });
    }

    // With a completion, approval only marks the window as approved (so that a later close() goes straight through),
    // and the caller decides when to close it.
    m_window_close_preflight_on_complete = AK::move(on_complete);

    auto weak_this = QPointer<BrowserWindow>(this);
    m_window_close_coordinator.start(
        AK::move(preflights),
        [weak_this] {
            if (!weak_this)
                return;
            weak_this->m_window_close_approved = true;
            if (auto on_complete = AK::move(weak_this->m_window_close_preflight_on_complete)) {
                // The window stays open until the caller closes it, so it goes back to the tab it showed before the
                // check, which the session store then keeps as its active tab.
                if (auto* original_tab = weak_this->m_window_close_original_active_tab.data()) {
                    auto index = weak_this->tab_index(original_tab);
                    if (index >= 0)
                        weak_this->activate_tab(index);
                }
                on_complete(true);
                return;
            }
            QTimer::singleShot(0, weak_this, [weak_this] {
                weak_this->close_after_preflight();
            });
        },
        [weak_this] {
            if (!weak_this)
                return;
            if (auto* original_tab = weak_this->m_window_close_original_active_tab.data()) {
                auto index = weak_this->tab_index(original_tab);
                if (index >= 0)
                    weak_this->activate_tab(index);
            }
            weak_this->m_close_many_tabs_confirmed = false;
            weak_this->m_window_close_active_tab_index.clear();
            weak_this->m_window_close_original_active_tab = nullptr;
            weak_this->m_window_close_current_preflight_tab = nullptr;
            weak_this->m_window_close_approved_tabs.clear();
            weak_this->for_each_tab([](auto& tab) {
                tab.cancel_window_close_preflight();
            });
            if (auto on_complete = AK::move(weak_this->m_window_close_preflight_on_complete))
                on_complete(false);
        });
}

void BrowserWindow::cancel_window_close_preflight()
{
    if (m_window_close_coordinator.is_running()) {
        m_window_close_coordinator.cancel();
        return;
    }

    if (!m_window_close_approved)
        return;

    if (auto* original_tab = m_window_close_original_active_tab.data()) {
        auto index = tab_index(original_tab);
        if (index >= 0)
            activate_tab(index);
    }
    m_window_close_approved = false;
    m_close_many_tabs_confirmed = false;
    m_window_close_active_tab_index.clear();
    m_window_close_original_active_tab = nullptr;
    m_window_close_current_preflight_tab = nullptr;
    m_window_close_approved_tabs.clear();
    for_each_tab([](auto& tab) {
        tab.cancel_window_close_preflight();
    });
}

void BrowserWindow::on_tab_navigated_by_user(Tab& tab)
{
    // The user is moving on from the page that the background tabs were opened from.
    if (&tab == m_current_tab)
        m_background_tabs_from_current_tab.clear();
}

void BrowserWindow::on_tab_load_start(Tab& tab)
{
    if (!m_window_close_coordinator.is_running() && !m_window_close_approved)
        return;

    if (m_window_close_current_preflight_tab == &tab || any_of(m_window_close_approved_tabs, [&](auto const& approved_tab) { return approved_tab == &tab; }))
        cancel_window_close_preflight();
}

void BrowserWindow::add_stack_presentation_submenu(QMenu& menu)
{
    auto* presentation_menu = menu.addMenu(QObject::tr("Show Stacks"));
    presentation_menu->setObjectName("StackPresentationSubmenu");
    auto* group = new QActionGroup(presentation_menu);
    auto current = Application::settings().tab_settings().stack_presentation;
    auto add = [&](QString const& label, WebView::TabStackPresentation presentation) {
        auto* action = presentation_menu->addAction(label);
        action->setCheckable(true);
        action->setActionGroup(group);
        action->setChecked(current == presentation);
        QObject::connect(action, &QAction::triggered, this, [presentation] {
            auto settings = Application::settings().tab_settings();
            settings.stack_presentation = presentation;
            Application::settings().set_tab_settings(settings);
        });
    };
    add(QObject::tr("In a Second Row"), WebView::TabStackPresentation::TwoLevel);
    add(QObject::tr("Inline (Accordion)"), WebView::TabStackPresentation::Accordion);
    add(QObject::tr("Compact"), WebView::TabStackPresentation::Compact);
}

Vector<WebView::SessionTabId> BrowserWindow::live_tab_ids_in(Optional<WebView::StackId> stack) const
{
    // Only materialized tabs can be hibernated, so walk the live hosts rather than every logical record.
    auto const& model = m_session->tab_model();
    Vector<WebView::SessionTabId> ids;
    for (auto const& entry : m_logical_id_by_tab) {
        auto const* record = model.tab(entry.value);
        if (!record || record->window_id != m_logical_window_id)
            continue;
        if (stack.has_value()) {
            bool inside = false;
            for (auto parent = record->parent_stack; parent.has_value() && !inside;) {
                if (parent.value() == stack.value())
                    inside = true;
                auto const* parent_stack = model.stack(parent.value());
                parent = parent_stack ? parent_stack->parent_stack : Optional<WebView::StackId> {};
            }
            if (!inside)
                continue;
        }
        ids.append(entry.value);
    }
    // Keep the strip's order so reports and partial batches are predictable.
    quick_sort(ids, [&](auto a, auto b) {
        return m_tabs_container->index_of(a).value_or(0) < m_tabs_container->index_of(b).value_or(0);
    });
    return ids;
}

void BrowserWindow::add_hibernate_submenu(QMenu& menu, Optional<WebView::SessionTabId> tab_id, Optional<WebView::StackId> stack_id)
{
    using Reason = WebView::TabHibernationPolicy::Reason;
    auto& model = m_session->tab_model();
    auto* hibernate_menu = menu.addMenu(QObject::tr("Hibernate"));
    hibernate_menu->setObjectName("TabHibernateSubmenu");
    hibernate_menu->setToolTip(QObject::tr("Releases a background tab's live page. Selecting it reloads saved navigation history; page form and session storage reset."));

    auto run_batch = [this](Vector<WebView::SessionTabId> ids) {
        hibernate_tabs(ids, HibernationRequest::Manual);
    };
    Vector<WebView::SessionTabId> background_tab_ids;
    bool add_background_tab_action = false;

    if (tab_id.has_value()) {
        auto id = tab_id.value();
        auto const* record = model.tab(id);
        VERIFY(record);
        auto* current_host = tab_host_for_id(id);
        if (current_host && current_host->is_loaded() && current_host->view().candidate_wake_retry_ready()) {
            auto* retry = hibernate_menu->addAction(QObject::tr("Retry Restore"));
            retry->setObjectName("RetryHibernatedTabRestoreAction");
            QObject::connect(retry, &QAction::triggered, this, [this, id] {
                if (!retry_candidate_wake(id))
                    statusBar()->showMessage(QObject::tr("The saved page is still being recovered and cannot be retried yet"), 8000);
            });
        } else {
        bool asleep = record->lifecycle == WebView::TabLifecycle::Hibernated || record->lifecycle == WebView::TabLifecycle::Dormant;
        if (asleep) {
            auto* wake = hibernate_menu->addAction(QObject::tr("Wake Tab in Background"));
            wake->setObjectName("WakeTabAction");
            // Hibernated is the model's capability signal. The candidate and its
            // storage are validated by begin_wake; do not eagerly load a retained
            // storage payload just to decide whether this menu item is enabled.
            wake->setEnabled(true);
            QObject::connect(wake, &QAction::triggered, this, [this, id] {
                auto const* current = m_session->tab_model().tab(id);
                auto* current_host = tab_host_for_id(id);
                if (!current || current->window_id != m_logical_window_id
                    || (current->lifecycle != WebView::TabLifecycle::Dormant && current->lifecycle != WebView::TabLifecycle::Hibernated)
                    || (current_host && current_host->is_loaded()))
                    return;
                if (try_materialize_tab(id))
                    note_tab_entered_background(id);
            });
        } else {
            auto reason = hibernation_eligibility(id, HibernationRequest::Manual);
            bool visible_split_pane = m_tabs_container->visible_tile_tab_ids().contains_slow(id) && (!m_current_tab || m_current_tab->logical_tab_id() != id);
            auto label = reason == Reason::Eligible
                ? QObject::tr("Hibernate Tab (reload when selected)")
                : reason == Reason::Active && visible_split_pane
                ? QObject::tr("Hibernate Tab (visible in split pane)")
                : ui_formatted("Hibernate Tab ({})", WebView::TabHibernationPolicy::reason_description(reason));
            auto* hibernate = hibernate_menu->addAction(label);
            hibernate->setObjectName("HibernateTabAction");
            hibernate->setEnabled(reason == Reason::Eligible);
            QObject::connect(hibernate, &QAction::triggered, this, [this, id] {
                auto result = hibernate_tab(id, HibernationRequest::Manual);
                if (result != Reason::TransitionPending)
                    statusBar()->showMessage(ui_formatted("Tab kept awake: {}", hibernation_reason_for_user(result)), 8000);
            });
        }
        }

        background_tab_ids = live_tab_ids_in({});
        background_tab_ids.remove_all_matching([&](auto other) { return other == id; });
        add_background_tab_action = true;

        if (record->parent_stack.has_value()) {
            auto parent = record->parent_stack.value();
            auto siblings = live_tab_ids_in(parent);
            auto* hibernate_stack = hibernate_menu->addAction(ui_formatted("Hibernate Tabs in This Stack ({} awake)", siblings.size()));
            hibernate_stack->setObjectName("HibernateStackAction");
            hibernate_stack->setEnabled(!siblings.is_empty());
            QObject::connect(hibernate_stack, &QAction::triggered, this, [run_batch, siblings = AK::move(siblings)] { run_batch(siblings); });

            auto others = live_tab_ids_in({});
            others.remove_all_matching([&](auto other) { return siblings.contains_slow(other); });
            auto* hibernate_outside = hibernate_menu->addAction(ui_formatted("Hibernate Tabs Outside This Stack ({} awake)", others.size()));
            hibernate_outside->setObjectName("HibernateOtherTabsAction");
            hibernate_outside->setEnabled(!others.is_empty());
            QObject::connect(hibernate_outside, &QAction::triggered, this, [run_batch, others = AK::move(others)] { run_batch(others); });
        }

        hibernate_menu->addSeparator();
        auto* keep_awake = hibernate_menu->addAction(QObject::tr("Keep This Tab Awake"));
        keep_awake->setObjectName("KeepTabAwakeAction");
        keep_awake->setCheckable(true);
        keep_awake->setChecked(record->keep_awake);
        QObject::connect(keep_awake, &QAction::toggled, this, [this, id](bool checked) {
            if (auto result = m_session->tab_model().set_keep_awake(WebView::ModelItemId::tab(id), checked); result.is_error())
                statusBar()->showMessage(ui_formatted("Unable to change keep-awake: {}", result.error()), 8000);
            else
                persist_tab_model_snapshot();
        });

        auto hibernation_site = Web::content_blocking_site(record->url);
        auto record_url = record->url;
        auto* keep_site_awake = hibernate_menu->addAction(QObject::tr("Keep This Site Awake"));
        keep_site_awake->setObjectName("KeepHibernationSiteAwakeAction");
        keep_site_awake->setCheckable(true);
        keep_site_awake->setEnabled(hibernation_site.has_value() && m_is_private == WebView::IsPrivate::No);
        keep_site_awake->setToolTip(QObject::tr("Applies to this exact hostname across HTTP and HTTPS; subdomains are separate"));
        if (hibernation_site.has_value())
            keep_site_awake->setChecked(Application::settings().is_hibernation_site_excluded(record->url));
        else
            keep_site_awake->setToolTip(QObject::tr("Only HTTP and HTTPS sites with a hostname can be excluded"));
        if (m_is_private == WebView::IsPrivate::Yes)
            keep_site_awake->setToolTip(QObject::tr("Site hibernation preferences cannot be changed in a private window"));
        auto window_id = m_logical_window_id;
        QObject::connect(keep_site_awake, &QAction::toggled, this, [this, id, window_id, hibernation_site, record_url, keep_site_awake](bool checked) {
            auto restore_checked_state = [&](URL::URL const& current_url) {
                QSignalBlocker blocker(keep_site_awake);
                keep_site_awake->setChecked(Application::settings().is_hibernation_site_excluded(current_url));
            };
            if (m_is_private == WebView::IsPrivate::Yes || !hibernation_site.has_value()) {
                restore_checked_state(record_url);
                return;
            }
            auto const* current = m_session->tab_model().tab(id);
            if (!current || current->window_id != window_id || current->window_id != m_logical_window_id) {
                restore_checked_state(record_url);
                return;
            }
            auto current_site = Web::content_blocking_site(current->url);
            if (!current_site.has_value() || current_site.value() != hibernation_site.value()) {
                restore_checked_state(record_url);
                return;
            }
            if (auto result = Application::settings().set_hibernation_site_excluded(current->url, checked); result.is_error()) {
                statusBar()->showMessage(ui_formatted("Unable to change site keep-awake: {}", result.error()), 8000);
                restore_checked_state(current->url);
            }
        });
    } else if (stack_id.has_value()) {
        auto id = stack_id.value();
        auto const* stack = model.stack(id);
        VERIFY(stack);
        auto descendants = live_tab_ids_in(id);
        auto* hibernate_stack = hibernate_menu->addAction(ui_formatted("Hibernate Stack ({} awake)", descendants.size()));
        hibernate_stack->setObjectName("HibernateStackAction");
        hibernate_stack->setEnabled(!descendants.is_empty());
        QObject::connect(hibernate_stack, &QAction::triggered, this, [run_batch, descendants = AK::move(descendants)] { run_batch(descendants); });

        auto others = live_tab_ids_in({});
        auto inside = live_tab_ids_in(id);
        others.remove_all_matching([&](auto other) { return inside.contains_slow(other); });
        auto* hibernate_others = hibernate_menu->addAction(ui_formatted("Hibernate Tabs Outside This Stack ({} awake)", others.size()));
        hibernate_others->setObjectName("HibernateOtherTabsAction");
        hibernate_others->setEnabled(!others.is_empty());
        QObject::connect(hibernate_others, &QAction::triggered, this, [run_batch, others = AK::move(others)] { run_batch(others); });

        hibernate_menu->addSeparator();
        auto* keep_awake = hibernate_menu->addAction(QObject::tr("Keep This Stack Awake"));
        keep_awake->setObjectName("KeepStackAwakeAction");
        keep_awake->setCheckable(true);
        keep_awake->setChecked(stack->keep_awake);
        QObject::connect(keep_awake, &QAction::toggled, this, [this, id](bool checked) {
            if (auto result = m_session->tab_model().set_keep_awake(WebView::ModelItemId::stack(id), checked); result.is_error())
                statusBar()->showMessage(ui_formatted("Unable to change keep-awake: {}", result.error()), 8000);
            else
                persist_tab_model_snapshot();
        });
    }

    hibernate_menu->addSeparator();
    auto const& tab_settings = Application::settings().tab_settings();
    auto* automatic = hibernate_menu->addAction(QObject::tr("Automatically Hibernate Background Tabs"));
    automatic->setObjectName("AutomaticHibernationAction");
    automatic->setCheckable(true);
    automatic->setChecked(tab_settings.automatic_hibernation_enabled);
    QObject::connect(automatic, &QAction::toggled, this, [](bool checked) {
        auto settings = Application::settings().tab_settings();
        settings.automatic_hibernation_enabled = checked;
        Application::settings().set_tab_settings(settings);
    });

    auto* timeout_menu = hibernate_menu->addMenu(QObject::tr("Hibernate Background Tabs After"));
    timeout_menu->setObjectName("AutomaticHibernationTimeoutMenu");
    struct Preset {
        StringView label;
        u32 minutes;
    };
    static constexpr Preset presets[] = {
        { "15 Minutes"sv, 15 },
        { "30 Minutes"sv, 30 },
        { "1 Hour"sv, 60 },
        { "2 Hours (Aggressive)"sv, 120 },
        { "4 Hours (Balanced)"sv, 240 },
        { "6 Hours (Conservative)"sv, 360 },
        { "12 Hours"sv, 720 },
    };
    auto* group = new QActionGroup(timeout_menu);
    bool matched_preset = false;
    for (auto const& preset : presets) {
        auto* action = timeout_menu->addAction(translated_ui_text(preset.label));
        action->setCheckable(true);
        action->setActionGroup(group);
        if (preset.minutes == tab_settings.automatic_hibernation_timeout_minutes) {
            action->setChecked(true);
            matched_preset = true;
        }
        QObject::connect(action, &QAction::triggered, this, [minutes = preset.minutes] {
            auto settings = Application::settings().tab_settings();
            settings.automatic_hibernation_timeout_minutes = minutes;
            settings.automatic_hibernation_enabled = true;
            Application::settings().set_tab_settings(settings);
        });
    }
    if (!matched_preset) {
        auto* custom = timeout_menu->addAction(ui_formatted("Custom ({} Minutes)", tab_settings.automatic_hibernation_timeout_minutes));
        custom->setCheckable(true);
        custom->setChecked(true);
        custom->setActionGroup(group);
    }
    timeout_menu->addSeparator();
    auto* settings_action = timeout_menu->addAction(QObject::tr("Hibernation Settings…"));
    QObject::connect(settings_action, &QAction::triggered, this, [] {
        auto url = URL::Parser::basic_parse("about:settings#appearance"sv);
        if (url.has_value())
            Application::the().activate_or_open_tab_with_url(url.release_value());
    });

    if (add_background_tab_action) {
        hibernate_menu->addSeparator();
        auto* hibernate_background_tabs = hibernate_menu->addAction(ui_formatted("Hibernate Background Tabs ({} awake)", background_tab_ids.size()));
        hibernate_background_tabs->setObjectName("HibernateOtherTabsAction");
        hibernate_background_tabs->setEnabled(!background_tab_ids.is_empty());
        QObject::connect(hibernate_background_tabs, &QAction::triggered, this, [run_batch, ids = AK::move(background_tab_ids)] { run_batch(ids); });
    }
}

void BrowserWindow::note_hibernation_user_activity()
{
    // One timestamp store per event is the whole buffer; the auto-hibernate tick does the evaluating.
    m_hibernation_last_activity = MonotonicTime::now();
}

void BrowserWindow::note_tab_entered_background(WebView::SessionTabId id)
{
    if (id > 0)
        m_background_since.set(id, MonotonicTime::now());
}

WebView::TabHibernationPolicy::Reason BrowserWindow::hibernation_eligibility(WebView::SessionTabId id, HibernationRequest request) const
{
    return evaluate_hibernation(id, request);
}

WebView::TabHibernationPolicy::Reason BrowserWindow::evaluate_hibernation(WebView::SessionTabId id, HibernationRequest request, bool revalidate_current_operation, Optional<WebView::SessionHistorySnapshot>* snapshot_out, URL::URL* restore_url) const
{
    using Reason = WebView::TabHibernationPolicy::Reason;
    if (m_window_close_coordinator.is_running() || m_window_close_approved)
        return Reason::TransitionPending;
    auto const& model = m_session->tab_model();
    auto const* record = model.tab(id);
    if (!record || record->window_id != m_logical_window_id)
        return Reason::TransitionPending;
    if (record->lifecycle == WebView::TabLifecycle::Dormant || record->lifecycle == WebView::TabLifecycle::Hibernated)
        return Reason::AlreadyInactive;

    bool this_operation_is_pending = revalidate_current_operation && m_hibernation_operation_pending && m_hibernation_operation_tab_id == id;
    if (record->lifecycle != WebView::TabLifecycle::Live
        && !(this_operation_is_pending && record->lifecycle == WebView::TabLifecycle::Hibernating))
        return Reason::TransitionPending;
    if (hibernation_tab_is_blocked(id) && !this_operation_is_pending)
        return Reason::TransitionPending;

    auto* tab = tab_host_for_id(id);
    if (!tab || !tab->is_loaded())
        return Reason::TransitionPending;
    if (m_untracked_tab_ids.contains(id) || !tab->session_tab_id().has_value())
        return Reason::Unrecoverable;
    auto identity = m_session->logical_tab_identity(id);
    if (identity.is_error() || !identity.value().has_value() || tab->view().logical_tab_identity() != identity.value())
        return Reason::Unrecoverable;

    if (tab == m_current_tab || model.active_tab(m_logical_window_id) == id
        || m_tabs_container->visible_tile_tab_ids().contains_slow(id))
        return Reason::Active;
    if (request == HibernationRequest::Automatic && pinned_for_automatic_sleep(model, *tab))
        return Reason::Pinned;
    if (record->keep_awake)
        return Reason::KeepAwake;
    for (auto parent = record->parent_stack; parent.has_value();) {
        auto const* stack = model.stack(parent.value());
        if (!stack)
            return Reason::TransitionPending;
        if (stack->keep_awake)
            return Reason::KeepAwake;
        parent = stack->parent_stack;
    }
    if (Application::settings().is_hibernation_site_excluded(record->url))
        return Reason::KeepAwake;
    // The mixer reports playback before tab muting. The speaker icon can lag that signal.
    if ((request == HibernationRequest::Automatic && tab->view().is_playing_audio())
        || tab->view().tab_indicator_visible(WebView::TabIndicator::PlayingAudio))
        return Reason::Audible;
    if (tab->has_capture_permission_activity())
        return Reason::Capturing;
    if (RemoteDownloads::the().has_active_downloads())
        return Reason::Download;
    if (request == HibernationRequest::Automatic && tab->is_loading())
        return Reason::Loading;
    if (tab->has_open_dialog())
        return Reason::Dialog;
    if (request == HibernationRequest::Automatic && tab->view().needs_beforeunload_check())
        return Reason::BeforeUnload;
    if (request == HibernationRequest::Automatic && !m_stack_protection_metadata_available)
        return Reason::Unrecoverable;

    auto history = tab->view().session_history_snapshot();
    if (!history.has_value())
        return Reason::Unrecoverable;
    auto snapshot = history.release_value();
    auto snapshot_result = WebView::TabHibernationPolicy::validate_snapshot_for_native_restore(snapshot);
    if (request == HibernationRequest::Manual) {
        auto initial_url = tab->pending_initial_get_for_hibernation();
        // Before the first response the history is empty or still points to about:blank.
        // Saving that history would reopen a blank page instead of retrying the requested GET.
        if (initial_url.has_value() && (snapshot.entries.is_empty()
                || (snapshot.entries.size() == 1 && snapshot.entries[0].url == URL::about_blank()
                    && !snapshot.entries[0].document_state.resource.has<Web::HTML::POSTResource>()
                    && snapshot.entries[0].document_state.nested_histories.is_empty()))) {
            if (snapshot_out)
                snapshot_out->clear();
            if (restore_url)
                *restore_url = initial_url.release_value();
            return Reason::Eligible;
        }
    }
    if (!snapshot_result.eligible())
        return snapshot_result.reason;
    if (restore_url)
        *restore_url = tab->view().url();
    if (snapshot_out)
        *snapshot_out = AK::move(snapshot);

    return Reason::Eligible;
}

WebView::TabHibernationPolicy::Reason BrowserWindow::hibernate_tab(WebView::SessionTabId id, HibernationRequest request)
{
    using Reason = WebView::TabHibernationPolicy::Reason;
    auto reason = evaluate_hibernation(id, request);
    if (reason != Reason::Eligible)
        return reason;
    if (!begin_hibernation_operation(id, request))
        return Reason::Unrecoverable;
    return Reason::TransitionPending;
}

bool BrowserWindow::hibernation_tab_is_blocked(WebView::SessionTabId id) const
{
    if (m_hibernation_operation_pending && m_hibernation_operation_tab_id == id)
        return true;
    auto* tab = tab_host_for_id(id);
    return tab && tab->is_loaded() && tab->view().hibernation_status() != Hub::HibernationStatus::Idle;
}

bool BrowserWindow::begin_hibernation_operation(WebView::SessionTabId id, HibernationRequest request, Function<void(TabReleaseOutcome, String)> on_complete, String* start_error)
{
    if (m_hibernation_operation_pending) {
        if (start_error)
            *start_error = "Another tab page is already being released"_string;
        return false;
    }
    if (request == HibernationRequest::Automatic && !Application::settings().tab_settings().automatic_hibernation_enabled)
        return false;

    auto reason = evaluate_hibernation(id, request);
    if (reason != WebView::TabHibernationPolicy::Reason::Eligible) {
        if (start_error)
            *start_error = MUST(String::formatted("not hibernated: {}", hibernation_reason_for_user(reason)));
        return false;
    }

    auto* tab = tab_host_for_id(id);
    auto const* record = m_session->tab_model().tab(id);
    if (!tab || !tab->is_loaded() || !record || record->lifecycle != WebView::TabLifecycle::Live
        || !tab->session_tab_id().has_value())
        return false;
    auto const generation = record->generation;
    auto const was_pinned = record->pinned;
    auto display_title_override = record->display_title_override;
    auto favicon = tab->favicon();
    auto expected_identity = tab->view().logical_tab_identity();
    auto expected_window_id = m_logical_window_id;
    if (generation == NumericLimits<u64>::max())
        return false;

    m_hibernation_operation_pending = true;
    m_hibernation_operation_tab_id = id;
    auto operation_epoch = ++m_hibernation_operation_epoch;
    if (operation_epoch == 0)
        operation_epoch = ++m_hibernation_operation_epoch;
    if (m_session->tab_model().update_lifecycle(id, WebView::TabLifecycle::Hibernating, generation, generation + 1).is_error()) {
        m_hibernation_operation_pending = false;
        m_hibernation_operation_tab_id = {};
        return false;
    }

    QPointer<BrowserWindow> weak_window { this };
    QPointer<Tab> weak_tab { tab };
    auto release_after_preflight = [weak_window, weak_tab, expected_identity, expected_window_id, id, generation, was_pinned, display_title_override = AK::move(display_title_override), favicon = AK::move(favicon), operation_epoch, request, on_complete = AK::move(on_complete)](bool approved) mutable {
        auto* window = weak_window.data();
        auto* source_tab = weak_tab.data();
        if (!window)
            return;
        if (window->m_hibernation_operation_epoch != operation_epoch || !window->m_hibernation_operation_pending || window->m_hibernation_operation_tab_id != id)
            return;
        auto complete = [&](TabReleaseOutcome outcome, String message) mutable {
            window->finish_hibernation_ui_state(id, operation_epoch, outcome, message);
            if (on_complete)
                on_complete(outcome, AK::move(message));
        };
        auto const* record = window->m_session->tab_model().tab(id);
        if (!source_tab || source_tab->window() != window || !source_tab->is_loaded()
            || source_tab->logical_tab_id() != id || window->m_logical_window_id != expected_window_id
            || !record || record->window_id != expected_window_id || record->lifecycle != WebView::TabLifecycle::Hibernating
            || record->generation != generation + 1 || source_tab->view().logical_tab_identity() != expected_identity) {
            complete(TabReleaseOutcome::Failed, "The tab changed while its page release was being prepared; it remains open."_string);
            return;
        }
        if (!approved) {
            source_tab->cancel_window_close_preflight();
            complete(TabReleaseOutcome::Refused, "The page asked to stay open; its tab remains loaded."_string);
            return;
        }
        Optional<WebView::SessionHistorySnapshot> history;
        URL::URL url;
        auto current_reason = window->evaluate_hibernation(id, request, true, &history, &url);
        if (current_reason != WebView::TabHibernationPolicy::Reason::Eligible) {
            source_tab->cancel_window_close_preflight();
            complete(TabReleaseOutcome::Refused, MUST(String::formatted("The page remains loaded: {}", hibernation_reason_for_user(current_reason))));
            return;
        }

        auto index = window->m_tabs_container->index_of(id);
        if (!index.has_value()) {
            source_tab->cancel_window_close_preflight();
            complete(TabReleaseOutcome::Failed, "The tab row disappeared before its page could be released."_string);
            return;
        }

        source_tab->set_hibernation_fenced(true);
        auto title = source_tab->document_title();
        if (title.isEmpty())
            title = qstring_from_ak_string(url.serialize());
        window->session().update_tab_state({ .tab_id = id, .history = AK::move(history), .url = url });
        if (auto metadata_result = window->session().tab_model().set_tab_metadata(id, ak_string_from_qstring(source_tab->document_title()), url); metadata_result.is_error()) {
            source_tab->set_hibernation_fenced(false);
            source_tab->cancel_window_close_preflight();
            complete(TabReleaseOutcome::Failed, "The native tab metadata could not be updated; its live page was kept."_string);
            return;
        }
        record = window->m_session->tab_model().tab(id);
        if (!record) {
            source_tab->set_hibernation_fenced(false);
            source_tab->cancel_window_close_preflight();
            complete(TabReleaseOutcome::Failed, "The native tab record disappeared; its live page was kept."_string);
            return;
        }
        auto const hibernated_generation = record->generation;
        record = nullptr;
        if (window->m_session->tab_model().update_lifecycle(id, WebView::TabLifecycle::Hibernated, hibernated_generation, hibernated_generation).is_error()) {
            source_tab->set_hibernation_fenced(false);
            source_tab->cancel_window_close_preflight();
            complete(TabReleaseOutcome::Failed, "The native tab state could not be updated; its live page was kept."_string);
            return;
        }

        if (request == HibernationRequest::Manual && source_tab->is_loading())
            source_tab->view().stop_loading();
        auto finish_page_close = source_tab->prepare_for_window_close();
        // A deferred row may be activated before Qt deletes its old widget. Release the
        // Hub binding first so the new view can claim the same logical identity.
        source_tab->view().destroy_hub_view();
        auto replace_host = [&] {
            DeferredTab deferred {
                .session_tab_id = id,
                .url = url,
                .title = title,
                .favicon = favicon,
            };
            auto* replacement = new Tab(window, AK::move(deferred));
            replacement->set_logical_tab_id(id);
            replacement->set_session_tab_id(id);
            replacement->set_pinned(was_pinned);
            replacement->set_display_title_override(AK::move(display_title_override));
            window->initialize_tab(replacement);
            window->uninitialize_tab(source_tab);
            auto* retired_tab = window->m_tabs_container->take_tab(*index);
            VERIFY(retired_tab == source_tab);
            window->m_tabs_container->insert_tab(*index, replacement, title);
            retired_tab->deleteLater();
        };
        if (window->m_tabs_container->deferred_tab_insert_batch_is_active()) {
            replace_host();
        } else {
            auto insertion_batch = window->m_tabs_container->defer_expensive_tab_insert_updates();
            replace_host();
        }
        finish_page_close();
        window->note_tab_entered_background(id);
        complete(TabReleaseOutcome::Released, "This tab reloads from saved navigation history when selected; page form and session storage reset."_string);
    };

    if (request == HibernationRequest::Manual)
        tab->request_window_close_preflight(AK::move(release_after_preflight));
    else
        release_after_preflight(true);
    return true;
}

void BrowserWindow::finish_hibernation_ui_state(WebView::SessionTabId id, u64 operation_epoch, TabReleaseOutcome outcome, String message)
{
    if (operation_epoch != m_hibernation_operation_epoch || !m_hibernation_operation_pending || m_hibernation_operation_tab_id != id)
        return;

    auto* tab = tab_host_for_id(id);
    auto const* record = m_session->tab_model().tab(id);
    if (outcome != TabReleaseOutcome::Released) {
        if (tab && tab->is_loaded()) {
            tab->set_hibernation_fenced(false);
            tab->cancel_window_close_preflight();
        }
        if (record && record->lifecycle == WebView::TabLifecycle::Hibernating)
            (void)m_session->tab_model().update_lifecycle(id, WebView::TabLifecycle::Live, record->generation, record->generation);
        if (!message.is_empty())
            statusBar()->showMessage(qstring_from_ak_string(message), 8000);
    } else if (!message.is_empty()) {
        statusBar()->showMessage(qstring_from_ak_string(message), 8000);
    }

    m_hibernation_operation_pending = false;
    m_hibernation_operation_tab_id = {};
    if (exchange(m_close_after_hibernation, false)) {
        m_pending_hibernation_batch.clear();
        QTimer::singleShot(0, this, &QWidget::close);
    }
    update_automatic_hibernation_timer();
}

void BrowserWindow::hibernate_tabs(Vector<WebView::SessionTabId> const& ids, HibernationRequest request)
{
    if (m_pending_hibernation_batch.has_value()) {
        if (request == HibernationRequest::Manual) {
            auto* dialog = new QMessageBox(QMessageBox::Icon::Information, QObject::tr("Hibernation in progress"), "A tab hibernation batch is already in progress; this request was not started.", QMessageBox::StandardButton::Ok, this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setTextFormat(Qt::PlainText);
            dialog->setModal(false);
            dialog->show();
        }
        return;
    }
    if (request == HibernationRequest::Manual) {
        for (auto id : ids) {
            auto* tab = tab_host_for_id(id);
            if (tab && !tab->is_loaded() && tab != m_current_tab)
                Application::background_tab_loader().remove_queued_tab(*tab);
        }
    }
    PendingHibernationBatch batch;
    batch.tab_ids = ids;
    batch.request = request;
    m_pending_hibernation_batch = AK::move(batch);
    continue_hibernation_batch();
}

void BrowserWindow::continue_hibernation_batch()
{
    if (!m_pending_hibernation_batch.has_value())
        return;
    auto& batch = *m_pending_hibernation_batch;
    auto& model = m_session->tab_model();
    while (batch.next_index < batch.tab_ids.size()) {
        auto id = batch.tab_ids[batch.next_index++];
        auto const* record = model.tab(id);
        auto add_issue = [&](String details) {
            auto const* current = model.tab(id);
            auto title = current && !current->title.is_empty() ? qstring_from_ak_string(current->title) : ui_formatted("Tab {}", id);
            batch.result.issues.append({ id, AK::move(title), AK::move(details) });
        };
        if (!record || record->window_id != m_logical_window_id) {
            add_issue("tab is no longer in this window"_string);
            continue;
        }
        auto reason = evaluate_hibernation(id, batch.request);
        if (reason == WebView::TabHibernationPolicy::Reason::AlreadyInactive) {
            ++batch.result.already_asleep;
            continue;
        }
        if (reason != WebView::TabHibernationPolicy::Reason::Eligible) {
            bool visible_split_pane = m_tabs_container->visible_tile_tab_ids().contains_slow(id)
                && (!m_current_tab || m_current_tab->logical_tab_id() != id);
            if (visible_split_pane)
                add_issue("not hibernated: visible in a split pane; remove the pane before hibernating this tab"_string);
            else
                add_issue(MUST(String::formatted("not hibernated: {}", hibernation_reason_for_user(reason))));
            if (batch.request == HibernationRequest::Automatic)
                m_background_since.set(id, MonotonicTime::now());
            continue;
        }
        auto request = batch.request;
        String start_error;
        if (begin_hibernation_operation(id, request, [weak_window = QPointer<BrowserWindow>(this), request, id](TabReleaseOutcome outcome, String message) {
                auto* window = weak_window.data();
                if (!window || !window->m_pending_hibernation_batch.has_value())
                    return;
                if (outcome == TabReleaseOutcome::Released) {
                    ++window->m_pending_hibernation_batch->result.hibernated;
                } else {
                    auto const* record = window->m_session->tab_model().tab(id);
                    auto title = record && !record->title.is_empty() ? qstring_from_ak_string(record->title) : ui_formatted("Tab {}", id);
                    if (message.is_empty()) {
                        if (outcome == TabReleaseOutcome::Refused)
                            message = "The page refused to close or became protected during the release request"_string;
                        else
                            message = "The native tab stayed open because its page could not be safely released"_string;
                    }
                    window->m_pending_hibernation_batch->result.issues.append({ id, AK::move(title), AK::move(message), false });
                    if (request == HibernationRequest::Automatic)
                        window->m_background_since.set(id, MonotonicTime::now());
                }
                QTimer::singleShot(0, window, [weak_window] {
                    if (auto* window = weak_window.data())
                        window->continue_hibernation_batch();
                }); }, &start_error))
            return;
        if (start_error.is_empty()) {
            auto retry_reason = evaluate_hibernation(id, batch.request);
            start_error = retry_reason == WebView::TabHibernationPolicy::Reason::Eligible
                ? "the page release operation could not be started"_string
                : MUST(String::formatted("not hibernated: {}", hibernation_reason_for_user(retry_reason)));
        }
        add_issue(AK::move(start_error));
        if (batch.request == HibernationRequest::Automatic)
            m_background_since.set(id, MonotonicTime::now());
    }
    finish_hibernation_batch();
}

void BrowserWindow::finish_hibernation_batch()
{
    if (!m_pending_hibernation_batch.has_value())
        return;
    auto result = AK::move(m_pending_hibernation_batch->result);
    auto request = m_pending_hibernation_batch->request;
    m_pending_hibernation_batch = {};
    report_hibernation_batch(result);
    if (request == HibernationRequest::Automatic && m_automatic_hibernation_backlog) {
        m_automatic_hibernation_backlog = false;
        QTimer::singleShot(1000, this, [this] { run_automatic_hibernation(); });
    }
}

void BrowserWindow::hibernate_background_tabs()
{
    auto ids = live_tab_ids_in({});
    if (m_current_tab)
        ids.remove_all_matching([&](auto id) { return id == m_current_tab->logical_tab_id(); });
    hibernate_tabs(ids, HibernationRequest::Manual);
}

void BrowserWindow::report_hibernation_batch(HibernationBatchResult const& result)
{
    auto status = qformatted("Hibernated {}; already asleep {}; need attention {}", result.hibernated, result.already_asleep, result.issues.size());
    bool recovery_pending = any_of(result.issues, [](auto const& issue) { return issue.requires_persistent_status; });
    statusBar()->showMessage(status, recovery_pending ? 0 : 15000);
    // No results dialog: batch runs only ever hibernate background tabs, and the per-tab
    // explanations interrupted that work. The sticky status line keeps recovery cases visible.
}

void BrowserWindow::tab_settings_changed()
{
    if (!Application::settings().tab_settings().inline_address_editing && m_inline_tab_address_target.has_value())
        cancel_inline_tab_address_editor(m_inline_tab_address_target);
    apply_stack_presentation_setting();
    apply_tab_presentation_settings();
    update_automatic_hibernation_timer();
    update_audio_policy();
}

void BrowserWindow::apply_tab_presentation_settings()
{
    auto const& settings = Application::settings().tab_settings();
    m_tabs_container->set_tabs_on_top(settings.tabs_on_top);
    m_tabs_container->setFont(QApplication::font());
    m_tabs_container->set_tile_title_bars_visible(settings.show_title_bar_on_each_tile);
    auto options = m_tabs_container->tab_strip().presentation_options();
    options.show_close_button = settings.show_tab_close_button;
    options.reserve_close_space = settings.reserve_tab_close_space;
    options.close_button_policy = settings.tab_close_button_policy == WebView::TabCloseButtonPolicy::Always
        ? TabStripView::CloseButtonPolicy::Always
        : TabStripView::CloseButtonPolicy::SelectedOrHover;
    options.close_button_side = settings.tab_close_button_side == WebView::TabCloseButtonSide::Left
        ? TabStripView::CloseButtonSide::Left
        : TabStripView::CloseButtonSide::Right;
    options.overflow_mode = settings.tab_overflow_mode == WebView::TabOverflowMode::FixedWidthScroll
        ? TabStripView::OverflowMode::FixedWidthScroll
        : TabStripView::OverflowMode::ShrinkThenScroll;
    options.active_tab_minimum_width = settings.active_tab_minimum_width;
    options.maximum_horizontal_item_width = settings.limit_tab_width ? Optional<int> { settings.maximum_tab_width } : Optional<int> {};
    options.expand_horizontal_items = !settings.limit_tab_width;
    options.horizontal_alignment = settings.horizontal_tab_alignment;
    options.compact_tab_style = settings.compact_tab_style;
    options.compact_tab_titles = ChromeStyle::compact_tab_titles_enabled();
    constexpr int default_tab_width = 184;
    options.preferred_horizontal_item_width = ChromeStyle::density_metric(settings.compact_tab_style ? 156 : default_tab_width, settings.compact_tab_style ? 140 : 164);
    if (settings.limit_tab_width)
        options.preferred_horizontal_item_width = options.preferred_horizontal_item_width * settings.maximum_tab_width / default_tab_width;
    auto strip_font_height = QFontMetrics(m_tabs_container->font()).height();
    options.horizontal_row_height = max(ChromeStyle::density_metric(36, 32), strip_font_height + 8);
    options.vertical_item_height = max(ChromeStyle::density_metric(32, 28), strip_font_height + 8);
    options.align_next_close_button = settings.align_next_close_button;
    options.remove_tab_spacing_when_maximized = settings.remove_tab_spacing_maximized && isMaximized();
    options.reduced_emojis = Application::settings().appearance().reduced_emojis;
    options.stacking_enabled = settings.stacking_enabled;
    options.stacking_drop_delay_ms = settings.stacking_drop_delay_ms;
    m_tabs_container->set_tab_presentation_options(options);
}

void BrowserWindow::apply_stack_presentation_setting()
{
    auto const& settings = Application::settings().tab_settings();
    auto options = m_tabs_container->tab_strip().presentation_options();
    options.dim_hibernated_tabs = settings.dim_hibernated_tabs;
    options.hide_pinned_tab_titles = settings.hide_pinned_tab_titles;
    options.show_unread_indicators = settings.show_unread_indicators;
    options.unread_indicator_style = settings.unread_indicator_style;
    options.show_tab_thumbnails = settings.show_tab_thumbnails;
    options.show_tab_preview_popup = settings.show_tab_preview_popup;
    options.show_tab_memory_usage = settings.show_tab_memory_usage;
    options.tab_thumbnail_height = settings.tab_thumbnail_height;
    options.selection_enabled = settings.tab_selection_enabled;
    options.include_active_tab_in_initial_selection = settings.include_active_tab_in_initial_selection;
    options.load_progress_mode = settings.load_progress_mode;
    options.switch_tabs_by_scrolling = settings.switch_tabs_by_scrolling;
    m_tabs_container->tab_strip().set_presentation_options(options);
    m_tabs_container->tab_bar()->set_preview_enabled(settings.show_tab_preview_popup);
    m_tabs_container->tab_bar()->set_preview_thumbnails_enabled(true);
    m_tabs_container->tab_bar()->set_load_progress_mode(settings.load_progress_mode);
    m_tabs_container->tab_bar()->update();
    auto presentation = TabStackStrip::StackPresentation::TwoLevel;
    switch (settings.stack_presentation) {
    case WebView::TabStackPresentation::TwoLevel:
        break;
    case WebView::TabStackPresentation::Accordion:
        presentation = TabStackStrip::StackPresentation::Accordion;
        break;
    case WebView::TabStackPresentation::Compact:
        presentation = TabStackStrip::StackPresentation::Compact;
        break;
    }
    m_tabs_container->tab_strip().set_stack_presentation(presentation);
}

void BrowserWindow::update_automatic_hibernation_timer()
{
    if (!m_automatic_hibernation_timer) {
        m_automatic_hibernation_timer = new QTimer(this);
        QObject::connect(m_automatic_hibernation_timer, &QTimer::timeout, this, &BrowserWindow::run_automatic_hibernation);
    }
    auto const& settings = Application::settings().tab_settings();
    if (!settings.automatic_hibernation_enabled || m_is_private == WebView::IsPrivate::Yes || !m_stack_protection_metadata_available) {
        m_automatic_hibernation_timer->stop();
        return;
    }
    // NB: Check a few times per timeout, but at most once a minute; the deadline itself is per tab.
    auto timeout_ms = static_cast<i64>(settings.automatic_hibernation_timeout_minutes) * 60 * 1000;
    auto interval_ms = clamp<i64>(timeout_ms / 4, 1000, 60 * 1000);
    if (!m_automatic_hibernation_timer->isActive() || m_automatic_hibernation_timer->interval() != interval_ms)
        m_automatic_hibernation_timer->start(static_cast<int>(interval_ms));
}

void BrowserWindow::run_automatic_hibernation()
{
    auto const& settings = Application::settings().tab_settings();
    if (!settings.automatic_hibernation_enabled || m_is_private == WebView::IsPrivate::Yes || !m_stack_protection_metadata_available)
        return;

    auto timeout = AK::Duration::from_seconds(static_cast<i64>(settings.automatic_hibernation_timeout_minutes) * 60);
    auto now = MonotonicTime::now();

    // Tab focus, pointer movement and keyboard input reset the timer; the activity signal is
    // buffered as one timestamp per event and only evaluated on this tick.
    if (now - m_hibernation_last_activity < timeout)
        return;

    // Only materialized tabs are visited, so thousands of dormant records cost nothing here.
    struct Candidate {
        WebView::SessionTabId id { 0 };
        MonotonicTime since;
    };
    Vector<Candidate> candidates;
    Vector<WebView::SessionTabId> live_ids;
    auto visible_tile_ids = m_tabs_container->visible_tile_tab_ids();
    for (auto const& entry : m_logical_id_by_tab) {
        // Protected tabs must not consume the per-tick budget ahead of eligible tabs.
        auto const* tab = entry.key;
        if (tab == m_current_tab || !tab->is_loaded() || pinned_for_automatic_sleep(m_session->tab_model(), *tab)
            || tab->view().is_playing_audio())
            continue;
        live_ids.append(entry.value);
    }
    for (auto id : live_ids) {
        // A page visible in any split pane remains user-facing even when another pane has audio focus.
        if (visible_tile_ids.contains_slow(id))
            continue;
        auto since = m_background_since.get(id);
        if (!since.has_value()) {
            // A tab opened in the background, or one we had no record of, starts its idle time now.
            m_background_since.set(id, now);
            continue;
        }
        if (now - since.value() >= timeout)
            candidates.append({ id, since.value() });
    }
    // Forget timestamps of tabs that are no longer live here.
    Vector<WebView::SessionTabId> stale;
    for (auto const& entry : m_background_since) {
        if (!live_ids.contains_slow(entry.key))
            stale.append(entry.key);
    }
    for (auto id : stale)
        m_background_since.remove(id);

    quick_sort(candidates, [](auto const& a, auto const& b) { return a.since < b.since; });
    Vector<WebView::SessionTabId> candidate_ids;
    for (size_t index = 0; index < candidates.size() && index < AUTOMATIC_HIBERNATIONS_PER_TICK; ++index)
        candidate_ids.append(candidates[index].id);
    m_automatic_hibernation_backlog = candidates.size() > candidate_ids.size();
    if (!candidate_ids.is_empty()) {
        hibernate_tabs(candidate_ids, HibernationRequest::Automatic);
        return;
    }
    update_automatic_hibernation_timer();
    if (!m_automatic_hibernation_timer->isActive())
        return;
    m_automatic_hibernation_timer->start(m_automatic_hibernation_timer->interval());
}

}
