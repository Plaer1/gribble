/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "../../Services/Compositor/XeSSUpscaler.h"

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <d3d12.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;

static void check(HRESULT result, char const* operation)
{
    if (FAILED(result)) {
        std::fprintf(stderr, "%s failed: 0x%08lx\n", operation, static_cast<unsigned long>(result));
        std::exit(1);
    }
}

static void require(bool condition, char const* message)
{
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

static void transition(ID3D12GraphicsCommandList& list, ID3D12Resource& resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = { &resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
    list.ResourceBarrier(1, &barrier);
}

static ComPtr<ID3D12Resource> allocate(ID3D12Device& device, D3D12_HEAP_TYPE heap_type, D3D12_RESOURCE_DESC const& desc, D3D12_RESOURCE_STATES state)
{
    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = heap_type;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    ComPtr<ID3D12Resource> resource;
    check(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource)), "CreateCommittedResource");
    return resource;
}

static D3D12_RESOURCE_DESC texture_desc(UINT width, UINT height, DXGI_FORMAT format)
{
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    return desc;
}

static ComPtr<ID3D12Resource> buffer(ID3D12Device& device, D3D12_HEAP_TYPE type, UINT64 size, D3D12_RESOURCE_STATES state)
{
    auto desc = texture_desc(1, 1, DXGI_FORMAT_UNKNOWN);
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return allocate(device, type, desc, state);
}

struct Input {
    Input(ID3D12Device& device, UINT width, UINT height, DXGI_FORMAT format)
    {
        auto desc = texture_desc(width, height, format);
        UINT64 bytes {};
        device.GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
        texture = allocate(device, D3D12_HEAP_TYPE_DEFAULT, desc, D3D12_RESOURCE_STATE_COPY_DEST);
        upload = buffer(device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ);
    }

