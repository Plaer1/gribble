/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "XeFrameGeneration.h"

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <windows.h>
#include <wrl/client.h>
#include <xell/xell_d3d12.h>
#include <xess_fg/xefg_swapchain_d3d12.h>

#include <cstring>
#include <utility>

namespace Compositor {

using Microsoft::WRL::ComPtr;

struct IntelModule {
    HMODULE handle {};
    ~IntelModule()
    {
        if (handle)
            FreeLibrary(handle);
    }

    template<typename F>
    bool resolve(F& fn, char const* name) const
    {
        if (!handle)
            return false;
        auto address = GetProcAddress(handle, name);
        static_assert(sizeof(fn) == sizeof(address));
        std::memcpy(&fn, &address, sizeof(fn));
        return fn != nullptr;
    }
};

#define XELL_FUNCTIONS(F)     \
    F(xellGetVersion)         \
    F(xellD3D12CreateContext) \
    F(xellDestroyContext)     \
    F(xellSetSleepMode)       \
    F(xellSleep)              \
    F(xellAddMarkerData)

#define XEFG_FUNCTIONS(F)                      \
    F(xefgSwapChainGetVersion)                 \
    F(xefgSwapChainD3D12CreateContext)         \
    F(xefgSwapChainDestroy)                    \
    F(xefgSwapChainSetLatencyReduction)        \
    F(xefgSwapChainGetProperties)              \
    F(xefgSwapChainD3D12InitFromSwapChainDesc) \
    F(xefgSwapChainD3D12GetSwapChainPtr)       \
    F(xefgSwapChainSetEnabled)                 \
    F(xefgSwapChainD3D12TagFrameResource)      \
    F(xefgSwapChainTagFrameConstants)          \
    F(xefgSwapChainSetPresentId)               \
    F(xefgSwapChainGetLastPresentStatus)

struct XeFrameGeneration::Impl {
    static constexpr DWORD search = LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
    IntelModule ll_library { LoadLibraryExW(L"libxell.dll", nullptr, search) };
    IntelModule fg_library { LoadLibraryExW(L"libxess_fg.dll", nullptr, search) };
#define DECLARE_FN(name) decltype(&::name) name {};
    XELL_FUNCTIONS(DECLARE_FN)
    XEFG_FUNCTIONS(DECLARE_FN)
#undef DECLARE_FN

    ComPtr<ID3D12Device> device;
    ComPtr<IDXGISwapChain3> proxy;
    xell_context_handle_t ll {};
    xefg_swapchain_handle_t fg {};
    TemporalUpscalingFrame previous {};
    enum class Phase { Idle,
        Simulation,
        Render,
        Failed } phase { Phase::Idle };
    uint32_t id { 0 };

    ~Impl()
    {
        proxy.Reset();
        if (fg)
            xefgSwapChainDestroy(fg);
        if (ll)
            xellDestroyContext(ll);
    }

    bool load()
    {
#define LOAD_LL(name) ll_library.resolve(name, #name) &&
#define LOAD_FG(name) fg_library.resolve(name, #name) &&
        xell_version_t latency {};
        xefg_swapchain_version_t generation {};
        return XELL_FUNCTIONS(LOAD_LL) XEFG_FUNCTIONS(LOAD_FG)
                   xellGetVersion(&latency)
            == XELL_RESULT_SUCCESS
            && latency.major == 1 && latency.minor >= 3
            && xefgSwapChainGetVersion(&generation) == XEFG_SWAPCHAIN_RESULT_SUCCESS && generation.major == 1 && generation.minor >= 3;
#undef LOAD_LL
#undef LOAD_FG
#undef XELL_FUNCTIONS
#undef XEFG_FUNCTIONS
    }

    bool marker(xell_latency_marker_type_t type) const
    {
        return xellAddMarkerData(ll, id, type) == XELL_RESULT_SUCCESS;
    }

