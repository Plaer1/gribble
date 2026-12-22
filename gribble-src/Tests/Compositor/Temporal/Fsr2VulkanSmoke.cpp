/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "Fsr2Vulkan.h"

#ifdef USE_NGX_VULKAN
#    include <Compositor/DlssUpscaler.h>
#    include <filesystem>
#endif

#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

using Compositor::Fsr2Vulkan;
using Compositor::Fsr2VulkanImage;
using Compositor::TemporalUpscalingFrame;
#ifdef USE_NGX_VULKAN
using Compositor::DlssVulkanDevice;
using Compositor::DlssVulkanFeature;
#endif

namespace {

#ifdef USE_NGX_VULKAN
void check_dlss(Compositor::DlssResult result, char const* operation)
{
    if (!result)
        throw std::runtime_error(std::string(operation) + " returned " + std::to_string(static_cast<int>(result.status))
            + " (NGX result " + std::to_string(result.vendor_result) + ")");
}

std::vector<std::string> extension_list(auto query)
{
    std::vector<std::string> result;
    auto append = [](void* context, uint32_t count, VkExtensionProperties const* properties) {
        auto& list = *static_cast<std::vector<std::string>*>(context);
        for (uint32_t index = 0; index < count; ++index)
            list.emplace_back(properties[index].extensionName);
    };
    check_dlss(query(append, &result), "DLSS Vulkan extension discovery");
    return result;
}

std::vector<char const*> extension_names(std::vector<std::string> const& extensions)
{
    std::vector<char const*> result;
    for (auto const& extension : extensions)
        result.push_back(extension.c_str());
    return result;
}
#endif

void check(VkResult result, char const* operation)
{
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " returned " + std::to_string(result));
}

uint32_t find_memory_type(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags required)
{
    VkPhysicalDeviceMemoryProperties properties {};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if ((bits & (uint32_t { 1 } << i)) && (properties.memoryTypes[i].propertyFlags & required) == required)
            return i;
    }
    throw std::runtime_error("No compatible Vulkan memory type");
}

struct Image {
    Fsr2VulkanImage image;
    VkDeviceMemory memory {};
};

class Harness {
public:
    ~Harness()
    {
        if (device) {
            vkDeviceWaitIdle(device);
            upscaler.reset();
#ifdef USE_NGX_VULKAN
            dlss_feature.reset();
            dlss_device.reset();
#endif
            vkDestroyPipeline(device, scene_pipeline, nullptr);
            vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
            vkDestroyShaderModule(device, shader, nullptr);
            vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
            vkDestroyCommandPool(device, command_pool, nullptr);
            vkDestroyBuffer(device, readback, nullptr);
            vkFreeMemory(device, readback_memory, nullptr);
            for (auto const& resource : images) {
                vkDestroyImageView(device, resource.image.view, nullptr);
                vkDestroyImage(device, resource.image.image, nullptr);
                vkFreeMemory(device, resource.memory, nullptr);
            }
            vkDestroyDevice(device, nullptr);
        }
        if (instance)
            vkDestroyInstance(instance, nullptr);
    }

#ifdef USE_NGX_VULKAN
    void enable_dlss(char const* runtime_path, char const* data_path)
    {
        auto runtime_directory = std::filesystem::canonical(runtime_path);
        auto data_directory = std::filesystem::canonical(data_path);
        if (!std::filesystem::is_directory(runtime_directory) || !std::filesystem::is_directory(data_directory))
            throw std::runtime_error("NGX needs existing runtime and data directories");
        dlss_runtime_directory = runtime_directory.wstring();
        dlss_data_directory = data_directory.wstring();
        dlss_device = std::make_unique<DlssVulkanDevice>();
    }
#endif

