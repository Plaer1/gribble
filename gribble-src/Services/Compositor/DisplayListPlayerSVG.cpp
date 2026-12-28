/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <AK/Base64.h>
#include <AK/Math.h>
#include <AK/MemoryStream.h>
#include <AK/TemporaryChange.h>
#include <Compositor/DisplayListPlayerSVG.h>
#include <Compositor/FontSkia.h>
#include <Compositor/PaintingSurface.h>
#include <Compositor/SkiaBackendContext.h>
#include <Compositor/SkiaUtils.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ColorFilterType.h>
#include <LibGfx/DecodedImageFrame.h>
#include <LibGfx/Font/Font.h>
#include <LibGfx/ImageFormats/JPEGWriter.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibGfx/PathData.h>
#include <LibGfx/RustFFI.h>
#include <core/SkCanvas.h>
#include <core/SkColorSpace.h>
#include <core/SkFont.h>
#include <core/SkMatrix.h>
#include <core/SkPaint.h>
#include <core/SkPath.h>
#include <utils/SkParsePath.h>
#include <core/SkRect.h>
#include <effects/SkGradient.h>

namespace Compositor {

struct SvgNum {
    char buffer[32] {};
    size_t length { 0 };
    StringView view() const { return { buffer, length }; }
};

}

template<>
struct AK::Formatter<Compositor::SvgNum> : Formatter<StringView> {
    ErrorOr<void> format(FormatBuilder& builder, Compositor::SvgNum const& value)
    {
        return Formatter<StringView>::format(builder, value.view());
    }
};

namespace Compositor {

using namespace Compositing;

namespace {

static constexpr size_t MAXIMUM_SVG_RASTER_FALLBACK_DIMENSION = 4096;
// Security: Cap total serialized SVG size in the shared Compositor process so a page with many large bitmaps,
// canvases, or deep geometry cannot OOM-crash ladybird-gpu and take down other tabs.
static constexpr size_t MAXIMUM_SVG_OUTPUT_BYTES = 64 * MiB;
// Security: Cap filter graph recursion depth so a maliciously nested serialized filter cannot stack-overflow
// ladybird-gpu.
static constexpr size_t MAXIMUM_FILTER_RECURSION_DEPTH = 64;

static SvgNum svg_num(double value, int max_decimals = 2)
{
    SvgNum out;
    if (!isfinite(value))
        value = 0.0;
    double scale = 1.0;
    for (int i = 0; i < max_decimals; ++i)
        scale *= 10.0;

    if (fabs(value) < 1e12) {
        long long scaled = llround(value * scale);
        if (scaled == 0) {
            out.buffer[0] = '0';
            out.length = 1;
            return out;
        }
        bool negative = scaled < 0;
        unsigned long long abs_scaled = negative ? static_cast<unsigned long long>(-(scaled + 1)) + 1ULL : static_cast<unsigned long long>(scaled);
        unsigned long long int_scale = static_cast<unsigned long long>(scale);
        unsigned long long int_part = abs_scaled / int_scale;
        unsigned long long frac_part = abs_scaled % int_scale;

        char* p = out.buffer;
        if (negative)
            *p++ = '-';
        char tmp[24];
        size_t tmp_len = 0;
        do {
            tmp[tmp_len++] = static_cast<char>('0' + (int_part % 10));
            int_part /= 10;
        } while (int_part > 0);
        while (tmp_len > 0)
            *p++ = tmp[--tmp_len];

        if (frac_part > 0 && max_decimals > 0) {
            *p++ = '.';
            char frac_buf[16];
            for (int i = max_decimals - 1; i >= 0; --i) {
                frac_buf[i] = static_cast<char>('0' + (frac_part % 10));
                frac_part /= 10;
            }
            int trimmed_len = max_decimals;
            while (trimmed_len > 0 && frac_buf[trimmed_len - 1] == '0')
                --trimmed_len;
            for (int i = 0; i < trimmed_len; ++i)
                *p++ = frac_buf[i];
        }
        out.length = static_cast<size_t>(p - out.buffer);
        return out;
    }

    StringBuilder sb;
    sb.appendff("{:.2f}", value);
    auto sv = sb.string_view();
    if (sv.contains('.')) {
        while (sv.ends_with('0'))
            sv = sv.substring_view(0, sv.length() - 1);
        if (sv.ends_with('.'))
            sv = sv.substring_view(0, sv.length() - 1);
    }
    size_t copy_len = min(sv.length(), sizeof(out.buffer));
    memcpy(out.buffer, sv.characters_without_null_termination(), copy_len);
    out.length = copy_len;
    return out;
}

static String format_hex_color(Gfx::Color color)
{
    return MUST(String::formatted("#{:02x}{:02x}{:02x}", color.red(), color.green(), color.blue()));
}

static bool bitmap_is_fully_opaque(Gfx::Bitmap const& bitmap)
{
    if (bitmap.format() == Gfx::BitmapFormat::BGRx8888 || bitmap.format() == Gfx::BitmapFormat::RGBx8888)
        return true;
    if (bitmap.format() != Gfx::BitmapFormat::BGRA8888 && bitmap.format() != Gfx::BitmapFormat::RGBA8888)
        return false;
    for (int y = 0; y < bitmap.height(); ++y) {
        auto const* row = bitmap.scanline(y);
        for (int x = 0; x < bitmap.width(); ++x) {
            if ((row[x] >> 24) != 0xFF)
                return false;
        }
    }
    return true;
}

static SkGradient::Interpolation to_skia_gradient_interpolation(Gfx::GradientInterpolationMethod interpolation_method)
{
    SkGradient::Interpolation interpolation;

    if (interpolation_method.type == Gfx::GradientInterpolationMethod::Type::Rectangular) {
        switch (interpolation_method.rectangular_color_space) {
        case Gfx::RectangularColorSpace::Srgb:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kSRGB;
            break;
        case Gfx::RectangularColorSpace::SrgbLinear:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kSRGBLinear;
            break;
        case Gfx::RectangularColorSpace::Lab:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kLab;
            break;
        case Gfx::RectangularColorSpace::Oklab:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kOKLab;
            break;
        case Gfx::RectangularColorSpace::DisplayP3:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kDisplayP3;
            break;
        case Gfx::RectangularColorSpace::A98Rgb:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kA98RGB;
            break;
        case Gfx::RectangularColorSpace::ProphotoRgb:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kProphotoRGB;
            break;
        case Gfx::RectangularColorSpace::Rec2020:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kRec2020;
            break;
        default:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kOKLab;
            break;
        }
    } else {
        switch (interpolation_method.polar_color_space) {
        case Gfx::PolarColorSpace::Hsl:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kHSL;
            break;
        case Gfx::PolarColorSpace::Hwb:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kHWB;
            break;
        case Gfx::PolarColorSpace::Lch:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kLCH;
            break;
        case Gfx::PolarColorSpace::Oklch:
            interpolation.fColorSpace = SkGradient::Interpolation::ColorSpace::kOKLCH;
            break;
        }

        switch (interpolation_method.hue_interpolation_method) {
        case Gfx::HueInterpolationMethod::Shorter:
            interpolation.fHueMethod = SkGradient::Interpolation::HueMethod::kShorter;
            break;
        case Gfx::HueInterpolationMethod::Longer:
            interpolation.fHueMethod = SkGradient::Interpolation::HueMethod::kLonger;
            break;
        case Gfx::HueInterpolationMethod::Increasing:
            interpolation.fHueMethod = SkGradient::Interpolation::HueMethod::kIncreasing;
            break;
        case Gfx::HueInterpolationMethod::Decreasing:
            interpolation.fHueMethod = SkGradient::Interpolation::HueMethod::kDecreasing;
            break;
        }
    }

    interpolation.fInPremul = SkGradient::Interpolation::InPremul::kYes;
    return interpolation;
}

static bool is_plain_srgb_gradient(Gfx::GradientInterpolationMethod method)
{
    return method.type == Gfx::GradientInterpolationMethod::Type::Rectangular
        && method.rectangular_color_space == Gfx::RectangularColorSpace::Srgb;
}

static void append_single_gradient_stop(StringBuilder& defs, float offset, Color color)
{
    defs.appendff("<stop offset=\"{}\" stop-color=\"{}\"", svg_num(offset, 4), format_hex_color(color));
    if (color.alpha() < 255)
        defs.appendff(" stop-opacity=\"{}\"", svg_num(color.alpha() / 255.0f, 4));
    defs.append("/>"sv);
}

static void append_gradient_stops(StringBuilder& defs, ReadonlySpan<Color> colors, ReadonlySpan<float> positions)
{
    for (size_t i = 0; i < colors.size(); ++i) {
        float offset = i < positions.size() ? positions[i] : static_cast<float>(i) / max(static_cast<size_t>(1), colors.size() - 1);
        append_single_gradient_stop(defs, offset, colors[i]);
    }
}

// SVG 1.1 gradients interpolate stops in sRGB. For CSS Color 4 spaces (oklch, oklab, lab, hsl, srgb-linear, etc.),
// sample intermediate sRGB stops via Skia per stop interval so the output remains 100% vector while matching the browser.
static void append_interpolated_gradient_stops(StringBuilder& defs, ReadonlySpan<Color> colors, ReadonlySpan<float> positions, Gfx::GradientInterpolationMethod method)
{
    if (is_plain_srgb_gradient(method) || colors.size() < 2) {
        append_gradient_stops(defs, colors, positions);
        return;
    }

    int samples_per_interval = 8;
    if (method.type == Gfx::GradientInterpolationMethod::Type::Polar
        && method.hue_interpolation_method != Gfx::HueInterpolationMethod::Shorter) {
        samples_per_interval = 16;
    }

    auto interpolation = to_skia_gradient_interpolation(method);
    auto srgb = SkColorSpace::MakeSRGB();
    auto strip_or_error = Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, Gfx::AlphaType::Unpremultiplied, { samples_per_interval + 1, 1 });
    if (strip_or_error.is_error()) {
        append_gradient_stops(defs, colors, positions);
        return;
    }
    auto strip = strip_or_error.release_value();
    auto strip_surface = Gfx::PaintingSurface::wrap_bitmap(*strip);
    auto& canvas = strip_surface->canvas();

