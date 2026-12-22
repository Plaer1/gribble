/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/RtxVideoUpscalerDirect3D.h>

namespace Compositor {

using Microsoft::WRL::ComPtr;

static constexpr DXGI_FORMAT INPUT_FORMAT = DXGI_FORMAT_NV12;
static constexpr DXGI_FORMAT OUTPUT_FORMAT = DXGI_FORMAT_R8G8B8A8_UNORM;
static constexpr DXGI_COLOR_SPACE_TYPE OUTPUT_SPACE = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

bool RtxVideoUpscalerDirect3D::initialize(IDXGIAdapter1& adapter, ID3D12Device& device)
{
    DXGI_ADAPTER_DESC1 description {};
    if (FAILED(adapter.GetDesc1(&description)) || description.VendorId != 0x10de || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
        return false;

    ComPtr<ID3D11Device> d3d11_device;
    ComPtr<ID3D11DeviceContext> d3d11_context;
    if (FAILED(D3D11CreateDevice(&adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &d3d11_device, nullptr, &d3d11_context))
        || FAILED(d3d11_device.As(&m_d3d11_device))
        || FAILED(d3d11_device.As(&m_video_device))
        || FAILED(d3d11_context.As(&m_d3d11_context))
        || FAILED(d3d11_context.As(&m_video_context))
        || FAILED(device.CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_d3d12_fence))))
        return false;

    HANDLE fence_handle {};
    if (FAILED(device.CreateSharedHandle(m_d3d12_fence.Get(), nullptr, GENERIC_ALL, nullptr, &fence_handle)))
        return false;
    auto result = m_d3d11_device->OpenSharedFence(fence_handle, IID_PPV_ARGS(&m_d3d11_fence));
    CloseHandle(fence_handle);
    if (FAILED(result))
        return false;

    m_d3d12_device = &device;
    return true;
}

bool RtxVideoUpscalerDirect3D::configure(UINT source_width, UINT source_height, UINT output_width, UINT output_height, bool full_range)
{
    if (m_source_width == source_width && m_source_height == source_height && m_output_width == output_width && m_output_height == output_height && m_full_range == full_range)
        return m_processor != nullptr;

    // Also remember rejected configurations. New sizes can be probed independently.
    m_source_width = source_width;
    m_source_height = source_height;
    m_output_width = output_width;
    m_output_height = output_height;
    m_full_range = full_range;
    m_processor.Reset();
    m_enumerator.Reset();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content {};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = { 60, 1 };
    content.OutputFrameRate = content.InputFrameRate;
    content.InputWidth = source_width;
    content.InputHeight = source_height;
    content.OutputWidth = output_width;
    content.OutputHeight = output_height;
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(m_video_device->CreateVideoProcessorEnumerator(&content, &m_enumerator)))
        return false;

    auto input_space = full_range ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    ComPtr<ID3D11VideoProcessorEnumerator1> enumerator;
    BOOL conversion_supported = FALSE;
    if (FAILED(m_enumerator.As(&enumerator))
        || FAILED(enumerator->CheckVideoProcessorFormatConversion(INPUT_FORMAT, input_space, OUTPUT_FORMAT, OUTPUT_SPACE, &conversion_supported))
        || !conversion_supported)
        return false;

    ComPtr<ID3D11VideoProcessor> processor;
    if (FAILED(m_video_device->CreateVideoProcessor(m_enumerator.Get(), 0, &processor)))
        return false;

    // NVIDIA's driver-side video processor extension uses this GUID and V1 request.
    // Reference: Chromium ui/gl/swap_chain_presenter.cc, ToggleNvidiaVpSuperResolution.
    constexpr GUID nvidia_video_processing { 0xd43ce1b3, 0x1f4b, 0x48ac, { 0xba, 0xee, 0xc3, 0xc2, 0x53, 0x75, 0xe6, 0xf7 } };
    struct SuperResolutionRequest {
        UINT version;
        UINT method;
        UINT enable;
    };
    SuperResolutionRequest enable { 1, 2, 1 };
    if (FAILED(m_video_context->VideoProcessorSetStreamExtension(processor.Get(), 0, &nvidia_video_processing, sizeof(enable), &enable)))
        return false;

    RECT input_rect { 0, 0, static_cast<LONG>(source_width), static_cast<LONG>(source_height) };
    RECT output_rect { 0, 0, static_cast<LONG>(output_width), static_cast<LONG>(output_height) };
    m_video_context->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &input_rect);
    m_video_context->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &output_rect);
    m_video_context->VideoProcessorSetOutputTargetRect(processor.Get(), TRUE, &output_rect);
    m_video_context->VideoProcessorSetStreamColorSpace1(processor.Get(), 0, input_space);
    m_video_context->VideoProcessorSetOutputColorSpace1(processor.Get(), OUTPUT_SPACE);
    m_video_context->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);

    m_processor = processor;
    return true;
}

