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

#include <AK/Platform.h>
#include <AK/StdLibExtras.h>
#include <AK/TypeCasts.h>
#include <LibWebView/Application.h>
#include <LibWebView/BookmarkStackImport.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabModelSnapshot.h>
#include <LibWebView/URL.h>
#include <UI/Qt/AllTabsPopover.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeLayout.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/DevToolsBanner.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/LadybirdButton.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/Motion.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/QtTabHost.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#if defined(AK_OS_MACOS)
#    include <UI/Qt/MacWindow.h>
#endif
#include <UI/Qt/Theme.h>
#include <UI/Qt/WebContentView.h>
#include <UI/Qt/WindowControlButton.h>

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCursor>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPlatformSurfaceEvent>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QStatusBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>
#include <QWidgetAction>
#include <QWindow>

namespace Ladybird {

static constexpr auto WINDOW_DRAG_REGION_PROPERTY = "LadybirdWindowDragRegion";
static constexpr int LADYBIRD_MENU_WIDTH = 280;
static constexpr int WINDOW_RESIZE_BORDER_WIDTH = 6;
static constexpr int WINDOW_RESIZE_CORNER_WIDTH = WINDOW_RESIZE_BORDER_WIDTH * 2;
#if defined(AK_OS_MACOS)
// NB: AppKit puts the traffic lights 10 px in, so they move this far to sit NATIVE_MACOS_WINDOW_CONTROLS_INSET in.
static constexpr int NATIVE_WINDOW_CONTROL_X_OFFSET = NATIVE_MACOS_WINDOW_CONTROLS_INSET - 10;
static constexpr int NATIVE_WINDOW_CONTROL_Y_OFFSET = NATIVE_MACOS_WINDOW_CONTROLS_INSET - 10;
#endif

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

static int visible_browser_window_count()
{
    int count = 0;
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (as_if<BrowserWindow>(widget) && widget->isVisible())
            ++count;
    }
    return count;
}

FullscreenMode::FullscreenMode(BrowserWindow* window, ExitFullscreenButton* exit_button)
    : QObject(window)
    , m_window(window)
    , m_exit_button(exit_button)
{
    connect(m_exit_button, &QPushButton::clicked, this, [this]() {
        exit(ExitInitiatedBy::UI);
    });
}

void FullscreenMode::exit(ExitInitiatedBy initiated_by)
{
    if (is_api_fullscreen()) {
        qApp->removeEventFilter(this);
        if (initiated_by == ExitInitiatedBy::UI && m_window->tab_index(m_fullscreen_tab) != -1) {
            m_fullscreen_tab->view().exit_fullscreen();
        }
        emit on_exit_fullscreen();
    }
    m_fullscreen_tab = nullptr;
}

void FullscreenMode::enter(Tab* tab)
{
    qApp->installEventFilter(this);
    m_fullscreen_tab = tab;
    m_window->enter_fullscreen();
}

void FullscreenMode::entered_fullscreen()
{
    if (m_fullscreen_tab && m_window->tab_index(m_fullscreen_tab) != -1)
        m_exit_button->set_host(m_fullscreen_tab->url().host().has_value() ? qstring_from_ak_string(m_fullscreen_tab->url().serialized_host()) : QString {});
    // Let button float in place for 3 times the time it takes to animate it in place.
    m_debounce.start(*this, button_animation_time() * 3);
    m_exit_button->animate_show();
}

bool FullscreenMode::is_api_fullscreen() const
{
    return m_fullscreen_tab;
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
        if (!m_exit_button->isVisible()) {
            m_debounce.start(*this, button_animation_time() * 3);
            m_exit_button->animate_show();
        }
    } else if (mouse_y > (threshold * 10) && m_exit_button->isVisible()) {
        // if the button has floated in, we want to hide it when leaving the top 10%
        m_exit_button->hide();
    }
}

bool FullscreenMode::eventFilter(QObject* obj, QEvent* event)
{
    ASSERT(is_api_fullscreen());
    if (event->type() == QEvent::MouseMove) {
        QMouseEvent* mouse_event = static_cast<QMouseEvent*>(event);
        maybe_animate_show_exit_button(m_window->mapFromGlobal(mouse_event->globalPosition().toPoint()));
    }

    return QObject::eventFilter(obj, event);
}

// A toast at the top of the screen says which site went full screen, and how to leave. Clicking it leaves too.
static constexpr int FULLSCREEN_TOAST_HEIGHT = 38;
static constexpr int FULLSCREEN_TOAST_TOP = 28;
static constexpr int FULLSCREEN_TOAST_PADDING = 18;
static constexpr int FULLSCREEN_TOAST_GAP = 10;
static constexpr int FULLSCREEN_TOAST_VISIBLE_MS = 3000;
static constexpr auto FULLSCREEN_TOAST_EXIT_TEXT = "Press Esc to exit"sv;

static QFont fullscreen_toast_font(QFont font, QFont::Weight weight = QFont::Normal)
{
    font.setPixelSize(13);
    font.setWeight(weight);
    return font;
}

ExitFullscreenButton::ExitFullscreenButton(QWidget* parent)
    : QPushButton(parent)
{
#if defined(AK_OS_MACOS)
    // The web content view is a native QRhiWidget on macOS, so this overlay must also be native to remain above it.
    setAttribute(Qt::WA_NativeWindow);
#endif
    setAttribute(Qt::WA_TranslucentBackground);
    setAccessibleName("Exit full screen");
    setCursor(Qt::PointingHandCursor);
    hide();
    cast_floating_shadow(*this, FULLSCREEN_TOAST_HEIGHT / 2.0, FloatingShadowTone::Dark);
    m_widget_animation = new QPropertyAnimation(this, "pos", this);
    m_hide_timer = new QTimer(this);
    m_hide_timer->setSingleShot(true);
    m_hide_timer->setInterval(FULLSCREEN_TOAST_VISIBLE_MS);
    QObject::connect(m_hide_timer, &QTimer::timeout, this, [this] {
        if (!underMouse())
            hide();
    });
}

void ExitFullscreenButton::set_host(QString host)
{
    m_host = AK::move(host);
    resize(sizeHint());
    update();
}

QSize ExitFullscreenButton::sizeHint() const
{
    auto host_width = m_host.isEmpty() ? 0 : QFontMetrics(fullscreen_toast_font(font(), QFont::DemiBold)).horizontalAdvance(m_host);
    auto message = m_host.isEmpty() ? QStringLiteral("Full screen") : QStringLiteral(" is now full screen");
    auto text_width = host_width + QFontMetrics(fullscreen_toast_font(font())).horizontalAdvance(message);
    auto exit_width = QFontMetrics(fullscreen_toast_font(font())).horizontalAdvance(qstring_from_ak_string(FULLSCREEN_TOAST_EXIT_TEXT));
    return { (2 * FULLSCREEN_TOAST_PADDING) + text_width + (2 * FULLSCREEN_TOAST_GAP) + 1 + exit_width, FULLSCREEN_TOAST_HEIGHT };
}

void ExitFullscreenButton::paintEvent(QPaintEvent*)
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
    if (!m_host.isEmpty()) {
        draw_text(m_host, fullscreen_toast_font(font(), QFont::DemiBold), Qt::white);
        draw_text(QStringLiteral(" is now full screen"), fullscreen_toast_font(font()), Qt::white);
    } else {
        draw_text(QStringLiteral("Full screen"), fullscreen_toast_font(font()), Qt::white);
    }

    x += FULLSCREEN_TOAST_GAP;
    painter.fillRect(QRect(x, (height() - 14) / 2, 1, 14), QColor(255, 255, 255, 64));
    x += 1 + FULLSCREEN_TOAST_GAP;
    draw_text(qstring_from_ak_string(FULLSCREEN_TOAST_EXIT_TEXT), fullscreen_toast_font(font()), QColor(0xd0, 0xd0, 0xd6));
}

void ExitFullscreenButton::animate_show()
{
    if (isVisible())
        return;

    resize(sizeHint());
    show();
    raise();
#if defined(AK_OS_MACOS)
    // NB: A native child can't show the page through its corners, so its view is rounded instead.
    round_appkit_view_corners(*this, FULLSCREEN_TOAST_HEIGHT / 2.0, QColor(255, 255, 255, 26));
#endif
    m_hide_timer->start();

    auto const container_size = parentWidget() ? parentWidget()->size() : (screen() ? screen()->geometry().size() : QSize {});
    int const destination_x = (container_size.width() - width()) / 2;

    // The toast slides down into place, unless the system asks for less motion.
    m_widget_animation->stop();
    m_widget_animation->setDuration(SystemAppearance::prefers_reduced_motion() ? 0 : Motion::BASE);
    m_widget_animation->setStartValue(QPoint(destination_x, -height()));
    m_widget_animation->setEndValue(QPoint(destination_x, FULLSCREEN_TOAST_TOP));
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
        pixmap.load(is_private == WebView::IsPrivate::Yes ? ":/Icons/ladybird-private.png" : ":/Icons/ladybird.png");
        cached_icon = QIcon(pixmap);
    }
    return cached_icon;
}

