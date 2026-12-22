/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <Compositor/TemporalUpscaling.h>
#import <Metal/Metal.h>
#import <simd/simd.h>

namespace Compositor {

// One instance per compositor-owned cooperative scene. Inputs are linear
// RGBA16Float, normalized R32Float depth and RG16Float backward motion.
// All textures must be private, tracked and owned by this scene's device.
class MetalFxTemporal {
public:
    MetalFxTemporal() = default;
    ~MetalFxTemporal();
    MetalFxTemporal(MetalFxTemporal const&) = delete;
    MetalFxTemporal& operator=(MetalFxTemporal const&) = delete;

    struct Output {
        id<MTLTexture> scaled { nil };
        id<MTLTexture> intermediate { nil };
    };

    struct Materials {
        id<MTLTexture> diffuse_albedo;  // RGBA16Float
        id<MTLTexture> specular_albedo; // RGBA16Float
        id<MTLTexture> normal;          // RGBA16Float
        id<MTLTexture> roughness;       // R16Float
        simd_float4x4 world_to_view;
        simd_float4x4 view_to_clip;
    };

    // Encode after the scene draws and before UI composition. The caller
    // submits in order, retains outputs until presented and resets on failure.
    Output encode(id<MTLCommandBuffer>, TemporalUpscalingFrame const&, id<MTLTexture> color, id<MTLTexture> depth, id<MTLTexture> motion, bool interpolate, Materials const* = nullptr);
    void reset();

private:
    struct State;
    State* m_state { nullptr };
};

}