ComPtr<ID3D12Resource> RtxVideoUpscalerDirect3D::upscale(ID3D12CommandQueue& queue, HANDLE source, UINT source_width, UINT source_height, UINT output_width, UINT output_height, bool full_range)
{
    if (!m_d3d12_device || !configure(source_width, source_height, output_width, output_height, full_range))
        return nullptr;

    ComPtr<ID3D11Texture2D> input_texture;
    if (FAILED(m_d3d11_device->OpenSharedResource1(source, IID_PPV_ARGS(&input_texture))))
        return nullptr;

    D3D11_TEXTURE2D_DESC input_description {};
    input_texture->GetDesc(&input_description);
    if (input_description.Format != INPUT_FORMAT || input_description.Width != source_width || input_description.Height != source_height
        || input_description.ArraySize != 1 || input_description.SampleDesc.Count != 1
        || (input_description.MiscFlags & (D3D11_RESOURCE_MISC_RESTRICTED_CONTENT | D3D11_RESOURCE_MISC_HW_PROTECTED)))
        return nullptr;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_view_description {};
    input_view_description.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> input_view;
    if (FAILED(m_video_device->CreateVideoProcessorInputView(input_texture.Get(), m_enumerator.Get(), &input_view_description, &input_view)))
        return nullptr;

    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC output_description {};
    output_description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    output_description.Width = output_width;
    output_description.Height = output_height;
    output_description.DepthOrArraySize = 1;
    output_description.MipLevels = 1;
    output_description.Format = OUTPUT_FORMAT;
    output_description.SampleDesc.Count = 1;
    output_description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    output_description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    ComPtr<ID3D12Resource> output;
    if (FAILED(m_d3d12_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &output_description, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&output))))
        return nullptr;

    HANDLE output_handle {};
    if (FAILED(m_d3d12_device->CreateSharedHandle(output.Get(), nullptr, GENERIC_ALL, nullptr, &output_handle)))
        return nullptr;
    ComPtr<ID3D11Texture2D> output_texture;
    auto result = m_d3d11_device->OpenSharedResource1(output_handle, IID_PPV_ARGS(&output_texture));
    CloseHandle(output_handle);
    if (FAILED(result))
        return nullptr;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_view_description {};
    output_view_description.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> output_view;
    if (FAILED(m_video_device->CreateVideoProcessorOutputView(output_texture.Get(), m_enumerator.Get(), &output_view_description, &output_view)))
        return nullptr;

    D3D11_VIDEO_PROCESSOR_STREAM stream {};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    if (FAILED(m_video_context->VideoProcessorBlt(m_processor.Get(), output_view.Get(), 0, 1, &stream)))
        return nullptr;

    // Decoder publication already waits for decoding. Signal after the D3D11 read and write,
    // then enqueue the D3D12 wait before Skia can sample the output or release the source frame.
    auto value = ++m_fence_value;
    if (FAILED(m_d3d11_context->Signal(m_d3d11_fence.Get(), value))) {
        m_d3d11_context->Flush();
        return nullptr;
    }
    m_d3d11_context->Flush();
    if (FAILED(queue.Wait(m_d3d12_fence.Get(), value)))
        return nullptr;

    return output;
}

}