BrowserWindow::BrowserWindow(Vector<URL::URL> const& initial_urls, IsPopupWindow is_popup_window, WebView::IsPrivate is_private, Tab* parent_tab, Optional<WebView::CanonicalTraversable&> traversable, Optional<WebView::SessionWindowId> restored_session_window_id)
    : m_is_private(is_private)
    , m_session(WebView::Application::session_for_new_view(is_private))
    , m_is_popup_window(is_popup_window)
{
    auto const& browser_options = WebView::Application::browser_options();

    // A restored window keeps the session row the store re-adopted for it.
    if (restored_session_window_id.has_value())
        m_session_window_id = m_logical_window_id = *restored_session_window_id;
    else
        register_window_with_session_store();

    if (!m_logical_window_id) {
        auto fallback_window_id = m_session->session_store->reserve_untracked_window_id();
        if (fallback_window_id.is_error())
            VERIFY_NOT_REACHED();
        m_logical_window_id = fallback_window_id.release_value();
    }
    m_tabs_container = new LogicalTabWidget(m_session->tab_model(), m_logical_window_id, this);
    m_tabs_container->set_on_activate([this](auto id) {
        auto* tab = tab_host_for_id(id);
        if (!tab)
            tab = &materialize_tab(id);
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
    m_tabs_container->set_on_close_requested([this](auto item) {
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto index = m_tabs_container->index_of(item.value);
            if (index.has_value())
                request_to_close_tab(static_cast<int>(index.value()));
        }
    });
    m_tabs_container->set_on_context_requested([this](auto item, auto position) {
        show_model_item_context_menu(item, position);
    });
    m_tabs_container->set_on_stack_toggle_requested([this](auto item) {
        if (item.kind == WebView::ModelItemId::Kind::Stack) {
            auto* stack = m_session->tab_model().stack({ item.value });
            if (stack)
                (void)m_session->tab_model().set_collapsed(stack->id, !stack->collapsed);
        }
    });
    m_tabs_container->tab_strip().set_on_drop_requested([this](auto const& intent) {
        handle_tab_stack_drop_intent(intent);
    });

#if defined(AK_OS_MACOS)
    setWindowFlag(Qt::ExpandedClientAreaHint);
    setWindowFlag(Qt::NoTitleBarBackgroundHint);
    setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
#else
    setWindowFlag(Qt::FramelessWindowHint, uses_client_side_decorations());
#endif
    setAttribute(Qt::WA_OpaquePaintEvent);
    setWindowIcon(app_icon(is_private));
    qApp->installEventFilter(this);
    update_window_border();

    update_tabs_display();

    m_screen_observer = new WindowScreenObserver(*this);
    m_screen_observer->on_device_pixel_ratio_change = [this] {
        for_each_tab([this](auto& tab) {
            tab.view().set_device_pixel_ratio(m_screen_observer->device_pixel_ratio());
        });
    };
    m_screen_observer->on_display_metadata_change = [this] {
        for_each_tab([this](auto& tab) {
            tab.view().set_display_metadata(m_screen_observer->display_id(), m_screen_observer->refresh_rate());
        });
    };

    initialize_application_actions();
    initialize_application_menu();
    initialize_ladybird_menu();
    initialize_window_context_menu();
    update_chrome_style();

    m_exit_button = new ExitFullscreenButton { this };
    m_fullscreen_mode = new FullscreenMode { this, m_exit_button };
    connect(m_fullscreen_mode, &FullscreenMode::on_exit_fullscreen, this, &BrowserWindow::exit_fullscreen);
    connect(m_fullscreen_mode, &FullscreenMode::on_exit_fullscreen, m_exit_button, &ExitFullscreenButton::hide);

    m_new_tab_button = new QPushButton("+", this);
    m_new_tab_button->setAccessibleName("New tab");
    connect(m_new_tab_button, &QPushButton::clicked, this, &BrowserWindow::open_new_tab);
    m_ladybird_button = new LadybirdButton(is_private, this);
    m_ladybird_button->setMenu(m_ladybird_menu);
    m_show_all_tabs_button = new QPushButton("Search tabs", this);
    m_show_all_tabs_button->setAccessibleName("Search all tabs");
    connect(m_show_all_tabs_button, &QPushButton::clicked, this, &BrowserWindow::show_all_tabs);

    if (parent_tab) {
        create_new_tab(Web::HTML::ActivateTab::Yes, traversable);
    } else {
        for (size_t i = 0; i < initial_urls.size(); ++i)
            create_new_tab((i == 0) ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No, TabLocation::end());
    }

    auto* main_widget = new QWidget(this);
    auto* main_layout = new QVBoxLayout(main_widget);
    main_layout->setContentsMargins(0, 0, 0, 0);
    main_layout->setSpacing(0);
    auto* tab_chrome_row = new QWidget(main_widget);
    auto* tab_chrome_layout = new QHBoxLayout(tab_chrome_row);
    tab_chrome_layout->setContentsMargins(4, 0, 4, 0);
    tab_chrome_layout->addWidget(m_ladybird_button);
    tab_chrome_layout->addWidget(m_new_tab_button);
    tab_chrome_layout->addWidget(m_show_all_tabs_button);
    tab_chrome_layout->addStretch(1);
    if constexpr (!use_native_macos_window_controls()) {
        if (uses_client_side_decorations()) {
            auto controls = create_window_control_buttons(*tab_chrome_row, "LadybirdTabChromeWindowControls", { 16, 16 }, { 40, 30 });
            m_tab_chrome_window_controls = controls.container;
            m_tab_chrome_minimize_button = controls.minimize;
            m_tab_chrome_maximize_button = controls.maximize;
            m_tab_chrome_close_button = controls.close;
            tab_chrome_layout->addWidget(m_tab_chrome_window_controls);
            connect(m_tab_chrome_minimize_button, &QToolButton::clicked, this, &QWidget::showMinimized);
            connect(m_tab_chrome_maximize_button, &QToolButton::clicked, this, &BrowserWindow::toggle_window_maximized);
            connect(m_tab_chrome_close_button, &QToolButton::clicked, this, &QWidget::close);
            update_tab_chrome_window_control_icons();
        }
    }
    main_layout->addWidget(tab_chrome_row);
    main_layout->addWidget(m_tabs_container, 1);

    m_devtools_banner = new DevToolsBanner(main_widget);
    connect(m_devtools_banner, &DevToolsBanner::launch_client_requested, this, [] {
        if (auto result = WebView::Application::the().launch_devtools_client(); result.is_error())
            WebView::Application::the().display_error_dialog(MUST(String::formatted("Unable to launch the DevTools client: {}", result.error())));
    });
    connect(m_devtools_banner, &DevToolsBanner::disable_requested, this, [] {
        MUST(WebView::Application::the().toggle_devtools_enabled());
    });
    m_devtools_banner->hide();
    main_layout->addWidget(m_devtools_banner);

    setCentralWidget(main_widget);
    setContextMenuPolicy(Qt::PreventContextMenu);

    // The first tab was made current before the tabs were in the window, so its focus never reached the window. Without
    // it, the window would give the focus to its first focusable widget once it is activated, rather than to the page.
    if (m_current_tab)
        focus_widget_for_tab(*m_current_tab).setFocus();

    if (browser_options.devtools_port.has_value())
        on_devtools_enabled();
}

BrowserWindow::~BrowserWindow()
{
    qApp->removeEventFilter(this);
    if (m_current_tab)
        set_current_tab(nullptr);
    Vector<WebView::SessionTabId> ids;
    ids.ensure_capacity(tab_count());
    for (int index = 0; index < tab_count(); ++index) {
        if (auto id = tab_id_at_index(index); id.has_value())
            ids.append(id.value());
    }
    if (!ids.is_empty())
        (void)m_session->tab_model().close_snapshot(ids);
    // The session owns the borrowed model. Remove its observer before the
    // BrowsingSession member can be released.
    delete m_tabs_container;
    m_tabs_container = nullptr;
}

void BrowserWindow::initialize_application_actions()
{
    auto& application = Application::the();

    // Add all actions to the window itself. This allows shortcuts to activate when the system menu bar is not visible.
    addAction(application.new_tab_action());
    addAction(application.new_window_action());
    addAction(application.new_private_window_action());
    addAction(application.reopen_recently_closed_tab_action());
    addAction(application.close_current_tab_action());
    addAction(application.open_next_tab_action());
    addAction(application.open_previous_tab_action());
    addAction(application.search_tabs_action());
    addAction(application.move_focus_action());
    addAction(application.open_file_action());
    addAction(application.open_settings_action());
    addAction(application.open_downloads_action());
    addAction(application.toggle_bookmark_bar_action());
    addAction(application.find_in_page_action());
    addAction(application.zoom_in_action());
    addAction(application.zoom_out_action());
    addAction(application.reset_zoom_action());
    addAction(application.quit_action());

    for (auto const& shortcut : QKeySequence::keyBindings(QKeySequence::StandardKey::FindPrevious)) {
        new QShortcut(shortcut, this, [this]() {
            if (m_current_tab)
                m_current_tab->find_previous();
        });
    }

    for (auto const& shortcut : QKeySequence::keyBindings(QKeySequence::StandardKey::FindNext)) {
        new QShortcut(shortcut, this, [this]() {
            if (m_current_tab)
                m_current_tab->find_next();
        });
    }

    for (int i = 0; i < 8; ++i) {
        new QShortcut(QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + i)), this, [this, i]() {
            if (tab_count() > 1)
                activate_tab(min(i, tab_count() - 1));
        });
    }

    new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_9), this, [this]() {
        if (tab_count() > 1)
            activate_tab(tab_count() - 1);
    });
}

void BrowserWindow::initialize_application_menu()
{
    setMenuBar(Application::the().create_application_menu_bar(Application::ForBrowserWindow::Yes));
    menuBar()->setObjectName("LadybirdMenuBar");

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
    QObject::connect(m_ladybird_menu, &QMenu::aboutToShow, this, &BrowserWindow::update_ladybird_menu_zoom_level);

    m_ladybird_menu->addAction(application.new_tab_action());
    m_ladybird_menu->addAction(application.new_window_action());
    m_ladybird_menu->addAction(application.new_private_window_action());
    m_ladybird_menu->addAction(application.reopen_recently_closed_tab_action());
    if (m_is_private == WebView::IsPrivate::Yes) {
        auto* restart_private_session_action = m_ladybird_menu->addAction("Start a Fresh Private Session…");
        QObject::connect(restart_private_session_action, &QAction::triggered, this, [this] {
            if (m_current_tab)
                m_current_tab->show_private_session_popover();
        });
    }
    m_ladybird_menu->addSeparator();

    m_ladybird_menu->addMenu(application.history_menu());
    m_ladybird_menu->addMenu(application.bookmarks_menu());
    auto* downloads_action = m_ladybird_menu->addAction("Downloads");
    downloads_action->setShortcutVisibleInContextMenu(true);
    // NB: The application's own downloads action owns the shortcut. This item only shows it.
#if defined(AK_OS_MACOS)
    downloads_action->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_L));
#else
    downloads_action->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_J));
#endif
    downloads_action->setShortcutContext(Qt::WidgetShortcut);
    QObject::connect(downloads_action, &QAction::triggered, this, [this] {
        if (m_current_tab)
            m_current_tab->show_downloads_popover();
    });
    m_ladybird_menu->addSeparator();

    m_ladybird_menu->addAction(create_ladybird_menu_zoom_row());
    m_ladybird_menu->addAction(application.find_in_page_action());
    m_ladybird_menu->addSeparator();

    m_ladybird_menu->addAction(application.open_settings_action());
    m_ladybird_menu->addMenu(application.inspect_menu());
    m_ladybird_menu->addMenu(application.debug_menu());
    m_ladybird_menu->addSeparator();

    m_ladybird_menu->addMenu(application.help_menu());
    // NB: On macOS, the application menu has Quit.
#if !defined(AK_OS_MACOS)
    m_ladybird_menu->addAction(application.quit_action());
#endif
}

// The menu's zoom row: its label like an item's, and the page's zoom level between buttons to zoom out and in.
QAction* BrowserWindow::create_ladybird_menu_zoom_row()
{
    auto& application = Application::the();

    auto* row = new QWidget(m_ladybird_menu);
    row->setObjectName("LadybirdMenuZoomRow");
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(10, 3, 10, 3);
    layout->setSpacing(2);
    layout->addWidget(new QLabel("Zoom", row), 1);

    auto add_button = [&](char const* object_name, QString const& tooltip, QAction* action) {
        auto* button = new QPushButton(row);
        button->setObjectName(object_name);
        button->setToolTip(tooltip);
        button->setAccessibleName(tooltip);
        button->setFocusPolicy(Qt::NoFocus);
        QObject::connect(button, &QPushButton::clicked, action, &QAction::trigger);
        QObject::connect(action, &QAction::triggered, this, &BrowserWindow::update_ladybird_menu_zoom_level);
        layout->addWidget(button);
        return button;
    };
    add_button("LadybirdMenuZoomButton", "Zoom Out", application.zoom_out_action())->setIcon(create_chrome_icon(ChromeIcon::ZoomOut, Theme::panel().body));
    m_ladybird_menu_zoom_level = add_button("LadybirdMenuZoomLevel", "Reset Zoom", application.reset_zoom_action());
    // NB: The level is drawn in figures of one width, so it doesn't shift as it changes.
    auto level_font = m_ladybird_menu_zoom_level->font();
    level_font.setFeature(QFont::Tag("tnum"), 1);
    m_ladybird_menu_zoom_level->setFont(level_font);
    add_button("LadybirdMenuZoomButton", "Zoom In", application.zoom_in_action())->setIcon(create_chrome_icon(ChromeIcon::NewTab, Theme::panel().body));

    auto* action = new QWidgetAction(m_ladybird_menu);
    action->setDefaultWidget(row);
    return action;
}

void BrowserWindow::update_ladybird_menu_zoom_level()
{
    if (!m_current_tab || !m_ladybird_menu_zoom_level)
        return;
    m_ladybird_menu_zoom_level->setText(qformatted("{}%", round_to<int>(m_current_tab->view().zoom_level() * 100)));
}

void BrowserWindow::initialize_window_context_menu()
{
    m_window_context_menu = new QMenu(this);

    auto* new_tab_action = m_window_context_menu->addAction("New &Tab");
    QObject::connect(new_tab_action, &QAction::triggered, this, &BrowserWindow::open_new_tab);

    m_reopen_closed_tab_action = m_window_context_menu->addAction("&Reopen Closed Tab");
    QObject::connect(m_reopen_closed_tab_action, &QAction::triggered, this, [this] {
        Application::the().reopen_recently_closed_tab(this);
    });

    m_window_context_menu->addSeparator();

    m_always_on_top_action = m_window_context_menu->addAction("Always on T&op");
    m_always_on_top_action->setCheckable(true);
    QObject::connect(m_always_on_top_action, &QAction::triggered, this, &BrowserWindow::set_always_on_top);

    m_window_context_menu->addSeparator();

    m_toggle_vertical_tabs_action = m_window_context_menu->addAction(QString {});
    QObject::connect(m_toggle_vertical_tabs_action, &QAction::triggered, this, [] {
        auto tab_settings = Application::settings().tab_settings();
        tab_settings.vertical_tabs_enabled = !tab_settings.vertical_tabs_enabled;
        Application::settings().set_tab_settings(tab_settings);
    });
}