    for (size_t i = 0; i + 1 < colors.size(); ++i) {
        float p0 = i < positions.size() ? positions[i] : static_cast<float>(i) / (colors.size() - 1);
        float p1 = (i + 1) < positions.size() ? positions[i + 1] : static_cast<float>(i + 1) / (colors.size() - 1);
        if (i == 0)
            append_single_gradient_stop(defs, p0, colors[i]);

        if (p1 <= p0 + 1e-5f || colors[i] == colors[i + 1]) {
            append_single_gradient_stop(defs, p1, colors[i + 1]);
            continue;
        }

        SkColor4f pair_colors[2] = { Gfx::to_skia_color4f(colors[i]), Gfx::to_skia_color4f(colors[i + 1]) };
        float pair_pos[2] = { 0.0f, 1.0f };
        SkPoint pts[2] = { SkPoint::Make(0.5f, 0.5f), SkPoint::Make(static_cast<float>(samples_per_interval) + 0.5f, 0.5f) };
        SkGradient gradient { SkGradient::Colors { { pair_colors, 2 }, { pair_pos, 2 }, SkTileMode::kClamp, srgb }, interpolation };
        auto shader = SkShaders::LinearGradient(pts, gradient, nullptr);
        SkPaint paint;
        paint.setBlendMode(SkBlendMode::kSrc);
        paint.setShader(shader);
        canvas.drawRect(SkRect::MakeIWH(samples_per_interval + 1, 1), paint);

        auto const* row = strip->scanline(0);
        for (int s = 1; s < samples_per_interval; ++s) {
            float t = static_cast<float>(s) / static_cast<float>(samples_per_interval);
            float offset = p0 + (p1 - p0) * t;
            append_single_gradient_stop(defs, offset, Color::from_bgra(row[s]));
        }
        append_single_gradient_stop(defs, p1, colors[i + 1]);
    }
}

static StringView blend_mode_to_css(Gfx::CompositingAndBlendingOperator op)
{
    switch (op) {
    case Gfx::CompositingAndBlendingOperator::Normal:
    case Gfx::CompositingAndBlendingOperator::SourceOver:
        return {};
    case Gfx::CompositingAndBlendingOperator::Multiply:
        return "multiply"sv;
    case Gfx::CompositingAndBlendingOperator::Screen:
        return "screen"sv;
    case Gfx::CompositingAndBlendingOperator::Overlay:
        return "overlay"sv;
    case Gfx::CompositingAndBlendingOperator::Darken:
        return "darken"sv;
    case Gfx::CompositingAndBlendingOperator::Lighten:
        return "lighten"sv;
    case Gfx::CompositingAndBlendingOperator::ColorDodge:
        return "color-dodge"sv;
    case Gfx::CompositingAndBlendingOperator::ColorBurn:
        return "color-burn"sv;
    case Gfx::CompositingAndBlendingOperator::HardLight:
        return "hard-light"sv;
    case Gfx::CompositingAndBlendingOperator::SoftLight:
        return "soft-light"sv;
    case Gfx::CompositingAndBlendingOperator::Difference:
        return "difference"sv;
    case Gfx::CompositingAndBlendingOperator::Exclusion:
        return "exclusion"sv;
    case Gfx::CompositingAndBlendingOperator::Hue:
        return "hue"sv;
    case Gfx::CompositingAndBlendingOperator::Saturation:
        return "saturation"sv;
    case Gfx::CompositingAndBlendingOperator::Color:
        return "color"sv;
    case Gfx::CompositingAndBlendingOperator::Luminosity:
        return "luminosity"sv;
    case Gfx::CompositingAndBlendingOperator::PlusLighter:
    case Gfx::CompositingAndBlendingOperator::Lighter:
        return "plus-lighter"sv;
    case Gfx::CompositingAndBlendingOperator::PlusDarker:
        return "plus-darker"sv;
    default:
        return {};
    }
}

static StringView cap_style_to_svg(Gfx::CapStyle cap)
{
    switch (cap) {
    case Gfx::CapStyle::Butt:
        return "butt"sv;
    case Gfx::CapStyle::Round:
        return "round"sv;
    case Gfx::CapStyle::Square:
        return "square"sv;
    }
    return "butt"sv;
}

static StringView join_style_to_svg(Gfx::JoinStyle join)
{
    switch (join) {
    case Gfx::JoinStyle::Miter:
        return "miter"sv;
    case Gfx::JoinStyle::Round:
        return "round"sv;
    case Gfx::JoinStyle::Bevel:
        return "bevel"sv;
    }
    return "miter"sv;
}

static StringView spread_method_to_svg(DisplayListGradientSpreadMethod spread)
{
    switch (spread) {
    case DisplayListGradientSpreadMethod::Pad:
        return "pad"sv;
    case DisplayListGradientSpreadMethod::Reflect:
        return "reflect"sv;
    case DisplayListGradientSpreadMethod::Repeat:
        return "repeat"sv;
    }
    return "pad"sv;
}

static void append_conic_as_quads(StringBuilder& out, Gfx::FloatPoint p0, Gfx::FloatPoint p1, Gfx::FloatPoint p2, float w, int depth = 0)
{
    if (depth >= 3 || fabsf(w - 1.0f) < 0.01f || w <= 0.0f) {
        out.appendff("Q{} {} {} {}", svg_num(p1.x()), svg_num(p1.y()), svg_num(p2.x()), svg_num(p2.y()));
        return;
    }
    float denom = 1.0f + w;
    Gfx::FloatPoint q0 { (p0.x() + w * p1.x()) / denom, (p0.y() + w * p1.y()) / denom };
    Gfx::FloatPoint q1 { (w * p1.x() + p2.x()) / denom, (w * p1.y() + p2.y()) / denom };
    Gfx::FloatPoint mid { (q0.x() + q1.x()) * 0.5f, (q0.y() + q1.y()) * 0.5f };
    float next_w = sqrtf(denom * 0.5f);
    append_conic_as_quads(out, p0, q0, mid, next_w, depth + 1);
    append_conic_as_quads(out, mid, q1, p2, next_w, depth + 1);
}

static String path_data_to_svg_d(Gfx::PathData const& data)
{
    StringBuilder out;
    size_t pt_idx = 0;
    size_t weight_idx = 0;
    Gfx::FloatPoint current { 0, 0 };
    Gfx::FloatPoint subpath_start { 0, 0 };

    for (auto verb : data.verbs) {
        switch (verb) {
        case Gfx::PathVerb::Move:
            if (pt_idx < data.points.size()) {
                current = data.points[pt_idx++];
                subpath_start = current;
                out.appendff("M{} {}", svg_num(current.x()), svg_num(current.y()));
            }
            break;
        case Gfx::PathVerb::Line:
            if (pt_idx < data.points.size()) {
                current = data.points[pt_idx++];
                out.appendff("L{} {}", svg_num(current.x()), svg_num(current.y()));
            }
            break;
        case Gfx::PathVerb::Quad:
            if (pt_idx + 1 < data.points.size()) {
                auto c = data.points[pt_idx++];
                current = data.points[pt_idx++];
                out.appendff("Q{} {} {} {}", svg_num(c.x()), svg_num(c.y()), svg_num(current.x()), svg_num(current.y()));
            }
            break;
        case Gfx::PathVerb::Conic:
            if (pt_idx + 1 < data.points.size() && weight_idx < data.conic_weights.size()) {
                auto c = data.points[pt_idx++];
                auto end = data.points[pt_idx++];
                auto w = data.conic_weights[weight_idx++];
                append_conic_as_quads(out, current, c, end, w);
                current = end;
            }
            break;
        case Gfx::PathVerb::Cubic:
            if (pt_idx + 2 < data.points.size()) {
                auto c1 = data.points[pt_idx++];
                auto c2 = data.points[pt_idx++];
                current = data.points[pt_idx++];
                out.appendff("C{} {} {} {} {} {}",
                    svg_num(c1.x()), svg_num(c1.y()), svg_num(c2.x()), svg_num(c2.y()), svg_num(current.x()), svg_num(current.y()));
            }
            break;
        case Gfx::PathVerb::Close:
            out.append('Z');
            current = subpath_start;
            break;
        }
    }
    return MUST(out.to_string());
}

static String serialized_path_to_svg_d(ReadonlyBytes serialized_path)
{
    String result;
    Gfx::with_contours_of_serialized_path(serialized_path, [&](Gfx::PathData const& data) {
        result = path_data_to_svg_d(data);
    });
    return result;
}

static void append_rounded_rect_path(StringBuilder& out, Gfx::FloatRect const& rect, Gfx::CornerRadii const& radii)
{
    float x = rect.x();
    float y = rect.y();
    float w = rect.width();
    float h = rect.height();
    if (w <= 0 || h <= 0)
        return;

    if (!radii.has_any_radius()) {
        out.appendff("M{} {}H{}V{}H{}Z", svg_num(x), svg_num(y), svg_num(x + w), svg_num(y + h), svg_num(x));
        return;
    }

    float tl_rx = max(0.0f, static_cast<float>(radii.top_left.horizontal_radius));
    float tl_ry = max(0.0f, static_cast<float>(radii.top_left.vertical_radius));
    float tr_rx = max(0.0f, static_cast<float>(radii.top_right.horizontal_radius));
    float tr_ry = max(0.0f, static_cast<float>(radii.top_right.vertical_radius));
    float br_rx = max(0.0f, static_cast<float>(radii.bottom_right.horizontal_radius));
    float br_ry = max(0.0f, static_cast<float>(radii.bottom_right.vertical_radius));
    float bl_rx = max(0.0f, static_cast<float>(radii.bottom_left.horizontal_radius));
    float bl_ry = max(0.0f, static_cast<float>(radii.bottom_left.vertical_radius));

    // Scale radii down uniformly if adjacent corners overlap (CSS Backgrounds 3).
    float scale = 1.0f;
    if (tl_rx + tr_rx > w && (tl_rx + tr_rx) > 0)
        scale = min(scale, w / (tl_rx + tr_rx));
    if (bl_rx + br_rx > w && (bl_rx + br_rx) > 0)
        scale = min(scale, w / (bl_rx + br_rx));
    if (tl_ry + bl_ry > h && (tl_ry + bl_ry) > 0)
        scale = min(scale, h / (tl_ry + bl_ry));
    if (tr_ry + br_ry > h && (tr_ry + br_ry) > 0)
        scale = min(scale, h / (tr_ry + br_ry));

    tl_rx *= scale;
    tl_ry *= scale;
    tr_rx *= scale;
    tr_ry *= scale;
    br_rx *= scale;
    br_ry *= scale;
    bl_rx *= scale;
    bl_ry *= scale;

    auto emit_arc = [&](float rx, float ry, float end_x, float end_y) {
        if (rx > 0 && ry > 0)
            out.appendff("A{} {} 0 0 1 {} {}", svg_num(rx), svg_num(ry), svg_num(end_x), svg_num(end_y));
        else
            out.appendff("L{} {}", svg_num(end_x), svg_num(end_y));
    };

    out.appendff("M{} {}", svg_num(x + tl_rx), svg_num(y));
    out.appendff("H{}", svg_num(x + w - tr_rx));
    emit_arc(tr_rx, tr_ry, x + w, y + tr_ry);
    out.appendff("V{}", svg_num(y + h - br_ry));
    emit_arc(br_rx, br_ry, x + w - br_rx, y + h);
    out.appendff("H{}", svg_num(x + bl_rx));
    emit_arc(bl_rx, bl_ry, x, y + h - bl_ry);
    out.appendff("V{}", svg_num(y + tl_ry));
    emit_arc(tl_rx, tl_ry, x + tl_rx, y);
    out.append('Z');
}

static bool matrix_has_perspective(Gfx::FloatMatrix4x4 const& m)
{
    return fabsf(m[3, 0]) > 1e-6f || fabsf(m[3, 1]) > 1e-6f || fabsf(m[3, 2]) > 1e-6f || fabsf(m[3, 3] - 1.0f) > 1e-5f;
}

static bool matrix_is_axis_aligned_2d(Gfx::FloatMatrix4x4 const& m)
{
    if (matrix_has_perspective(m))
        return false;
    return fabsf(m[1, 0]) < 1e-5f && fabsf(m[0, 1]) < 1e-5f && m[0, 0] > 0.0f && m[1, 1] > 0.0f;
}

static Optional<Gfx::FloatPoint> project_point_through_matrix(Gfx::FloatMatrix4x4 const& m, float px, float py)
{
    auto mapped = [&](size_t row) { return m[row, 0] * px + m[row, 1] * py + m[row, 3]; };
    float w = mapped(3);
    if (w <= 1e-5f)
        return {};
    return Gfx::FloatPoint { mapped(0) / w, mapped(1) / w };
}

static Optional<String> projected_rect_svg_path(Gfx::FloatMatrix4x4 const& m, Gfx::FloatRect const& rect)
{
    auto p0 = project_point_through_matrix(m, rect.left(), rect.top());
    auto p1 = project_point_through_matrix(m, rect.right(), rect.top());
    auto p2 = project_point_through_matrix(m, rect.right(), rect.bottom());
    auto p3 = project_point_through_matrix(m, rect.left(), rect.bottom());
    if (!p0.has_value() || !p1.has_value() || !p2.has_value() || !p3.has_value())
        return {};
    StringBuilder out;
    out.appendff("M{} {}L{} {}L{} {}L{} {}Z",
        svg_num(p0->x()), svg_num(p0->y()),
        svg_num(p1->x()), svg_num(p1->y()),
        svg_num(p2->x()), svg_num(p2->y()),
        svg_num(p3->x()), svg_num(p3->y()));
    return MUST(out.to_string());
}

static Gfx::FloatRect map_rect_through_matrix(Gfx::FloatMatrix4x4 const& m, Gfx::FloatRect const& rect)
{
    auto map_pt = [&](float px, float py) -> Gfx::FloatPoint {
        return project_point_through_matrix(m, px, py).value_or(Gfx::FloatPoint {});
    };
    auto p0 = map_pt(rect.left(), rect.top());
    auto p1 = map_pt(rect.right(), rect.top());
    auto p2 = map_pt(rect.right(), rect.bottom());
    auto p3 = map_pt(rect.left(), rect.bottom());
    float min_x = min(min(p0.x(), p1.x()), min(p2.x(), p3.x()));
    float max_x = max(max(p0.x(), p1.x()), max(p2.x(), p3.x()));
    float min_y = min(min(p0.y(), p1.y()), min(p2.y(), p3.y()));
    float max_y = max(max(p0.y(), p1.y()), max(p2.y(), p3.y()));
    return { min_x, min_y, max_x - min_x, max_y - min_y };
}

static Gfx::FloatMatrix4x4 compose(Gfx::FloatMatrix4x4 const& left, Gfx::FloatMatrix4x4 const& right)
{
    Gfx::FloatMatrix4x4 result {};
    for (size_t i = 0; i < 4; ++i)
        for (size_t j = 0; j < 4; ++j)
            for (size_t k = 0; k < 4; ++k)
                result[i, j] += left[i, k] * right[k, j];
    return result;
}

static Gfx::FloatMatrix4x4 placement(float x, float y, float sx = 1, float sy = 1)
{
    auto matrix = Gfx::FloatMatrix4x4::identity();
    matrix[0, 0] = sx;
    matrix[1, 1] = sy;
    matrix[0, 3] = x;
    matrix[1, 3] = y;
    return matrix;
}

// Translates a serialized LibGfx filter graph into SVG filter primitives inside <filter>.
class SVGFilterWriter {
public:
    SVGFilterWriter(ReadonlyBytes bytes, StringBuilder& out, Function<Optional<String>(u64)> encode_image_id)
        : m_bytes(bytes)
        , m_stream(bytes)
        , m_out(out)
        , m_encode_image_id(move(encode_image_id))
        , m_next_result(m_owned_next_result)
    {
    }

