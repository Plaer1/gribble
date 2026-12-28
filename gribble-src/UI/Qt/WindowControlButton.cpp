/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/Application.h>
#include <UI/Qt/ChromeLayout.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/OpenClankAccents.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Theme.h>
#include <UI/Qt/WindowControlButton.h>

#include <AK/Assertions.h>
#include <AK/Vector.h>

#include <QBoxLayout>
#include <QGuiApplication>
#include <QEnterEvent>
#include <QIcon>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QStyle>
#include <QWidget>

#if defined(AK_OS_LINUX)
#    include <AK/ByteString.h>
#    include <AK/Optional.h>
#    include <AK/StringView.h>
#    include <LibCore/Environment.h>
#    include <LibFileSystem/FileSystem.h>
#    include <UI/Qt/BrowserWindow.h>
#    include <UI/Qt/StringUtils.h>

#    include <QApplication>
#    include <QDBusConnection>
#    include <QDBusMessage>
#    include <QDBusPendingCallWatcher>
#    include <QDBusPendingReply>
#    include <QDBusVariant>
#    include <QSettings>
#    include <QStandardPaths>
#    include <QThreadPool>
// NB: GLib uses "signals" as a name, which Qt defines as a keyword.
#    pragma push_macro("signals")
#    undef signals
#    include <gio/gio.h>
#    pragma pop_macro("signals")
#endif

namespace Ladybird {

// Some desktops space the window controls farther from the edge. Keep their hit targets
// and placement while drawing the same chrome control shape on either layout.
static constexpr int INSET_BUTTON_HIT_WIDTH = 30;
static constexpr int INSET_BUTTONS_TRAILING_GAP = 8;
// Match the height of the compact controls inside the address bar.
static constexpr int CONTROL_FACE_HEIGHT = 22;
static constexpr int CONTROL_FACE_SIDE_INSET = 2;
static constexpr auto pressed_outside_property = "pressedOutside";

static char const* object_name_for_type(ControlButton type)
{
    switch (type) {
    case ControlButton::Minimize:
    case ControlButton::Maximize:
        return "LadybirdWindowButton";
    case ControlButton::Close:
        return "LadybirdCloseWindowButton";
    }
    VERIFY_NOT_REACHED();
}

// The icon that the desktop's icon theme has for a window control. A theme without all of them gives none, so that its
// icons never sit next to our own glyphs.
static QIcon window_control_theme_icon(ControlButton type, bool is_maximized, QColor const& color)
{
    static auto const minimize = QStringLiteral("window-minimize-symbolic");
    static auto const maximize = QStringLiteral("window-maximize-symbolic");
    static auto const restore = QStringLiteral("window-restore-symbolic");
    static auto const close = QStringLiteral("window-close-symbolic");

    for (auto const& name : { minimize, maximize, restore, close }) {
        if (!QIcon::hasThemeIcon(name))
            return {};
    }

    switch (type) {
    case ControlButton::Minimize:
        return theme_icon_in_color(minimize, color);
    case ControlButton::Maximize:
        return theme_icon_in_color(is_maximized ? restore : maximize, color);
    case ControlButton::Close:
        return theme_icon_in_color(close, color);
    }
    VERIFY_NOT_REACHED();
}

WindowControlButton::WindowControlButton(ControlButton type, QString const& tool_tip, QSize icon_size, QSize button_size, QWidget* parent)
    : QToolButton(parent)
    , m_type(type)
{
    setObjectName(object_name_for_type(type));
    setToolTip(tool_tip);
    setIconSize(icon_size);
    setFixedSize(button_size);
    setFocusPolicy(Qt::NoFocus);
    // NB: The window follows the pointer across a button to show its resize cursor over the edge of the window.
    setMouseTracking(true);
    setProperty(pressed_outside_property, false);
}

void WindowControlButton::set_round(bool is_round)
{
    if (is_round)
        setFixedWidth(INSET_BUTTON_HIT_WIDTH);
    update();
}

void WindowControlButton::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    auto const& chrome = Theme::chrome(*this);
    auto mac_style = Application::is_initialized()
        ? Application::settings().appearance().mac_window_control_style.value_or(uses_macos_titlebar())
        : uses_macos_titlebar();
    auto face_height = min(mac_style ? 14 : CONTROL_FACE_HEIGHT, height() - 2);
    auto face_width = mac_style ? min(face_height, width() - 2) : width() - 2 * CONTROL_FACE_SIDE_INSET;
    QRectF surface { (width() - face_width) / 2.0, (height() - face_height) / 2.0, qreal(face_width), qreal(face_height) };
    auto outline = qGray(chrome.field.rgb()) < 128 ? QColor(Qt::white) : QColor(Qt::black);
    auto border = outline;
    border.setAlpha(68);
    QColor fill = chrome.field;
    if (mac_style) {
        switch (m_type) {
        case ControlButton::Close:
            fill = QColor(255, 95, 87);
            break;
        case ControlButton::Minimize:
            fill = QColor::fromRgb(open_clank_accents[1]);
            break;
        case ControlButton::Maximize:
            fill = QColor(40, 200, 64);
            break;
        }
        if (!isEnabled() || !window()->isActiveWindow())
            fill = chrome.hover;
        else if (isDown())
            fill = fill.darker(125);
    } else if (underMouse() || isDown()) {
        fill = isDown() ? Theme::panel().pressed : chrome.hover;
    }
    painter.setPen(QPen(border, 1));
    painter.setBrush(fill);
    auto radius = min(Theme::chrome_corner_radius(mac_style ? face_height / 2.0 : ChromeStyle::CONTROL_FRAME_RADIUS), (min(face_width, face_height) - 1) / 2.0);
    painter.drawRoundedRect(surface.adjusted(.5, .5, -.5, -.5), radius, radius);