void BrowserWindow::show_window_context_menu(QPoint global_position)
{
    auto vertical_tabs_enabled = Application::settings().tab_settings().vertical_tabs_enabled;

    m_reopen_closed_tab_action->setEnabled(m_session->session_store->has_closed_units());
    m_always_on_top_action->setChecked(windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    m_toggle_vertical_tabs_action->setText(vertical_tabs_enabled ? "Switch to &Horizontal Tabs" : "Switch to &Vertical Tabs");

    execute_context_menu(*m_window_context_menu, global_position);
}

void BrowserWindow::update_tabs_display()
{
    auto const& settings = Application::settings().tab_settings();
    m_tabs_container->set_mode(settings.vertical_tabs_enabled ? TabStackStrip::Mode::Vertical : TabStackStrip::Mode::Horizontal);
    m_tabs_container->set_vertical_position(settings.vertical_tabs_position == WebView::VerticalTabsPosition::Right ? LogicalTabWidget::VerticalPosition::Right : LogicalTabWidget::VerticalPosition::Left);
    for_each_tab([&](Tab& tab) { tab.set_vertical_tabs_enabled(settings.vertical_tabs_enabled); });
}

void BrowserWindow::rebuild_bookmarks_menu()
{
    for_each_tab([](Tab& tab) {
        tab.bookmarks_bar().rebuild();
    });
}

void BrowserWindow::on_devtools_enabled()
{
    m_devtools_banner->set_port(WebView::Application::browser_options().devtools_port.value_or(0));
    m_devtools_banner->show();
}

void BrowserWindow::on_devtools_disabled()
{
    m_devtools_banner->hide();
}

Tab& BrowserWindow::new_tab_from_url(URL::URL const& url, Web::HTML::ActivateTab activate_tab, TabLocation location)
{
    auto& tab = create_new_tab(activate_tab, location);
    tab.navigate(url);
    return tab;
}

void BrowserWindow::open_new_tab()
{
    // NB: With the focus already in the selected tab's address field, its focus ring moves to the new tab's field as it
    //     is, rather than fading in again.
    auto focus_ring_transition = focus_is_in_location_edit_of(*this) ? Tab::FocusRingTransition::Immediate : Tab::FocusRingTransition::FadeIn;
    auto& tab = new_tab_from_url(WebView::Application::settings().new_tab_page_url(), Web::HTML::ActivateTab::Yes, TabLocation::end());
    tab.set_url_is_hidden(true);
    tab.focus_location_editor(focus_ring_transition);
}

void BrowserWindow::duplicate_tab(Tab& source_tab)
{
    // A tab that hasn't loaded keeps its history in the session store.
    Optional<WebView::SessionHistorySnapshot> history;
    if (source_tab.is_loaded())
        history = source_tab.view().session_history_snapshot();
    else if (auto session_tab_id = source_tab.session_tab_id(); session_tab_id.has_value())
        history = m_session->session_store->load_tab_history(*session_tab_id);
    auto source_url = source_tab.url();

    auto& duplicate = create_new_tab(Web::HTML::ActivateTab::Yes, TabLocation::after_tab(source_tab));
    if (!history.has_value() || duplicate.view().restore_session_history_from_snapshot(history.release_value()).is_error())
        duplicate.navigate(source_url);
}

void BrowserWindow::duplicate_tab_at(int index)
{
    if (auto* tab = tab_at(index)) {
        duplicate_tab(*tab);
        return;
    }

    auto id = tab_id_at_index(index);
    auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
    if (!record)
        return;

    auto source_url = record->url;
    Optional<WebView::SessionHistorySnapshot> history;
    if (!m_untracked_tab_ids.contains(record->id))
        history = m_session->session_store->load_tab_history(record->id);
    auto& duplicate = create_new_tab(Web::HTML::ActivateTab::Yes, TabLocation::at_index(index + 1));
    if (!history.has_value() || duplicate.view().restore_session_history_from_snapshot(history.release_value()).is_error())
        duplicate.navigate(source_url);
}

void BrowserWindow::open_history_entry_in_new_tab(Tab& source_tab, int delta)
{
    auto& view = source_tab.view();
    auto history = view.session_history_snapshot();
    history.current_used_step_index = view.traversable().effective_current_session_history_step_index() + delta;
    if (history.current_used_step_index >= history.used_steps.size())
        return;

    auto& tab = create_new_tab(Web::HTML::ActivateTab::No, TabLocation::after_tab(source_tab));
    (void)tab.view().restore_session_history_from_snapshot(AK::move(history));
}

void BrowserWindow::restore_tabs(Vector<WebView::RestoredSessionTab> const& tabs, i64 active_tab_index)
{
    if (tabs.is_empty())
        return;
    auto active_index = static_cast<size_t>(clamp<i64>(active_tab_index, 0, static_cast<i64>(tabs.size()) - 1));
    auto current_window_snapshot = WebView::TabModelSnapshot::capture(m_session->tab_model(), m_logical_window_id);
    if (current_window_snapshot.is_error()) {
        dbgln("Unable to inspect current window before session restore: {}", current_window_snapshot.error());
        return;
    }
    if (!current_window_snapshot.value().tabs.is_empty() || !current_window_snapshot.value().stacks.is_empty()) {
        dbgln("Skipping session restore into a window that already has logical tab records");
        return;
    }

    // Topology is advisory: the SessionStore rows remain authoritative for URL, pin state and active leaf.
    // Only apply a snapshot when it describes this exact set of currently open rows.
    if (m_session_window_id.has_value()) {
        auto serialized_snapshot = m_session->session_store->load_tab_model_snapshot(*m_session_window_id);
        if (!serialized_snapshot.is_error() && serialized_snapshot.value().has_value()) {
            auto decoded = WebView::TabModelSnapshot::decode(serialized_snapshot.value()->bytes_as_string_view());
            if (!decoded.is_error() && decoded.value().window_id == m_logical_window_id
                && decoded.value().tabs.size() == tabs.size()) {
                auto snapshot = decoded.release_value();
                HashMap<WebView::SessionTabId, WebView::RestoredSessionTab const*> restored_by_id;
                for (auto const& restored : tabs)
                    restored_by_id.set(restored.tab_id, &restored);

                bool exact_membership = restored_by_id.size() == tabs.size();
                for (auto const& row : snapshot.tabs) {
                    if (!restored_by_id.contains(row.record.id)) {
                        exact_membership = false;
                        break;
                    }
                }

                if (exact_membership) {
                    // Stack IDs are profile-global in the live model, while persisted window snapshots own their
                    // local IDs. Preserve every tab ID and remap only stacks that collide with another restored
                    // window already installed in this session model.
                    HashMap<i64, bool> snapshot_stack_ids;
                    for (auto const& row : snapshot.stacks)
                        snapshot_stack_ids.set(row.stack.id.value, true);
                    HashMap<i64, WebView::StackId> remapped_stack_ids;
                    i64 replacement_candidate = 1;
                    bool stack_ids_remapped = true;
                    for (auto const& row : snapshot.stacks) {
                        auto old_id = row.stack.id;
                        if (!m_session->tab_model().stack(old_id))
                            continue;
                        while (m_session->tab_model().stack({ replacement_candidate })
                            || snapshot_stack_ids.contains(replacement_candidate)
                            || remapped_stack_ids.contains(replacement_candidate)) {
                            if (replacement_candidate == NumericLimits<i64>::max()) {
                                stack_ids_remapped = false;
                                break;
                            }
                            ++replacement_candidate;
                        }
                        if (!stack_ids_remapped)
                            break;
                        remapped_stack_ids.set(old_id.value, WebView::StackId { replacement_candidate });
                        if (replacement_candidate == NumericLimits<i64>::max()) {
                            stack_ids_remapped = false;
                            break;
                        }
                        ++replacement_candidate;
                    }

                    auto remap_stack_id = [&](WebView::StackId id) {
                        auto it = remapped_stack_ids.find(id.value);
                        return it == remapped_stack_ids.end() ? id : it->value;
                    };
                    if (stack_ids_remapped) {
                        for (auto& item : snapshot.root_children) {
                            if (item.kind == WebView::ModelItemId::Kind::Stack)
                                item.value = remap_stack_id({ item.value }).value;
                        }
                        for (auto& row : snapshot.stacks) {
                            row.stack.id = remap_stack_id(row.stack.id);
                            if (row.stack.parent_stack.has_value())
                                row.stack.parent_stack = remap_stack_id(row.stack.parent_stack.value());
                            for (auto& item : row.children) {
                                if (item.kind == WebView::ModelItemId::Kind::Stack)
                                    item.value = remap_stack_id({ item.value }).value;
                            }
                        }
                        for (auto& row : snapshot.tabs) {
                            if (row.record.parent_stack.has_value())
                                row.record.parent_stack = remap_stack_id(row.record.parent_stack.value());
                        }
                    }

                    HashMap<i64, WebView::TabModelSnapshotStack const*> stacks_by_id;
                    HashMap<WebView::SessionTabId, WebView::TabModelSnapshotTab const*> tabs_by_id;
                    if (stack_ids_remapped) {
                        for (auto const& row : snapshot.stacks)
                            stacks_by_id.set(row.stack.id.value, &row);
                        for (auto const& row : snapshot.tabs)
                            tabs_by_id.set(row.record.id, &row);
                    }

                    Vector<Variant<WebView::TabModelStack, WebView::TabModelRecord>> tree;
                    if (stack_ids_remapped)
                        tree.ensure_capacity(snapshot.stacks.size() + snapshot.tabs.size());
                    Vector<WebView::ModelItemId> pending;
                    if (stack_ids_remapped) {
                        for (auto it = snapshot.root_children.rbegin(); it != snapshot.root_children.rend(); ++it)
                            pending.append(*it);
                    }

                    while (stack_ids_remapped && !pending.is_empty()) {
                        auto item = pending.take_last();
                        if (item.kind == WebView::ModelItemId::Kind::Stack) {
                            auto stack_it = stacks_by_id.find(item.value);
                            if (stack_it == stacks_by_id.end()) {
                                exact_membership = false;
                                break;
                            }
                            auto stack = stack_it->value->stack;
                            stack.descendant_count = 0;
                            tree.append(Variant<WebView::TabModelStack, WebView::TabModelRecord> { AK::move(stack) });
                            for (auto it = stack_it->value->children.rbegin(); it != stack_it->value->children.rend(); ++it)
                                pending.append(*it);
                            continue;
                        }

                        auto tab_it = tabs_by_id.find(item.value);
                        auto restored_it = restored_by_id.find(item.value);
                        if (tab_it == tabs_by_id.end() || restored_it == restored_by_id.end()) {
                            exact_membership = false;
                            break;
                        }
                        auto record = tab_it->value->record;
                        auto const& restored = *restored_it->value;
                        record.url = restored.url;
                        record.pinned = restored.pinned;
                        if (auto history_title = m_session->history_store->entry_for_url(restored.url); history_title.has_value() && history_title->title.has_value())
                            record.title = *history_title->title;
                        switch (record.lifecycle) {
                        case WebView::TabLifecycle::Live:
                        case WebView::TabLifecycle::Loading:
                        case WebView::TabLifecycle::Hibernating:
                            record.lifecycle = WebView::TabLifecycle::Dormant;
                            break;
                        case WebView::TabLifecycle::Dormant:
                        case WebView::TabLifecycle::Hibernated:
                        case WebView::TabLifecycle::Failed:
                            break;
                        }
                        tree.append(Variant<WebView::TabModelStack, WebView::TabModelRecord> { AK::move(record) });
                    }

                    if (exact_membership && stack_ids_remapped && tree.size() == snapshot.stacks.size() + snapshot.tabs.size()) {
                        auto inserted = m_session->tab_model().insert_tree(AK::move(tree));
                        if (!inserted.is_error()) {
                            auto active_id = tabs[active_index].tab_id;
                            auto selected_id = snapshot.selected_tab.has_value() && restored_by_id.contains(*snapshot.selected_tab)
                                ? snapshot.selected_tab
                                : Optional<WebView::SessionTabId> { active_id };
                            (void)m_session->tab_model().restore_window_state(m_logical_window_id, selected_id, active_id);
                            for (auto const& row : snapshot.stacks)
                                (void)m_session->tab_model().restore_stack_last_active(row.stack.id, row.stack.last_active_tab);

                            auto& active_tab = materialize_tab(active_id, tabs[active_index]);
                            set_current_tab(&active_tab);
                            (void)m_session->tab_model().restore_window_state(m_logical_window_id, selected_id, active_id);
                            return;
                        }
                    }
                }
            }
        }
    }

    Vector<WebView::TabModelRecord> flat_records;
    flat_records.ensure_capacity(tabs.size());
    for (size_t i = 0; i < tabs.size(); ++i) {
        auto const& restored = tabs[i];
        auto title = m_session->history_store->entry_for_url(restored.url);
        flat_records.append({
            .id = restored.tab_id,
            .window_id = m_logical_window_id,
            .title = title.has_value() && title->title.has_value() ? *title->title : restored.url.serialize(),
            .url = restored.url,
            .pinned = restored.pinned,
        });
    }
    MUST(m_session->tab_model().insert_tabs(AK::move(flat_records)));
    auto const& active = tabs[active_index];
    MUST(m_session->tab_model().restore_window_state(m_logical_window_id, active.tab_id, active.tab_id));
    auto& active_tab = materialize_tab(active.tab_id, active);
    set_current_tab(&active_tab);
}

void BrowserWindow::open_bookmark_folder_as_stack(String const& folder_id, WebView::BookmarkFolderStackOpenMode mode)
{
    auto folder = WebView::Application::bookmark_store().find_item_by_id(folder_id);
    if (!folder.has_value() || !folder->is_folder()) {
        statusBar()->showMessage("This bookmark folder is no longer available", 8000);
        return;
    }
    if (!m_session->session_store) {
        statusBar()->showMessage("This window cannot import bookmark folders into its session", 8000);
        return;
    }

    auto import_mode = mode == WebView::BookmarkFolderStackOpenMode::Foreground
        ? WebView::BookmarkStackPlan::OpenMode::Foreground
        : WebView::BookmarkStackPlan::OpenMode::Background;
    auto imported = WebView::BookmarkStackImport::import_folder(m_session->tab_model(), *m_session->session_store, m_logical_window_id, folder->folder(), import_mode);
    if (imported.is_error()) {
        dbgln("Unable to import bookmark folder as a stack: {}", imported.error());
        statusBar()->showMessage(qformatted("Unable to open bookmark folder as a stack: {}", imported.error()), 10000);
        return;
    }

    auto result = imported.release_value();
    if (result.skipped_invalid_urls > 0)
        statusBar()->showMessage(qformatted("Created bookmark stack; skipped {} unsupported or invalid URLs", result.skipped_invalid_urls), 8000);
    else if (result.created_tab_ids.is_empty())
        statusBar()->showMessage("Created an empty bookmark stack", 5000);

    if (mode != WebView::BookmarkFolderStackOpenMode::Foreground || !result.activation_candidate.has_value())
        return;

    auto candidate = result.activation_candidate.value();
    auto const* record = m_session->tab_model().tab(candidate);
    if (!record || record->window_id != m_logical_window_id) {
        statusBar()->showMessage("The bookmark stack was created, but its foreground page is unavailable", 10000);
        return;
    }
    auto index = m_tabs_container->index_of(candidate);
    if (!index.has_value()) {
        statusBar()->showMessage("The bookmark stack was created, but its foreground page is not in this window", 10000);
        return;
    }
    auto& tab = materialize_tab(candidate);
    set_current_tab(&tab);
}

Tab& BrowserWindow::create_new_tab(Web::HTML::ActivateTab activate_tab, Optional<WebView::CanonicalTraversable&> traversable)
{
    cancel_window_close_preflight();
    auto new_url = URL::URL {};
    auto logical_id = create_logical_tab_record(new_url, "New Tab"_string, false, activate_tab == Web::HTML::ActivateTab::Yes);
    VERIFY(logical_id.has_value());
    auto* tab = &materialize_tab(logical_id.value(), {}, traversable);
    if (m_current_tab == nullptr || activate_tab == Web::HTML::ActivateTab::Yes)
        set_current_tab(tab);
    return *tab;
}

FullscreenMode& BrowserWindow::fullscreen_mode()
{
    return *m_fullscreen_mode;
}

bool BrowserWindow::uses_client_side_decorations()
{
    return !use_native_macos_window_controls() && WebView::Application::settings().config_variable_as_bool(WebView::ConfigVariableID::UseClientSideWindowDecorations);
}

bool BrowserWindow::has_chrome_in_titlebar()
{
    return use_native_macos_window_controls() || uses_client_side_decorations();
}

Tab& BrowserWindow::create_new_tab(Web::HTML::ActivateTab activate_tab, TabLocation location)
{
    cancel_window_close_preflight();
    auto insertion_index = tab_count();
    switch (location.kind()) {
    case TabLocation::Kind::End:
        break;
    case TabLocation::Kind::AfterCurrentTab:
        insertion_index = m_current_tab ? tab_index(m_current_tab) + 1 : insertion_index;
        break;
    case TabLocation::Kind::AfterTab:
        if (auto* source_tab = location.tab(); source_tab) {
            if (auto source_tab_index = tab_index(source_tab); source_tab_index != -1)
                insertion_index = source_tab_index + 1;
        }
        break;
    case TabLocation::Kind::AtIndex:
        insertion_index = location.index();
        break;
    }
    // A new tab is unpinned, so it never lands inside the pinned group.
    insertion_index = constrain_insertion_index(insertion_index, false);
    auto logical_id = create_logical_tab_record(URL::URL {}, "New Tab"_string, false, activate_tab == Web::HTML::ActivateTab::Yes);
    VERIFY(logical_id.has_value());
    (void)m_session->tab_model().reorder(WebView::ModelItemId::tab(logical_id.value()), static_cast<size_t>(insertion_index));
    auto* tab = &materialize_tab(logical_id.value());
    if (m_current_tab == nullptr || activate_tab == Web::HTML::ActivateTab::Yes)
        set_current_tab(tab);
    return *tab;
}

void BrowserWindow::initialize_tab(Tab* tab)
{
    auto tab_id = tab->logical_tab_id();
    VERIFY(tab_id > 0);
    m_logical_id_by_tab.set(tab, tab_id);
    QObject::connect(tab, &QObject::destroyed, this, [this, tab] {
        m_logical_id_by_tab.remove(tab);
        fullscreen_mode().tab_destroyed(tab);
        if (m_current_tab != tab)
            return;
        m_current_tab = nullptr;
        m_tabs_container->set_current_tab(0);
        (void)m_session->tab_model().restore_window_state(m_logical_window_id, {}, {});
        WebView::Application::the().update_actions_for_active_web_view();
    });
    tab->set_vertical_tabs_enabled(Application::settings().tab_settings().vertical_tabs_enabled);
    tab->set_toolbar_window_controls_visible(!menuBar()->isVisible() && has_chrome_in_titlebar());
    QObject::connect(tab, &Tab::title_changed, this, &BrowserWindow::tab_title_changed);
    QObject::connect(tab, &Tab::favicon_changed, this, &BrowserWindow::tab_favicon_changed);
    QObject::connect(tab, &Tab::audibility_changed, this, &BrowserWindow::tab_audibility_changed);
    QObject::connect(tab, &Tab::loading_changed, this, [this] {
        m_tabs_container->update();
    });

    if (tab->is_loaded())
        initialize_tab_view(tab);
    else
        QObject::connect(tab, &Tab::loaded, this, [this, tab] { initialize_tab_view(tab); }, Qt::SingleShotConnection);

    initialize_tab_buttons(tab);
}

Optional<WebView::SessionTabId> BrowserWindow::create_logical_tab_record(URL::URL const& url, String title, bool pinned, bool active, Optional<WebView::SessionTabId> existing_id, Optional<WebView::SessionTabId>* persisted_id)
{
    Optional<WebView::SessionTabId> id = existing_id;
    Optional<WebView::SessionTabId> persisted = existing_id;
    if (!id.has_value() && m_session_window_id.has_value()) {
        WebView::SessionStore::TabOpened opened {
            .window_id = m_session_window_id,
            .initial_url = url,
            .insertion_index = static_cast<i64>(tab_count()),
            .is_active = active ? WebView::SessionStore::IsActive::Yes : WebView::SessionStore::IsActive::No,
        };
        auto opened_id = m_session->session_store->tab_opened(AK::move(opened));
        if (opened_id.is_error()) {
            dbgln("Unable to register the new tab with the session store; it will not be recovered after a crash: {}", opened_id.error());
            statusBar()->showMessage("This tab cannot be recovered after a crash", 10000);
        } else
            id = persisted = opened_id.release_value();
    }
    if (!id.has_value()) {
        auto fallback_id = m_session->session_store->reserve_untracked_tab_id();
        if (fallback_id.is_error()) {
            dbgln("Unable to reserve a logical tab identity: {}", fallback_id.error());
            return {};
        }
        id = fallback_id.release_value();
        m_untracked_tab_ids.set(id.value(), true);
        statusBar()->showMessage("This tab cannot be recovered after a crash", 10000);
    }

    WebView::TabModelRecord record {
        .id = id.value(),
        .window_id = m_logical_window_id,
        .title = AK::move(title),
        .url = url,
        .pinned = pinned,
    };
    if (auto result = m_session->tab_model().insert_tab(AK::move(record)); result.is_error()) {
        dbgln("Unable to add logical tab record: {}", result.error());
        if (persisted.has_value())
            m_session->session_store->tab_detached(persisted.value());
        return {};
    }
    if (!existing_id.has_value())
        persist_tab_model_snapshot();
    if (persisted_id)
        *persisted_id = persisted;
    return id;
}

void BrowserWindow::persist_tab_model_snapshot()
{
    if (!m_session_window_id.has_value() || !m_untracked_tab_ids.is_empty())
        return;
    auto snapshot = WebView::TabModelSnapshot::capture(m_session->tab_model(), m_logical_window_id);
    if (snapshot.is_error()) {
        dbgln("Unable to capture logical tab topology: {}", snapshot.error());
        statusBar()->showMessage(qformatted("Unable to save tab stack changes: {}", snapshot.error()), 8000);
        return;
    }
    auto encoded = snapshot.value().encode();
    if (encoded.is_error()) {
        dbgln("Unable to encode logical tab topology: {}", encoded.error());
        statusBar()->showMessage(qformatted("Unable to save tab stack changes: {}", encoded.error()), 8000);
        return;
    }
    if (auto result = m_session->session_store->save_tab_model_snapshot(*m_session_window_id, encoded.value()); result.is_error()) {
        dbgln("Unable to persist logical tab topology: {}", result.error());
        statusBar()->showMessage(qformatted("Unable to save tab stack changes: {}", result.error()), 8000);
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

void BrowserWindow::handle_tab_stack_drop_intent(TabStackDragIntent::DropIntent const& intent)
{
    auto& model = m_session->tab_model();
    auto report_rejected = [&](StringView message) {
        statusBar()->showMessage(qstring_from_ak_string(message), 5000);
    };
    if (intent.source_window != m_logical_window_id || intent.target_window != m_logical_window_id) {
        report_rejected("The drag target is no longer in this window"sv);
        return;
    }
    if (intent.source == intent.target) {
        report_rejected("A tab or stack cannot be moved onto itself"sv);
        return;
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

    if (!item_exists(intent.source) || !item_exists(intent.target)) {
        report_rejected("A tab or stack in the drag no longer exists"sv);
        return;
    }

    auto source_parent = parent_of(intent.source);
    auto target_parent = parent_of(intent.target);
    if (intent.kind == TabStackDragIntent::DropKind::Group && intent.target.kind == WebView::ModelItemId::Kind::Stack) {
        WebView::StackId destination { intent.target.value };
        if (item_has_pinned_leaf(intent.source) || item_has_pinned_leaf(intent.target)) {
            report_rejected("Pinned tabs cannot be moved into or with a stack"sv);
            return;
        }
        auto children = model.children(m_logical_window_id, destination);
        auto insertion_index = children.size();
        if (source_parent.has_value() && source_parent.value() == destination)
            --insertion_index;
        auto moved = model.move_items({ intent.source }, m_logical_window_id, destination, insertion_index);
        if (moved.is_error()) {
            statusBar()->showMessage(qformatted("Unable to group the item: {}", moved.error()), 8000);
            return;
        }
        persist_stack_mutation();
        return;
    }

    // A long hover over a tab remains a sibling reorder. Group creation from a
    // tab target needs an atomic model operation and is deliberately deferred.
    if (source_parent != target_parent) {
        report_rejected("Reorder drops must stay among the same siblings"sv);
        return;
    }
    if (item_has_pinned_leaf(intent.source) || item_has_pinned_leaf(intent.target)) {
        report_rejected("Pinned tabs cannot be reordered by dragging"sv);
        return;
    }
    auto siblings = model.children(m_logical_window_id, source_parent);
    auto source_index = siblings.find_first_index(intent.source);
    auto target_index = siblings.find_first_index(intent.target);
    if (!source_index.has_value() || !target_index.has_value()) {
        report_rejected("The sibling order changed before the drop completed"sv);
        return;
    }
    auto first_crossed = min(source_index.value(), target_index.value());
    auto last_crossed = max(source_index.value(), target_index.value());
    for (size_t index = first_crossed; index <= last_crossed; ++index) {
        if (item_has_pinned_leaf(siblings[index])) {
            report_rejected("A pinned tab cannot be crossed by a drag reorder"sv);
            return;
        }
    }
    auto destination_index = target_index.value() + (intent.side == TabStackDragIntent::Side::After ? 1 : 0);
    if (source_index.value() < target_index.value())
        --destination_index;
    if (destination_index == source_index.value())
        return;
    auto reordered = model.reorder(intent.source, destination_index);
    if (reordered.is_error()) {
        statusBar()->showMessage(qformatted("Unable to reorder the item: {}", reordered.error()), 8000);
        return;
    }
    persist_stack_mutation();
}

ErrorOr<WebView::StackId> BrowserWindow::create_nested_stack(WebView::StackId parent, String name)
{
    auto* parent_record = m_session->tab_model().stack(parent);
    if (!parent_record || parent_record->window_id != m_logical_window_id)
        return Error::from_string_literal("The stack is no longer available in this window");
    auto id = unused_stack_id();
    if (!id.has_value())
        return Error::from_string_literal("No stack identifiers are available");
    TRY(m_session->tab_model().create_stack({ .id = id.value(), .window_id = m_logical_window_id, .parent_stack = parent, .name = AK::move(name) }));
    persist_stack_mutation();
    return id.value();
}

ErrorOr<WebView::StackId> BrowserWindow::create_stack_for_tab(WebView::SessionTabId tab_id, String name)
{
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

    auto created = m_session->tab_model().create_stack({ .id = id.value(), .window_id = m_logical_window_id, .parent_stack = record->parent_stack, .name = AK::move(name) });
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

ErrorOr<WebView::SessionTabId> BrowserWindow::create_tab_in_stack(WebView::StackId stack_id, bool activate)
{
    auto* stack = m_session->tab_model().stack(stack_id);
    if (!stack || stack->window_id != m_logical_window_id)
        return Error::from_string_literal("The stack is no longer available in this window");
    auto url = Application::settings().new_tab_page_url();
    auto id = create_logical_tab_record(url, "New Tab"_string, false, false);
    if (!id.has_value())
        return Error::from_string_literal("Unable to add a tab to this stack");
    auto moved = m_session->tab_model().move_items({ WebView::ModelItemId::tab(id.value()) }, m_logical_window_id, stack_id, m_session->tab_model().children(m_logical_window_id, stack_id).size());
    if (moved.is_error()) {
        Vector<WebView::SessionTabId> to_remove { id.value() };
        (void)m_session->tab_model().close_snapshot(to_remove);
        if (m_untracked_tab_ids.remove(id.value())) {
            // The untracked identity was never a SessionStore row.
        } else {
            (void)m_session->session_store->tab_detached(id.value());
        }
        sync_session_tab_order();
        persist_tab_model_snapshot();
        return moved.release_error();
    }
    persist_stack_mutation();
    auto& tab = materialize_tab(id.value());
    if (activate) {
        set_current_tab(&tab);
    }
    return id.value();
}

void BrowserWindow::show_model_item_context_menu(WebView::ModelItemId item, QPoint position)
{
    auto& model = m_session->tab_model();
    auto report_error = [&](StringView operation, Error const& error) {
        dbgln("Unable to {}: {}", operation, error);
        statusBar()->showMessage(qformatted("Unable to {}: {}", operation, error), 8000);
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
        String initial_name;
        bool initial_collapsed;
        {
            auto const* stack = model.stack(stack_id);
            if (!stack || stack->window_id != m_logical_window_id)
                return;
            initial_name = stack->name;
            initial_collapsed = stack->collapsed;
        }
        auto* foreground = menu.addAction("New Foreground Tab in Stack");
        auto* background = menu.addAction("New Background Tab in Stack");
        menu.addSeparator();
        auto* nested = menu.addAction("Create Nested Stack…");
        auto* rename = menu.addAction("Rename Stack…");
        auto* collapse = menu.addAction(initial_collapsed ? "Expand Stack" : "Collapse Stack");
        auto* ungroup = menu.addAction("Ungroup Stack");
        auto* selected = menu.exec(position);
        if (selected == foreground || selected == background) {
            auto result = create_tab_in_stack(stack_id, selected == foreground);
            if (result.is_error())
                report_error("create a tab in the stack"sv, result.error());
        } else if (selected == nested) {
            bool accepted = false;
            auto name = QInputDialog::getText(this, "Create Nested Stack", "Stack name:", QLineEdit::Normal, {}, &accepted);
            if (accepted && !name.trimmed().isEmpty()) {
                auto result = create_nested_stack(stack_id, ak_string_from_qstring(name.trimmed()));
                if (result.is_error())
                    report_error("create a nested stack"sv, result.error());
            }
        } else if (selected == rename) {
            bool accepted = false;
            auto name = QInputDialog::getText(this, "Rename Stack", "Stack name:", QLineEdit::Normal, qstring_from_ak_string(initial_name), &accepted);
            if (accepted && !name.trimmed().isEmpty()) {
                auto* current_stack = model.stack(stack_id);
                if (!current_stack || current_stack->window_id != m_logical_window_id)
                    return;
                auto renamed = model.rename_stack(stack_id, ak_string_from_qstring(name.trimmed()), current_stack->color);
                if (renamed.is_error())
                    report_error("rename the stack"sv, renamed.error());
                else
                    persist_tab_model_snapshot();
            }
        } else if (selected == collapse) {
            auto* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id)
                return;
            auto changed = model.set_collapsed(stack_id, !current_stack->collapsed);
            if (changed.is_error())
                report_error("change stack visibility"sv, changed.error());
            else
                persist_tab_model_snapshot();
        } else if (selected == ungroup) {
            auto const* current_stack = model.stack(stack_id);
            if (!current_stack || current_stack->window_id != m_logical_window_id)
                return;
            auto changed = model.ungroup_stack(stack_id);
            if (changed.is_error())
                report_error("ungroup the stack"sv, changed.error());
            else
                persist_stack_mutation();
        }
        return;
    }

    if (item.kind != WebView::ModelItemId::Kind::Tab)
        return;
    auto tab_id = WebView::SessionTabId { item.value };
    bool pinned;
    bool has_parent_stack;
    {
        auto const* record = model.tab(tab_id);
        if (!record || record->window_id != m_logical_window_id)
            return;
        pinned = record->pinned;
        has_parent_stack = record->parent_stack.has_value();
    }
    Vector<WebView::SessionTabId> close_left_ids;
    Vector<WebView::SessionTabId> close_right_ids;
    Vector<WebView::SessionTabId> close_other_ids;
    {
        auto initial_target_index = m_tabs_container->index_of(tab_id);
        for (size_t i = 0; i < m_tabs_container->count(); ++i) {
            auto id = m_tabs_container->id_at_index(i);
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
    auto* new_right = menu.addAction("New Tab to the Right");
    auto* duplicate = menu.addAction("Duplicate Tab");
    auto* pin = menu.addAction(pinned ? "Unpin Tab" : "Pin Tab");
    auto* reload = menu.addAction("Reload Tab");
    reload->setEnabled(initially_loaded);
    auto* mute = menu.addAction("Mute / Unmute Tab");
    mute->setEnabled(initially_loaded);
    auto* move = menu.addAction("Move to New Window");
    auto* copy = menu.addAction("Copy Link");
    auto* add_to_stack = menu.addMenu("Add to Existing Stack");
    add_to_stack->setEnabled(!pinned && !window_stacks.is_empty());
    auto stack_limit = min(window_stacks.size(), 100u);
    for (size_t i = 0; i < stack_limit; ++i) {
        auto stack_id = window_stacks[i];
        auto const* stack = model.stack(stack_id);
        if (!stack)
            continue;
        auto label = qformatted("{} ({} tabs)", qstring_from_ak_string(stack->name), stack->descendant_count);
        auto* action = add_to_stack->addAction(label);
        QObject::connect(action, &QAction::triggered, this, [this, tab_id, stack_id, report_error] {
            auto const* current = m_session->tab_model().tab(tab_id);
            auto const* destination = m_session->tab_model().stack(stack_id);
            if (!current || !destination || current->window_id != m_logical_window_id || destination->window_id != m_logical_window_id)
                return;
            auto children = m_session->tab_model().children(m_logical_window_id, stack_id);
            auto result = m_session->tab_model().move_items({ WebView::ModelItemId::tab(tab_id) }, m_logical_window_id, stack_id, children.size());
            if (result.is_error())
                report_error("add the tab to the stack"sv, result.error());
            else
                persist_stack_mutation();
        });
    }
    if (window_stacks.size() > stack_limit) {
        auto* limit_notice = add_to_stack->addAction(qformatted("Showing the first {} of {} stacks", stack_limit, window_stacks.size()));
        limit_notice->setEnabled(false);
    }
    auto* create_stack = menu.addAction("Create Stack from This Tab…");
    create_stack->setEnabled(!pinned);
    auto* remove_stack = menu.addAction("Remove from Stack");
    remove_stack->setEnabled(has_parent_stack);
    menu.addSeparator();
    auto* close_menu = menu.addMenu("Close");
    close_menu->setObjectName("TabCloseSubmenu");
    auto* close = close_menu->addAction("Close Tab");
    auto* close_left = close_menu->addAction("Close Tabs to the Left");
    auto* close_right = close_menu->addAction("Close Tabs to the Right");
    auto* close_others = close_menu->addAction("Close Other Tabs");
    menu.addSeparator();
    auto* reopen_closed = menu.addAction("Reopen Closed Tab");
    reopen_closed->setEnabled(m_session->session_store->has_closed_units());
    auto* selected = menu.exec(position);
    auto current_tab_is_present = [&] {
        auto const* current = model.tab(tab_id);
        return current && current->window_id == m_logical_window_id;
    };
    if (selected == new_right && current_tab_is_present()) {
        if (auto current_index = m_tabs_container->index_of(tab_id); current_index.has_value())
            new_tab_from_url(Application::settings().new_tab_page_url(), Web::HTML::ActivateTab::Yes, TabLocation::at_index(static_cast<int>(current_index.value()) + 1));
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
            auto result = model.set_pinned(tab_id, new_pin_state);
            if (result.is_error())
                report_error("change the tab's pinned state"sv, result.error());
            else {
                if (!m_untracked_tab_ids.contains(tab_id))
                    (void)m_session->session_store->tab_pinned_changed(tab_id, new_pin_state);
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
    } else if (selected == copy && current_tab_is_present()) {
        auto const* current_record = model.tab(tab_id);
        if (current_record)
            QGuiApplication::clipboard()->setText(qstring_from_ak_string(current_record->url.serialize()));
    } else if (selected == create_stack) {
        bool accepted = false;
        auto name = QInputDialog::getText(this, "Create Stack", "Stack name:", QLineEdit::Normal, {}, &accepted);
        if (accepted && !name.trimmed().isEmpty()) {
            auto result = create_stack_for_tab(tab_id, ak_string_from_qstring(name.trimmed()));
            if (result.is_error())
                report_error("create a stack"sv, result.error());
        }
    } else if (selected == remove_stack) {
        auto const* current_record = model.tab(tab_id);
        if (!current_record || current_record->window_id != m_logical_window_id || !current_record->parent_stack.has_value())
            return;
        auto root_items = model.children(m_logical_window_id);
        auto result = model.move_items({ WebView::ModelItemId::tab(tab_id) }, m_logical_window_id, {}, root_items.size(), true);
        if (result.is_error())
            report_error("remove the tab from its stack"sv, result.error());
        else
            persist_stack_mutation();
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
        auto active_id = m_current_tab ? Optional<WebView::SessionTabId> { m_current_tab->logical_tab_id() } : Optional<WebView::SessionTabId> {};
        bool active_will_close = false;
        for (auto target : targets) {
            bool eligible = false;
            {
                auto const* row = model.tab(target);
                eligible = row && row->window_id == m_logical_window_id && !row->pinned && !row->keep_awake;
            }
            if (eligible && active_id == target)
                active_will_close = true;
        }
        bool current_target_is_eligible = false;
        {
            auto const* current_target = model.tab(tab_id);
            current_target_is_eligible = current_target && current_target->window_id == m_logical_window_id && !current_target->pinned;
        }
        if (active_will_close && current_target_is_eligible) {
            if (auto survivor_index = m_tabs_container->index_of(tab_id); survivor_index.has_value())
                activate_tab(static_cast<int>(survivor_index.value()));
        }
        for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
            bool eligible = false;
            {
                auto const* row = model.tab(*it);
                eligible = row && row->window_id == m_logical_window_id && !row->pinned && !row->keep_awake;
            }
            if (!eligible)
                continue;
            if (auto target_index = m_tabs_container->index_of(*it); target_index.has_value())
                request_to_close_tab(static_cast<int>(target_index.value()));
        }
    }
}

Tab* BrowserWindow::tab_host_for_id(WebView::SessionTabId id) const
{
    auto* host = m_session->tab_host_registry().host(id);
    if (!host)
        return nullptr;
    auto* tab = static_cast<QtTabHost*>(host)->tab();
    if (!tab) {
        (void)m_session->tab_host_registry().invalidate(id);
        return nullptr;
    }
    return tab;
}

Optional<WebView::SessionTabId> BrowserWindow::tab_id_at_index(int index) const
{
    if (index < 0)
        return {};
    return m_tabs_container->id_at_index(static_cast<size_t>(index));
}

Tab* BrowserWindow::tab_at(int index) const
{
    auto id = tab_id_at_index(index);
    return id.has_value() ? tab_host_for_id(id.value()) : nullptr;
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
    return record ? record->title : String {};
}

bool BrowserWindow::logical_tab_is_pinned_at(int index) const
{
    auto id = tab_id_at_index(index);
    auto const* record = id.has_value() ? m_session->tab_model().tab(id.value()) : nullptr;
    return record && record->pinned;
}

Tab& BrowserWindow::materialize_tab(WebView::SessionTabId id, Optional<WebView::RestoredSessionTab> restored, Optional<WebView::CanonicalTraversable&> traversable)
{
    if (auto* existing = tab_host_for_id(id))
        return *existing;
    auto const* record = m_session->tab_model().tab(id);
    VERIFY(record && record->window_id == m_logical_window_id);
    auto record_url = record->url;

    auto begin = m_session->tab_host_registry().begin_load(id);
    VERIFY(!begin.is_error());
    auto begin_result = begin.release_value();
    if (begin_result.outcome == WebView::TabHostBeginLoadResult::Outcome::ExistingHost) {
        auto* existing = tab_host_for_id(id);
        VERIFY(existing);
        return *existing;
    }
    VERIFY(begin_result.ticket.has_value());

    auto* tab = new Tab(this, traversable);
    tab->set_logical_tab_id(id);
    if (!m_untracked_tab_ids.contains(id))
        tab->set_session_tab_id(id);
    tab->set_pinned(record->pinned);
    initialize_tab(tab);

    auto host = make<QtTabHost>(id, *tab, *m_tabs_container);
    auto completion = m_session->tab_host_registry().complete(begin_result.ticket.value(), AK::move(host));
    VERIFY(!completion.is_error());
    auto* registered_host = static_cast<QtTabHost*>(m_session->tab_host_registry().host(id));
    VERIFY(registered_host);
    if (auto attach = m_tabs_container->attach_live_host(id, *registered_host->page_widget(), *registered_host->toolbar_widget()); attach.is_error()) {
        dbgln("Unable to attach Qt tab host: {}", attach.error());
        (void)m_session->tab_host_registry().invalidate(id);
        VERIFY_NOT_REACHED();
    }

    if (restored.has_value()) {
        auto history = m_session->session_store->load_tab_history(id);
        if (!history.has_value() || tab->view().restore_session_history_from_snapshot(history.release_value()).is_error())
            tab->navigate(restored->url);
    } else if (!m_untracked_tab_ids.contains(id)) {
        auto history = m_session->session_store->load_tab_history(id);
        if (!history.has_value() || tab->view().restore_session_history_from_snapshot(history.release_value()).is_error()) {
            if (!record_url.serialize().is_empty())
                tab->navigate(record_url);
        }
    } else if (!record_url.serialize().is_empty()) {
        tab->navigate(record_url);
    }
    initialize_tab_buttons(tab);
    persist_tab_model_snapshot();
    return *tab;
}

void BrowserWindow::initialize_tab_view(Tab* tab)
{
    QObject::connect(&tab->view(), &WebContentView::urls_dropped, this, [this](auto& urls) {
        VERIFY(urls.size());
        m_current_tab->view().load_from_user_input(ak_url_from_qurl(urls[0]));

        for (qsizetype i = 1; i < urls.size(); ++i) {
            auto url = ak_url_from_qurl(urls[i]);
            if (WebView::is_url_handled_internally(url))
                new_tab_from_url(url, Web::HTML::ActivateTab::No, TabLocation::end());
            else
                m_current_tab->view().open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
        }
    });

    tab->view().on_new_web_view = [this, tab](auto activate_tab, Web::HTML::WebViewHints hints, WebView::CanonicalTraversable& traversable) {
        if (hints.popup) {
            auto cascaded_configuration = Application::the().configuration_for_new_window();
            WindowConfiguration configuration {
                .x = hints.screen_x.has_value() ? hints.screen_x : cascaded_configuration.x,
                .y = hints.screen_y.has_value() ? hints.screen_y : cascaded_configuration.y,
                .width = hints.width,
                .height = hints.height,
            };
            auto& window = Application::the().new_window({}, configuration, IsPopupWindow::Yes, m_is_private, tab, traversable);
            return window.current_tab()->view().handle();
        }
        auto& new_tab = create_new_tab(activate_tab, traversable);
        return new_tab.view().handle();
    };
}

void BrowserWindow::uninitialize_tab(Tab* tab)
{
    m_logical_id_by_tab.remove(tab);
    QObject::disconnect(tab, nullptr, this, nullptr);
    if (tab->is_loaded())
        QObject::disconnect(&tab->view(), nullptr, this, nullptr);
}

void BrowserWindow::adopt_tab(Tab& tab, int index)
{
    cancel_window_close_preflight();
    auto id = tab.logical_tab_id();
    auto target_index = constrain_insertion_index(index, tab.is_pinned());
    tab.set_window(*this);
    if (tab.is_loaded())
        tab.view().finish_window_move();
    auto moved_tab_id = tab.session_tab_id();
    initialize_tab(&tab);
    (void)m_session->tab_model().reorder(WebView::ModelItemId::tab(id), static_cast<size_t>(target_index));
    if (moved_tab_id.has_value() && m_session_window_id.has_value()) {
        m_session->session_store->tab_moved({ .tab_id = *moved_tab_id, .new_window_id = *m_session_window_id, .ordinal = target_index });
        sync_session_tab_order();
    } else if (moved_tab_id.has_value()) {
        m_session->session_store->tab_detached(*moved_tab_id);
        tab.clear_session_tab_id();
        m_untracked_tab_ids.set(id, true);
    }

    auto* toolbar = tab.toolbar_container();
    if (auto attached = m_tabs_container->attach_live_host(id, tab, *toolbar); attached.is_error())
        VERIFY_NOT_REACHED();
    auto const* record = m_session->tab_model().tab(id);
    if (record)
        MUST(m_session->tab_host_registry().rebind_to_current_window(id, record->generation));
    if (auto* host = static_cast<QtTabHost*>(m_session->tab_host_registry().host(id)))
        host->set_logical_tabs_widget(*m_tabs_container);

    if (tab.is_loaded()) {
        tab.view().set_device_pixel_ratio(m_screen_observer->device_pixel_ratio());
        tab.view().set_display_metadata(m_screen_observer->display_id(), m_screen_observer->refresh_rate());
    }

    set_current_tab(&tab);
}

void BrowserWindow::move_tab_to_window(int index, BrowserWindow& target_window, int target_index)
{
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

    cancel_window_close_preflight();

    auto id = tab_id_at_index(index);
    if (!id.has_value())
        return;
    auto* tab = tab_host_for_id(id.value());
    if (tab && tab->is_loaded())
        tab->view().prepare_for_window_move();
    if (tab)
        uninitialize_tab(tab);

    bool was_current = tab && m_current_tab == tab;
    auto detached = m_tabs_container->detach_live_host(id.value());
    if (was_current)
        set_current_tab(nullptr);
    auto moved = m_session->tab_model().move_items({ WebView::ModelItemId::tab(id.value()) }, target_window.m_logical_window_id, {}, static_cast<size_t>(max(target_index, 0)), true);
    if (moved.is_error()) {
        if (detached.has_value())
            MUST(m_tabs_container->attach_live_host(id.value(), *detached->page, *detached->toolbar));
        if (tab)
            initialize_tab(tab);
        if (was_current)
            set_current_tab(tab);
        return;
    }
    auto was_untracked = m_untracked_tab_ids.remove(id.value());
    if (was_untracked)
        target_window.m_untracked_tab_ids.set(id.value(), true);
    if (tab)
        target_window.adopt_tab(*tab, target_index);
    else {
        Optional<WebView::SessionTabId> persisted_id;
        if (!target_window.m_untracked_tab_ids.contains(id.value()))
            persisted_id = id.value();
        if (persisted_id.has_value() && target_window.m_session_window_id.has_value())
            m_session->session_store->tab_moved({ .tab_id = persisted_id.value(), .new_window_id = *target_window.m_session_window_id, .ordinal = target_index });
        else if (persisted_id.has_value()) {
            m_session->session_store->tab_detached(persisted_id.value());
            target_window.m_untracked_tab_ids.set(id.value(), true);
        }
    }
    sync_session_tab_order();
    target_window.sync_session_tab_order();
    persist_tab_model_snapshot();
    target_window.persist_tab_model_snapshot();

    if (was_current && tab_count() > 0)
        activate_tab(min(index, tab_count() - 1));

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

    auto& window = Application::the().new_window({}, configuration, IsPopupWindow::No, m_is_private, nullptr, {}, ShowWindow::No);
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
    for_each_tab([](Tab& tab) {
        tab.update_downloads_button();
    });
}

void BrowserWindow::set_current_tab(Tab* tab)
{
    if (tab == m_current_tab)
        return;

    // A restored tab loads only once it's selected.
    if (tab)
        tab->ensure_loaded();

    // What a tab's toolbar showed belongs to that tab, so it goes away with it however another tab is selected.
    if (m_current_tab) {
        m_current_tab->close_popovers();
        m_current_tab->view().set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
    }

    m_current_tab = tab;

    if (m_current_tab) {
        m_current_tab->clear_attention();
        m_current_tab->view().set_system_visibility_state(Web::HTML::VisibilityState::Visible);
        auto id = m_current_tab->logical_tab_id();
        m_tabs_container->set_current_tab(id);
        (void)m_session->tab_model().select_tab(id);
        (void)m_session->tab_model().activate_tab(id);
        persist_tab_model_snapshot();

        if (auto session_tab_id = m_current_tab->session_tab_id(); session_tab_id.has_value())
            m_session->session_store->active_tab_changed(*session_tab_id);
    } else {
        m_tabs_container->set_current_tab(0);
        (void)m_session->tab_model().restore_window_state(m_logical_window_id, {}, {});
    }

    WebView::Application::the().update_actions_for_active_web_view();
}

int BrowserWindow::current_tab_index() const
{
    auto current = m_tabs_container->current_tab_id();
    if (!current.has_value())
        return -1;
    auto index = m_tabs_container->index_of(current.value());
    return index.has_value() ? static_cast<int>(index.value()) : -1;
}

void BrowserWindow::activate_tab(int index)
{
    auto id = tab_id_at_index(index);
    if (!id.has_value())
        return;
    auto* tab = tab_host_for_id(id.value());
    if (!tab)
        tab = &materialize_tab(id.value());
    set_current_tab(tab);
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

bool BrowserWindow::definitely_close_tab(int index)
{
    return close_tab(index, WebView::SessionStore::KeepForReopening::Yes);
}

void BrowserWindow::close_tab_without_keeping_it(int index)
{
    (void)close_tab(index, WebView::SessionStore::KeepForReopening::No);
}

bool BrowserWindow::close_tab(int index, WebView::SessionStore::KeepForReopening keep_for_reopening)
{
    cancel_window_close_preflight();

    if (tab_count() == 1 && Application::the().file_downloader().has_active_downloads() && visible_browser_window_count() <= 1) {
        if (!Application::the().confirm_stop_active_downloads(this))
            return false;
    }

    auto id = tab_id_at_index(index);
    if (!id.has_value())
        return false;
    auto* tab = tab_host_for_id(id.value());
    Optional<WebView::SessionTabId> persisted_id;
    if (!m_untracked_tab_ids.contains(id.value()))
        persisted_id = id.value();
    bool was_current = tab && tab == m_current_tab;
    if (was_current)
        set_current_tab(nullptr);
    if (persisted_id.has_value()) {
        WebView::SessionStore::TabClosed closed {
            .tab_id = persisted_id.value(),
            .closed_at = UnixDateTime::now(),
            .keep_for_reopening = keep_for_reopening,
        };
        if (auto result = m_session->session_store->tab_closed(AK::move(closed)); result.is_error())
            dbgln("Unable to record the closed tab in the session store: {}", result.error());
    }
    auto closed = m_session->tab_model().close_snapshot({ id.value() });
    if (closed.is_error())
        dbgln("Unable to remove the logical tab record: {}", closed.error());
    persist_tab_model_snapshot();
    m_untracked_tab_ids.remove(id.value());
    Application::the().update_reopen_recently_closed_actions();

    if (was_current && tab_count() > 0)
        activate_tab(min(index, tab_count() - 1));

    if (tab_count() == 0)
        close();

    return true;
}

void BrowserWindow::move_tab(int old_index, int new_index)
{
    auto id = tab_id_at_index(old_index);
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
    auto index = tab_index(&tab);
    if (index < 0 || tab.is_pinned())
        return;
    tab.set_pinned(true);
    pinned_state_changed(tab);
    auto destination = clamp(pinned_index.value_or(pinned_tab_count() - 1), 0, pinned_tab_count() - 1);
    (void)m_session->tab_model().reorder(WebView::ModelItemId::tab(tab.logical_tab_id()), static_cast<size_t>(destination));
    sync_session_tab_order();
    persist_tab_model_snapshot();
}

void BrowserWindow::unpin_tab(Tab& tab)
{
    auto index = tab_index(&tab);
    if (index < 0 || !tab.is_pinned())
        return;

    tab.set_pinned(false);
    pinned_state_changed(tab);
    (void)m_session->tab_model().reorder(WebView::ModelItemId::tab(tab.logical_tab_id()), static_cast<size_t>(pinned_tab_count()));
    sync_session_tab_order();
    persist_tab_model_snapshot();
}

void BrowserWindow::pinned_state_changed(Tab& tab)
{
    if (auto result = m_session->tab_model().set_pinned(tab.logical_tab_id(), tab.is_pinned()); result.is_error())
        dbgln("Unable to update logical tab pin state: {}", result.error());
    if (auto session_tab_id = tab.session_tab_id(); session_tab_id.has_value()) {
        if (auto result = m_session->session_store->tab_pinned_changed(*session_tab_id, tab.is_pinned()); result.is_error())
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
    if (auto session_window_id = m_session->session_store->window_opened(); session_window_id.is_error()) {
        dbgln("Unable to register the new window with the session store: {}", session_window_id.error());
        statusBar()->showMessage("This window cannot be recovered after a crash", 10000);
        auto fallback_window_id = m_session->session_store->reserve_untracked_window_id();
        if (!fallback_window_id.is_error())
            m_logical_window_id = fallback_window_id.release_value();
    } else {
        m_session_window_id = session_window_id.value();
        m_logical_window_id = session_window_id.release_value();
    }
}

void BrowserWindow::sync_session_tab_order()
{
    if (!m_session_window_id.has_value())
        return;

    Vector<WebView::SessionTabId> tab_order;
    tab_order.ensure_capacity(tab_count());
    for (int i = 0; i < tab_count(); ++i) {
        auto logical_id = tab_id_at_index(i);
        if (logical_id.has_value() && !m_untracked_tab_ids.contains(logical_id.value()))
            tab_order.append(logical_id.value());
    }

    WebView::SessionStore::TabOrderChanged changed {
        .window_id = *m_session_window_id,
        .ordered_tabs = AK::move(tab_order),
    };
    m_session->session_store->tab_order_changed(AK::move(changed));
}

void BrowserWindow::open_file()
{
    m_current_tab->open_file();
}

void BrowserWindow::request_to_close_tab(int index)
{
    if (auto* tab = tab_at(index))
        tab->request_close();
    else
        (void)definitely_close_tab(index);
}

void BrowserWindow::request_to_close_current_tab()
{
    request_to_close_tab(current_tab_index());
}

int BrowserWindow::tab_index(Tab* tab)
{
    if (!tab)
        return -1;
    auto id = m_logical_id_by_tab.find(tab);
    if (id == m_logical_id_by_tab.end())
        return -1;
    auto index = m_tabs_container->index_of(id->value);
    return index.has_value() ? static_cast<int>(index.value()) : -1;
}

void BrowserWindow::update_window_title(QString const& title)
{
    char const* format = is_private() == WebView::IsPrivate::Yes
        ? "%1 - Ladybird (Private)"
        : "%1 - Ladybird";
    setWindowTitle(QString(format).arg(title));
}

void BrowserWindow::tab_title_changed(int index, QString const& title)
{
    if (auto* tab = tab_at(index))
        (void)m_session->tab_model().set_tab_metadata(tab->logical_tab_id(), ak_string_from_qstring(title), tab->url());
    persist_tab_model_snapshot();

    if (current_tab_index() == index)
        update_window_title(title);
}

void BrowserWindow::tab_favicon_changed(int index, QIcon const& icon)
{
    Q_UNUSED(index);
    Q_UNUSED(icon);
}

void BrowserWindow::update_chrome_style()
{
    menuBar()->setStyleSheet(ChromeStyle::menu_bar_style_sheet(Theme::chrome_palette(*this)));
}

void BrowserWindow::initialize_tab_buttons(Tab* tab)
{
    Q_UNUSED(tab);
}

void BrowserWindow::update_tab_button_icons()
{
    m_tabs_container->update();
}

void BrowserWindow::create_menu_bar_window_controls()
{
    if constexpr (!use_native_macos_window_controls()) {
        auto window_control_buttons = create_window_control_buttons(*menuBar(), "LadybirdMenuBarWindowControls", { 16, 16 }, { 40, 30 });
        m_menu_bar_window_controls = window_control_buttons.container;
        m_menu_bar_minimize_window_button = window_control_buttons.minimize;
        m_menu_bar_maximize_window_button = window_control_buttons.maximize;
        m_menu_bar_close_window_button = window_control_buttons.close;
        menuBar()->setCornerWidget(m_menu_bar_window_controls, Qt::TopRightCorner);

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

void BrowserWindow::update_menu_bar_visibility()
{
    auto show_menu_bar = show_menu_bar_option_available() && Application::settings().appearance().show_menu_bar;
    menuBar()->setVisible(show_menu_bar);

    if (m_menu_bar_window_controls)
        m_menu_bar_window_controls->setVisible(show_menu_bar && uses_client_side_decorations());
    if (m_tab_chrome_window_controls) {
        m_tab_chrome_window_controls->setVisible(!show_menu_bar && !isFullScreen());
        update_tab_chrome_window_control_icons();
    }
    for_each_tab([&](Tab& tab) { tab.set_toolbar_window_controls_visible(!show_menu_bar && has_chrome_in_titlebar()); });
}

void BrowserWindow::update_menu_bar_window_control_icons()
{
    if (!m_menu_bar_minimize_window_button || !m_menu_bar_maximize_window_button || !m_menu_bar_close_window_button)
        return;

    auto is_maximized = this->isMaximized();
    m_menu_bar_minimize_window_button->setIcon(create_chrome_icon(ChromeIcon::WindowMinimize, Theme::chrome_palette(*this)));
    m_menu_bar_maximize_window_button->setIcon(create_chrome_icon(is_maximized ? ChromeIcon::WindowRestore : ChromeIcon::WindowMaximize, Theme::chrome_palette(*this)));
    m_menu_bar_maximize_window_button->setToolTip(is_maximized ? "Restore" : "Maximize");
    m_menu_bar_close_window_button->setIcon(create_chrome_icon(ChromeIcon::WindowClose, Theme::chrome_palette(*this)));
    update_tab_chrome_window_control_icons();
}

void BrowserWindow::update_tab_chrome_window_control_icons()
{
    if (!m_tab_chrome_minimize_button || !m_tab_chrome_maximize_button || !m_tab_chrome_close_button)
        return;
    auto is_maximized = this->isMaximized();
    m_tab_chrome_minimize_button->setIcon(create_chrome_icon(ChromeIcon::WindowMinimize, Theme::chrome_palette(*this)));
    m_tab_chrome_maximize_button->setIcon(create_chrome_icon(is_maximized ? ChromeIcon::WindowRestore : ChromeIcon::WindowMaximize, Theme::chrome_palette(*this)));
    m_tab_chrome_maximize_button->setToolTip(is_maximized ? "Restore" : "Maximize");
    m_tab_chrome_close_button->setIcon(create_chrome_icon(ChromeIcon::WindowClose, Theme::chrome_palette(*this)));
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

        setWindowFlag(Qt::FramelessWindowHint, should_be_frameless);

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
    update_menu_bar_window_control_icons();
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
}

void BrowserWindow::tab_audibility_changed(int index, Audio::Audibility)
{
    if (index < 0)
        return;
    if (auto* tab = tab_at(index))
        update_tab_audio_button(*tab);
}

// The tab is shown playing audio, muted or not, while the AudioServer recently heard it. A muted tab keeps its button,
// as that is the only way to unmute it.
void BrowserWindow::update_tab_audio_button(Tab& tab)
{
    Q_UNUSED(tab);
}

void BrowserWindow::show_all_tabs()
{
    if (!m_all_tabs_popover) {
        m_all_tabs_popover = new AllTabsPopover(this);
        m_all_tabs_popover->update_chrome_style(palette());
        m_all_tabs_popover->on_tab_activated = [this](size_t index) {
            if (index >= m_all_tabs_tab_ids.size())
                return;
            auto tab_index = m_tabs_container->index_of(m_all_tabs_tab_ids[index]);
            if (tab_index.has_value())
                activate_tab(static_cast<int>(tab_index.value()));
        };
        m_all_tabs_popover->on_recently_closed_activated = [this](size_t index) {
            if (index < m_recently_closed_unit_ids.size())
                Application::the().reopen_recently_closed_tab(this, m_recently_closed_unit_ids[index]);
        };
    }

    m_all_tabs_tab_ids.clear();
    Vector<AllTabsPopover::Entry> entries;
    entries.ensure_capacity(tab_count());
    auto current = m_tabs_container->current_tab_id();
    for (int index = 0; index < tab_count(); ++index) {
        auto id = tab_id_at_index(index);
        if (!id.has_value())
            continue;
        auto const* record = m_session->tab_model().tab(id.value());
        if (!record)
            continue;
        m_all_tabs_tab_ids.append(id.value());
        auto title = qstring_from_ak_string(record->title);
        auto detail = record->url.host().has_value() ? qstring_from_ak_string(record->url.serialized_host()) : QString {};
        QIcon icon;
        if (auto* tab = tab_host_for_id(id.value()))
            icon = tab->favicon();
        entries.append({ .icon = icon, .title = title, .detail = detail, .is_current = current.has_value() && current.value() == id.value() });
    }
    m_all_tabs_popover->set_tabs(AK::move(entries));

    m_recently_closed_unit_ids.clear();
    Vector<AllTabsPopover::Entry> recently_closed;
    auto closed_units = m_session->session_store->recently_closed_units(12);
    recently_closed.ensure_capacity(closed_units.size());
    for (auto const& unit : closed_units) {
        auto history_entry = m_session->history_store->entry_for_url(unit.active_url);
        auto title = history_entry.has_value() && history_entry->title.has_value() && !history_entry->title->is_empty()
            ? qstring_from_ak_string(*history_entry->title)
            : qstring_from_ak_string(unit.active_url.serialize());
        if (unit.was_window)
            title = unit.tab_count == 1 ? QStringLiteral("Window with 1 tab") : qformatted("Window with {} tabs", unit.tab_count);
        recently_closed.append({ .icon = {}, .title = title, .detail = {}, .is_current = false });
        m_recently_closed_unit_ids.append(unit.id);
    }
    m_all_tabs_popover->set_recently_closed(AK::move(recently_closed));
    move_popover_below(*m_all_tabs_popover, *m_show_all_tabs_button, PopoverAlignment::Trailing);
    m_all_tabs_popover->show();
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
    if (tab_count() <= 1)
        return;

    auto next_index = current_tab_index() + 1;
    if (next_index >= tab_count())
        next_index = 0;
    activate_tab(next_index);
}

void BrowserWindow::open_previous_tab()
{
    if (tab_count() <= 1)
        return;

    auto next_index = current_tab_index() - 1;
    if (next_index < 0)
        next_index = tab_count() - 1;
    activate_tab(next_index);
}

void BrowserWindow::show_find_in_page()
{
    if (!m_current_tab)
        return;

    m_current_tab->show_find_in_page();
}

void BrowserWindow::set_window_rect(Optional<Web::DevicePixels> x, Optional<Web::DevicePixels> y, Optional<Web::DevicePixels> width, Optional<Web::DevicePixels> height)
{
    x = x.value_or(0);
    y = y.value_or(0);
    if (!width.has_value() || width.value() == 0)
        width = 800;
    if (!height.has_value() || height.value() == 0)
        height = 600;

    setGeometry(x.value().value(), y.value().value(), width.value().value(), height.value().value());
}

void BrowserWindow::enter_fullscreen()
{
    m_tabs_container->tab_strip().hide();
    m_new_tab_button->hide();
    m_ladybird_button->hide();
    m_show_all_tabs_button->hide();

    m_restore_to_maximized = isMaximized();
    showFullScreen();

    for_each_tab([](Tab& tab) {
        tab.update_bookmarks_bar_visibility();
    });
}

void BrowserWindow::exit_fullscreen()
{
    if (!current_tab())
        return;

    m_tabs_container->tab_strip().show();
    m_new_tab_button->show();
    m_ladybird_button->show();
    m_show_all_tabs_button->show();

    if (m_restore_to_maximized)
        showMaximized();
    else
        showNormal();

    for_each_tab([](Tab& tab) {
        tab.update_bookmarks_bar_visibility();
    });

    // A crash report that came in while the toolbar was hidden can be offered now, even on a tab other than the one
    // that was current back then.
    QTimer::singleShot(0, this, [] {
        Application::the().crash_report_notifier().show_pending();
    });
}

bool BrowserWindow::event(QEvent* event)
{
#if defined(AK_OS_MACOS)
    // NB: Qt sends the show event before the native window appears, so it never shows with its controls unmoved.
    if (event->type() == QEvent::Show) {
        hide_appkit_window_title(*this);
        offset_appkit_window_controls(*this, NATIVE_WINDOW_CONTROL_X_OFFSET, NATIVE_WINDOW_CONTROL_Y_OFFSET);
    }
    // NB: Qt sends this right after it sets the native title, which also puts the controls back in their default place.
    if (event->type() == QEvent::WindowTitleChange)
        reapply_appkit_window_control_offsets(*this);
    if (event->type() == QEvent::PlatformSurface) {
        auto* platform_surface_event = static_cast<QPlatformSurfaceEvent*>(event);
        if (platform_surface_event->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated) {
            QTimer::singleShot(0, this, [this] {
                hide_appkit_window_title(*this);
                offset_appkit_window_controls(*this, NATIVE_WINDOW_CONTROL_X_OFFSET, NATIVE_WINDOW_CONTROL_Y_OFFSET);
            });
        }
    }
#endif

    if (event->type() == QEvent::WindowActivate) {
        Application::the().set_active_window(*this);
        WebView::Application::the().update_actions_for_active_web_view();
        // A quit raises and closes windows in its own order, so the restore order keeps how they were used before it.
        if (!Application::the().is_quit_in_progress())
            report_activation_to_session_store();
        QTimer::singleShot(0, this, [this] {
            refresh_resize_cursor_at_current_position(true);
            Application::the().crash_report_notifier().show_pending();
        });
        QTimer::singleShot(50, this, [this] {
            refresh_resize_cursor_at_current_position(true);
        });
    } else if (event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide) {
        clear_resize_cursor();
    }

    return QMainWindow::event(event);
}

bool BrowserWindow::eventFilter(QObject* object, QEvent* event)
{
    if (auto* native_window = as_if<QWindow>(object)) {
        if (filter_native_window_event(*native_window, *event))
            return true;
        return QMainWindow::eventFilter(object, event);
    }

    auto* widget = as_if<QWidget>(object);
    if (!widget || widget->window() != this)
        return QMainWindow::eventFilter(object, event);
    if (!has_chrome_in_titlebar())
        return QMainWindow::eventFilter(object, event);

    if (event->type() == QEvent::ContextMenu) {
        auto* context_menu_event = static_cast<QContextMenuEvent*>(event);
        auto position = context_menu_event->pos();
        auto is_empty_menu_bar_area = widget == menuBar() && menuBar()->actionAt(position) == nullptr;
        if (!is_empty_window_drag_region(*widget, position) && !is_empty_menu_bar_area)
            return QMainWindow::eventFilter(object, event);

        show_window_context_menu(context_menu_event->globalPos());
        return true;
    }

    auto const is_button = qobject_cast<QAbstractButton*>(object) != nullptr;

    if (is_button && (event->type() == QEvent::Enter || event->type() == QEvent::MouseMove || event->type() == QEvent::Leave)) {
        clear_resize_cursor();
    } else if (event->type() == QEvent::Enter) {
        update_resize_cursor(mapFromGlobal(QCursor::pos()));
    } else if (event->type() == QEvent::MouseMove) {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        update_resize_cursor(widget->mapTo(this, mouse_event->position().toPoint()));
    } else if (event->type() == QEvent::Leave) {
        auto position = mapFromGlobal(QCursor::pos());
        if (rect().contains(position))
            update_resize_cursor(position);
        else
            clear_resize_cursor();
    } else if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonDblClick) {
        return QMainWindow::eventFilter(object, event);
    }

    if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonDblClick)
        return QMainWindow::eventFilter(object, event);

    if (is_button)
        return QMainWindow::eventFilter(object, event);

    auto* mouse_event = static_cast<QMouseEvent*>(event);
    if (mouse_event->button() != Qt::LeftButton)
        return QMainWindow::eventFilter(object, event);

    auto position = widget->mapTo(this, mouse_event->position().toPoint());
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
            toggle_window_maximized();
            return true;
        }

        if (start_window_move())
            return true;
    }

    if (isFullScreen() || widget != menuBar() || menuBar()->actionAt(mouse_event->position().toPoint()) != nullptr)
        return QMainWindow::eventFilter(object, event);

    if (event->type() == QEvent::MouseButtonDblClick) {
        toggle_window_maximized();
        return true;
    }

    if (start_window_move())
        return true;

    return QMainWindow::eventFilter(object, event);
}

bool BrowserWindow::filter_native_window_event(QWindow& window, QEvent& event)
{
    if (!uses_client_side_decorations())
        return false;

    auto* window_handle = windowHandle();
    if (!window_handle)
        return false;

    bool window_is_embedded_in_this_window = false;
    for (auto const* ancestor = window.parent(); ancestor; ancestor = ancestor->parent()) {
        if (ancestor == window_handle) {
            window_is_embedded_in_this_window = true;
            break;
        }
    }
    if (!window_is_embedded_in_this_window)
        return false;

    switch (event.type()) {
    case QEvent::Enter:
        update_resize_cursor(mapFromGlobal(QCursor::pos()));
        return false;
    case QEvent::MouseMove:
        update_resize_cursor(mapFromGlobal(static_cast<QMouseEvent const&>(event).globalPosition().toPoint()));
        return false;
    case QEvent::Leave: {
        auto position = mapFromGlobal(QCursor::pos());
        if (rect().contains(position))
            update_resize_cursor(position);
        else
            clear_resize_cursor();
        return false;
    }
    case QEvent::MouseButtonPress: {
        auto const& mouse_event = static_cast<QMouseEvent const&>(event);
        if (mouse_event.button() != Qt::LeftButton || isMaximized() || isFullScreen())
            return false;

        auto edges = resize_edges_for_position(mapFromGlobal(mouse_event.globalPosition().toPoint()));
        if (edges == Qt::Edges {})
            return false;

        return window_handle->startSystemResize(edges);
    }
    default:
        return false;
    }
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
    if (!uses_client_side_decorations() || isMaximized() || isFullScreen() || !rect().contains(position)) {
        clear_resize_cursor();
        return;
    }

    auto cursor_shape = resize_cursor_for_edges(resize_edges_for_position(position));
    if (!cursor_shape.has_value()) {
        clear_resize_cursor();
        return;
    }

    if (m_resize_cursor_active)
        QApplication::changeOverrideCursor(*cursor_shape);
    else {
        QApplication::setOverrideCursor(*cursor_shape);
        m_resize_cursor_active = true;
    }
}

void BrowserWindow::refresh_resize_cursor_at_current_position(bool force_reapply)
{
    auto position = mapFromGlobal(QCursor::pos());
    auto* child = childAt(position);
    for (auto* object = child; object; object = qobject_cast<QWidget*>(object->parent())) {
        if (qobject_cast<QAbstractButton*>(object)) {
            clear_resize_cursor();
            return;
        }
    }

    if (force_reapply && m_resize_cursor_active) {
        QApplication::restoreOverrideCursor();
        m_resize_cursor_active = false;
    }

    update_resize_cursor(position);
}

void BrowserWindow::clear_resize_cursor()
{
    if (!m_resize_cursor_active)
        return;

    QApplication::restoreOverrideCursor();
    m_resize_cursor_active = false;
}

void BrowserWindow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);

    for_each_tab([&](auto& tab) {
        tab.view().set_window_size({ width(), height() });
    });

    report_session_window_geometry();
}

void BrowserWindow::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::PaletteChange) {
        update_chrome_style();
        update_menu_bar_window_control_icons();
        update_tab_button_icons();
    } else if (event->type() == QEvent::WindowStateChange) {
        update_menu_bar_window_control_icons();
        update_tab_button_icons();
        update_window_border();
        report_session_window_geometry();

        QWindowStateChangeEvent* stateChangeEvent = static_cast<QWindowStateChangeEvent*>(event);
        bool was_fullscreen = stateChangeEvent->oldState() & Qt::WindowFullScreen;
        bool is_fullscreen = windowState() & Qt::WindowFullScreen;

        if (is_fullscreen && !was_fullscreen) {
            m_fullscreen_mode->entered_fullscreen();
            if (m_fullscreen_mode->is_api_fullscreen())
                view().set_is_fullscreen(Web::ViewportIsFullscreen::Yes);
        } else if (!is_fullscreen && was_fullscreen) {
            view().set_is_fullscreen(Web::ViewportIsFullscreen::No);
        }
    }
    QWidget::changeEvent(event);
}

void BrowserWindow::appearance_changed()
{
    SystemAppearance::the().apply_interface_theme(WebView::Application::settings().appearance().interface_theme);
    update_menu_bar_visibility();

    for_each_tab([](Tab& tab) {
        tab.update_bookmarks_bar_visibility();
        tab.view().update_palette();
    });
}

void BrowserWindow::config_variable_changed(WebView::ConfigVariableID variable)
{
    if (variable == WebView::ConfigVariableID::UseClientSideWindowDecorations)
        update_window_decoration_state();
}

bool BrowserWindow::should_draw_window_border() const
{
    return windowFlags().testFlag(Qt::FramelessWindowHint) && !isFullScreen() && !isMaximized();
}

void BrowserWindow::update_window_border()
{
    auto border_width = should_draw_window_border() ? 1 : 0;
    setContentsMargins(border_width, border_width, border_width, border_width);
    update();
}

void BrowserWindow::paintEvent(QPaintEvent* event)
{
    QMainWindow::paintEvent(event);

    if (!should_draw_window_border())
        return;

    QPainter painter(this);
    auto color = ChromeStyle::chrome_window_outline(Theme::chrome_palette(*this));
    auto frame = rect();
    painter.fillRect(QRect(frame.left(), frame.top(), frame.width(), 1), color);
    painter.fillRect(QRect(frame.left(), frame.bottom(), frame.width(), 1), color);
    painter.fillRect(QRect(frame.left(), frame.top(), 1, frame.height()), color);
    painter.fillRect(QRect(frame.right(), frame.top(), 1, frame.height()), color);
}

void BrowserWindow::moveEvent(QMoveEvent* event)
{
    QWidget::moveEvent(event);

    for_each_tab([&](auto& tab) {
        tab.view().set_window_position({ x(), y() });
    });

    report_session_window_geometry();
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
    if (!m_window_close_approved) {
        if (m_window_close_coordinator.is_running()) {
            event->ignore();
            return;
        }

        if (Application::the().file_downloader().has_active_downloads()) {
            if (visible_browser_window_count() <= 1) {
                if (!Application::the().confirm_stop_active_downloads(this)) {
                    event->ignore();
                    return;
                }
            }
        }

        begin_window_close_preflight();
        event->ignore();
        return;
    }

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
            WebView::Application::settings().set_window_settings({
                .position = Gfx::IntPoint { pos().x(), pos().y() },
                .size = Gfx::IntSize { width(), height() },
                .maximized = isMaximized(),
            });
        }
    }

    QObject::deleteLater();

    QMainWindow::closeEvent(event);

    if (event->isAccepted() && m_session_window_id.has_value()) {
        WebView::SessionStore::WindowClosing closing {
            .window_id = *m_session_window_id,
            .active_tab_index = active_tab_index,
            .closed_at = UnixDateTime::now(),
        };
        if (auto result = m_session->session_store->window_closing(AK::move(closing)); result.is_error())
            dbgln("Unable to record the closing window in the session store: {}", result.error());
        Application::the().update_reopen_recently_closed_actions();
    }
    if (event->isAccepted()) {
        set_current_tab(nullptr);
        Vector<WebView::SessionTabId> ids;
        ids.ensure_capacity(tab_count());
        for (int index = 0; index < tab_count(); ++index) {
            if (auto id = tab_id_at_index(index); id.has_value())
                ids.append(id.value());
        }
        if (!ids.is_empty())
            (void)m_session->tab_model().close_snapshot(ids);
    }
}