    Optional<String> write_graph()
    {
        auto result = read_filter("SourceGraphic"_string, 0);
        if (result.is_error() || !m_stream.is_eof())
            return {};
        return result.release_value();
    }

private:
    SVGFilterWriter(ReadonlyBytes bytes, StringBuilder& out, Function<Optional<String>(u64)> encode_image_id, u32& next_result)
        : m_bytes(bytes)
        , m_stream(bytes)
        , m_out(out)
        , m_encode_image_id(move(encode_image_id))
        , m_next_result(next_result)
    {
    }

    template<typename T>
    ErrorOr<T> read_value()
    {
        return m_stream.read_value<T>();
    }

    String next_result()
    {
        return MUST(String::formatted("r{}", m_next_result++));
    }

    ErrorOr<String> read_optional_filter(String const& default_in, size_t depth)
    {
        if (!TRY(read_value<bool>()))
            return default_in;
        return read_filter(default_in, depth + 1);
    }

    ErrorOr<ReadonlyBytes> read_optional_color_table()
    {
        if (!TRY(read_value<bool>()))
            return ReadonlyBytes {};
        auto size = TRY(read_value<u32>());
        if (size != 256 || m_stream.offset() + size > m_bytes.size())
            return Error::from_string_literal("Invalid filter color table");
        auto table = m_bytes.slice(m_stream.offset(), size);
        TRY(m_stream.discard(size));
        return table;
    }

    void emit_color_matrix(StringView in_name, StringView result_name, float const (&m)[20])
    {
        m_out.appendff("<feColorMatrix in=\"{}\" type=\"matrix\" values=\"", in_name);
        for (size_t i = 0; i < 20; ++i) {
            if (i > 0)
                m_out.append(' ');
            m_out.appendff("{}", svg_num(m[i], 4));
        }
        m_out.appendff("\" result=\"{}\"/>", result_name);
    }

    ErrorOr<String> read_filter(String const& default_in, size_t depth)
    {
        // Security: Bound recursion depth to prevent stack exhaustion from crafted filter graphs.
        if (depth >= MAXIMUM_FILTER_RECURSION_DEPTH)
            return Error::from_string_literal("Filter graph exceeded maximum recursion depth");

        using FilterOperationType = Gfx::FFI::FilterOperationType;
        auto op = TRY(read_value<FilterOperationType>());

        switch (op) {
        case FilterOperationType::Arithmetic: {
            auto bg = TRY(read_optional_filter(default_in, depth));
            auto fg = TRY(read_optional_filter(default_in, depth));
            auto k1 = TRY(read_value<float>());
            auto k2 = TRY(read_value<float>());
            auto k3 = TRY(read_value<float>());
            auto k4 = TRY(read_value<float>());
            auto res = next_result();
            m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"arithmetic\" k1=\"{}\" k2=\"{}\" k3=\"{}\" k4=\"{}\" result=\"{}\"/>",
                fg, bg, svg_num(k1, 4), svg_num(k2, 4), svg_num(k3, 4), svg_num(k4, 4), res);
            return res;
        }
        case FilterOperationType::Compose: {
            // Serialized as (outer, inner): inner executes first, feeding outer.
            // Buffer outer into a temporary builder using a unique sentinel so inner's primitives are emitted first.
            auto inner_sentinel = MUST(String::formatted("__INNER_{}__", m_next_result++));
            StringBuilder outer_builder;
            String outer_result;
            {
                SVGFilterWriter outer_sub(m_bytes.slice(m_stream.offset()), outer_builder, [this](u64 id) { return m_encode_image_id(id); }, m_next_result);
                outer_result = TRY(outer_sub.read_filter(inner_sentinel, depth + 1));
                TRY(m_stream.discard(outer_sub.m_stream.offset()));
            }
            auto inner_res = TRY(read_filter(default_in, depth + 1));
            auto outer_str = TRY(outer_builder.to_string());
            auto patched = TRY(outer_str.replace(inner_sentinel.bytes_as_string_view(), inner_res.bytes_as_string_view(), ReplaceMode::All));
            m_out.append(patched);
            return outer_result;
        }
        case FilterOperationType::Blend: {
            auto bg = TRY(read_optional_filter(default_in, depth));
            auto fg = TRY(read_optional_filter(default_in, depth));
            auto mode = TRY(read_value<Gfx::CompositingAndBlendingOperator>());
            auto res = next_result();
            // Emit Porter-Duff compositing operators natively via <feComposite> rather than dropping them to normal.
            switch (mode) {
            case Gfx::CompositingAndBlendingOperator::Clear:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"arithmetic\" k1=\"0\" k2=\"0\" k3=\"0\" k4=\"0\" result=\"{}\"/>", fg, bg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::Copy:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"arithmetic\" k1=\"0\" k2=\"1\" k3=\"0\" k4=\"0\" result=\"{}\"/>", fg, bg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::SourceOver:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"over\" result=\"{}\"/>", fg, bg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::SourceIn:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"in\" result=\"{}\"/>", fg, bg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::SourceOut:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"out\" result=\"{}\"/>", fg, bg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::SourceATop:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"atop\" result=\"{}\"/>", fg, bg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::DestinationOver:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"over\" result=\"{}\"/>", bg, fg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::DestinationIn:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"in\" result=\"{}\"/>", bg, fg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::DestinationOut:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"out\" result=\"{}\"/>", bg, fg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::DestinationATop:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"atop\" result=\"{}\"/>", bg, fg, res);
                return res;
            case Gfx::CompositingAndBlendingOperator::Xor:
                m_out.appendff("<feComposite in=\"{}\" in2=\"{}\" operator=\"xor\" result=\"{}\"/>", fg, bg, res);
                return res;
            default:
                break;
            }
            auto mode_str = blend_mode_to_css(mode);
            if (mode_str.is_empty())
                mode_str = "normal"sv;
            m_out.appendff("<feBlend in=\"{}\" in2=\"{}\" mode=\"{}\" result=\"{}\"/>", fg, bg, mode_str, res);
            return res;
        }
        case FilterOperationType::Flood: {
            auto color = Gfx::Color::from_bgra(TRY(read_value<u32>()));
            auto opacity = TRY(read_value<float>());
            float alpha = (color.alpha() / 255.0f) * opacity;
            auto res = next_result();
            m_out.appendff("<feFlood flood-color=\"{}\" flood-opacity=\"{}\" result=\"{}\"/>", format_hex_color(color), svg_num(alpha, 4), res);
            return res;
        }
        case FilterOperationType::DisplacementMap: {
            auto color_in = TRY(read_optional_filter(default_in, depth));
            auto disp_in = TRY(read_optional_filter(default_in, depth));
            auto scale = TRY(read_value<float>());
            auto x_sel = TRY(read_value<Gfx::FFI::ChannelSelector>());
            auto y_sel = TRY(read_value<Gfx::FFI::ChannelSelector>());
            auto ch = [](Gfx::FFI::ChannelSelector s) -> char {
                switch (s) {
                case Gfx::FFI::ChannelSelector::Red:
                    return 'R';
                case Gfx::FFI::ChannelSelector::Green:
                    return 'G';
                case Gfx::FFI::ChannelSelector::Blue:
                    return 'B';
                case Gfx::FFI::ChannelSelector::Alpha:
                    return 'A';
                }
                return 'A';
            };
            auto res = next_result();
            m_out.appendff("<feDisplacementMap in=\"{}\" in2=\"{}\" scale=\"{}\" xChannelSelector=\"{}\" yChannelSelector=\"{}\" result=\"{}\"/>",
                color_in, disp_in, svg_num(scale), ch(x_sel), ch(y_sel), res);
            return res;
        }
        case FilterOperationType::DropShadow: {
            auto dx = TRY(read_value<float>());
            auto dy = TRY(read_value<float>());
            auto radius = TRY(read_value<float>());
            auto color = Gfx::Color::from_bgra(TRY(read_value<u32>()));
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            m_out.appendff("<feDropShadow in=\"{}\" dx=\"{}\" dy=\"{}\" stdDeviation=\"{}\" flood-color=\"{}\" flood-opacity=\"{}\" result=\"{}\"/>",
                input, svg_num(dx), svg_num(dy), svg_num(radius), format_hex_color(color), svg_num(color.alpha() / 255.0f, 4), res);
            return res;
        }
        case FilterOperationType::Blur: {
            auto rx = TRY(read_value<float>());
            auto ry = TRY(read_value<float>());
            (void)TRY(read_value<bool>());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            m_out.appendff("<feGaussianBlur in=\"{}\" stdDeviation=\"{} {}\" result=\"{}\"/>", input, svg_num(rx), svg_num(ry), res);
            return res;
        }
        case FilterOperationType::ColorFilter: {
            auto type = TRY(read_value<Gfx::ColorFilterType>());
            auto a = TRY(read_value<float>());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            switch (type) {
            case Gfx::ColorFilterType::Grayscale: {
                float m[20] = {
                    0.2126f + 0.7874f * (1 - a), 0.7152f - 0.7152f * (1 - a), 0.0722f - 0.0722f * (1 - a), 0, 0,
                    0.2126f - 0.2126f * (1 - a), 0.7152f + 0.2848f * (1 - a), 0.0722f - 0.0722f * (1 - a), 0, 0,
                    0.2126f - 0.2126f * (1 - a), 0.7152f - 0.7152f * (1 - a), 0.0722f + 0.9278f * (1 - a), 0, 0,
                    0, 0, 0, 1, 0
                };
                emit_color_matrix(input, res, m);
                return res;
            }
            case Gfx::ColorFilterType::Brightness: {
                float m[20] = { a, 0, 0, 0, 0, 0, a, 0, 0, 0, 0, 0, a, 0, 0, 0, 0, 0, 1, 0 };
                emit_color_matrix(input, res, m);
                return res;
            }
            case Gfx::ColorFilterType::Contrast: {
                float intercept = -0.5f * a + 0.5f;
                float m[20] = { a, 0, 0, 0, intercept, 0, a, 0, 0, intercept, 0, 0, a, 0, intercept, 0, 0, 0, 1, 0 };
                emit_color_matrix(input, res, m);
                return res;
            }
            case Gfx::ColorFilterType::Invert: {
                float m[20] = { 1 - 2 * a, 0, 0, 0, a, 0, 1 - 2 * a, 0, 0, a, 0, 0, 1 - 2 * a, 0, a, 0, 0, 0, 1, 0 };
                emit_color_matrix(input, res, m);
                return res;
            }
            case Gfx::ColorFilterType::Opacity: {
                float m[20] = { 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, a, 0 };
                emit_color_matrix(input, res, m);
                return res;
            }
            case Gfx::ColorFilterType::Sepia: {
                float m[20] = {
                    0.393f + 0.607f * (1 - a), 0.769f - 0.769f * (1 - a), 0.189f - 0.189f * (1 - a), 0, 0,
                    0.349f - 0.349f * (1 - a), 0.686f + 0.314f * (1 - a), 0.168f - 0.168f * (1 - a), 0, 0,
                    0.272f - 0.272f * (1 - a), 0.534f - 0.534f * (1 - a), 0.131f + 0.869f * (1 - a), 0, 0,
                    0, 0, 0, 1, 0
                };
                emit_color_matrix(input, res, m);
                return res;
            }
            case Gfx::ColorFilterType::Saturate: {
                m_out.appendff("<feColorMatrix in=\"{}\" type=\"saturate\" values=\"{}\" result=\"{}\"/>", input, svg_num(a, 4), res);
                return res;
            }
            default:
                return input;
            }
        }
        case FilterOperationType::ColorMatrix: {
            float m[20];
            for (auto& entry : m)
                entry = TRY(read_value<float>());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            emit_color_matrix(input, res, m);
            return res;
        }
        case FilterOperationType::ColorTable: {
            auto a = TRY(read_optional_color_table());
            auto r = TRY(read_optional_color_table());
            auto g = TRY(read_optional_color_table());
            auto b = TRY(read_optional_color_table());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            m_out.appendff("<feComponentTransfer in=\"{}\" result=\"{}\">", input, res);
            auto emit_func = [&](StringView tag, ReadonlyBytes table) {
                if (table.is_empty())
                    return;
                m_out.appendff("<{} type=\"table\" tableValues=\"", tag);
                for (size_t i = 0; i < table.size(); ++i) {
                    if (i > 0)
                        m_out.append(' ');
                    m_out.appendff("{}", svg_num(table[i] / 255.0f, 4));
                }
                m_out.append("\"/>"sv);
            };
            emit_func("feFuncR"sv, r);
            emit_func("feFuncG"sv, g);
            emit_func("feFuncB"sv, b);
            emit_func("feFuncA"sv, a);
            m_out.append("</feComponentTransfer>"sv);
            return res;
        }
        case FilterOperationType::Saturate: {
            auto sat = TRY(read_value<float>());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            m_out.appendff("<feColorMatrix in=\"{}\" type=\"saturate\" values=\"{}\" result=\"{}\"/>", input, svg_num(sat, 4), res);
            return res;
        }
        case FilterOperationType::HueRotate: {
            auto angle = TRY(read_value<float>());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            m_out.appendff("<feColorMatrix in=\"{}\" type=\"hueRotate\" values=\"{}\" result=\"{}\"/>", input, svg_num(angle), res);
            return res;
        }
        case FilterOperationType::Image: {
            auto image_id = TRY(read_value<u64>());
            (void)TRY(read_value<i32>());
            (void)TRY(read_value<i32>());
            (void)TRY(read_value<i32>());
            (void)TRY(read_value<i32>());
            auto dx = TRY(read_value<float>());
            auto dy = TRY(read_value<float>());
            auto dw = TRY(read_value<float>());
            auto dh = TRY(read_value<float>());
            (void)TRY(read_value<Gfx::ScalingMode>());
            auto res = next_result();
            if (auto uri = m_encode_image_id(image_id); uri.has_value()) {
                m_out.appendff("<feImage href=\"{}\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" preserveAspectRatio=\"none\" result=\"{}\"/>",
                    *uri, svg_num(dx), svg_num(dy), svg_num(dw), svg_num(dh), res);
                return res;
            }
            return default_in;
        }
        case FilterOperationType::Merge: {
            auto count = TRY(read_value<u32>());
            // Security: Each merge input consumes at least one byte in the stream; reject impossible counts before allocating.
            if (count > m_bytes.size() - m_stream.offset())
                return Error::from_string_literal("Filter merge input count exceeds stream size");
            Vector<String> inputs;
            TRY(inputs.try_ensure_capacity(count));
            for (u32 i = 0; i < count; ++i)
                inputs.unchecked_append(TRY(read_optional_filter(default_in, depth)));
            auto res = next_result();
            m_out.appendff("<feMerge result=\"{}\">", res);
            for (auto const& in : inputs)
                m_out.appendff("<feMergeNode in=\"{}\"/>", in);
            m_out.append("</feMerge>"sv);
            return res;
        }
        case FilterOperationType::Offset: {
            auto dx = TRY(read_value<float>());
            auto dy = TRY(read_value<float>());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            m_out.appendff("<feOffset in=\"{}\" dx=\"{}\" dy=\"{}\" result=\"{}\"/>", input, svg_num(dx), svg_num(dy), res);
            return res;
        }
        case FilterOperationType::Erode:
        case FilterOperationType::Dilate: {
            auto rx = TRY(read_value<float>());
            auto ry = TRY(read_value<float>());
            auto input = TRY(read_optional_filter(default_in, depth));
            auto res = next_result();
            auto op_name = op == FilterOperationType::Erode ? "erode"sv : "dilate"sv;
            m_out.appendff("<feMorphology in=\"{}\" operator=\"{}\" radius=\"{} {}\" result=\"{}\"/>", input, op_name, svg_num(rx), svg_num(ry), res);
            return res;
        }
        case FilterOperationType::Turbulence: {
            auto type = TRY(read_value<Gfx::FFI::TurbulenceType>());
            auto bfx = TRY(read_value<float>());
            auto bfy = TRY(read_value<float>());
            auto octaves = TRY(read_value<i32>());
            auto seed = TRY(read_value<float>());
            (void)TRY(read_value<i32>());
            (void)TRY(read_value<i32>());
            auto res = next_result();
            auto type_str = type == Gfx::FFI::TurbulenceType::FractalNoise ? "fractalNoise"sv : "turbulence"sv;
            m_out.appendff("<feTurbulence type=\"{}\" baseFrequency=\"{} {}\" numOctaves=\"{}\" seed=\"{}\" result=\"{}\"/>",
                type_str, svg_num(bfx, 4), svg_num(bfy, 4), octaves, svg_num(seed), res);
            return res;
        }
        case FilterOperationType::ColorSpaceConversion: {
            (void)TRY(read_value<Gfx::InterpolationColorSpace>());
            (void)TRY(read_value<Gfx::InterpolationColorSpace>());
            return read_optional_filter(default_in, depth);
        }
        default:
            return Error::from_string_literal("Unsupported filter operation");
        }
    }

    ReadonlyBytes m_bytes;
    FixedMemoryStream m_stream;
    StringBuilder& m_out;
    Function<Optional<String>(u64)> m_encode_image_id;
    u32 m_owned_next_result { 1 };
    u32& m_next_result;
};

} // namespace

