/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/GenericShorthands.h>
#include <UI/Qt/BuddyWidget.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Popover.h>
#include <UI/Qt/ScreenshotSelectionOverlay.h>

#include <QApplication>
#include <QButtonGroup>
#include <QEvent>
#include <QFontMetricsF>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QtMath>

namespace Ladybird {

static constexpr int INSTRUCTIONS_MARGIN = 16;
static constexpr int INSTRUCTIONS_PADDING = 16;
static constexpr int INSTRUCTIONS_BUTTON_SPACING = 8;
static constexpr int INSTRUCTIONS_ROW_SPACING = 12;
static constexpr int DIMMING_ALPHA = 110;
static constexpr int SCROLL_SETTLE_TIME_MS = 100;
static constexpr int MAXIMUM_SCROLL_ANIMATION_TIME_MS = 300;
static constexpr int BUDDY_SIZE = 68;

// The instructions stay on one line while the tab has room for it, and wrap rather than being cut off when it does not.
class InstructionsLabel final : public QLabel {
public:
    AK_ALLOC_WITH_KMALLOC;

    InstructionsLabel(QString const& text, QWidget* parent)
        : QLabel(text, parent)
    {
        setTextFormat(Qt::PlainText);
        setWordWrap(true);
    }

    virtual QSize sizeHint() const override
    {
        auto margins = contentsMargins();
        auto width = qCeil(QFontMetricsF(font()).horizontalAdvance(text())) + margins.left() + margins.right() + 1;
        return { width, heightForWidth(width) };
    }
};

// Shows the page as it was when the selection started or the user last scrolled it, so the user selects what they saw,
// not what the page has changed to since. The rest of the frame dims around the selection.
ScreenshotSelectionOverlay::ScreenshotSelectionOverlay(QImage frame, QWidget* parent, Purpose purpose)
    : QWidget(parent)
    , m_frame(AK::move(frame))
{
    setObjectName("LadybirdScreenshotSelection");
    setCursor(Qt::CrossCursor);
    setFocusPolicy(Qt::StrongFocus);

    m_scroll_settle_timer = new QTimer(this);
    m_scroll_settle_timer->setSingleShot(true);
    m_scroll_settle_timer->setInterval(SCROLL_SETTLE_TIME_MS);
    QObject::connect(m_scroll_settle_timer, &QTimer::timeout, this, [this] { cover_page(); });

    auto* instructions = new QFrame(this);
    instructions->setObjectName("ScreenshotSelectionInstructions");
    instructions->setAttribute(Qt::WA_StyledBackground);
    instructions->setCursor(Qt::OpenHandCursor);
    instructions->installEventFilter(this);
    cast_popover_shadow(*instructions);
    // The text goes above the buttons, with the close button beside it like a dialog's, so that it keeps the card's
    // width in a narrow tab rather than being squeezed into a column beside the buttons.
    auto* layout = new QVBoxLayout(instructions);
    layout->setContentsMargins(INSTRUCTIONS_PADDING, INSTRUCTIONS_PADDING, INSTRUCTIONS_PADDING, INSTRUCTIONS_PADDING);
    layout->setSpacing(INSTRUCTIONS_ROW_SPACING);
    auto* text_layout = new QHBoxLayout;
    text_layout->setSpacing(INSTRUCTIONS_BUTTON_SPACING);
    auto text = purpose == Purpose::ReportIssue ? tr("Drag to select the part of the page that shows the problem.") : tr("Drag a rectangle to select an area.");
    m_instructions_label = new InstructionsLabel(text, instructions);
    text_layout->addWidget(m_instructions_label, 1);
    layout->addLayout(text_layout);
    auto* format_layout = new QHBoxLayout;
    format_layout->setSpacing(INSTRUCTIONS_BUTTON_SPACING);
    QPushButton* png_format_button = nullptr;
    if (purpose == Purpose::SaveScreenshot) {
        auto* format_toggle = new QFrame(instructions);
        format_toggle->setObjectName("ScreenshotSelectionFormatToggle");
        format_toggle->setAttribute(Qt::WA_StyledBackground);
        format_toggle->setCursor(Qt::ArrowCursor);
        auto* toggle_layout = new QHBoxLayout(format_toggle);
        toggle_layout->setContentsMargins(2, 2, 2, 2);
        toggle_layout->setSpacing(2);

        auto* format_group = new QButtonGroup(format_toggle);
        format_group->setExclusive(true);

        auto add_format_button = [&](QString const& label, char const* object_name, Format format) {
            auto* button = new QPushButton(label, format_toggle);
            button->setObjectName(object_name);
            button->setCheckable(true);
            button->setChecked(format == Format::PNG);
            button->setFocusPolicy(Qt::TabFocus);
            button->setCursor(Qt::ArrowCursor);
            button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
            format_group->addButton(button);
            QObject::connect(button, &QPushButton::clicked, this, [this, format] {
                m_format = format;
            });
            toggle_layout->addWidget(button);
            m_buttons.append(button);
            return button;
        };

        png_format_button = add_format_button(tr("PNG"), "ScreenshotSelectionFormatPNGButton", Format::PNG);
        add_format_button(tr("JPG"), "ScreenshotSelectionFormatJPEGButton", Format::JPEG);
        add_format_button(tr("SVG"), "ScreenshotSelectionFormatSVGButton", Format::SVG);
        auto* archive_button = add_format_button(tr("MHTML"), "ScreenshotSelectionFormatMHTMLButton", Format::MHTML);
        archive_button->setToolTip(tr("Save a self-contained HTML archive of the capture"));
        format_layout->addWidget(format_toggle, 0, Qt::AlignVCenter);
    }
    format_layout->addStretch();
    layout->addLayout(format_layout);

    auto add_button = [&](QHBoxLayout& row, QString const& text, char const* object_name, auto on_click) {
        auto* button = new QPushButton(text, instructions);
        button->setObjectName(object_name);
        button->setFocusPolicy(Qt::TabFocus);
        button->setCursor(Qt::ArrowCursor);
        // The macOS style lays out a button by the bezel it would draw, which sits higher in the button than this style
        // sheet's border does. Laying the buttons out by their whole rect keeps them in line with the text and the padding.
        button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
        QObject::connect(button, &QPushButton::clicked, this, AK::move(on_click));
        row.addWidget(button, 0, Qt::AlignTop);
        m_buttons.append(button);
        return button;
    };

    if (purpose == Purpose::SaveScreenshot) {
        auto* mode_layout = new QHBoxLayout;
        mode_layout->setSpacing(INSTRUCTIONS_BUTTON_SPACING);
        auto* mode_group = new QButtonGroup(instructions);
        mode_group->setExclusive(true);
        auto* selection_mode = add_button(*mode_layout, tr("Rectangle"), "ScreenshotSelectionModeButton", [this] { set_element_selection(false); });
        selection_mode->setCheckable(true);
        selection_mode->setChecked(true);
        mode_group->addButton(selection_mode);
        auto* element_mode = add_button(*mode_layout, tr("Element"), "ScreenshotElementModeButton", [this] {
            auto on_requested = AK::move(on_element_requested);
            dismiss();
            if (on_requested)
                on_requested();
        });
        element_mode->setToolTip(tr("Element screenshots use PNG"));
        connect(png_format_button, &QPushButton::toggled, element_mode, &QWidget::setEnabled);
        mode_group->addButton(element_mode);
        auto* elements_mode = add_button(*mode_layout, tr("Select Elements"), "ScreenshotElementsModeButton", [this] { set_element_selection(true); });
        elements_mode->setCheckable(true);
        mode_group->addButton(elements_mode);
        auto* full_page_mode = add_button(*mode_layout, tr("Full Page"), "ScreenshotFullPageModeButton", [this] { use_full_page(); });
        mode_group->addButton(full_page_mode);
        layout->addLayout(mode_layout);
    }

    auto* button_layout = new QHBoxLayout;
    button_layout->setSpacing(INSTRUCTIONS_BUTTON_SPACING);
    button_layout->addStretch();
    layout->addLayout(button_layout);
    add_button(*button_layout, tr("Capture Visible Page"), "ScreenshotSelectionWholeFrameButton", [this] { use_whole_frame(); });
    // A report can go without a screenshot, and a saved screenshot can show all of the page rather than what is visible.
    if (purpose == Purpose::ReportIssue)
        add_button(*button_layout, tr("Continue Without Screenshot"), "ScreenshotSelectionSkipButton", [this] { skip(); });
    else {
        m_save_selection_button = add_button(*button_layout, tr("Save Selection"), "ScreenshotSelectionSaveButton", [this] { select(m_staged_selection); });
        m_save_selection_button->hide();
    }
    m_close_button = add_button(*text_layout, {}, "ScreenshotSelectionCancelButton", [this] { dismiss(); });
    m_close_button->setToolTip(tr("Close"));
    m_close_button->setAccessibleName(tr("Close"));

    m_instructions = instructions;
    if (purpose == Purpose::SaveScreenshot) {
        m_buddy = new BuddyWidget(*this);
        sync_buddy();
        setMouseTracking(true);
        instructions->setMouseTracking(true);
        for (auto* widget : instructions->findChildren<QWidget*>()) {
            widget->setMouseTracking(true);
            widget->installEventFilter(this);
        }
    }
    update_chrome_style();

    if (parent)
        setGeometry(parent->rect());
}

// The card is as large as its contents, however a restyle changes them, but no wider than the overlay. It sits centered
// at the top until the user moves it, and stays within the overlay either way.
void ScreenshotSelectionOverlay::place_instructions()
{
    auto available = rect().adjusted(INSTRUCTIONS_MARGIN, INSTRUCTIONS_MARGIN, -INSTRUCTIONS_MARGIN, -INSTRUCTIONS_MARGIN);
    auto width = qMax(m_instructions->minimumSizeHint().width(), qMin(m_instructions->sizeHint().width(), available.width()));
    auto height = m_instructions->hasHeightForWidth() ? m_instructions->heightForWidth(width) : m_instructions->sizeHint().height();

    auto position = m_instructions_position.value_or(QPoint { available.left() + (available.width() - width) / 2, available.top() });
    position.setX(qMax(available.left(), qMin(position.x(), available.right() + 1 - width)));
    position.setY(qMax(available.top(), qMin(position.y(), available.bottom() + 1 - height)));
    m_instructions->setGeometry({ position, QSize { width, height } });
    sync_buddy();
}

// The selection in the coordinates of this widget, which the frame is stretched across.
QRect ScreenshotSelectionOverlay::selection() const
{
    if (!m_drag_start.has_value())
        return m_staged_selection;
    QPoint top_left { qMin(m_drag_start->x(), m_drag_end.x()), qMin(m_drag_start->y(), m_drag_end.y()) };
    QSize size { qAbs(m_drag_end.x() - m_drag_start->x()), qAbs(m_drag_end.y() - m_drag_start->y()) };
    return QRect(top_left, size).intersected(rect());
}

QRect ScreenshotSelectionOverlay::rect_in_frame(QRect area) const
{
    Q_ASSERT(!size().isEmpty());
    auto scale_x = static_cast<qreal>(m_frame.width()) / width();
    auto scale_y = static_cast<qreal>(m_frame.height()) / height();
    auto left = qRound(area.x() * scale_x);
    auto top = qRound(area.y() * scale_y);
    auto right = qRound((area.x() + area.width()) * scale_x);
    auto bottom = qRound((area.y() + area.height()) * scale_y);
    return QRect(left, top, right - left, bottom - top).intersected(m_frame.rect());
}

void ScreenshotSelectionOverlay::set_element_selection(bool enabled)
{
    if (enabled == m_selecting_elements)
        return;

    m_selecting_elements = enabled;
    clear_selection();
    m_instructions_label->setText(enabled ? tr("Click elements to select or deselect them.") : tr("Drag a rectangle to select an area."));
    place_instructions();
    if (on_element_selection_changed)
        on_element_selection_changed(enabled);
}

void ScreenshotSelectionOverlay::clear_selection()
{
    m_staged_selection = {};
    m_selected_elements.clear();
    sync_buddy();
    if (m_save_selection_button)
        m_save_selection_button->hide();
    update();
}

void ScreenshotSelectionOverlay::toggle_selected_element(u64 node_id, QRect bounds)
{
    if (!m_selecting_elements || m_reveals_page)
        return;
    bounds = bounds.intersected(rect());
    if (bounds.isEmpty())
        return;

    auto removed = m_selected_elements.remove_first_matching([&](auto const& element) {
        return element.node_id == node_id || element.bounds == bounds;
    });
    if (!removed) {
        if (m_selected_elements.size() >= 64)
            return;
        m_selected_elements.append({ node_id, bounds });
    }

    m_staged_selection = {};
    for (auto const& element : m_selected_elements)
        m_staged_selection = m_staged_selection.united(element.bounds);
    sync_buddy();
    m_save_selection_button->setVisible(!m_selected_elements.is_empty());
    update();
}

void ScreenshotSelectionOverlay::select(QRect area)
{
    area = area.normalized().intersected(rect());
    auto minimum = m_selecting_elements ? 1 : minimum_selection_size;
    if (area.width() < minimum || area.height() < minimum || size().isEmpty())
        return;

    auto selected_frame_area = rect_in_frame(area);
    if (selected_frame_area.isEmpty())
        return;

    Vector<QRect> clip;
    for (auto const& element : m_selected_elements) {
        auto bounds = rect_in_frame(element.bounds).intersected(selected_frame_area);
        if (!bounds.isEmpty())
            clip.append(bounds);
    }
    if (m_selecting_elements && clip.is_empty())
        return;
    if (request_vector_capture(false, selected_frame_area, clip))
        return;
    if (clip.is_empty()) {
        finish(m_frame.copy(selected_frame_area));
        return;
    }

    QImage masked(selected_frame_area.size(), QImage::Format_ARGB32_Premultiplied);
    if (masked.isNull())
        return;
    masked.fill(m_format == Format::JPEG ? Qt::white : Qt::transparent);
    QRegion visible;
    for (auto const& bounds : clip)
        visible += bounds.translated(-selected_frame_area.topLeft());
    {
        QPainter painter(&masked);
        painter.setClipRegion(visible);
        painter.drawImage(masked.rect(), m_frame, selected_frame_area);
    }
    finish(AK::move(masked));
}

void ScreenshotSelectionOverlay::use_whole_frame()
{
    if (request_vector_capture(false))
        return;
    finish(m_frame);
}

void ScreenshotSelectionOverlay::use_full_page()
{
    if (request_vector_capture(true))
        return;
    dismiss();
    if (on_full_page_requested)
        on_full_page_requested(m_format);
}

bool ScreenshotSelectionOverlay::request_vector_capture(bool full_page, Optional<QRect> region, Vector<QRect> clip)
{
    if (!first_is_one_of(m_format, Format::SVG, Format::MHTML) || !on_vector_requested)
        return false;
    auto frame_size = m_frame.size();
    dismiss();
    on_vector_requested(m_format, full_page, region, frame_size, AK::move(clip));
    return true;
}

void ScreenshotSelectionOverlay::skip()
{
    finish({});
}

// While the page scrolls underneath, the overlay steps aside for the page to present itself as it does without one,
// rather than copying each frame the page paints. It still takes the input, so that a press starts a selection rather
// than reaching the page. Once the scrolling settles, or the user goes on selecting, the overlay takes the page's frame
// and covers it again.
void ScreenshotSelectionOverlay::page_did_scroll()
{
    if (m_drag_start.has_value())
        return;

    clear_selection();
    m_scroll_settle_timer->start();
    m_follow_frames_until.setRemainingTime(MAXIMUM_SCROLL_ANIMATION_TIME_MS);
    ++m_reveal_generation;
    if (m_reveals_page)
        return;

    m_reveals_page = true;
    sync_buddy();
    m_instructions->hide();
    update();
    if (on_page_visibility_change)
        on_page_visibility_change();
}

// The scrolling settles once the page stops moving, which it may go on doing for a moment after the last input, such as
// to scroll smoothly. A page that always paints, such as to play an animation, settles soon after the input anyway.
void ScreenshotSelectionOverlay::page_did_paint()
{
    if (m_reveals_page && !m_follow_frames_until.hasExpired())
        m_scroll_settle_timer->start();
}

void ScreenshotSelectionOverlay::cover_page()
{
    if (!m_reveals_page)
        return;

    m_scroll_settle_timer->stop();
    on_request_page_frame([self = QPointer { this }, generation = m_reveal_generation](QImage frame) {
        if (!self || !self->m_reveals_page || self->m_reveal_generation != generation)
            return;
        if (!frame.isNull())
            self->m_frame = AK::move(frame);
        self->m_reveals_page = false;
        self->sync_buddy();
        self->m_instructions->show();
        self->update();
        if (self->on_page_visibility_change)
            self->on_page_visibility_change();
        if (auto action = AK::move(self->m_action_once_page_is_covered)) {
            self->m_action_once_page_is_covered = nullptr;
            action();
        }
    });
}

// The frame that covers the page arrives later, so a selection or a capture made while the page is revealed waits for
// it, rather than taking the frame from before the page scrolled.
void ScreenshotSelectionOverlay::once_page_is_covered(Function<void()> action)
{
    if (!m_reveals_page) {
        action();
        return;
    }
    m_action_once_page_is_covered = AK::move(action);
    cover_page();
}

void ScreenshotSelectionOverlay::dismiss()
{
    m_scroll_settle_timer->stop();
    m_action_once_page_is_covered = nullptr;
    hide();
    if (on_close)
        on_close();
}

// The overlay closes before the screenshot is handed on, which may open something that takes the focus.
void ScreenshotSelectionOverlay::finish(QImage image)
{
    dismiss();
    if (on_raster_requested)
        on_raster_requested(AK::move(image), m_format);
    else if (on_finished)
        on_finished(AK::move(image));
}

QRect ScreenshotSelectionOverlay::buddy_rect() const
{
    QRect bounds { (width() - BUDDY_SIZE) / 2, (height() - BUDDY_SIZE) / 2, BUDDY_SIZE, BUDDY_SIZE };
    auto card = m_instructions->geometry();
    if (bounds.intersects(card)) {
        bounds.moveTop(card.bottom() + INSTRUCTIONS_MARGIN);
        if (!rect().contains(bounds))
            bounds.moveBottom(card.top() - INSTRUCTIONS_MARGIN);
    }
    return rect().contains(bounds) ? bounds : QRect {};
}

void ScreenshotSelectionOverlay::sync_buddy()
{
    if (!m_buddy)
        return;
    auto bounds = buddy_rect();
    m_buddy->setGeometry(bounds);
    m_buddy->setVisible(!bounds.isEmpty() && !m_drag_start.has_value() && m_staged_selection.isEmpty() && !m_reveals_page);
}

void ScreenshotSelectionOverlay::paintEvent(QPaintEvent*)
{
    if (m_reveals_page)
        return;

    QPainter painter(this);
    painter.drawImage(rect(), m_frame);

    auto selected = selection();
    QRegion dimmed { rect() };
    if (m_selecting_elements) {
        for (auto const& element : m_selected_elements)
            dimmed -= element.bounds;
    } else {
        dimmed -= selected;
    }
    painter.setClipRegion(dimmed);
    painter.fillRect(rect(), QColor(0, 0, 0, DIMMING_ALPHA));
    painter.setClipping(false);

    if (!selected.isEmpty()) {
        painter.setPen(QPen(palette().color(QPalette::Highlight), 2));
        if (m_selecting_elements) {
            for (auto const& element : m_selected_elements)
                painter.drawRect(element.bounds.adjusted(1, 1, -1, -1));
        } else {
            painter.drawRect(selected.adjusted(1, 1, -1, -1));
        }
    }
}

void ScreenshotSelectionOverlay::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    if (m_selecting_elements) {
        auto position = event->position();
        once_page_is_covered([this, position] {
            if (on_element_pick_requested)
                on_element_pick_requested(position);
        });
        return;
    }

