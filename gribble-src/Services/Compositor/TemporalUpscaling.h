/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <cmath>
#include <cstdint>

namespace Compositor {

// Only compositor-owned producers may construct a submission. The receiver
// binds these IDs to its native resource ownership before calling a backend.
struct TemporalUpscalingFrame {
    uint64_t document_id;
    uint64_t surface_generation;
    uint64_t frame_number;
    uint32_t render_width;
    uint32_t render_height;
    uint32_t output_width;
    uint32_t output_height;
    // Pixel-space subpixel projection offset at render resolution.
    float jitter_x;
    float jitter_y;
    // Converts non-jittered (previous - current) vectors to render pixels.
    float motion_vector_scale_x;
    float motion_vector_scale_y;
    float vertical_fov_radians;
    float near_plane;
    float far_plane;
    float delta_ms;
    float pre_exposure;
    bool reversed_depth { false };
    bool reset { false };

    bool is_valid(bool allow_native_resolution = false) const
    {
        constexpr uint64_t pixel_budget = 8'294'400;
        auto within_budget = [](uint32_t width, uint32_t height) {
            return width && height && uint64_t { width } * height <= pixel_budget;
        };
        auto valid_motion_scale = [](float scale, uint32_t extent) {
            return std::isfinite(scale) && std::abs(scale) > 0 && std::abs(scale) <= static_cast<float>(extent) * 2;
        };
        return document_id && surface_generation && frame_number
            && within_budget(render_width, render_height) && within_budget(output_width, output_height)
            && output_width >= render_width && output_height >= render_height
            && (allow_native_resolution || output_width != render_width || output_height != render_height)
            && std::isfinite(jitter_x) && std::abs(jitter_x) <= .5f
            && std::isfinite(jitter_y) && std::abs(jitter_y) <= .5f
            && valid_motion_scale(motion_vector_scale_x, render_width)
            && valid_motion_scale(motion_vector_scale_y, render_height)
            && std::isfinite(vertical_fov_radians) && vertical_fov_radians > 0 && vertical_fov_radians < 3.14159265f
            && std::isfinite(near_plane) && std::isfinite(far_plane)
            && near_plane > 0 && far_plane > near_plane
            && std::isfinite(delta_ms) && delta_ms > 0 && delta_ms <= 250
            && std::isfinite(pre_exposure) && pre_exposure > 0;
    }

    bool continues(TemporalUpscalingFrame const& previous) const
    {
        return !reset && document_id == previous.document_id && surface_generation == previous.surface_generation
            && frame_number > previous.frame_number && frame_number - previous.frame_number == 1
            && render_width == previous.render_width && render_height == previous.render_height
            && output_width == previous.output_width && output_height == previous.output_height
            && reversed_depth == previous.reversed_depth;
    }
};

}
