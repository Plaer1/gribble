/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

namespace Compositor {

class RtxVideoUpscalerDirect3D {
public:
    bool initialize(IDXGIAdapter1&, ID3D12Device&);
    ID3D12Fence& fence() const { return *m_d3d12_fence.Get(); }
    Microsoft::WRL::ComPtr<ID3D12Resource> upscale(ID3D12CommandQueue&, HANDLE source, UINT source_width, UINT source_height, UINT output_width, UINT output_height, bool full_range);

private:
    bool configure(UINT source_width, UINT source_height, UINT output_width, UINT output_height, bool full_range);

    Microsoft::WRL::ComPtr<ID3D12Device> m_d3d12_device;
    Microsoft::WRL::ComPtr<ID3D12Fence> m_d3d12_fence;
    Microsoft::WRL::ComPtr<ID3D11Device5> m_d3d11_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_d3d11_context;
    Microsoft::WRL::ComPtr<ID3D11Fence> m_d3d11_fence;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> m_video_device;
    Microsoft::WRL::ComPtr<ID3D11VideoContext1> m_video_context;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> m_enumerator;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> m_processor;
    UINT64 m_fence_value { 0 };
    UINT m_source_width { 0 };
    UINT m_source_height { 0 };
    UINT m_output_width { 0 };
    UINT m_output_height { 0 };
    bool m_full_range { false };
};

}