    void initialize(char const* shader_path)
    {
        VkApplicationInfo application { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Gribble FSR 2 fixture", .apiVersion = VK_API_VERSION_1_1 };
        VkInstanceCreateInfo instance_info { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application };
#ifdef USE_NGX_VULKAN
        std::vector<std::string> instance_extensions;
        if (dlss_device) {
            instance_extensions = extension_list([&](auto append, auto* state) {
                return DlssVulkanDevice::instance_extensions(dlss_config(), append, state);
            });
        }
        auto enabled_instance_extensions = extension_names(instance_extensions);
        instance_info.enabledExtensionCount = static_cast<uint32_t>(enabled_instance_extensions.size());
        instance_info.ppEnabledExtensionNames = enabled_instance_extensions.data();
#endif
        check(vkCreateInstance(&instance_info, nullptr, &instance), "vkCreateInstance");
        uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
        for (auto candidate : devices) {
            VkPhysicalDeviceProperties properties {};
            vkGetPhysicalDeviceProperties(candidate, &properties);
            if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
                continue;
#ifdef USE_NGX_VULKAN
            if (dlss_device && properties.vendorID != 0x10DE)
                continue;
#endif
            VkPhysicalDeviceFeatures features {};
            vkGetPhysicalDeviceFeatures(candidate, &features);
            if (!features.shaderStorageImageWriteWithoutFormat || !features.shaderStorageImageExtendedFormats)
                continue;
            uint32_t queue_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &queue_count, nullptr);
            std::vector<VkQueueFamilyProperties> queues(queue_count);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &queue_count, queues.data());
            for (uint32_t i = 0; i < queue_count; ++i) {
                constexpr auto required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
                if ((queues[i].queueFlags & required) == required) {
                    physical = candidate;
                    queue_family = i;
                    std::cout << "GPU " << properties.deviceName << " Vulkan driver " << properties.driverVersion << '\n';
                    break;
                }
            }
            if (physical)
                break;
        }
        if (!physical) {
#ifdef USE_NGX_VULKAN
            if (dlss_device)
                throw std::runtime_error("No NVIDIA Vulkan graphics/compute device available");
#endif
            throw std::runtime_error("No hardware Vulkan graphics/compute device supports the fixture");
        }