    cover_page();
    m_drag_start = event->position().toPoint();
    m_drag_end = *m_drag_start;
    sync_buddy();
    update();
}

void ScreenshotSelectionOverlay::mouseMoveEvent(QMouseEvent* event)
{
    if (m_buddy)
        m_buddy->look_at(event->position());
    if (!m_drag_start.has_value())
        return;

    // Only the area the selection leaves or enters changes, along with the outline around it.
    auto previous_selection = selection();
    m_drag_end = event->position().toPoint();
    update(previous_selection.united(selection()).adjusted(-2, -2, 2, 2));
}

// A click without a drag selects nothing, so the user can try again.
void ScreenshotSelectionOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || !m_drag_start.has_value())
        return;
    m_drag_end = event->position().toPoint();
    auto selected = selection();
    m_drag_start.clear();
    sync_buddy();
    update();
    if (!m_save_selection_button) {
        once_page_is_covered([this, selected] { select(selected); });
        return;
    }
    if (selected.width() < minimum_selection_size || selected.height() < minimum_selection_size)
        return;
    once_page_is_covered([this, selected] {
        m_staged_selection = selected;
        sync_buddy();
        m_save_selection_button->show();
        m_save_selection_button->setFocus(Qt::OtherFocusReason);
        update();
    });
}

