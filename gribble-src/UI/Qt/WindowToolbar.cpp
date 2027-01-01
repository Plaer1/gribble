/*
 * Copyright (c) 2022, Andreas Kling <andreas@ladybird.org>
 * Copyright (c) 2022, Matthew Costa <ucosty@gmail.com>
 * Copyright (c) 2024, Jamie Mansfield <jmansfield@cadixdev.org>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/JsonArray.h>
#include <AK/GenericShorthands.h>
#include <AK/kmalloc.h>
#include <LibURL/InternalURLs.h>
#include <LibWebView/Application.h>
#include <LibWebView/SearchEngine.h>
#include <LibURL/Parser.h>
#include <LibWebView/CrashReportOutbox.h>
#include <LibWebView/WebCompatReport.h>
#include <UI/Qt/DownloadDrag.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserCommandDispatcher.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeLayout.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/ContextMenus.h>
#include <UI/Qt/DownloadPresentation.h>
#include <UI/Qt/ElidedLabel.h>
#include <UI/Qt/ExtensionPopover.h>
#include <UI/Qt/FeedbackPopover.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/LadybirdButton.h>
#include <UI/Qt/LocationEdit.h>
#if defined(AK_OS_MACOS)
#    include <UI/Qt/MacWindow.h>
#endif
#include <UI/Qt/Menu.h>
#include <UI/Qt/Motion.h>
#include <UI/Qt/PerformanceMonitorWidget.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/RemoteDownloads.h>
#include <UI/Qt/SiteCustomizationsButton.h>
#include <UI/Qt/SuggestionProvider.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Theme.h>
#include <UI/Qt/TorrentPicker.h>
#include <UI/Qt/WebContentView.h>
#if defined(USE_DIRECTX)
#    include <UI/Qt/FloatingSurfaceLayer.h>
#endif
#include <UI/Qt/WindowControlButton.h>
#include <UI/Qt/OpenClankAccents.h>
#include <UI/Qt/WindowToolbar.h>

#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QCompleter>
#include <QDesktopServices>
#include <QDynamicPropertyChangeEvent>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QBoxLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QIcon>
#include <QLineEdit>
#include <QLocale>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QStringList>
#include <QStringListModel>
#include <QStatusBar>
#include <QScrollBar>
#include <QStyleOptionToolButton>
#include <QStylePainter>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <QWidgetAction>
#include <QWindow>

namespace Ladybird {

static Web::HTML::ActivateTab activate_tab_for_modifiers(Qt::KeyboardModifiers modifiers)
{
    return modifiers.testFlag(Qt::ShiftModifier) ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No;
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

    Function<void(Web::HTML::ActivateTab)> on_open_in_new_tab;

    // NB: A style sheet that sets a button's minimum size resets it when the button is polished again, so the button
    //     keeps the size as its size hint as well.
    void set_size(QSize size)
    {
        m_size = size;
        setFixedSize(size);
    }

    virtual QSize sizeHint() const override { return m_size.isValid() ? m_size : QToolButton::sizeHint(); }

    bool click_opens_in_new_tab() const
    {
        return can_open_in_new_tab() && QApplication::keyboardModifiers().testFlag(Qt::ControlModifier);
    }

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
    virtual bool can_open_in_new_tab() const { return static_cast<bool>(on_open_in_new_tab); }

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
                auto radius = Theme::chrome_corner_radius(ChromeStyle::CONTROL_FRAME_RADIUS);
                painter.drawRoundedRect(QRectF(rect()), radius, radius);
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
        if (event->button() == Qt::MiddleButton && can_open_in_new_tab())
            event->accept();
        else
            QToolButton::mousePressEvent(event);
    }

    virtual void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::MiddleButton && can_open_in_new_tab()) {
            if (rect().contains(event->position().toPoint()))
                on_open_in_new_tab(activate_tab_for_modifiers(event->modifiers()));
            event->accept();
        } else {
            QToolButton::mouseReleaseEvent(event);
        }
    }

    // QToolButton triggers its default action from here, once a click has completed.
    virtual void nextCheckState() override
    {
        if (click_opens_in_new_tab()) {
            on_open_in_new_tab(activate_tab_for_modifiers(QApplication::keyboardModifiers()));
            return;
        }
        QToolButton::nextCheckState();
    }

private:
    QSize m_size;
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

// The reload button becomes a stop button while the page loads. So that one click does not do what the user did not aim
// at, a stop button under the pointer stays until the pointer leaves or a short delay passes, and a click within the
// double-click interval of a click on the other action is ignored, so a double-click does not stop the reload it
// started or reload the page it stopped. The
// reload action stays attached to the button while it shows stop, so its shortcuts still work during a load. Like the
// back and forward buttons, it moves only when clicked: a load started or stopped otherwise changes its icon at once.
class ReloadButton final : public ToolbarButton {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit ReloadButton(QWidget* parent)
        : ToolbarButton(parent)
    {
        QObject::connect(&m_morph, &QVariantAnimation::valueChanged, this, [this](QVariant const& value) {
            m_morph_progress = value.toReal();
            update();
        });

        // NB: A coarse timer can fire early, and show the stop icon for a load that ends just inside the delay.
        m_morph_delay_timer.setSingleShot(true);
        m_morph_delay_timer.setTimerType(Qt::PreciseTimer);
        m_morph_delay_timer.setInterval(MORPH_DELAY_MS);
        QObject::connect(&m_morph_delay_timer, &QTimer::timeout, this, [this] {
            show_stop_mode();
            if (m_load_was_started_by_click)
                morph_to(1);
            else
                show_morph_at(1);
        });

        m_last_click_timer.setSingleShot(true);
        m_last_click_timer.setInterval(QApplication::doubleClickInterval());

        m_stop_to_reload_timer.setSingleShot(true);
        m_stop_to_reload_timer.setInterval(STOP_TO_RELOAD_DELAY_MS);
        QObject::connect(&m_stop_to_reload_timer, &QTimer::timeout, this, [this] {
            change_mode(m_intended_mode, ForceChange::Yes);
        });

        // NB: A stop click that arrives after the load ended has nothing to stop, so show the reload button right away.
        QObject::connect(this, &QToolButton::clicked, this, [this] {
            if (m_visible_mode == Mode::Stop)
                change_mode(m_intended_mode, ForceChange::Yes);
        });
    }

    void set_actions(QAction& reload_action, QAction& reload_bypassing_cache_action, QAction& stop_action)
    {
        m_reload_action = &reload_action;
        m_reload_bypassing_cache_action = &reload_bypassing_cache_action;
        m_stop_action = &stop_action;
    }

    void set_loading(bool is_loading)
    {
        change_mode(is_loading ? Mode::Stop : Mode::Reload, ForceChange::No);
    }

    // Another tab's state is shown as it stands, without the motion of a change.
    void show_loading_at_once(bool is_loading)
    {
        m_morph_delay_timer.stop();
        show_morph_at(is_loading ? 1 : 0);
        m_last_click_timer.stop();
        m_reload_click_is_pending = false;
        m_stop_was_clicked = false;
        m_stop_to_reload_timer.stop();
        m_intended_mode = m_visible_mode = is_loading ? Mode::Stop : Mode::Reload;
        setDefaultAction(is_loading ? m_stop_action : m_reload_action);
        update();
    }

protected:
    virtual bool can_open_in_new_tab() const override
    {
        return m_visible_mode == Mode::Reload && ToolbarButton::can_open_in_new_tab();
    }

    virtual void leaveEvent(QEvent* event) override
    {
        ToolbarButton::leaveEvent(event);
        change_mode(m_intended_mode, ForceChange::Yes);
    }

    // A Shift-click on the reload button reloads bypassing the HTTP cache, and one on the stop button stops the load as
    // any other click there does.
    virtual void nextCheckState() override
    {
        // NB: Only a click that reaches an action counts, so a press released outside the button does not animate it.
        //     During the morph delay the button is still the reload button, but it is about to be the stop button, so
        //     the second click of a double-click on reload is ignored there too.
        //     A click that opens a new tab acts on no load here, so it neither counts nor is ignored.
        auto opens_in_new_tab = click_opens_in_new_tab();
        auto clicked_mode = m_visible_mode == Mode::Stop || m_morph_delay_timer.isActive() ? Mode::Stop : Mode::Reload;
        if (!opens_in_new_tab && m_last_click_timer.isActive() && clicked_mode != m_last_clicked_mode)
            return;
        if (m_visible_mode == Mode::Stop)
            m_stop_was_clicked = true;
        if (!opens_in_new_tab) {
            m_last_clicked_mode = m_visible_mode;
            m_last_click_timer.start();
            m_reload_click_is_pending = m_visible_mode == Mode::Reload;
        }
        if (m_visible_mode == Mode::Reload && !opens_in_new_tab && QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier)) {
            m_reload_bypassing_cache_action->trigger();
            return;
        }
        ToolbarButton::nextCheckState();
    }

private:
    static constexpr int STOP_TO_RELOAD_DELAY_MS = 1000;
    static constexpr int MORPH_DURATION_MS = 400;
    static constexpr int MORPH_DELAY_MS = 100;

    enum class Mode {
        Reload,
        Stop,
    };

    enum class ForceChange {
        No,
        Yes,
    };

    void change_mode(Mode mode, ForceChange force_change)
    {
        // NB: A stop click belongs to the load it stopped, not to one that starts while the stop button is held.
        if (mode == Mode::Stop && m_intended_mode == Mode::Reload)
            m_stop_was_clicked = false;
        m_intended_mode = mode;

        // NB: The stop button is held under the pointer only once it shows stop; a morph toward it still turns back.
        auto change_is_safe = mode == Mode::Stop || m_visible_mode != Mode::Stop || m_morph.state() == QAbstractAnimation::Running;
        if (force_change == ForceChange::Yes || !underMouse() || change_is_safe) {
            m_stop_to_reload_timer.stop();
            // A load that ends within a moment never turns the button into the stop button: it stays the reload button,
            // action and all, until the delay passes. One that starts while the arrow is still turning back turns it
            // around at once. A morph under way turns back rather than jumping, whatever changed the load.
            if (mode == Mode::Stop) {
                if (m_visible_mode == Mode::Stop || m_morph_delay_timer.isActive())
                    return;
                // NB: A reload click animates the one load it started, not another that starts within the same interval.
                m_load_was_started_by_click = m_reload_click_is_pending && m_last_click_timer.isActive();
                m_reload_click_is_pending = false;
                if (m_morph_progress > 0) {
                    show_stop_mode();
                    morph_to(1);
                } else {
                    m_morph_delay_timer.start();
                }
                return;
            }
            m_morph_delay_timer.stop();
            if (m_stop_was_clicked || m_morph.state() == QAbstractAnimation::Running)
                morph_to(0);
            else
                show_morph_at(0);
            m_stop_was_clicked = false;
            m_visible_mode = Mode::Reload;
            setDefaultAction(m_reload_action);
            return;
        }

        if (m_visible_mode == Mode::Stop && !m_stop_to_reload_timer.isActive())
            m_stop_to_reload_timer.start();
    }

    void show_stop_mode()
    {
        m_stop_was_clicked = false;
        m_visible_mode = Mode::Stop;
        setDefaultAction(m_stop_action);
    }

    // The arrow morphs into the stop icon as a load starts, and back as it ends. A change partway through turns back
    // from where the morph is, at the same pace.
    void morph_to(qreal target)
    {
        if (SystemAppearance::prefers_reduced_motion() || !isVisible()) {
            show_morph_at(target);
            return;
        }
        auto duration = qRound(MORPH_DURATION_MS * abs(target - m_morph_progress));
        if (duration <= 0) {
            show_morph_at(target);
            return;
        }
        m_morph.stop();
        m_morph.setStartValue(m_morph_progress);
        m_morph.setEndValue(target);
        m_morph.setDuration(duration);
        m_morph.start();
    }

    void show_morph_at(qreal progress)
    {
        m_morph.stop();
        m_morph_progress = progress;
        update();
    }

    virtual void paintEvent(QPaintEvent* event) override
    {
        auto shows_action_icon = m_morph.state() != QAbstractAnimation::Running
            && m_morph_progress == (m_visible_mode == Mode::Stop ? 1 : 0);
        if (shows_action_icon) {
            ToolbarButton::paintEvent(event);
            return;
        }

        QPainter painter(this);
        ChromeStyle::paint_control_frame(painter, *this);
        QIcon icon;
        if (m_morph_progress <= 0)
            icon = m_reload_action->icon();
        else if (m_morph_progress >= 1)
            icon = m_stop_action->icon();
        else
            icon = create_reload_to_stop_icon(Theme::chrome_palette(*this), ChromeStyle::window_activity(*this), m_morph_progress, iconSize().width());
        icon.paint(&painter, icon_rect(), Qt::AlignCenter, icon_mode());
    }

    QAction* m_reload_action { nullptr };
    QAction* m_reload_bypassing_cache_action { nullptr };
    QAction* m_stop_action { nullptr };
    QVariantAnimation m_morph;
    qreal m_morph_progress { 0 };
    QTimer m_morph_delay_timer;
    bool m_load_was_started_by_click { false };
    bool m_stop_was_clicked { false };
    Mode m_visible_mode { Mode::Reload };
    Mode m_intended_mode { Mode::Reload };
    QTimer m_last_click_timer;
    Mode m_last_clicked_mode { Mode::Reload };
    bool m_reload_click_is_pending { false };
    QTimer m_stop_to_reload_timer;
};

static constexpr QSize TOOLBAR_BUTTON_SIZE { 32, 28 };

// The downloads button opens the list of recent downloads. While
// they are under way, a ring around it fills as they progress, or turns while their progress is not known. A failed
// download marks it with a dot until the list is looked at.
class DownloadsButton final : public ToolbarButton {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit DownloadsButton(QWidget* parent)
        : ToolbarButton(parent)
    {
        setObjectName("LadybirdDownloadsButton");
        setAccessibleName(QObject::tr("Downloads"));
        // NB: The button stays checked while the list of downloads is open.
        setCheckable(true);
        setAutoRaise(true);
        setFocusPolicy(Qt::TabFocus);
        setIconSize({ TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE });
        setFixedSize(TOOLBAR_BUTTON_SIZE);
        setAttribute(Qt::WA_LayoutUsesWidgetRect);

        m_ring_animation.setDuration(ChromeStyle::LOADING_RING_PERIOD_MS);
        m_ring_animation.setStartValue(0.0);
        m_ring_animation.setEndValue(1.0);
        m_ring_animation.setLoopCount(-1);
        QObject::connect(&m_ring_animation, &QVariantAnimation::valueChanged, this, [this] { update(); });

        m_ring_fade.setDuration(RING_FADE_DURATION_MS);
        QObject::connect(&m_ring_fade, &QVariantAnimation::valueChanged, this, [this] { update(); });
        QObject::connect(&m_ring_fade, &QVariantAnimation::finished, this, [this] { update_icon_size(); });

        m_progress_animation.setDuration(PROGRESS_GLIDE_DURATION_MS);
        QObject::connect(&m_progress_animation, &QVariantAnimation::valueChanged, this, [this](QVariant const& value) {
            m_shown_progress = value.toReal();
            update();
        });
    }

    void set_progress(bool downloading, Optional<double> progress)
    {
        if (m_downloading == downloading && m_progress == progress)
            return;
        // The ring fades in as downloads start, and out as they end, showing how far they had got.
        if (m_downloading != downloading) {
            m_ring_fade.stop();
            if (!SystemAppearance::prefers_reduced_motion() && isVisible()) {
                m_ring_fade.setStartValue(downloading ? 0.0 : 1.0);
                m_ring_fade.setEndValue(downloading ? 1.0 : 0.0);
                m_ring_fade.start();
            }
        }
        if (m_downloading && !downloading)
            m_progress_at_end = m_shown_progress;
        // The ring glides to each new amount rather than jumping to it.
        m_progress_animation.stop();
        if (progress.has_value() && downloading) {
            if (!m_downloading || !m_progress.has_value() || SystemAppearance::prefers_reduced_motion()) {
                m_shown_progress = *progress;
            } else {
                m_progress_animation.setStartValue(m_shown_progress);
                m_progress_animation.setEndValue(*progress);
                m_progress_animation.start();
            }
        }
        m_downloading = downloading;
        m_progress = progress;
        auto should_turn = downloading && !progress.has_value() && isVisible();
        if (should_turn && m_ring_animation.state() != QAbstractAnimation::Running)
            m_ring_animation.start();
        else if (!should_turn)
            m_ring_animation.stop();
        update_icon_size();
        update();
    }

    void set_needs_attention(bool needs_attention)
    {
        if (m_needs_attention == needs_attention)
            return;
        m_needs_attention = needs_attention;
        update();
    }

private:
    // The arrow shrinks while the ring is around it, so that it keeps clear of the ring.
    void update_icon_size()
    {
        auto ring_is_shown = m_downloading || m_ring_fade.state() == QAbstractAnimation::Running;
        auto size = ring_is_shown ? ICON_SIZE_WITHIN_RING : TOOLBAR_ICON_SIZE;
        if (iconSize().width() != size)
            setIconSize({ size, size });
    }

    virtual void paintEvent(QPaintEvent* event) override
    {
        ToolbarButton::paintEvent(event);

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        auto palette = Theme::chrome_palette(*this);
        // NB: The arrow is drawn around the middle of the icon grid at 7.5, half a unit above and left of the middle of
        //     the icon, so the ring is centered on it there.
        auto grid_offset = 0.5 * iconSize().width() / CHROME_ICON_CANVAS_SIZE;
        auto center = QRectF(icon_rect()).center() - QPointF(grid_offset, grid_offset);
        auto ring_is_fading = m_ring_fade.state() == QAbstractAnimation::Running;
        if (m_downloading || ring_is_fading) {
            painter.save();
            if (ring_is_fading)
                painter.setOpacity(m_ring_fade.currentValue().toReal());
            auto progress = m_downloading ? (m_progress.has_value() ? Optional<double> { m_shown_progress } : Optional<double> {}) : m_progress_at_end;
            if (progress.has_value())
                ChromeStyle::paint_progress_ring(painter, palette, center, *progress);
            else
                ChromeStyle::paint_loading_ring(painter, palette, center, ChromeStyle::LoadingRingSize::ToolbarButton);
            painter.restore();
        }
        if (m_needs_attention) {
            QPointF dot_center { width() - 7.0, 6.0 };
            painter.setPen(Qt::NoPen);
            painter.setBrush(Theme::chrome(palette).toolbar);
            painter.drawEllipse(dot_center, 5.5, 5.5);
            painter.setBrush(Theme::chrome(palette).warning);
            painter.drawEllipse(dot_center, 3.5, 3.5);
        }
        if (hasFocus()) {
            // The focus ring is drawn around the given rectangle, so this leaves room for it within the button.
            ChromeStyle::paint_focus_ring(painter, QRectF(rect()).adjusted(3, 3, -3, -3), ChromeStyle::CONTROL_FRAME_RADIUS - 3);
        }
    }

    static constexpr int RING_FADE_DURATION_MS = 200;
    static constexpr int PROGRESS_GLIDE_DURATION_MS = 300;
    static constexpr int ICON_SIZE_WITHIN_RING = 14;

    bool m_downloading { false };
    Optional<double> m_progress;
    Optional<double> m_progress_at_end;
    double m_shown_progress { 0 };
    QVariantAnimation m_progress_animation;
    bool m_needs_attention { false };
    QVariantAnimation m_ring_animation;
    QVariantAnimation m_ring_fade;
};

// The feedback button ends the toolbar of builds that are still being tested, and opens the ways to send feedback. A
// dot marks it while crash reports wait to be reviewed.
class FeedbackButton final : public ToolbarButton {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit FeedbackButton(QWidget* parent)
        : ToolbarButton(parent)
    {
        setObjectName("LadybirdFeedbackButton");
        setToolTip(QObject::tr("Send feedback"));
        setAccessibleName(QObject::tr("Send feedback"));
        // NB: The button stays checked while the popover is open.
        setCheckable(true);
        setAutoRaise(true);
        setFocusPolicy(Qt::NoFocus);
        setIconSize({ TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE });
        setFixedSize(TOOLBAR_BUTTON_SIZE);
        setAttribute(Qt::WA_LayoutUsesWidgetRect);

        m_dot_animation.setDuration(Motion::BASE);
        m_dot_animation.setEasingCurve(Motion::enter_easing());
        m_dot_animation.setStartValue(0.0);
        m_dot_animation.setEndValue(1.0);
        QObject::connect(&m_dot_animation, &QVariantAnimation::valueChanged, this, [this](QVariant const& value) {
            m_dot_scale = value.toDouble();
            update();
        });
    }

    void set_crash_reports_waiting(bool crash_reports_waiting)
    {
        if (m_crash_reports_waiting == crash_reports_waiting)
            return;
        m_crash_reports_waiting = crash_reports_waiting;
        setAccessibleName(crash_reports_waiting ? QObject::tr("Send feedback, crash reports waiting") : QObject::tr("Send feedback"));

        // A dot that is already there when a window opens was not just earned, so it does not animate.
        m_dot_animation.stop();
        m_dot_scale = 1;
        if (crash_reports_waiting && isVisible() && !SystemAppearance::prefers_reduced_motion()) {
            m_dot_scale = 0;
            m_dot_animation.start();
        }
        update();
    }

private:
    virtual void paintEvent(QPaintEvent* event) override
    {
        ToolbarButton::paintEvent(event);
        if (!m_crash_reports_waiting)
            return;

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        auto palette = Theme::chrome_palette(*this);
        QPointF dot_center { width() - 9.5, 7.5 };
        painter.setPen(Qt::NoPen);
        painter.setBrush(Theme::chrome(palette).toolbar);
        painter.drawEllipse(dot_center, 5.5 * m_dot_scale, 5.5 * m_dot_scale);
        // NB: In the icon's color, the dot would fuse with the glyph it sits on.
        painter.setBrush(ChromeStyle::crash_reports_dot_color(palette));
        painter.drawEllipse(dot_center, 3.5 * m_dot_scale, 3.5 * m_dot_scale);
    }

    bool m_crash_reports_waiting { false };
    QVariantAnimation m_dot_animation;
    qreal m_dot_scale { 1 };
};

template<typename ButtonType = ToolbarButton>
static ButtonType* create_toolbar_button(QWidget& parent, QAction& action)
{
    auto* button = new ButtonType(&parent);
    button->setDefaultAction(&action);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setIconSize({ TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE });
    button->setFixedSize(TOOLBAR_BUTTON_SIZE);
    // NB: The platform style pads tool buttons for its own frame, which would space them further apart than the design.
    button->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    // FIXME: In Menu.cpp, we set the initial visibility of the action before we've associated it with this QToolButton.
    //        It would be nicer if we didn't have to do this here.
    button->setVisible(action.isVisible());

    return button;
}

// The buttons in the toolbar sit close together, while the address field keeps a wider gap on either side.
static constexpr int TOOLBAR_SPACING = 2;
// Shrinkable padding on both sides of the address field (after reload, before downloads): 48px
// when there is room (~2-3x the site-customizations button), shrinking to 0
// under pressure instead of squeezing the buttons.
static constexpr int FIELD_TRAILING_GAP_WIDTH = 48;
// The separator after the collapsed sidebar's buttons keeps a little more room on either side.
static constexpr int SIDEBAR_SLOT_SEPARATOR_MARGIN = 6;
// NB: The address field is inset from its slot; a matching FIELD_TRAILING_GAP spacer sits before it, so the
//     reload button and the downloads button see the same room around the field.
static constexpr int TOOLBAR_LOCATION_EDIT_MARGIN = 6;
// The address field's focus ring reaches 3 px past its edge. With the toolbar's spacing, this room also puts the
// downloads button 6 px after the field.
static constexpr int TOOLBAR_LOCATION_FOCUS_RING_ROOM = 4;
static constexpr int UPDATE_POPOVER_WIDTH = 400;
// The logomark is shorter than its tile, which only shows under the pointer.
static constexpr int UPDATE_POPOVER_LADYBIRD_TILE_OVERLAP = 4;

// A private window shows its own icon. Other windows show the tile that suits the theme.
static QIcon update_popover_icon(WebView::IsPrivate is_private)
{
    if (is_private == WebView::IsPrivate::Yes)
        return QIcon(":/Icons/ladybird-private.png");
    return QIcon(Theme::is_dark() ? ":/Icons/ladybird-dark.png" : ":/Icons/ladybird.png");
}
// In the open sidebar, the navigation buttons have a row of their own, above the address field, and the toolbar's other
// buttons sit in a footer at its bottom.
static constexpr QSize SIDEBAR_NAVIGATION_BUTTON_SIZE { 26, 28 };
// Back, forward and reload, and the home button when it is shown.
static constexpr int NAVIGATION_BUTTON_COUNT = 3;
static constexpr int SIDEBAR_FIELD_TOP_MARGIN = 4;
static constexpr int SIDEBAR_FIELD_BOTTOM_MARGIN = 8;
static constexpr int SIDEBAR_FOOTER_HEIGHT = 40;
// NB: The container draws the line under the toolbar along its bottom edge, below the toolbar's full height.
static constexpr int TOOLBAR_BOTTOM_LINE_HEIGHT = 1;
static constexpr int OPEN_CLANK_BRAND_BAND_HEIGHT = 4;

class OpenClankBrandBand final : public QWidget {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit OpenClankBrandBand(QWidget* parent)
        : QWidget(parent)
    {
    }

protected:
    virtual void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        auto boundary_1 = width() * 82 / 100;
        auto boundary_2 = width() * 88 / 100;
        auto boundary_3 = width() * 92 / 100;
        auto boundary_4 = width() * 96 / 100;
        painter.fillRect(QRect(0, 0, boundary_1, height()), QColor::fromRgb(open_clank_accents[0]));
        painter.fillRect(QRect(boundary_1, 0, boundary_2 - boundary_1, height()), QColor::fromRgb(open_clank_accents[1]));
        painter.fillRect(QRect(boundary_2, 0, boundary_3 - boundary_2, height()), QColor::fromRgb(open_clank_accents[2]));
        painter.fillRect(QRect(boundary_3, 0, boundary_4 - boundary_3, height()), QColor::fromRgb(open_clank_accents[3]));
        painter.fillRect(QRect(boundary_4, 0, width() - boundary_4, height()), QColor::fromRgb(open_clank_accents[4]));
    }
};
static constexpr int PERFORMANCE_MONITOR_ROW_MARGIN = 2;
// The address field and its suggestions are one surface. While it lists suggestions, the field grows downward into it,
// as wide as the field in a toolbar row, but no narrower than the minimum, and this wide over the page in the sidebar. It
// stays this far from the window's edge.
static constexpr int FIELD_PANEL_WIDTH = 600;
static constexpr int FIELD_PANEL_MINIMUM_WIDTH = 100;
static constexpr int FIELD_PANEL_WINDOW_MARGIN = 8;
// A line inset this far from the surface's sides sets the suggestions apart from the field, and the list has this much
// room around it.
static constexpr int FIELD_PANEL_DIVIDER_INSET = 8;
static constexpr int FIELD_PANEL_LIST_VERTICAL_PADDING = 6;
static constexpr int FIELD_PANEL_LIST_HORIZONTAL_PADDING = 3;

// The address field floats over its place in the toolbar, in a panel that stacks above the page and the sidebar, so that
// it can grow over the page while the field keeps the keyboard focus. On macOS, the panel is a native child of the
// window. On Windows, it is shown in a layer of the window's composition tree. Elsewhere, the page steps aside while the
// panel is grown, and Qt paints them both.
class FieldPanel final : public QWidget {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit FieldPanel(QWidget& window)
        : QWidget(&window)
    {
        setObjectName("LadybirdFieldPanel");
#if defined(AK_OS_MACOS)
        setAttribute(Qt::WA_DontCreateNativeAncestors);
        setAttribute(Qt::WA_NativeWindow);
#elif defined(USE_DIRECTX)
        m_layer = new FloatingSurfaceLayer(*this, nullptr, 0);
#endif
    }

    bool is_expanded() const { return m_expanded; }
    void set_expanded(bool expanded)
    {
        if (m_expanded == expanded)
            return;
        m_expanded = expanded;
        // The surface casts the shadow of a popover, and the field's focus ring goes around all of it.
        if (expanded)
            m_shadow = &cast_floating_shadow(*this, Theme::chrome_corner_radius(ChromeStyle::LOCATION_EDIT_CORNER_RADIUS), FloatingShadowTone::FollowTheme, FloatingShadowKind::FocusedField);
        else
            delete m_shadow.data();
#if defined(USE_DIRECTX)
        m_layer->set_shadow(m_shadow);
#endif
        round_corners();
        update();
    }

    void set_in_sidebar(bool in_sidebar)
    {
        if (m_in_sidebar == in_sidebar)
            return;
        m_in_sidebar = in_sidebar;
        update();
    }

    void set_suggestions_area(QWidget& suggestions_area) { m_suggestions_area = &suggestions_area; }

    void round_corners()
    {
#if defined(AK_OS_MACOS)
        // Asking for the native view would create the window's native window, even while the window is still being built.
        if (!internalWinId())
            return;
        if (m_expanded)
            round_appkit_view_corners(*this, Theme::chrome_corner_radius(ChromeStyle::LOCATION_EDIT_CORNER_RADIUS), Qt::transparent);
        else
            round_appkit_view_corners(*this, 0, Qt::transparent);
#elif defined(USE_DIRECTX)
        m_layer->set_corner_radius(m_expanded ? Theme::chrome_corner_radius(ChromeStyle::LOCATION_EDIT_CORNER_RADIUS) : 0);
#endif
    }

private:
    virtual bool event(QEvent* event) override
    {
        if (event->type() == QEvent::WinIdChange)
            round_corners();
        return QWidget::event(event);
    }

    virtual void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        // At rest, the panel is the toolbar or the sidebar under the field.
        auto const& chrome = Theme::chrome(*this);
        if (!m_expanded) {
            painter.fillRect(rect(), m_in_sidebar ? chrome.sidebar : chrome.toolbar);
            return;
        }
#if defined(AK_OS_MACOS)
        // NB: The view rounds its corners itself (see round_corners()). Every pixel is painted, as one that isn't shows
        //     whatever was last drawn behind the native view.
        painter.fillRect(rect(), chrome.field_focused);
#else
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(chrome.field_focused);
        auto radius = Theme::chrome_corner_radius(ChromeStyle::LOCATION_EDIT_CORNER_RADIUS);
        painter.drawRoundedRect(QRectF(rect()), radius, radius);
#endif
        if (m_suggestions_area)
            painter.fillRect(QRect(FIELD_PANEL_DIVIDER_INSET, m_suggestions_area->y(), width() - (2 * FIELD_PANEL_DIVIDER_INSET), 1), Theme::panel(*this).separator_soft);
    }

    bool m_expanded { false };
    bool m_in_sidebar { false };
    QPointer<QWidget> m_shadow;
    QPointer<QWidget> m_suggestions_area;
#if defined(USE_DIRECTX)
    FloatingSurfaceLayer* m_layer { nullptr };
#endif
};

// NB: Window controls run to the window's edge. Without them, the address field ends the toolbar, and the room for its
//     focus ring takes the place of some of the toolbar's margin.
static int toolbar_left_margin(bool has_custom_window_controls)
{
    return has_custom_window_controls ? 0 : TOOLBAR_HORIZONTAL_MARGIN;
}

static constexpr int toolbar_right_margin(bool has_custom_window_controls)
{
    return has_custom_window_controls ? 0 : TOOLBAR_HORIZONTAL_MARGIN - TOOLBAR_LOCATION_FOCUS_RING_ROOM;
}
static constexpr int DOWNLOADS_POPOVER_WIDTH = 380;
static constexpr size_t DOWNLOADS_POPOVER_FULLY_VISIBLE_ROWS = 3;
// Drag-resize bounds for the downloads popover; the Hub's toolbarPopoverHeight preference shares them.
static constexpr int DOWNLOADS_POPOVER_MIN_HEIGHT = 150;
static constexpr int DOWNLOADS_POPOVER_MAX_HEIGHT = 1200;
static constexpr int DOWNLOAD_LINK_CLICK_GRACE_PERIOD_MS = 1000;

// A small page with the file's extension on it.
class DownloadFileIcon final : public QWidget {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit DownloadFileIcon(QWidget* parent)
        : QWidget(parent)
    {
        setFixedSize(28, 34);
    }

    void set_extension(QString extension)
    {
        m_extension = extension.toUpper().left(4);
        update();
    }

private:
    virtual void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        auto const& panel = Theme::panel();
        painter.setBrush(panel.page);
        painter.setPen(QPen(panel.separator, 1));
        auto radius = Theme::chrome_corner_radius(4);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

        auto font = this->font();
        font.setPixelSize(8);
        font.setWeight(QFont::Bold);
        painter.setFont(font);
        painter.setPen(panel.muted);
        painter.drawText(rect().adjusted(0, 0, 0, -4), Qt::AlignHCenter | Qt::AlignBottom, m_extension);
    }

    QString m_extension;
};

static QString compact_download_status(JsonObject const& job, WebView::IsPrivate is_private)
{
    auto state = job.get_string("state"sv);
    if (state == "queued"sv)
        return QObject::tr("Queued");
    if (state == "checking"sv)
        return QObject::tr("Verifying files…");
    if (state == "resolving"sv)
        return QObject::tr("Getting torrent metadata…");
    if (state == "seeding"sv)
        return QObject::tr("Seeding · %1 uploaded").arg(QLocale().formattedDataSize(job.get_integer<qint64>("uploadedSize"sv).value_or(0)));
    if (auto id = job.get_integer<u64>("downloadId"sv); id.has_value()) {
        if (auto download = RemoteDownloads::the().download(*id); download.has_value() && download->is_private == is_private)
            return qstring_from_ak_string(download_status_text(*download));
    }
    if (state == "failed"sv)
        return QObject::tr("Failed");
    if (state == "canceled"sv)
        return QObject::tr("Canceled");
    auto size = QLocale().formattedDataSize(job.get_integer<qint64>("downloadedSize"sv).value_or(0));
    if (state == "paused"sv)
        return QObject::tr("Paused · %1").arg(size);
    if (state == "complete"sv)
        return QObject::tr("Completed · %1").arg(size);
    if (auto speed = job.get_integer<qint64>("bytesPerSecond"sv); speed.value_or(0) > 0)
        return QObject::tr("%1 · %2/s").arg(size, QLocale().formattedDataSize(*speed));
    return size;
}

class DownloadRow final : public QFrame {
public:
    AK_ALLOC_WITH_KMALLOC;

    DownloadRow(JsonObject const& job, WebView::IsPrivate is_private, bool tooltips, Function<void(StringView, String const&)>& act, QWidget* parent)
        : QFrame(parent)
        , m_is_private(is_private)
        , m_download_id(job.get_string("id"sv).value())
        , m_act(act)
    {
        setObjectName("LadybirdDownloadRow");
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        auto* row_layout = new QHBoxLayout(this);
        row_layout->setContentsMargins(10, 8, 6, 8);
        row_layout->setSpacing(12);

        m_file_icon = new DownloadFileIcon(this);
        row_layout->addWidget(m_file_icon, 0, Qt::AlignVCenter);

        auto* details_layout = new QVBoxLayout;
        details_layout->setContentsMargins(0, 0, 0, 0);
        details_layout->setSpacing(5);

        m_file_name_label = new ElidedLabel({}, Qt::ElideMiddle, this);
        m_file_name_label->setObjectName("LadybirdDownloadFileName");
        m_file_name_label->setTextFormat(Qt::PlainText);
        details_layout->addWidget(m_file_name_label);

        m_progress_bar = new QProgressBar(this);
        m_progress_bar->setObjectName("LadybirdDownloadProgress");
        m_progress_bar->setRange(0, 1000);
        m_progress_bar->setTextVisible(false);
        details_layout->addWidget(m_progress_bar);

        m_status_label = new ElidedLabel({}, Qt::ElideRight, this);
        m_status_label->setObjectName("LadybirdDownloadStatus");
        m_status_label->setTextFormat(Qt::PlainText);
        details_layout->addWidget(m_status_label);

        row_layout->addLayout(details_layout, 1);

        auto make_action = [&](ChromeIcon icon, QString const& tooltip, auto callback) {
            auto* button = new ToolbarButton(this);
            button->setObjectName("LadybirdDownloadAction");
            button->setAutoRaise(true);
            button->setIcon(create_chrome_icon(icon, Theme::panel().body));
            button->setIconSize({ 16, 16 });
            button->setFixedSize(28, 28);
            button->setToolTip(tooltip);
            button->setAccessibleName(tooltip);
            button->setFocusPolicy(Qt::TabFocus);
            QObject::connect(button, &QToolButton::clicked, this, [this, callback] { callback(*this); });
            row_layout->addWidget(button, 0, Qt::AlignVCenter);
            return button;
        };

        m_pause_button = make_action(ChromeIcon::Pause, QObject::tr("Pause"), [](DownloadRow& row) {
            row.m_act(row.m_is_paused ? "resume"sv : "pause"sv, row.m_download_id);
        });
        m_cancel_button = make_action(ChromeIcon::Close, QObject::tr("Cancel"), [](DownloadRow& row) {
            row.m_act("cancel"sv, row.m_download_id);
        });
        m_retry_button = make_action(ChromeIcon::Reload, QObject::tr("Retry"), [](DownloadRow& row) {
            row.m_act("retry"sv, row.m_download_id);
        });
        m_torrent_button = make_action(ChromeIcon::Download, QObject::tr("Open torrent…"), [](DownloadRow& row) {
            row.m_act("torrent"sv, row.m_download_id);
        });
#if defined(AK_OS_MACOS)
        auto show_in_folder_name = QObject::tr("Show in Finder");
#elif defined(AK_OS_WINDOWS)
        auto show_in_folder_name = QObject::tr("Show in Explorer");
#else
        auto show_in_folder_name = QObject::tr("Show in Files");
#endif
        m_show_in_folder_button = make_action(ChromeIcon::Folder, show_in_folder_name, [](DownloadRow& row) {
            row.m_act("folder"sv, row.m_download_id);
        });

        (void)update_download(job, tooltips);
    }

    String const& id() const { return m_download_id; }

    bool update_download(JsonObject const& job, bool tooltips)
    {
        VERIFY(job.get_string("id"sv) == m_download_id);
        auto path = qstring_from_ak_string(job.get_string("destination"sv).value_or(String {}));
        auto filename = qstring_from_ak_string(job.get_string("filename"sv).value_or(String {}));
        auto state = job.get_string("state"sv);
        auto complete = state == "complete"sv || state == "seeding"sv;
        m_file_name_label->setText(filename);
        m_file_name_label->setToolTip(tooltips ? path : QString {});
        m_drag_path = complete ? path : QString {};
        m_file_icon->set_extension(QFileInfo(filename).suffix());

        auto status_text = compact_download_status(job, m_is_private);
        if (job.get_string("kind"sv) == "torrent"sv)
            status_text = QObject::tr("Torrent · %1").arg(status_text);
        m_status_label->setText(status_text);
        m_status_label->setToolTip(tooltips ? status_text : QString {});
        auto failed = state == "failed"sv;
        if (m_status_label->property("failed").toBool() != failed) {
            m_status_label->setProperty("failed", failed);
            m_status_label->style()->unpolish(m_status_label);
            m_status_label->style()->polish(m_status_label);
        }

        bool geometry_changed = false;
        auto set_visible = [&](QWidget& widget, bool visible) {
            if (widget.isHidden() == visible) {
                widget.setVisible(visible);
                geometry_changed = true;
            }
        };

        auto is_active = !finished_download(job);
        auto total = job.get_integer<u64>("totalSize"sv).value_or(0);
        set_visible(*m_progress_bar, is_active && !complete && total > 0);
        if (total > 0) {
            auto received = min(total, job.get_integer<u64>("downloadedSize"sv).value_or(0));
            m_progress_bar->setValue(static_cast<int>(1000.0 * received / total));
        }

        m_is_paused = state == "paused"sv;
        m_pause_button->setIcon(create_chrome_icon(m_is_paused ? ChromeIcon::Download : ChromeIcon::Pause, Theme::chrome_palette(*this)));
        m_pause_button->setToolTip(m_is_paused ? QObject::tr("Resume") : QObject::tr("Pause"));
        m_pause_button->setAccessibleName(m_pause_button->toolTip());

        auto can_toggle = m_is_paused ? job.get_bool("canResume"sv).value_or(!job.has("downloadId"sv)) : job.get_bool("canPause"sv).value_or(state == "queued"sv);
        set_visible(*m_pause_button, can_toggle && is_active);
        m_cancel_button->setToolTip(state == "seeding"sv ? QObject::tr("Stop seeding") : QObject::tr("Cancel"));
        m_cancel_button->setAccessibleName(m_cancel_button->toolTip());
        set_visible(*m_cancel_button, is_active);
        set_visible(*m_retry_button, !is_active && job.get_bool("canRetry"sv).value_or((failed || state == "canceled"sv) && m_download_id.bytes_as_string_view().starts_with("queue:"sv)));
        set_visible(*m_torrent_button, complete && !job.get_bool("isDirectory"sv).value_or(false) && filename.endsWith(".torrent", Qt::CaseInsensitive));
        set_visible(*m_show_in_folder_button, complete && !path.isEmpty());

        return geometry_changed;
    }

private:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && !m_drag_path.isEmpty()) {
            m_drag_origin = event->pos();
            event->accept();
            return;
        }
        QFrame::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        m_drag_origin.clear();
        QFrame::mouseReleaseEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (m_drag_origin.has_value() && event->buttons().testFlag(Qt::LeftButton)
            && (event->pos() - *m_drag_origin).manhattanLength() >= QApplication::startDragDistance()) {
            m_drag_origin.clear();
            event->accept();
            drag_download_files({ m_drag_path });
            return;
        }
        QFrame::mouseMoveEvent(event);
    }

    Optional<QPoint> m_drag_origin;
    QString m_drag_path;
    WebView::IsPrivate m_is_private;
    String m_download_id;
    Function<void(StringView, String const&)>& m_act;
    bool m_is_paused { false };
    DownloadFileIcon* m_file_icon { nullptr };
    ElidedLabel* m_file_name_label { nullptr };
    ElidedLabel* m_status_label { nullptr };
    QProgressBar* m_progress_bar { nullptr };
    QToolButton* m_pause_button { nullptr };
    QToolButton* m_cancel_button { nullptr };
    QToolButton* m_retry_button { nullptr };
    QToolButton* m_torrent_button { nullptr };
    QToolButton* m_show_in_folder_button { nullptr };
};

// Drag the bottom grip to resize the downloads popover; the released height is remembered.
class DownloadPopoverResizeHandle final : public QFrame {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit DownloadPopoverResizeHandle(QWidget* parent)
        : QFrame(parent)
    {
        setCursor(Qt::SizeVerCursor);
        setFixedHeight(10);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAttribute(Qt::WA_OpaquePaintEvent, false);
    }

    Function<void()> on_drag_started;
    Function<void(int)> on_dragged;
    Function<void()> on_drag_finished;

protected:
    virtual void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton)
            return;
        m_dragging = true;
        m_drag_start_y = event->globalPosition().toPoint().y();
        m_drag_dy = 0;
        if (on_drag_started)
            on_drag_started();
        event->accept();
    }

    virtual void mouseMoveEvent(QMouseEvent* event) override
    {
        if (!m_dragging)
            return;
        auto dy = event->globalPosition().toPoint().y() - m_drag_start_y;
        if (dy == m_drag_dy)
            return;
        m_drag_dy = dy;
        if (on_dragged)
            on_dragged(dy);
        event->accept();
    }

    virtual void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (!m_dragging)
            return;
        m_dragging = false;
        if (on_drag_finished)
            on_drag_finished();
        event->accept();
    }

    virtual void paintEvent(QPaintEvent* event) override
    {
        QFrame::paintEvent(event);
        QPainter painter(this);
        painter.setPen(Qt::NoPen);
        painter.setBrush(palette().color(QPalette::Mid));
        auto grip_width = 32;
        painter.drawRoundedRect(QRect((width() - grip_width) / 2, (height() - 2) / 2, grip_width, 2), 1, 1);
    }

private:
    bool m_dragging { false };
    int m_drag_start_y { 0 };
    int m_drag_dy { 0 };
};

class DownloadsPopover final : public Popover {
public:
    AK_ALLOC_WITH_KMALLOC;

    DownloadsPopover(WebView::IsPrivate is_private, QWidget* parent)
        : Popover(parent)
        , m_is_private(is_private)
    {
        m_close_timer.setSingleShot(true);
        m_close_timer.setInterval(DOWNLOAD_LINK_CLICK_GRACE_PERIOD_MS);
        QObject::connect(&m_close_timer, &QTimer::timeout, this, &QWidget::close);

        card().setObjectName("LadybirdDownloadsPopover");
        card().setFixedWidth(DOWNLOADS_POPOVER_WIDTH);
        layout()->setContentsMargins(16, 10, 16, 20);
        cast_popover_shadow(card(), 10, 4);

        auto* layout = new QVBoxLayout(&card());
        layout->setContentsMargins(6, 12, 6, 6);
        layout->setSpacing(0);

        auto* header = new QHBoxLayout;
        header->setContentsMargins(10, 0, 6, 6);
        auto* title = new QLabel(QObject::tr("Downloads"), this);
        title->setObjectName("LadybirdDownloadsPopoverTitle");
        header->addWidget(title, 1);
        m_clear_button = new QPushButton(QObject::tr("Clear finished"), this);
        m_clear_button->setObjectName("LadybirdPopoverHeaderButton");
        m_clear_button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
        m_clear_button->setEnabled(false);
        QObject::connect(m_clear_button, &QPushButton::clicked, this, [this] {
            if (on_clear_finished)
                on_clear_finished();
        });
        header->addWidget(m_clear_button);
        layout->addLayout(header);

        m_empty_label = new QLabel(QObject::tr("No downloads"), this);
        m_empty_label->setObjectName("LadybirdDownloadsEmpty");
        m_empty_label->setAlignment(Qt::AlignCenter);
        m_empty_label->setMinimumHeight(80);
        layout->addWidget(m_empty_label);

        m_scroll_area = new QScrollArea(this);
        m_scroll_area->setObjectName("LadybirdDownloadsPopoverScroll");
        m_scroll_area->setFrameShape(QFrame::NoFrame);
        m_scroll_area->setWidgetResizable(true);
        m_scroll_area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_scroll_area->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

        m_rows_widget = new QWidget(m_scroll_area);
        m_rows_widget->setObjectName("LadybirdDownloadsPopoverRows");
        m_rows_widget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        m_rows_layout = new QVBoxLayout(m_rows_widget);
        m_rows_layout->setContentsMargins(0, 0, 0, 0);
        m_rows_layout->setSpacing(0);
        m_rows_layout->setAlignment(Qt::AlignTop);
        m_scroll_area->setWidget(m_rows_widget);
        layout->addWidget(m_scroll_area);

        auto* separator = new QFrame(this);
        separator->setObjectName("LadybirdPopoverSeparator");
        separator->setFixedHeight(1);
        auto* separator_row = new QHBoxLayout;
        separator_row->setContentsMargins(10, 4, 10, 4);
        separator_row->addWidget(separator);
        layout->addLayout(separator_row);

        m_expand_button = new QPushButton(this);
        m_expand_button->setObjectName("LadybirdPopoverRow");
        m_expand_button->setCheckable(true);
        QObject::connect(m_expand_button, &QPushButton::clicked, this, [this] {
            if (m_user_height.has_value()) {
                m_expand_button->setChecked(false);
                m_user_height.clear();
                if (on_height_committed)
                    on_height_committed(0);
            }
            if (on_count_changed)
                on_count_changed();
        });
        layout->addWidget(m_expand_button);

        auto* show_all_button = new QPushButton(QObject::tr("Show all downloads"), this);
        show_all_button->setObjectName("LadybirdPopoverRow");
        QObject::connect(show_all_button, &QPushButton::clicked, this, [this] {
            if (on_open_all_downloads)
                on_open_all_downloads();
        });
        layout->addWidget(show_all_button);

        m_resize_handle = new DownloadPopoverResizeHandle(this);
        layout->addWidget(m_resize_handle);
        m_resize_handle->on_drag_started = [this] {
            m_drag_base_height = preferred_height();
        };
        m_resize_handle->on_dragged = [this](int dy) {
            auto base = m_drag_base_height.value_or(preferred_height());
            m_drag_height = clamp(base + dy, DOWNLOADS_POPOVER_MIN_HEIGHT, DOWNLOADS_POPOVER_MAX_HEIGHT);
            m_expand_button->setChecked(false);
            if (on_height_changed)
                on_height_changed();
        };
        m_resize_handle->on_drag_finished = [this] {
            if (m_drag_height.has_value()) {
                m_user_height = m_drag_height.release_value();
                m_drag_base_height = {};
                if (on_height_committed)
                    on_height_committed(*m_user_height);
            }
        };
    }

    void update_chrome_style(QPalette const& palette)
    {
        setPalette(palette);
        setStyleSheet(ChromeStyle::downloads_popover_style_sheet(palette));
    }


    void collapse() { m_expand_button->setChecked(false); }

    int preferred_height()
    {
        auto minimum = DOWNLOADS_POPOVER_MIN_HEIGHT;
        auto maximum = DOWNLOADS_POPOVER_MAX_HEIGHT;
        if (m_drag_height.has_value())
            return clamp(*m_drag_height, minimum, maximum);
        if (m_user_height.has_value() && !m_expand_button->isChecked())
            return clamp(*m_user_height, minimum, maximum);
        auto content_height = card().layout()->sizeHint().height();
        if (!m_download_rows.is_empty() && m_expand_button->isChecked())
            content_height += m_rows_widget->sizeHint().height() - m_scroll_area->sizeHint().height();
        return clamp(content_height, minimum, maximum);
    }
    void set_takes_keyboard(bool takes_keyboard) { set_leaves_input_to_window(!takes_keyboard); }
    void defer_close() { m_close_timer.start(); }
    void cancel_deferred_close() { m_close_timer.stop(); }

    bool set_downloads(JsonObject const& snapshot)
    {
        auto preferences = snapshot.get_object("preferences"sv);
        auto tooltips = !preferences.has_value() || preferences->get_bool("showTooltips"sv).value_or(true);
        if (preferences.has_value() && !m_drag_height.has_value()) {
            auto height = preferences->get_integer<int>("toolbarPopoverHeight"sv).value_or(0);
            if (height > 0)
                m_user_height = height;
            else
                m_user_height.clear();
        }
        auto const& downloads = snapshot.get_array("jobs"sv).value();
        bool geometry_changed = false;
        m_clear_button->setEnabled(any_of(downloads.values(), [](auto const& entry) {
            return finished_download(entry.as_object());
        }));

        bool can_expand = downloads.size() > compact_download_count;
        if (!can_expand)
            collapse();
        bool expanded = m_expand_button->isChecked();
        bool manually_sized = m_drag_height.has_value() || m_user_height.has_value();
        if (m_expand_button->isHidden() == can_expand) {
            m_expand_button->setVisible(can_expand);
            geometry_changed = true;
        }
        if (can_expand) {
            m_expand_button->setText(expanded || manually_sized ? QObject::tr("Show less")
                                              : QObject::tr("Show latest %1 downloads").arg(min(downloads.size(), expanded_download_count)));
        }
        auto visible_downloads = recent_downloads_for_popover(downloads, expanded || manually_sized ? expanded_download_count : compact_download_count);
        if (!rows_match(visible_downloads)) {
            rebuild_rows(visible_downloads, tooltips);
            geometry_changed = true;
        } else {
            for (size_t i = 0; i < visible_downloads.size(); ++i) {
                if (m_download_rows[i]->update_download(*visible_downloads[i], tooltips))
                    geometry_changed = true;
            }
        }

        auto is_empty = visible_downloads.is_empty();
        auto empty_label_is_visible = !m_empty_label->isHidden();
        if (empty_label_is_visible != is_empty) {
            m_empty_label->setVisible(is_empty);
            geometry_changed = true;
        }
        auto scroll_area_is_visible = !m_scroll_area->isHidden();
        if (scroll_area_is_visible == is_empty) {
            m_scroll_area->setVisible(!is_empty);
            geometry_changed = true;
        }

        return geometry_changed;
    }

    void scroll_to_top()
    {
        m_scroll_area->verticalScrollBar()->setValue(0);
    }

    // The list grows with its downloads up to three of them. Past that, it scrolls with half of the next one in view.
    void fit_rows_in_view(int max_card_height)
    {
        auto expanded = m_expand_button->isChecked();
        if (m_user_height.has_value() || m_drag_height.has_value() || expanded) {
            m_scroll_area->setMinimumHeight(0);
            m_scroll_area->setMaximumHeight(QWIDGETSIZE_MAX);
            auto chrome_height = card().layout()->sizeHint().height();
            if (!m_scroll_area->isHidden())
                chrome_height -= m_scroll_area->sizeHint().height();
            auto remaining = max(0, min(max_card_height, preferred_height()) - chrome_height);
            for (auto* row : m_download_rows) {
                row->ensurePolished();
                row->setVisible(expanded || remaining > 0);
                remaining -= row->sizeHint().height() + m_rows_layout->spacing();
            }
            return;
        }
        for (auto* row : m_download_rows)
            row->show();
        m_rows_widget->ensurePolished();
        auto height = 0;
        for (size_t i = 0; i < min(m_download_rows.size(), DOWNLOADS_POPOVER_FULLY_VISIBLE_ROWS); ++i)
            height += m_download_rows[i]->sizeHint().height();
        if (m_download_rows.size() > DOWNLOADS_POPOVER_FULLY_VISIBLE_ROWS)
            height += m_download_rows[DOWNLOADS_POPOVER_FULLY_VISIBLE_ROWS]->sizeHint().height() / 2;
        m_scroll_area->setFixedHeight(height);

        // On a short screen, the rows give way so that the whole card stays on it.
        auto overflow = card().sizeHint().height() - max_card_height;
        if (overflow > 0)
            m_scroll_area->setFixedHeight(max(height - overflow, 0));
    }

    Function<void(StringView, String const&)> on_action;
    Function<void()> on_clear_finished;
    Function<void()> on_open_all_downloads;
    Function<void()> on_count_changed;
    Function<void()> on_height_changed;
    Function<void(int)> on_height_committed;
    Function<void()> on_window_geometry_change;
    Function<void(QPoint global_position)> on_press_outside;

private:
    virtual void showEvent(QShowEvent* event) override
    {
        Popover::showEvent(event);
        if (windowType() == Qt::ToolTip)
            qApp->installEventFilter(this);
    }

    virtual void hideEvent(QHideEvent* event) override
    {
        qApp->removeEventFilter(this);
        cancel_deferred_close();
        Popover::hideEvent(event);
    }

    virtual bool eventFilter(QObject* watched, QEvent* event) override
    {
        switch (event->type()) {
        case QEvent::MouseButtonPress:
            if (auto* widget = qobject_cast<QWidget*>(watched); widget && widget->window() != this && on_press_outside)
                on_press_outside(static_cast<QMouseEvent*>(event)->globalPosition().toPoint());
            break;
        case QEvent::KeyPress:
            if (static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
                close();
                return true;
            }
            break;
        case QEvent::Move:
        case QEvent::Resize:
            if (watched == parentWidget()->window() && on_window_geometry_change)
                on_window_geometry_change();
            break;
        case QEvent::WindowDeactivate:
        case QEvent::Hide:
            if (watched == parentWidget()->window())
                close_immediately();
            break;
        default:
            break;
        }
        return Popover::eventFilter(watched, event);
    }

    bool rows_match(Vector<JsonObject const*> const& downloads) const
    {
        if (m_download_rows.size() != downloads.size())
            return false;

        for (size_t i = 0; i < downloads.size(); ++i) {
            if (downloads[i]->get_string("id"sv) != m_download_rows[i]->id())
                return false;
        }

        return true;
    }

    void rebuild_rows(Vector<JsonObject const*> const& downloads, bool tooltips)
    {
        clear_rows();
        m_download_rows.ensure_capacity(downloads.size());

        for (auto* download : downloads) {
            auto* row = new DownloadRow(*download, m_is_private, tooltips, on_action, m_rows_widget);
            m_rows_layout->addWidget(row);
            // The popover measures the rows before Qt processes queued show events.
            row->show();
            m_download_rows.append(row);
        }
    }

    void clear_rows()
    {
        while (auto* item = m_rows_layout->takeAt(0)) {
            if (auto* widget = item->widget())
                delete widget;
            delete item;
        }
        m_download_rows.clear();
    }

    WebView::IsPrivate m_is_private;
    QTimer m_close_timer;
    QPushButton* m_clear_button { nullptr };
    QPushButton* m_expand_button { nullptr };
    QLabel* m_empty_label { nullptr };
    QScrollArea* m_scroll_area { nullptr };
    QWidget* m_rows_widget { nullptr };
    QVBoxLayout* m_rows_layout { nullptr };
    Vector<DownloadRow*> m_download_rows;
    DownloadPopoverResizeHandle* m_resize_handle { nullptr };
    Optional<int> m_user_height;
    Optional<int> m_drag_base_height;
    Optional<int> m_drag_height;
};

WindowToolbar::WindowToolbar(WebView::IsPrivate is_private, QWidget* parent)
    : QWidget(parent)
    , WebView::SettingsObserver(Application::settings())
    , m_is_private(is_private)
    , m_search_field_suggestion_provider(make<SuggestionProvider>(is_private, true))
{
    auto& application = Application::the();

    setObjectName("LadybirdToolbarContainer");
    // NB: The style sheet paints the toolbar's background, which a QWidget subclass only draws when asked to.
    setAttribute(Qt::WA_StyledBackground);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    m_toolbar = new QWidget(this);
    m_toolbar->setObjectName("LadybirdNavigationToolbar");
    m_toolbar->setFixedHeight(toolbar_height(false));
    m_toolbar->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);

    m_brand_band = new OpenClankBrandBand(this);
    m_brand_band->setObjectName("LadybirdOpenClankBrandBand");
    m_brand_band->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_brand_band->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_brand_band->setFixedHeight(0);
    m_brand_band->hide();

    auto* toolbar_container_layout = new QVBoxLayout(this);
    m_toolbar_container_layout = toolbar_container_layout;
    m_brand_band_layout = toolbar_container_layout;
    toolbar_container_layout->setSpacing(0);
    toolbar_container_layout->setContentsMargins(0, 0, 0, TOOLBAR_BOTTOM_LINE_HEIGHT);

    m_identity_button = new ToolbarButton(m_toolbar);
    m_identity_button->setObjectName("GribbleIdentityButton");
    m_identity_button->setToolTip(QObject::tr("Switch user agent for this tab"));
    m_identity_button->setAccessibleName(m_identity_button->toolTip());
    m_identity_button->setFocusPolicy(Qt::TabFocus);
    m_identity_button->setAutoRaise(true);
    m_identity_button->setIconSize({ TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE });
    m_identity_button->setFixedSize(TOOLBAR_BUTTON_SIZE);
    m_identity_button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    QObject::connect(m_identity_button, &QToolButton::clicked, this, &WindowToolbar::show_identity_menu);

    m_downloads_button = new DownloadsButton(m_toolbar);
    m_download_refresh_timer = new QTimer(this);
    m_download_refresh_timer->setSingleShot(true);
    m_download_refresh_timer->setInterval(100);
    QObject::connect(m_download_refresh_timer, &QTimer::timeout, this, [this] {
        // Never perform a synchronous Hub request inside a transfer notification.
        if (m_queue_summary.is_empty()) {
            auto ids = browser_window().loaded_download_view_ids();
            if (!ids.is_empty()) {
                JsonObject request;
                request.set("operation"sv, "toolbarSummary"sv);
                request.set("viewId"sv, ids.first());
                auto result = RemoteDownloadCenter::the().request(request);
                if (result.is_object() && result.as_object().get_bool("ok"sv).value_or(false))
                    m_queue_summary = result.as_object();
            }
        }
        update_downloads_button();
        update_downloads_popover();
    });
    m_download_center_observer = RemoteDownloadCenter::the().add_observer([this] {
        auto event = RemoteDownloadCenter::the().last_change();
        if (!event.is_object() || event.as_object().get_bool("isPrivate"sv) != (m_is_private == WebView::IsPrivate::Yes))
            return;
        m_queue_summary = event.as_object().get_object("toolbarSummary"sv).value_or(JsonObject {});
        schedule_downloads_refresh();
    });
    QObject::connect(m_downloads_button, &QToolButton::clicked, this, [this] {
        if (m_downloads_popover && m_downloads_popover->isVisible()) {
            m_downloads_popover->close();
            return;
        }
        m_downloads_button->setChecked(false);
        // The button only has focus if the user reached it with the keyboard.
        show_downloads_popover(m_downloads_button->hasFocus() ? TakesKeyboard::Yes : TakesKeyboard::No);
    });

    if constexpr (has_feedback_button) {
        m_feedback_button = new FeedbackButton(m_toolbar);
        QObject::connect(m_feedback_button, &QToolButton::clicked, this, [this] {
            // NB: The button only stays checked while the popover is open, which showing it sees to.
            m_feedback_button->setChecked(m_feedback_popover && m_feedback_popover->isVisible());
            show_feedback_popover();
        });
    }

    m_extensions_button = new ToolbarButton(m_toolbar);
    m_extensions_button->setObjectName("LadybirdExtensionsButton");
    m_extensions_button->setToolTip(QObject::tr("Extensions"));
    m_extensions_button->setAccessibleName(QObject::tr("Extensions"));
    // NB: The button stays checked while the popup of an extension is open.
    m_extensions_button->setCheckable(true);
    m_extensions_button->setAutoRaise(true);
    m_extensions_button->setFocusPolicy(Qt::NoFocus);
    m_extensions_button->setIconSize({ TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE });
    m_extensions_button->setFixedSize(TOOLBAR_BUTTON_SIZE);
    m_extensions_button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    m_extensions_button->hide();
    m_extensions_menu = new QMenu(m_extensions_button);
    QObject::connect(m_extensions_button, &QToolButton::clicked, this, [this] {
        // NB: The button is checked only while it is what the open popup hangs from, and a click then closes that.
        auto anchors_open_popup = m_extension_popover && m_extension_popover->is_open() && &extension_popup_anchor() == m_extensions_button;
        m_extensions_button->setChecked(anchors_open_popup);
        if (anchors_open_popup) {
            m_extension_popover->dismiss();
            return;
        }
        show_extensions_menu();
    });

    m_extension_buttons_bar = new QWidget(m_toolbar);
    auto* extension_buttons_layout = new QHBoxLayout(m_extension_buttons_bar);
    extension_buttons_layout->setContentsMargins(0, 0, 0, 0);
    extension_buttons_layout->setSpacing(TOOLBAR_SPACING);
    m_extension_buttons_bar->hide();

    m_update_button = new QPushButton(m_toolbar);
    m_update_button->setObjectName("LadybirdUpdateButton");
    m_update_button->setCheckable(true);
    m_update_button->setFocusPolicy(Qt::NoFocus);
    m_update_button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    m_update_button->installEventFilter(this);
    QObject::connect(m_update_button, &QPushButton::clicked, this, [this] {
        // NB: The button only stays checked while the popover is open, which showing it sees to.
        m_update_button->setChecked(m_update_popover && m_update_popover->isVisible());
        Application::the().show_update_popover(browser_window());
    });
    set_update_button_label(Application::the().update_button_label());

    // NB: The application's home and reload actions own the shortcuts, so the window and its View menu share one action for each.
    //     The window also stays shown while a page is full screen, which the toolbar doesn't.
    m_reload_action = new QAction(application.reload_action()->text(), this);
    QObject::connect(m_reload_action, &QAction::triggered, application.reload_action(), &QAction::trigger);
    m_reload_bypassing_cache_action = new QAction(application.reload_bypassing_cache_action()->text(), this);
    QObject::connect(m_reload_bypassing_cache_action, &QAction::triggered, application.reload_bypassing_cache_action(), &QAction::trigger);
    m_stop_action = new QAction(QObject::tr("Stop"), this);
    m_stop_action->setToolTip(QObject::tr("Stop loading this page"));
    QObject::connect(m_stop_action, &QAction::triggered, this, [this] {
        if (m_tab && m_tab->is_loaded())
            m_tab->view().stop_loading();
    });

    m_window_controls_separator = new QWidget(m_toolbar);
    m_window_controls_separator->setObjectName("LadybirdToolbarWindowControlsSeparator");
    m_window_controls_separator->setFixedSize(1, 22);
    m_window_controls_separator->setAttribute(Qt::WA_TransparentForMouseEvents);

    auto window_control_buttons = create_window_control_buttons(*m_toolbar, "LadybirdToolbarWindowControls", { 16, 16 }, { 38, browser_chrome_layout_policy().toolbar_height });
    m_window_controls = window_control_buttons.container;
    m_minimize_window_button = window_control_buttons.minimize;
    m_maximize_window_button = window_control_buttons.maximize;
    m_close_window_button = window_control_buttons.close;

    if constexpr (!uses_macos_titlebar()) {
        QObject::connect(m_minimize_window_button, &QToolButton::clicked, this, [this] {
            window()->showMinimized();
        });
        QObject::connect(m_maximize_window_button, &QToolButton::clicked, this, [this] {
            activate_window_zoom(*window());
        });
        QObject::connect(m_close_window_button, &QToolButton::clicked, this, [this] {
            window()->close();
        });
    }

    auto* navigation_button_cluster = new QWidget(m_toolbar);
    navigation_button_cluster->setObjectName("LadybirdNavigationButtons");
    m_navigation_buttons = navigation_button_cluster;
    navigation_button_cluster->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    auto* navigation_button_layout = new QHBoxLayout(navigation_button_cluster);
    navigation_button_layout->setSpacing(TOOLBAR_SPACING);
    navigation_button_layout->setContentsMargins(0, 0, 0, 0);

    navigation_button_layout->addWidget(create_navigation_history_toolbar_button(*navigation_button_cluster, m_navigate_back_action.action(), -1));
    navigation_button_layout->addWidget(create_navigation_history_toolbar_button(*navigation_button_cluster, m_navigate_forward_action.action(), 1));
    m_reload_button = create_toolbar_button<ReloadButton>(*navigation_button_cluster, *m_reload_action);
    m_reload_button->set_actions(*m_reload_action, *m_reload_bypassing_cache_action, *m_stop_action);
    m_reload_button->on_open_in_new_tab = [this](auto activate_tab) {
        if (m_tab)
            browser_window().duplicate_tab(*m_tab, activate_tab);
    };
    navigation_button_layout->addWidget(m_reload_button);

    m_home_action = new QAction(application.navigate_home_action()->text(), this);
    m_home_action->setToolTip(QObject::tr("Go to the new tab page"));
    QObject::connect(m_home_action, &QAction::triggered, application.navigate_home_action(), &QAction::trigger);
    m_home_button = create_toolbar_button(*navigation_button_cluster, *m_home_action);
    navigation_button_layout->addWidget(m_home_button);
    update_home_button();

    m_location_edit_container = new QWidget(m_toolbar);
    m_location_edit_container->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    m_location_edit_layout = new QHBoxLayout(m_location_edit_container);
    m_location_edit_layout->setSpacing(0);

    // Optional feedback button only; scripts/styles moved to the field's trailing chips.
    m_location_leading_controls = new QWidget(m_location_edit_container);
    m_location_leading_controls->setObjectName("LadybirdLocationLeadingControls");
    m_location_leading_controls->setAttribute(Qt::WA_TranslucentBackground);
    m_location_leading_controls->setFixedSize(30, 24);
    auto* leading_controls_layout = new QHBoxLayout(m_location_leading_controls);
    leading_controls_layout->setContentsMargins(0, 0, 0, 0);
    leading_controls_layout->setSpacing(2);
    if (m_feedback_button) {
        m_feedback_button->setParent(m_location_leading_controls);
        m_feedback_button->set_size({ 28, 22 });
        m_feedback_button->setIconSize({ 16, 16 });
        m_feedback_button->hide();
        leading_controls_layout->addWidget(m_feedback_button);
    }
    m_location_leading_controls->hide();

    m_search_field_container = new QWidget(m_toolbar);
    m_search_field_container->setObjectName("LadybirdSearchFieldContainer");
    auto* search_field_layout = new QHBoxLayout(m_search_field_container);
    search_field_layout->setContentsMargins(0, 0, 0, 0);
    search_field_layout->setSpacing(TOOLBAR_SPACING);
    m_search_field = new QLineEdit(m_search_field_container);
    m_search_field->setObjectName("LadybirdSearchField");
    m_search_field->setPlaceholderText(QObject::tr("Search the web"));
    m_search_field->setMinimumWidth(120);
    m_search_field_button = new QToolButton(m_search_field_container);
    m_search_field_button->setObjectName("LadybirdSearchFieldButton");
    m_search_field_button->setText(QObject::tr("Search"));
    m_search_field_button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_search_field_button->setIconSize({ 16, 16 });
    m_search_field_button->setAutoRaise(true);
    m_search_field_suggestion_model = new QStringListModel(this);
    m_search_field_completer = new QCompleter(m_search_field_suggestion_model, this);
    m_search_field_completer->setCaseSensitivity(Qt::CaseInsensitive);
    m_search_field_completer->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
    m_search_field_completer->setMaxVisibleItems(8);
    m_search_field->setCompleter(m_search_field_completer);
    m_search_field_suggestion_provider->on_suggestions = [this](WebView::AutocompleteQueryID query_id, Vector<WebView::AutocompleteSuggestion> suggestions, WebView::AutocompleteResultKind) {
        if (query_id != m_search_field_suggestion_query_id)
            return;
        auto query = ak_string_from_qstring(m_search_field->text());
        bool local_scope_query = Application::settings().resolve_local_search_query(query).has_value();
        auto resolved_search = Application::settings().resolve_search_query(m_is_private, query.bytes_as_string_view());
        auto const& search_settings = Application::settings().search_engine_settings();
        if (!local_scope_query && !search_settings.search_field_suggestions_enabled)
            return;
        QStringList completions;
        m_search_field_suggestions.clear();
        for (auto& suggestion : suggestions) {
            if (suggestion.source != WebView::AutocompleteSuggestionSource::Search && !local_scope_query)
                continue;
            if (suggestion.source == WebView::AutocompleteSuggestionSource::Tab && suggestion.local_tab_target.has_value()) {
                auto title = suggestion.title.value_or(String {});
                completions.append(qstring_from_ak_string(title) + QStringLiteral(" — ") + qstring_from_ak_string(suggestion.text));
            } else if (suggestion.source == WebView::AutocompleteSuggestionSource::Search
                && resolved_search.has_value() && !resolved_search->engine.nickname.is_empty()
                && (resolved_search->used_nickname || search_settings.show_engine_nickname)) {
                completions.append(QStringLiteral("@") + qstring_from_ak_string(resolved_search->engine.nickname) + QStringLiteral(" ") + qstring_from_ak_string(suggestion.text));
            } else {
                completions.append(qstring_from_ak_string(suggestion.text));
            }
            m_search_field_suggestions.append(AK::move(suggestion));
        }
        m_search_field_suggestion_model->setStringList(completions);
        if (!completions.isEmpty() && m_search_field->hasFocus())
            m_search_field_completer->complete();
    };
    search_field_layout->addWidget(m_search_field);
    search_field_layout->addWidget(m_search_field_button);
    QObject::connect(m_search_field, &QLineEdit::textEdited, this, [this](QString const& text) { query_search_field_suggestions(text); });
    QObject::connect(m_search_field_completer, qOverload<QModelIndex const&>(&QCompleter::activated), this, [this](QModelIndex const& index) {
        auto row = index.row();
        if (row < 0 || static_cast<size_t>(row) >= m_search_field_suggestions.size())
            return;

        auto text = m_search_field_suggestion_model->data(index, Qt::DisplayRole).toString();
        VERIFY(++m_search_field_suggestion_query_id != 0);
        m_search_field_suggestion_provider->cancel();
        m_search_field_suggestion_model->setStringList({});
        auto const& suggestion = m_search_field_suggestions[static_cast<size_t>(row)];
        if (suggestion.local_tab_target.has_value()) {
            (void)browser_window().activate_local_tab_suggestion(*suggestion.local_tab_target);
            return;
        }
        if (suggestion.source == WebView::AutocompleteSuggestionSource::Bookmark || suggestion.source == WebView::AutocompleteSuggestionSource::History) {
            auto url = URL::Parser::basic_parse(suggestion.text);
            if (url.has_value() && m_tab) {
                m_tab->view().load(url.release_value());
            }
            return;
        }
        m_search_field->setText(text);
        submit_search_field();
    });
    QObject::connect(m_search_field, &QLineEdit::returnPressed, this, [this] { submit_search_field(); });
    QObject::connect(m_search_field_button, &QToolButton::clicked, this, [this] {
        if (Application::settings().search_engine_settings().search_field_is_button) {
            m_search_field_is_expanded = true;
            update_search_field();
            m_search_field->setFocus(Qt::ShortcutFocusReason);
        } else {
            submit_search_field();
        }
    });
    m_search_field->hide();
    m_search_field_button->hide();

    m_performance_monitor_row = new QWidget(this);
    m_performance_monitor_row->setAutoFillBackground(true);
    // NB: The monitor is wider than a narrow window, which it shouldn't hold open.
    m_performance_monitor_row->setMinimumWidth(1);
    auto* performance_monitor_row_layout = new QHBoxLayout(m_performance_monitor_row);
    performance_monitor_row_layout->setContentsMargins(TOOLBAR_HORIZONTAL_MARGIN, PERFORMANCE_MONITOR_ROW_MARGIN, TOOLBAR_HORIZONTAL_MARGIN, PERFORMANCE_MONITOR_ROW_MARGIN);
    m_performance_monitor = new PerformanceMonitorWidget(m_performance_monitor_row);
    performance_monitor_row_layout->addWidget(m_performance_monitor);
    performance_monitor_row_layout->addStretch(1);
    update_performance_monitor_row();

    m_sidebar_slot = new QWidget(m_toolbar);
    m_sidebar_slot->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    auto* sidebar_slot_layout = new QHBoxLayout(m_sidebar_slot);
    sidebar_slot_layout->setAlignment(Qt::AlignLeft);
    // The Ladybird button keeps as clear of the traffic lights as on the tab strip.
    auto sidebar_slot_leading_margin = 0;
    sidebar_slot_layout->setContentsMargins(sidebar_slot_leading_margin, 0, 0, 0);
    sidebar_slot_layout->setSpacing(TOOLBAR_SPACING);
    // NB: The separator sits where the open sidebar's edge does, so the toolbar's contents keep their place as it toggles.
    sidebar_slot_layout->addSpacing(SIDEBAR_SLOT_SEPARATOR_MARGIN - 1);
    auto* sidebar_slot_separator = new QWidget(m_sidebar_slot);
    sidebar_slot_separator->setObjectName("LadybirdToolbarWindowControlsSeparator");
    sidebar_slot_separator->setFixedSize(1, ChromeStyle::SEPARATOR_LENGTH);
    sidebar_slot_separator->setAttribute(Qt::WA_TransparentForMouseEvents);
    sidebar_slot_layout->addWidget(sidebar_slot_separator, 0, Qt::AlignVCenter);
    sidebar_slot_layout->addSpacing(SIDEBAR_SLOT_SEPARATOR_MARGIN);
    m_sidebar_slot->hide();

    m_trailing_sidebar_slot = new QWidget(m_toolbar);
    m_trailing_sidebar_slot->setObjectName("LadybirdTrailingSidebarSlot");
    m_trailing_sidebar_slot->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    auto* trailing_sidebar_slot_layout = new QHBoxLayout(m_trailing_sidebar_slot);
    trailing_sidebar_slot_layout->setContentsMargins(0, 0, 0, 0);
    trailing_sidebar_slot_layout->setSpacing(TOOLBAR_SPACING);
    m_trailing_sidebar_slot->hide();

    m_sidebar_footer = new QWidget(this);
    m_sidebar_footer->setObjectName("LadybirdSidebarFooter");
    m_sidebar_footer->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    auto* sidebar_footer_layout = new QHBoxLayout(m_sidebar_footer);
    sidebar_footer_layout->setContentsMargins(0, 0, 0, 0);
    sidebar_footer_layout->setSpacing(TOOLBAR_SPACING);
    sidebar_footer_layout->addStrut(SIDEBAR_FOOTER_HEIGHT);
    sidebar_footer_layout->addStretch(1);
    m_sidebar_footer->hide();

    lay_out_as_row();
    toolbar_container_layout->addWidget(m_toolbar);
    toolbar_container_layout->addWidget(m_brand_band);

    recreate_icons();
    update_chrome_style();
    set_window_controls_visible(false);
    update_feedback_button();
    update_extensions_button();
    update_search_field();
    config_variable_changed(WebView::ConfigVariableID::ShowFeedbackButton);
}

// NB: The tabs' address fields are in the field's container, which goes back to the toolbar, so it is torn down with it
//     as it is in a row. A window that was never shown deletes the panel first, and the container with it.
WindowToolbar::~WindowToolbar()
{
    RemoteDownloadCenter::the().remove_observer(m_download_center_observer);
    qApp->removeEventFilter(this);
    if (!m_field_panel)
        return;
    m_location_edit_container->setParent(m_toolbar);
    delete m_field_panel.data();
}

int WindowToolbar::navigation_buttons_width_in_sidebar()
{
    auto button_count = NAVIGATION_BUTTON_COUNT + (Application::settings().appearance().show_home_button ? 1 : 0);
    return button_count * SIDEBAR_NAVIGATION_BUTTON_SIZE.width();
}

int WindowToolbar::sidebar_footer_height()
{
    return SIDEBAR_FOOTER_HEIGHT;
}

void WindowToolbar::set_sidebar_footer_leading_room(int room)
{
    m_sidebar_footer_leading_room = room;
    auto margins = m_sidebar_footer->layout()->contentsMargins();
    margins.setLeft(room);
    m_sidebar_footer->layout()->setContentsMargins(margins);
}

void WindowToolbar::size_navigation_buttons(QSize size, int spacing)
{
    for (auto* button : m_navigation_buttons->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
        static_cast<ToolbarButton*>(button)->set_size(size);
    m_navigation_buttons->layout()->setSpacing(spacing);
}

void WindowToolbar::restore_trailing_sidebar_slot()
{
    if (m_arrangement != ToolbarArrangement::Row || m_trailing_sidebar_slot->parentWidget() == m_toolbar)
        return;
    auto* row_layout = static_cast<QBoxLayout*>(m_toolbar->layout());
    auto index = m_window_controls_on_left ? row_layout->count() : row_layout->indexOf(m_window_controls_separator);
    row_layout->insertWidget(index, m_trailing_sidebar_slot, 0, Qt::AlignVCenter);
}

int WindowToolbar::trailing_sidebar_slot_right_inset(bool window_controls_visible) const
{
    auto has_trailing_controls = !m_window_controls_on_left && window_controls_visible;
    auto inset = toolbar_right_margin(has_trailing_controls);
    if (has_trailing_controls)
        inset += m_window_controls->sizeHint().width() + m_window_controls_separator->width() + (2 * TOOLBAR_SPACING);
    return inset;
}

void WindowToolbar::lay_out_as_row()
{
    size_navigation_buttons(TOOLBAR_BUTTON_SIZE, TOOLBAR_SPACING);

    auto* toolbar_layout = new QHBoxLayout(m_toolbar);
    toolbar_layout->setSpacing(TOOLBAR_SPACING);
    toolbar_layout->setContentsMargins(TOOLBAR_HORIZONTAL_MARGIN, 0, toolbar_right_margin(false), 0);

    if (m_window_controls_on_left) {
        toolbar_layout->addWidget(m_window_controls, 0, Qt::AlignVCenter);
        toolbar_layout->addWidget(m_window_controls_separator, 0, Qt::AlignVCenter);
    }
    toolbar_layout->addWidget(m_sidebar_slot, 0, Qt::AlignVCenter);
    toolbar_layout->addWidget(m_navigation_buttons, 0, Qt::AlignVCenter);
    m_navigation_buttons->show();
    // Same breathing room as the gap before the downloads button.
    toolbar_layout->addItem(new QSpacerItem(FIELD_TRAILING_GAP_WIDTH, 0, QSizePolicy::Maximum, QSizePolicy::Fixed));
    toolbar_layout->addWidget(&field_slot(), 1, Qt::AlignVCenter);
    // Empty space between the address bar and the trailing buttons; shrinks to
    // zero when the row is tight rather than squeezing the buttons.
    toolbar_layout->addItem(new QSpacerItem(FIELD_TRAILING_GAP_WIDTH, 0, QSizePolicy::Maximum, QSizePolicy::Fixed));
    toolbar_layout->addWidget(m_search_field_container, 0, Qt::AlignVCenter);
    toolbar_layout->addWidget(m_extension_buttons_bar, 0, Qt::AlignVCenter);
    toolbar_layout->addWidget(m_extensions_button, 0, Qt::AlignVCenter);
    toolbar_layout->addWidget(m_identity_button, 0, Qt::AlignVCenter);
    toolbar_layout->addWidget(m_downloads_button, 0, Qt::AlignVCenter);
    if (!m_menu_drag_region) {
        m_menu_drag_region = new QWidget(m_toolbar);
        m_menu_drag_region->setObjectName("LadybirdMenuDragRegion");
        m_menu_drag_region->setFixedWidth(2);
        m_menu_drag_region->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    }
    toolbar_layout->addWidget(m_menu_drag_region, 0);
    if (m_feedback_button)
        toolbar_layout->addWidget(m_feedback_button, 0, Qt::AlignVCenter);
    toolbar_layout->addWidget(m_update_button, 0, Qt::AlignVCenter);
    toolbar_layout->addWidget(m_trailing_sidebar_slot, 0, Qt::AlignVCenter);
    if (!m_window_controls_on_left) {
        toolbar_layout->addWidget(m_window_controls_separator, 0, Qt::AlignVCenter);
        toolbar_layout->addWidget(m_window_controls, 0, Qt::AlignVCenter);
    }

    place_menu_button();
    host_field_in_panel();
    layout()->setContentsMargins(0, 0, 0, TOOLBAR_BOTTOM_LINE_HEIGHT);
}

// In the open sidebar, the address field takes the sidebar's width below its top row, which holds the navigation buttons.
// The other buttons move to the footer at the sidebar's bottom.
void WindowToolbar::lay_out_in_sidebar()
{
    size_navigation_buttons(SIDEBAR_NAVIGATION_BUTTON_SIZE, 0);

    auto* toolbar_layout = new QVBoxLayout(m_toolbar);
    toolbar_layout->setSpacing(0);
    toolbar_layout->setContentsMargins(0, 0, 0, 0);

    auto* field_row = new QHBoxLayout;
    m_field_row_layout = field_row;
    // NB: The field's container leaves room for its focus ring all around, which the row's margins make up for.
    auto ring_room = TOOLBAR_LOCATION_FOCUS_RING_ROOM;
    field_row->setContentsMargins(m_sidebar_inset - ring_room, SIDEBAR_FIELD_TOP_MARGIN - LocationEdit::FOCUS_RING_OUTSET, m_sidebar_inset - ring_room, SIDEBAR_FIELD_BOTTOM_MARGIN - LocationEdit::FOCUS_RING_OUTSET);
    field_row->addWidget(&field_slot(), 1);
    field_row->addItem(new QSpacerItem(FIELD_TRAILING_GAP_WIDTH, 0, QSizePolicy::Maximum, QSizePolicy::Fixed));
    field_row->addWidget(m_search_field_container, 0, Qt::AlignVCenter);
    field_row->addWidget(m_downloads_button, 0, Qt::AlignVCenter);
    if (!m_menu_drag_region) {
        m_menu_drag_region = new QWidget(m_toolbar);
        m_menu_drag_region->setObjectName("LadybirdMenuDragRegion");
        m_menu_drag_region->setFixedWidth(2);
        m_menu_drag_region->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    }
    field_row->addWidget(m_menu_drag_region, 0);
    toolbar_layout->addLayout(field_row);
    place_menu_button();
    host_field_in_panel();

    // NB: What the sidebar has no room for stays hidden, as widgets left out of a layout would show where they last were.
    m_sidebar_slot->hide();
    m_trailing_sidebar_slot->hide();
    m_window_controls->hide();
    m_window_controls_separator->hide();

    auto* footer_layout = static_cast<QBoxLayout*>(m_sidebar_footer->layout());
    footer_layout->addWidget(m_extension_buttons_bar, 0, Qt::AlignVCenter);
    footer_layout->addWidget(m_extensions_button, 0, Qt::AlignVCenter);
    footer_layout->addWidget(m_identity_button, 0, Qt::AlignVCenter);
    if (m_feedback_button)
        footer_layout->addWidget(m_feedback_button, 0, Qt::AlignVCenter);
    footer_layout->addWidget(m_update_button, 0, Qt::AlignVCenter);
    footer_layout->setContentsMargins(m_sidebar_footer_leading_room, 0, m_sidebar_inset, 0);

    layout()->setContentsMargins(0, 0, 0, 0);
}

QWidget& WindowToolbar::field_slot()
{
    if (!m_field_panel)
        create_field_panel();
    return *m_field_slot;
}

// The field leaves room for its focus ring around it in its panel, except where the toolbar's margin already does.
QMargins WindowToolbar::field_margins_at_rest() const
{
    auto ring_room = TOOLBAR_LOCATION_FOCUS_RING_ROOM;
    auto left = m_arrangement == ToolbarArrangement::Sidebar ? ring_room : TOOLBAR_LOCATION_EDIT_MARGIN;
    // The window-level panel can paint beyond the toolbar if a 28 px field is
    // given more than 6 px of vertical padding in the 34 px toolbar row.
    return { left, LocationEdit::FOCUS_RING_OUTSET, ring_room, LocationEdit::FOCUS_RING_OUTSET };
}

void WindowToolbar::host_field_in_panel()
{
    m_location_edit_layout->setContentsMargins(field_margins_at_rest());
    static_cast<QBoxLayout*>(m_field_panel->layout())->insertWidget(0, m_location_edit_container);
    m_location_edit_container->show();
    m_field_slot->show();

    // NB: The panel follows the slot as the slot or any of its ancestors moves.
    for (QWidget* widget = m_field_slot; widget; widget = widget->parentWidget())
        widget->installEventFilter(this);
}

void WindowToolbar::create_field_panel()
{
    m_field_panel = new FieldPanel(*window());
    m_field_panel->setStyleSheet(styleSheet());
    m_field_panel->installEventFilter(this);
    auto* panel_layout = new QVBoxLayout(m_field_panel);
    panel_layout->setContentsMargins(0, 0, 0, 0);
    panel_layout->setSpacing(0);

    // The suggestions are below the line under the field.
    m_suggestions_area = new QWidget(m_field_panel);
    auto* suggestions_layout = new QVBoxLayout(m_suggestions_area);
    auto vertical_padding = FIELD_PANEL_LIST_VERTICAL_PADDING;
    auto horizontal_padding = FIELD_PANEL_LIST_HORIZONTAL_PADDING;
    suggestions_layout->setContentsMargins(horizontal_padding, 1 + vertical_padding, horizontal_padding, vertical_padding);
    suggestions_layout->setSpacing(0);
    panel_layout->addWidget(m_suggestions_area);
    m_suggestions_area->hide();
    m_field_panel->set_suggestions_area(*m_suggestions_area);

    m_field_slot = new QWidget(m_toolbar);
    m_field_slot->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    m_field_slot->hide();
}

// The field grows into the panel while it lists suggestions. Without any, it stays where it is.
bool WindowToolbar::field_panel_should_expand() const
{
    return m_location_edit && m_location_edit->is_editing_location() && m_location_edit->isVisible()
        && m_location_edit->property("autocompleteOpen").toBool();
}

// NB: The sidebar's native view is raised as the sidebar is laid out. Raising the panel as a widget does nothing while it
//     is already the window's topmost child, so its native view is raised too.
void WindowToolbar::raise_field_panel()
{
    m_field_panel->raise();
    if (auto* handle = m_field_panel->windowHandle()) {
        handle->raise();
        // NB: This lets the panel's shadow follow it.
        QEvent z_order_change(QEvent::ZOrderChange);
        QCoreApplication::sendEvent(m_field_panel, &z_order_change);
    }

#if defined(AK_OS_MACOS)
    ensure_appkit_window_is_exposed(*m_field_panel);
#endif
}

void WindowToolbar::update_field_panel()
{
    if (!m_field_panel)
        return;

    auto expanded = field_panel_should_expand();
    if (expanded != m_field_panel->is_expanded()) {
        m_field_panel->set_expanded(expanded);
        m_suggestions_area->setVisible(expanded);
        // NB: The grown panel is the field's surface, so the field fills its top row, where it was.
        m_location_edit_layout->setContentsMargins(expanded ? QMargins() : field_margins_at_rest());
        // A click outside the grown panel shrinks it back.
        if (expanded)
            qApp->installEventFilter(this);
        else
            qApp->removeEventFilter(this);
    }

    m_field_panel->set_in_sidebar(m_arrangement == ToolbarArrangement::Sidebar);

    // NB: The slot keeps the field's place in the toolbar.
    auto margins_at_rest = field_margins_at_rest();
    // The actual address field is hosted in an overlay. Give its toolbar slot the same
    // minimum width so the spacers collapse before the text and controls overlap.
    auto minimum_width = m_arrangement == ToolbarArrangement::Row && m_location_edit
        ? m_location_edit_layout->minimumSize().width()
        : 0;
    m_field_slot->setMinimumWidth(minimum_width);
    auto field_height = m_location_edit_container->sizeHint().height() - m_location_edit_layout->contentsMargins().top() - m_location_edit_layout->contentsMargins().bottom();
    m_field_slot->setFixedHeight(field_height + margins_at_rest.top() + margins_at_rest.bottom());
    if (!m_field_slot->isVisible()) {
        m_field_panel->hide();
        return;
    }

    auto& window = *m_field_panel->parentWidget();
    auto position = m_field_slot->mapTo(&window, QPoint());
    QSize size = m_field_slot->size();
    // NB: While the sidebar opens or closes, the slot reaches past its edge. The panel ends there, as the sidebar does
    //     not clip a native view that lies over it.
    QRect visible_rect(QPoint(), size);
    for (QWidget* widget = m_field_slot; widget->parentWidget() && widget->parentWidget() != &window; widget = widget->parentWidget())
        visible_rect = visible_rect.translated(widget->pos()) & QRect(QPoint(), widget->parentWidget()->size());
    size.setWidth(max(0, min(size.width(), visible_rect.width())));
    if (m_field_clip.has_value() && !expanded) {
        auto clipped = QRect(position, size) & *m_field_clip;
        size.setHeight(max(0, clipped.bottom() + 1 - position.y()));
    }
    // The field is a floating widget on macOS as well. Keep its resting surface
    // out of the band even when the band has moved to another chrome layout.
    if (!expanded && !m_brand_band->isHidden()) {
        auto band_top_left = window.mapFromGlobal(m_brand_band->mapToGlobal(QPoint()));
        QRect band_rect(band_top_left, m_brand_band->size());
        if (QRect(position, size).intersects(band_rect) && band_rect.top() >= position.y())
            size.setHeight(band_rect.top() - position.y());
    }
    if (expanded) {
        auto field_rect = QRect(position, m_field_slot->size()).marginsRemoved(margins_at_rest);
        position = field_rect.topLeft();
        auto wanted_width = m_arrangement == ToolbarArrangement::Sidebar ? FIELD_PANEL_WIDTH : FIELD_PANEL_MINIMUM_WIDTH;
        auto width = max(field_rect.width(), min(wanted_width, window.width() - position.x() - FIELD_PANEL_WINDOW_MARGIN));
        size = QSize(width, min(m_field_panel->sizeHint().height(), window.height() - position.y()));
    }
    m_field_panel->setGeometry(QRect(position, size));
    m_field_panel->show();
    raise_field_panel();
}

bool WindowToolbar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_update_button) {
        if (first_is_one_of(event->type(), QEvent::Move, QEvent::Resize, QEvent::Show))
            update_update_button_corner();
        return false;
    }

    if (!m_field_panel)
        return false;

    // NB: While the panel is grown, this filters the application's events, to see clicks outside of it.
    auto type = event->type();
    if (type == QEvent::MouseButtonPress && m_field_panel->is_expanded() && !QApplication::activePopupWidget()) {
        auto global_position = static_cast<QMouseEvent*>(event)->globalPosition().toPoint();
        auto panel_rect = QRect(m_field_panel->mapToGlobal(QPoint()), m_field_panel->size());
        if (!panel_rect.contains(global_position) && m_location_edit && m_location_edit->hasFocus())
            m_location_edit->clearFocus();
        return false;
    }

    if (watched == m_location_edit && type == QEvent::DynamicPropertyChange) {
        if (static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "autocompleteOpen")
            update_field_panel();
        return false;
    }

    auto* widget = qobject_cast<QWidget*>(watched);
    if (!widget || !(widget == m_field_panel || widget == m_field_slot || widget->isAncestorOf(m_field_slot)))
        return false;
    // NB: The slot's new ancestors are followed too, as the sidebar takes the toolbar in.
    if (type == QEvent::ParentChange && widget != m_field_panel) {
        for (QWidget* ancestor = m_field_slot; ancestor; ancestor = ancestor->parentWidget())
            ancestor->installEventFilter(this);
    }
    if (first_is_one_of(type, QEvent::Move, QEvent::Resize, QEvent::Show, QEvent::Hide, QEvent::LayoutRequest, QEvent::ParentChange))
        update_field_panel();
    // NB: The panel stays above the sidebar as the sidebar is raised. Its own change of order comes from raising it.
    else if (type == QEvent::ZOrderChange && widget != m_field_panel && m_field_panel->isVisible())
        raise_field_panel();
    return false;
}

void WindowToolbar::set_arrangement(ToolbarArrangement arrangement, bool window_controls_on_left, int sidebar_inset)
{
    set_window_control_button_order(*m_window_controls, window_controls_on_left);
    if (m_arrangement == arrangement && m_sidebar_inset == sidebar_inset && m_window_controls_on_left == window_controls_on_left)
        return;
    m_arrangement = arrangement;
    m_sidebar_inset = sidebar_inset;
    m_window_controls_on_left = window_controls_on_left;

    // NB: Deleting the layout leaves the widgets it held in place, ready for the next one.
    m_field_row_layout = nullptr;
    delete m_toolbar->layout();
    if (arrangement == ToolbarArrangement::Row) {
        lay_out_as_row();
        m_sidebar_footer->hide();
        set_window_controls_visible(m_window_controls_visible);
    } else {
        lay_out_in_sidebar();
        m_toolbar->setMinimumHeight(0);
        m_toolbar->setMaximumHeight(QWIDGETSIZE_MAX);
        m_sidebar_footer->show();
    }

    if (m_location_edit) {
        m_location_edit->set_shows_host_only(arrangement == ToolbarArrangement::Sidebar);
        m_location_edit->set_suggestions_host(m_suggestions_area);
    }
    update_field_panel();
    apply_contents_opacity();

    setProperty("inSidebar", arrangement == ToolbarArrangement::Sidebar);
    style()->unpolish(this);
    style()->polish(this);
    updateGeometry();
    update();
}

int WindowToolbar::height_in_row() const
{
    return toolbar_height(m_window_controls_visible) + TOOLBAR_BOTTOM_LINE_HEIGHT + (m_brand_band_in_toolbar ? m_brand_band->height() : 0);
}

// NB: This is known before the toolbar is laid out in the sidebar, so the sidebar can make room for it as it opens.
int WindowToolbar::height_in_sidebar() const
{
    auto field_margins = m_location_edit_layout->contentsMargins();
    auto field_height = m_location_edit_container->sizeHint().height() - field_margins.top() - field_margins.bottom();
    return SIDEBAR_FIELD_TOP_MARGIN + field_height + SIDEBAR_FIELD_BOTTOM_MARGIN + (m_brand_band_in_toolbar ? m_brand_band->height() : 0);
}

void WindowToolbar::set_contents_opacity(qreal opacity)
{
    if (m_contents_opacity == opacity)
        return;
    m_contents_opacity = opacity;
    apply_contents_opacity();
}

void WindowToolbar::apply_contents_opacity()
{
    // NB: The effect draws the widget off screen, so it is only there while the contents fade.
    auto fade = [](QWidget& widget, qreal opacity) {
        auto* effect = qobject_cast<QGraphicsOpacityEffect*>(widget.graphicsEffect());
        if (opacity >= 1) {
            if (effect)
                widget.setGraphicsEffect(nullptr);
            return;
        }
        if (!effect) {
            effect = new QGraphicsOpacityEffect(&widget);
            widget.setGraphicsEffect(effect);
        }
        effect->setOpacity(opacity);
    };
    fade(*m_toolbar, m_contents_opacity);
    fade(*m_sidebar_footer, m_contents_opacity);
    // NB: In the sidebar, the navigation buttons are in its top row rather than in the toolbar.
    fade(*m_navigation_buttons, m_arrangement == ToolbarArrangement::Sidebar ? m_contents_opacity : 1);
    // NB: The field is in its panel rather than in the toolbar. The panel at rest looks like the toolbar under it, so only
    //     the field fades.
    fade(*m_location_edit_container, m_contents_opacity);
}

void WindowToolbar::set_field_clip(Optional<QRect> clip)
{
    if (m_field_clip == clip)
        return;
    m_field_clip = clip;
    update_field_panel();
}

int WindowToolbar::toolbar_height(bool)
{
    auto base_height = browser_chrome_layout_policy().toolbar_height;
    if (!Application::is_initialized())
        return base_height;
    auto const& appearance = Application::settings().appearance();
    if (!appearance.browser_font_size.has_value())
        return base_height;
    // The themed text control adds ten pixels to the line height and a one-pixel
    // border on each side. Account for the focus treatment outside that box.
    auto field_height = QFontMetrics(QApplication::font()).height() + 12;
    return max(base_height, field_height + 2 * LocationEdit::FOCUS_RING_OUTSET);
}

BrowserWindow& WindowToolbar::browser_window() const
{
    return as<BrowserWindow>(*window());
}

void WindowToolbar::bind(Tab* tab)
{
    VERIFY(++m_search_field_suggestion_query_id != 0);
    if (m_tab)
        QObject::disconnect(m_tab, nullptr, this, nullptr);
    // The popup of an extension is part of the tab that it opened for, so it closes as another tab is shown.
    if (m_extension_popover && m_tab != tab)
        m_extension_popover->dismiss();
    if (m_identity_menu && m_tab != tab)
        m_identity_menu->close();
    m_identity_button->setEnabled(tab && tab->is_loaded());
    m_tab = tab;
    if (auto* provider = static_cast<SuggestionProvider*>(m_search_field_suggestion_provider.ptr()))
        provider->set_local_tab_context(browser_window().session_window_id(), tab ? tab->session_tab_id() : Optional<WebView::SessionTabId> {});
    m_search_field_suggestion_provider->cancel();
    m_search_field_suggestions.clear();
    if (m_search_field_suggestion_model)
        m_search_field_suggestion_model->setStringList({});
    if (m_search_field && m_search_field->hasFocus())
        query_search_field_suggestions(m_search_field->text());
    // A tab that hasn't loaded has no page yet, so it is shown once it has one.
    if (!tab || !tab->is_loaded()) {
        m_navigate_back_action.bind(nullptr);
        m_navigate_forward_action.bind(nullptr);
        m_zoom_level_action.bind(nullptr);
        show_location_edit(nullptr);
        m_reload_button->show_loading_at_once(false);
        if (tab)
            QObject::connect(tab, &Tab::loaded, this, [this, tab] { show_tab(*tab); }, Qt::SingleShotConnection);
        update_extensions_button();
        return;
    }
    show_tab(*tab);
    // NB: The toolbar buttons of extensions show what they show for the tab.
    update_extensions_button();
}

void WindowToolbar::show_tab(Tab& tab)
{
    if (m_queue_summary.is_empty())
        schedule_downloads_refresh();
    m_identity_button->setEnabled(true);
    auto& location_edit = tab.location_edit();
    if (m_location_edit_layout->indexOf(&location_edit) == -1)
        m_location_edit_layout->addWidget(&location_edit);
    show_location_edit(&location_edit);
    tab.update_site_customizations_activity_button();

    m_navigate_back_action.bind(&tab.view().navigate_back_action());
    m_navigate_forward_action.bind(&tab.view().navigate_forward_action());
    m_zoom_level_action.bind(&tab.view().reset_zoom_action());
    m_reload_button->show_loading_at_once(tab.is_loading());
    m_performance_monitor->set_stats(tab.performance_stats());
    QObject::connect(&tab, &Tab::loading_changed, this, [this] {
        m_reload_button->set_loading(m_tab->is_loading());
    });
    QObject::connect(&tab, &Tab::performance_stats_changed, this, [this] {
        m_performance_monitor->set_stats(m_tab->performance_stats());
    });
}

void WindowToolbar::set_menu_button(QWidget* button)
{
    if (m_menu_button == button)
        return;
    m_menu_button = button;
    if (!button)
        return;
    place_menu_button();
}

void WindowToolbar::set_all_tabs_button(QWidget* button, bool visible)
{

    if (m_all_tabs_button && m_all_tabs_button != button) {
        if (m_all_tabs_button->parentWidget() && m_all_tabs_button->parentWidget()->layout())
            m_all_tabs_button->parentWidget()->layout()->removeWidget(m_all_tabs_button);
        m_all_tabs_button->hide();
    }
    m_all_tabs_button = button;
    if (!button)
        return;
    if constexpr (uses_macos_titlebar()) {
        auto* row = m_field_row_layout ? m_field_row_layout : qobject_cast<QHBoxLayout*>(m_toolbar->layout());
        if (row && row->indexOf(button) != row->count() - 1)
            row->addWidget(button, 0, Qt::AlignVCenter);
        button->setVisible(visible && row);
        return;
    }
    if (!visible) {
        if (button->parentWidget() == m_window_controls) {
            if (auto* controls_layout = m_window_controls->layout())
                controls_layout->removeWidget(button);
            button->setParent(m_toolbar);
        }
        button->hide();
        return;
    }

    if (button->parentWidget() == m_window_controls) {
        button->show();
        return;
    }
    button->setParent(m_window_controls);
    auto* controls_layout = qobject_cast<QBoxLayout*>(m_window_controls->layout());
    VERIFY(controls_layout);
    auto index = m_minimize_window_button ? controls_layout->indexOf(m_minimize_window_button) : 0;
    controls_layout->insertWidget(max(0, index), button);
    button->show();
}

void WindowToolbar::place_menu_button()
{
    if (!m_menu_button)
        return;
    m_menu_button->setParent(m_toolbar);
    if (m_arrangement == ToolbarArrangement::Row) {
        auto* toolbar_layout = qobject_cast<QBoxLayout*>(m_toolbar->layout());
        VERIFY(toolbar_layout);
        auto after_drag_region = toolbar_layout->indexOf(m_menu_drag_region) + 1;
        toolbar_layout->insertWidget(after_drag_region, m_menu_button, 0, Qt::AlignVCenter);
    } else if (m_field_row_layout) {
        auto after_drag_region = m_field_row_layout->indexOf(m_menu_drag_region) + 1;
        m_field_row_layout->insertWidget(after_drag_region, m_menu_button, 0, Qt::AlignVCenter);
    }
    m_menu_button->show();
}

void WindowToolbar::update_location_leading_controls()
{
    if (!m_location_leading_controls)
        return;
    // Feedback button only; scripts/styles is on the trailing edge.
    auto width = m_feedback_button && m_feedback_button_enabled ? 30 : 0;
    m_location_leading_controls->setFixedSize(width, 30);
    if (m_feedback_button)
        m_feedback_button->setVisible(m_feedback_button_enabled && m_location_edit);
    m_location_leading_controls->updateGeometry();
}

void WindowToolbar::set_site_customizations_activity(u32 executed_scripts, u32 active_styles, bool site_supported, bool activity_complete)
{
    if (m_location_edit)
        m_location_edit->scripts_styles_button().set_activity(executed_scripts, active_styles, site_supported, activity_complete);
}

void WindowToolbar::show_location_edit(LocationEdit* location_edit)
{
    if (m_location_edit && m_location_edit != location_edit) {
        m_location_edit->set_embedded_leading_control(nullptr, false);
        m_location_edit->hide();
        m_location_edit->set_suggestions_host(nullptr);
        m_location_edit->removeEventFilter(this);
        QObject::disconnect(m_location_edit, &LocationEdit::editing_location_changed, this, nullptr);
    }
    m_location_edit = location_edit;
    if (location_edit) {
        update_location_leading_controls();
        location_edit->set_embedded_leading_control(m_location_leading_controls, true);
        location_edit->set_shows_host_only(m_arrangement == ToolbarArrangement::Sidebar);
        location_edit->set_suggestions_host(m_suggestions_area);
        QObject::connect(location_edit, &LocationEdit::editing_location_changed, this, &WindowToolbar::update_field_panel, Qt::UniqueConnection);
        location_edit->installEventFilter(this);
        location_edit->show();
    }
    update_field_panel();
}

// A tab that leaves the window takes its address field along.
void WindowToolbar::release_location_edit(Tab& tab)
{
    if (!tab.is_loaded())
        return;

    auto& location_edit = tab.location_edit();
    if (m_location_edit_layout->indexOf(&location_edit) == -1)
        return;
    if (m_location_edit == &location_edit) {
        m_location_edit->set_embedded_leading_control(nullptr, false);
        QObject::disconnect(m_location_edit, &LocationEdit::editing_location_changed, this, nullptr);
        m_location_edit->removeEventFilter(this);
        m_location_edit = nullptr;
    }
    location_edit.set_suggestions_host(nullptr);
    m_location_edit_layout->removeWidget(&location_edit);
    location_edit.hide();
    location_edit.setParent(&tab);
}

QToolButton* WindowToolbar::create_navigation_history_toolbar_button(QWidget& parent, QAction& action, int direction)
{
    auto* button = create_toolbar_button(parent, action);
    button->on_open_in_new_tab = [this, direction](auto activate_tab) {
        if (m_tab)
            browser_window().open_history_entry_in_new_tab(*m_tab, direction, activate_tab);
    };
    auto* menu = new QMenu(button);
    auto populate_menu = [this, menu, direction] {
        m_history_menu_tab = m_tab;
        if (m_tab && m_tab->is_loaded())
            populate_session_history_traversal_menu(*menu, m_tab->view(), direction);
        else
            menu->clear();
    };
    QObject::connect(menu, &QMenu::aboutToShow, button, populate_menu);
    QObject::connect(menu, &QMenu::triggered, button, [this](QAction* action) {
        auto tab = m_history_menu_tab;
        if (!tab || !tab->is_loaded())
            return;
        auto step = action->data().toInt();
        if (auto modifiers = QApplication::keyboardModifiers(); modifiers.testFlag(Qt::ControlModifier))
            browser_window().duplicate_tab(*tab, activate_tab_for_modifiers(modifiers), step);
        else
            tab->view().traverse_the_history_to_step(step);
    });
    button->setMenu(menu);
    button->setPopupMode(QToolButton::DelayedPopup);
    QObject::connect(button, &QToolButton::clicked, button, [button, direction] {
        if (!button->click_opens_in_new_tab())
            button->play_icon_motion(direction < 0 ? ToolbarButton::IconMotion::NudgeLeft : ToolbarButton::IconMotion::NudgeRight);
    });
    button->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(button, &QToolButton::customContextMenuRequested, button, [button, menu, populate_menu](QPoint const&) {
        populate_menu();
        if (!menu->isEmpty())
            button->showMenu();
    });
    return button;
}

void WindowToolbar::refresh_chrome_controls()
{
    if (auto* layout = m_toolbar->layout()) {
        layout->invalidate();
        layout->activate();
    }
    if (m_toolbar_container_layout) {
        m_toolbar_container_layout->invalidate();
        m_toolbar_container_layout->activate();
    }
    if (auto* layout = m_window_controls->layout()) {
        layout->invalidate();
        layout->activate();
    }

    m_toolbar->updateGeometry();
    m_toolbar->update();
    m_window_controls->update();
    if (m_window_controls_separator)
        m_window_controls_separator->update();
    if (m_minimize_window_button)
        m_minimize_window_button->update();
    if (m_maximize_window_button)
        m_maximize_window_button->update();
    if (m_close_window_button)
        m_close_window_button->update();
    if (m_menu_button)
        m_menu_button->update();
    if (m_all_tabs_button)
        m_all_tabs_button->update();
}

void WindowToolbar::set_window_controls_visible(bool visible)
{
    m_window_controls_visible = visible;
    // NB: The sidebar has no room for the window controls, and its toolbar is as tall as its two rows.
    if (m_arrangement == ToolbarArrangement::Sidebar)
        return;


    m_window_controls_separator->setVisible(visible && !uses_macos_titlebar());
    m_window_controls->setVisible(visible);
    m_toolbar->setFixedHeight(toolbar_height(visible));
    m_toolbar->layout()->setContentsMargins(toolbar_left_margin(visible && m_window_controls_on_left), 0, toolbar_right_margin(visible && !m_window_controls_on_left), 0);
    m_toolbar->layout()->invalidate();
}

// How far the navigation buttons sit past the toolbar's leading margin beside the collapsed sidebar, where any window
// controls on the left, the Ladybird button and the sidebar's toggle come before them. The window controls count even
// while the open sidebar holds them, as they are back in the toolbar once the sidebar has collapsed.
int WindowToolbar::lead_beside_collapsed_sidebar(QWidget const& ladybird_buttons, QSize sidebar_toggle_size, bool window_controls_visible) const
{
    auto toolbar_spacing = m_toolbar->layout()->spacing();
    auto controls_lead = window_controls_visible && m_window_controls_on_left;
    auto lead = toolbar_left_margin(controls_lead);
    if (controls_lead) {
        lead += m_window_controls->sizeHint().expandedTo(m_window_controls->minimumSize()).width() + toolbar_spacing;
        lead += m_window_controls_separator->width() + toolbar_spacing;
    }
    // Custom window controls take the place of the leading margin, so the lead counts from the margin the toolbar has
    // now.
    lead -= toolbar_left_margin(m_window_controls_visible && m_window_controls_on_left);

    auto slot_width = m_sidebar_slot->layout()->sizeHint().width();
    auto slot_spacing = m_sidebar_slot->layout()->spacing();
    if (ladybird_buttons.parentWidget() != m_sidebar_slot) {
        slot_width += ladybird_buttons.sizeHint().width() + slot_spacing;
        if (!sidebar_toggle_size.isEmpty())
            slot_width += sidebar_toggle_size.width() + slot_spacing;
    }
    return lead + slot_width + toolbar_spacing;
}

// While the sidebar opens or closes, the toolbar's contents keep clear of where the collapsed sidebar's buttons sit.
void WindowToolbar::set_leading_room(int room)
{
    if (m_arrangement == ToolbarArrangement::Sidebar)
        return;
    auto has_custom_window_controls = m_window_controls_visible;
    auto left_margin = toolbar_left_margin(has_custom_window_controls && m_window_controls_on_left) + room;
    auto margins = m_toolbar->layout()->contentsMargins();
    if (margins.left() == left_margin)
        return;
    margins.setLeft(left_margin);
    m_toolbar->layout()->setContentsMargins(margins);
    // NB: The toolbar moves along with the sidebar's edge at once, so its contents must too, or they lag a frame behind.
    m_toolbar->layout()->activate();
}

void WindowToolbar::activate_layout()
{
    m_toolbar->layout()->activate();
}

void WindowToolbar::update_window_control_icons()
{
    if (!m_minimize_window_button || !m_maximize_window_button || !m_close_window_button)
        return;

    auto is_maximized = window()->isMaximized();
    m_minimize_window_button->setIcon(create_chrome_icon(ChromeIcon::WindowMinimize, Theme::chrome_palette(*this)));
    m_maximize_window_button->setIcon(create_chrome_icon(is_maximized ? ChromeIcon::WindowRestore : ChromeIcon::WindowMaximize, Theme::chrome_palette(*this)));
    m_maximize_window_button->setToolTip(is_maximized ? QObject::tr("Restore") : QObject::tr("Maximize"));
    m_close_window_button->setIcon(create_chrome_icon(ChromeIcon::WindowClose, Theme::chrome_palette(*this)));
}

void WindowToolbar::set_vertical_tabs_enabled(bool enabled)
{
    // The page's separator supplies the bottom border, leaving the toolbar open above the sidebar.
    setProperty("verticalTabs", enabled);
    style()->unpolish(this);
    style()->polish(this);
    update();

    m_toolbar->setProperty(WINDOW_DRAG_REGION_PROPERTY, true);
    m_toolbar->layout()->invalidate();
}

// NB: The bar below the toolbar draws the line under both.
void WindowToolbar::set_bookmarks_bar_below(bool below)
{
    if (property("bookmarksBarBelow").toBool() == below)
        return;
    setProperty("bookmarksBarBelow", below);
    style()->unpolish(this);
    style()->polish(this);
    update();
}

void WindowToolbar::set_brand_band_host(QBoxLayout* host, int index)
{
    auto* target_layout = host ? host : m_toolbar_container_layout;
    if (m_brand_band_layout == target_layout) {
        if (host) {
            auto current_index = target_layout->indexOf(m_brand_band);
            auto target_index = index < 0 ? target_layout->count() : index;
            if (current_index >= 0 && current_index < target_index)
                --target_index;
            if (current_index != target_index) {
                target_layout->removeWidget(m_brand_band);
                target_layout->insertWidget(target_index, m_brand_band);
                target_layout->invalidate();
            }
        }
        return;
    }

    if (m_brand_band_layout)
        m_brand_band_layout->removeWidget(m_brand_band);
    m_brand_band->setParent(target_layout->parentWidget());
    if (index >= 0)
        target_layout->insertWidget(index, m_brand_band);
    else
        target_layout->addWidget(m_brand_band);
    m_brand_band_layout = target_layout;
    m_brand_band_in_toolbar = target_layout == m_toolbar_container_layout;
    m_brand_band->setVisible(m_brand_band_visible);
    target_layout->invalidate();
    updateGeometry();
    if (parentWidget())
        parentWidget()->updateGeometry();
}

bool WindowToolbar::event(QEvent* event)
{
    // An inactive window's toolbar icons drop to the muted color.
    if (event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate)
        recreate_icons();

    if (event->type() == QEvent::PaletteChange) {
        update_chrome_style();
        recreate_icons();
    }

    // NB: The monitor's row lies outside the toolbar, and leaves with it, as in full screen.
    if (event->type() == QEvent::Show || event->type() == QEvent::Hide)
        update_performance_monitor_row();

    if (event->type() == QEvent::Move || event->type() == QEvent::Resize)
        update_update_button_corner();

    return QWidget::event(event);
}

void WindowToolbar::update_home_button()
{
    m_home_button->setVisible(Application::settings().appearance().show_home_button);
}

void WindowToolbar::appearance_changed()
{
    Theme::set_chrome_roundness(Application::settings().appearance().effective_chrome_roundness());
    auto application_font = QApplication::font();
    setFont(application_font);
    m_toolbar->setFont(application_font);
    m_toolbar->setFixedHeight(toolbar_height(m_window_controls_visible));
    update_chrome_style();
    refresh_chrome_controls();
    update_field_panel();
    if (m_downloads_popover && m_downloads_popover->isVisible()) {
        m_downloads_popover->setFont(application_font);
        m_downloads_popover->update_chrome_style(palette());
        position_downloads_popover();
    }
    updateGeometry();
}

void WindowToolbar::tab_settings_changed()
{
    recreate_icons();
}

void WindowToolbar::search_engine_settings_changed()
{
    update_search_field();
    if (m_search_field && m_search_field->hasFocus())
        query_search_field_suggestions(m_search_field->text());
}

void WindowToolbar::update_search_field()
{
    VERIFY(++m_search_field_suggestion_query_id != 0);
    m_search_field_suggestion_provider->cancel();
    m_search_field_suggestions.clear();
    m_search_field_suggestion_model->setStringList({});
    auto const& settings = Application::settings().search_engine_settings();
    bool enabled = settings.search_field_enabled;
    bool button_mode = settings.search_field_is_button;
    m_search_field_container->setVisible(enabled);
    if (!enabled) {
        m_search_field_is_expanded = false;
        return;
    }
    bool show_button = button_mode;
    bool show_text_field = !button_mode || m_search_field_is_expanded;
    m_search_field->setVisible(show_text_field);
    m_search_field_button->setVisible(show_button);
    if (auto engine = Application::settings().search_engine_for(m_is_private); engine.has_value()) {
        if (settings.show_engine_nickname && !engine->nickname.is_empty())
            m_search_field->setPlaceholderText(QObject::tr("Search with @") + qstring_from_ak_string(engine->nickname));
        else
            m_search_field->setPlaceholderText(QObject::tr("Search with ") + qstring_from_ak_string(engine->name));
        auto accessible_search_name = QObject::tr("Search with ") + qstring_from_ak_string(engine->name);
        m_search_field->setAccessibleName(accessible_search_name);
        m_search_field_button->setAccessibleName(accessible_search_name);
        auto search_icon = settings.show_engine_icon ? create_chrome_icon(ChromeIcon::Search, Theme::chrome(*m_search_field_button).text) : QIcon {};
        m_search_field_button->setIcon(search_icon);
        if (m_search_field_engine_icon_action) {
            m_search_field->removeAction(m_search_field_engine_icon_action);
            delete m_search_field_engine_icon_action;
            m_search_field_engine_icon_action = nullptr;
        }
        if (settings.show_engine_icon)
            m_search_field_engine_icon_action = m_search_field->addAction(search_icon, QLineEdit::LeadingPosition);
        m_search_field_button->setToolTip(accessible_search_name);
    } else {
        m_search_field->setPlaceholderText(QObject::tr("Choose a search engine in Settings"));
        m_search_field->setAccessibleName(QObject::tr("Search the web"));
        m_search_field_button->setAccessibleName(QObject::tr("Choose a search engine in Settings"));
        m_search_field_button->setIcon(settings.show_engine_icon ? create_chrome_icon(ChromeIcon::Search, Theme::chrome(*m_search_field_button).text) : QIcon {});
        m_search_field_button->setToolTip(QObject::tr("Choose a search engine in Settings"));
        if (m_search_field_engine_icon_action) {
            m_search_field->removeAction(m_search_field_engine_icon_action);
            delete m_search_field_engine_icon_action;
            m_search_field_engine_icon_action = nullptr;
        }
    }
}

void WindowToolbar::query_search_field_suggestions(QString const& text)
{
    m_search_field_suggestion_provider->cancel();
    VERIFY(++m_search_field_suggestion_query_id != 0);
    m_search_field_suggestion_model->setStringList({});
    if (text.trimmed().isEmpty())
        return;
    auto query = ak_string_from_qstring(text);
    bool local_scope_query = Application::settings().resolve_local_search_query(query).has_value();
    if (!local_scope_query && !Application::settings().search_engine_settings().search_field_suggestions_enabled)
        return;
    m_search_field_suggestion_provider->query(m_search_field_suggestion_query_id, AK::move(query), WebView::default_autocomplete_suggestion_limit);
}

void WindowToolbar::submit_search_field()
{
    auto show_error = [this](StringView message) {
        browser_window().statusBar()->showMessage(translated_ui_text(message), 8000);
    };
    VERIFY(++m_search_field_suggestion_query_id != 0);
    m_search_field_suggestion_provider->cancel();
    m_search_field_suggestion_model->setStringList({});
    auto query = m_search_field->text().trimmed();
    if (query.isEmpty())
        return;
    auto query_string = ak_string_from_qstring(query);
    if (Application::settings().resolve_local_search_query(query_string).has_value()) {
        show_error("Choose a local result to open; this query is not sent to a search service"sv);
        return;
    }
    auto resolved = Application::settings().resolve_search_query(m_is_private, query_string.bytes_as_string_view());
    if (!resolved.has_value()) {
        show_error("Choose a search engine in Settings before searching"sv);
        return;
    }
    if (resolved->used_nickname)
        Application::settings().remember_search_engine_use(resolved->engine);
    auto prepared = WebView::prepare_search_navigation(resolved->engine, resolved->query);
    if (prepared.is_error()) {
        show_error(prepared.error().string_literal());
        return;
    }
    if (!m_tab) {
        show_error("Select a tab before searching"sv);
        return;
    }
    if (Application::settings().search_engine_settings().always_search_in_new_tab)
        m_tab->view().open_navigation_in_new_tab(prepared.release_value(), Web::HTML::ActivateTab::Yes);
    else
        m_tab->view().load(prepared.release_value());
    if (!Application::settings().search_engine_settings().retain_typed_search_text)
        m_search_field->clear();
    if (Application::settings().search_engine_settings().search_field_is_button) {
        m_search_field_is_expanded = false;
        update_search_field();
    }
}

void WindowToolbar::config_variable_changed(WebView::ConfigVariableID variable)
{
    if (variable == WebView::ConfigVariableID::ShowFeedbackButton && m_feedback_button) {
        auto show_button = Application::settings().config_variable_as_bool(variable);
        if (!show_button && m_feedback_popover)
            m_feedback_popover->close();
        m_feedback_button_enabled = show_button;
        if (m_location_edit) {
            update_location_leading_controls();
            m_location_edit->set_embedded_leading_control(m_location_leading_controls, true);
        } else {
            m_feedback_button->hide();
        }
    }
    if (variable == WebView::ConfigVariableID::ShowTabPerformanceMonitor)
        update_performance_monitor_row();
}

void WindowToolbar::update_performance_monitor_row()
{
    auto enabled = Application::settings().config_variable_as_bool(WebView::ConfigVariableID::ShowTabPerformanceMonitor);
    m_performance_monitor_row->setVisible(enabled && isVisible());
}

void WindowToolbar::update_chrome_style()
{
    if (m_is_updating_chrome_style)
        return;
    m_is_updating_chrome_style = true;
    auto chrome_palette = Theme::chrome_palette(*this);
    auto const& brand_colors = Theme::chrome(chrome_palette);
    auto show_brand_band = brand_colors.brand_edge.isValid();
    auto brand_band_height = show_brand_band ? OPEN_CLANK_BRAND_BAND_HEIGHT : 0;
    m_brand_band_visible = show_brand_band;
    if (m_brand_band->height() != brand_band_height) {
        m_brand_band->setFixedHeight(brand_band_height);
        if (m_brand_band_layout)
            m_brand_band_layout->invalidate();
        updateGeometry();
        if (parentWidget())
            parentWidget()->updateGeometry();
    }
    m_brand_band->setVisible(show_brand_band);
    if (m_site_customizations_button) {
        m_site_customizations_button->setPalette(chrome_palette);
        m_site_customizations_button->update();
    }

    auto style_sheet = ChromeStyle::toolbar_container_style_sheet(chrome_palette);
    setStyleSheet(style_sheet);
    // NB: The sidebar's footer and top row lie outside the toolbar while the sidebar holds it, so what it shows there
    //     takes the style sheet itself.
    m_sidebar_footer->setStyleSheet(style_sheet);
    m_navigation_buttons->setStyleSheet(style_sheet);
    auto const& colors = Theme::chrome(Theme::chrome_palette(*this));
    auto row_palette = m_performance_monitor_row->palette();
    row_palette.setColor(QPalette::Window, colors.toolbar);
    row_palette.setColor(QPalette::WindowText, colors.text);
    m_performance_monitor_row->setPalette(row_palette);
    if (m_field_panel) {
        m_field_panel->setStyleSheet(style_sheet);
        m_field_panel->round_corners();
        m_field_panel->update();
    }
    if (m_downloads_popover)
        m_downloads_popover->update_chrome_style(palette());
    if (m_feedback_popover)
        m_feedback_popover->update_chrome_style(palette());
    if (m_extension_popover)
        m_extension_popover->update_chrome_style(palette());
    update_update_button_corner();
    if (m_update_popover) {
        m_update_popover->set_icon(update_popover_icon(m_is_private));
        m_update_popover->update_chrome_style(palette());
    }
    m_is_updating_chrome_style = false;
}

void WindowToolbar::recreate_icons()
{
    auto activity = ChromeStyle::window_activity(*this);
    m_navigate_back_action.action().setIcon(create_chrome_icon(ChromeIcon::Back, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    m_navigate_forward_action.action().setIcon(create_chrome_icon(ChromeIcon::Forward, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    m_reload_action->setIcon(create_chrome_icon(ChromeIcon::Reload, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    m_stop_action->setIcon(create_chrome_icon(ChromeIcon::Stop, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    m_home_action->setIcon(create_chrome_icon(ChromeIcon::Home, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    m_identity_button->setIcon(create_chrome_icon(ChromeIcon::IdentityMask, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    m_downloads_button->setIcon(create_chrome_icon(ChromeIcon::Download, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    if (m_feedback_button)
        m_feedback_button->setIcon(create_chrome_icon(ChromeIcon::Feedback, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    m_extensions_button->setIcon(create_chrome_icon(ChromeIcon::Extensions, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE));
    // NB: The button of an extension without an icon shows the extensions icon.
    update_extensions_button();
    update_window_control_icons();
}

void WindowToolbar::update_downloads_button()
{
    auto downloads = RemoteDownloads::the().downloads_of_session(m_is_private);
    auto button_state = downloads_button_state(downloads, m_queue_summary);

    if (button_state.completed_download_count > m_completed_download_count)
        m_downloads_button->play_icon_motion(ToolbarButton::IconMotion::Bob);
    m_completed_download_count = button_state.completed_download_count;
    m_downloads_button->set_progress(button_state.active_download_count > 0, button_state.active_download_progress);
    browser_window().set_failed_download_count(button_state.failed_download_count);
    m_downloads_button->set_needs_attention(browser_window().has_unseen_failed_downloads());

    auto tooltip = qstring_from_ak_string(button_state.tooltip);
    if (m_downloads_button->toolTip() != tooltip) {
        m_downloads_button->setToolTip(tooltip);
        m_downloads_button->setAccessibleName(tooltip);
    }
}

void WindowToolbar::schedule_downloads_refresh()
{
    if (!m_download_refresh_timer->isActive())
        m_download_refresh_timer->start();
}

JsonValue WindowToolbar::compact_downloads_snapshot()
{
    auto ids = browser_window().loaded_download_view_ids();
    if (ids.is_empty())
        return {};
    JsonObject request;
    request.set("operation"sv, "snapshot"sv);
    request.set("compact"sv, true);
    request.set("viewId"sv, ids.first());
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false) || !result.as_object().get_array("jobs"sv).has_value())
        return {};
    return result;
}

void WindowToolbar::download_action(StringView action, String const& id)
{
    auto views = browser_window().loaded_download_view_ids();
    if (views.is_empty())
        return;

    JsonArray ids;
    if (action == "clear"sv || action == "torrent"sv || action == "folder"sv) {
        // Resolve the current target by stable manager ID, never by the row index.
        auto snapshot = compact_downloads_snapshot();
        if (!snapshot.is_object())
            return;
        auto const& jobs = snapshot.as_object().get_array("jobs"sv).value();
        for (auto const& entry : jobs.values()) {
            auto const& job = entry.as_object();
            auto key = job.get_string("id"sv);
            if (!key.has_value())
                continue;
            if (action == "clear"sv) {
                if (finished_download(job))
                    ids.must_append(*key);
                continue;
            }
            if (*key != id)
                continue;
            auto state = job.get_string("state"sv);
            if (state != "complete"sv && state != "seeding"sv)
                return;
            QFileInfo file(qstring_from_ak_string(job.get_string("destination"sv).value_or(String {})));
            if (!file.isAbsolute() || !file.exists()) {
                browser_window().statusBar()->showMessage(QObject::tr("The downloaded file is no longer available."), 8000);
                return;
            }
            if (m_downloads_popover)
                m_downloads_popover->close();
            if (action == "torrent"sv) {
                if (file.isFile() && file.suffix().compare("torrent", Qt::CaseInsensitive) == 0)
                    open_torrent_picker(browser_window(), views.first(), m_is_private, file.absoluteFilePath());
            } else if (!QDesktopServices::openUrl(QUrl::fromLocalFile(file.isDir() ? file.absoluteFilePath() : file.absolutePath()))) {
                browser_window().statusBar()->showMessage(QObject::tr("Unable to open the download folder."), 8000);
            }
            return;
        }
        if (ids.is_empty())
            return;
        action = "remove"sv;
    } else {
        ids.must_append(id);
    }
    JsonObject request;
    request.set("operation"sv, "action"sv);
    request.set("viewId"sv, views.first());
    request.set("action"sv, action);
    request.set("ids"sv, AK::move(ids));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false))
        browser_window().statusBar()->showMessage(QObject::tr("Unable to update downloads."), 8000);
    schedule_downloads_refresh();
}

void WindowToolbar::update_downloads_popover()
{
    if (!m_downloads_popover || !m_downloads_popover->isVisible())
        return;

    auto snapshot = compact_downloads_snapshot();
    if (!snapshot.is_object()) {
        m_downloads_popover->close();
        return;
    }
    if (m_downloads_popover->set_downloads(snapshot.as_object()))
        position_downloads_popover();
}

void WindowToolbar::update_feedback_button()
{
    if (!m_feedback_button)
        return;

    auto crash_report_count = WebView::CrashReportOutbox::the().waiting_report_count();
    m_feedback_button->set_crash_reports_waiting(crash_report_count > 0);

    if (m_feedback_popover && m_feedback_popover->isVisible()) {
        m_feedback_popover->set_crash_report_count(crash_report_count);
        fit_feedback_popover();
    }
}

// Each extension with a toolbar button that the user did not take off the toolbar has a button of its own. The
// extensions button, which shows while any extension is loaded, has a menu of the others.
// Whether the extension runs in a window, which it does in a private one only if the user allows it.
static bool runs_in(WebView::IsPrivate is_private, Hub::ExtensionAction const& action)
{
    return is_private == WebView::IsPrivate::No || action.runs_in_private_windows;
}

void WindowToolbar::update_extensions_button()
{
    auto const& actions = extension_actions();
    m_extensions_button->setVisible(has_loaded_extensions());
    auto tab_id = m_tab && m_tab->is_loaded() ? Optional<u64> { m_tab->view().view_id() } : Optional<u64> {};
    // NB: A page action that the extension hides for the tab takes its button, and the popup that it anchors, away.
    if (m_extension_popover && m_extension_popover_extension_id.has_value()) {
        auto still_there = any_of(actions, [&](auto const& action) {
            return action.extension_id == *m_extension_popover_extension_id && (!action.is_page_action || extension_action_state(action, tab_id).enabled);
        });
        if (!still_there)
            m_extension_popover->dismiss();
    }

    auto activity = ChromeStyle::window_activity(*this);
    update_extensions_menu_rows(tab_id);
    Vector<Hub::ExtensionAction const*> pinned;
    for (auto const& action : actions) {
        // NB: A page action shows only for the tabs that the extension shows it for, and a disabled browser action
        //     shows greyed out.
        if (action.pinned && (!action.is_page_action || extension_action_state(action, tab_id).enabled))
            pinned.append(&action);
    }
    auto show_state = [&](QToolButton& button, Hub::ExtensionAction const& action) {
        auto const& state = extension_action_state(action, tab_id);
        auto icon = icon_of_extension_action(state);
        if (icon.isNull())
            icon = create_chrome_icon(ChromeIcon::Extensions, Theme::chrome_palette(*this), activity, TOOLBAR_ICON_SIZE);
        // NB: A button that the extension disabled for the tab shows so, but stays enabled for its context menu.
        if (!state.enabled)
            icon = QIcon(icon.pixmap(TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE, QIcon::Disabled));
        button.setIcon(icon_with_extension_badge(icon, state, TOOLBAR_ICON_SIZE, palette()));
        button.setToolTip(qstring_from_ak_string(state.title));
        button.setAccessibleName(qstring_from_ak_string(action.display_name));
        // NB: The button stays checked while the popup of its extension is open.
        button.setChecked(m_extension_popover && m_extension_popover->is_open() && m_extension_popover_extension_id == action.extension_id);
        button.setEnabled(runs_in(m_is_private, action));
    };

    // NB: The buttons that are there already show what changed, so that a button that the user presses is not replaced
    //     under the pointer. Only a change in which buttons there are, or in their order, makes them again.
    auto has_same_buttons = m_extension_buttons.size() == pinned.size();
    for (size_t i = 0; has_same_buttons && i < pinned.size(); ++i)
        has_same_buttons = m_extension_buttons[i]->property("extensionId").toString() == qstring_from_ak_string(pinned[i]->extension_id);
    if (has_same_buttons) {
        for (size_t i = 0; i < pinned.size(); ++i)
            show_state(*m_extension_buttons[i], *pinned[i]);
        m_extension_buttons_bar->setVisible(!m_extension_buttons.is_empty());
        return;
    }

    for (auto* button : m_extension_buttons)
        button->deleteLater();
    m_extension_buttons.clear();

    auto* bar_layout = static_cast<QHBoxLayout*>(m_extension_buttons_bar->layout());
    for (auto const* pinned_action : pinned) {
        auto const& action = *pinned_action;
        auto* button = new ToolbarButton(m_extension_buttons_bar);
        button->setCheckable(true);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setIconSize({ TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE });
        button->set_size(TOOLBAR_BUTTON_SIZE);
        button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
        // FIXME: Give the toolbar button of an extension a keyboard shortcut.
        button->setProperty("extensionId", qstring_from_ak_string(action.extension_id));
        show_state(*button, action);
        QObject::connect(button, &QToolButton::clicked, this, [this, button, extension_id = action.extension_id] {
            // NB: The Hub decides what the click does: it opens the popup that is in effect for the tab, or tells the
            //     extension of the click.
            auto is_open = m_extension_popover && m_extension_popover->is_open() && m_extension_popover_extension_id == extension_id;
            button->setChecked(is_open);
            if (is_open) {
                m_extension_popover->dismiss();
                return;
            }
            click_extension_action(extension_id);
        });
        button->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(button, &QToolButton::customContextMenuRequested, this, [this, extension_id = action.extension_id](QPoint const&) {
            show_extension_button_menu(extension_id);
        });
        bar_layout->addWidget(button, 0, Qt::AlignVCenter);
        m_extension_buttons.append(button);
    }
    m_extension_buttons_bar->setVisible(!m_extension_buttons.is_empty());
}

void WindowToolbar::click_extension_action(String const& extension_id, bool sidebar)
{
    if (m_tab && m_tab->is_loaded())
        HubConnection::the().async_extension_action_clicked(m_tab->view().view_id(), extension_id, sidebar);
}

// NB: The menu belongs to the toolbar, as the buttons are made again whenever an extension changes, as when its icon is
//     decoded, and its actions name the extension by its ID.
void WindowToolbar::show_extension_button_menu(String const& extension_id)
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QObject::connect(menu->addAction(QObject::tr("Remove from Toolbar")), &QAction::triggered, this, [extension_id] {
        HubConnection::the().async_set_extension_pinned(extension_id, false);
    });
    QObject::connect(menu->addAction(QObject::tr("Manage Extensions")), &QAction::triggered, Application::the().open_extensions_action(), &QAction::trigger);
    // NB: As in other browsers, the browser has its own entry for the options page, so extensions do not add one.
    auto has_options_page = any_of(extension_actions(), [&](auto const& action) {
        return action.extension_id == extension_id && action.has_options_page && runs_in(m_is_private, action);
    });
    if (has_options_page && m_tab && m_tab->is_loaded()) {
        QObject::connect(menu->addAction("Options"), &QAction::triggered, this, [this, extension_id] {
            if (m_tab && m_tab->is_loaded())
                HubConnection::the().async_open_extension_options_page(m_tab->view().view_id(), extension_id);
        });
    }
    if (m_tab && m_tab->is_loaded()) {
        auto& view = m_tab->view();
        auto request_id = allocate_browser_menu_request_id();
        auto response = HubConnection::the().send_sync_but_allow_failure<Messages::HubServer::ExtensionButtonMenuItems>(view.view_id(), request_id, extension_id);
        add_extension_menus(*menu, view, ExtensionMenuLocation::Button, response ? response->take_menus() : Vector<WebView::ExtensionMenu> {}, request_id);
    }
    menu->popup(QCursor::pos());
}

static void show_extension_menu_row_state(QToolButton& open_button, Hub::ExtensionActionState const& state, bool can_open)
{
    open_button.setIcon(icon_of_extension_action(state));
    open_button.setToolTip(qstring_from_ak_string(state.title));
    open_button.setEnabled(can_open);
}

// A row of the extensions menu: the extension, which a click on runs as one on its toolbar button, and a button that puts
// it in the toolbar.
static QWidgetAction* extension_menu_row(QMenu& menu, Hub::ExtensionAction const& action, Hub::ExtensionActionState const& state, bool can_open, Function<void()> on_open, Function<void()> on_pin)
{
    auto* row_action = new QWidgetAction(&menu);
    auto* row = new QWidget(&menu);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(4, 0, 4, 0);
    layout->setSpacing(2);

    auto* open_button = new QToolButton(row);
    open_button->setAutoRaise(true);
    open_button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    open_button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    open_button->setObjectName("extensionMenuOpenButton");
    // NB: A button takes '&' as the start of a shortcut, so the name escapes it to show as written.
    auto name = escape_ampersands(qstring_from_ak_string(action.display_name));
    open_button->setText(action.is_sidebar ? QString("Toggle %1 Sidebar").arg(name) : name);
    show_extension_menu_row_state(*open_button, state, can_open);
    QObject::connect(open_button, &QToolButton::clicked, &menu, [&menu, on_open = move(on_open)] {
        menu.close();
        on_open();
    });
    layout->addWidget(open_button, 1);

    auto* pin_button = new QToolButton(row);
    pin_button->setVisible(!action.is_sidebar);
    pin_button->setAutoRaise(true);
    pin_button->setText(QObject::tr("Pin"));
    pin_button->setToolTip(QObject::tr("Pin to Toolbar"));
    pin_button->setAccessibleName(QString(QObject::tr("Pin %1 to Toolbar")).arg(qstring_from_ak_string(action.display_name)));
    QObject::connect(pin_button, &QToolButton::clicked, &menu, [&menu, on_pin = move(on_pin)] {
        menu.close();
        on_pin();
    });
    layout->addWidget(pin_button);

    row_action->setDefaultWidget(row);
    row_action->setProperty("extensionId", qstring_from_ak_string(action.extension_id));
    row_action->setProperty("sidebar", action.is_sidebar);
    return row_action;
}

// NB: The rows of the menu while it is open show what changed, but stay the rows they were until it opens again.
void WindowToolbar::update_extensions_menu_rows(Optional<u64> tab_id)
{
    if (!m_extensions_menu->isVisible())
        return;
    for (auto* menu_action : m_extensions_menu->actions()) {
        auto* row_action = qobject_cast<QWidgetAction*>(menu_action);
        if (!row_action)
            continue;
        auto extension_id = row_action->property("extensionId").toString();
        auto* open_button = row_action->defaultWidget()->findChild<QToolButton*>("extensionMenuOpenButton");
        if (!open_button)
            continue;
        for (auto const& action : extension_actions()) {
            if (qstring_from_ak_string(action.extension_id) != extension_id || row_action->property("sidebar").toBool() != action.is_sidebar)
                continue;
            auto const& state = extension_action_state(action, tab_id);
            show_extension_menu_row_state(*open_button, state, state.enabled && runs_in(m_is_private, action));
        }
    }
}

void WindowToolbar::show_identity_menu()
{
    auto* hub = HubConnection::the_if_connected();
    if (!hub || !m_tab || !m_tab->is_loaded())
        return;

    // Keep the switch scoped to the page that opened the menu, including in a split window.
    auto view_id = m_tab->view().view_id();
    auto current = [this, owner = m_tab, view_id, url = m_tab->view().url()] {
        return owner && owner == m_tab && owner->is_loaded() && owner->view().view_id() == view_id
            && owner->view().url() == url && browser_window().current_tab() == owner;
    };
    auto state = hub->view_identity_menu_state(view_id);
    if (!current())
        return;

    auto* menu = new QMenu(m_identity_button);
    m_identity_menu = menu;
    menu->setObjectName("GribbleIdentityMenu");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    if (!state.error_message.is_empty()) {
        menu->addAction(translated_ui_text(state.error_message))->setEnabled(false);
    } else {
        menu->addSection(QObject::tr("User agent for this tab"));
        auto add_choice = [&](QMenu& parent, QString const& title, bool selected, bool follow, Optional<String> profile_id) {
            auto* action = parent.addAction(title);
            action->setCheckable(true);
            action->setChecked(selected);
            QObject::connect(action, &QAction::triggered, this, [this, current, view_id, revision = state.revision, selected, follow, profile_id] {
                auto* connection = HubConnection::the_if_connected();
                if (selected || !connection || !current())
                    return;
                // Hub validates the policy revision and reloads the same tab on success.
                auto result = connection->view_apply_tab_identity(view_id, revision, follow, profile_id);
                if (!result.error_message().is_empty())
                    browser_window().statusBar()->showMessage(translated_ui_text(result.error_message()), 8000);
            });
        };
        add_choice(*menu, QObject::tr("Follow site and browser settings"), state.follows_settings, true, {});
        add_choice(*menu, QObject::tr("Use native user agent"), state.native_override, false, {});
        if (!state.profiles.is_empty())
            menu->addSeparator();

        // Keep the presets one click away. Larger imported collections use their named groups.
        QHash<QString, QMenu*> groups;
        auto label = [menu](String const& text) {
            return menu->fontMetrics().elidedText(qstring_from_ak_string(text).simplified(), Qt::ElideRight, 320).replace('&', "&&");
        };
        for (auto const& profile : state.profiles) {
            auto* target = menu;
            auto selected = state.selected_profile_id == profile.id;
            if (state.profiles.size() > 16) {
                auto group = profile.group.is_empty() ? QObject::tr("Other profiles") : label(profile.group);
                auto*& submenu = groups[group];
                if (!submenu)
                    submenu = menu->addMenu(group);
                if (selected)
                    submenu->setIcon(m_identity_button->icon());
                target = submenu;
            }
            add_choice(*target, label(profile.label), selected, false, profile.id);
        }
    }
    menu->addSeparator();
    QObject::connect(menu->addAction(QObject::tr("Manage profiles and site rules…")), &QAction::triggered, this, [this, current] {
        if (current())
            BrowserCommandDispatcher::dispatch(*m_tab, "COMMAND_OPEN_IDENTITY_SETTINGS"sv, {});
    });

    auto below = m_arrangement == ToolbarArrangement::Row;
    auto position = m_identity_button->mapToGlobal(below ? m_identity_button->rect().bottomRight() : m_identity_button->rect().topRight());
    position.rx() -= menu->sizeHint().width();
    if (!below)
        position.ry() -= menu->sizeHint().height();
    menu->popup(position);
}

void WindowToolbar::show_extensions_menu()
{
    m_extensions_menu->clear();
    if (m_is_private == WebView::IsPrivate::Yes && !any_of(extension_actions(), [](auto const& action) { return action.runs_in_private_windows; })) {
        auto* note = m_extensions_menu->addAction("Extensions are off in private windows");
        note->setEnabled(false);
        m_extensions_menu->addSeparator();
    }
    bool has_rows = false;
    auto tab_id = m_tab && m_tab->is_loaded() ? Optional<u64> { m_tab->view().view_id() } : Optional<u64> {};
    for (auto const& action : extension_actions()) {
        if (action.pinned)
            continue;
        auto const& state = extension_action_state(action, tab_id);
        if (action.is_page_action && !state.enabled)
            continue;
        auto can_open = state.enabled && runs_in(m_is_private, action);
        auto open = [this, extension_id = action.extension_id, sidebar = action.is_sidebar] { click_extension_action(extension_id, sidebar); };
        auto pin = [extension_id = action.extension_id] { HubConnection::the().async_set_extension_pinned(extension_id, true); };
        m_extensions_menu->addAction(extension_menu_row(*m_extensions_menu, action, state, can_open, AK::move(open), AK::move(pin)));
        has_rows = true;
    }
    if (has_rows)
        m_extensions_menu->addSeparator();
    QObject::connect(m_extensions_menu->addAction(QObject::tr("Manage Extensions")), &QAction::triggered, Application::the().open_extensions_action(), &QAction::trigger);

    auto below = m_arrangement == ToolbarArrangement::Row;
    auto position = m_extensions_button->mapToGlobal(below ? m_extensions_button->rect().bottomLeft() : m_extensions_button->rect().topLeft());
    if (!below)
        position.ry() -= m_extensions_menu->sizeHint().height();
    m_extensions_menu->popup(position);
}

// The popup hangs from the button of its extension, or from the extensions button for one that is not in the toolbar.
QToolButton& WindowToolbar::extension_popup_anchor() const
{
    if (m_extension_popover_extension_id.has_value()) {
        auto id = qstring_from_ak_string(*m_extension_popover_extension_id);
        for (auto* button : m_extension_buttons) {
            if (button->property("extensionId").toString() == id)
                return *button;
        }
    }
    return *m_extensions_button;
}

// The popup opens only for the tab that the window shows, as the user opened it there. Its button shows that it is open
// from here on, and another click closes it, though its page may take a while to have something to show.
void WindowToolbar::open_extension_popup(RemoteView const& owner_view, u64 view_id, String const& extension_id, QString const& extension_name, Gfx::IntSize page_size)
{
    if (m_extension_popover && m_extension_popover->isVisible())
        m_extension_popover->close_immediately();
    else if (m_extension_popover)
        m_extension_popover->dismiss();

    auto* popover = new ExtensionPopover(this, owner_view, view_id, extension_name);
    m_extension_popover = popover;
    m_extension_popover_extension_id = extension_id;
    popover->on_visibility_change = [this, popover](bool visible) {
        if (m_extension_popover != popover)
            return;
        extension_popup_anchor().setChecked(visible);
    };
    popover->button = [this]() -> QWidget const& { return extension_popup_anchor(); };
    popover->on_size_change = [this, popover] {
        if (popover->isVisible())
            move_popover_to_button(*popover, extension_popup_anchor());
    };
    // NB: The card is sized for the screen that move_popover_to_button() keeps it on.
    popover->room_for_card = [this, popover] {
        auto& anchor = extension_popup_anchor();
        auto* screen = m_arrangement == ToolbarArrangement::Sidebar ? screen_for_popover_above(anchor) : screen_for_popover_below(anchor);
        // NB: The corner of the button may be off every screen, but the button itself is on one.
        if (!screen)
            screen = anchor.screen();
        auto width = screen ? screen->availableGeometry().width() : NumericLimits<int>::max();
        return QSize { width, room_for_popover_at_button(*popover, anchor) };
    };
    popover->on_ready_to_show = [this, popover] {
        // A popover that the user dismissed stays around for a moment.
        if (!popover->is_open())
            return;
        // The user may have gone to another window since the click, which the popover would take the keyboard from.
        if (!window()->isActiveWindow()) {
            popover->dismiss();
            return;
        }
        // NB: A Wayland compositor may not move a popup that is open, so the popover has to be in place as it is shown.
        move_popover_to_button(*popover, extension_popup_anchor());
        popover->show();
        move_popover_to_button(*popover, extension_popup_anchor());
        popover->raise();
    };
    popover->set_page_size(page_size);
    popover->update_chrome_style(palette());
    extension_popup_anchor().setChecked(true);
}

void WindowToolbar::fit_feedback_popover()
{
    m_feedback_popover->card().layout()->activate();
    m_feedback_popover->adjustSize();
    move_popover_to_button(*m_feedback_popover, *m_feedback_button);
}

void WindowToolbar::show_feedback_popover()
{
    if (!m_feedback_popover) {
        m_feedback_popover = new FeedbackPopover(this);
        m_feedback_popover->on_visibility_change = [this](bool visible) {
            m_feedback_button->setChecked(visible);
        };
        m_feedback_popover->on_report_site = [this] {
            if (m_tab)
                m_tab->view().report_website_issue();
        };
        m_feedback_popover->on_report_bug = [this] {
            browser_window().new_tab_from_url(Application::the().new_bug_report_url(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_current_tab());
        };
        m_feedback_popover->on_review_crash_reports = [this] {
            browser_window().new_tab_from_url(URL::about_crashes(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_current_tab());
        };
    }

    QString reportable_host;
    if (m_tab && m_tab->view().can_report_website_issue()) {
        if (m_tab->url().host().has_value())
            reportable_host = qstring_from_ak_string(m_tab->url().serialized_host());
    }
    auto crash_report_count = WebView::CrashReportOutbox::the().waiting_report_count();
    m_feedback_button->set_crash_reports_waiting(crash_report_count > 0);

    m_feedback_popover->update_chrome_style(palette());
    m_feedback_popover->set_reportable_host(reportable_host);
    m_feedback_popover->set_crash_report_count(crash_report_count);
    fit_feedback_popover();
    m_feedback_popover->show();
    move_popover_to_button(*m_feedback_popover, *m_feedback_button);
    m_feedback_popover->raise();
}

// The downloads hang from the downloads button. Without any, the downloads page opens instead.
void WindowToolbar::show_downloads_popover(TakesKeyboard takes_keyboard)
{
    auto snapshot = compact_downloads_snapshot();
    if (!snapshot.is_object()) {
        Application::the().open_downloads_action()->trigger();
        return;
    }
    browser_window().acknowledge_failed_downloads();

    if (!m_downloads_popover) {
        m_downloads_popover = new DownloadsPopover(m_is_private, this);
        m_downloads_popover->on_visibility_change = [this](bool visible) {
            m_downloads_button->setChecked(visible);
        };
        m_downloads_popover->on_action = [this](StringView action, String const& id) { download_action(action, id); };
        m_downloads_popover->on_clear_finished = [this] { download_action("clear"sv); };
        m_downloads_popover->on_count_changed = [this] { update_downloads_popover(); };
        m_downloads_popover->on_open_all_downloads = [this] {
            if (m_downloads_popover)
                m_downloads_popover->close();
            Application::the().open_downloads_action()->trigger();
        };
        m_downloads_popover->on_height_changed = [this] {
            position_downloads_popover();
        };
        m_downloads_popover->on_height_committed = [this](int height) {
            // The height lives in the Download Center's own state, not the global settings schema.
            auto view_ids = browser_window().loaded_download_view_ids();
            if (view_ids.is_empty())
                return;
            JsonObject request;
            request.set("operation"sv, "preferences"sv);
            request.set("viewId"sv, view_ids.first());
            JsonObject preferences;
            preferences.set("toolbarPopoverHeight"sv, static_cast<u32>(height));
            request.set("preferences"sv, AK::move(preferences));
            (void)RemoteDownloadCenter::the().request(request);
        };
        m_downloads_popover->on_window_geometry_change = [this] {
            position_downloads_popover();
        };
        m_downloads_popover->on_press_outside = [this](QPoint global_position) {
            // The downloads button opens and closes the popover itself.
            if (m_downloads_button->rect().contains(m_downloads_button->mapFromGlobal(global_position)))
                return;

            if (m_tab && m_tab->is_pointer_over_link()) {
                auto& view = m_tab->view();
                if (view.rect().contains(view.mapFromGlobal(global_position))) {
                    m_downloads_popover->defer_close();
                    return;
                }
            }
            m_downloads_popover->close();
        };
    }

    if (!m_downloads_popover->isVisible())
        m_downloads_popover->collapse();
    m_downloads_popover->update_chrome_style(palette());
    (void)m_downloads_popover->set_downloads(snapshot.as_object());
    if (!m_downloads_popover->isVisible())
        m_downloads_popover->set_takes_keyboard(takes_keyboard == TakesKeyboard::Yes);
    position_downloads_popover();
    m_downloads_popover->show();
    position_downloads_popover();
    m_downloads_popover->raise();
}

void WindowToolbar::position_downloads_popover()
{
    if (!m_downloads_popover)
        return;

    m_downloads_popover->fit_rows_in_view(room_for_popover_at_button(*m_downloads_popover, *m_downloads_button));
    m_downloads_popover->adjustSize();
    auto& card = m_downloads_popover->card();
    auto size = card.sizeHint();
    size.setWidth(DOWNLOADS_POPOVER_WIDTH);
    auto height = m_downloads_popover->preferred_height();
    if (auto* screen = m_downloads_button->screen()) {
        auto available = screen->availableGeometry();
        auto anchor = m_downloads_button->mapToGlobal(QPoint {});
        auto space = max(anchor.y() - available.top(), available.bottom() - anchor.y() - m_downloads_button->height());
        height = min(height, max(DOWNLOADS_POPOVER_MIN_HEIGHT, space - 12));
    }
    size.setHeight(height);
    card.setFixedSize(size);
    m_downloads_popover->adjustSize();

    move_popover_below(*m_downloads_popover, *m_downloads_button, PopoverAlignment::Trailing);
}

// While Ladybird offers an update, or a restart into one, the toolbar shows a button for it until the user acts on it.
// On macOS, the update button can end up in the window's rounded top trailing corner. There it keeps as far from the
// window's trailing edge as from its top, and rounds its own corner to follow the window's, a concentric curve around it.
void WindowToolbar::update_update_button_corner()
{
    static constexpr int gap_above_button = (browser_chrome_layout_policy().toolbar_height - ChromeStyle::UPDATE_BUTTON_HEIGHT) / 2;
    static constexpr int trailing_room_in_corner = gap_above_button - toolbar_right_margin(false);
    if (m_update_button->isHidden())
        return;

    auto in_window_corner = false;
#if defined(AK_OS_MACOS)
    auto window_corner_radius = appkit_window_corner_radius();
    if (!window()->isFullScreen()) {
        auto top_trailing = m_update_button->mapTo(window(), QPoint(m_update_button->width(), 0));
        in_window_corner = top_trailing.y() < window_corner_radius && window()->width() - top_trailing.x() < window_corner_radius;
    }
#else
    auto window_corner_radius = 0;
#endif

    // NB: The button's fill starts as far after the button before it as the address field ends before the button after it.
    m_update_button_margins = QMargins(TOOLBAR_LOCATION_FOCUS_RING_ROOM, 0, in_window_corner ? trailing_room_in_corner : 0, 0);
    auto top_trailing_radius = in_window_corner ? window_corner_radius - gap_above_button : qRound(Theme::chrome_corner_radius(ChromeStyle::CONTROL_FRAME_RADIUS));
    if (auto style_sheet = ChromeStyle::update_button_style_sheet(m_update_button_margins, top_trailing_radius); m_update_button->styleSheet() != style_sheet)
        m_update_button->setStyleSheet(style_sheet);
}

void WindowToolbar::set_update_button_label(Optional<QString> const& label)
{
    if (m_update_popover)
        m_update_popover->close();
    if (!label.has_value()) {
        m_update_button->hide();
        return;
    }
    m_update_button->setText(*label);
    m_update_button->show();
}

void WindowToolbar::show_update_popover(QString const& title, QString const& text, Optional<MessagePopover::Action> link, Optional<MessagePopover::Action> dismiss, MessagePopover::Action accept)
{
    open_update_popover(*m_update_button, title, text, AK::move(link), AK::move(dismiss), AK::move(accept));
}

// A check that finds nothing to install has no update button to point at. Its result hangs from the Ladybird button
// instead, whose menu has Check for Updates, and reaches over the chrome below it, where a page cannot draw.
void WindowToolbar::show_update_check_result_popover(QString const& title, QString const& text, Optional<MessagePopover::Action> dismiss, MessagePopover::Action accept)
{
    open_update_popover(browser_window().ladybird_button(), title, text, {}, AK::move(dismiss), AK::move(accept));
}

void WindowToolbar::open_update_popover(QWidget& anchor, QString const& title, QString const& text, Optional<MessagePopover::Action> link, Optional<MessagePopover::Action> dismiss, MessagePopover::Action accept)
{
    // NB: A popover that is still fading out is still a popup, which the new one would open as a child of on Wayland.
    if (m_update_popover)
        m_update_popover->close_immediately();
    m_update_popover = new MessagePopover(this, UPDATE_POPOVER_WIDTH, title, text, AK::move(dismiss), AK::move(accept), update_popover_icon(m_is_private), AK::move(link));
    m_update_popover->setAttribute(Qt::WA_DeleteOnClose);
    m_update_popover->set_shows_arrow(true);
    m_update_popover->set_passes_scrolling_through(true);
    auto points_at_update_button = &anchor == m_update_button;
    if (points_at_update_button)
        m_update_popover->on_visibility_change = [this](bool visible) { m_update_button->setChecked(visible); };
    m_update_popover->update_chrome_style(palette());
    m_update_popover->adjustSize();

    auto position = [&] {
        if (points_at_update_button) {
            // NB: A button that was only just shown has no place in its layout yet, and the sidebar may still widen for it.
            QApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            move_popover_to_button(*m_update_popover, *m_update_button, m_update_button->rect().marginsRemoved(m_update_button_margins));
            return;
        }
        auto& ladybird_button = browser_window().ladybird_button();
        auto is_on_trailing_side = ladybird_button.mapTo(&browser_window(), ladybird_button.rect().center()).x() > browser_window().width() / 2;
        move_popover_below(*m_update_popover, ladybird_button, is_on_trailing_side ? PopoverAlignment::Trailing : PopoverAlignment::Leading, ladybird_button.tile_rect().adjusted(0, 0, 0, -UPDATE_POPOVER_LADYBIRD_TILE_OVERLAP));
    };
    position();
    m_update_popover->show();
    position();
    m_update_popover->raise();
}

// A button on the toolbar row hangs its popover below it. In the sidebar's footer, at the bottom of the window, the
// popover stands on the button instead, reaching over the page.
void WindowToolbar::move_popover_to_button(Popover& popover, QWidget& button, Optional<QRect> button_rect)
{
    if (m_arrangement == ToolbarArrangement::Sidebar)
        move_popover_above(popover, button, PopoverAlignment::Leading, button_rect);
    else
        move_popover_below(popover, button, PopoverAlignment::Trailing, button_rect);
}

int WindowToolbar::room_for_popover_at_button(Popover const& popover, QWidget const& button) const
{
    if (m_arrangement == ToolbarArrangement::Sidebar)
        return room_for_popover_above(popover, button);
    // A popover that does not fit below its button goes above it.
    return max(room_for_popover_below(popover, button), room_for_popover_above(popover, button));
}

void WindowToolbar::download_added(WebView::FileDownloader::Download const& download)
{
    // NB: A window lists the downloads of its own browsing session only.
    if (download.is_private != m_is_private)
        return;
    // The progress ring signals new transfers. Refresh an open list without
    // raising a popup over the page or stealing focus from a download dialog.
    download_updated(download);
    if (m_downloads_popover) {
        m_downloads_popover->cancel_deferred_close();
        m_downloads_popover->scroll_to_top();
    }
}

void WindowToolbar::download_updated(WebView::FileDownloader::Download const& download)
{
    if (download.is_private != m_is_private)
        return;
    schedule_downloads_refresh();
}

void WindowToolbar::download_removed(u64, WebView::IsPrivate is_private)
{
    if (is_private != m_is_private)
        return;
    schedule_downloads_refresh();
}

}
