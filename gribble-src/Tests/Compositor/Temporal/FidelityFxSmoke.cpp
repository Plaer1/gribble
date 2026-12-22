/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Device-free ABI tests against AMD's real SDK headers. A recording function
// table checks the descriptor chain, not the rendering of the vendor shaders.
#include "FidelityFx.h"
#include <cassert>
#include <framegeneration/include/ffx_framegeneration.h>
#include <upscalers/include/ffx_upscale.h>

using Compositor::FidelityFx;
using Effect = FidelityFx::Effect;
using Result = FidelityFx::Result;

static int handles[8];
static unsigned dispatches;
static unsigned destroyed;
static bool fail_dispatch;
static bool expected_reset;
static uint64_t version;
static uint64_t frame_id;

static ffxReturnCode_t query(ffxContext* context, ffxQueryDescHeader* header)
{
    if (context) {
        assert(header->type == FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION);
        reinterpret_cast<ffxQueryGetProviderVersion*>(header)->versionId = version;
        return FFX_API_RETURN_OK;
    }
    assert(header->type == FFX_API_QUERY_DESC_TYPE_GET_VERSIONS);
    auto& desc = *reinterpret_cast<ffxQueryDescGetVersions*>(header);
    assert(desc.device == &handles[0]);
    if (!*desc.outputCount) {
        *desc.outputCount = 3;
    } else {
        desc.versionIds[0] = 1;
        desc.versionNames[0] = "2.3.3";
        desc.versionIds[1] = 33;
        desc.versionNames[1] = "3.1.6";
        desc.versionIds[2] = 44;
        desc.versionNames[2] = "4.1.2";
    }
    return FFX_API_RETURN_OK;
}

static ffxReturnCode_t create(ffxContext* context, ffxCreateContextDescHeader* header, ffxAllocationCallbacks const*)
{
    auto* api = header->pNext;
    assert(api->type == (header->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE ? FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION : FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION));
    assert(api->pNext->type == FFX_API_DESC_TYPE_OVERRIDE_VERSION);
    assert(api->pNext->pNext);
    assert(!version || reinterpret_cast<ffxOverrideVersion*>(api->pNext)->versionId == version);
    *context = &handles[0];
    return FFX_API_RETURN_OK;
}

static ffxReturnCode_t destroy(ffxContext* context, ffxAllocationCallbacks const*)
{
    ++destroyed;
    *context = nullptr;
    return FFX_API_RETURN_OK;
}

static ffxReturnCode_t configure(ffxContext*, ffxConfigureDescHeader const* header)
{
    assert(header->type == FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION);
    auto& cfg = *reinterpret_cast<ffxConfigureDescFrameGeneration const*>(header);
    assert(cfg.frameGenerationEnabled && !cfg.swapChain && cfg.flags == FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY);
    frame_id = cfg.frameID;
    return FFX_API_RETURN_OK;
}

static ffxReturnCode_t dispatch(ffxContext*, ffxDispatchDescHeader const* header)
{
    ++dispatches;
    if (fail_dispatch)
        return FFX_API_RETURN_ERROR_RUNTIME_ERROR;
    if (header->type == FFX_API_DISPATCH_DESC_TYPE_UPSCALE) {
        auto& sr = *reinterpret_cast<ffxDispatchDescUpscale const*>(header);
        assert(sr.reset == expected_reset && sr.renderSize.width == 1280 && sr.upscaleSize.width == 1920);
        assert(sr.motionVectorScale.x == 1280 && sr.jitterOffset.y == -.25f && sr.preExposure == 1.f);
    } else if (header->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2) {
        auto& prep = *reinterpret_cast<ffxDispatchDescFrameGenerationPrepareV2 const*>(header);
        assert(prep.frameID == frame_id && prep.reset == expected_reset && prep.cameraForward[2] == -1);
    } else {
        assert(header->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION);
        auto& fg = *reinterpret_cast<ffxDispatchDescFrameGeneration const*>(header);
        assert(fg.numGeneratedFrames == 1 && fg.frameID == frame_id && fg.reset == expected_reset);
        assert(fg.outputs[0].resource == &handles[4] && fg.presentColor.resource == &handles[1]);
    }
    return FFX_API_RETURN_OK;
}