struct DisplayListPlayerSVG::PainterCallbacks {
    static DisplayListPlayerSVG& player(void* context) { return *static_cast<DisplayListPlayerSVG*>(context); }

    static RustFFI::FfiRasterPainter for_player(DisplayListPlayerSVG& player)
    {
        return {
            .context = &player,
            .start = { .matrix = player.canvas_matrix(), .clip_bounds = player.device_clip_bounds(), .allows_lcd_text = false },
            .paints_on_gpu = false,
            .set_matrix = [](void* context, Gfx::FloatMatrix4x4 const* matrix) { PainterCallbacks::player(context).set_matrix(*matrix); },
            .push_clip = [](void* context, ReplayClip const* clip) { PainterCallbacks::player(context).push_clip(*clip); },
            .push_clip_path = [](void* context, Gfx::FFI::PathGeometryData const* path, u64 path_identity, Gfx::WindingRule winding_rule) { PainterCallbacks::player(context).push_clip_path(Gfx::PathData::from_ffi(*path), path_identity, winding_rule); },
            .push_layer = [](void* context, ReplayLayer const* layer) { PainterCallbacks::player(context).push_layer(*layer); },
            .pop = [](void* context) { PainterCallbacks::player(context).pop(); },
            .push_device_space_plane_clip = [](void* context, Gfx::FloatVector3 const* vertices, size_t vertex_count) { PainterCallbacks::player(context).push_device_space_plane_clip({ vertices, vertex_count }); },
            .push_transform = [](void* context, Gfx::AffineTransform const* transform) { PainterCallbacks::player(context).push_transform(*transform); },
            .push = [](void* context) { PainterCallbacks::player(context).push_state_copy(); },
            .clip_path_bytes = [](void* context, u8 const* bytes, size_t size, Gfx::WindingRule rule, ClipMode mode) { PainterCallbacks::player(context).push_clip_path_bytes({ bytes, size }, rule, mode); },
            .draw_glyph_run = [](void* context, RustFFI::GlyphRunDraw const* draw, RustFFI::FfiPaint const* paint) { PainterCallbacks::player(context).draw_glyph_run(*draw, *paint); },
            .bounds_of_glyph_run = [](void* context, RustFFI::GlyphRunDraw const* draw, Gfx::FloatRect* bounds) { PainterCallbacks::player(context).bounds_of_glyph_run(*draw, *bounds); },
            .with_image = [](void* context, RustFFI::FfiImageSource const* source, void (*use)(void*, void const*), void* user) {
                if (source->kind != RustFFI::ImageSourceKind::ImageFrame || PainterCallbacks::player(context).resources().image_frame(source->image_frame.id).has_value())
                    use(user, source);
            },
            .draw_image = [](void* context, void const* image, RustFFI::ImageDraw const* draw) { PainterCallbacks::player(context).draw_image(*static_cast<RustFFI::FfiImageSource const*>(image), *draw); },
            .make_raster = [](void* context, Gfx::IntSize size, RustFFI::CanvasAtStart const* start, void (*paint)(void*, RustFFI::FfiRasterPainter*), void* user) -> void* {
                auto& svg = PainterCallbacks::player(context);
                if (size.is_empty() || !svg.check_output_budget())
                    return nullptr;
                // Store a reusable vector fragment. Rust keeps the returned handle until the final draw or pattern.
                svg.m_buffered_groups.empend();
                svg.push_state_copy();
                svg.current_state().ctm = start->matrix;
                svg.current_state().device_clip_bounds = start->clip_bounds.to_type<float>();
                auto child = for_player(svg);
                child.start = *start;
                paint(user, &child);
                svg.pop();
                auto group = svg.m_buffered_groups.take_last();
                auto id = svg.next_id("tile"sv);
                svg.m_defs.appendff("<g id=\"{}\">{}</g>", id, group.content_buffer.string_view());
                return new ImageDef { id, size.width(), size.height() };
            },
            .draw_raster = [](void* context, void* raster, RustFFI::RasterDraw const* draw) { PainterCallbacks::player(context).draw_raster(*static_cast<ImageDef*>(raster), draw->source_rect.to_type<float>(), draw->destination_rect); },
            .fill = [](void* context, RustFFI::FfiShape const* shape, RustFFI::FfiPaint const* paint) { PainterCallbacks::player(context).paint_shape(*shape, *paint, nullptr); },
            .stroke = [](void* context, RustFFI::FfiShape const* shape, RustFFI::Stroke const* stroke, RustFFI::FfiPaint const* paint) { PainterCallbacks::player(context).paint_shape(*shape, *paint, stroke); },
            .release_raster = [](void* raster) { delete static_cast<ImageDef*>(raster); },
            .draw_surface = [](void* context, RustFFI::SurfaceDraw const* draw) { PainterCallbacks::player(context).draw_surface(*draw); },
        };
    }
};