// The user drags the card out of the way of the part of the page they want to select, rather than starting a selection.
bool ScreenshotSelectionOverlay::eventFilter(QObject* object, QEvent* event)
{
    if (m_buddy && event->type() == QEvent::MouseMove)
        m_buddy->look_at(mapFromGlobal(static_cast<QMouseEvent&>(*event).globalPosition()));
    if (object != m_instructions)
        return QWidget::eventFilter(object, event);

    if (event->type() == QEvent::LayoutRequest)
        place_instructions();
    if (!first_is_one_of(event->type(), QEvent::MouseButtonPress, QEvent::MouseMove, QEvent::MouseButtonRelease))
        return QWidget::eventFilter(object, event);

    auto& mouse_event = static_cast<QMouseEvent&>(*event);
    auto position = mouse_event.globalPosition().toPoint();
    if (event->type() == QEvent::MouseButtonPress && mouse_event.button() == Qt::LeftButton) {
        m_instructions_grab_offset = position - m_instructions->pos();
        m_instructions->setCursor(Qt::ClosedHandCursor);
    } else if (event->type() == QEvent::MouseMove && m_instructions_grab_offset.has_value()) {
        m_instructions_position = position - *m_instructions_grab_offset;
        place_instructions();
        m_instructions_position = m_instructions->pos();
    } else if (event->type() == QEvent::MouseButtonRelease && mouse_event.button() == Qt::LeftButton) {
        m_instructions_grab_offset.clear();
        m_instructions->setCursor(Qt::OpenHandCursor);
    }
    return true;
}