    if (mac_style && !underMouse() && !hasFocus() && !isDown())
        return;

    if (!mac_style) {
        auto accent = m_type == ControlButton::Minimize ? 1 : m_type == ControlButton::Maximize ? 2 : 4;
        if (auto icon = window_control_theme_icon(m_type, window()->isMaximized(), QColor::fromRgb(open_clank_accents[accent])); !icon.isNull()) {
            QRect icon_rect { {}, iconSize() };
            icon_rect.moveCenter(surface.toRect().center());
            icon.paint(&painter, icon_rect);
            return;
        }
    }
    painter.translate(surface.center());
    if (mac_style)
        painter.scale(.65, .65);
    QPainterPath glyph;
    QColor ink;
    switch (m_type) {
    case ControlButton::Minimize:
        ink = QColor::fromRgb(open_clank_accents[1]);
        glyph.moveTo(-4, 1);
        glyph.lineTo(4, 1);
        break;
    case ControlButton::Maximize: {
        ink = QColor::fromRgb(open_clank_accents[2]);
        auto restoring = window()->isMaximized();
        for (int direction : { -1, 1 }) {
            QPointF corner(direction * (restoring ? 1 : 5), -direction * (restoring ? 1 : 5));
            auto wing = direction * (restoring ? -3 : 3);
            glyph.moveTo(corner - QPointF(wing, 0));
            glyph.lineTo(corner);
            glyph.lineTo(corner + QPointF(0, wing));
            glyph.moveTo(corner);
            glyph.lineTo(corner + QPointF(-wing, wing));
        }
        break;
    }
    case ControlButton::Close:
        ink = QColor::fromRgb(open_clank_accents[uses_macos_titlebar() ? 3 : 4]);
        glyph.moveTo(-4, -4);
        glyph.lineTo(4, 4);
        glyph.moveTo(-4, 4);
        glyph.lineTo(4, -4);
        break;
    }
    if (mac_style && (uses_macos_titlebar() || m_type != ControlButton::Close))
        ink = QColor(38, 36, 39);
    painter.setBrush(Qt::NoBrush);
    outline.setAlpha(mac_style ? 0 : 110);
    painter.setPen(QPen(outline, 2.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(glyph);
    painter.setPen(QPen(ink, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(glyph);
}

struct DesktopWindowButtons {
    bool shows(ControlButton button) const
    {
        switch (button) {
        case ControlButton::Minimize:
            return minimize;
        case ControlButton::Maximize:
            return maximize;
        case ControlButton::Close:
            return close;
        }
        VERIFY_NOT_REACHED();
    }

    bool operator==(DesktopWindowButtons const&) const = default;

    bool minimize { true };
    bool maximize { true };
    bool close { true };
    bool round { true };
    bool on_left { false };
    Vector<ControlButton, 3> order { ControlButton::Minimize, ControlButton::Maximize, ControlButton::Close };
};

#if defined(AK_OS_LINUX)
static constexpr auto WM_PREFERENCES_SCHEMA = "org.gnome.desktop.wm.preferences";
static constexpr auto BUTTON_LAYOUT_KEY = "button-layout";

// https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.Settings.html
static constexpr auto PORTAL_BUS_NAME = "org.freedesktop.portal.Desktop";
static constexpr auto PORTAL_OBJECT_PATH = "/org/freedesktop/portal/desktop";
static constexpr auto SETTINGS_INTERFACE = "org.freedesktop.portal.Settings";

static bool is_inside_flatpak()
{
    return FileSystem::exists("/.flatpak-info"sv);
}

static DesktopWindowButtons& desktop_window_buttons();

static void set_gnome_button_layout(DesktopWindowButtons& buttons, StringView layout)
{
    // The layout lists the buttons on the left of a colon and those on the right after it, such as "appmenu:close".
    buttons.minimize = layout.contains("minimize"sv);
    buttons.maximize = layout.contains("maximize"sv);
    buttons.close = layout.contains("close"sv);
}

static void apply_portal_button_layout(QString const& layout)
{
    auto& buttons = desktop_window_buttons();
    auto previous_buttons = buttons;
    set_gnome_button_layout(buttons, ak_byte_string_from_qstring(layout));
    if (buttons == previous_buttons)
        return;

    for (auto* widget : QApplication::allWidgets()) {
        if (auto* button = as_if<WindowControlButton>(widget))
            button->setVisible(buttons.shows(button->type()));
    }
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (auto* window = as_if<BrowserWindow>(widget))
            window->window_control_buttons_changed();
    }
}

static void read_button_layout(QDBusConnection const& bus, bool use_deprecated_read = false)
{
    auto message = QDBusMessage::createMethodCall(PORTAL_BUS_NAME, PORTAL_OBJECT_PATH, SETTINGS_INTERFACE, use_deprecated_read ? "Read" : "ReadOne");
    message << QString(WM_PREFERENCES_SCHEMA) << QString(BUTTON_LAYOUT_KEY);
    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(message), qApp);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, qApp, [bus, use_deprecated_read](QDBusPendingCallWatcher* watcher) {
        watcher->deleteLater();
        QDBusPendingReply<QDBusVariant> reply = *watcher;
        if (reply.isError()) {
            if (!use_deprecated_read && reply.error().type() == QDBusError::UnknownMethod)
                read_button_layout(bus, true);
            return;
        }

        auto value = reply.value().variant();
        if (value.typeId() == qMetaTypeId<QDBusVariant>())
            value = value.value<QDBusVariant>().variant();
        if (value.typeId() == QMetaType::QString)
            apply_portal_button_layout(value.toString());
    });
}

void read_portal_button_layout()
{
    QThreadPool::globalInstance()->start([application = QCoreApplication::instance()] {
        auto bus = QDBusConnection::sessionBus();
        if (bus.isConnected())
            QMetaObject::invokeMethod(application, [bus] { read_button_layout(bus); });
    });
}

static Optional<ByteString> read_gsettings_button_layout()
{
    auto* source = g_settings_schema_source_get_default();
    auto* schema = source ? g_settings_schema_source_lookup(source, WM_PREFERENCES_SCHEMA, TRUE) : nullptr;
    if (!schema)
        return {};
    g_settings_schema_unref(schema);

    auto* settings = g_settings_new(WM_PREFERENCES_SCHEMA);
    auto* layout = g_settings_get_string(settings, BUTTON_LAYOUT_KEY);
    ByteString result { layout };
    g_free(layout);
    g_object_unref(settings);
    return result;
}

static Optional<ByteString> read_gtk_decoration_layout()
{
    for (auto const& path : QStandardPaths::locateAll(QStandardPaths::GenericConfigLocation, "gtk-3.0/settings.ini")) {
        auto* key_file = g_key_file_new();
        Optional<ByteString> layout;
        if (g_key_file_load_from_file(key_file, path.toUtf8().constData(), G_KEY_FILE_NONE, nullptr)) {
            if (auto* value = g_key_file_get_string(key_file, "Settings", "gtk-decoration-layout", nullptr)) {
                layout = ByteString { value };
                g_free(value);
            }
        }
        g_key_file_unref(key_file);
        if (layout.has_value())
            return layout;
    }
    return {};
}

static Vector<ControlButton, 3> kwin_layout_buttons(QString const& letters)
{
    Vector<ControlButton, 3> buttons;
    for (auto letter : letters) {
        switch (letter.unicode()) {
        case 'I':
            buttons.append(ControlButton::Minimize);
            break;
        case 'A':
            buttons.append(ControlButton::Maximize);
            break;
        case 'X':
            buttons.append(ControlButton::Close);
            break;
        default:
            break;
        }
    }
    return buttons;
}

static Vector<ControlButton, 3> gtk_layout_buttons(StringView names)
{
    Vector<ControlButton, 3> buttons;
    names.for_each_split_view(',', SplitBehavior::Nothing, [&](StringView name) {
        if (name == "minimize"sv) {
            buttons.append(ControlButton::Minimize);
        } else if (name == "maximize"sv) {
            buttons.append(ControlButton::Maximize);
        } else if (name == "close"sv) {
            buttons.append(ControlButton::Close);
        }
    });
    return buttons;
}
#endif

// The window controls follow the desktop's settings; GNOME's buttons are drawn as circles.
static DesktopWindowButtons read_desktop_window_buttons()
{
    DesktopWindowButtons buttons;

#if defined(AK_OS_LINUX)
    auto desktop = Core::Environment::get("XDG_CURRENT_DESKTOP"sv);
    if (!desktop.has_value())
        return buttons;

    if (auto desktops = desktop->split_view(Core::Environment::PATH_SEPARATOR); desktops.contains_slow("KDE"sv)) {
        Vector<ControlButton, 3> left;
        Vector<ControlButton, 3> right;
        if (auto config_file = QStandardPaths::locate(QStandardPaths::GenericConfigLocation, "kwinrc"); !config_file.isEmpty()) {
            QSettings settings(config_file, QSettings::IniFormat);
            settings.beginGroup("org.kde.kdecoration2");
            left = kwin_layout_buttons(settings.value("ButtonsOnLeft", "MS").toString());
            right = kwin_layout_buttons(settings.value("ButtonsOnRight", "HIAX").toString());
        } else if (is_inside_flatpak()) {
            // Plasma copies the KWin layout into the GTK settings, which a Flatpak can read.
            auto layout = read_gtk_decoration_layout();
            if (!layout.has_value())
                return buttons;
            auto colon = layout->find(':');
            left = gtk_layout_buttons(colon.has_value() ? layout->substring_view(0, *colon) : layout->view());
            if (colon.has_value())
                right = gtk_layout_buttons(layout->substring_view(*colon + 1));
        } else {
            return buttons;
        }

        // Keep the controls together on the side containing the close button.
        buttons.on_left = left.contains_slow(ControlButton::Close);
        buttons.order = move(left);
        buttons.order.extend(move(right));

        buttons.minimize = buttons.order.contains_slow(ControlButton::Minimize);
        buttons.maximize = buttons.order.contains_slow(ControlButton::Maximize);
        buttons.close = buttons.order.contains_slow(ControlButton::Close);

        return buttons;
    } else if (!desktops.contains_slow("GNOME"sv) && Core::Environment::get("XDG_SESSION_TYPE"sv) != "wayland"sv) {
        // NB: On Wayland, GTK reads the GNOME layout on other desktops too, so we follow it there as well. On X11, GTK
        //     takes the layout from the desktop's XSettings daemon instead.
        return buttons;
    }

    // Inside a Flatpak, GSettings only sees the defaults of the runtime's own schemas.
    if (is_inside_flatpak()) {
        read_portal_button_layout();
    } else if (auto layout = read_gsettings_button_layout(); layout.has_value()) {
        set_gnome_button_layout(buttons, *layout);
    }
#elif defined(AK_OS_WINDOWS)
    buttons.round = false;
#endif

    return buttons;
}

static DesktopWindowButtons& desktop_window_buttons()
{
    static auto buttons = read_desktop_window_buttons();
    return buttons;
}

bool window_controls_on_left()
{
    if constexpr (uses_macos_titlebar())
        return true;
    if (Application::is_initialized()) {
        auto const& appearance = Application::settings().appearance();
        if (appearance.mac_window_controls_on_left.has_value())
            return *appearance.mac_window_controls_on_left;
    }
    return uses_macos_titlebar() || desktop_window_buttons().on_left;
}

void set_window_control_button_order(QWidget& container, bool on_left)
{
    auto* layout = static_cast<QBoxLayout*>(container.layout());
    auto const& desktop = desktop_window_buttons();
    auto explicit_position = Application::is_initialized() && Application::settings().appearance().mac_window_controls_on_left.has_value();
    Vector<ControlButton, 3> order = desktop.order;
    if (uses_macos_titlebar() || explicit_position) {
        order = on_left
            ? Vector<ControlButton, 3> { ControlButton::Close, ControlButton::Minimize, ControlButton::Maximize }
            : Vector<ControlButton, 3> { ControlButton::Minimize, ControlButton::Maximize, ControlButton::Close };
    }
    Vector<WindowControlButton*, 3> buttons;
    for (auto* child : container.children()) {
        if (auto* button = dynamic_cast<WindowControlButton*>(child)) {
            layout->removeWidget(button);
            buttons.append(button);
        }
    }
    for (auto type : order) {
        for (auto* button : buttons) {
            if (button->type() == type) {
                layout->addWidget(button);
                break;
            }
        }
    }
    auto reverse = !uses_macos_titlebar() && !explicit_position && on_left != desktop.on_left;
    layout->setDirection(reverse ? QBoxLayout::RightToLeft : QBoxLayout::LeftToRight);
    layout->activate();
}

void activate_window_zoom(QWidget& window)
{
#if defined(AK_OS_MACOS)
    // As in the system traffic lights, Option chooses zoom instead of Full Screen.
    if (!QGuiApplication::keyboardModifiers().testFlag(Qt::AltModifier)) {
        if (window.isFullScreen())
            window.showNormal();
        else
            window.showFullScreen();
        return;
    }
#endif
    if (window.isMaximized())
        window.showNormal();
    else
        window.showMaximized();
}

WindowControlButtons create_window_control_buttons(QWidget& parent, char const* object_name, QSize icon_size, QSize button_size)
{
    auto* container = new QWidget(&parent);
    container->setObjectName(object_name);

    auto* layout = new QHBoxLayout(container);
    layout->setSpacing(0);
    layout->setContentsMargins(0, 0, 0, 0);

    if constexpr (uses_macos_titlebar()) {
        // AppKit owns the traffic lights. Reserve their leading space in
        // whichever row currently occupies the title bar.
        container->setFixedSize(84, button_size.height());
        container->setAttribute(Qt::WA_TransparentForMouseEvents);
        return { container };
    }

    auto* minimize = new WindowControlButton(ControlButton::Minimize, QObject::tr("Minimize"), icon_size, button_size, container);
    auto* maximize = new WindowControlButton(ControlButton::Maximize, QObject::tr("Maximize"), icon_size, button_size, container);
    auto* close = new WindowControlButton(ControlButton::Close, QObject::tr("Close"), icon_size, button_size, container);
    auto const& desktop_buttons = desktop_window_buttons();
    for (auto* button : { minimize, maximize, close }) {
        button->setVisible(desktop_buttons.shows(button->type()));
        button->set_round(desktop_buttons.round);
    }
    if (desktop_buttons.round)
        layout->setContentsMargins(0, 0, INSET_BUTTONS_TRAILING_GAP, 0);

    set_window_control_button_order(*container, window_controls_on_left());
    return { container, minimize, maximize, close };
}

void WindowControlButton::enterEvent(QEnterEvent* event)
{
    QToolButton::enterEvent(event);

    if (!m_tracking_press)
        return;

    setDown(true);
    set_pressed_outside(false);
}

void WindowControlButton::leaveEvent(QEvent* event)
{
    QToolButton::leaveEvent(event);

    if (!m_tracking_press)
        return;

    setDown(false);
    set_pressed_outside(true);
}

void WindowControlButton::mouseMoveEvent(QMouseEvent* event)
{
    QToolButton::mouseMoveEvent(event);

    if (m_tracking_press)
        update_pressed_position(event->position().toPoint());
}

void WindowControlButton::mouseDoubleClickEvent(QMouseEvent* event)
{
    QToolButton::mouseDoubleClickEvent(event);

    reset_transient_state();
}

void WindowControlButton::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        m_tracking_press = true;
        set_pressed_outside(false);
    }

    QToolButton::mousePressEvent(event);
}

void WindowControlButton::mouseReleaseEvent(QMouseEvent* event)
{
    QToolButton::mouseReleaseEvent(event);

    reset_transient_state();
}

void WindowControlButton::reset_transient_state()
{
    m_tracking_press = false;
    setDown(false);
    set_pressed_outside(false);
}

void WindowControlButton::set_pressed_outside(bool pressed_outside)
{
    if (property(pressed_outside_property).toBool() == pressed_outside)
        return;

    setProperty(pressed_outside_property, pressed_outside);
    style()->unpolish(this);
    style()->polish(this);
    update();
}

void WindowControlButton::update_pressed_position(QPoint const& position)
{
    auto is_inside = rect().contains(position);
    setDown(is_inside);
    set_pressed_outside(!is_inside);
}

}