DisplayListPlayerSVG::DisplayListPlayerSVG(Gfx::IntRect capture_rect, double device_pixel_ratio)
    : m_capture_rect(capture_rect)
    // Security: Guard against non-finite or extreme DPR values that would serialize as NaN/inf in SVG attributes.
    , m_device_pixel_ratio(isfinite(device_pixel_ratio) && device_pixel_ratio >= 0.1 && device_pixel_ratio <= 16.0 ? device_pixel_ratio : 1.0)
{
    m_state_stack.append(StateFrame {
        .ctm = Gfx::FloatMatrix4x4::identity(),
        .device_clip_bounds = capture_rect.to_type<float>(),
        .open_groups = 0,
        .opened_group_start_offset = {},
        .opened_group_end_offset = 0,
        .opened_group_buffer_depth = 0,
    });
}

bool DisplayListPlayerSVG::check_output_budget(size_t additional_bytes)
{
    if (m_exceeded_output_limit)
        return false;
    size_t total = m_defs.length() + m_body.length();
    for (auto const& group : m_buffered_groups)
        total += group.content_buffer.length() + group.mask_buffer.length();
    if (additional_bytes > MAXIMUM_SVG_OUTPUT_BYTES || total > MAXIMUM_SVG_OUTPUT_BYTES - additional_bytes) {
        m_exceeded_output_limit = true;
        return false;
    }
    return true;
}

DisplayListPlayerSVG::~DisplayListPlayerSVG() = default;

RustFFI::FfiRasterPainter DisplayListPlayerSVG::begin_painting(PainterResources const& resources)
{
    m_resource_stack.append(&resources);
    return PainterCallbacks::for_player(*this);
}

void DisplayListPlayerSVG::end_painting()
{
    VERIFY(!m_resource_stack.is_empty());
    m_resource_stack.take_last();
}

ErrorOr<ByteBuffer> DisplayListPlayerSVG::finish_svg()
{
    VERIFY(m_resource_stack.is_empty());
    VERIFY(m_buffered_groups.is_empty());
    while (m_state_stack.size() > 1)
        pop_state_and_close_groups();

    if (!check_output_budget())
        return Error::from_string_literal("SVG screenshot exceeded maximum output size");

    double css_width = m_capture_rect.width() / m_device_pixel_ratio;
    double css_height = m_capture_rect.height() / m_device_pixel_ratio;

    StringBuilder svg;
    svg.appendff("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"{}\" height=\"{}\" viewBox=\"0 0 {} {}\">\n",
        svg_num(css_width), svg_num(css_height), svg_num(css_width), svg_num(css_height));

    if (!m_defs.is_empty()) {
        svg.append("<defs>\n"sv);
        svg.append(m_defs.string_view());
        svg.append("\n</defs>\n"sv);
    }

    double inv_dpr = 1.0 / m_device_pixel_ratio;
    bool needs_scale = fabs(m_device_pixel_ratio - 1.0) > 1e-4;
    bool needs_translate = m_capture_rect.x() != 0 || m_capture_rect.y() != 0;
    if (needs_scale || needs_translate) {
        svg.append("<g transform=\""sv);
        if (needs_scale)
            svg.appendff("scale({})", svg_num(inv_dpr, 6));
        if (needs_scale && needs_translate)
            svg.append(' ');
        if (needs_translate)
            svg.appendff("translate({} {})", -m_capture_rect.x(), -m_capture_rect.y());
        svg.append("\">\n"sv);
        svg.append(m_body.string_view());
        svg.append("\n</g>\n"sv);
    } else {
        svg.append(m_body.string_view());
        svg.append('\n');
    }

    svg.append("</svg>\n"sv);
    return ByteBuffer::copy(svg.string_view().bytes());
}

ErrorOr<Core::AnonymousBuffer> DisplayListPlayerSVG::finish_svg_buffer()
{
    auto bytes = TRY(finish_svg());
    auto buffer = TRY(Core::AnonymousBuffer::create_with_size(bytes.size()));
    if (!bytes.is_empty())
        memcpy(buffer.data<void>(), bytes.data(), bytes.size());
    return buffer;
}

StringBuilder& DisplayListPlayerSVG::current_output()
{
    if (!m_buffered_groups.is_empty()) {
        auto& group = m_buffered_groups.last();
        return group.writing_mask ? group.mask_buffer : group.content_buffer;
    }
    return m_body;
}

String DisplayListPlayerSVG::next_id(StringView prefix)
{
    return MUST(String::formatted("{}{}", prefix, m_next_def_id++));
}

String DisplayListPlayerSVG::intern_def(StringView prefix, StringView tag, StringView body_after_id)
{
    if (m_exceeded_output_limit)
        return next_id(prefix);

    // Security: Bound the deduplication table's memory so huge unique paths/filters cannot double peak memory usage.
    constexpr size_t maximum_dedup_def_bytes = 4096;
    constexpr size_t maximum_dedup_def_entries = 4096;
    bool should_cache = body_after_id.length() <= maximum_dedup_def_bytes;
    Optional<String> key;
    if (should_cache) {
        key = MUST(String::formatted("<{}{}", tag, body_after_id));
        if (auto existing = m_dedup_defs.get(*key); existing.has_value())
            return *existing;
    }

    auto id = next_id(prefix);
    if (!check_output_budget(tag.length() + id.bytes().size() + body_after_id.length() + 8))
        return id;
    m_defs.appendff("<{} id=\"{}\"{}", tag, id, body_after_id);
    if (key.has_value() && m_dedup_defs.size() < maximum_dedup_def_entries)
        m_dedup_defs.set(key.release_value(), id);
    return id;
}

void DisplayListPlayerSVG::push_state_copy()
{
    auto copy = current_state();
    copy.open_groups = 0;
    copy.masked = false;
    copy.writes_mask = false;
    copy.opened_group_start_offset.clear();
    copy.opened_group_end_offset = 0;
    copy.opened_group_buffer_depth = 0;
    m_state_stack.append(copy);
}

void DisplayListPlayerSVG::open_tracked_group(Function<void(StringBuilder&)> const& write_open_tag)
{
    auto& out = current_output();
    auto& state = current_state();
    size_t start_offset = out.length();
    write_open_tag(out);
    if (state.open_groups == 0) {
        state.opened_group_start_offset = start_offset;
        state.opened_group_end_offset = out.length();
        state.opened_group_buffer_depth = m_buffered_groups.size();
    } else {
        state.opened_group_start_offset.clear();
    }
    state.open_groups += 1;
}

void DisplayListPlayerSVG::pop_state_and_close_groups()
{
    VERIFY(m_state_stack.size() > 1);
    auto frame = m_state_stack.take_last();
    auto& out = current_output();
    if (frame.open_groups == 1
        && frame.opened_group_start_offset.has_value()
        && m_buffered_groups.size() == frame.opened_group_buffer_depth
        && out.length() == frame.opened_group_end_offset) {
        out.trim(out.length() - *frame.opened_group_start_offset);
        return;
    }
    for (size_t i = 0; i < frame.open_groups; ++i)
        out.append("</g>"sv);
}

void DisplayListPlayerSVG::append_transform_attr(StringBuilder& out, Gfx::FloatMatrix4x4 const& matrix) const
{
    if (matrix[0, 0] == 1 && matrix[1, 1] == 1 && matrix[0, 1] == 0 && matrix[1, 0] == 0) {
        if (matrix[0, 3] != 0 || matrix[1, 3] != 0)
            out.appendff(" transform=\"translate({} {})\"", svg_num(matrix[0, 3]), svg_num(matrix[1, 3]));
        return;
    }
    out.appendff(" transform=\"matrix({} {} {} {} {} {})\"", svg_num(matrix[0, 0], 4), svg_num(matrix[1, 0], 4), svg_num(matrix[0, 1], 4), svg_num(matrix[1, 1], 4), svg_num(matrix[0, 3]), svg_num(matrix[1, 3]));
}

void DisplayListPlayerSVG::append_current_transform_attr(StringBuilder& out) const
{
    append_transform_attr(out, current_state().ctm);
}

void DisplayListPlayerSVG::append_blend_style_attr(StringBuilder& out, Gfx::CompositingAndBlendingOperator op) const
{
    auto css = blend_mode_to_css(op);
    if (!css.is_empty())
        out.appendff(" style=\"mix-blend-mode:{}\"", css);
}

void DisplayListPlayerSVG::append_color_attrs(StringBuilder& out, StringView prop, Color color) const
{
    if (color.alpha() == 0) {
        out.appendff(" {}=\"none\"", prop);
        return;
    }
    out.appendff(" {}=\"{}\"", prop, format_hex_color(color));
    if (color.alpha() < 255)
        out.appendff(" {}-opacity=\"{}\"", prop, svg_num(color.alpha() / 255.0f, 4));
}

String DisplayListPlayerSVG::define_clip_path_rect(Gfx::FloatRect const& rect, Gfx::CornerRadii const& radii, Gfx::FloatMatrix4x4 const& matrix)
{
    StringBuilder body;
    body.append('>');
    if (!radii.has_any_radius() && matrix_has_perspective(matrix)) {
        if (auto projected_d = projected_rect_svg_path(matrix, rect); projected_d.has_value()) {
            body.appendff("<path d=\"{}\"/></clipPath>", *projected_d);
            return intern_def("cp"sv, "clipPath"sv, body.string_view());
        }
    }
    if (radii.has_any_radius()) {
        StringBuilder path;
        append_rounded_rect_path(path, rect, radii);
        body.appendff("<path d=\"{}\"", path.string_view());
        append_transform_attr(body, matrix);
        body.append("/>"sv);
    } else {
        body.appendff("<rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\"",
            svg_num(rect.x()), svg_num(rect.y()), svg_num(max(0.0f, rect.width())), svg_num(max(0.0f, rect.height())));
        append_transform_attr(body, matrix);
        body.append("/>"sv);
    }
    body.append("</clipPath>"sv);
    return intern_def("cp"sv, "clipPath"sv, body.string_view());
}

String DisplayListPlayerSVG::define_clip_path_data(StringView path_d, Gfx::WindingRule winding_rule, Gfx::FloatMatrix4x4 const& matrix)
{
    StringBuilder body;
    body.appendff("><path d=\"{}\"", path_d);
    if (winding_rule == Gfx::WindingRule::EvenOdd)
        body.append(" clip-rule=\"evenodd\""sv);
    append_transform_attr(body, matrix);
    body.append("/></clipPath>"sv);
    return intern_def("cp"sv, "clipPath"sv, body.string_view());
}

String DisplayListPlayerSVG::define_difference_mask(Function<void(StringBuilder&)> const& emit_cutout)
{
    auto b = m_capture_rect;
    StringBuilder body;
    body.appendff(" maskUnits=\"userSpaceOnUse\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\">"
                  "<rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" fill=\"#ffffff\"/>",
        b.x(), b.y(), b.width(), b.height(), b.x(), b.y(), b.width(), b.height());
    emit_cutout(body);
    body.append("</mask>"sv);
    return intern_def("dm"sv, "mask"sv, body.string_view());
}

String DisplayListPlayerSVG::define_difference_mask_rect(Gfx::FloatRect const& rect, Gfx::CornerRadii const& radii, Gfx::FloatMatrix4x4 const& matrix)
{
    return define_difference_mask([&](StringBuilder& defs) {
        if (radii.has_any_radius()) {
            StringBuilder path;
            append_rounded_rect_path(path, rect, radii);
            defs.appendff("<path d=\"{}\" fill=\"#000000\"", path.string_view());
        } else {
            defs.appendff("<rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" fill=\"#000000\"",
                svg_num(rect.x()), svg_num(rect.y()), svg_num(max(0.0f, rect.width())), svg_num(max(0.0f, rect.height())));
        }
        append_transform_attr(defs, matrix);
        defs.append("/>"sv);
    });
}

String DisplayListPlayerSVG::define_difference_mask_path(StringView path_d, Gfx::WindingRule winding_rule, Gfx::FloatMatrix4x4 const& matrix)
{
    return define_difference_mask([&](StringBuilder& defs) {
        defs.appendff("<path d=\"{}\" fill=\"#000000\"", path_d);
        if (winding_rule == Gfx::WindingRule::EvenOdd)
            defs.append(" fill-rule=\"evenodd\""sv);
        append_transform_attr(defs, matrix);
        defs.append("/>"sv);
    });
}

