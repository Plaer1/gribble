/*
 * Copyright (c) 2022, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022, Matthew Costa <ucosty@gmail.com>
 * Copyright (c) 2024, Jamie Mansfield <jmansfield@cadixdev.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Debug.h>
#include <AK/Math.h>
#include <AK/kmalloc.h>
#include <LibCore/BrowserVersion.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Promise.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWakeLock/DisplaySleepInhibitor.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/Interaction/BrowserCommandCatalog.h>
#include <LibWebView/Application.h>
#include <LibWebView/PageTranslation.h>
#include <LibWebView/URL.h>
#include <LibWebView/Utilities.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/TorrentPicker.h>
#include <UI/Qt/BookmarkPopover.h>
#include <UI/Qt/Bookmarks.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/BrowserCommandDispatcher.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/ContextMenus.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/LadybirdButton.h>
#if defined(AK_OS_MACOS)
#    include <UI/Qt/MacWindow.h>
#    include <CoreGraphics/CGEventSource.h>
#endif
#include <UI/Qt/Menu.h>
#include <UI/Qt/Motion.h>
#include <UI/Qt/PageDialogs.h>
#include <UI/Qt/PagePrompts.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/SiteCustomizationsPopover.h>
#include <UI/Qt/ContentBlockingPopover.h>
#include <UI/Qt/SiteCustomizationsButton.h>
#include <UI/Qt/ForceDarkPopover.h>
#include <UI/Qt/SiteSettingsPopover.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SuggestionProvider.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Theme.h>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDynamicPropertyChangeEvent>
#include <QFont>
#include <QFontMetrics>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QResizeEvent>
#include <QStatusBar>
#include <QStyleOptionToolButton>
#include <QStylePainter>
#include <QTimeEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <QUrl>
#include <QUrlQuery>
#include <QVariantAnimation>

namespace Ladybird {

static constexpr int HOVER_TEXT_CORNER_RADIUS = 4;
static constexpr int HOVER_TEXT_VERTICAL_PADDING = 2 + 1;
// How far the zoom HUD sits from the page's bottom-right corner.
static constexpr int ZOOM_HUD_INSET = 16;

static bool radial_shortcut_url_is_allowed(URL::URL const& url)
{
    if (!url.scheme().is_one_of("http"sv, "https"sv, "about"sv) || !url.username().is_empty() || !url.password().is_empty())
        return false;
    if (url.scheme().is_one_of("http"sv, "https"sv))
        return url.host().has_value() && !url.host()->is_empty_host();
    return true;
}

static GestureRecognizer::Configuration runtime_gesture_configuration()
{
    auto configuration = Application::settings().gesture_settings();
    auto mode = Application::settings().mouse_settings().mode;
    if (mode != Web::Interaction::MouseInteractionMode::Gestures && mode != Web::Interaction::MouseInteractionMode::Combined)
        configuration.enabled = false;
    configuration.bindings.remove_all_matching([](auto const& binding) {
        return !Web::Interaction::browser_command_by_id(binding.command).has_value();
    });
    return configuration;
}

class ToolbarButton : public QToolButton {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit ToolbarButton(QWidget* parent)
        : QToolButton(parent)
    {
        QObject::connect(&m_icon_motion_animation, &QVariantAnimation::valueChanged, this, [this] { update(); });
        QObject::connect(&m_icon_motion_animation, &QVariantAnimation::finished, this, [this] { update(); });
    }

    Function<void()> on_middle_click;

    // A click or a change of state moves the icon a little: back and forward nudge their way, and the downloads arrow
    // drops into place as the button appears and bobs once as a download finishes.
    enum class IconMotion : u8 {
        NudgeLeft,
        NudgeRight,
        DropIn,
        Bob,
    };

    void play_icon_motion(IconMotion motion)
    {
        if (SystemAppearance::prefers_reduced_motion())
            return;
        m_icon_motion = motion;
        // NB: A click can disable its button, as going back to the first page does with the back button. The motion
        //     plays out as the button looked when it started.
        m_icon_motion_is_hovered = underMouse();
        m_icon_motion_animation.stop();
        m_icon_motion_animation.setStartValue(0.0);
        m_icon_motion_animation.setEndValue(1.0);
        switch (motion) {
        case IconMotion::NudgeLeft:
        case IconMotion::NudgeRight:
            m_icon_motion_animation.setDuration(NUDGE_DURATION_MS);
            break;
        case IconMotion::DropIn:
            m_icon_motion_animation.setDuration(DROP_IN_DURATION_MS);
            break;
        case IconMotion::Bob:
            m_icon_motion_animation.setDuration(BOB_DURATION_MS);
            break;
        }
        m_icon_motion_animation.start();
    }

protected:
    QRect icon_rect() const
    {
        return QRect(QPoint((width() - iconSize().width()) / 2, (height() - iconSize().height()) / 2), iconSize());
    }

    QIcon::Mode icon_mode() const
    {
        return isEnabled() ? (underMouse() ? QIcon::Active : QIcon::Normal) : QIcon::Disabled;
    }

    virtual void paintEvent(QPaintEvent*) override
    {
        if (m_icon_motion_animation.state() == QAbstractAnimation::Running) {
            QPainter painter(this);
            if (isEnabled()) {
                ChromeStyle::paint_control_frame(painter, *this);
            } else if (m_icon_motion_is_hovered && underMouse()) {
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setPen(Qt::NoPen);
                painter.setBrush(Theme::chrome(palette()).hover);
                painter.drawRoundedRect(QRectF(rect()), ChromeStyle::CONTROL_FRAME_RADIUS, ChromeStyle::CONTROL_FRAME_RADIUS);
                painter.setRenderHint(QPainter::Antialiasing, false);
            }
            auto mode = isEnabled() ? icon_mode() : (m_icon_motion_is_hovered && underMouse() ? QIcon::Active : QIcon::Normal);
            auto progress = m_icon_motion_animation.currentValue().toReal();
            switch (m_icon_motion) {
            case IconMotion::NudgeLeft:
                painter.translate(-NUDGE_DISTANCE * Motion::there_and_back(progress, NUDGE_PEAK_AT), 0);
                break;
            case IconMotion::NudgeRight:
                painter.translate(NUDGE_DISTANCE * Motion::there_and_back(progress, NUDGE_PEAK_AT), 0);
                break;
            case IconMotion::DropIn: {
                auto eased = Motion::enter_easing().valueForProgress(progress);
                painter.translate(0, -DROP_IN_DISTANCE * (1 - eased));
                painter.setOpacity(eased);
                break;
            }
            case IconMotion::Bob:
                painter.translate(0, BOB_DISTANCE * Motion::there_and_back(progress, BOB_PEAK_AT));
                break;
            }
            icon().paint(&painter, icon_rect(), Qt::AlignCenter, mode);
            return;
        }

        QStyleOptionToolButton option;
        initStyleOption(&option);

        QStylePainter painter(this);
        ChromeStyle::paint_control_frame(painter, *this);

        painter.drawComplexControl(QStyle::CC_ToolButton, option);
    }

    virtual void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::MiddleButton && on_middle_click)
            event->accept();
        else
            QToolButton::mousePressEvent(event);
    }

    virtual void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::MiddleButton && on_middle_click) {
            if (rect().contains(event->position().toPoint()))
                on_middle_click();
            event->accept();
        } else {
            QToolButton::mouseReleaseEvent(event);
        }
    }

private:
    static constexpr int NUDGE_DURATION_MS = 180;
    static constexpr qreal NUDGE_DISTANCE = 2;
    static constexpr qreal NUDGE_PEAK_AT = 0.4;
    static constexpr int DROP_IN_DURATION_MS = 220;
    static constexpr qreal DROP_IN_DISTANCE = 4;
    static constexpr int BOB_DURATION_MS = 260;
    static constexpr qreal BOB_DISTANCE = 2;
    static constexpr qreal BOB_PEAK_AT = 0.45;

    IconMotion m_icon_motion { IconMotion::NudgeLeft };
    bool m_icon_motion_is_hovered { false };
    QVariantAnimation m_icon_motion_animation;
};

static constexpr int PRIVATE_SESSION_POPOVER_WIDTH = 320;
// How long a tab that was not loaded keeps its favicon shrunk while it waits for its first load to start.
static constexpr int LOAD_START_WAIT_FOR_SHRUNK_FAVICON_MS = 1000;

// A small pill at the page's bottom-right corner that says the zoom level for a moment, like a volume HUD.
// The page's zoom, with buttons to change it and a way back to the default.
class ZoomPopover final : public Popover {
public:
    AK_ALLOC_WITH_KMALLOC;

    ZoomPopover(QWidget* parent, QAction& zoom_level)
        : Popover(parent)
    {
        setAccessibleName(QObject::tr("Page zoom"));
        card().setObjectName("LadybirdZoomPopover");
        card().setFixedWidth(148);

        auto* layout = new QVBoxLayout(&card());
        layout->setContentsMargins(10, 10, 10, 8);
        layout->setSpacing(4);

        auto* controls = new QHBoxLayout;
        controls->setSpacing(6);
        auto make_button = [&](ChromeIcon icon, QString const& name, auto callback) {
            auto* button = new QPushButton(&card());
            button->setObjectName("LadybirdZoomButton");
            button->setIcon(create_chrome_icon(icon, Theme::panel().body));
            button->setIconSize({ 16, 16 });
            button->setFixedSize(26, 24);
            button->setAccessibleName(name);
            button->setToolTip(name);
            QObject::connect(button, &QPushButton::clicked, this, [this, callback] {
                callback(*this);
            });
            return button;
        };
        controls->addWidget(make_button(ChromeIcon::ZoomOut, QObject::tr("Zoom out"), [](ZoomPopover& popover) { if (popover.on_zoom_out) popover.on_zoom_out(); }));

        auto* level = new QLabel(&card());
        level->setObjectName("LadybirdZoomLevel");
        level->setAlignment(Qt::AlignCenter);
        controls->addWidget(level, 1);
        auto update_level = [&zoom_level, level]() {
            level->setText(zoom_level.isVisible() && !zoom_level.text().isEmpty() ? zoom_level.text() : QStringLiteral("100%"));
        };
        QObject::connect(&zoom_level, &QAction::changed, level, update_level);
        update_level();

        controls->addWidget(make_button(ChromeIcon::NewTab, QObject::tr("Zoom in"), [](ZoomPopover& popover) { if (popover.on_zoom_in) popover.on_zoom_in(); }));
        layout->addLayout(controls);

        auto* footer = new QHBoxLayout;
        footer->addStretch(1);
        auto* reset = new QPushButton(QObject::tr("Reset"), &card());
        reset->setObjectName("LadybirdPopoverLink");
        reset->setCursor(Qt::PointingHandCursor);
        QObject::connect(reset, &QPushButton::clicked, this, [this] {
            if (on_reset)
                on_reset();
        });
        footer->addWidget(reset);
        footer->addStretch(1);
        layout->addLayout(footer);
    }

    Function<void()> on_zoom_in;
    Function<void()> on_zoom_out;
    Function<void()> on_reset;
};

class ZoomHud final : public QLabel {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit ZoomHud(QWidget* parent)
        : QLabel(parent, Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint | Qt::WindowTransparentForInput)
    {
        setAttribute(Qt::WA_ShowWithoutActivating);
        setContentsMargins(10, 5, 10, 5);

        m_opacity = new QGraphicsOpacityEffect(this);
        setGraphicsEffect(m_opacity);
        m_fade = new QVariantAnimation(this);
        m_fade->setDuration(Motion::FAST);
        connect(m_fade, &QVariantAnimation::valueChanged, this, [this](QVariant const& value) {
            m_opacity->setOpacity(value.toReal());
        });
        connect(m_fade, &QVariantAnimation::finished, this, [this] {
            if (m_opacity->opacity() > 0)
                return;
            hide();
        });

        m_dismiss_timer = new QTimer(this);
        m_dismiss_timer->setSingleShot(true);
        m_dismiss_timer->setInterval(DISMISS_DELAY_MS);
        connect(m_dismiss_timer, &QTimer::timeout, this, [this] { fade_to(0); });
    }

    // Says the level and restarts how long the pill stays. It sits in the anchor's bottom-right corner, inset from
    // its edges.
    void show_level(double zoom_level, QWidget const& anchor, int inset)
    {
        setText(qformatted("{}%", round_to<int>(zoom_level * 100)));
        place(anchor, inset);
        m_dismiss_timer->start();
        if (isHidden()) {
            m_opacity->setOpacity(0);
            show();
        }
        raise();
        fade_to(1);
    }

    void place(QWidget const& anchor, int inset)
    {
        adjustSize();
        move(anchor.mapToGlobal(QPoint { anchor.width() - width() - inset, anchor.height() - height() - inset }));
    }

    // Goes at once, as when the tab that shows it is hidden.
    void hide_now()
    {
        m_dismiss_timer->stop();
        m_fade->stop();
        hide();
    }

private:
    void fade_to(qreal opacity)
    {
        if (SystemAppearance::prefers_reduced_motion()) {
            m_fade->stop();
            m_opacity->setOpacity(opacity);
            if (opacity == 0)
                hide();
            return;
        }
        m_fade->stop();
        m_fade->setEasingCurve(opacity > 0 ? Motion::enter_easing() : Motion::exit_easing());
        m_fade->setStartValue(m_opacity->opacity());
        m_fade->setEndValue(opacity);
        m_fade->start();
    }

    // How long the pill holds before it fades away, in milliseconds.
    static constexpr int DISMISS_DELAY_MS = 1000;

    QGraphicsOpacityEffect* m_opacity { nullptr };
    QVariantAnimation* m_fade { nullptr };
    QTimer* m_dismiss_timer { nullptr };
};

Tab::Tab(BrowserWindow* window, Optional<u64> hub_view_id, Optional<SessionTabId> session_tab_id)
    : QWidget(window)
    , WebView::SettingsObserver(Application::settings())
    , m_window(window)
    , m_session_tab_id(session_tab_id)
{
    create_tab_shell();
    initialize(hub_view_id);
}

Tab::Tab(BrowserWindow* window, DeferredTab deferred_tab)
    : QWidget(window)
    , WebView::SettingsObserver(Application::settings())
    , m_window(window)
    , m_title(deferred_tab.title)
    , m_favicon(deferred_tab.favicon)
    , m_session_tab_id(deferred_tab.session_tab_id)
    , m_deferred_tab(AK::move(deferred_tab))
{
    create_tab_shell();
}

void Tab::create_tab_shell()
{
    auto* tab_layout = new QBoxLayout(QBoxLayout::Direction::TopToBottom, this);
    tab_layout->setSpacing(0);
    tab_layout->setContentsMargins(0, 0, 0, 0);

    create_tab_context_menu();
}

void Tab::initialize(Optional<u64> hub_view_id)
{
    auto& application = Application::the();
    auto* tab_layout = static_cast<QBoxLayout*>(layout());

    auto view_initial_state = WebContentViewInitialState {
        .is_private = m_window->is_private(),
        .maximum_frames_per_second = m_window->refresh_rate(),
        .display_id = m_window->display_id(),
        .high_dynamic_range_headroom = m_window->high_dynamic_range_headroom(),
        .owner_view_id = {},
        .id_of_page_host_in_hub = m_window->tab_widget().page_host().id_in_hub(),
        .is_tab = true,
        .open_asynchronously = m_deferred_tab.has_value(),
        .is_restoring_deferred_tab = m_deferred_tab.has_value() && m_deferred_tab->url != URL::about_blank(),
        .logical_tab_identity = {},
        .logical_window_id = {},
        .restore_failure_message = {},
    };

    if (m_session_tab_id.has_value()) {
        auto identity = m_window->session().logical_tab_identity(*m_session_tab_id);
        if (!identity.is_error() && identity.value().has_value() && m_window->session_window_id().has_value()) {
            view_initial_state.logical_tab_identity = identity.value().release_value();
            view_initial_state.logical_window_id = *m_window->session_window_id();
        } else {
            // Hub validates identities before releasing a renderer's first navigation. An invalid
            // identity is deliberately passed through so the Hub returns a visible fail-closed view.
            view_initial_state.logical_tab_identity = WebView::LogicalTabIdentity { .tab_id = *m_session_tab_id, .incarnation = {} };
            view_initial_state.logical_window_id = m_window->session_window_id().value_or(0);
            view_initial_state.tab_restore_disposition = WebView::TabRestoreDisposition::FailedClosed;
            view_initial_state.restore_failure_message = "This tab could not be attached to its saved session identity."_string;
        }
    } else {
        // A UI-managed tab without a native row must never be treated as an ordinary
        // renderer-created view. The Hub rejects this malformed identity before navigation.
        view_initial_state.logical_tab_identity = WebView::LogicalTabIdentity { .tab_id = 0, .incarnation = {} };
        view_initial_state.logical_window_id = 0;
        view_initial_state.tab_restore_disposition = WebView::TabRestoreDisposition::FailedClosed;
        view_initial_state.restore_failure_message = "This tab has no saved session identity and cannot be loaded safely."_string;
    }

    m_view = new WebContentView(this, hub_view_id, AK::move(view_initial_state));
    if (m_session_tab_id.has_value()) {
        auto const* record = m_window->session().tab_model().tab(*m_session_tab_id);
        if (record && record->muted)
            m_view->restore_page_mute();
    }
    // Eager native tabs already own a persisted session row before their Hub view is created.
    // Publish that same row association immediately; ensure_loaded() repeats this idempotently
    // for DeferredTab instances after it creates their view.
    if (m_session_tab_id.has_value())
        m_view->set_session_tab_id(*m_session_tab_id);
    if (m_view->tab_restore_disposition() == WebView::TabRestoreDisposition::FailedClosed
        && !m_view->restore_failure_message().is_empty())
        m_window->statusBar()->showMessage(qstring_from_ak_string(m_view->restore_failure_message()), 10000);
    // The window reports its geometry to its tabs as it is moved and resized, so a tab opened later has to be told
    // where the window stands now.
    m_view->set_window_position({ m_window->x(), m_window->y() });
    m_view->set_window_size({ m_window->width(), m_window->height() });
    m_page_dialogs = new PageDialogs(*m_view);
    m_page_dialogs->on_open = [this] {
        hide_hover_label();
        leave_fullscreen_to_ask_user();
    };
    m_page_dialogs->on_before_unload_prompt = [this] { m_window->show_tab_for_close_prompt(*this); };
    m_page_dialogs->on_before_unload_refused = [this] {
        if (auto on_decision = AK::move(m_on_close_decision))
            on_decision(*this, CloseDecision::Refused);
    };
    m_page_dialogs->page_icon = [this] { return favicon_on_panel(); };

    m_page_prompts = make<PagePrompts>(*this, *m_view, [this](Popover& popover) {
        move_popover_below(popover, site_settings_anchor(), PopoverAlignment::Leading);
    });
    m_page_prompts->on_open = [this] { leave_fullscreen_to_ask_user(); };

    // The window's toolbar holds the address field while it shows this tab.
    m_location_edit = new LocationEdit(this, m_window->is_private(), m_window->session_window_id(), m_session_tab_id);
    m_location_edit->on_local_tab_suggestion_activated = [this](auto const& target) {
        (void)m_window->activate_local_tab_suggestion(target);
    };
    m_location_edit->set_site_skin_active(view().site_skin_active(), view().site_skin_light());
    m_location_edit->set_adblock_active(view().content_blocking_snapshot().enabled());
    m_location_edit->on_local_scope_submitted_without_result = [this] {
        m_window->statusBar()->showMessage(QObject::tr("No matching local results"), 5000);
    };
    m_location_edit->hide();
    m_location_edit->installEventFilter(this);

    m_view->installEventFilter(this);

    m_hover_label = new HyperlinkLabel(this);
    m_hover_label->hide();
    m_hover_label->setContentsMargins(4, 2, 4, 2);
    m_hover_label->setAutoFillBackground(true);

    m_zoom_hud = new ZoomHud(this);
    m_zoom_hud->hide();

    tab_layout->addWidget(m_view);

    m_navigate_back_action = &view().navigate_back_action();
    m_navigate_forward_action = &view().navigate_forward_action();
    m_reload_action = application.reload_action();
    m_reload_bypassing_cache_action = application.reload_bypassing_cache_action();
    m_stop_action = new QAction(QObject::tr("Stop"), this);
    m_stop_action->setToolTip(QObject::tr("Stop loading this page"));
    QObject::connect(m_stop_action, &QAction::triggered, this, [this] {
        view().stop_loading();
    });

    auto gesture_configuration = runtime_gesture_configuration();
    GestureInputFilter::Callbacks gesture_callbacks;
#ifdef AK_OS_MACOS
    gesture_callbacks.native_option_held = [] {
        return (CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState) & kCGEventFlagMaskAlternate) != 0;
    };
#endif
    auto weak_tab = QPointer<Tab>(this);
    gesture_callbacks.on_command = [weak_tab](String command, Optional<URL::URL> captured_link) {
        auto* tab = weak_tab.data();
        if (!tab)
            return;
        (void)BrowserCommandDispatcher::dispatch(*tab, command, { .hovered_link = AK::move(captured_link) });
    };
    gesture_callbacks.hovered_link = [weak_tab] {
        if (!weak_tab)
            return Optional<URL::URL> {};
        return weak_tab->m_gesture_hovered_link;
    };
    gesture_callbacks.can_handle = [weak_tab] {
        auto* tab = weak_tab.data();
        return tab && tab->m_view && !tab->m_view->pointer_is_locked() && tab->m_window && tab->isVisible() && tab->m_window->isActiveWindow() && tab->m_window->current_tab() == tab && Application::the().active_tab() == tab;
    };
    gesture_callbacks.cancel_page_press = [weak_tab] {
        if (weak_tab && weak_tab->m_view)
            weak_tab->m_view->cancel_mouse_press();
    };
    gesture_callbacks.is_combined_mode = [weak_tab] {
        return weak_tab && Application::settings().mouse_settings().mode == Web::Interaction::MouseInteractionMode::Combined;
    };
    gesture_callbacks.on_combined_right_gesture_claim = [weak_tab] {
        if (weak_tab && weak_tab->m_view)
            weak_tab->m_view->cancel_radial_menu();
    };
    gesture_callbacks.on_box_select_start = [weak_tab](QPointF local_position) {
        if (weak_tab && weak_tab->m_view)
            weak_tab->m_view->start_box_select(local_position);
    };
    gesture_callbacks.on_box_select_move = [weak_tab](QPointF local_position) {
        if (weak_tab && weak_tab->m_view)
            weak_tab->m_view->update_box_select(local_position);
    };
    gesture_callbacks.on_box_select_end = [weak_tab] {
        if (weak_tab && weak_tab->m_view)
            weak_tab->m_view->finish_box_select();
    };
    gesture_callbacks.on_widget_trail = [view = QPointer { m_view }](QWidget& overlay, bool showing) {
        if (!view)
            return;
        if (showing)
            view->add_floating_surface(overlay);
        else
            view->remove_floating_surface(overlay);
    };
    m_gesture_input_filter = new GestureInputFilter(*m_view, AK::move(gesture_configuration), AK::move(gesture_callbacks));
    m_view->on_can_open_radial_menu = [weak_tab] {
        auto* tab = weak_tab.data();
        return tab && tab->m_view && !tab->m_view->pointer_is_locked() && tab->m_window && tab->isVisible() && tab->m_window->isActiveWindow()
            && tab->m_window->current_tab() == tab && Application::the().active_tab() == tab;
    };
    m_view->on_radial_hold_claim = [weak_tab] {
        if (weak_tab && weak_tab->m_gesture_input_filter)
            weak_tab->m_gesture_input_filter->radial_menu_claimed();
    };
    m_view->on_radial_shortcut = [weak_tab](Web::Interaction::RadialMenuEntry const& entry, Optional<URL::URL> captured_link) {
        auto* tab = weak_tab.data();
        if (!tab || !tab->m_view || !tab->m_window || !tab->isVisible() || !tab->m_window->isActiveWindow()
            || tab->m_window->current_tab() != tab || Application::the().active_tab() != tab)
            return false;

        if (entry.kind == Web::Interaction::RadialEntryKind::Command)
            return BrowserCommandDispatcher::dispatch(*tab, entry.command, { .hovered_link = AK::move(captured_link) });
        if (entry.kind != Web::Interaction::RadialEntryKind::URL)
            return false;

        auto target = URL::Parser::basic_parse(entry.url.bytes_as_string_view());
        if (!target.has_value() || !radial_shortcut_url_is_allowed(target.value()))
            return false;
        auto activation = entry.background ? Web::HTML::ActivateTab::No : Web::HTML::ActivateTab::Yes;
        return tab->m_window->try_new_tab_from_url(target.value(), activation, BrowserWindow::TabLocation::after_tab(*tab)) != nullptr;
    };
    m_view->reconfigure_mouse_interactions();
    connect_radial_tab_change();

    // NB: A page can block many requests in a burst while it loads, so the open popover catches up with them at most
    //     ten times a second rather than for each one.
    m_content_blocking_update_timer = new QTimer(this);
    m_content_blocking_update_timer->setSingleShot(true);
    m_content_blocking_update_timer->setInterval(100);
    QObject::connect(m_content_blocking_update_timer, &QTimer::timeout, this, [this] {
        // NB: A page that is not from a website has no content blocking settings to show.
        if (m_site_settings_popover && m_site_settings_popover->isVisible() && m_site_settings_popover_origin.has_value())
            m_site_settings_popover->set_content_blocking(view().content_blocking_snapshot());
    });
    view().on_content_blocking_change = [this](auto const&) {
        emit content_blocking_changed();
        if (m_location_edit)
            m_location_edit->set_adblock_active(view().content_blocking_snapshot().enabled());
        if (m_site_settings_popover && m_site_settings_popover->isVisible() && !m_content_blocking_update_timer->isActive())
            m_content_blocking_update_timer->start();
    };

    // The star bookmarks the page, then shows the bookmark to name it or file it, rather than toggling it.
    auto* bookmark_action = &view().toggle_bookmark_action();
    QObject::connect(bookmark_action, &QAction::triggered, this, [this] { show_bookmark_popover(); });
    m_location_edit->set_trailing_action(bookmark_action);

    auto* zoom_level = &view().reset_zoom_action();
    m_location_edit->set_zoom_action(zoom_level);

    // The translate button shows the page's translation menu, rather than translating the page at once.
    m_location_edit->set_translate_action(&view().translate_action());

    view().on_performance_stats = [this](WebView::TabPerformanceStats const& stats) {
        m_performance_stats = stats;
        emit performance_stats_changed();
    };
    view().on_compositor_layers_change = [this](Compositing::CompositorLayersDescription const& layers) {
        m_compositor_layers = layers;
    };

    view().update_action_icons();
    update_chrome_style();

    m_location_edit->on_site_settings_requested = [this] {
        show_site_settings_popover();
    };
    m_location_edit->scripts_styles_button().on_section_clicked = [this](SiteCustomizationsButton::Section section) {
        show_site_customizations_popover(&m_location_edit->scripts_styles_button(), section == SiteCustomizationsButton::Section::Styles);
    };
    m_location_edit->on_force_dark_requested = [this] {
        show_force_dark_popover();
    };
    m_location_edit->on_content_blocking_requested = [this] {
        show_content_blocking_popover();
    };
    m_location_edit->on_zoom_requested = [this, zoom_level] { show_zoom_popover(*zoom_level); };
    m_location_edit->on_translate_requested = [this] {
        show_translation_menu();
    };
    m_location_edit->on_display_sharing_menu_requested = [this] {
        show_display_sharing_menu();
    };

    QObject::connect(m_view, &WebContentView::crash_overlay_changed, this, [this] {
        update_tab_icon();
    });

    // NB: A tab that was discarded keeps its view until the event loop deletes it, and messages from the view that were
    //     on their way still arrive, but the tab is no longer one of the window's tabs.
    view().on_activate_tab = [this] {
        if (auto index = tab_index(); index >= 0)
            m_window->activate_tab(index);
    };

    view().on_activate_tab_and_window = [this] {
        auto index = tab_index();
        if (index < 0)
            return;
        m_window->activate_tab(index);
        m_window->bring_to_front();
    };

    view().on_discard = [this](u64 generation) {
        m_window->discard_tab(*this, generation);
    };
    view().set_pinned(m_is_pinned);
    view().set_current_tab_of_window(m_window->current_tab() == this);

    view().on_close = [this] {
        auto index = tab_index();
        if (index < 0)
            return;
        if (m_tab_to_activate_on_close) {
            if (auto index_to_activate = m_window->tab_index(m_tab_to_activate_on_close); index_to_activate >= 0)
                m_window->activate_tab(index_to_activate);
        }
        if (m_window_is_closing)
            return;
        if (auto on_decision = AK::move(m_on_close_decision))
            on_decision(*this, CloseDecision::Approved);
        else
            m_window->definitely_close_tab(index, BrowserWindow::TabCloseKind::Page);
    };

    view().on_request_web_compat_report_review = [this](WebCompatReportCapture capture) {
        auto* tab = m_window->try_new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_tab(*this));
        if (!tab)
            return;
        tab->view().review_web_compat_report(AK::move(capture));
        tab->enter_report_review(this, tr("Report Website Issue"));
    };

    // A review takes its screenshot on the page it reports, in the tab it was opened from, and comes back once done.
    view().on_request_web_compat_report_screenshot = [this](Function<void(QImage)> on_selected) {
        auto* reported_tab = m_tab_to_activate_on_close.data();
        if (!reported_tab)
            return;
        m_window->activate_tab(m_window->tab_index(reported_tab));
        reported_tab->view().select_web_compat_report_screenshot(AK::move(on_selected), [this, review_tab = QPointer { this }] {
            if (review_tab)
                m_window->activate_tab(m_window->tab_index(this));
        });
    };

    QObject::connect(m_view, &WebContentView::image_overlay_needs_update, this, &Tab::update_hover_label);

    view().on_link_hover = [this](auto const& url) {
        // A hover can arrive after hideEvent(). Showing the tooltip then can keep Qt running after the last window closed.
        if (!isVisible())
            return;
        m_gesture_hovered_link = url;
        m_hover_text = qstring_from_ak_string(url.to_byte_string());
        update_hover_label();
    };

    view().on_link_unhover = [this]() {
        m_gesture_hovered_link.clear();
        hide_hover_label();
    };

    view().on_loading_state_change = [this](bool is_loading) {
        set_loading(is_loading);
    };
    WebView::ViewImplementation::NavigationListener search_listener;
    search_listener.on_load_start = [this](URL::URL const& url) {
        dismiss_location_bar_notification();
        if (!m_single_word_search.has_value() || m_single_word_search->search_url != url)
            return;
        auto search = m_single_word_search.release_value();
        HubConnection::the().async_view_check_single_word_search(view().view_id(), search.input, [tab = QPointer { this }, lookup_id = m_host_lookup.start()](auto reply) {
            if (!tab || reply.is_error())
                return;
            if (auto offer = tab->m_host_lookup.did_resolve(lookup_id, reply.release_value()); offer.has_value())
                tab->show_host_suggestion(*offer);
        });
    };
    search_listener.on_load_finish = [this](URL::URL const&) {
        if (m_host_lookup.awaiting_commit())
            dismiss_location_bar_notification();
    };
    view().add_navigation_listener(AK::move(search_listener));
    view().on_load_start = [this] {
        if (m_gesture_input_filter)
            m_gesture_input_filter->cancel();
        if (m_view)
            m_view->cancel_radial_menu();
        m_gesture_hovered_link.clear();
        // The first load can arrive while a close is already asking the initial
        // document. That check will ask again. A later navigation still cancels it.
        if (!exchange(m_has_started_first_load, true) && m_checking_initial_document)
            return;
        m_window->on_tab_load_start(*this);
    };
    view().on_load_from_user_input = [this] {
        did_start_user_navigation();
    };
    set_loading(view().is_loading());

    view().on_top_level_navigation_commit = [this](bool commits_load) {
        if (view().url() != URL::about_blank())
            m_initial_get_url.clear();
        if (m_site_customization_refresh_timer)
            m_site_customization_refresh_timer->stop();
        ++m_site_customization_request_id;
        m_site_customizations_popover_url = {};
        m_executed_script_count = 0;
        m_active_style_count = 0;
        m_site_activity_complete = false;
        update_site_customizations_activity_button();
        if (m_site_customizations_popover)
            m_site_customizations_popover->close();
        if (m_view)
            m_view->cancel_radial_menu();
        m_has_unsaved_user_input = false;
        m_page_prompts->did_commit_navigation();
        m_gesture_hovered_link.clear();
        m_is_waiting_for_response = false;
        if (auto offer = m_host_lookup.did_commit(commits_load); offer.has_value())
            show_host_suggestion(*offer);
        m_page_dialogs->did_commit_navigation();
    };

    view().on_site_customizations_result = [this](WebView::Customization::SiteHotlistPage page) {
        if (page.request_id != m_site_customization_request_id || page.current_url != m_site_customizations_popover_url)
            return;
        if (view().url().serialize() != page.current_url)
            return;
        if (page.activity_revision >= m_site_activity_revision) {
            m_site_activity_revision = page.activity_revision;
            m_executed_script_count = page.executed_script_count;
            m_active_style_count = page.active_style_count;
            m_site_activity_complete = page.activity_complete;
            update_site_customizations_activity_button();
        }
        if (m_site_customizations_popover && m_site_customizations_popover->isVisible())
            m_site_customizations_popover->set_page(page);
    };
    view().on_site_customizations_activity_changed = [this](u64 revision, URL::URL const& current_url, u32 scripts, u32 styles, bool complete) {
        auto serialized_url = current_url.serialize();
        if (serialized_url != view().url().serialize() || revision < m_site_activity_revision)
            return;
        m_site_activity_revision = revision;
        m_executed_script_count = scripts;
        m_active_style_count = styles;
        m_site_activity_complete = complete;
        update_site_customizations_activity_button();
        if (m_site_customizations_popover && m_site_customizations_popover->isVisible()) {
            m_site_customizations_popover->set_activity(revision, serialized_url, scripts, styles, complete);
            if (m_site_customization_refresh_timer)
                m_site_customization_refresh_timer->start(160);
        }
    };
    view().on_url_change = [this](auto const& url) {
        if (!m_host_lookup.awaiting_commit())
            dismiss_location_bar_notification();
        auto serialized_url = url.serialize();
        if (serialized_url != m_site_customizations_popover_url) {
            if (m_site_customization_refresh_timer)
                m_site_customization_refresh_timer->stop();
            ++m_site_customization_request_id;
            m_site_customizations_popover_url = {};
            if (m_site_customizations_popover)
                m_site_customizations_popover->close();
        }
        m_window->cancel_inline_tab_address_editor(m_session_tab_id);
        if (m_view)
            m_view->cancel_radial_menu();
        m_gesture_hovered_link.clear();
        m_location_edit->set_url(url);
        if (m_site_settings_popover && m_site_settings_popover->isVisible())
            refresh_site_settings_popover();
        m_window->tab_widget().update_bookmarks_bar_visibility();
    };

    m_location_edit->on_navigation = [this](auto input, auto destination) {
        location_edit_return_pressed(AK::move(input), AK::move(destination));
    };
    QObject::connect(m_location_edit, &LocationEdit::focus_return_requested, this, [this] {
        view().setFocus();
    });

    view().on_title_change = [this](auto const& title) {
        auto new_title = qstring_from_utf16_string(title);
        if (Application::settings().tab_settings().detect_page_title_notifications
            && !m_is_loading && !m_title.isEmpty() && new_title != m_title && m_window->current_tab() != this)
            m_needs_attention = true;
        m_title = AK::move(new_title);
        update_tab_title();
    };

    view().on_favicon_change = [this](auto const& bitmap) {
        if (!bitmap.has_value()) {
            m_favicon = {};
            update_tab_icon();
            return;
        }

        auto qimage = image_borrowing_bitmap(*bitmap);
        if (qimage.isNull())
            return;
        auto qpixmap = QPixmap::fromImage(qimage);
        if (qpixmap.isNull())
            return;

        m_favicon = favicon_with_rounded_corners(qpixmap);
        update_tab_icon();
    };

    view().on_web_content_crashed = [this](auto) {
        m_page_dialogs->did_crash();
        m_page_prompts->did_crash();
        if (auto on_decision = AK::move(m_on_close_decision))
            on_decision(*this, CloseDecision::Interrupted);
    };

    view().on_state_change = [this](Hub::ViewState const& previous_state) {
        m_window->update_tab_lifecycle_from_view(*this);
        if (previous_state.url != view().url())
            emit url_changed();
        if (previous_state.page_mute_state != view().page_mute_state()) {
            if (m_session_tab_id.has_value()) {
                auto muted = view().page_mute_state() == Web::HTML::MuteState::Muted;
                auto& model = m_window->session().tab_model();
                if (auto const* record = model.tab(*m_session_tab_id); record && record->muted != muted) {
                    if (auto result = model.set_muted(*m_session_tab_id, muted); result.is_error())
                        dbgln("Could not save tab mute state: {}", result.error());
                    else
                        m_window->persist_tab_model_snapshot();
                }
            }
            emit audio_state_changed(tab_index());
        }
        if (previous_state.plays_audio_indicator_active != view().is_playing_audio()
            || previous_state.audio_policy_suppressed != view().audio_policy_suppressed())
            emit audio_state_changed(tab_index());
        if (!previous_state.candidate_wake_retry_ready && view().candidate_wake_retry_ready())
            m_window->statusBar()->showMessage(QObject::tr("The saved page could not be restored. Choose Retry Restore to try again."), 0);
        if (previous_state.hibernation_status != view().hibernation_status()
            || previous_state.hibernation_status_message != view().hibernation_status_message()) {
            switch (view().hibernation_status()) {
            case Hub::HibernationStatus::Idle:
                break;
            case Hub::HibernationStatus::Preparing:
                m_window->statusBar()->showMessage(QObject::tr("Saving page state safely…"), 5000);
                break;
            case Hub::HibernationStatus::Aborting:
                m_window->statusBar()->showMessage(QObject::tr("Resuming page after the safe save was cancelled…"), 5000);
                break;
            case Hub::HibernationStatus::Waking:
                m_window->statusBar()->showMessage(QObject::tr("Restoring the saved page…"), 5000);
                break;
            case Hub::HibernationStatus::CommittedPendingRecovery:
            case Hub::HibernationStatus::RecoveryRequired:
                m_window->statusBar()->showMessage(qstring_from_ak_string(view().hibernation_status_message()), 0);
                break;
            }
        }
        describe_display_sharing();
    };

    view().on_tab_indicator_change = [this](WebView::TabIndicator indicator, bool visible) {
        switch (indicator) {
        case WebView::TabIndicator::PlayingAudio:
            emit audio_state_changed(tab_index());
            break;
        case WebView::TabIndicator::UsingLocation:
            m_location_edit->set_in_use(indicator, visible);
            break;
        case WebView::TabIndicator::UsingMicrophone:
        case WebView::TabIndicator::UsingCamera:
            m_location_edit->set_in_use(indicator, visible);
            emit capture_in_use_changed();
            break;
        case WebView::TabIndicator::SharingDisplay:
            m_location_edit->set_in_use(indicator, visible);
            if (!visible && m_display_sharing_menu)
                m_display_sharing_menu->close();
            break;
        }
    };
    // The view may be capturing or sharing already, which is only told of again when that changes.
    m_location_edit->set_in_use(WebView::TabIndicator::UsingCamera, view().tab_indicator_visible(WebView::TabIndicator::UsingCamera));
    describe_display_sharing();
    m_location_edit->set_in_use(WebView::TabIndicator::SharingDisplay, view().tab_indicator_visible(WebView::TabIndicator::SharingDisplay));

    view().on_find_in_page = [this](auto current_match_index, auto const& total_match_count) {
        if (m_find_in_page)
            m_find_in_page->update_result_label(current_match_index, total_match_count);
    };

    view().on_restore_window = [this]() {
        m_window->showNormal();
    };

    view().on_reposition_window = [this](auto const& position) {
        m_window->move(position.x(), position.y());
    };

    view().on_resize_window = [this](auto const& size) {
        m_window->resize(size.width(), size.height());
    };

    view().on_maximize_window = [this]() {
        m_window->showMaximized();
    };

    view().on_minimize_window = [this]() {
        m_window->showMinimized();
    };

    view().on_fullscreen_window = [this]() {
        // NB: Only the tab on display goes full screen. A request from another tab came after the user moved on. And
        //     while the browser asks the user something for the page, the address of the page stays in view.
        if (m_window->current_tab() != this || m_page_dialogs->is_asking_user() || m_page_prompts->is_asking_user()) {
            view().deny_fullscreen_window();
            return;
        }
        m_window->fullscreen_mode().enter(this);
    };

    view().on_exit_fullscreen_window = [this]() {
        m_window->fullscreen_mode().exit(FullscreenMode::ExitInitiatedBy::WebContent, this);
    };

    view().on_pointer_lock_notice = [this] {
        if (view().pointer_is_locked() && m_gesture_input_filter)
            m_gesture_input_filter->pointer_locked();
        m_window->did_change_pointer_lock(*this);
    };

    view().on_screen_wake_lock_state_changed = [this](auto wake_lock_state) {
        set_screen_wake_lock_state(wake_lock_state);
    };
}

void Tab::create_tab_context_menu()
{
    // The application's reload action reloads the current tab, so this one is the tab's own, showing the same shortcuts.
    auto* reload_tab_action = create_action(*this, "Reload"sv, [this]() {
        if (is_loaded())
            view().reload();
    });
    set_shortcut_hint(*reload_tab_action, *Application::the().reload_action());

    auto* duplicate_tab_action = new QAction(QObject::tr("&Duplicate Tab"), this);
    QObject::connect(duplicate_tab_action, &QAction::triggered, this, [this]() {
        m_window->duplicate_tab(*this);
    });

    m_pin_tab_action = new QAction(QObject::tr("&Pin Tab"), this);
    QObject::connect(m_pin_tab_action, &QAction::triggered, this, [this]() {
        if (m_is_pinned)
            m_window->unpin_tab(*this);
        else
            m_window->pin_tab(*this);
    });

    auto* new_tab_action = new QAction(this);
    QObject::connect(new_tab_action, &QAction::triggered, this, [this]() {
        m_window->open_new_tab(BrowserWindow::TabLocation::after_tab(*this));
    });

    auto* mute_tab_action = new QAction(QObject::tr("&Mute Tab"), this);
    QObject::connect(mute_tab_action, &QAction::triggered, this, [this]() {
        if (is_loaded())
            view().toggle_page_mute_state();
    });

    auto* unload_tab_action = new QAction(QObject::tr("&Unload Tab"), this);
    QObject::connect(unload_tab_action, &QAction::triggered, this, [this]() {
        m_window->unload_tab(*this);
    });

    auto* move_to_new_window_action = new QAction(QObject::tr("Move to New &Window"), this);
    QObject::connect(move_to_new_window_action, &QAction::triggered, this, [this]() {
        m_window->detach_tab_to_new_window(tab_index(), m_window->mapToGlobal(QPoint(m_window->width() / 4, m_window->height() / 4)));
    });

    auto* copy_link_action = new QAction(QObject::tr("Copy &Link"), this);
    QObject::connect(copy_link_action, &QAction::triggered, this, [this]() {
        QGuiApplication::clipboard()->setText(qstring_from_ak_string(url().serialize()));
    });

    auto* close_tab_action = new QAction(QObject::tr("&Close Tab"), this);
    // NB: The shortcuts belong to the application's actions. The menu only shows them.
    close_tab_action->setShortcut(QKeySequence(QKeySequence::Close));
    close_tab_action->setShortcutContext(Qt::WidgetShortcut);
    close_tab_action->setShortcutVisibleInContextMenu(true);
    QObject::connect(close_tab_action, &QAction::triggered, this, [this]() {
        request_close();
    });

    auto* close_following_tabs_action = new QAction(this);
    QObject::connect(close_following_tabs_action, &QAction::triggered, this, [this]() {
        m_window->request_to_close_tabs(*this, BrowserWindow::TabsToClose::Following);
    });

    auto* close_other_tabs_action = new QAction(QObject::tr("Cl&ose Other Tabs"), this);
    QObject::connect(close_other_tabs_action, &QAction::triggered, this, [this]() {
        m_window->request_to_close_tabs(*this, BrowserWindow::TabsToClose::Other);
    });

    m_context_menu = new QMenu(QObject::tr("Context menu"), this);
    m_context_menu->addAction(new_tab_action);
    m_context_menu->addSeparator();
    m_context_menu->addAction(reload_tab_action);
    m_context_menu->addAction(duplicate_tab_action);
    m_context_menu->addAction(m_pin_tab_action);
    m_context_menu->addAction(mute_tab_action);
    m_context_menu->addAction(unload_tab_action);
    m_context_menu->addSeparator();
    m_context_menu->addAction(move_to_new_window_action);
    m_context_menu->addAction(copy_link_action);
    m_context_menu->addSeparator();
    auto* close_menu = m_context_menu->addMenu(QObject::tr("&Close"));
    close_menu->addAction(close_tab_action);
    close_menu->addAction(close_other_tabs_action);
    close_menu->addAction(close_following_tabs_action);
    m_context_menu->addSeparator();
    m_context_menu->addAction(Application::the().reopen_recently_closed_tab_action());

    QObject::connect(m_context_menu, &QMenu::aboutToShow, this, [this, new_tab_action, reload_tab_action, close_following_tabs_action, mute_tab_action, unload_tab_action, move_to_new_window_action]() {
        auto is_horizontal = m_window->tab_widget().tab_bar()->tab_layout() == TabLayout::Horizontal;
        new_tab_action->setText(is_horizontal ? QObject::tr("New Tab to the &Right") : QObject::tr("New Tab &Below"));
        close_following_tabs_action->setText(is_horizontal ? QObject::tr("Close Tabs to the R&ight") : QObject::tr("Close Tabs B&elow"));

        // A tab that hasn't loaded has no page to reload or mute yet.
        reload_tab_action->setEnabled(is_loaded());
        mute_tab_action->setEnabled(is_loaded());
        mute_tab_action->setText(is_loaded() && view().page_mute_state() == Web::HTML::MuteState::Muted ? QObject::tr("Un&mute Tab") : QObject::tr("&Mute Tab"));
        m_pin_tab_action->setEnabled(m_is_pinned || can_be_pinned());
        move_to_new_window_action->setEnabled(m_window->tab_count() > 1);

        // The process hosting the tab exits only once every tab it hosts is unloaded, so those tabs go together. A
        // tab that the user sees, or one that can't be unloaded, keeps the process, so then unloading frees nothing.
        auto other_view_ids = m_window->other_tabs_to_unload_with(*this);
        unload_tab_action->setEnabled(other_view_ids.has_value());
        auto other_tab_count = other_view_ids.has_value() ? other_view_ids->size() : 0;
        if (other_tab_count == 0)
            unload_tab_action->setText(QObject::tr("&Unload Tab"));
        else if (other_tab_count == 1)
            unload_tab_action->setText(QObject::tr("&Unload This and 1 Other Tab from the Same Site"));
        else
            unload_tab_action->setText(QString(QObject::tr("&Unload This and %1 Other Tabs from the Same Site")).arg(other_tab_count));

        if (is_loaded()) {
            auto request_id = allocate_browser_menu_request_id();
            auto response = HubConnection::the().send_sync_but_allow_failure<Messages::HubServer::ViewTabMenuItems>(view().view_id(), request_id);
            add_extension_menus(*m_context_menu, view(), ExtensionMenuLocation::Tab, response ? response->take_menus() : Vector<WebView::ExtensionMenu> {}, request_id);
        }
    });
}

Tab::~Tab()
{
    restore_view_from_tile();
    if (m_view)
        m_view->cancel_radial_menu();
    if (m_gesture_input_filter)
        m_gesture_input_filter->cancel();
    if (m_deferred_tab.has_value() && m_deferred_tab->discarded_tab_state_id.has_value())
        WebContentView::forget_state_of_discarded_tab(*m_deferred_tab->discarded_tab_state_id);
    if (m_deferred_tab.has_value()) {
        if (auto const* navigation = m_deferred_tab->first_load.get_pointer<TabNavigation>(); navigation && navigation->source == TabNavigation::Source::Hub)
            WebContentView::release_held_navigation(navigation->descriptor.navigation_id);
    }
    delete m_location_edit;
}

WebContentView& Tab::detach_view_for_tile(QWidget* parent)
{
    VERIFY(m_view);
    m_view->cancel_radial_menu();
    VERIFY(parent);
    if (auto* tab_layout = qobject_cast<QBoxLayout*>(layout()))
        tab_layout->removeWidget(m_view);
    m_page_host_before_tiling = m_view->page_host();
    m_view->setParent(parent);
    m_view->show_in_page_host_of_its_own();
    m_view->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    m_view->show();
    return *m_view;
}

void Tab::restore_view_from_tile()
{
    if (!m_view || m_view->parentWidget() == this)
        return;
    m_view->setParent(this);
    if (auto host = exchange(m_page_host_before_tiling, {}))
        m_view->return_to_page_host(*host);
    if (auto* tab_layout = qobject_cast<QBoxLayout*>(layout()))
        tab_layout->addWidget(m_view);
    m_view->show();
    m_view->set_system_visibility_state(isVisible() ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
    if (isVisible() && m_view->page_host())
        m_view->page_host()->show_view(m_view);
}

void Tab::park_location_editing()
{
    // A tab that hasn't loaded has no omnibox yet, so it has no editing session to park.
    if (!is_loaded())
        return;
    m_location_edit->park_editing_session();
}

void Tab::ensure_loaded()
{
    if (is_loaded() || !m_window->begin_tab_host_materialization(logical_tab_id()))
        return;

    // Until initialize() has built the view, url() reads the deferred tab's URL, so the deferred tab stays until then.
    auto deferred_url = m_deferred_tab->url;
    auto history = AK::move(m_deferred_tab->history);
    auto discarded_tab_state_id = m_deferred_tab->discarded_tab_state_id;
    auto first_load = AK::move(m_deferred_tab->first_load);
    initialize({});
    if (m_deferred_tab->allow_scripts_to_close)
        view().allow_scripts_to_close();
    m_deferred_tab.clear();
    m_favicon_shrunk_until_loaded = true;
    // NB: The view tells that its load started only later. Should no load start by then, the favicon grows back.
    QTimer::singleShot(LOAD_START_WAIT_FOR_SHRUNK_FAVICON_MS, this, [this] {
        if (m_is_loading || !m_favicon_shrunk_until_loaded)
            return;
        m_favicon_shrunk_until_loaded = false;
        emit loading_changed();
    });

    if (discarded_tab_state_id.has_value())
        view().restore_state_of_discarded_tab(*discarded_tab_state_id);

    if (m_session_tab_id.has_value() && view().session_tab_id() != m_session_tab_id)
        view().set_session_tab_id(*m_session_tab_id);
    emit loaded();

    if (auto* navigation = first_load.get_pointer<TabNavigation>()) {
        view().load(AK::move(*navigation));
        return;
    }
    if (auto* url = first_load.get_pointer<URL::URL>()) {
        navigate(*url);
        return;
    }

    if (!history.has_value() && m_session_tab_id.has_value())
        history = m_window->session().load_tab_history(*m_session_tab_id);
    restore_native_session_history(AK::move(history), deferred_url);
}

void Tab::restore_native_session_history(Optional<WebView::SessionHistorySnapshot> history, URL::URL const& fallback_url)
{
    switch (view().tab_restore_disposition()) {
    case WebView::TabRestoreDisposition::HubCandidateWake:
        // The Hub owns candidate hydration and history restoration. The UI must not
        // issue a second GET or overwrite that restoration with the ordinary snapshot.
        dbgln("Tab {} defers loading to the Hub's candidate wake", m_session_tab_id.value_or(0));
        return;
    case WebView::TabRestoreDisposition::FailedClosed:
        warnln("Tab {} will not load: {} ", m_session_tab_id.value_or(0), view().restore_failure_message());
        return;
    case WebView::TabRestoreDisposition::NativeSessionRestore:
        break;
    }

    if (!history.has_value() || view().restore_session_history_from_snapshot(history.release_value()).is_error())
        navigate(fallback_url);
}

URL::URL Tab::url() const
{
    if (!is_loaded())
        return m_deferred_tab->url;
    return view().deferred_first_load().value_or(view().url());
}

Optional<SessionTabId> Tab::session_tab_id() const
{
    // A loaded tab's view holds the ID it reports its state under.
    if (is_loaded())
        return view().session_tab_id();
    return m_session_tab_id;
}

void Tab::set_session_tab_id(SessionTabId session_tab_id)
{
    m_session_tab_id = session_tab_id;
    if (m_location_edit)
        m_location_edit->set_local_suggestion_context(m_window->session_window_id(), m_session_tab_id);
    if (is_loaded())
        view().set_session_tab_id(session_tab_id);
}

void Tab::clear_session_tab_id()
{
    m_session_tab_id.clear();
    if (m_location_edit)
        m_location_edit->set_local_suggestion_context(m_window->session_window_id(), {});
    if (is_loaded())
        view().clear_session_tab_id();
}

void Tab::focus_location_editor(FocusRingTransition focus_ring_transition)
{
    if (!is_loaded())
        return;

#if defined(AK_OS_MACOS)
    make_appkit_window_first_responder(*m_location_edit);
#endif
    m_location_edit->setFocus();
    if (focus_ring_transition == FocusRingTransition::Immediate)
        m_location_edit->show_focus_ring_at_once();
    m_location_edit->selectAll();
    m_location_edit->show_autocomplete();
}

void Tab::connect_radial_tab_change()
{
    if (!m_window)
        return;
    m_radial_tab_change_connection = QObject::connect(&m_window->tab_widget(), &TabWidget::current_tab_changed, this, [this](int) {
        if (m_view && m_window && m_window->current_tab() != this)
            m_view->cancel_radial_menu();
    });
}

void Tab::set_window(BrowserWindow& window)
{
    if (&window == m_window)
        return;

    if (m_view)
        m_view->cancel_radial_menu();
    QObject::disconnect(m_radial_tab_change_connection);
    if (auto on_decision = AK::move(m_on_close_decision))
        on_decision(*this, CloseDecision::Interrupted);
    if (!is_loaded()) {
        m_window = &window;
        return;
    }

    m_window = &window;
    view().update_action_icons();

    // The tab's pages hold the geometry of the window that hosted them until now.
    m_view->set_window_position({ window.x(), window.y() });
    m_view->set_window_size({ window.width(), window.height() });
    if (m_location_edit)
        m_location_edit->set_local_suggestion_context(window.session_window_id(), m_session_tab_id);
}

bool Tab::can_be_pinned() const
{
    return !has_pending_close_request();
}

void Tab::set_pinned(bool pinned)
{
    m_is_pinned = pinned;
    m_pin_tab_action->setText(pinned ? QObject::tr("Un&pin Tab") : QObject::tr("&Pin Tab"));
    if (is_loaded())
        view().set_pinned(pinned);
}

void Tab::navigate(URL::URL const& url)
{
    m_initial_get_url.clear();
    if (view().url() == URL::about_blank() && (url.scheme() == "http"sv || url.scheme() == "https"sv))
        m_initial_get_url = url;
    view().load_from_user_input(url);
}

Optional<URL::URL> Tab::pending_initial_get_for_hibernation() const
{
    if (m_initial_get_url.has_value() && is_loading() && view().url() == URL::about_blank()
        && view().displayed_url() == *m_initial_get_url)
        return m_initial_get_url;
    return {};
}

void Tab::did_start_user_navigation()
{
    view().cancel_external_url_from_address_bar();
    dismiss_location_bar_notification();
    m_single_word_search.clear();
    m_window->on_tab_navigated_by_user(*this);
}

void Tab::dismiss_location_bar_notification()
{
    m_host_lookup.cancel();
    if (m_location_bar_notification) {
        m_location_bar_notification->hide();
        m_location_bar_notification->deleteLater();
        m_location_bar_notification = nullptr;
    }
}

void Tab::show_location_bar_notification(QString const& message, Vector<NotificationBar::Button> buttons, Function<void()> on_link)
{
    m_location_bar_notification = new NotificationBar(*this, message, AK::move(buttons), [this] { dismiss_location_bar_notification(); }, AK::move(on_link));
    static_cast<QBoxLayout*>(layout())->insertWidget(0, m_location_bar_notification);
    m_location_bar_notification->show();
}

void Tab::show_host_suggestion(URL::URL const& url)
{
    auto address = qstring_from_ak_string(url.serialize()).toHtmlEscaped();
    auto message = QStringLiteral("Did you mean to go to <a href=\"%1\">%1</a>?").arg(address);
    show_location_bar_notification(message, {}, [this, url] { navigate(url); });
}

void Tab::show_location_bar_error(QString const& message)
{
    Vector<NotificationBar::Button> buttons;
    buttons.append({ QStringLiteral("Choose a search engine…"), [this] { navigate(WebView::search_settings_url()); } });
    show_location_bar_notification(message, AK::move(buttons));
}

void Tab::location_edit_return_pressed(String input, WebView::OmniboxDestination destination)
{
    if (input.is_empty() || view().tab_restore_disposition() == WebView::TabRestoreDisposition::FailedClosed)
        return;

    QString torrent;
    if (input.bytes_as_string_view().trim_whitespace().starts_with("magnet:"sv, CaseSensitivity::CaseInsensitive))
        torrent = qstring_from_ak_string(input).trimmed();
    else if (auto* navigation = destination.get_pointer<WebView::OmniboxNavigation>())
        torrent = torrent_source_from_user_url(navigation->url);
    if (!torrent.isEmpty()) {
        m_location_edit->set_url(view().displayed_url());
        open_torrent_picker(*m_window, view().view_id(), view().is_private(), torrent);
        return;
    }

    did_start_user_navigation();

    auto load = [this](URL::URL const& url) {
        view().set_next_history_visit_transition(WebView::HistoryVisitTransition::Omnibox);
        view().load(url);
    };
    if (auto* search = destination.get_pointer<WebView::OmniboxSearch>(); search && search->navigation.has_value() && Application::settings().search_engine_settings().always_search_in_new_tab) {
        m_location_edit->set_url(view().displayed_url());
        view().open_navigation_in_new_tab(search->navigation.release_value(), Web::HTML::ActivateTab::Yes);
        return;
    }
    destination.visit(
        [&](WebView::OmniboxNavigation const& navigation) {
            load(navigation.url);
        },
        [&](WebView::OmniboxSearch& search) {
            if (WebView::single_label_hostname(input).has_value())
                m_single_word_search = SingleWordSearch { search.url, input };
            if (search.navigation.has_value()) {
                view().set_next_history_visit_transition(WebView::HistoryVisitTransition::Omnibox);
                view().load(search.navigation.release_value());
            } else {
                load(search.url);
            }
        },
        [&](WebView::OmniboxExternalURL const& external) {
            m_location_edit->set_url(view().displayed_url());
            view().open_external_url_from_address_bar(external.url, [tab = QPointer { this }, load, input, fallback_search_url = external.fallback_search_url] {
                if (!tab)
                    return;
                if (fallback_search_url.has_value())
                    load(*fallback_search_url);
                else
                    tab->show_location_bar_error(QStringLiteral("No application is available to open “%1”.").arg(qstring_from_ak_string(input)));
            });
        },
        [&](Empty) {
            m_location_edit->set_url(view().displayed_url());
            show_location_bar_error(QStringLiteral("Unable to create a search URL for “%1”.").arg(qstring_from_ak_string(input)));
        });
    view().setFocus();
}

// The browser's own pages have favicons in a single color, which take the color of the chrome's icons.
QIcon Tab::favicon() const
{
    if (url().scheme() != "about"sv)
        return m_favicon;
    return favicon_in_color(m_favicon, Theme::single_color_favicon(*this));
}

// On a panel, a favicon in a single color takes the color of the panel's icons instead.
QIcon Tab::favicon_on_panel() const
{
    if (url().scheme() != "about"sv)
        return m_favicon;
    return favicon_in_color(m_favicon, Theme::panel().body);
}

// A tab whose page crashed shows a warning in place of its favicon.
QIcon Tab::tab_icon() const
{
    if (is_loaded() && view().crash_overlay_active())
        return create_chrome_icon(ChromeIcon::Warning, Theme::chrome(*this).warning);
    return favicon();
}

QString Tab::title() const
{
    auto display_title = m_display_title_override.has_value() ? qstring_from_ak_string(m_display_title_override.value()) : m_title;
    auto title = m_fixed_title.value_or(display_title);
    // A blank page is what a new tab shows, so it is called a new tab.
    if (!m_fixed_title.has_value() && is_loaded() && view().url() == URL::about_blank() && (title.isEmpty() || title == QStringLiteral("about:blank")))
        title = QObject::tr("New Tab");
    if (!is_loaded() || !Application::settings().config_variable_as_bool(WebView::ConfigVariableID::ShowWebContentProcessIDInTabTitle))
        return title;

    return QString("%1 [%2]").arg(title).arg(view().web_content_pid());
}

void Tab::set_display_title_override(Optional<String> title)
{
    if (m_display_title_override == title)
        return;
    m_display_title_override = AK::move(title);
    update_tab_title();
}

// A tab opened only for a review shows it over a blank page, under the review's own title if it has one, and closing it
// goes back to the tab it was opened from. That lasts until the user takes the tab somewhere else. The tab starts out
// loading about:blank, which is not somewhere else, but any page loaded after that is, about:blank included.
void Tab::enter_report_review(Tab* tab_to_activate_on_close, Optional<QString> title)
{
    VERIFY(!m_report_review_navigation_listener.has_value());
    m_tab_to_activate_on_close = tab_to_activate_on_close;
    m_fixed_title = AK::move(title);
    update_tab_title();

    RemoteView::NavigationListener listener;
    listener.on_load_start = [this](URL::URL const& url) {
        if (m_has_loaded_report_review_page || url != URL::about_blank())
            leave_report_review();
    };
    listener.on_load_finish = [this](URL::URL const&) { m_has_loaded_report_review_page = true; };
    m_report_review_navigation_listener = view().add_navigation_listener(AK::move(listener));
}

void Tab::did_replace_tab(Tab const& old_tab, Tab& new_tab)
{
    if (m_tab_to_activate_on_close == &old_tab)
        m_tab_to_activate_on_close = &new_tab;
}

// Navigating away ends the local report review.
void Tab::leave_report_review()
{
    if (!m_report_review_navigation_listener.has_value())
        return;

    view().leave_report_review();
    m_tab_to_activate_on_close = nullptr;
    m_fixed_title.clear();
    update_tab_title();

    // The view is still telling its listeners about this navigation, so the listener goes once it is done.
    QTimer::singleShot(0, this, [this, listener = m_report_review_navigation_listener.release_value()] {
        view().remove_navigation_listener(listener);
    });
}

void Tab::mark_unread()
{
    if (m_needs_attention)
        return;
    m_needs_attention = true;
    update_tab_title();
}

void Tab::update_tab_title()
{
    emit title_changed(tab_index(), title());
}

void Tab::tab_settings_changed()
{
    if (!is_loaded())
        return;

    view().update_action_icons();
}

void Tab::gesture_settings_changed()
{
    update_gesture_input_filter();
}

void Tab::mouse_settings_changed()
{
    if (!m_view)
        return;
    m_view->cancel_radial_menu();
    m_view->reconfigure_mouse_interactions();
    update_gesture_input_filter();
}

void Tab::update_gesture_input_filter()
{
    if (m_gesture_input_filter) {
        m_gesture_input_filter->cancel();
        m_gesture_input_filter->reconfigure(runtime_gesture_configuration());
    }
}

void Tab::config_variable_changed(WebView::ConfigVariableID variable)
{
    if (!is_loaded())
        return;

    if (variable == WebView::ConfigVariableID::ShowWebContentProcessIDInTabTitle)
        update_tab_title();
}

qreal Tab::loading_ring_opacity() const
{
    if (m_is_loading)
        return 1;
    if (!m_load_finished_clock.isValid())
        return 0;
    auto elapsed = static_cast<qreal>(m_load_finished_clock.elapsed());
    return max(0.0, 1 - (elapsed / Motion::FAST));
}

qreal Tab::loading_favicon_shrink() const
{
    if (!is_loaded() || m_favicon_shrunk_until_loaded)
        return 1;
    if (!m_is_loading)
        return loading_ring_opacity();
    auto elapsed = static_cast<qreal>(m_load_started_clock.elapsed());
    return Motion::enter_easing().valueForProgress(min(1.0, elapsed / Motion::BASE));
}

void Tab::set_loading(bool is_loading)
{
    if (m_is_loading == is_loading)
        return;

    m_is_loading = is_loading;
    if (!is_loading)
        m_initial_get_url.clear();
    m_is_waiting_for_response = is_loading;
    if (is_loading) {
        m_load_started_clock.start();
    } else {
        m_favicon_shrunk_until_loaded = false;
        m_load_finished_clock.start();
    }
    emit loading_changed();
}

void Tab::update_tab_icon()
{
    auto index = tab_index();
    if (index < 0)
        return;
    emit favicon_changed(index, tab_icon());
}

void Tab::open_file()
{
    Application::choose_file_to_open(this, view().is_private(), [this](URL::URL url) {
        if (auto torrent = torrent_source_from_user_url(url); !torrent.isEmpty()) {
            open_torrent_picker(*m_window, view().view_id(), view().is_private(), torrent);
            return;
        }
        navigate(url);
    });
}

int Tab::tab_index()
{
    return m_window->tab_index(this);
}

void Tab::set_screen_wake_lock_state(Web::ScreenWakeLockState wake_lock_state)
{
    switch (wake_lock_state) {
    case Web::ScreenWakeLockState::Released:
        m_screen_display_sleep_inhibitor.clear();
        break;
    case Web::ScreenWakeLockState::Acquired:
        if (m_screen_display_sleep_inhibitor.has_value())
            break;
        m_screen_display_sleep_inhibitor = WakeLock::DisplaySleepInhibitor::create(WebView::sleep_inhibition_reason("Playing video"sv, url(), view().is_private()));
        break;
    }
}

void Tab::leave_fullscreen_to_ask_user()
{
    m_window->fullscreen_mode().exit(FullscreenMode::ExitInitiatedBy::UI, this);
}

void Tab::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (isVisible())
        did_get_real_size();
    if (!is_loaded())
        return;

    if (!m_hover_text.isEmpty())
        update_hover_label();
    if (m_zoom_hud && m_zoom_hud->isVisible())
        m_zoom_hud->place(*m_view, ZOOM_HUD_INSET);
}

void Tab::hideEvent(QHideEvent* event)
{
    if (m_view)
        m_view->cancel_radial_menu();
    if (m_gesture_input_filter)
        m_gesture_input_filter->cancel();
    QWidget::hideEvent(event);
    if (!is_loaded())
        return;

    hide_hover_label();
    if (m_zoom_hud)
        m_zoom_hud->hide_now();
    m_page_prompts->host_visibility_changed();
}

void Tab::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_page_prompts)
        m_page_prompts->host_visibility_changed();
}

void Tab::update_hover_label()
{
    if (m_hover_text.isEmpty())
        return;
    m_hover_text_is_on_right = hover_text_belongs_on_right(m_view->mapFromGlobal(QCursor::pos()));
    auto text = QFontMetrics(m_hover_label->font()).elidedText(m_hover_text, Qt::ElideRight, width() / 2 - 10);

    // NB: Where the view can stack the text above the page itself, it stays inside the window and costs the page
    //     nothing. A tooltip is a window of its own instead, which can stick out of the browser window.
    auto image = render_hover_text(text);
    auto size = image.deviceIndependentSize().toSize();
    QPoint position { m_hover_text_is_on_right ? m_view->width() - size.width() : 0, m_view->height() - size.height() };
    if (m_view->show_image_over_page(image, position)) {
        m_hover_text_is_over_page = true;
        m_hover_label->hide();
        return;
    }
    if (m_hover_text_is_over_page) {
        m_view->hide_image_over_page();
        m_hover_text_is_over_page = false;
    }

    update_chrome_style();
    m_hover_label->setText(text);
    // NB: The label adds room of its own around the text, so only its size hint is wide enough for the whole text.
    size = m_hover_label->sizeHint();
    position = { m_hover_text_is_on_right ? m_view->width() - size.width() : 0, m_view->height() - size.height() };
    m_hover_label->resize(size);
    m_hover_label->move(m_view->mapToGlobal(position));
    m_hover_label->raise();
    m_hover_label->show();
}

void Tab::hide_hover_label()
{
    m_hover_text = {};
    if (m_hover_text_is_over_page) {
        m_view->hide_image_over_page();
        m_hover_text_is_over_page = false;
    }
    m_hover_label->hide();
}

// NB: This looks only at the pointer and not at the width of the text, so that links with URLs of different lengths
//     all put the text on the same side. The text is at most half as wide as the tab, so it stays clear of the
//     pointer.
bool Tab::hover_text_belongs_on_right(QPoint pointer) const
{
    // NB: Text on the right returns only when the pointer is clearly away, so it can't flip at the edge of the strip.
    auto text_height = QFontMetrics { m_hover_label->font() }.height() + 2 * HOVER_TEXT_VERTICAL_PADDING;
    auto strip_height = m_hover_text_is_on_right ? 2 * text_height : text_height;
    return pointer.y() >= m_view->height() - strip_height && pointer.x() < m_view->width() / 2;
}

// Paints the hover text the way the hover label's style sheet does. It sits in a bottom corner of the page, and only
// its corner toward the page is rounded.
QImage Tab::render_hover_text(QString const& text) const
{
    static constexpr int horizontal_padding = 4 + 1;

    QFontMetrics metrics { m_hover_label->font() };
    QSize size { metrics.horizontalAdvance(text) + 2 * horizontal_padding, metrics.height() + 2 * HOVER_TEXT_VERTICAL_PADDING };
    auto device_pixel_ratio = devicePixelRatioF();
    QImage image { size * device_pixel_ratio, QImage::Format_ARGB32_Premultiplied };
    image.setDevicePixelRatio(device_pixel_ratio);
    image.fill(Qt::transparent);

    auto palette = Theme::chrome_palette(*this);
    QPainter painter { &image };
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(ChromeStyle::chrome_border(palette));
    painter.setBrush(ChromeStyle::chrome_surface(palette));
    auto rect = QRectF { QPointF {}, size }.adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath path;
    path.moveTo(rect.bottomLeft());
    if (m_hover_text_is_on_right) {
        path.lineTo(rect.left(), rect.top() + HOVER_TEXT_CORNER_RADIUS);
        path.arcTo(rect.left(), rect.top(), 2 * HOVER_TEXT_CORNER_RADIUS, 2 * HOVER_TEXT_CORNER_RADIUS, 180, -90);
        path.lineTo(rect.topRight());
    } else {
        path.lineTo(rect.topLeft());
        path.lineTo(rect.right() - HOVER_TEXT_CORNER_RADIUS, rect.top());
        path.arcTo(rect.right() - 2 * HOVER_TEXT_CORNER_RADIUS, rect.top(), 2 * HOVER_TEXT_CORNER_RADIUS, 2 * HOVER_TEXT_CORNER_RADIUS, 90, -90);
    }
    path.lineTo(rect.bottomRight());
    path.closeSubpath();
    painter.drawPath(path);
    painter.setFont(m_hover_label->font());
    painter.setPen(ChromeStyle::chrome_text(palette));
    painter.drawText(QRect { QPoint {}, size }, Qt::AlignCenter, text);
    return image;
}

bool Tab::event(QEvent* event)
{
    if ((event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate) && is_loaded()) {
        // An inactive window's toolbar icons drop to the muted color.
        view().update_action_icons();
        m_page_prompts->host_visibility_changed();
    }

    if (event->type() == QEvent::PaletteChange) {
        update_tab_icon();
        if (is_loaded()) {
            update_chrome_style();
            view().update_action_icons();
        }
    }

    return QWidget::event(event);
}

void Tab::rewind_to_first_page_of_site()
{
    // Go back to the earliest entry of the uninterrupted run of this site's pages.
    auto snapshot = view().session_history_snapshot();
    if (!snapshot.has_value() || snapshot->current_used_step_index >= snapshot->used_steps.size())
        return;
    auto current_step = snapshot->used_steps[snapshot->current_used_step_index];
    Optional<size_t> current_index;
    for (size_t i = 0; i < snapshot->entries.size() && snapshot->entries[i].step <= current_step; ++i)
        current_index = i;
    if (!current_index.has_value())
        return;
    auto host = snapshot->entries[current_index.value()].url.host();
    auto first_index = current_index.value();
    while (first_index > 0 && snapshot->entries[first_index - 1].url.host() == host)
        --first_index;
    if (first_index == current_index.value())
        return;
    view().traverse_the_history_to_step(snapshot->entries[first_index].step);
}

void Tab::fast_forward_to_next_page()
{
    // Follow the page's own "next" link, or go forward when there is none.
    // AD-HOC: The page is asked for its rel=next link in its own context; it can only navigate where it already links.
    view().fast_forward_to_next_page();
}

bool Tab::has_open_dialog() const
{
    return m_page_dialogs && m_page_dialogs->has_open_dialog();
}

bool Tab::has_capture_permission_activity() const
{
    return m_page_prompts && (m_page_prompts->permission_granted_for_document() || m_page_prompts->has_pending());
}

void Tab::set_hibernation_fenced(bool fenced)
{
    m_hibernation_fenced = fenced;
    setEnabled(!fenced);
    if (m_location_edit)
        m_location_edit->setEnabled(!fenced);
    if (m_view)
        m_view->setEnabled(!fenced);
}

bool Tab::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_view && !m_has_unsaved_user_input) {
        // NB: Typing into a focused editable field (which enables the input method) or committing composed text marks
        //     the document as having user input that a hibernated page would lose.
        if (event->type() == QEvent::KeyPress && m_view->input_method_state().is_enabled) {
            auto const& key_event = static_cast<QKeyEvent const&>(*event);
            bool edits_text = !key_event.text().isEmpty() || key_event.key() == Qt::Key_Backspace || key_event.key() == Qt::Key_Delete;
            if (edits_text)
                m_has_unsaved_user_input = true;
        } else if (event->type() == QEvent::InputMethod) {
            auto const& input_event = static_cast<QInputMethodEvent const&>(*event);
            if (!input_event.commitString().isEmpty() || input_event.replacementLength() != 0)
                m_has_unsaved_user_input = true;
        }
    }
    // NB: The hover text lets the pointer through, so it moves aside when the pointer comes near it.
    if (watched == m_view && event->type() == QEvent::MouseMove && !m_hover_text.isEmpty()
        && hover_text_belongs_on_right(static_cast<QMouseEvent*>(event)->position().toPoint()) != m_hover_text_is_on_right)
        update_hover_label();
    if (watched == m_view && (event->type() == QEvent::Resize || event->type() == QEvent::Move)) {
        if (m_find_in_page && m_find_in_page->isVisible())
            m_find_in_page->reposition();
    }
    if (watched == m_location_edit && event->type() == QEvent::DynamicPropertyChange && static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "autocompleteOpen")
        m_view->set_suggestions_over_page(m_location_edit->property("autocompleteOpen").toBool());
    return QWidget::eventFilter(watched, event);
}

void Tab::update_chrome_style()
{
    if (m_is_updating_chrome_style)
        return;
    m_is_updating_chrome_style = true;
    if (m_page_prompts)
        m_page_prompts->update_chrome_style();
    auto hover_surface = ChromeStyle::style_sheet_color(ChromeStyle::chrome_surface(Theme::chrome_palette(*this)));
    auto hover_border = ChromeStyle::style_sheet_color(ChromeStyle::chrome_border(Theme::chrome_palette(*this)));
    auto hover_text = ChromeStyle::style_sheet_color(ChromeStyle::chrome_text(Theme::chrome_palette(*this)));
    // NB: Only the corner toward the page is rounded. Setting a style sheet repolishes the label, even if unchanged.
    auto hover_label_style = qformatted("background: {}; color: {}; border: 1px solid {}; border-top-{}-radius: {}px;",
        hover_surface, hover_text, hover_border, m_hover_text_is_on_right ? "left" : "right", HOVER_TEXT_CORNER_RADIUS);
    if (m_hover_label->styleSheet() != hover_label_style)
        m_hover_label->setStyleSheet(hover_label_style);
    // The zoom HUD floats clear of every edge, so its pill is rounded all the way around.
    auto zoom_hud_style = qformatted("background: {}; color: {}; border: 1px solid {}; border-radius: 5px; font-size: 12px; font-weight: 500;",
        hover_surface, hover_text, hover_border);
    if (m_zoom_hud->styleSheet() != zoom_hud_style)
        m_zoom_hud->setStyleSheet(zoom_hud_style);
    m_is_updating_chrome_style = false;
}

void Tab::show_translation_menu()
{
    if (!m_translation_menu) {
        m_translation_menu = new QMenu(QObject::tr("Translation"), this);
        view().populate_translation_menu(*m_translation_menu);
        m_location_edit->follow_translation_menu(*m_translation_menu);
    }
    auto& button = m_location_edit->translate_button();
    m_translation_menu->popup(button.mapToGlobal(QPoint { 0, button.height() }));
}

void Tab::describe_display_sharing()
{
    m_location_edit->describe_in_use(WebView::TabIndicator::SharingDisplay, view().display_sharing_text(), view().display_sharing_tool_tip());
}

void Tab::show_display_sharing_menu()
{
    if (!m_display_sharing_menu) {
        m_display_sharing_menu = new QMenu("Sharing", this);
        add_menu_action(*m_display_sharing_menu, "Stop sharing"sv, [this] { view().stop_sharing_display(); });
        m_location_edit->follow_in_use_menu(WebView::TabIndicator::SharingDisplay, *m_display_sharing_menu);
    }
    auto& chip = m_location_edit->in_use_chip(WebView::TabIndicator::SharingDisplay);
    m_display_sharing_menu->popup(chip.mapToGlobal(QPoint { 0, chip.height() }));
}

void Tab::show_zoom_popover(QAction& zoom_level)
{
    if (!m_zoom_popover) {
        auto* popover = new ZoomPopover(this, zoom_level);
        popover->on_zoom_in = [this] { view().zoom_in(); };
        popover->on_zoom_out = [this] { view().zoom_out(); };
        popover->on_reset = [this] {
            view().reset_zoom();
            m_zoom_popover->close();
        };
        m_zoom_popover = popover;
    }

    auto& popover = *m_zoom_popover;
    popover.setStyleSheet(ChromeStyle::zoom_popover_style_sheet(Theme::chrome_palette(*this)));
    popover.adjustSize();
    // The panel hangs from the address field, lined up with its right edge.
    move_popover_below(popover, *m_location_edit);
    popover.show();
    move_popover_below(popover, *m_location_edit);
}

void Tab::show_zoom_hud()
{
    m_zoom_hud->show_level(view().zoom_level(), *m_view, ZOOM_HUD_INSET);
}

void Tab::show_content_blocking_popover()
{
    if (!m_content_blocking_popover) {
        auto* popover = new ContentBlockingPopover(this);
        popover->on_content_blocking_toggle = [this](bool enabled) {
            auto snapshot = view().content_blocking_snapshot();
            if (!snapshot.site.has_value() || !snapshot.can_toggle())
                return;
            if (Application::settings().set_content_blocker_enabled_for_site(*snapshot.site, enabled).is_error())
                return;
            view().reload();
        };
        popover->on_pick_element = [this] {
            view().setFocus(Qt::OtherFocusReason);
            view().start_content_blocker_element_picker(0);
        };
        popover->on_zap_element = [this] {
            view().setFocus(Qt::OtherFocusReason);
            view().start_content_blocker_element_picker(1);
        };
        popover->on_open_filter_settings = [this] {
            if (!m_window)
                return;
            Application::the().activate_or_open_tab_with_url(URL::Parser::basic_parse("about:settings#blocking"sv).release_value());
        };
        m_content_blocking_popover = popover;
    }

    auto host = view().current_host_for_settings();
    auto site_supported = !host.is_empty() && view().url().scheme().is_one_of("http"sv, "https"sv);
    auto browser_page = view().url().scheme() == "about"sv;
    m_content_blocking_popover->update_chrome_style(Theme::chrome_palette(*this));
    m_content_blocking_popover->set_site(host, site_supported, m_window && m_window->is_private() == WebView::IsPrivate::Yes, browser_page);
    m_content_blocking_popover->set_content_blocking(view().content_blocking_snapshot());
    auto& anchor = m_location_edit->content_blocking_chip();
    move_popover_below(*m_content_blocking_popover, anchor);
    m_content_blocking_popover->show();
    move_popover_below(*m_content_blocking_popover, anchor);
}

void Tab::show_force_dark_popover()
{
    if (!m_force_dark_popover) {
        auto* popover = new ForceDarkPopover(this, Application::settings());
        popover->on_open_appearance_settings = [this] {
            auto target = ak_string_from_qstring(QStringLiteral("about:settings#force-dark-controls"));
            auto parsed = URL::Parser::basic_parse(target.bytes_as_string_view());
            if (parsed.has_value() && m_window)
                Application::the().activate_or_open_tab_with_url(parsed.release_value());
        };
        popover->on_pick_background = [this] {
            view().setFocus(Qt::OtherFocusReason);
            view().start_content_blocker_element_picker(2);
        };
        popover->on_pick_invert = [this] {
            view().setFocus(Qt::OtherFocusReason);
            view().start_content_blocker_element_picker(3);
        };
        m_force_dark_popover = popover;
    }

    auto site_supported = view().current_host_for_settings().is_empty() == false
        && view().url().scheme().is_one_of("http"sv, "https"sv);
    auto host = view().current_host_for_settings();
    m_force_dark_popover->update_chrome_style(Theme::chrome_palette(*this));
    m_force_dark_popover->set_site(host, site_supported, m_window && m_window->is_private() == WebView::IsPrivate::Yes, view().site_skin_active(), view().site_skin_light());
    auto& anchor = m_location_edit->force_dark_chip();
    move_popover_below(*m_force_dark_popover, anchor);
    m_force_dark_popover->show();
    move_popover_below(*m_force_dark_popover, anchor);
}

void Tab::show_bookmark_popover()
{
    auto& store = Application::bookmark_store();
    auto just_added = BookmarkPopover::JustAdded::No;
    auto bookmark = store.find_bookmark_by_url(view().url());
    if (!bookmark.has_value()) {
        Optional<String> title;
        if (auto page_title = view().title().to_utf8(); !page_title.is_empty())
            title = AK::move(page_title);
        m_location_edit->animate_trailing_action_change(LocationEdit::TrailingActionMotion::Pop, [&] {
            Application::bookmarks().add_bookmark({
                .url = view().url(),
                .title = AK::move(title),
                .favicon_hash = view().favicon_hash(),
                .favicon_is_site_fallback = view().favicon_is_root(),
            });
        });
        bookmark = store.find_bookmark_by_url(view().url());
        just_added = BookmarkPopover::JustAdded::Yes;
    }
    if (!bookmark.has_value())
        return;

    if (!m_bookmark_popover) {
        m_bookmark_popover = new BookmarkPopover(this);
        m_bookmark_popover->on_remove = [this](Function<void()> const& remove) {
            m_location_edit->animate_trailing_action_change(LocationEdit::TrailingActionMotion::Fade, remove);
        };
        m_location_edit->follow_bookmark_popover(*m_bookmark_popover);
    }
    m_bookmark_popover->update_chrome_style(palette());
    m_bookmark_popover->set_bookmark(bookmark->id, just_added);
    auto& anchor = m_location_edit->trailing_action_button();
    move_popover_below(*m_bookmark_popover, anchor);
    m_bookmark_popover->show();
    move_popover_below(*m_bookmark_popover, anchor);
}

void Tab::close_popovers()
{
    if (m_site_customization_refresh_timer)
        m_site_customization_refresh_timer->stop();
    for (auto* popover : { static_cast<QWidget*>(m_private_session_popover), static_cast<QWidget*>(m_site_settings_popover), static_cast<QWidget*>(m_site_customizations_popover), static_cast<QWidget*>(m_zoom_popover), static_cast<QWidget*>(m_bookmark_popover), static_cast<QWidget*>(m_force_dark_popover), static_cast<QWidget*>(m_content_blocking_popover) }) {
        if (popover)
            popover->close();
    }
}

static QString explanation_for_page_without_site(URL::URL const& url)
{
    if (url.scheme() == "about"sv)
        return QObject::tr(BROWSER_NAME " pages have no site settings.");
    if (url.scheme() == "file"sv)
        return QObject::tr("Files on this computer have no site settings.");
    // NB: A page from a website can still have no origin of its own to keep settings for, for example when its
    //     Content-Security-Policy sandboxes it.
    if (url.scheme().is_one_of("http"sv, "https"sv))
        return QObject::tr("This page has no site settings.");
    return QObject::tr("Pages that are not from a website have no site settings.");
}


void Tab::show_site_settings_popover(QWidget* anchor)
{
    auto origin = view().permission_origin();
    auto site_specific_settings_available = !origin.is_opaque()
        && (origin.scheme() == "http"sv || origin.scheme() == "https"sv);

    if (!m_site_settings_popover) {
        m_site_settings_popover = new SiteSettingsPopover(this, Application::settings());
        m_location_edit->follow_site_settings_popover(*m_site_settings_popover);
        m_site_settings_popover->on_open_all_site_settings = [] {
            Application::the().activate_or_open_tab_with_url(URL::Parser::basic_parse("about:settings#permissions"sv).release_value());
        };
        m_site_settings_popover->on_report_broken_site = [] {
            Application::the().report_website_issue_action()->trigger();
        };
        m_site_settings_popover->on_open_filter_lists = [] {
            Application::the().activate_or_open_tab_with_url(URL::Parser::basic_parse("about:settings#blocking"sv).release_value());
        };
        m_site_settings_popover->on_open_site_customizations = [this] {
            show_site_customizations_popover(&site_settings_anchor());
        };
        // A change reaches every page of the site at once, and the panel shows it right away. It applies to the site
        // the panel was opened for, as the tab may move on to another while a menu of the panel is open.
        m_site_settings_popover->on_permission_change = [this](Web::Permissions::PermissionName name, Optional<WebView::PermissionDecision> decision) {
            if (!m_site_settings_popover || !m_site_settings_popover->site_specific_settings_available() || !m_site_settings_popover_origin.has_value() || m_site_settings_popover_origin->is_opaque())
                return;
            view().set_site_permission(*m_site_settings_popover_origin, name, decision);
            refresh_site_settings_popover();
        };
        m_site_settings_popover->on_reset_permissions = [this] {
            if (!m_site_settings_popover || !m_site_settings_popover->site_specific_settings_available() || !m_site_settings_popover_origin.has_value() || m_site_settings_popover_origin->is_opaque())
                return;
            view().reset_site_permissions(*m_site_settings_popover_origin);
            refresh_site_settings_popover();
        };
    }

    m_site_settings_popover_origin = origin;
    m_site_settings_popover_url = view().url().serialize();
    m_site_settings_popover_anchor = anchor ? anchor : &site_settings_anchor();
    m_site_settings_popover->update_chrome_style(palette());
    if (origin.is_opaque()) {
        m_site_settings_popover_origin = {};
        m_site_settings_popover->set_page_without_site(title(), explanation_for_page_without_site(url()), favicon_on_panel());
    } else {
        m_site_settings_popover->set_site({
            .origin = AK::move(origin),
            .host_for_settings = view().current_host_for_settings(),
            .is_private = view().is_private() == WebView::IsPrivate::Yes,
            .site_specific_settings_available = site_specific_settings_available,
            .is_browser_page = view().url().scheme() == "about"sv,
            .page_url = m_site_settings_popover_url,
            .favicon = m_favicon,
            .content_blocking = view().content_blocking_snapshot(),
            .permissions = view().site_permission_rows(),
        });
    }
    auto* popover_anchor = m_site_settings_popover_anchor ? m_site_settings_popover_anchor.data() : &site_settings_anchor();
    move_popover_below(*m_site_settings_popover, *popover_anchor, PopoverAlignment::Leading);
    m_site_settings_popover->show();
    move_popover_below(*m_site_settings_popover, *popover_anchor, PopoverAlignment::Leading);
    m_site_settings_popover->raise();
}

void Tab::update_site_customizations_activity_button()
{
    if (!m_window || m_window->current_tab() != this)
        return;
    auto const& current_url = view().url();
    bool supported = current_url.scheme() == "http"sv || current_url.scheme() == "https"sv;
    m_window->toolbar().set_site_customizations_activity(m_executed_script_count, m_active_style_count, supported, m_site_activity_complete);
}

void Tab::show_site_customizations_popover(QWidget* anchor, bool emphasize_styles)
{
    auto url = view().url().serialize();
    auto origin = view().permission_origin();
    bool supported = !origin.is_opaque() && (origin.scheme() == "http"sv || origin.scheme() == "https"sv);
    auto host = view().current_host_for_settings();
    m_site_customizations_popover_url = url;
    if (!m_site_customizations_popover) {
        m_site_customizations_popover = new SiteCustomizationsPopover(this);
        m_site_customization_refresh_timer = new QTimer(this);
        m_site_customization_refresh_timer->setSingleShot(true);
        QObject::connect(m_site_customization_refresh_timer, &QTimer::timeout, this, [this] {
            if (!m_site_customizations_popover || !m_site_customizations_popover->isVisible()
                || m_site_customizations_popover_url.is_empty() || view().url().serialize() != m_site_customizations_popover_url)
                return;
            if (m_site_customization_refresh_timer)
                m_site_customization_refresh_timer->stop();
            m_site_customizations_popover->expect_page(0);
            auto request_id = ++m_site_customization_request_id;
            view().request_site_customizations(request_id, m_site_customizations_popover_url, 0);
        });
        m_site_customizations_popover->on_request_page = [this](u64 offset) {
            if (!m_site_customizations_popover || !m_site_customizations_popover->isVisible()
                || m_site_customizations_popover_url.is_empty() || view().url().serialize() != m_site_customizations_popover_url)
                return;
            if (m_site_customization_refresh_timer)
                m_site_customization_refresh_timer->stop();
            m_site_customizations_popover->expect_page(offset);
            auto request_id = ++m_site_customization_request_id;
            view().request_site_customizations(request_id, m_site_customizations_popover_url, offset);
        };
        m_site_customizations_popover->on_set_item_enabled = [this](WebView::Customization::SiteHotlistRow const& row, bool enabled) {
            if (!m_site_customizations_popover || !m_site_customizations_popover->isVisible()
                || view().url().serialize() != m_site_customizations_popover_url)
                return;
            if (m_site_customization_refresh_timer)
                m_site_customization_refresh_timer->stop();
            m_site_customizations_popover->expect_page(0);
            auto request_id = ++m_site_customization_request_id;
            view().set_site_customization_disabled(request_id, m_site_customizations_popover_url, row.installation_id, row.installation_incarnation, row.active_revision, !enabled);
        };
        m_site_customizations_popover->on_set_site_enabled = [this](bool is_style, bool enabled) {
            if (!m_site_customizations_popover || !m_site_customizations_popover->isVisible()
                || view().url().serialize() != m_site_customizations_popover_url)
                return;
            auto kind = is_style ? WebView::CustomizationSiteKind::UserStyles : WebView::CustomizationSiteKind::Userscripts;
            if (Application::settings().set_customization_site_enabled_for_site(view().is_private(), kind, view().url(), enabled).is_error()) {
                if (m_window && m_window->statusBar())
                    m_window->statusBar()->showMessage(QObject::tr("Could not update the site customization setting"), 5000);
                return;
            }
            if (!enabled && !is_style && m_executed_script_count > 0)
                m_site_customizations_popover->set_reload_required(true, QObject::tr("Scripts have already changed this page. Reload to remove their changes."));
            if (m_site_customization_refresh_timer)
                m_site_customization_refresh_timer->stop();
            m_site_customizations_popover->expect_page(0);
            auto request_id = ++m_site_customization_request_id;
            view().request_site_customizations(request_id, m_site_customizations_popover_url, 0);
        };
        m_site_customizations_popover->on_open_manager = [this](SiteCustomizationsPopover::ManagerView manager_view, Optional<String> installation_id, bool create) {
            auto url = view().url().serialize();
            if (url != m_site_customizations_popover_url)
                return;
            auto origin = view().permission_origin();
            bool supported_site = !origin.is_opaque() && origin.scheme().has_value() && origin.scheme()->is_one_of("http"sv, "https"sv);
            if (!supported_site && manager_view != SiteCustomizationsPopover::ManagerView::All)
                return;
            QUrl target(QStringLiteral("about:customization"));
            QUrlQuery query;
            bool is_style = manager_view == SiteCustomizationsPopover::ManagerView::Styles;
            // Combined manager; kind is only a list filter, not a separate page.
            if (manager_view != SiteCustomizationsPopover::ManagerView::All)
                query.addQueryItem(QStringLiteral("kind"), is_style ? QStringLiteral("style") : QStringLiteral("script"));
            // The full URL above remains the stale-action guard; manager context is the
            // credential-free origin, never a path/query/fragment or userinfo-bearing URL.
            if (supported_site)
                query.addQueryItem(QStringLiteral("site"), qstring_from_ak_string(origin.serialize()));
            if (create)
                query.addQueryItem(QStringLiteral("new"), is_style ? QStringLiteral("style") : QStringLiteral("script"));
            else if (installation_id.has_value())
                query.addQueryItem(QStringLiteral("edit"), qstring_from_ak_string(*installation_id));
            target.setQuery(query);
            auto target_string = ak_string_from_qstring(target.toString());
            auto parsed = URL::Parser::basic_parse(target_string.bytes_as_string_view());
            if (parsed.has_value())
                (void)m_window->try_new_tab_from_url(parsed.release_value(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_current_tab());
        };
        m_site_customizations_popover->on_reload_page = [this] {
            if (view().url().serialize() == m_site_customizations_popover_url)
                view().reload();
        };
    }
    m_site_customizations_popover->update_chrome_style(palette());
    m_site_customizations_popover->set_site(host, url, view().is_private() == WebView::IsPrivate::Yes, supported, m_favicon);
    m_site_customizations_popover->set_activity(m_site_activity_revision, url, m_executed_script_count, m_active_style_count, m_site_activity_complete);
    m_site_customizations_popover->set_reload_required(false);
    m_site_customizations_popover->select_section(emphasize_styles);
    auto* popover_anchor = anchor ? anchor : &site_settings_anchor();
    move_popover_below(*m_site_customizations_popover, *popover_anchor, PopoverAlignment::Leading);
    m_site_customizations_popover->show();
    move_popover_below(*m_site_customizations_popover, *popover_anchor, PopoverAlignment::Leading);
    m_site_customizations_popover->raise();
    if (supported) {
        m_site_customizations_popover->expect_page(0);
        auto request_id = ++m_site_customization_request_id;
        view().request_site_customizations(request_id, m_site_customizations_popover_url, 0);
    }
}

// What the popovers about a site hang from: the site settings button, or the field for a page with no host, which has no
// such button.
QWidget& Tab::site_settings_anchor() const
{
    auto& button = m_location_edit->site_settings_button();
    return button.isVisible() ? button : static_cast<QWidget&>(*m_location_edit);
}

// The rows are read again for the site the panel was opened for; a panel whose tab has moved on to another site closes
// instead, since its rows would be the new site's.
void Tab::refresh_site_settings_popover()
{
    if (!m_site_settings_popover || !m_site_settings_popover_origin.has_value())
        return;
    if (!view().permission_origin().is_same_origin(*m_site_settings_popover_origin)
        || view().url().serialize() != m_site_settings_popover_url) {
        m_site_settings_popover->close();
        return;
    }
    m_site_settings_popover->set_permissions(view().site_permission_rows());
}

void Tab::show_private_session_popover()
{
    if (m_window->is_private() == WebView::IsPrivate::No)
        return;

    if (!m_private_session_popover) {
        m_private_session_popover = new MessagePopover(this, PRIVATE_SESSION_POPOVER_WIDTH, QObject::tr("Start a fresh private session?"),
            QObject::tr("This closes all private windows and deletes history and other site data from the current private browsing session."),
            MessagePopover::Action { QObject::tr("Cancel"), {} }, { QObject::tr("Start fresh session"), [] { Application::the().restart_private_browsing_session(); } });
    }

    m_private_session_popover->update_chrome_style(palette());
    position_private_session_popover();
    m_private_session_popover->show();
    position_private_session_popover();
    m_private_session_popover->raise();
}

void Tab::position_private_session_popover()
{
    if (!m_private_session_popover)
        return;

    m_private_session_popover->adjustSize();

    move_popover_below(*m_private_session_popover, m_window->ladybird_button(), PopoverAlignment::Leading, m_window->ladybird_button().tile_rect());
}

FindInPageWidget& Tab::ensure_find_in_page()
{
    if (!m_find_in_page) {
        m_find_in_page = new FindInPageWidget(this, m_view);
        m_view->add_floating_surface(*m_find_in_page, WebContentView::FloatingSurfaceStay::UntilDismissed);
        m_find_in_page->setVisible(false);
    }
    return *m_find_in_page;
}

void Tab::show_find_in_page()
{
    auto& find_in_page = ensure_find_in_page();
    find_in_page.setVisible(true);
    find_in_page.focus_search_field();
}

void Tab::find_previous()
{
    ensure_find_in_page().find_previous();
}

void Tab::find_next()
{
    ensure_find_in_page().find_next();
}

bool Tab::has_pending_close_request() const
{
    return is_loaded() && m_page_dialogs->has_pending_close_request();
}

void Tab::request_close(Function<void(Tab&, CloseDecision)> on_decision)
{
    // A retry can force an unresponsive page closed, but must not bypass a visible prompt or resume the batch.
    if (m_on_close_decision && m_page_dialogs->is_asking_user_to_leave())
        return;
    clear_close_decision_callback();

    m_window->cancel_window_close_preflight();

    // Ask the Hub directly so an unresponsive page cannot stall the batch.
    Function<void(bool)> on_preflight;
    if (on_decision) {
        on_preflight = [tab = QPointer { this }, generation = m_close_generation](bool approved) {
            if (!tab || generation != tab->m_close_generation || !tab->has_pending_close_request())
                return;
            if (approved) {
                tab->view().prepare_for_immediate_close();
                tab->view().on_close();
                return;
            }
            auto on_decision = AK::move(tab->m_on_close_decision);
            tab->m_page_dialogs->cancel_close_preflight();
            if (on_decision)
                on_decision(*tab, CloseDecision::Interrupted);
        };
    }
    if (is_loaded() && !m_page_dialogs->request_close(AK::move(on_preflight)))
        m_on_close_decision = AK::move(on_decision);
    else if (on_decision)
        on_decision(*this, CloseDecision::Approved);
    else
        m_window->definitely_close_tab(tab_index());
}

void Tab::request_window_close_preflight(Function<void(bool)> on_complete, bool allow_background_prompt)
{
    if (!is_loaded()) {
        on_complete(true);
        return;
    }

    if (m_has_started_first_load) {
        m_page_dialogs->request_close_preflight(AK::move(on_complete), allow_background_prompt);
        return;
    }

    // An extension can remove a window as soon as windows.create() resolves, before its
    // first load starts. If it starts during the check, ask the page again before closing.
    // Never retry a refusal or a check that a later close request has superseded.
    m_checking_initial_document = true;
    m_page_dialogs->request_close_preflight([tab = QPointer { this }, generation = m_close_generation, allow_background_prompt, on_complete = AK::move(on_complete)](bool approved) mutable {
        if (tab) {
            if (generation != tab->m_close_generation)
                return;
            tab->m_checking_initial_document = false;
            if (approved && tab->m_has_started_first_load) {
                tab->request_window_close_preflight(AK::move(on_complete), allow_background_prompt);
                return;
            }
        }
        on_complete(approved);
    }, allow_background_prompt);
}

bool Tab::is_window_close_preflight_current() const
{
    return !is_loaded() || m_page_dialogs->is_close_preflight_current();
}

void Tab::cancel_window_close_preflight()
{
    // Dismissing a prompt on behalf of the window must not resume a tab close.
    m_checking_initial_document = false;
    clear_close_decision_callback();
    if (is_loaded())
        m_page_dialogs->cancel_close_preflight();
}

Function<void()> Tab::prepare_for_window_close()
{
    if (!is_loaded())
        return [] { };

    m_window_is_closing = true;
    m_on_close_decision = {};
    return m_page_dialogs->prepare_for_close();
}

}