void ScreenshotSelectionOverlay::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (m_selecting_elements)
        clear_selection();
    place_instructions();
}

void ScreenshotSelectionOverlay::keyPressEvent(QKeyEvent* event)
{
    switch (event->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter: {
        // A focused button does what it says. Otherwise, the whole frame is taken.
        QPointer<QPushButton> focused_button = qobject_cast<QPushButton*>(QApplication::focusWidget());
        if (focused_button && !m_buttons.contains_slow(focused_button.data()))
            focused_button = nullptr;
        once_page_is_covered([this, focused_button] {
            if (focused_button)
                focused_button->click();
            else
                use_whole_frame();
        });
        return;
    }
    case Qt::Key_Escape:
        dismiss();
        return;
    default:
        QWidget::keyPressEvent(event);
    }
}

// Tab moves between the selection and its buttons, and stays within the overlay rather than reaching the page or the
// review behind it.
bool ScreenshotSelectionOverlay::focusNextPrevChild(bool next)
{
    cover_page();

    Vector<QWidget*> stops { this };
    for (auto* button : m_buttons) {
        if (button->isVisible() && button->isEnabled())
            stops.append(button);
    }

    auto index = stops.find_first_index(QApplication::focusWidget()).value_or(0);
    index = next ? (index + 1) % stops.size() : (index + stops.size() - 1) % stops.size();
    stops[index]->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
    return true;
}

void ScreenshotSelectionOverlay::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::PaletteChange)
        update_chrome_style();
    QWidget::changeEvent(event);
}

void ScreenshotSelectionOverlay::update_chrome_style()
{
    m_instructions->setStyleSheet(ChromeStyle::screenshot_selection_style_sheet(palette()));
    m_close_button->setIcon(create_chrome_icon(ChromeIcon::Close, palette()));
}

}
