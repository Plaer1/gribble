/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "TemporalUpscaling.h"
#include <api/include/ffx_api_loader.h>
#include <api/include/ffx_api_types.h>
#include <array>
#include <memory>

namespace Compositor {

// Optional FidelityFX SDK 2.4 adapter. Only for trusted, opaque, HUD-free
// surfaces. The owner supplies an already verified loader and backend,
// maintains resource ownership, barriers and fences, and presents the output.
// Never pass browser chrome or an untrusted handle from a web page.
class FidelityFx final {
public:
    enum class Effect {
        Upscale,
        Interpolate,
    };
    enum class Result {
        Recorded,
        HistoryOnly,
        InvalidFrame,
        BackendError,
    };

    struct Camera {
        std::array<float, 3> position;
        std::array<float, 3> up;
        std::array<float, 3> right;
        std::array<float, 3> forward;
    };

    struct Inputs {
        void* command_list;
        FfxApiResource color; // Linear RGBA16F for SR, display-size SDR RGBA8 for FG.
        FfxApiResource depth;
        FfxApiResource motion;
        FfxApiResource output;
        Camera const* camera { nullptr }; // Required for PrepareV2.
    };

    // Enumerate once per active device, never load a DLL or create a device
    // while opening a menu. Query device is ID3D12Device* or VkDeviceContext*.
    struct Providers {
        uint64_t fsr3 {};
        uint64_t fsr4 {};
    };
    static Providers probe(ffxFunctions const&, void* query_device, Effect);
    // Use only an ID returned for this device and effect. The backend must be
    // the corresponding ffxCreateBackendDX12Desc or ffxCreateBackendVKDesc.
    static std::unique_ptr<FidelityFx> create(ffxFunctions const&, ffxCreateContextDescHeader& backend, Effect, uint64_t provider, TemporalUpscalingFrame const&);
    ~FidelityFx();
    FidelityFx(FidelityFx const&) = delete;
    FidelityFx& operator=(FidelityFx const&) = delete;

    // Serialize submissions. Drain outstanding work before destruction.
    // On BackendError discard the command list and retire this context.
    Result record(TemporalUpscalingFrame const&, Inputs const&);

private:
    FidelityFx(ffxFunctions const&, Effect, TemporalUpscalingFrame const&);

    ffxFunctions m_api;
    ffxContext m_context {};
    Effect m_effect;
    TemporalUpscalingFrame m_previous;
    bool m_failed {};
};

}