    bool tag(ID3D12Resource& resource, xefg_swapchain_resource_type_t type, DXGI_FORMAT format, TemporalUpscalingFrame const& frame)
    {
        auto desc = resource.GetDesc();
        ComPtr<ID3D12Device> owner;
        if (FAILED(resource.GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device.Get()
            || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Format != format
            || desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1 || desc.MipLevels != 1
            || desc.Width != frame.render_width || desc.Height != frame.render_height
            || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
            return false;
        xefg_swapchain_d3d12_resource_data_t data {};
        data.type = type;
        data.pResource = &resource;
        data.resourceSize = { frame.render_width, frame.render_height };
        data.validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;
        data.incomingState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        return xefgSwapChainD3D12TagFrameResource(fg, nullptr, id, &data) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
    }
};

XeFrameGeneration::XeFrameGeneration(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

XeFrameGeneration::~XeFrameGeneration() = default;

std::unique_ptr<XeFrameGeneration> XeFrameGeneration::create(HWND__* window, IDXGIFactory2& factory, ID3D12CommandQueue& queue, TemporalUpscalingFrame const& frame, uint32_t multiplier)
{
    DWORD owner = 0;
    if (!window || !GetWindowThreadProcessId(window, &owner) || owner != GetCurrentProcessId()
        || !frame.is_valid(true) || multiplier < 2 || queue.GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return {};

    auto impl = std::make_unique<Impl>();
    auto& api = *impl;
    xell_sleep_params_t sleep {};
    sleep.bLowLatencyMode = 1;
    xefg_swapchain_properties_t props {};
    if (!api.load() || FAILED(queue.GetDevice(IID_PPV_ARGS(&api.device)))
        || api.xellD3D12CreateContext(api.device.Get(), &api.ll) != XELL_RESULT_SUCCESS
        || api.xellSetSleepMode(api.ll, &sleep) != XELL_RESULT_SUCCESS
        || api.xefgSwapChainD3D12CreateContext(api.device.Get(), &api.fg) != XEFG_SWAPCHAIN_RESULT_SUCCESS
        || api.xefgSwapChainSetLatencyReduction(api.fg, api.ll) != XEFG_SWAPCHAIN_RESULT_SUCCESS
        || api.xefgSwapChainGetProperties(api.fg, &props) != XEFG_SWAPCHAIN_RESULT_SUCCESS
        || multiplier - 1 > props.maxSupportedInterpolations)
        return {};

    DXGI_SWAP_CHAIN_DESC1 desc {};
    desc.Width = frame.output_width;
    desc.Height = frame.output_height;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    xefg_swapchain_d3d12_init_params_t params {};
    params.initFlags = frame.reversed_depth ? XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH : XEFG_SWAPCHAIN_INIT_FLAG_NONE;
    params.maxInterpolatedFrames = multiplier - 1;
    params.uiMode = XEFG_SWAPCHAIN_UI_MODE_NONE;
    if (api.xefgSwapChainD3D12InitFromSwapChainDesc(api.fg, window, &desc, nullptr, &queue, &factory, &params) != XEFG_SWAPCHAIN_RESULT_SUCCESS
        || api.xefgSwapChainD3D12GetSwapChainPtr(api.fg, IID_PPV_ARGS(&api.proxy)) != XEFG_SWAPCHAIN_RESULT_SUCCESS
        || api.xefgSwapChainSetEnabled(api.fg, true) != XEFG_SWAPCHAIN_RESULT_SUCCESS)
        return {};
    api.previous = frame;
    api.previous.frame_number = 0;
    return std::unique_ptr<XeFrameGeneration>(new XeFrameGeneration(std::move(impl)));
}

bool XeFrameGeneration::begin_simulation()
{
    auto& api = *m_impl;
    if (std::exchange(api.phase, Impl::Phase::Failed) != Impl::Phase::Idle || api.id == UINT32_MAX
        || api.xellSleep(api.ll, ++api.id) != XELL_RESULT_SUCCESS || !api.marker(XELL_SIMULATION_START))
        return false;
    api.phase = Impl::Phase::Simulation;
    return true;
}

IDXGISwapChain3* XeFrameGeneration::begin_rendering()
{
    auto& api = *m_impl;
    if (std::exchange(api.phase, Impl::Phase::Failed) != Impl::Phase::Simulation
        || !api.marker(XELL_SIMULATION_END) || !api.marker(XELL_RENDERSUBMIT_START))
        return nullptr;
    api.phase = Impl::Phase::Render;
    return api.proxy.Get();
}

bool XeFrameGeneration::present(XeFrameInputs const& inputs, ID3D12Resource& depth, ID3D12Resource& motion, Receipt& receipt)
{
    receipt = {};
    auto& api = *m_impl;
    auto const& frame = inputs.frame;
    if (std::exchange(api.phase, Impl::Phase::Failed) != Impl::Phase::Render || !api.marker(XELL_RENDERSUBMIT_END)
        || !inputs.matches(api.previous)
        || !api.tag(depth, XEFG_SWAPCHAIN_RES_DEPTH, DXGI_FORMAT_R32_FLOAT, frame)
        || !api.tag(motion, XEFG_SWAPCHAIN_RES_MOTION_VECTOR, DXGI_FORMAT_R16G16_FLOAT, frame))
        return false;

    xefg_swapchain_frame_constant_data_t data {};
    std::memcpy(data.viewMatrix, inputs.view.data(), sizeof(data.viewMatrix));
    std::memcpy(data.projectionMatrix, inputs.projection.data(), sizeof(data.projectionMatrix));
    data.jitterOffsetX = frame.jitter_x;
    data.jitterOffsetY = frame.jitter_y;
    data.motionVectorScaleX = frame.motion_vector_scale_x;
    data.motionVectorScaleY = frame.motion_vector_scale_y;
    data.frameRenderTime = frame.delta_ms;
    data.resetHistory = api.id == 1 || !frame.continues(api.previous);
    if (api.xefgSwapChainTagFrameConstants(api.fg, api.id, &data) != XEFG_SWAPCHAIN_RESULT_SUCCESS
        || !api.marker(XELL_PRESENT_START) || api.xefgSwapChainSetPresentId(api.fg, api.id) != XEFG_SWAPCHAIN_RESULT_SUCCESS)
        return false;

    auto result = api.proxy->Present(1, 0);
    if (!api.marker(XELL_PRESENT_END) || result != S_OK)
        return false;
    xefg_swapchain_present_status_t status {};
    auto query = api.xefgSwapChainGetLastPresentStatus(api.fg, &status);
    if (query == XEFG_SWAPCHAIN_RESULT_SUCCESS)
        receipt = { status.framesPresented, status.frameGenResult, status.isFrameGenEnabled != 0 };
    else
        receipt.interpolation_result = query;
    api.previous = frame;
    api.phase = Impl::Phase::Idle;
    return true;
}

}
