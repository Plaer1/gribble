/*
 * Window integration copyright (c) 2026-present, the Ladybird developers.
 * Drift geometry and controls adapted from Open Clank's dashboard effect.
 * Copyright (C) Open Clank contributors.
 * SPDX-License-Identifier: AGPL-3.0-only
 * See Base/res/ladybird/about-pages/newtab/LICENSE.open-clank.
 */

#include <AK/Array.h>
#include <LibCore/Resource.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ImageFormats/ImageDecoder.h>
#include <LibWebCommon/Appearance/EmojiPack.h>
#include <LibWebCommon/Appearance/PageAppearance.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Theme.h>
#include <LibWebCommon/RustFFI.h>
#include <UI/Qt/WindowBackdrop.h>

#include <QEvent>
#include <QHash>
#include <QPainter>
#include <QRandomGenerator>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace Ladybird {

// The existing dashboard ships the complete Unicode sequence catalog (including ZWJ
// and flags). Read the one data literal, never evaluate the module or scan system fonts.
static QStringList const& system_emoji()
{
    static QStringList const catalog = []() -> QStringList {
        auto resource = Core::Resource::load_from_uri("resource://ladybird/about-pages/newtab/emoji-catalog.js"sv);
        if (!resource.is_error()) {
            auto bytes = resource.value()->data();
            QByteArrayView module { reinterpret_cast<char const*>(bytes.data()), static_cast<qsizetype>(bytes.size()) };
            constexpr QByteArrayView marker { "export const SYSTEM_EMOJI_GLYPHS = Object.freeze(`" };
            auto start = module.indexOf(marker);
            if (start >= 0) {
                start += marker.size();
                auto end = module.indexOf('`', start);
                if (end > start)
                    return QString::fromUtf8(module.sliced(start, end - start)).simplified().split(' ', Qt::SkipEmptyParts);
            }
        }
        return { QStringLiteral("🤖") };
    }();
    return catalog;
}

static constexpr int sprite_side = 96;
static constexpr int max_particles = 180;
static constexpr int max_sprites = max_particles;
// Enough for a full-HD+ window at 2x without the old 1.5MP crust. 
static constexpr int max_frame_pixels = 12'000'000;

void WindowBackdrop::SceneDeleter::operator()(Web::FFI::WindowBackdropScene* scene) const
{
    Web::Appearance::destroy_window_backdrop_scene(scene);
}