static FfxApiResource texture(int handle, uint32_t format, bool display)
{
    FfxApiResource resource {};
    resource.resource = &handles[handle];
    resource.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    resource.description.format = format;
    resource.description.width = display ? 1920 : 1280;
    resource.description.height = display ? 1080 : 720;
    resource.description.depth = resource.description.mipCount = 1;
    resource.state = handle == 4 ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ;
    if (handle == 4)
        resource.description.usage = FFX_API_RESOURCE_USAGE_UAV;
    return resource;
}

int main()
{
    ffxFunctions api { create, destroy, configure, query, dispatch };
    ffxApiHeader backend { 2, nullptr };
    FidelityFx::Camera camera { {}, { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } };
    assert(!FidelityFx::probe({}, &handles[0], Effect::Upscale).fsr3);
    assert(!FidelityFx::probe(api, nullptr, Effect::Interpolate).fsr4);
    for (auto effect : { Effect::Upscale, Effect::Interpolate }) {
        bool fg = effect == Effect::Interpolate;
        auto providers = FidelityFx::probe(api, &handles[0], effect);
        assert(providers.fsr3 == 33 && providers.fsr4 == 44);
        for (auto id : { providers.fsr3, providers.fsr4 }) {
            Compositor::TemporalUpscalingFrame frame { 1, 1, 1, 1280, 720, 1920, 1080, .25f, -.25f, 1280, 720, 1.f, .1f, 100.f, 16.f, 1.f };
            // Exercise one native-size FG provider and one post-upscale provider.
            bool native = fg && id == providers.fsr4;
            if (native) {
                frame.render_width = frame.output_width;
                frame.render_height = frame.output_height;
                assert(!FidelityFx::create(api, backend, Effect::Upscale, id, frame));
            }
            version = 0;
            assert(!FidelityFx::create(api, backend, effect, id, frame));
            version = id;
            auto context = FidelityFx::create(api, backend, effect, id, frame);
            assert(context);
            auto format = fg ? FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM : FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
            FidelityFx::Inputs inputs { &handles[5], texture(1, format, fg), texture(2, FFX_API_SURFACE_FORMAT_R32_FLOAT, native), texture(3, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, native), texture(4, format, true) };
            dispatches = 0;
            if (fg)
                assert(context->record(frame, inputs) == Result::InvalidFrame);
            inputs.camera = &camera;
            auto aliased = inputs;
            aliased.output.resource = inputs.color.resource;
            assert(context->record(frame, aliased) == Result::InvalidFrame);
            assert(!dispatches);
            expected_reset = true;
            assert(context->record(frame, inputs) == (fg ? Result::HistoryOnly : Result::Recorded));
            assert(context->record(frame, inputs) == Result::InvalidFrame);
            ++frame.frame_number;
            expected_reset = false;
            assert(context->record(frame, inputs) == Result::Recorded);
            frame.frame_number += 2;
            expected_reset = true;
            assert(context->record(frame, inputs) == (fg ? Result::HistoryOnly : Result::Recorded));
            assert(dispatches == (fg ? 6u : 3u));
            ++frame.frame_number;
            ++frame.document_id;
            assert(context->record(frame, inputs) == Result::InvalidFrame);
            --frame.document_id;
            fail_dispatch = true;
            assert(context->record(frame, inputs) == Result::BackendError);
            fail_dispatch = false;
            assert(context->record(frame, inputs) == Result::BackendError);
            assert(dispatches == (fg ? 7u : 4u));
        }
    }
    assert(destroyed == 8);
}
