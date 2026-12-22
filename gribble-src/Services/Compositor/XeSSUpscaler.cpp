/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "XeSSUpscaler.h"

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <windows.h>
#include <xess/xess_d3d12.h>

#include <cstring>
#include <cwchar>
#include <optional>
#include <utility>

namespace Compositor {

struct XeSSUpscaler::Impl {
    ~Impl()
    {
        if (context)
            destroy(context);
        if (device)
            device->Release();
        if (module)
            FreeLibrary(module);
    }

    HMODULE module { nullptr };
    ID3D12Device* device { nullptr };
    xess_context_handle_t context { nullptr };
    decltype(&xessGetVersion) version { nullptr };
    decltype(&xessIsOptimalDriver) optimal_driver { nullptr };
    decltype(&xessD3D12CreateContext) create { nullptr };
    decltype(&xessDestroyContext) destroy { nullptr };
    decltype(&xessD3D12Init) init { nullptr };
    decltype(&xessGetOptimalInputResolution) optimal_resolution { nullptr };
    decltype(&xessSetVelocityScale) set_velocity_scale { nullptr };
    decltype(&xessD3D12Execute) execute { nullptr };
    XeSSInputRange range {};
    TemporalUpscalingFrame configuration {};
    std::optional<TemporalUpscalingFrame> previous;
    uint64_t last_frame_number { 0 };
    bool old_driver { false };
};

template<typename Function>
static bool load_export(HMODULE module, Function& function, char const* name)
{
    auto address = GetProcAddress(module, name);
    static_assert(sizeof(address) == sizeof(function));
    // Win32 exports are returned as FARPROC regardless of their signature.
    std::memcpy(&function, &address, sizeof(function));
    return function != nullptr;
}

static bool is_absolute_sdk_path(wchar_t const* path)
{
    if (!path || std::wcslen(path) < 4)
        return false;
    bool has_drive = (path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z');
    return has_drive && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

std::unique_ptr<XeSSUpscaler> XeSSUpscaler::create(ID3D12Device& device, wchar_t const* runtime_path, TemporalUpscalingFrame const& frame, XeSSStatus& status)
{
    if (!frame.is_valid() || frame.pre_exposure != 1) {
        status = { XeSSStatus::InvalidFrame };
        return {};
    }
    if (!is_absolute_sdk_path(runtime_path)) {
        status = { XeSSStatus::InvalidPath };
        return {};
    }

    auto impl = std::make_unique<Impl>();
    impl->module = LoadLibraryExW(runtime_path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!impl->module) {
        status = { XeSSStatus::RuntimeUnavailable, static_cast<int32_t>(GetLastError()) };
        return {};
    }

    if (!load_export(impl->module, impl->version, "xessGetVersion")
        || !load_export(impl->module, impl->optimal_driver, "xessIsOptimalDriver")
        || !load_export(impl->module, impl->create, "xessD3D12CreateContext")
        || !load_export(impl->module, impl->destroy, "xessDestroyContext")
        || !load_export(impl->module, impl->init, "xessD3D12Init")
        || !load_export(impl->module, impl->optimal_resolution, "xessGetOptimalInputResolution")
        || !load_export(impl->module, impl->set_velocity_scale, "xessSetVelocityScale")
        || !load_export(impl->module, impl->execute, "xessD3D12Execute")) {
        status = { XeSSStatus::MissingExport };
        return {};
    }

    xess_version_t version {};
    auto result = impl->version(&version);
    // The pinned SDK ships the 2.0.2 runtime ABI. Major changes can break it.
    if (result != XESS_RESULT_SUCCESS || version.major != 2 || version.patch >= 90) {
        status = { XeSSStatus::IncompatibleRuntime, result };
        return {};
    }

    device.AddRef();
    impl->device = &device;
    xess_context_handle_t context {};
    result = impl->create(&device, &context);
    if (result != XESS_RESULT_SUCCESS || !context) {
        status = { XeSSStatus::SdkFailure, result };
        return {};
    }
    impl->context = context;
    result = impl->optimal_driver(impl->context);
    if (result != XESS_RESULT_SUCCESS && result != XESS_RESULT_WARNING_OLD_DRIVER) {
        status = { XeSSStatus::SdkFailure, result };
        return {};
    }
    impl->old_driver = result == XESS_RESULT_WARNING_OLD_DRIVER;

    xess_d3d12_init_params_t params {};
    params.outputResolution = { frame.output_width, frame.output_height };
    params.qualitySetting = XESS_QUALITY_SETTING_QUALITY;
    params.initFlags = XESS_INIT_FLAG_LDR_INPUT_COLOR;
    if (frame.reversed_depth)
        params.initFlags |= XESS_INIT_FLAG_INVERTED_DEPTH;

    result = impl->init(impl->context, &params);
    if (result != XESS_RESULT_SUCCESS) {
        status = { XeSSStatus::SdkFailure, result };
        return {};
    }

    xess_2d_t optimal {}, minimum {}, maximum {};
    result = impl->optimal_resolution(impl->context, &params.outputResolution, params.qualitySetting, &optimal, &minimum, &maximum);
    if (result != XESS_RESULT_SUCCESS) {
        status = { XeSSStatus::SdkFailure, result };
        return {};
    }

    impl->range = { optimal.x, optimal.y, minimum.x, minimum.y, maximum.x, maximum.y };
    impl->configuration = frame;
    status = { XeSSStatus::Success };
    return std::unique_ptr<XeSSUpscaler>(new XeSSUpscaler(std::move(impl)));
}

XeSSUpscaler::XeSSUpscaler(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

XeSSUpscaler::~XeSSUpscaler() = default;

XeSSInputRange XeSSUpscaler::input_range() const
{
    return m_impl->range;
}

bool XeSSUpscaler::recommends_driver_update() const
{
    return m_impl->old_driver;
}

static bool device_matches(ID3D12DeviceChild& object, ID3D12Device* expected)
{
    ID3D12Device* device {};
    if (FAILED(object.GetDevice(IID_PPV_ARGS(&device))))
        return false;
    bool matches = device == expected;
    device->Release();
    return matches;
}

static bool is_texture(D3D12_RESOURCE_DESC const& desc, uint32_t width, uint32_t height)
{
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
        && desc.Width == width && desc.Height == height
        && desc.DepthOrArraySize == 1 && desc.MipLevels == 1
        && desc.SampleDesc.Count == 1;
}

XeSSStatus XeSSUpscaler::record(ID3D12GraphicsCommandList& list, TemporalUpscalingFrame const& frame, ID3D12Resource& color, ID3D12Resource& depth, ID3D12Resource& motion, ID3D12Resource& output)
{
    auto invalid_frame = [this] {
        reset_history();
        return XeSSStatus { XeSSStatus::InvalidFrame };
    };
    auto const& config = m_impl->configuration;
    auto const& range = m_impl->range;
    if (!frame.is_valid() || frame.document_id != config.document_id || frame.surface_generation != config.surface_generation
        || frame.frame_number <= m_impl->last_frame_number
        || frame.output_width != config.output_width || frame.output_height != config.output_height
        || frame.reversed_depth != config.reversed_depth || frame.pre_exposure != 1
        || frame.render_width < range.minimum_width || frame.render_width > range.maximum_width
        || frame.render_height < range.minimum_height || frame.render_height > range.maximum_height)
        return invalid_frame();

    if (&color == &output || &depth == &output || &motion == &output
        || list.GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT
        || !device_matches(list, m_impl->device) || !device_matches(color, m_impl->device)
        || !device_matches(depth, m_impl->device) || !device_matches(motion, m_impl->device)
        || !device_matches(output, m_impl->device))
        return invalid_frame();

    auto color_desc = color.GetDesc();
    auto depth_desc = depth.GetDesc();
    auto motion_desc = motion.GetDesc();
    auto output_desc = output.GetDesc();
    if (!is_texture(color_desc, frame.render_width, frame.render_height)
        || !is_texture(depth_desc, frame.render_width, frame.render_height)
        || !is_texture(motion_desc, frame.render_width, frame.render_height)
        || !is_texture(output_desc, frame.output_width, frame.output_height)
        || (color_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && color_desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
        || (depth_desc.Format != DXGI_FORMAT_R32_FLOAT && depth_desc.Format != DXGI_FORMAT_R32_TYPELESS)
        || motion_desc.Format != DXGI_FORMAT_R16G16_FLOAT
        || output_desc.Format != color_desc.Format
        || !(output_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS))
        return invalid_frame();

    auto result = m_impl->set_velocity_scale(m_impl->context, frame.motion_vector_scale_x, frame.motion_vector_scale_y);
    if (result != XESS_RESULT_SUCCESS) {
        reset_history();
        return { XeSSStatus::SdkFailure, result };
    }

    xess_d3d12_execute_params_t params {};
    params.pColorTexture = &color;
    params.pDepthTexture = &depth;
    params.pVelocityTexture = &motion;
    params.pOutputTexture = &output;
    params.jitterOffsetX = frame.jitter_x;
    params.jitterOffsetY = frame.jitter_y;
    params.exposureScale = 1;
    params.inputWidth = frame.render_width;
    params.inputHeight = frame.render_height;
    params.resetHistory = !m_impl->previous || !frame.continues(*m_impl->previous);
    result = m_impl->execute(m_impl->context, &list, &params);
    if (result != XESS_RESULT_SUCCESS) {
        reset_history();
        return { XeSSStatus::SdkFailure, result };
    }
    m_impl->previous = frame;
    m_impl->last_frame_number = frame.frame_number;
    return { XeSSStatus::Success };
}

void XeSSUpscaler::reset_history()
{
    m_impl->previous.reset();
}

}