    void record(ID3D12GraphicsCommandList& list)
    {
        D3D12_TEXTURE_COPY_LOCATION target { texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
        D3D12_TEXTURE_COPY_LOCATION source { upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
        source.PlacedFootprint = footprint;
        list.CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
        transition(list, *texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    ComPtr<ID3D12Resource> texture;
    ComPtr<ID3D12Resource> upload;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint {};
};

int wmain(int argc, wchar_t** argv)
{
    require(argc == 2, "Usage: XeSSHardwareProbe.exe C:\\absolute\\path\\libxess.dll");
    ComPtr<ID3D12Device> device;
    check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");
    auto luid = device->GetAdapterLuid();
    std::printf("Adapter LUID: %ld:%lu\n", static_cast<long>(luid.HighPart), static_cast<unsigned long>(luid.LowPart));

    Compositor::TemporalUpscalingFrame frame {
        .document_id = 1,
        .surface_generation = 1,
        .frame_number = 1,
        .render_width = 640,
        .render_height = 360,
        .output_width = 960,
        .output_height = 540,
        .jitter_x = 0,
        .jitter_y = 0,
        .motion_vector_scale_x = 1,
        .motion_vector_scale_y = 1,
        .vertical_fov_radians = 1,
        .near_plane = .1f,
        .far_plane = 100,
        .delta_ms = 16.67f,
        .pre_exposure = 1,
    };
    Compositor::XeSSStatus status {};
    require(!Compositor::XeSSUpscaler::create(*device.Get(), L"libxess.dll", frame, status)
            && status.code == Compositor::XeSSStatus::InvalidPath,
        "Relative runtime path was accepted");
    auto scaler = Compositor::XeSSUpscaler::create(*device.Get(), argv[1], frame, status);
    std::printf("XeSS initialization: code=%d SDK/Win32=%d\n", status.code, status.sdk_result);
    require(!!scaler, "XeSS unavailable on this runtime or device");
    std::printf("Optimum render resolution: %ux%u, old driver warning: %d\n",
        scaler->input_range().optimal_width, scaler->input_range().optimal_height, scaler->recommends_driver_update());

    D3D12_COMMAND_QUEUE_DESC queue_desc {};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
    check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");
    check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "CreateCommandList");
    check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
    HANDLE completion = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    require(completion != nullptr, "CreateEventW failed");
    uint64_t previous_hash = 0;
    for (unsigned index = 0; index < 6; ++index) {
        if (index) {
            check(allocator->Reset(), "Reset allocator");
            check(list->Reset(allocator.Get(), nullptr), "Reset command list");
        }
        frame.frame_number = index + 1;
        frame.jitter_x = index % 2 ? -.25f : .25f;
        frame.jitter_y = index % 3 == 1 ? .375f : -.125f;
        frame.reset = index == 0 || index == 3;
        Input color(*device.Get(), frame.render_width, frame.render_height, DXGI_FORMAT_R8G8B8A8_UNORM);
        Input depth(*device.Get(), frame.render_width, frame.render_height, DXGI_FORMAT_R32_FLOAT);
        Input motion(*device.Get(), frame.render_width, frame.render_height, DXGI_FORMAT_R16G16_FLOAT);
        void* color_data {};
        void* depth_data {};
        void* motion_data {};
        D3D12_RANGE no_cpu_read {};
        check(color.upload->Map(0, &no_cpu_read, &color_data), "Map color upload");
        check(depth.upload->Map(0, &no_cpu_read, &depth_data), "Map depth upload");
        check(motion.upload->Map(0, &no_cpu_read, &motion_data), "Map motion upload");
        for (unsigned y = 0; y < frame.render_height; ++y) {
            for (unsigned x = 0; x < frame.render_width; ++x) {
                unsigned left = 128 + index * 2 + (index >= 3 ? 144 : 0);
                float sample_x = x + .5f - frame.jitter_x;
                float sample_y = y + .5f - frame.jitter_y;
                bool foreground = sample_x > left && sample_x < left + 192 && sample_y > 72 && sample_y < 288;
                uint32_t pixel = foreground ? 0xff2070e0 : (((x / 16) ^ (y / 16)) & 1 ? 0xff222222 : 0xff707070);
                float z = foreground ? .25f : .75f;
                // Packed half floats (-2, 0), previous minus current in render pixels.
                uint32_t velocity = foreground && !frame.reset ? 0xc000 : 0;
                std::memcpy(static_cast<char*>(color_data) + y * color.footprint.Footprint.RowPitch + x * 4, &pixel, 4);
                std::memcpy(static_cast<char*>(depth_data) + y * depth.footprint.Footprint.RowPitch + x * 4, &z, 4);
                std::memcpy(static_cast<char*>(motion_data) + y * motion.footprint.Footprint.RowPitch + x * 4, &velocity, 4);
            }
        }
        color.upload->Unmap(0, nullptr);
        depth.upload->Unmap(0, nullptr);
        motion.upload->Unmap(0, nullptr);
        color.record(*list.Get());
        depth.record(*list.Get());
        motion.record(*list.Get());

        auto desc = texture_desc(frame.output_width, frame.output_height, DXGI_FORMAT_R8G8B8A8_UNORM);
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        auto output = allocate(*device.Get(), D3D12_HEAP_TYPE_DEFAULT, desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        status = scaler->record(*list.Get(), frame, *color.texture.Get(), *depth.texture.Get(), *motion.texture.Get(), *output.Get());
        std::printf("Frame %u XeSS dispatch: code=%d SDK=%d reset=%d\n", index + 1, status.code, status.sdk_result, frame.reset);
        require(status.code == Compositor::XeSSStatus::Success, "XeSS dispatch failed");
        transition(*list.Get(), *output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        UINT64 readback_size {};
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint {};
        device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &readback_size);
        auto readback = buffer(*device.Get(), D3D12_HEAP_TYPE_READBACK, readback_size, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION destination { readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
        destination.PlacedFootprint = footprint;
        D3D12_TEXTURE_COPY_LOCATION source { output.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        check(list->Close(), "Close command list");
        ID3D12CommandList* submission[] { list.Get() };
        queue->ExecuteCommandLists(1, submission);
        check(queue->Signal(fence.Get(), frame.frame_number), "Signal");
        check(fence->SetEventOnCompletion(frame.frame_number, completion), "SetEventOnCompletion");
        require(WaitForSingleObject(completion, 30000) == WAIT_OBJECT_0, "GPU fence timed out");
        check(device->GetDeviceRemovedReason(), "GPU completion");
        void* pixels {};
        D3D12_RANGE read_range { 0, static_cast<SIZE_T>(readback_size) };
        check(readback->Map(0, &read_range, &pixels), "Map output");
        uint64_t hash = 14695981039346656037ull;
        unsigned opaque_pixels = 0;
        for (unsigned y = 0; y < frame.output_height; ++y) {
            auto* row = static_cast<unsigned char const*>(pixels) + footprint.Offset + y * footprint.Footprint.RowPitch;
            for (unsigned x = 0; x < frame.output_width * 4; ++x) {
                hash = (hash ^ row[x]) * 1099511628211ull;
                opaque_pixels += x % 4 == 3 && row[x] == 255;
            }
        }
        readback->Unmap(0, &no_cpu_read);
        require(opaque_pixels == frame.output_width * frame.output_height, "XeSS output is missing opaque pixels");
        require(hash != previous_hash, "XeSS output did not change after the scene moved");
        previous_hash = hash;
        std::printf("Output %ux%u hash=%016llx\n", frame.output_width, frame.output_height, static_cast<unsigned long long>(hash));
    }
    CloseHandle(completion);
    std::puts("PASS XeSS SR hardware probe");
    return 0;
}
