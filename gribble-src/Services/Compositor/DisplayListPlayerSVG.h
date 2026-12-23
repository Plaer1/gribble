/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/StringBuilder.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <Compositor/SkiaPainter.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibGfx/Color.h>
#include <LibGfx/Forward.h>
#include <LibGfx/Matrix4x4.h>
#include <LibGfx/Rect.h>
namespace Compositor {

// Serializes a Rust DisplayList replay directly into a self-contained vector SVG document.
// Like SkiaPainter, every value it receives is already resolved for the frame.
// Painting sessions may nest when replaying nested/out-of-process iframe contexts directly into the same SVG.
class DisplayListPlayerSVG final {
public:
    AK_ALLOC_WITH_KMALLOC;

    DisplayListPlayerSVG(Gfx::IntRect capture_rect, double device_pixel_ratio);
    ~DisplayListPlayerSVG();

    // Binds the resources of a context for the duration of a replay (or nested child-context replay).
    Compositing::RustFFI::FfiRasterPainter begin_painting(PainterResources const&);
    void end_painting();

    // Finalizes and returns the UTF-8 SVG document bytes.
    ErrorOr<ByteBuffer> finish_svg();
    ErrorOr<Core::AnonymousBuffer> finish_svg_buffer();

private:
    struct PainterCallbacks;

    struct StateFrame {
        Gfx::FloatMatrix4x4 ctm { Gfx::FloatMatrix4x4::identity() };
        Gfx::FloatRect device_clip_bounds;
        size_t open_groups { 0 };
        bool masked { false };
        bool writes_mask { false };
        Optional<size_t> opened_group_start_offset;
        size_t opened_group_end_offset { 0 };
        size_t opened_group_buffer_depth { 0 };
    };

    struct BufferedGroup {
        StringBuilder content_buffer;
        StringBuilder mask_buffer;
        bool writing_mask { false };

        bool luminance { false };
    };

    struct GlyphDefKey {
        u64 font_id { 0 };
        u32 scale_bits { 0 };
        u32 glyph_id { 0 };

        bool operator==(GlyphDefKey const&) const = default;
    };

    struct GlyphDefKeyTraits : public Traits<GlyphDefKey> {
        static unsigned hash(GlyphDefKey const& key)
        {
            return pair_int_hash(u64_hash(key.font_id), pair_int_hash(u32_hash(key.scale_bits), u32_hash(key.glyph_id)));
        }
    };

    struct ImageDefKey {
        FlatPtr image_frames { 0 };
        u64 frame_id { 0 };

        bool operator==(ImageDefKey const&) const = default;
    };

    struct ImageDefKeyTraits : public Traits<ImageDefKey> {
        static unsigned hash(ImageDefKey const& key)
        {
            return pair_int_hash(ptr_hash(key.image_frames), u64_hash(key.frame_id));
        }
    };

    struct ImageDef {
        String id;
        int width { 0 };
        int height { 0 };
    };

    PainterResources const& resources() const { return *m_resource_stack.last(); }
    bool check_output_budget(size_t additional_bytes = 0);

    StringBuilder& current_output();
    auto isolate_backdrop(Optional<Color> const&, Gfx::FloatRect const&);
    StateFrame& current_state() { return m_state_stack.last(); }
    StateFrame const& current_state() const { return m_state_stack.last(); }

    String next_id(StringView prefix);
    String intern_def(StringView prefix, StringView tag, StringView body_after_id);
    void append_transform_attr(StringBuilder&, Gfx::FloatMatrix4x4 const& matrix) const;
    void append_current_transform_attr(StringBuilder&) const;
    void append_blend_style_attr(StringBuilder&, Gfx::CompositingAndBlendingOperator) const;
    void append_color_attrs(StringBuilder&, StringView prop, Color) const;

