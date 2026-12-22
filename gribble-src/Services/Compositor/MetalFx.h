/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

class SkCanvas;
class SkImage;
class SkPaint;
struct SkISize;
struct SkRect;

namespace Gfx {

class SkiaBackendContext;

}

namespace Compositor {

struct MetalFxCapabilities {
    bool spatial { false };
    bool temporal { false };
    bool interpolation { false };
    bool denoising { false };
};

MetalFxCapabilities metal_fx_capabilities(Gfx::SkiaBackendContext&);

class MetalFxSpatial {
public:
    MetalFxSpatial() = default;
    ~MetalFxSpatial();
    MetalFxSpatial(MetalFxSpatial const&) = delete;
    MetalFxSpatial& operator=(MetalFxSpatial const&) = delete;

    bool draw(Gfx::SkiaBackendContext&, SkCanvas&, SkImage const&, SkRect source, SkRect destination, SkISize output, SkPaint const&);
    void reset();

private:
    struct State;
    State* m_state { nullptr };
};

}