Optional<String> DisplayListPlayerSVG::define_blur_filter_for_radius(float blur_radius)
{
    if (!isfinite(blur_radius) || blur_radius <= 0.0f || blur_radius > 1e6f || !check_output_budget())
        return {};
    float sigma = blur_radius * 0.5f;
    // Use userSpaceOnUse spanning the capture rect (inflated for blur) so large blurs on thin elements are not clipped.
    int pad = static_cast<int>(ceilf(sigma * 3.0f)) + 8;
    auto b = m_capture_rect;
    b.inflate(pad * 2, pad * 2);
    StringBuilder body;
    body.appendff(" filterUnits=\"userSpaceOnUse\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\">"
                  "<feGaussianBlur stdDeviation=\"{} {}\"/></filter>",
        b.x(), b.y(), b.width(), b.height(), svg_num(sigma), svg_num(sigma));
    return intern_def("fl"sv, "filter"sv, body.string_view());
}

Optional<String> DisplayListPlayerSVG::define_filter_from_bytes(ReadonlyBytes filter_bytes)
{
    if (filter_bytes.is_empty() || !check_output_budget())
        return {};

    StringBuilder primitives;
    SVGFilterWriter writer(filter_bytes, primitives, [this](u64 image_id) -> Optional<String> {
        auto const registered = resources().image_frame(ImageFrameResourceId { image_id });
        if (!registered.has_value())
            return {};
        auto bitmap = registered->frame->bitmap_sharing_pixels();
        return encode_bitmap_data_uri(*bitmap);
    });
    auto final_result = writer.write_graph();
    if (!final_result.has_value() || primitives.is_empty() || !check_output_budget(primitives.length()))
        return {};

    // Use userSpaceOnUse spanning the capture rect (with generous padding) so filters on thin elements are not clipped.
    static constexpr int FILTER_USER_SPACE_PADDING = 256;
    auto b = m_capture_rect;
    b.inflate(FILTER_USER_SPACE_PADDING * 2, FILTER_USER_SPACE_PADDING * 2);
    StringBuilder body;
    body.appendff(" filterUnits=\"userSpaceOnUse\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\">{}</filter>",
        b.x(), b.y(), b.width(), b.height(), primitives.string_view());
    return intern_def("fl"sv, "filter"sv, body.string_view());
}

Optional<String> DisplayListPlayerSVG::encode_bitmap_data_uri(Gfx::Bitmap const& bitmap)
{
    if (bitmap.width() <= 0 || bitmap.height() <= 0 || !check_output_budget())
        return {};

    size_t area = static_cast<size_t>(bitmap.width()) * static_cast<size_t>(bitmap.height());
    ByteBuffer encoded_bytes;
    StringView mime_type = "image/png"sv;

    // Encode large fully-opaque bitmaps (photos, video frames, opaque canvases) as JPEG to shrink SVGs by 5-10x.
    // For medium opaque bitmaps (64x64..256x256), compare PNG vs JPEG so crisp flat UI graphics stay lossless when smaller.
    constexpr size_t min_jpeg_pixels = 64 * 64;
    constexpr size_t max_compare_png_pixels = 256 * 256;
    if (area >= min_jpeg_pixels && bitmap_is_fully_opaque(bitmap)) {
        AllocatingMemoryStream jpeg_stream;
        if (!Gfx::JPEGWriter::encode(jpeg_stream, bitmap, { .icc_data = {}, .quality = 88 }).is_error()) {
            if (auto jpeg_bytes = jpeg_stream.read_until_eof(); !jpeg_bytes.is_error()) {
                encoded_bytes = jpeg_bytes.release_value();
                mime_type = "image/jpeg"sv;
            }
        }
        if (area <= max_compare_png_pixels || encoded_bytes.is_empty()) {
            if (auto png_bytes = Gfx::PNGWriter::encode(bitmap); !png_bytes.is_error()) {
                if (encoded_bytes.is_empty() || png_bytes.value().size() <= encoded_bytes.size()) {
                    encoded_bytes = png_bytes.release_value();
                    mime_type = "image/png"sv;
                }
            }
        }
    } else {
        auto png_bytes = Gfx::PNGWriter::encode(bitmap);
        if (png_bytes.is_error())
            return {};
        encoded_bytes = png_bytes.release_value();
    }

    if (encoded_bytes.is_empty())
        return {};

    // Base64 expands bytes by ~4/3; check budget before allocating the base64 string.
    size_t estimated_uri_bytes = ((encoded_bytes.size() + 2) / 3) * 4 + 32;
    if (!check_output_budget(estimated_uri_bytes))
        return {};
    auto base64 = AK::encode_base64(encoded_bytes.bytes());
    if (base64.is_error())
        return {};
    return MUST(String::formatted("data:{};base64,{}", mime_type, base64.value()));
}

Optional<DisplayListPlayerSVG::ImageDef> DisplayListPlayerSVG::ensure_image_def(ImageFrameResourceId frame_id)
{
    if (!check_output_budget())
        return {};
    auto const registered = resources().image_frame(frame_id);
    if (!registered.has_value())
        return {};
    ImageDefKey key { reinterpret_cast<FlatPtr>(registered->frame), frame_id.value() };
    if (auto existing = m_image_defs.get(key); existing.has_value())
        return *existing;

    auto const& frame = registered->natural_size;
    auto bitmap = registered->frame->bitmap_sharing_pixels();
    auto data_uri = encode_bitmap_data_uri(*bitmap);
    if (!data_uri.has_value() || !check_output_budget(data_uri->bytes().size()))
        return {};

    auto id = next_id("im"sv);
    m_defs.appendff("<image id=\"{}\" width=\"{}\" height=\"{}\" preserveAspectRatio=\"none\" href=\"{}\"/>",
        id, frame.width(), frame.height(), *data_uri);
    ImageDef def { id, frame.width(), frame.height() };
    m_image_defs.set(key, def);
    return def;
}

void DisplayListPlayerSVG::emit_bitmap_image(Gfx::Bitmap const& bitmap, Gfx::FloatRect const& dst_rect, Optional<Gfx::FloatRect> const& src_rect, Gfx::CompositingAndBlendingOperator blend_mode)
{
    if (dst_rect.is_empty() || bitmap.width() <= 0 || bitmap.height() <= 0)
        return;

    RefPtr<Gfx::Bitmap const> source_bitmap = bitmap;
    if (src_rect.has_value()) {
        auto crop = Gfx::enclosing_int_rect(*src_rect).intersected(bitmap.rect());
        if (crop.is_empty())
            return;
        if (crop != bitmap.rect()) {
            auto cropped = bitmap.cropped(crop);
            if (cropped.is_error())
                return;
            source_bitmap = cropped.release_value();
        }
    }

    auto data_uri = encode_bitmap_data_uri(*source_bitmap);
    if (!data_uri.has_value())
        return;

    auto& out = current_output();
    out.appendff("<image x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" preserveAspectRatio=\"none\" href=\"{}\"",
        svg_num(dst_rect.x()), svg_num(dst_rect.y()), svg_num(dst_rect.width()), svg_num(dst_rect.height()), *data_uri);
    append_current_transform_attr(out);
    append_blend_style_attr(out, blend_mode);
    out.append("/>"sv);
}

void DisplayListPlayerSVG::emit_painting_surface(Gfx::PaintingSurface const& painting_surface, Gfx::IntRect const& src_rect, Gfx::FloatRect const& dst_rect)
{
    if (dst_rect.is_empty() || src_rect.is_empty())
        return;
    auto clamped = src_rect.intersected(painting_surface.rect());
    if (clamped.is_empty())
        return;
    auto bitmap_or_error = Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, Gfx::AlphaType::Premultiplied, clamped.size());
    if (bitmap_or_error.is_error())
        return;
    auto bitmap = bitmap_or_error.release_value();
    painting_surface.read_into_bitmap(*bitmap, clamped.location());
    emit_bitmap_image(*bitmap, dst_rect, {}, Gfx::CompositingAndBlendingOperator::Normal);
}

Optional<String> DisplayListPlayerSVG::ensure_glyph_path_def(Gfx::Font const& gfx_font, float scale, u32 glyph_id)
{
    GlyphDefKey key { gfx_font.id(), bit_cast<u32>(scale), glyph_id };
    if (auto cached = m_glyph_defs.get(key); cached.has_value())
        return *cached;

    auto sk_font = Compositor::skia_font(gfx_font, scale, false);
    auto outline = sk_font.has_value() && glyph_id <= NumericLimits<SkGlyphID>::max()
        ? sk_font->getPath(static_cast<SkGlyphID>(glyph_id))
        : std::nullopt;
    if (!outline || outline->isEmpty()) {
        m_glyph_defs.set(key, Optional<String> {});
        return {};
    }
    auto path_d = SkParsePath::ToSVGString(*outline);
    auto id = next_id("g"sv);
    m_defs.appendff("<path id=\"{}\" d=\"{}\"/>", id, StringView { path_d.c_str(), path_d.size() });
    m_glyph_defs.set(key, id);
    return id;
}

void DisplayListPlayerSVG::draw_surface(RustFFI::SurfaceDraw const& draw)
{
    auto* painting_surface = static_cast<Gfx::PaintingSurface*>(draw.surface);
    if (!painting_surface)
        return;
    emit_painting_surface(*painting_surface, draw.source_rect, draw.target_rect.to_type<float>());
}

// The recorder may fold a background blend group with a solid backdrop into its image or gradient.
// Give that blend its own destination so it cannot blend against earlier page content.
auto DisplayListPlayerSVG::isolate_backdrop(Optional<Color> const& color, Gfx::FloatRect const& rect)
{
    auto& out = current_output();
    auto start = out.length();
    if (color.has_value()) {
        out.append("<g style=\"isolation:isolate\">"sv);
        if (matrix_has_perspective(current_state().ctm)) {
            if (auto path = projected_rect_svg_path(current_state().ctm, rect); path.has_value()) {
                out.appendff("<path d=\"{}\"", *path);
                append_color_attrs(out, "fill"sv, *color);
                out.append("/>"sv);
            }
        } else {
            out.appendff("<rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\"", svg_num(rect.x()), svg_num(rect.y()), svg_num(rect.width()), svg_num(rect.height()));
            append_current_transform_attr(out);
            append_color_attrs(out, "fill"sv, *color);
            out.append("/>"sv);
        }
    }
    return ScopeGuard([&out, start, content_start = out.length()] {
        if (start == content_start)
            return;
        if (out.length() == content_start)
            out.trim(content_start - start);
        else
            out.append("</g>"sv);
    });
}

void DisplayListPlayerSVG::draw_raster(ImageDef const& image, Gfx::FloatRect const& src, Gfx::FloatRect const& dst)
{
    if (src.is_empty() || dst.is_empty() || !check_output_budget())
        return;
    auto& out = current_output();
    out.append("<g"sv);
    append_current_transform_attr(out);
    out.appendff("><svg x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" viewBox=\"{} {} {} {}\" preserveAspectRatio=\"none\" overflow=\"hidden\"><use href=\"#{}\"/></svg></g>",
        svg_num(dst.x()), svg_num(dst.y()), svg_num(dst.width()), svg_num(dst.height()),
        svg_num(src.x()), svg_num(src.y()), svg_num(src.width()), svg_num(src.height()), image.id);
}