    String define_clip_path_rect(Gfx::FloatRect const&, Gfx::CornerRadii const&, Gfx::FloatMatrix4x4 const&);
    String define_clip_path_data(StringView path_d, Gfx::WindingRule, Gfx::FloatMatrix4x4 const&);
    String define_difference_mask(Function<void(StringBuilder&)> const& emit_cutout);
    String define_difference_mask_rect(Gfx::FloatRect const&, Gfx::CornerRadii const&, Gfx::FloatMatrix4x4 const&);
    String define_difference_mask_path(StringView path_d, Gfx::WindingRule, Gfx::FloatMatrix4x4 const&);
    Optional<String> define_blur_filter_for_radius(float blur_radius);
    Optional<String> define_filter_from_bytes(ReadonlyBytes filter_bytes);
    Optional<String> define_paint_style(Compositing::RustFFI::FfiPaint const&);
    void paint_shape(Compositing::RustFFI::FfiShape const&, Compositing::RustFFI::FfiPaint const&, Compositing::RustFFI::Stroke const*);
    void draw_glyph_run(Compositing::RustFFI::GlyphRunDraw const&, Compositing::RustFFI::FfiPaint const&);
    void bounds_of_glyph_run(Compositing::RustFFI::GlyphRunDraw const&, Gfx::FloatRect&);
    void draw_image(Compositing::RustFFI::FfiImageSource const&, Compositing::RustFFI::ImageDraw const&);
    void draw_raster(ImageDef const&, Gfx::FloatRect const&, Gfx::FloatRect const&);
    void rasterize(Gfx::FloatRect const&, Function<void(Compositing::RustFFI::FfiRasterPainter&)> const&);
    Optional<ImageDef> ensure_image_def(Compositing::ImageFrameResourceId);
    Optional<String> encode_bitmap_data_uri(Gfx::Bitmap const&);
    Optional<String> ensure_glyph_path_def(Gfx::Font const&, float scale, u32 glyph_id);
    void emit_bitmap_image(Gfx::Bitmap const&, Gfx::FloatRect const& dst_rect, Optional<Gfx::FloatRect> const& src_rect, Gfx::CompositingAndBlendingOperator);
    void emit_painting_surface(Gfx::PaintingSurface const&, Gfx::IntRect const& src_rect, Gfx::FloatRect const& dst_rect);
    void push_state_copy();
    void open_tracked_group(Function<void(StringBuilder&)> const& write_open_tag);
    void pop_state_and_close_groups();

    void set_matrix(Gfx::FloatMatrix4x4 const&);
    Gfx::FloatMatrix4x4 canvas_matrix() const;
    Gfx::IntRect device_clip_bounds() const;
    void push_clip(Compositing::ReplayClip const&);
    void push_clip_path(Gfx::PathData const&, u64 path_identity, Gfx::WindingRule);
    void push_clip_path_bytes(ReadonlyBytes, Gfx::WindingRule, Compositing::ClipMode);
    void push_transform(Gfx::AffineTransform const&);
    void push_layer(Compositing::ReplayLayer const&);
    void pop();
    void push_device_space_plane_clip(ReadonlySpan<Gfx::FloatVector3> polygon_vertices);
    void draw_surface(Compositing::RustFFI::SurfaceDraw const&);

    Gfx::IntRect m_capture_rect;
    double m_device_pixel_ratio { 1.0 };

    StringBuilder m_defs;
    StringBuilder m_body;
    u64 m_next_def_id { 1 };
    bool m_exceeded_output_limit { false };

    Vector<PainterResources const*, 4> m_resource_stack;
    Vector<StateFrame, 16> m_state_stack;
    Vector<BufferedGroup, 4> m_buffered_groups;

    HashMap<GlyphDefKey, Optional<String>, GlyphDefKeyTraits> m_glyph_defs;
    HashMap<ImageDefKey, ImageDef, ImageDefKeyTraits> m_image_defs;
    HashMap<String, String> m_dedup_defs;
};

}
