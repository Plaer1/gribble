/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/DlssUpscaler.h>

#ifdef USE_NGX_D3D12

#    include <Compositor/DlssNgxUtils.h>
#    include <nvsdk_ngx_helpers_d3d.h>

namespace Compositor {

DlssResult DlssDirect3DDevice::initialize(DlssRuntimeConfig const& config, IDXGIAdapter1* adapter, ID3D12Device* device)
{
    if (m_device || !valid_dlss_config(config) || !adapter || !device)
        return { DlssStatus::InvalidInput };
    DXGI_ADAPTER_DESC1 description {};
    if (FAILED(adapter->GetDesc1(&description)))
        return { DlssStatus::InvalidInput };
    constexpr uint32_t nvidia_vendor_id = 0x10DE;
    if (description.VendorId != nvidia_vendor_id || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
        return { DlssStatus::UnsupportedAdapter };
    auto luid = device->GetAdapterLuid();
    if (luid.LowPart != description.AdapterLuid.LowPart || luid.HighPart != description.AdapterLuid.HighPart)
        return { DlssStatus::InvalidInput };

    auto common = dlss_common_info(config);
    auto discovery = dlss_discovery_info(config, common);
    NVSDK_NGX_FeatureRequirement requirements {};
    auto result = dlss_result(NVSDK_NGX_D3D12_GetFeatureRequirements(adapter, &discovery, &requirements), DlssStatus::RuntimeUnavailable);
    if (!result)
        return result;
    if (requirements.FeatureSupported != 0)
        return { DlssStatus::UnsupportedAdapter, static_cast<uint32_t>(requirements.FeatureSupported) };

    result = dlss_result(NVSDK_NGX_D3D12_Init_with_ProjectID(config.project_id, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "Gribble", config.data_directory,
        device, &common), DlssStatus::RuntimeUnavailable);
    if (!result)
        return result;

    m_device = device;
    m_device->AddRef();
    result = dlss_result(NVSDK_NGX_D3D12_GetCapabilityParameters(&m_capabilities), DlssStatus::RuntimeUnavailable);
    if (result)
        result = dlss_check_capabilities(m_capabilities);
    m_available = static_cast<bool>(result);
    return result;
}

DlssDirect3DDevice::~DlssDirect3DDevice()
{
    if (m_capabilities)
        NVSDK_NGX_D3D12_DestroyParameters(m_capabilities);
    if (m_device) {
        NVSDK_NGX_D3D12_Shutdown1(m_device);
        m_device->Release();
    }
}

DlssResult DlssDirect3DDevice::render_sizes(uint32_t width, uint32_t height, DlssQuality quality, DlssRenderSizes& sizes) const
{
    if (!m_available)
        return { DlssStatus::RuntimeUnavailable };
    return dlss_query_sizes(m_capabilities, width, height, quality, sizes);
}

DlssDirect3DFeature::~DlssDirect3DFeature()
{
    if (m_handle)
        NVSDK_NGX_D3D12_ReleaseFeature(m_handle);
    if (m_parameters)
        NVSDK_NGX_D3D12_DestroyParameters(m_parameters);
}

DlssResult DlssDirect3DFeature::record_create(ID3D12GraphicsCommandList* commands, TemporalUpscalingFrame const& frame, DlssQuality quality)
{
    if (!commands || !frame.is_valid() || m_handle || m_parameters)
        return { DlssStatus::InvalidInput };
    DlssRenderSizes sizes {};
    if (auto result = m_device.render_sizes(frame.output_width, frame.output_height, quality, sizes); !result)
        return result;
    if (!dlss_can_render(frame, sizes))
        return { DlssStatus::UnsupportedRenderSize };

    auto result = dlss_result(NVSDK_NGX_D3D12_AllocateParameters(&m_parameters));
    if (!result)
        return result;
    auto create = dlss_create_params(frame, quality);
    result = dlss_result(NGX_D3D12_CREATE_DLSS_EXT(commands, 1, 1, &m_handle, m_parameters, &create));
    if (result)
        set_created(frame);
    return result;
}

static bool texture_matches(ID3D12Resource* resource, uint32_t width, uint32_t height, bool write = false)
{
    if (!resource)
        return false;
    auto description = resource->GetDesc();
    return description.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
        && description.Width == width && description.Height == height
        && description.DepthOrArraySize == 1 && description.MipLevels == 1 && description.SampleDesc.Count == 1
        && (!write || (description.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
}

DlssResult DlssDirect3DFeature::record_evaluate(ID3D12GraphicsCommandList* commands, TemporalUpscalingFrame const& frame, DlssDirect3DFrame const& resources)
{
    if (!commands || !frame.is_valid())
        return { DlssStatus::InvalidInput };
    if (!feature_matches(frame))
        return { DlssStatus::RecreateFeature };
    if (!texture_matches(resources.color, frame.render_width, frame.render_height)
        || !texture_matches(resources.depth, frame.render_width, frame.render_height)
        || !texture_matches(resources.motion_vectors, frame.render_width, frame.render_height)
        || !texture_matches(resources.output, frame.output_width, frame.output_height, true)
        || resources.output == resources.color
        || resources.output == resources.depth
        || resources.output == resources.motion_vectors
        || frame.frame_number <= m_last_submitted_frame_number) {
        reset_history();
        return { DlssStatus::InvalidInput };
    }

    NVSDK_NGX_D3D12_DLSS_Eval_Params evaluate {};
    evaluate.Feature.pInColor = resources.color;
    evaluate.Feature.pInOutput = resources.output;
    evaluate.pInDepth = resources.depth;
    evaluate.pInMotionVectors = resources.motion_vectors;
    fill_dlss_evaluation(evaluate, frame, reset_required(frame));
    auto result = dlss_result(NGX_D3D12_EVALUATE_DLSS_EXT(commands, m_handle, m_parameters, &evaluate));
    record_evaluation(frame, result);
    return result;
}

}
#endif