// Restrict non-vector primitives to the pixels that the draw can change.
void DisplayListPlayerSVG::rasterize(Gfx::FloatRect const& bounds, Function<void(RustFFI::FfiRasterPainter&)> const& draw)
{
    auto mapped = map_rect_through_matrix(current_state().ctm, bounds);
    mapped.inflate(2.f, 2.f);
    auto rect = Gfx::enclosing_int_rect(mapped.intersected(current_state().device_clip_bounds));
    if (rect.is_empty() || rect.width() > static_cast<int>(MAXIMUM_SVG_RASTER_FALLBACK_DIMENSION) || rect.height() > static_cast<int>(MAXIMUM_SVG_RASTER_FALLBACK_DIMENSION) || !check_output_budget())
        return;
    auto result = Gfx::PaintingSurface::try_create_with_size(rect.size(), Gfx::BitmapFormat::BGRA8888, Gfx::AlphaType::Premultiplied, resources().skia_backend_context());
    if (result.is_error())
        return;
    auto surface = result.release_value();
    surface->canvas().clear(SK_ColorTRANSPARENT);
    {
        SkiaPainter painter(*surface, { compose(placement(-rect.x(), -rect.y()), current_state().ctm), surface->rect(), false }, resources(), { .draws_text_unhinted_and_uncached = true });
        auto ffi = painter.raster_painter();
        draw(ffi);
    }
    TemporaryChange identity { current_state().ctm, Gfx::FloatMatrix4x4::identity() };
    emit_painting_surface(*surface, surface->rect(), rect.to_type<float>());
}

void DisplayListPlayerSVG::draw_image(RustFFI::FfiImageSource const& source, RustFFI::ImageDraw const& draw)
{
    if (draw.dst_rect.is_empty() || !check_output_budget())
        return;
    if (source.kind == RustFFI::ImageSourceKind::ImageFrame && !source.image_frame.apply_force_dark && !matrix_has_perspective(current_state().ctm)) {
        auto image = ensure_image_def(source.image_frame.id);
        if (!image.has_value())
            return;
        auto backdrop = isolate_backdrop(draw.isolated_backdrop_color, draw.dst_rect);
        auto& out = current_output();
        out.appendff("<g opacity=\"{}\"", svg_num(draw.opacity));
        append_blend_style_attr(out, draw.compositing_and_blending_operator);
        if (auto filter = define_filter_from_bytes(draw.filter_bytes); filter.has_value())
            out.appendff(" filter=\"url(#{})\"", *filter);
        out.append('>');
        draw_raster(*image, draw.src_rect.value_or(Gfx::FloatRect { 0, 0, static_cast<float>(image->width), static_cast<float>(image->height) }), draw.dst_rect);
        out.append("</g>"sv);
        return;
    }
    rasterize(draw.dst_rect, [&](auto& painter) {
        struct Use {
            RustFFI::FfiRasterPainter& painter;
            RustFFI::ImageDraw const& draw;
        } use { painter, draw };
        painter.with_image(painter.context, &source, [](void* data, void const* image) {
            auto& use = *static_cast<Use*>(data);
            use.painter.draw_image(use.painter.context, image, &use.draw);
        }, &use);
    });
}

Optional<String> DisplayListPlayerSVG::define_paint_style(RustFFI::FfiPaint const& paint)
{
    StringBuilder body;
    auto transform = [&](StringView name, Optional<Gfx::AffineTransform> const& matrix) {
        if (matrix.has_value()) {
            auto const& m = *matrix;
            body.appendff(" {}=\"matrix({} {} {} {} {} {})\"", name, svg_num(m.a(), 4), svg_num(m.b(), 4), svg_num(m.c(), 4), svg_num(m.d(), 4), svg_num(m.e()), svg_num(m.f()));
        }
    };
    if (paint.source_kind == RustFFI::PaintSourceKind::Gradient) {
        auto const& g = paint.gradient;
        if (g.colors.is_empty())
            return {};
        bool linear = g.kind == RustFFI::GradientKind::Linear;
        auto tag = linear ? "linearGradient"sv : "radialGradient"sv;
        body.appendff(" gradientUnits=\"userSpaceOnUse\" spreadMethod=\"{}\"", spread_method_to_svg(g.spread_method));
        if (linear)
            body.appendff(" x1=\"{}\" y1=\"{}\" x2=\"{}\" y2=\"{}\"", svg_num(g.start_point.x()), svg_num(g.start_point.y()), svg_num(g.end_point.x()), svg_num(g.end_point.y()));
        else
            body.appendff(" fx=\"{}\" fy=\"{}\" fr=\"{}\" cx=\"{}\" cy=\"{}\" r=\"{}\"", svg_num(g.start_point.x()), svg_num(g.start_point.y()), svg_num(g.start_radius), svg_num(g.end_point.x()), svg_num(g.end_point.y()), svg_num(g.end_radius));
        transform("gradientTransform"sv, g.transform);
        body.append('>');
        if (g.interpolates_with_method)
            append_interpolated_gradient_stops(body, g.colors, g.positions, g.interpolation_method);
        else
            append_gradient_stops(body, g.colors, g.positions);
        body.appendff("</{}>", tag);
        return intern_def("gradient"sv, tag, body.string_view());
    }
    if (paint.source_kind == RustFFI::PaintSourceKind::RasterPattern && !paint.raster)
        return {};
    auto image = paint.source_kind == RustFFI::PaintSourceKind::ImageFramePattern
        ? ensure_image_def(paint.image_frame_id)
        : Optional<ImageDef> { *static_cast<ImageDef const*>(paint.raster) };
    if (!image.has_value())
        return {};
    auto const& p = paint.pattern;
    Gfx::FloatRect whole { 0, 0, static_cast<float>(image->width), static_cast<float>(image->height) };
    auto tile = p.tiles_at_picture_size ? whole : p.tile_rect;
    auto step = p.tiles_at_picture_size ? whole.size() : p.tile_step;
    auto src = p.source_rect.value_or(whole);
    if (tile.is_empty() || step.is_empty() || src.is_empty())
        return {};
    body.appendff(" patternUnits=\"userSpaceOnUse\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\"", svg_num(tile.x()), svg_num(tile.y()),
        svg_num(p.repeat.x ? step.width() : max(step.width(), static_cast<float>(m_capture_rect.width()))),
        svg_num(p.repeat.y ? step.height() : max(step.height(), static_cast<float>(m_capture_rect.height()))));
    transform("patternTransform"sv, p.transform);
    body.appendff("><svg width=\"{}\" height=\"{}\" viewBox=\"{} {} {} {}\" preserveAspectRatio=\"none\" overflow=\"hidden\"><use href=\"#{}\"/></svg></pattern>",
        svg_num(tile.width()), svg_num(tile.height()), svg_num(src.x()), svg_num(src.y()), svg_num(src.width()), svg_num(src.height()), image->id);
    return intern_def("pattern"sv, "pattern"sv, body.string_view());
}

void DisplayListPlayerSVG::paint_shape(RustFFI::FfiShape const& shape, RustFFI::FfiPaint const& paint, RustFFI::Stroke const* stroke)
{
    using Kind = RustFFI::ShapeKind;
    using Source = RustFFI::PaintSourceKind;
    if (!check_output_budget() || paint.opacity <= 0 || (paint.source_kind == Source::Color && paint.color.alpha() == 0))
        return;
    auto rect = shape.rect;
    if (shape.kind == Kind::RoundedRect || shape.kind == Kind::RoundedRectRing)
        rect = shape.rounded_rect.rect;
    if (shape.kind == Kind::EverythingInsideClip) {
        rect = current_state().device_clip_bounds;
        auto const& m = current_state().ctm;
        if (auto inverse = SkMatrix::MakeAll(m[0, 0], m[0, 1], m[0, 3], m[1, 0], m[1, 1], m[1, 3], m[3, 0], m[3, 1], m[3, 3]).invert()) {
            auto local = inverse->mapRect(Gfx::to_skia_rect(rect));
            rect = { local.x(), local.y(), local.width(), local.height() };
        }
    }
    auto perspective = matrix_has_perspective(current_state().ctm);
    bool project = perspective && shape.kind == Kind::Rect && !stroke && paint.source_kind == Source::Color;
    if (paint.source_kind != Source::RasterPattern && ((perspective && !project) || shape.kind == Kind::SpreadPath
            || (paint.source_kind == Source::Gradient && paint.gradient.kind == RustFFI::GradientKind::Sweep))) {
        if (shape.kind == Kind::SpreadPath || shape.kind == Kind::Path) {
            auto bounds = Gfx::skia_path_from_serialized_bytes(shape.path_bytes).getBounds();
            rect = shape.cut_out_of.value_or(Gfx::FloatRect { bounds.x(), bounds.y(), bounds.width(), bounds.height() });
        }
        if (shape.kind == Kind::Line)
            rect = { min(shape.from.x(), shape.to.x()), min(shape.from.y(), shape.to.y()), fabsf(shape.to.x() - shape.from.x()), fabsf(shape.to.y() - shape.from.y()) };
        float padding = 2 * fabsf(shape.spread) + 6 * paint.blur_sigma + (stroke ? stroke->thickness : 0.f);
        rect.inflate(padding, padding);
        rasterize(rect, [&](auto& painter) {
            if (stroke)
                painter.stroke(painter.context, &shape, stroke, &paint);
            else
                painter.fill(painter.context, &shape, &paint);
        });
        return;
    }
    StringBuilder tag;
    switch (shape.kind) {
    case Kind::Rect:
    case Kind::EverythingInsideClip:
        if (project) {
            auto path = projected_rect_svg_path(current_state().ctm, rect);
            if (!path.has_value())
                return;
            tag.appendff("<path d=\"{}\"", *path);
        } else {
            tag.appendff("<rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\"", svg_num(rect.x()), svg_num(rect.y()), svg_num(rect.width()), svg_num(rect.height()));
        }
        break;
    case Kind::Path:
    case Kind::SpreadPath:
        tag.appendff("<path d=\"{}\"", serialized_path_to_svg_d(shape.path_bytes));
        if (shape.winding_rule == Gfx::WindingRule::EvenOdd)
            tag.append(" fill-rule=\"evenodd\""sv);
        break;
    case Kind::Line:
        tag.appendff("<line x1=\"{}\" y1=\"{}\" x2=\"{}\" y2=\"{}\"", svg_num(shape.from.x()), svg_num(shape.from.y()), svg_num(shape.to.x()), svg_num(shape.to.y()));
        break;
    case Kind::Ellipse:
        tag.appendff("<ellipse cx=\"{}\" cy=\"{}\" rx=\"{}\" ry=\"{}\"", svg_num(rect.center().x()), svg_num(rect.center().y()), svg_num(rect.width() / 2), svg_num(rect.height() / 2));
        break;
    case Kind::RoundedRect:
    case Kind::RoundedRectRing: {
        auto append = [&](RustFFI::RoundedRect const& rr) {
            auto radius = [&](size_t i) -> Gfx::CornerRadius {
                return { AK::round_to<int>(rr.corner_radii[i].width()), AK::round_to<int>(rr.corner_radii[i].height()) };
            };
            append_rounded_rect_path(tag, rr.rect, { radius(0), radius(1), radius(2), radius(3) });
        };
        tag.append("<path d=\""sv);
        append(shape.rounded_rect);
        if (shape.kind == Kind::RoundedRectRing) {
            append(shape.inner_rounded_rect);
            tag.append("\" fill-rule=\"evenodd"sv);
        }
        tag.append('"');
        break;
    }
    }
    auto backdrop = isolate_backdrop(paint.isolated_backdrop_color, rect);
    if (stroke) {
        tag.appendff(" fill=\"none\" stroke-width=\"{}\" stroke-linecap=\"{}\" stroke-linejoin=\"{}\" stroke-miterlimit=\"{}\"", svg_num(stroke->thickness), cap_style_to_svg(stroke->cap_style), join_style_to_svg(stroke->join_style), svg_num(stroke->miter_limit));
        if (!stroke->dash_array.is_empty()) {
            tag.appendff(" stroke-dashoffset=\"{}\" stroke-dasharray=\"", svg_num(stroke->dash_offset));
            for (auto length : stroke->dash_array)
                tag.appendff("{} ", svg_num(length));
            tag.append('"');
        }
    }
    auto property = stroke ? "stroke"sv : "fill"sv;
    if (paint.source_kind == Source::Color)
        append_color_attrs(tag, property, paint.color);
    else if (auto id = define_paint_style(paint); id.has_value())
        tag.appendff(" {}=\"url(#{})\"", property, *id);
    else
        return;
    if (paint.opacity < 1)
        tag.appendff(" opacity=\"{}\"", svg_num(paint.opacity));
    if (!project)
        append_current_transform_attr(tag);
    append_blend_style_attr(tag, paint.compositing_and_blending_operator);
    auto filter = paint.filter_bytes.is_empty() ? define_blur_filter_for_radius(2 * paint.blur_sigma) : define_filter_from_bytes(paint.filter_bytes);
    if (filter.has_value())
        tag.appendff(" filter=\"url(#{})\"", *filter);
    tag.append("/>"sv);
    current_output().append(tag.string_view());
}