        float priority = 1.f;
        VkDeviceQueueCreateInfo queue_info { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = queue_family, .queueCount = 1, .pQueuePriorities = &priority };
        VkPhysicalDeviceFeatures features {};
        features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
        features.shaderStorageImageExtendedFormats = VK_TRUE;
        VkDeviceCreateInfo device_info { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features };
#ifdef USE_NGX_VULKAN
        std::vector<std::string> device_extensions;
        if (dlss_device) {
            device_extensions = extension_list([&](auto append, auto* state) {
                return DlssVulkanDevice::device_extensions(dlss_config(), instance, physical, append, state);
            });
        }
        auto enabled_device_extensions = extension_names(device_extensions);
        device_info.enabledExtensionCount = static_cast<uint32_t>(enabled_device_extensions.size());
        device_info.ppEnabledExtensionNames = enabled_device_extensions.data();
#endif
        check(vkCreateDevice(physical, &device_info, nullptr, &device), "vkCreateDevice");
#ifdef USE_NGX_VULKAN
        if (dlss_device) {
            check_dlss(dlss_device->initialize(dlss_config(), { instance, physical, device }), "DLSS initialization");
            output_extent = { 1920, 1080 };
            Compositor::DlssRenderSizes sizes {};
            check_dlss(dlss_device->render_sizes(output_extent.width, output_extent.height, Compositor::DlssQuality::Balanced, sizes), "DLSS render sizes");
            input_extent = { sizes.optimal_width, sizes.optimal_height };
            dlss_feature = std::make_unique<DlssVulkanFeature>(*dlss_device);
        }
#endif
        output_bytes = output_extent.width * output_extent.height * 8;
        vkGetDeviceQueue(device, queue_family, 0, &queue);
        VkCommandPoolCreateInfo pool_info { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = queue_family };
        check(vkCreateCommandPool(device, &pool_info, nullptr, &command_pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo commands_info { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        check(vkAllocateCommandBuffers(device, &commands_info, &commands), "vkAllocateCommandBuffers");
        create_image(images[0], input_extent, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        create_image(images[1], input_extent, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);
        create_image(images[2], input_extent, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);
        create_image(images[3], output_extent, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        create_readback();
        create_scene_pipeline(shader_path);
    }

    uint64_t run(uint64_t frame_number, bool reset, bool bilinear = false)
    {
        auto fraction = [](uint64_t index, uint64_t base) {
            float value = 0.f;
            float scale = 1.f;
            while (index) {
                scale /= static_cast<float>(base);
                value += static_cast<float>(index % base) * scale;
                index /= base;
            }
            return value;
        };
        auto scene_x = [](uint64_t index) {
            return 0.25f + 0.008f * static_cast<float>(index);
        };
        TemporalUpscalingFrame frame {
            .document_id = 1,
            .surface_generation = 1,
            .frame_number = frame_number,
            .render_width = input_extent.width,
            .render_height = input_extent.height,
            .output_width = output_extent.width,
            .output_height = output_extent.height,
            .jitter_x = fraction(frame_number, 2) - .5f,
            .jitter_y = fraction(frame_number, 3) - .5f,
            .motion_vector_scale_x = static_cast<float>(input_extent.width),
            .motion_vector_scale_y = static_cast<float>(input_extent.height),
            .vertical_fov_radians = 1.f,
            .near_plane = 0.1f,
            .far_plane = 32.f,
            .delta_ms = 1000.f / 60.f,
            .pre_exposure = 1.f,
            .reset = reset,
        };
        bool use_fsr2 = true;
#ifdef USE_NGX_VULKAN
        use_fsr2 = !dlss_feature;
#endif
        if (!bilinear && use_fsr2 && !upscaler) {
            upscaler = Fsr2Vulkan::create(physical, device, vkGetDeviceProcAddr, frame);
            if (!upscaler)
                throw std::runtime_error("Could not create FSR 2 context");
        }

        check(vkResetCommandBuffer(commands, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo begin { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        check(vkBeginCommandBuffer(commands, &begin), "vkBeginCommandBuffer");
        for (size_t i = 0; i < images.size(); ++i)
            transition(images[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_ACCESS_SHADER_WRITE_BIT);

        std::array<float, 6> scene { frame.jitter_x, frame.jitter_y, scene_x(frame_number), 0.5f, scene_x(reset ? frame_number : frame_number - 1), 0.5f };
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, scene_pipeline);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &scene_descriptors, 0, nullptr);
        vkCmdPushConstants(commands, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(scene), scene.data());
        vkCmdDispatch(commands, (input_extent.width + 7) / 8, (input_extent.height + 7) / 8, 1);
        for (size_t i = 0; i < 3; ++i)
            transition(images[i], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);

        if (bilinear) {
            transition(images[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            transition(images[3], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkImageBlit blit {
                .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .srcOffsets = { {}, { static_cast<int32_t>(input_extent.width), static_cast<int32_t>(input_extent.height), 1 } },
                .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .dstOffsets = { {}, { static_cast<int32_t>(output_extent.width), static_cast<int32_t>(output_extent.height), 1 } },
            };
            vkCmdBlitImage(commands, images[0].image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, images[3].image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1, &blit, VK_FILTER_LINEAR);
            transition(images[3], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        } else {
#ifdef USE_NGX_VULKAN
            if (dlss_feature) {
                if (frame_number == 1)
                    check_dlss(dlss_feature->record_create(commands, frame, Compositor::DlssQuality::Balanced), "DLSS feature creation");
                auto texture = [&](size_t index) -> Compositor::DlssVulkanTexture {
                    auto const& image = images[index].image;
                    return { image.image, image.view, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, image.format, image.extent };
                };
                check_dlss(dlss_feature->record_evaluate(commands, frame, { texture(0), texture(1), texture(2), texture(3) }), "DLSS evaluation");
            } else
#endif
            {
                auto result = upscaler->record(commands, frame, images[0].image, images[1].image, images[2].image, images[3].image);
                if (result != Fsr2Vulkan::Result::Success)
                    throw std::runtime_error("FSR 2 dispatch returned " + std::to_string(static_cast<int>(result)));
            }

            transition(images[3], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        }
        VkBufferImageCopy copy { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { output_extent.width, output_extent.height, 1 } };
        vkCmdCopyImageToBuffer(commands, images[3].image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
        check(vkEndCommandBuffer(commands), "vkEndCommandBuffer");
        VkSubmitInfo submit { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands };
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
        check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");

        void* mapped = nullptr;
        check(vkMapMemory(device, readback_memory, 0, output_bytes, 0, &mapped), "vkMapMemory");
        auto const* pixels = static_cast<uint16_t const*>(mapped);
        uint64_t hash = 14695981039346656037ull;
        unsigned nonzero = 0;
        for (size_t i = 0; i < output_bytes / sizeof(*pixels); ++i) {
            if (i % 4 != 3 && pixels[i] && (pixels[i] & 0x7c00u) != 0x7c00u)
                ++nonzero;
            hash = (hash ^ pixels[i]) * 1099511628211ull;
        }
        vkUnmapMemory(device, readback_memory);
        if (nonzero < output_extent.width * output_extent.height / 2)
            throw std::runtime_error("Upscaled output is empty or invalid");
        return hash;
    }

private:
#ifdef USE_NGX_VULKAN
    Compositor::DlssRuntimeConfig dlss_config() const
    {
        // Persistent UUID derived from the canonical Gribble repository URL.
        return { "61efbe10-8b27-5c59-99c3-36aaab2a6ff4", dlss_data_directory.c_str(), dlss_runtime_directory.c_str() };
    }

    std::wstring dlss_runtime_directory;
    std::wstring dlss_data_directory;
    std::unique_ptr<DlssVulkanDevice> dlss_device;
    std::unique_ptr<DlssVulkanFeature> dlss_feature;
#endif

    VkExtent2D input_extent { 320, 192 };
    VkExtent2D output_extent { 640, 384 };
    uint32_t output_bytes { 0 };
    void create_image(Image& resource, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage)
    {
        resource.image.device = device;
        resource.image.extent = extent;
        resource.image.format = format;
        resource.image.usage = usage;
        VkImageCreateInfo description {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
            .extent = { extent.width, extent.height, 1 }, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
        };
        check(vkCreateImage(device, &description, nullptr, &resource.image.image), "vkCreateImage");
        VkMemoryRequirements requirements {};
        vkGetImageMemoryRequirements(device, resource.image.image, &requirements);
        VkMemoryAllocateInfo memory_info {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
            .memoryTypeIndex = find_memory_type(physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };
        check(vkAllocateMemory(device, &memory_info, nullptr, &resource.memory), "vkAllocateMemory");
        check(vkBindImageMemory(device, resource.image.image, resource.memory, 0), "vkBindImageMemory");
        VkImageViewCreateInfo view_info {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = resource.image.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        check(vkCreateImageView(device, &view_info, nullptr, &resource.image.view), "vkCreateImageView");
    }

    void create_readback()
    {
        VkBufferCreateInfo buffer_info { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = output_bytes, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
        check(vkCreateBuffer(device, &buffer_info, nullptr, &readback), "vkCreateBuffer");
        VkMemoryRequirements requirements {};
        vkGetBufferMemoryRequirements(device, readback, &requirements);
        VkMemoryAllocateInfo memory_info {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
            .memoryTypeIndex = find_memory_type(physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
        };
        check(vkAllocateMemory(device, &memory_info, nullptr, &readback_memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device, readback, readback_memory, 0), "vkBindBufferMemory");
    }

    void create_scene_pipeline(char const* shader_path)
    {
        std::ifstream file(shader_path, std::ios::binary | std::ios::ate);
        auto shader_bytes = file.tellg();
        if (shader_bytes <= 0 || shader_bytes % sizeof(uint32_t))
            throw std::runtime_error("Missing or invalid scene shader");
        std::vector<uint32_t> code(static_cast<size_t>(shader_bytes) / sizeof(uint32_t));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(code.data()), shader_bytes))
            throw std::runtime_error("Could not read scene shader");
        VkShaderModuleCreateInfo shader_info { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = static_cast<size_t>(shader_bytes), .pCode = code.data() };
        check(vkCreateShaderModule(device, &shader_info, nullptr, &shader), "vkCreateShaderModule");

        std::array<VkDescriptorSetLayoutBinding, 3> bindings {};
        for (uint32_t i = 0; i < bindings.size(); ++i)
            bindings[i] = { i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        VkDescriptorSetLayoutCreateInfo set_info { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = static_cast<uint32_t>(bindings.size()), .pBindings = bindings.data() };
        check(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        VkDescriptorPoolSize pool_size { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 };
        VkDescriptorPoolCreateInfo pool_info { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size };
        check(vkCreateDescriptorPool(device, &pool_info, nullptr, &descriptor_pool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo allocate_sets { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = descriptor_pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout };
        check(vkAllocateDescriptorSets(device, &allocate_sets, &scene_descriptors), "vkAllocateDescriptorSets");
        std::array<VkDescriptorImageInfo, 3> image_info {};
        std::array<VkWriteDescriptorSet, 3> writes {};
        for (uint32_t i = 0; i < writes.size(); ++i) {
            image_info[i] = { .imageView = images[i].image.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
            writes[i] = {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = scene_descriptors, .dstBinding = i,
                .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &image_info[i],
            };
        }
        vkUpdateDescriptorSets(device, writes.size(), writes.data(), 0, nullptr);
        VkPushConstantRange push { VK_SHADER_STAGE_COMPUTE_BIT, 0, 6 * sizeof(float) };
        VkPipelineLayoutCreateInfo layout_info { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        check(vkCreatePipelineLayout(device, &layout_info, nullptr, &pipeline_layout), "vkCreatePipelineLayout");
        VkComputePipelineCreateInfo pipeline_info {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" },
            .layout = pipeline_layout,
        };
        check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &scene_pipeline), "vkCreateComputePipelines");
    }

    void transition(Image const& image, VkImageLayout before, VkImageLayout after,
        VkPipelineStageFlags source, VkPipelineStageFlags destination, VkAccessFlags reads, VkAccessFlags writes)
    {
        VkImageMemoryBarrier barrier {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = reads, .dstAccessMask = writes,
            .oldLayout = before, .newLayout = after, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image.image.image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(commands, source, destination, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    std::array<Image, 4> images {};
    std::unique_ptr<Fsr2Vulkan> upscaler;
    VkInstance instance {};
    VkPhysicalDevice physical {};
    VkDevice device {};
    uint32_t queue_family {};
    VkQueue queue {};
    VkCommandPool command_pool {};
    VkCommandBuffer commands {};
    VkDescriptorSetLayout set_layout {};
    VkDescriptorPool descriptor_pool {};
    VkDescriptorSet scene_descriptors {};
    VkShaderModule shader {};
    VkPipelineLayout pipeline_layout {};
    VkPipeline scene_pipeline {};
    VkBuffer readback {};
    VkDeviceMemory readback_memory {};
};

}

int main(int argc, char** argv)
{
    bool dlss = false;
#ifdef USE_NGX_VULKAN
    dlss = argc == 4;
#endif
    if (argc != 2 && !dlss) {
        std::cerr << "Usage: Fsr2VulkanSmoke SCENE.spv";
#ifdef USE_NGX_VULKAN
        std::cerr << " [DLSS_RUNTIME_DIR DLSS_DATA_DIR]";
#endif
        std::cerr << '\n';
        return EXIT_FAILURE;
    }
    try {
        Harness harness;
#ifdef USE_NGX_VULKAN
        if (dlss)
            harness.enable_dlss(argv[2], argv[3]);
#endif
        harness.initialize(argv[1]);
        auto baseline = harness.run(1, true, true);
        auto initial = harness.run(1, true);
        auto continued = harness.run(2, false);
        auto reset = harness.run(24, true);
        if (initial == baseline || initial == continued || continued == reset || initial == reset)
            throw std::runtime_error("Upscaler did not process distinct scene frames");
        std::cout << (dlss ? "DLSS" : "FSR 2") << " native GPU dispatches 3, fingerprints " << initial << ' ' << continued << ' ' << reset << "; bilinear " << baseline << '\n';
        return EXIT_SUCCESS;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
