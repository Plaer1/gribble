/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <Compositor/TemporalUpscaling.h>

#if defined(USE_NGX_VULKAN)
#    include <vulkan/vulkan.h>
#endif

#if defined(USE_NGX_D3D12)
#    include <d3d12.h>
#    include <dxgi1_2.h>
#endif

struct NVSDK_NGX_Parameter;
struct NVSDK_NGX_Handle;

namespace Compositor {

enum class DlssStatus {
    Success,
    InvalidInput,
    UnsupportedAdapter,
    DriverUpdateRequired,
    RuntimeUnavailable,
    UnsupportedRenderSize,
    RecreateFeature,
    VendorError,
};

struct DlssResult {
    DlssStatus status;
    uint32_t vendor_result { 0 };
    explicit operator bool() const { return status == DlssStatus::Success; }
};

enum class DlssQuality {
    Performance,
    Balanced,
    Quality,
};

struct DlssRenderSizes {
    uint32_t optimal_width;
    uint32_t optimal_height;
    uint32_t min_width;
    uint32_t min_height;
    uint32_t max_width;
    uint32_t max_height;
};

struct DlssRuntimeConfig {
    char const* project_id;
    wchar_t const* data_directory;
    wchar_t const* runtime_directory;
};

class DlssFeatureState {
protected:
    DlssFeatureState() = default;
    DlssFeatureState(DlssFeatureState const&) = delete;
    DlssFeatureState& operator=(DlssFeatureState const&) = delete;

    bool feature_matches(TemporalUpscalingFrame const&) const;
    void set_created(TemporalUpscalingFrame const&);
    bool reset_required(TemporalUpscalingFrame const&) const;
    void record_evaluation(TemporalUpscalingFrame const&, DlssResult);

    NVSDK_NGX_Handle* m_handle { nullptr };
    NVSDK_NGX_Parameter* m_parameters { nullptr };
    TemporalUpscalingFrame m_configuration {};
    TemporalUpscalingFrame m_last_frame {};
    uint64_t m_last_submitted_frame_number { 0 };
};

#if defined(USE_NGX_VULKAN)

struct DlssVulkanDeviceInfo {
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
};

struct DlssVulkanTexture {
    VkImage image;
    VkImageView view;
    VkImageSubresourceRange range;
    VkFormat format;
    VkExtent2D extent;
};

struct DlssVulkanFrame {
    DlssVulkanTexture color;
    DlssVulkanTexture depth;
    DlssVulkanTexture motion_vectors;
    DlssVulkanTexture output;
};

class DlssVulkanDevice {
public:
    DlssVulkanDevice() = default;
    ~DlssVulkanDevice();
    DlssVulkanDevice(DlssVulkanDevice const&) = delete;
    DlssVulkanDevice& operator=(DlssVulkanDevice const&) = delete;

    using ConsumeExtensions = void (*)(void*, uint32_t count, VkExtensionProperties const*);
    // Extension lists belong to NGX and are only borrowed during the callback.
    static DlssResult instance_extensions(DlssRuntimeConfig const&, ConsumeExtensions, void*);
    static DlssResult device_extensions(DlssRuntimeConfig const&, VkInstance, VkPhysicalDevice, ConsumeExtensions, void*);

    DlssResult initialize(DlssRuntimeConfig const&, DlssVulkanDeviceInfo const&);
    DlssResult render_sizes(uint32_t output_width, uint32_t output_height, DlssQuality, DlssRenderSizes&) const;
    bool available() const { return m_available; }

private:
    friend class DlssVulkanFeature;
    VkDevice m_device { VK_NULL_HANDLE };
    NVSDK_NGX_Parameter* m_capabilities { nullptr };
    bool m_available { false };
};

class DlssVulkanFeature final : private DlssFeatureState {
public:
    explicit DlssVulkanFeature(DlssVulkanDevice& device)
        : m_device(device)
    {
    }
    ~DlssVulkanFeature();

    // Inputs are shader-readable and the output is a storage image in GENERAL.
    // Caller owns resource tracking, layouts, and queue synchronization. Keep the
    // feature and textures alive until the recording has been discarded or retired.
    DlssResult record_create(VkCommandBuffer, TemporalUpscalingFrame const&, DlssQuality);
    DlssResult record_evaluate(VkCommandBuffer, TemporalUpscalingFrame const&, DlssVulkanFrame const&);
    void reset_history() { m_last_frame = {}; }

private:
    DlssVulkanDevice& m_device;
};

#endif

#if defined(USE_NGX_D3D12)

struct DlssDirect3DFrame {
    ID3D12Resource* color;
    ID3D12Resource* depth;
    ID3D12Resource* motion_vectors;
    ID3D12Resource* output;
};

class DlssDirect3DDevice {
public:
    DlssDirect3DDevice() = default;
    ~DlssDirect3DDevice();
    DlssDirect3DDevice(DlssDirect3DDevice const&) = delete;
    DlssDirect3DDevice& operator=(DlssDirect3DDevice const&) = delete;

    DlssResult initialize(DlssRuntimeConfig const&, IDXGIAdapter1*, ID3D12Device*);
    DlssResult render_sizes(uint32_t output_width, uint32_t output_height, DlssQuality, DlssRenderSizes&) const;
    bool available() const { return m_available; }

private:
    friend class DlssDirect3DFeature;
    ID3D12Device* m_device { nullptr };
    NVSDK_NGX_Parameter* m_capabilities { nullptr };
    bool m_available { false };
};

class DlssDirect3DFeature final : private DlssFeatureState {
public:
    explicit DlssDirect3DFeature(DlssDirect3DDevice& device)
        : m_device(device)
    {
    }
    ~DlssDirect3DFeature();

    // Inputs must be readable by compute, and output must be a UAV. The caller
    // retires command lists before releasing textures or destroying this feature.
    DlssResult record_create(ID3D12GraphicsCommandList*, TemporalUpscalingFrame const&, DlssQuality);
    DlssResult record_evaluate(ID3D12GraphicsCommandList*, TemporalUpscalingFrame const&, DlssDirect3DFrame const&);
    void reset_history() { m_last_frame = {}; }

private:
    DlssDirect3DDevice& m_device;
};

#endif

}