static QImage packed_sprite(u32 seed)
{
    auto bytes = Web::Appearance::bundled_emoji_pack_image(seed);
    if (bytes.is_empty() || bytes.size() > 256 * KiB)
        return {};
    auto decoder = Gfx::ImageDecoder::create(bytes);
    if (decoder.is_error())
        return {};
    auto size = decoder.value()->size();
    if (size.is_empty() || size.width() > 1024 || size.height() > 1024)
        return {};
    auto frame = decoder.value()->frame(0);
    if (frame.is_error())
        return {};
    auto const& bitmap = *frame.value().image;
    // The WebP decoder supplies unpremultiplied BGRA or opaque BGRx. Borrow its
    // stride-aware pixels only for this draw, caching just the scaled Qt sprite.
    QImage source(bitmap.scanline_u8(0), bitmap.width(), bitmap.height(), bitmap.pitch(),
        bitmap.format() == Gfx::BitmapFormat::BGRA8888 ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    QImage sprite(source.size().scaled(sprite_side, sprite_side, Qt::KeepAspectRatio), QImage::Format_ARGB32_Premultiplied);
    if (sprite.isNull())
        return {};
    sprite.fill(Qt::transparent);
    QPainter painter(&sprite);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(sprite.rect(), source);
    return sprite;
}

static Vector<String> const& standard_files()
{
    static auto const files = []() {
        Vector<String> files;
        auto directory = Core::Resource::load_from_uri("resource://ladybird/about-pages/newtab/emoji-assets/twemoji"sv);
        if (!directory.is_error() && directory.value()->is_directory()) {
            for (auto& child : directory.value()->children()) {
                if (child.view().ends_with(".svg"sv)) {
                    if (auto filename = String::from_byte_string(child); !filename.is_error())
                        files.append(filename.release_value());
                }
            }
        }
        return files;
    }();
    return files;
}

static QImage standard_sprite(u32 seed)
{
    auto const& files = standard_files();
    if (files.is_empty())
        return {};
    auto uri = String::formatted("resource://ladybird/about-pages/newtab/emoji-assets/twemoji/{}", files[seed % files.size()]);
    if (uri.is_error())
        return {};
    auto asset = Core::Resource::load_from_uri(uri.value());
    if (asset.is_error() || !asset.value()->is_file())
        return {};
    auto bytes = asset.value()->data();
    auto image = QImage::fromData(bytes.data(), static_cast<int>(bytes.size()), "SVG");
    return image.isNull() ? QImage {} : image.scaled(sprite_side, sprite_side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

static QImage system_sprite(QString const& glyph, QFont font)
{
    QImage image(sprite_side, sprite_side, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    font.setPixelSize(sprite_side * .78);
    painter.setFont(font);
    painter.drawText(image.rect(), Qt::AlignCenter, glyph);
    return image;
}

// Replaying the same shuffled decks on resize keeps existing slots stable.
static QVector<u32> shuffled_indices(qsizetype count, QRandomGenerator& random)
{
    QVector<u32> deck(count);
    std::iota(deck.begin(), deck.end(), 0u);
    std::shuffle(deck.begin(), deck.end(), random);
    return deck;
}

bool WindowBackdrop::enabled()
{
    auto const& preference = Application::settings().appearance().new_tab_background;
    return preference.has_value() && preference->enabled && preference->pattern == "clanker-emoji-drift"sv;
}

WindowBackdrop& WindowBackdrop::for_window(QWidget& top_level)
{
    auto* window = top_level.window();
    if (auto* existing = window->findChild<WindowBackdrop*>(Qt::FindDirectChildrenOnly))
        return *existing;
    return *new WindowBackdrop(*window);
}

WindowBackdrop::WindowBackdrop(QWidget& window)
    : QObject(&window)
    , WebView::SettingsObserver(Application::settings())
    , m_window(window)
    , m_scene_seed(QRandomGenerator::global()->generate())
{
    window.installEventFilter(this);
    m_artwork_clock.start();
    m_timer.setInterval(50);
    connect(&m_timer, &QTimer::timeout, this, &WindowBackdrop::tick);
    connect(&SystemAppearance::the(), &SystemAppearance::reduced_motion_changed, this, &WindowBackdrop::synchronize);
    connect(&SystemAppearance::the(), &SystemAppearance::motion_preference_changed, this, &WindowBackdrop::synchronize);
}

void WindowBackdrop::set_view_interested(QWidget& view, bool interested)
{
    if (interested == m_views.contains(&view))
        return;
    if (interested) {
        m_views.append(&view);
        view.installEventFilter(this);
    } else {
        view.removeEventFilter(this);
        m_views.removeAll(&view);
    }
    synchronize();
}

bool WindowBackdrop::eventFilter(QObject* target, QEvent* event)
{
    switch (event->type()) {
    case QEvent::PaletteChange:
    case QEvent::Resize:
    case QEvent::DevicePixelRatioChange:
        if (target == &m_window) {
            m_dirty = true;
            synchronize();
        }
        break;
    case QEvent::Show:
    case QEvent::Hide:
    case QEvent::WindowStateChange:
    case QEvent::WindowActivate:
    case QEvent::WindowDeactivate:
        synchronize();
        break;
    default:
        break;
    }
    return QObject::eventFilter(target, event);
}

void WindowBackdrop::appearance_changed()
{
    m_dirty = true;
    synchronize();
    emit chrome_eligibility_changed();
}

static bool reduce_motion()
{
    return SystemAppearance::user_prefers_reduced_motion() || SystemAppearance::prefers_reduced_motion();
}

void WindowBackdrop::synchronize()
{
    m_views.removeIf([](auto const& view) { return view.isNull(); });
    // The scene is window chrome: keep particles, sprites and the last frame while no view is
    // interested so a later page or tab never cold-rebuilds the wallpaper.
    if (m_views.isEmpty()) {
        m_timer.stop();
        return;
    }
    bool visible = m_window.isVisible() && !m_window.isMinimized()
        && std::any_of(m_views.cbegin(), m_views.cend(), [](auto const& view) { return view->isVisible(); });
    if (!visible) {
        m_timer.stop();
        return;
    }
    if (m_dirty || m_scene_size != m_window.size()) {
        rebuild_scene();
        draw_frame();
        request_repaint();
    }
    bool active = m_window.isActiveWindow() && (m_loaded_sprites < m_sprites.size() || m_blending || (m_moving && !reduce_motion()));
    if (active && !m_timer.isActive()) {
        m_elapsed.start();
        m_timer.start();
    } else if (!active) {
        m_timer.stop();
    }
}

void WindowBackdrop::rebuild_scene()
{
    m_dirty = false;
    auto previous_sprites = std::move(m_sprites);
    m_scene_size = m_window.size();
    m_base = m_window.palette().color(QPalette::Base);
    m_scene.reset();
    m_sprites.clear();
    m_frame = {};
    m_loaded_sprites = 0;
    m_moving = false;
    m_blending = false;

    auto const& preference = Application::settings().appearance().new_tab_background;
    if (!preference.has_value() || !preference->enabled || preference->pattern != "clanker-emoji-drift"sv || m_scene_size.isEmpty())
        return;

    // Empty baseColor means "auto": the active browser palette.
    auto base = QColor(qstring_from_ak_string(preference->base_color));
    if (!base.isValid()) {
        m_base = Theme::panel().page;
    } else {
        m_base = base;
    }
    m_glow = QColor(qstring_from_ak_string(preference->color));
    if (!m_glow.isValid())
        m_glow = m_window.palette().color(QPalette::Highlight);
    auto const controls = preference->controls.get_object("clanker-emoji-drift"sv);
    auto setting = [&](StringView key, double fallback) {
        return controls.has_value() ? controls->get_double_with_precision_loss(key).value_or(fallback) : fallback;
    };
    auto size = preference->size;
    auto speed = setting("driftSpeed"sv, 5) * setting("speedGain"sv, 100) / 10'000.0;
    auto speed_variation = setting("driftSpeedVariation"sv, 12) / 100.0;
    auto span = setting("gemSizeVariation"sv, 100) * 5.0 / 9.0;
    auto ceiling = setting("gemSizeCeiling"sv, 100 + span);
    auto floor = std::min(ceiling, setting("gemSizeFloor"sv, std::max(100.0 / 6.0, 100 - span)));
    auto quantity = setting("totalQuantity"sv, 115) / 100.0;
    auto intensity = preference->intensity * setting("middleIntensity"sv, 200) / 100.0;
    m_intensity = intensity;
    auto intensity_variation = setting("intensityVariation"sv, 0) / 100.0;
    auto spin_chance = setting("rotationLikelihood"sv, 71) / 100.0;
    auto spin_speed = setting("rotationSpeed"sv, 5) / 100.0;
    auto spin_variation = setting("rotationSpeedVariation"sv, 18) / 100.0;
    auto glow_chance = setting("glowLikelihood"sv, 6) / 100.0;
    auto width = m_scene_size.width(), height = m_scene_size.height();
    int count = std::clamp(qRound(std::min<double>(max_particles, std::max(140.0, std::ceil(double(width) * height / 5600))) * quantity), 0, max_particles);
    if (!count || intensity <= 0 || ceiling <= 0)
        return;
    m_moving = speed > 0;
    auto const& catalog = system_emoji();
    auto pack_size = Web::Appearance::bundled_emoji_pack_count();
    QRandomGenerator random(m_scene_seed);
    auto glyphs = shuffled_indices(catalog.size(), random);
    auto standard = shuffled_indices(pack_size ? 0 : static_cast<qsizetype>(standard_files().size()), random);
    auto artwork = pack_size ? Artwork::Kitchen : standard.isEmpty() ? Artwork::System : Artwork::Standard;
    // Sparse Fisher-Yates uses one mapping per visible slot, even for the full pack.
    QHash<u32, u32> swaps;
    u32 remaining = 0;
    u32 previous = 0;
    for (int i = 0; i < count; ++i) {
        auto glyph = catalog.at(glyphs[i % glyphs.size()]);
        u32 seed = 0;
        if (pack_size) {
            if (!remaining) {
                remaining = pack_size;
                swaps.clear();
            }
            auto slot = random.bounded(remaining);
            if (i && remaining == pack_size && remaining > 1 && slot == previous)
                slot = (slot + 1 + random.bounded(remaining - 1)) % remaining;
            seed = swaps.value(slot, slot);
            --remaining;
            swaps.insert(slot, swaps.value(remaining, remaining));
            previous = seed;
        } else if (!standard.isEmpty()) {
            seed = standard[i % standard.size()];
        }
        QImage image;
        bool packed = false;
        if (i < previous_sprites.size() && previous_sprites[i].artwork == artwork && previous_sprites[i].seed == seed) {
            image = std::move(previous_sprites[i].image);
            packed = previous_sprites[i].packed;
        }
        m_sprites.append({ glyph, seed, artwork, std::move(image), {}, -1, packed });
    }
    auto scale = std::min(m_window.devicePixelRatioF(), std::sqrt(max_frame_pixels / (double(width) * height)));
    m_frame = QImage(std::max(1, int(width * scale)), std::max(1, int(height * scale)), QImage::Format_RGB32);
    if (m_frame.isNull()) {
        m_sprites.clear();
        m_moving = false;
        return;
    }
    m_scene.reset(Web::Appearance::create_window_backdrop_scene({
        .width = static_cast<double>(width),
        .height = static_cast<double>(height),
        .size = size,
        .speed = speed,
        .speed_variation = speed_variation,
        .size_floor = floor,
        .size_ceiling = ceiling,
        .rotation_likelihood = spin_chance,
        .rotation_speed = spin_speed,
        .rotation_variation = spin_variation,
        .intensity_variation = intensity_variation,
        .glow_likelihood = glow_chance,
        .scene_seed = m_scene_seed,
    }, static_cast<size_t>(count), static_cast<size_t>(m_sprites.size())));
}

void WindowBackdrop::draw_frame(bool advance)
{
    if (m_frame.isNull())
        return;
    // Decode a small bounded batch even for the first frame. Reduced motion stops
    // the clock as soon as the static artwork has finished arriving.
    constexpr auto blend_duration_ms = 220.0;
    auto now = m_artwork_clock.elapsed();
    auto reduced_motion = reduce_motion();
    m_blending = false;
    int remaining_decodes = 4;
    bool was_loading = m_loaded_sprites < m_sprites.size();
    for (; m_loaded_sprites < m_sprites.size(); ++m_loaded_sprites) {
        auto& sprite = m_sprites[m_loaded_sprites];
        if (!sprite.image.isNull())
            continue;
        if (!remaining_decodes)
            break;
        --remaining_decodes;
        if (sprite.artwork == Artwork::Kitchen)
            sprite.image = packed_sprite(sprite.seed);
        else if (sprite.artwork == Artwork::Standard)
            sprite.image = standard_sprite(sprite.seed);
        sprite.packed = !sprite.image.isNull();
        if (!sprite.packed && sprite.artwork == Artwork::Kitchen)
            continue;
        if (!sprite.packed) {
            sprite.image = sprite.preview.isNull() ? system_sprite(sprite.glyph, m_window.font()) : std::move(sprite.preview);
        } else if (!sprite.preview.isNull()) {
            sprite.blend_started_at = now;
        }
    }
    // A broken entry should never leave a lone system glyph among packed images.
    if (was_loading && m_loaded_sprites == m_sprites.size() && m_sprites.first().artwork == Artwork::Kitchen) {
        auto good = std::find_if(m_sprites.cbegin(), m_sprites.cend(), [](auto const& sprite) { return sprite.packed; });
        for (auto& sprite : m_sprites) {
            if (!sprite.image.isNull())
                continue;
            sprite.packed = good != m_sprites.cend();
            sprite.image = sprite.packed ? good->image : system_sprite(sprite.glyph, m_window.font());
        }
    }
    m_frame.fill(m_base);
    QPainter painter(&m_frame);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.scale(double(m_frame.width()) / m_scene_size.width(), double(m_frame.height()) / m_scene_size.height());
    Array<Web::FFI::BackdropSprite, max_sprites> sprite_metrics {};
    for (qsizetype i = 0; i < m_sprites.size(); ++i) {
        auto const& sprite = m_sprites.at(i);
        sprite_metrics[static_cast<size_t>(i)] = {
            sprite.image.isNull() ? 1.0 : static_cast<double>(sprite.image.width()) / sprite.image.height(),
            sprite.packed,
        };
    }
    Array<Web::FFI::SpriteDrawC, max_particles> draws {};
    auto draw_count = Web::Appearance::draw_window_backdrop_sprites(
        m_scene.get(), m_time, advance,
        { sprite_metrics.data(), static_cast<size_t>(m_sprites.size()) },
        { draws.data(), draws.size() });
    for (size_t i = 0; i < draw_count; ++i) {
        auto const& draw = draws.at(i);
        if (draw.sprite >= static_cast<size_t>(m_sprites.size()))
            continue;
        auto& sprite = m_sprites[static_cast<int>(draw.sprite)];
        auto const& image = sprite.image;
        auto opacity = std::min(1.0, draw.opacity * m_intensity);
        if (opacity <= 0)
            continue;
        // Use native placeholders only when there is no pack.
        if (sprite.artwork != Artwork::Kitchen && image.isNull() && draw.sprite % 3 == 0 && sprite.preview.isNull())
            sprite.preview = system_sprite(sprite.glyph, m_window.font());
        auto blend = image.isNull() ? 0.0 : sprite.blend_started_at < 0 || reduced_motion ? 1.0
            : std::min(1.0, (now - sprite.blend_started_at) / blend_duration_ms);
        if (blend == 1)
            sprite.preview = {};
        if (image.isNull() && sprite.preview.isNull())
            continue;
        double margin = std::hypot(draw.width, draw.height) * .5;
        painter.save();
        painter.translate(draw.x, draw.y);
        painter.rotate(draw.rotation_deg);
        QRectF destination(-draw.width / 2, -draw.height / 2, draw.width, draw.height);
        if (!sprite.preview.isNull()) {
            painter.setOpacity(opacity * (1 - blend));
            painter.drawImage(QRectF(-draw.height / 2, -draw.height / 2, draw.height, draw.height), sprite.preview);
            m_blending |= !image.isNull();
        }
        if (draw.bright && sprite.packed && blend > 0) {
            QRadialGradient glow(QPointF(0, 0), margin);
            glow.setColorAt(0, m_glow);
            glow.setColorAt(1, Qt::transparent);
            painter.setOpacity(opacity * blend * .28);
            painter.setPen(Qt::NoPen);
            painter.setBrush(glow);
            painter.drawEllipse(QPointF(0, 0), margin, margin);
        }
        if (blend > 0) {
            painter.setOpacity(opacity * blend);
            painter.drawImage(destination, image);
        }
        painter.restore();
    }
}

void WindowBackdrop::tick()
{
    synchronize();
    if (!m_timer.isActive())
        return;
    auto elapsed = m_elapsed.restart();
    bool advance = m_moving && !reduce_motion();
    if (advance)
        m_time += std::min<qint64>(elapsed, 120) / 1000.;
    draw_frame(advance);
    request_repaint();
    if (m_loaded_sprites == m_sprites.size() && !m_blending && (!m_moving || reduce_motion()))
        m_timer.stop();
}

void WindowBackdrop::request_repaint()
{
    for (auto const& view : m_views) {
        if (view && view->isVisible())
            view->update();
    }
    emit frame_changed();
}

void WindowBackdrop::paint(QPainter& painter, QWidget const& view) const
{
    if (m_frame.isNull() || m_scene_size.isEmpty()) {
        painter.fillRect(view.rect(), m_base);
        return;
    }
    auto position = view.mapTo(&m_window, QPoint());
    double sx = double(m_frame.width()) / m_scene_size.width();
    double sy = double(m_frame.height()) / m_scene_size.height();
    painter.drawImage(QRectF(view.rect()), m_frame,
        QRectF(position.x() * sx, position.y() * sy, view.width() * sx, view.height() * sy));
}

}