void BrowserWindow::request_close_preflight(Function<void(bool approved)> on_complete)
{
    if (m_window_close_approved) {
        on_complete(true);
        return;
    }

    // A close the user already started on this window gives way to the caller's check, which asks every page again.
    if (m_window_close_coordinator.is_running())
        cancel_window_close_preflight();

    begin_window_close_preflight(AK::move(on_complete));
}

void BrowserWindow::raise_for_close_prompt()
{
    // Only an application-wide check carries a completion; a close the user started on this window is already in front.
    if (!m_window_close_coordinator.is_running() || !m_window_close_preflight_on_complete)
        return;

    // A page's beforeunload prompt shows inside this window, which may sit behind other windows or in the Dock while a
    // close check asks it, so the window comes to the front first, where the user can see the prompt.
    if (isMinimized())
        setWindowState(windowState() & ~Qt::WindowMinimized);
    raise();
    activateWindow();
}

void BrowserWindow::report_activation_to_session_store()
{
    if (m_session_window_id.has_value())
        m_session->session_store->window_activated(*m_session_window_id);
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
    WebView::SessionWindowGeometry window_geometry {
        .x = rect.x(),
        .y = rect.y(),
        .width = rect.width(),
        .height = rect.height(),
        .maximized = isMaximized(),
    };
    m_session->session_store->window_geometry_changed(*m_session_window_id, window_geometry);
}