void DisplayListPlayerSVG::bounds_of_glyph_run(RustFFI::GlyphRunDraw const& draw, Gfx::FloatRect& bounds)
{
    auto* font = resources().font(draw.font_id);
    if (!font || font->is_invisible())
        return;
    auto sk_font = skia_font(*font, draw.scale, draw.lcd_antialiased);
    if (!sk_font.has_value())
        return;
    auto ascent = font->pixel_metrics().ascent;
    sk_font->setScaleX(sk_font->getScaleX() * draw.horizontal_scale);
    auto box = SkRect::MakeEmpty();
    for (auto const& glyph : draw.glyphs) {
        SkGlyphID id = static_cast<SkGlyphID>(glyph.glyph_id);
        SkRect extent;
        sk_font->getBounds({ &id, 1 }, { &extent, 1 }, nullptr);
        box.join(extent.makeOffset(draw.baseline_start.x() + glyph.position.x() * draw.scale * draw.horizontal_scale, draw.baseline_start.y() + (glyph.position.y() + ascent) * draw.scale));
    }
    bounds = { box.x(), box.y(), box.width(), box.height() };
}

void DisplayListPlayerSVG::draw_glyph_run(RustFFI::GlyphRunDraw const& draw, RustFFI::FfiPaint const& paint)
{
    auto* font = resources().font(draw.font_id);
    if (!font || font->is_invisible() || draw.glyphs.is_empty() || !check_output_budget())
        return;
    StringBuilder uses;
    Vector<DisplayListGlyph> missing;
    float ascent = font->pixel_metrics().ascent;
    for (auto const& glyph : draw.glyphs) {
        auto id = ensure_glyph_path_def(*font, draw.scale, glyph.glyph_id);
        if (!id.has_value()) {
            missing.append(glyph);
            continue;
        }
        uses.appendff("<use href=\"#{}\" x=\"{}\" y=\"{}\"/>", *id, svg_num(glyph.position.x() * draw.scale), svg_num((glyph.position.y() + ascent) * draw.scale));
    }
    if ((font->is_emoji_font() || matrix_has_perspective(current_state().ctm) || uses.is_empty()) && paint.source_kind != RustFFI::PaintSourceKind::RasterPattern) {
        Gfx::FloatRect bounds;
        bounds_of_glyph_run(draw, bounds);
        if (bounds.is_empty())
            return;
        auto pad = draw.stroke_width + 6 * paint.blur_sigma;
        bounds.inflate(pad, pad);
        rasterize(bounds, [&](auto& painter) { painter.draw_glyph_run(painter.context, &draw, &paint); });
        return;
    }
    if (!missing.is_empty() && paint.source_kind != RustFFI::PaintSourceKind::RasterPattern) {
        // A mixed run may contain bitmap-only glyphs alongside vector outlines.
        auto fallback = draw;
        fallback.glyphs = missing.span();
        draw_glyph_run(fallback, paint);
    }
    auto& out = current_output();
    out.append("<g"sv);
    auto property = draw.stroke_width > 0 ? "stroke"sv : "fill"sv;
    if (draw.stroke_width > 0)
        out.appendff(" fill=\"none\" stroke-width=\"{}\"", svg_num(draw.stroke_width));
    if (paint.source_kind == RustFFI::PaintSourceKind::Color) {
        append_color_attrs(out, property, paint.color);
        if (draw.stroke_width == 0 && font->synthesis().bold) {
            append_color_attrs(out, "stroke"sv, paint.color);
            out.appendff(" stroke-width=\"{}\"", svg_num(max(0.35f, font->pixel_size() * draw.scale * 0.03f)));
        }
    } else if (auto id = define_paint_style(paint); id.has_value()) {
        out.appendff(" {}=\"url(#{})\"", property, *id);
    } else {
        out.append(" fill=\"none\""sv);
    }
    auto filter = paint.filter_bytes.is_empty() ? define_blur_filter_for_radius(2 * paint.blur_sigma) : define_filter_from_bytes(paint.filter_bytes);
    if (filter.has_value())
        out.appendff(" filter=\"url(#{})\"", *filter);
    if (paint.opacity < 1)
        out.appendff(" opacity=\"{}\"", svg_num(paint.opacity));
    append_blend_style_attr(out, paint.compositing_and_blending_operator);
    append_transform_attr(out, compose(current_state().ctm, placement(draw.baseline_start.x(), draw.baseline_start.y(), draw.horizontal_scale, 1)));
    out.appendff(">{}</g>", uses.string_view());
}

void DisplayListPlayerSVG::push_clip(ReplayClip const& clip)
{
    push_state_copy();
    if (clip.mode == ClipMode::Difference) {
        auto mask_id = define_difference_mask_rect(clip.rect, clip.corner_radii, current_state().ctm);
        open_tracked_group([&](StringBuilder& out) {
            out.appendff("<g mask=\"url(#{})\">", mask_id);
        });
        return;
    }

    auto mapped = map_rect_through_matrix(current_state().ctm, clip.rect);
    // Elide redundant axis-aligned rectangular clips that already enclose the active clip bounds (e.g. root viewport clip).
    if (!clip.corner_radii.has_any_radius()
        && matrix_is_axis_aligned_2d(current_state().ctm)
        && mapped.contains(current_state().device_clip_bounds)) {
        return;
    }

    auto clip_id = define_clip_path_rect(clip.rect, clip.corner_radii, current_state().ctm);
    open_tracked_group([&](StringBuilder& out) {
        out.appendff("<g clip-path=\"url(#{})\">", clip_id);
    });
    current_state().device_clip_bounds.intersect(mapped);
}

void DisplayListPlayerSVG::push_clip_path(Gfx::PathData const& path, u64, Gfx::WindingRule winding_rule)
{
    push_state_copy();
    auto path_d = path_data_to_svg_d(path);
    if (path_d.is_empty())
        return;
    auto clip_id = define_clip_path_data(path_d, winding_rule, current_state().ctm);
    open_tracked_group([&](StringBuilder& out) {
        out.appendff("<g clip-path=\"url(#{})\">", clip_id);
    });
}

void DisplayListPlayerSVG::push_clip_path_bytes(ReadonlyBytes path_bytes, Gfx::WindingRule winding_rule, Compositing::ClipMode mode)
{
    auto path_d = serialized_path_to_svg_d(path_bytes);
    if (path_d.is_empty())
        return;
    if (mode == ClipMode::Difference) {
        auto mask_id = define_difference_mask_path(path_d, winding_rule, current_state().ctm);
        open_tracked_group([&](StringBuilder& out) {
            out.appendff("<g mask=\"url(#{})\">", mask_id);
        });
    } else {
        auto clip_id = define_clip_path_data(path_d, winding_rule, current_state().ctm);
        open_tracked_group([&](StringBuilder& out) {
            out.appendff("<g clip-path=\"url(#{})\">", clip_id);
        });
    }
}

void DisplayListPlayerSVG::push_transform(Gfx::AffineTransform const& transform)
{
    push_state_copy();
    auto matrix = placement(transform.e(), transform.f(), transform.a(), transform.d());
    matrix[0, 1] = transform.c();
    matrix[1, 0] = transform.b();
    current_state().ctm = compose(current_state().ctm, matrix);
}

void DisplayListPlayerSVG::push_layer(ReplayLayer const& layer)
{
    push_state_copy();

    Optional<String> filter_id;
    if (layer.filter_bytes_size > 0)
        filter_id = define_filter_from_bytes({ layer.filter_bytes, layer.filter_bytes_size });

    if (layer.shadow_color.has_value()) {
        auto color = *layer.shadow_color;
        StringBuilder shadow;
        shadow.appendff(" x=\"-100%\" y=\"-100%\" width=\"300%\" height=\"300%\"><feGaussianBlur in=\"SourceAlpha\" stdDeviation=\"{}\"/>"
                        "<feOffset dx=\"{}\" dy=\"{}\" result=\"shadow\"/><feFlood flood-color=\"{}\" flood-opacity=\"{}\"/>"
                        "<feComposite in2=\"shadow\" operator=\"in\"/></filter>",
            svg_num(layer.shadow_sigma), svg_num(layer.shadow_offset.x()), svg_num(layer.shadow_offset.y()), format_hex_color(color), svg_num(color.alpha() / 255.f));
        filter_id = intern_def("shadow"sv, "filter"sv, shadow.string_view());
    }
    if (layer.is_masked) {
        current_state().masked = true;
        m_buffered_groups.empend();
    }
    if (layer.blend_mode == Gfx::CompositingAndBlendingOperator::DestinationIn && !m_buffered_groups.is_empty()) {
        current_state().writes_mask = true;
        auto& group = m_buffered_groups.last();
        group.writing_mask = true;
        group.luminance = layer.color_filter == LayerColorFilter::LuminanceToAlpha;
    }
    auto blend_css = blend_mode_to_css(layer.blend_mode);
    bool needs_group = layer.opacity < 1.0f || !blend_css.is_empty() || filter_id.has_value();
    if (!needs_group)
        return;

    open_tracked_group([&](StringBuilder& out) {
        out.append("<g"sv);
        if (layer.opacity < 1.0f)
            out.appendff(" opacity=\"{}\"", svg_num(layer.opacity, 4));
        if (!blend_css.is_empty())
            out.appendff(" style=\"mix-blend-mode:{}\"", blend_css);
        if (filter_id.has_value())
            out.appendff(" filter=\"url(#{})\"", *filter_id);
        out.append('>');
    });
}

void DisplayListPlayerSVG::pop()
{
    bool masked = current_state().masked;
    bool writes_mask = current_state().writes_mask;
    pop_state_and_close_groups();
    if (writes_mask)
        m_buffered_groups.last().writing_mask = false;
    if (masked) {
        auto group = m_buffered_groups.take_last();
        auto id = next_id("mask"sv);
        m_defs.appendff("<mask id=\"{}\" maskUnits=\"userSpaceOnUse\" x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" style=\"mask-type:{}\">{}</mask>",
            id, m_capture_rect.x(), m_capture_rect.y(), m_capture_rect.width(), m_capture_rect.height(), group.luminance ? "luminance"sv : "alpha"sv, group.mask_buffer.string_view());
        current_output().appendff("<g mask=\"url(#{})\">{}</g>", id, group.content_buffer.string_view());
    }
}

void DisplayListPlayerSVG::push_device_space_plane_clip(ReadonlySpan<Gfx::FloatVector3> polygon_vertices)
{
    push_state_copy();
    if (polygon_vertices.is_empty() || !check_output_budget())
        return;

    StringBuilder path;
    for (size_t i = 0; i < polygon_vertices.size(); ++i) {
        auto const& v = polygon_vertices[i];
        path.appendff("{}{} {}", i == 0 ? "M"sv : "L"sv, svg_num(v.x), svg_num(v.y));
    }
    path.append('Z');

    auto clip_id = define_clip_path_data(path.string_view(), Gfx::WindingRule::Nonzero, Gfx::FloatMatrix4x4::identity());
    open_tracked_group([&](StringBuilder& out) {
        out.appendff("<g clip-path=\"url(#{})\">", clip_id);
    });
}

void DisplayListPlayerSVG::set_matrix(Gfx::FloatMatrix4x4 const& matrix)
{
    current_state().ctm = matrix;
}

Gfx::FloatMatrix4x4 DisplayListPlayerSVG::canvas_matrix() const
{
    return current_state().ctm;
}

Gfx::IntRect DisplayListPlayerSVG::device_clip_bounds() const
{
    return Gfx::enclosing_int_rect(current_state().device_clip_bounds);
}

}
