/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "TemporalUpscaling.h"
#include <memory>
#include <vulkan/vulkan.h>

namespace Compositor {

struct Fsr2VulkanImage {
    VkDevice device { VK_NULL_HANDLE };
    VkImage image { VK_NULL_HANDLE };
    VkImageView view { VK_NULL_HANDLE };
    VkFormat format { VK_FORMAT_UNDEFINED };
    VkExtent2D extent {};
    VkImageUsageFlags usage {};
};

class Fsr2Vulkan {
public:
    enum class Result {
        Success,
        InvalidFrame,
        IncompatibleConfiguration,
        BackendError,
    };

    // One history per live surface. The owner retains its device and releases
    // this context after all command buffers which used it have completed.
    // The device must have storage-image extended formats and writes without
    // format enabled. Record at most three unfinished submissions per context,
    // reserving an SDK descriptor ring slot until its GPU fence signals.
    static std::unique_ptr<Fsr2Vulkan> create(VkPhysicalDevice, VkDevice, PFN_vkGetDeviceProcAddr, TemporalUpscalingFrame const&);
    ~Fsr2Vulkan();

    // Inputs must have SHADER_READ_ONLY_OPTIMAL layout and be compute-visible.
    // Output must have GENERAL layout and be writable by compute. The caller
    // owns the resources and their queue synchronization through completion.
    Result record(VkCommandBuffer, TemporalUpscalingFrame const&, Fsr2VulkanImage const& color, Fsr2VulkanImage const& depth, Fsr2VulkanImage const& motion, Fsr2VulkanImage const& output);

private:
    Fsr2Vulkan();

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}
