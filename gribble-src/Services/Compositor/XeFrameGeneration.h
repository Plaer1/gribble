/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "TemporalUpscaling.h"
#include <array>
#include <memory>

struct ID3D12CommandQueue;
struct ID3D12Resource;
struct IDXGIFactory2;
struct IDXGISwapChain3;
struct HWND__;

namespace Compositor {

struct XeFrameInputs {
    TemporalUpscalingFrame frame;
    // Row-major, unjittered camera transforms from the same draw as depth and motion.
    std::array<float, 16> view;
    std::array<float, 16> projection;

    bool matches(TemporalUpscalingFrame const& previous) const
    {
        auto valid_transform = [](auto const& matrix) {
            bool nonzero = false;
            for (auto v : matrix) {
                if (!std::isfinite(v))
                    return false;
                nonzero = nonzero || v != 0;
            }
            return nonzero;
        };
        return frame.is_valid(true) && frame.document_id == previous.document_id
            && frame.surface_generation == previous.surface_generation && frame.frame_number > previous.frame_number
            && frame.output_width == previous.output_width && frame.output_height == previous.output_height
            && frame.reversed_depth == previous.reversed_depth && valid_transform(view) && valid_transform(projection);
    }
};

// One dedicated, UI-free, windowed D3D12 presentation surface. Never wrap
// the browser swap chain. Creation is expensive and must not run in a menu probe.
class XeFrameGeneration final {
public:
    // Load Intel's DLLs from trusted application and system directories. The
    // multiplier includes the real frame (2 means one interpolated frame).
    static std::unique_ptr<XeFrameGeneration> create(HWND__*, IDXGIFactory2&, ID3D12CommandQueue&, TemporalUpscalingFrame const&, uint32_t multiplier);
    // Drain the queue and release all back-buffer references before destruction.
    ~XeFrameGeneration();

    // Call in order on the presentation thread. On any failure retire this
    // context. XeLL must sleep before input sampling, then track actual work.
    bool begin_simulation();
    IDXGISwapChain3* begin_rendering(); // Borrowed. Render only the scene to this proxy.
    struct Receipt {
        uint32_t frames_presented {};
        int32_t interpolation_result {};
        bool enabled {};
    };
    // Enqueue scene work first. Supply low-resolution R32_FLOAT depth and
    // RG16_FLOAT motion in NON_PIXEL_SHADER_RESOURCE until the next present.
    // Use the receipt, not the requested multiplier, for presentation stats.
    bool present(XeFrameInputs const&, ID3D12Resource& depth, ID3D12Resource& motion, Receipt&);

private:
    struct Impl;
    explicit XeFrameGeneration(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> m_impl;
};

}