void BrowserWindow::begin_window_close_preflight(Function<void(bool approved)> on_complete)
{
    m_window_close_active_tab_index = static_cast<i64>(max(current_tab_index(), 0));
    m_window_close_original_active_tab = m_current_tab;
    m_window_close_current_preflight_tab = nullptr;
    m_window_close_approved_tabs.clear();

    Vector<QPointer<Tab>> tabs;
    if (m_current_tab)
        tabs.append(m_current_tab);
    for_each_tab([&](auto& tab) {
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

            activate_tab(index);
            m_window_close_current_preflight_tab = tab;
            auto weak_this = QPointer<BrowserWindow>(this);
            tab->request_window_close_preflight([weak_this, tab, on_complete = AK::move(on_complete)](bool approved) mutable {
                if (!weak_this) {
                    on_complete(approved);
                    return;
                }
                if (weak_this->m_window_close_current_preflight_tab == tab)
                    weak_this->m_window_close_current_preflight_tab = nullptr;
                if (approved && tab && !weak_this->m_window_close_approved_tabs.contains([&](auto const& approved_tab) { return approved_tab == tab; }))
                    weak_this->m_window_close_approved_tabs.append(tab);
                on_complete(approved);
            });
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
                if (weak_this && weak_this->m_window_close_approved)
                    weak_this->close();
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
    m_window_close_active_tab_index.clear();
    m_window_close_original_active_tab = nullptr;
    m_window_close_current_preflight_tab = nullptr;
    m_window_close_approved_tabs.clear();
    for_each_tab([](auto& tab) {
        tab.cancel_window_close_preflight();
    });
}

void BrowserWindow::on_tab_load_start(Tab& tab)
{
    if (!m_window_close_coordinator.is_running() && !m_window_close_approved)
        return;

    if (m_window_close_current_preflight_tab == &tab || m_window_close_approved_tabs.contains([&](auto const& approved_tab) { return approved_tab == &tab; }))
        cancel_window_close_preflight();
}

}
