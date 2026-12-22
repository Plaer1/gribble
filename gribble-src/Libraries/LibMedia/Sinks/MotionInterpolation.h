/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibMediaCodecs/VideoFramePool.h>

namespace Media::MotionInterpolation {

inline bool eligible(VideoFrame const& first, VideoFrame const& second, double refresh_hz)
{
    auto interval = second.timestamp() - first.timestamp();
    // Allow for millisecond timestamp rounding on 23.976 through 30 fps streams.
    if (interval < AK::Duration::from_milliseconds(32) || interval > AK::Duration::from_milliseconds(43)
        || first.duration() < interval - AK::Duration::from_milliseconds(2)
        || first.duration() > interval + AK::Duration::from_milliseconds(2)
        || !(refresh_hz >= 47 && refresh_hz * interval.to_seconds_f64() >= 1.9))
        return false;
    auto valid = [](VideoFrame const& frame) {
        return !frame.surface() && !frame.alpha_type().has_value() && frame.bit_depth() == 8
            && frame.subsampling() == Subsampling::yuv420()
            && !frame.color_metadata().mastering_display_color_volume.has_value()
            && !frame.color_metadata().content_light_level_information.has_value()
            && !frame.color_metadata().maximum_scene_luminance.has_value()
            && frame.cicp().transfer_characteristics() != TransferCharacteristics::SMPTE2084
            && frame.cicp().transfer_characteristics() != TransferCharacteristics::HLG;
    };
    return first.size() == second.size() && first.width() >= 32 && first.height() >= 32
        && first.width() % 2 == 0 && first.height() % 2 == 0
        && static_cast<u64>(first.width()) * first.height() <= 1920 * 1080
        && first.color_metadata() == second.color_metadata() && valid(first) && valid(second);
}

// Search both originals at equal offsets from an output block, so moving
// detail meets at the midpoint. Penalize displacement in ambiguous regions.
// All coordinates below are bounded by the validated, even YUV420 dimensions.
inline bool render(Gfx::YUVData const& a, Gfx::YUVData const& b, Gfx::YUVData& output)
{
    if (a.size() != b.size() || a.size() != output.size() || a.bit_depth() != 8 || b.bit_depth() != 8 || output.bit_depth() != 8
        || a.subsampling() != Subsampling::yuv420() || b.subsampling() != a.subsampling() || output.subsampling() != a.subsampling())
        return false;
    auto width = a.size().width();
    auto height = a.size().height();
    if (width < 32 || height < 32 || width % 2 || height % 2 || static_cast<i64>(width) * height > 1920 * 1080)
        return false;
    auto const* left = a.y_data().data();
    auto const* right = b.y_data().data();
    constexpr int block = 16;
    int residual = 0;
    int total_samples = 0;
    bool changed = false;
    for (int y = 0; y < height; y += block) {
        int rows = min(block, height - y);
        for (int x = 0; x < width; x += block) {
            int columns = min(block, width - x);
            auto error = [&](int dx, int dy) {
                int delta = dx + dy * width;
                int sum = 0;
                for (int row = y + 1; row < y + rows; row += 4) {
                    for (int column = x + 1; column < x + columns; column += 4) {
                        int i = row * width + column;
                        sum += abs(left[i - delta] - right[i + delta]);
                    }
                }
                return sum + abs(dx) + abs(dy);
            };
            int best = error(0, 0);
            int dx = 0;
            int dy = 0;
            if (best > 16) {
                int range_x = min(4, min(x, width - x - columns));
                int range_y = min(4, min(y, height - y - rows));
                for (int j = -range_y; j <= range_y; j += 2) {
                    for (int i = -range_x; i <= range_x; i += 2) {
                        int score = error(i, j);
                        if (score < best) {
                            dx = i;
                            dy = j;
                            best = score;
                        }
                    }
                }
            }
            // Hold the original in disocclusions. Drop the entire midpoint
            // if the best matches still disagree across most of the picture.
            int samples = ((columns + 3) / 4) * ((rows + 3) / 4);
            residual += best;
            total_samples += samples;
            if (residual > width * height * 2)
                return false;
            bool hold = best > 24 * samples;
            changed |= !hold && (dx || dy || best);
            auto copy_plane = [&](ReadonlyBytes first, ReadonlyBytes second, Bytes target, int scale) {
                int stride = width / scale;
                int displacement = dx / scale + dy / scale * stride;
                for (int row = y / scale; row < (y + rows) / scale; ++row) {
                    auto offset = row * stride + x / scale;
                    auto* dst = target.data() + offset;
                    if (hold) {
                        __builtin_memcpy(dst, first.data() + offset, columns / scale);
                        continue;
                    }
                    auto* from = first.data() + offset - displacement;
                    auto* to = second.data() + offset + displacement;
                    for (int i = 0; i < columns / scale; ++i)
                        dst[i] = static_cast<u8>((from[i] + to[i] + 1) / 2);
                }
            };
            copy_plane(a.y_data(), b.y_data(), output.y_data(), 1);
            copy_plane(a.u_data(), b.u_data(), output.u_data(), 2);
            copy_plane(a.v_data(), b.v_data(), output.v_data(), 2);
        }
    }
    return changed && residual <= 24 * total_samples;
}

inline RefPtr<VideoFrame> midpoint(VideoFramePool& pool, VideoFrame const& first, VideoFrame const& second)
{
    auto a = first.yuv_data();
    auto b = second.yuv_data();
    if (!a.has_value() || !b.has_value())
        return {};
    auto layout = frame_plane_layout(a->size(), 8, first.subsampling());
    if (layout.is_error())
        return {};
    auto slot = pool.try_acquire(layout.value().total_byte_count);
    if (!slot.has_value())
        return {};
    auto output = yuv_data_in_slot(slot->bytes, a->size(), 8, first.subsampling(), first.cicp());
    if (output.is_error() || !render(*a, *b, output.value()))
        return {};
    auto half = (second.timestamp() - first.timestamp()).scaled_by(1, 2);
    return make_ref_counted<VideoFrame>(first.timestamp() + half, half, first.size(), 8, first.subsampling(), first.color_metadata(), move(slot->storage), Optional<Gfx::AlphaType> {});
}

}
