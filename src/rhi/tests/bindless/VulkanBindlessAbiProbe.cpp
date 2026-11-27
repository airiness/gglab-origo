#include "BindlessAbiProbe.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <format>
#include <iostream>
#include <string>

namespace origo::rhi::test
{
    namespace
    {
        constexpr VkShaderStageFlags kShaderStages =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        constexpr auto kTextureFormat = VK_FORMAT_R8G8B8A8_UNORM;
        constexpr VkImageSubresourceRange kColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        void Check(VkResult result, std::string_view operation)
        {
            if (result != VK_SUCCESS)
            {
                throw std::runtime_error(
                    std::format("{}: VkResult {}", operation, static_cast<int>(result)));
            }
        }

        VKAPI_ATTR VkBool32 VKAPI_CALL
        ValidationMessage(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                          const VkDebugUtilsMessengerCallbackDataEXT* message, void* user)
        {
            ++*static_cast<std::atomic_uint*>(user);
            std::fprintf(stderr, "Vulkan validation: %s\n", message->pMessage);
            return VK_FALSE;
        }

        struct Buffer
        {
            VkBuffer handle{};
            VkDeviceMemory memory{};
        };

        struct Texture
        {
            VkImage handle{};
            VkDeviceMemory memory{};
            VkImageView view{};
            VkSampler sampler{};
        };

        struct Context
        {
            VkInstance instance{};
            VkDebugUtilsMessengerEXT messenger{};
            VkPhysicalDevice physical{};
            uint32_t queueFamily{};
            VkDevice device{};
            std::array<VkDescriptorSetLayout, 2> sets{};
            VkDescriptorPool pool{};
            VkDescriptorSet globalSet{};
            VkPipelineLayout layout{};
            VkShaderModule module{};
            VkPipeline pipeline{};
            VkCommandPool commandPool{};
            VkFence fence{};
            bool pending{};
            Buffer upload;
            Buffer output;
            Buffer readback;
            std::array<Texture, 2> textures{};

            Context() = default;
            Context(const Context&) = delete;
            Context& operator=(const Context&) = delete;

            ~Context()
            {
                if (device)
                {
                    if (pending)
                    {
                        static_cast<void>(vkDeviceWaitIdle(device));
                    }
                    vkDestroyFence(device, fence, nullptr);
                    vkDestroyCommandPool(device, commandPool, nullptr);
                    vkDestroyPipeline(device, pipeline, nullptr);
                    vkDestroyShaderModule(device, module, nullptr);
                    vkDestroyPipelineLayout(device, layout, nullptr);
                    vkDestroyDescriptorPool(device, pool, nullptr);
                    for (auto set : sets)
                    {
                        vkDestroyDescriptorSetLayout(device, set, nullptr);
                    }
                    for (const auto& texture : textures)
                    {
                        vkDestroySampler(device, texture.sampler, nullptr);
                        vkDestroyImageView(device, texture.view, nullptr);
                        vkDestroyImage(device, texture.handle, nullptr);
                        vkFreeMemory(device, texture.memory, nullptr);
                    }
                    for (const auto& buffer : {upload, output, readback})
                    {
                        vkDestroyBuffer(device, buffer.handle, nullptr);
                        vkFreeMemory(device, buffer.memory, nullptr);
                    }
                    vkDestroyDevice(device, nullptr);
                }
                if (messenger)
                {
                    const auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                        vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
                    destroy(instance, messenger, nullptr);
                }
                if (instance)
                {
                    vkDestroyInstance(instance, nullptr);
                }
            }

            void CreateInstance(std::atomic_uint& messages)
            {
                uint32_t loaderVersion = 0;
                Check(vkEnumerateInstanceVersion(&loaderVersion), "vkEnumerateInstanceVersion");
                if (loaderVersion < VK_API_VERSION_1_4)
                {
                    throw AdapterUnavailable("Vulkan 1.4 loader required");
                }
                std::cout << std::format(
                    "Vulkan loader {}.{}.{}\n", VK_API_VERSION_MAJOR(loaderVersion),
                    VK_API_VERSION_MINOR(loaderVersion), VK_API_VERSION_PATCH(loaderVersion));
                const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                            .pApplicationName = "Origo Bindless ABI Probe",
                                            .apiVersion = VK_API_VERSION_1_4};
                const VkDebugUtilsMessengerCreateInfoEXT debug{
                    .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                    .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                       VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                    .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                   VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
                    .pfnUserCallback = ValidationMessage,
                    .pUserData = &messages};
                const VkValidationFeatureEnableEXT sync =
                    VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
                const VkValidationFeaturesEXT features{
                    .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
                    .pNext = &debug,
                    .enabledValidationFeatureCount = 1,
                    .pEnabledValidationFeatures = &sync};
                const char* layer = "VK_LAYER_KHRONOS_validation";
                const char* extensions[]{VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
                                         VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME};
                const VkInstanceCreateInfo info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                                .pNext = &features,
                                                .pApplicationInfo = &app,
                                                .enabledLayerCount = 1,
                                                .ppEnabledLayerNames = &layer,
                                                .enabledExtensionCount = 2,
                                                .ppEnabledExtensionNames = extensions};
                Check(vkCreateInstance(&info, nullptr, &instance),
                      "vkCreateInstance with synchronization validation");
                const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                    vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
                Check(create(instance, &debug, nullptr, &messenger),
                      "vkCreateDebugUtilsMessengerEXT");
                std::cout << "Khronos validation and synchronization validation enabled\n";
            }

            void CreateDevice(Capacity capacity, std::string_view adapterFilter)
            {
                uint32_t count = 0;
                Check(vkEnumeratePhysicalDevices(instance, &count, nullptr),
                      "vkEnumeratePhysicalDevices count");
                std::vector<VkPhysicalDevice> adapters(count);
                Check(vkEnumeratePhysicalDevices(instance, &count, adapters.data()),
                      "vkEnumeratePhysicalDevices");
                adapters.resize(count);
                for (auto adapter : adapters)
                {
                    if (TryAdapter(adapter, capacity, adapterFilter))
                    {
                        return;
                    }
                }
                throw AdapterUnavailable(
                    "No matching Vulkan adapter satisfies the probe requirements");
            }

            bool TryAdapter(VkPhysicalDevice adapter, Capacity capacity, std::string_view filter)
            {
                VkPhysicalDevicePushDescriptorProperties push{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES};
                VkPhysicalDeviceIDProperties identity{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, .pNext = &push};
                VkPhysicalDeviceVulkan12Properties indexing{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
                    .pNext = &identity};
                VkPhysicalDeviceProperties2 properties{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &indexing};
                vkGetPhysicalDeviceProperties2(adapter, &properties);
                const auto& core = properties.properties;
                if (core.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ||
                    std::string_view(core.deviceName).find(filter) == std::string_view::npos)
                {
                    return false;
                }
                std::cout << std::format(
                    "Adapter {}, driver {} (raw {}), Vulkan {}.{}.{}\n", core.deviceName,
                    indexing.driverInfo, core.driverVersion, VK_API_VERSION_MAJOR(core.apiVersion),
                    VK_API_VERSION_MINOR(core.apiVersion), VK_API_VERSION_PATCH(core.apiVersion));
                std::cout << "Device UUID ";
                for (auto byte : identity.deviceUUID)
                {
                    std::cout << std::format("{:02x}", byte);
                }
                if (identity.deviceLUIDValid)
                {
                    std::cout << ", LUID bytes ";
                    for (auto byte : identity.deviceLUID)
                    {
                        std::cout << std::format("{:02x}", byte);
                    }
                }
                std::cout << '\n';
                if (core.apiVersion < VK_API_VERSION_1_4)
                {
                    std::cout << "Adapter lacks Vulkan 1.4\n";
                    return false;
                }
                const char* extension = VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME;
                uint32_t count = 0;
                Check(vkEnumerateDeviceExtensionProperties(adapter, nullptr, &count, nullptr),
                      "vkEnumerateDeviceExtensionProperties count");
                std::vector<VkExtensionProperties> extensions(count);
                Check(vkEnumerateDeviceExtensionProperties(adapter, nullptr, &count,
                                                           extensions.data()),
                      "vkEnumerateDeviceExtensionProperties");
                const bool mutableExtension = std::ranges::any_of(
                    extensions, [&](const auto& property)
                    { return std::string_view(property.extensionName) == extension; });

                VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutableType{
                    .sType =
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT};
                VkPhysicalDeviceVulkan14Features v14{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
                    .pNext = &mutableType};
                VkPhysicalDeviceVulkan13Features v13{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &v14};
                VkPhysicalDeviceVulkan12Features v12{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &v13};
                VkPhysicalDeviceFeatures2 features{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v12};
                vkGetPhysicalDeviceFeatures2(adapter, &features);
                const auto& required = features.features;
                if (!mutableExtension || !mutableType.mutableDescriptorType ||
                    !v14.pushDescriptor || !v13.synchronization2 || !v12.runtimeDescriptorArray ||
                    !v12.descriptorBindingPartiallyBound ||
                    !v12.descriptorBindingUpdateUnusedWhilePending ||
                    !v12.descriptorBindingSampledImageUpdateAfterBind ||
                    !v12.descriptorBindingStorageBufferUpdateAfterBind ||
                    !v12.shaderSampledImageArrayNonUniformIndexing ||
                    !v12.shaderStorageBufferArrayNonUniformIndexing ||
                    !required.shaderSampledImageArrayDynamicIndexing ||
                    !required.shaderStorageBufferArrayDynamicIndexing)
                {
                    std::cout << "Adapter lacks a required mutable, push descriptor, "
                                 "synchronization or indexing feature\n";
                    return false;
                }
                VkFormatProperties format{};
                vkGetPhysicalDeviceFormatProperties(adapter, kTextureFormat, &format);
                constexpr VkFormatFeatureFlags textureFeatures =
                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                    VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
                if ((format.optimalTilingFeatures & textureFeatures) != textureFeatures)
                {
                    std::cout << "Adapter lacks RGBA8 sampling, linear filtering or transfer "
                                 "destination support\n";
                    return false;
                }
                const auto& limits = core.limits;
                const auto resourceLimit =
                    std::min({indexing.maxPerStageDescriptorUpdateAfterBindSampledImages,
                              indexing.maxDescriptorSetUpdateAfterBindSampledImages,
                              indexing.maxPerStageDescriptorUpdateAfterBindStorageBuffers,
                              indexing.maxDescriptorSetUpdateAfterBindStorageBuffers});
                const auto samplerLimit =
                    std::min(indexing.maxPerStageDescriptorUpdateAfterBindSamplers,
                             indexing.maxDescriptorSetUpdateAfterBindSamplers);
                const auto constantsLimit =
                    std::min({limits.maxPerStageDescriptorUniformBuffers,
                              limits.maxDescriptorSetUniformBuffers,
                              indexing.maxPerStageDescriptorUpdateAfterBindUniformBuffers,
                              indexing.maxDescriptorSetUpdateAfterBindUniformBuffers});
                std::cout << "UAB limits resources " << resourceLimit << ", samplers "
                          << samplerLimit << ", per-stage total "
                          << indexing.maxPerStageUpdateAfterBindResources << ", pool total "
                          << indexing.maxUpdateAfterBindDescriptorsInAllPools << '\n';
                if (capacity.resources > resourceLimit || capacity.samplers > samplerLimit ||
                    constantsLimit < 1 || limits.maxPerStageResources < 1 ||
                    indexing.maxPerStageUpdateAfterBindResources <
                        uint64_t{capacity.resources} + 1 ||
                    indexing.maxUpdateAfterBindDescriptorsInAllPools <
                        uint64_t{capacity.resources} + capacity.samplers ||
                    limits.maxBoundDescriptorSets < sets.size() || push.maxPushDescriptors < 1 ||
                    limits.maxPushConstantsSize < kPushSize ||
                    limits.maxUniformBufferRange < kPassSize ||
                    limits.maxStorageBufferRange < kLaneCount * sizeof(Record) ||
                    kViewAlignment % limits.minStorageBufferOffsetAlignment != 0 ||
                    kPassOffset % limits.minUniformBufferOffsetAlignment != 0)
                {
                    std::cout << "Probe descriptor layout or fixture exceeds an adapter limit\n";
                    return false;
                }

                vkGetPhysicalDeviceQueueFamilyProperties(adapter, &count, nullptr);
                std::vector<VkQueueFamilyProperties> queues(count);
                vkGetPhysicalDeviceQueueFamilyProperties(adapter, &count, queues.data());
                constexpr auto queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
                uint32_t family = 0;
                while (family < count && (queues[family].queueFlags & queueFlags) != queueFlags)
                {
                    ++family;
                }
                if (family == count)
                {
                    std::cout << "Adapter has no graphics and compute queue family\n";
                    return false;
                }

                mutableType.mutableDescriptorType = VK_TRUE;
                v14 = {.sType = v14.sType, .pNext = &mutableType, .pushDescriptor = VK_TRUE};
                v13 = {.sType = v13.sType, .pNext = &v14, .synchronization2 = VK_TRUE};
                v12 = {.sType = v12.sType,
                       .pNext = &v13,
                       .shaderSampledImageArrayNonUniformIndexing = VK_TRUE,
                       .shaderStorageBufferArrayNonUniformIndexing = VK_TRUE,
                       .descriptorBindingSampledImageUpdateAfterBind = VK_TRUE,
                       .descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE,
                       .descriptorBindingUpdateUnusedWhilePending = VK_TRUE,
                       .descriptorBindingPartiallyBound = VK_TRUE,
                       .runtimeDescriptorArray = VK_TRUE};
                features.features = {.shaderSampledImageArrayDynamicIndexing = VK_TRUE,
                                     .shaderStorageBufferArrayDynamicIndexing = VK_TRUE};
                constexpr float priority = 1.0f;
                const VkDeviceQueueCreateInfo queue{.sType =
                                                        VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                                    .queueFamilyIndex = family,
                                                    .queueCount = 1,
                                                    .pQueuePriorities = &priority};
                const VkDeviceCreateInfo info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                              .pNext = &features,
                                              .queueCreateInfoCount = 1,
                                              .pQueueCreateInfos = &queue,
                                              .enabledExtensionCount = 1,
                                              .ppEnabledExtensionNames = &extension};
                Check(vkCreateDevice(adapter, &info, nullptr, &device), "vkCreateDevice");
                physical = adapter;
                queueFamily = family;
                return true;
            }

            void CreateBindings(Capacity capacity)
            {
                constexpr VkDescriptorType types[]{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
                const VkMutableDescriptorTypeListEXT lists[]{{}, {2, types}};
                const VkMutableDescriptorTypeCreateInfoEXT mutableInfo{
                    .sType = VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT,
                    .mutableDescriptorTypeListCount = 2,
                    .pMutableDescriptorTypeLists = lists};
                constexpr VkDescriptorBindingFlags flags =
                    VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                    VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                    VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
                constexpr VkDescriptorBindingFlags bindingFlags[]{flags, flags};
                const VkDescriptorSetLayoutBindingFlagsCreateInfo bindings{
                    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                    .pNext = &mutableInfo,
                    .bindingCount = 2,
                    .pBindingFlags = bindingFlags};
                const VkDescriptorSetLayoutBinding global[]{
                    {0, VK_DESCRIPTOR_TYPE_SAMPLER, capacity.samplers, kShaderStages},
                    {2, VK_DESCRIPTOR_TYPE_MUTABLE_EXT, capacity.resources, kShaderStages}};
                const VkDescriptorSetLayoutBinding pass{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                                                        kShaderStages};
                const std::array<VkDescriptorSetLayoutCreateInfo, 2> descriptions{
                    {{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                      .pNext = &bindings,
                      .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                      .bindingCount = 2,
                      .pBindings = global},
                     {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                      .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT,
                      .bindingCount = 1,
                      .pBindings = &pass}}};
                for (size_t index = 0; index < sets.size(); ++index)
                {
                    VkDescriptorSetLayoutSupport support{
                        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
                    vkGetDescriptorSetLayoutSupport(device, &descriptions[index], &support);
                    if (!support.supported)
                    {
                        throw std::runtime_error(std::format(
                            "Vulkan set layout {} unsupported after device creation", index));
                    }
                    Check(vkCreateDescriptorSetLayout(device, &descriptions[index], nullptr,
                                                      &sets[index]),
                          "vkCreateDescriptorSetLayout");
                }
                const VkPushConstantRange push{kShaderStages, 0, kPushSize};
                const VkPipelineLayoutCreateInfo layoutInfo{
                    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                    .setLayoutCount = static_cast<uint32_t>(sets.size()),
                    .pSetLayouts = sets.data(),
                    .pushConstantRangeCount = 1,
                    .pPushConstantRanges = &push};
                Check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout),
                      "vkCreatePipelineLayout");
                const VkDescriptorPoolSize sizes[]{
                    {VK_DESCRIPTOR_TYPE_SAMPLER, capacity.samplers},
                    {VK_DESCRIPTOR_TYPE_MUTABLE_EXT, capacity.resources}};
                const VkDescriptorPoolCreateInfo info{
                    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                    .pNext = &mutableInfo,
                    .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                    .maxSets = 1,
                    .poolSizeCount = 2,
                    .pPoolSizes = sizes};
                Check(vkCreateDescriptorPool(device, &info, nullptr, &pool),
                      "vkCreateDescriptorPool");
                const VkDescriptorSetAllocateInfo alloc{
                    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                    .descriptorPool = pool,
                    .descriptorSetCount = 1,
                    .pSetLayouts = sets.data()};
                Check(vkAllocateDescriptorSets(device, &alloc, &globalSet),
                      "vkAllocateDescriptorSets");
                std::cout << "Created requested resource capacity " << capacity.resources
                          << ", sampler capacity " << capacity.samplers << "; push range "
                          << kPushSize << " bytes, vertex|fragment|compute\n";
            }

            void CreatePipeline(std::span<const uint32_t> shader)
            {
                const VkShaderModuleCreateInfo shaderInfo{
                    .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                    .codeSize = shader.size_bytes(),
                    .pCode = shader.data()};
                Check(vkCreateShaderModule(device, &shaderInfo, nullptr, &module),
                      "vkCreateShaderModule");
                const VkComputePipelineCreateInfo info{
                    .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                    .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                              .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                              .module = module,
                              .pName = "main"},
                    .layout = layout};
                Check(
                    vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline),
                    "vkCreateComputePipelines");
            }

            void Allocate(VkMemoryRequirements requirements, VkMemoryPropertyFlags flags,
                          VkDeviceMemory& memory)
            {
                VkPhysicalDeviceMemoryProperties properties{};
                vkGetPhysicalDeviceMemoryProperties(physical, &properties);
                for (uint32_t type = 0; type < properties.memoryTypeCount; ++type)
                {
                    if ((requirements.memoryTypeBits & (1u << type)) &&
                        (properties.memoryTypes[type].propertyFlags & flags) == flags)
                    {
                        const VkMemoryAllocateInfo info{.sType =
                                                            VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                                        .allocationSize = requirements.size,
                                                        .memoryTypeIndex = type};
                        Check(vkAllocateMemory(device, &info, nullptr, &memory),
                              "vkAllocateMemory");
                        return;
                    }
                }
                throw std::runtime_error("No matching Vulkan memory type");
            }

            void CreateBuffer(Buffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage,
                              VkMemoryPropertyFlags flags)
            {
                const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                              .size = size,
                                              .usage = usage,
                                              .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
                Check(vkCreateBuffer(device, &info, nullptr, &buffer.handle), "vkCreateBuffer");
                VkMemoryRequirements requirements{};
                vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
                Allocate(requirements, flags, buffer.memory);
                Check(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0),
                      "vkBindBufferMemory");
            }

            void CreateTexture(Texture& texture, VkFilter filter)
            {
                const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                             .imageType = VK_IMAGE_TYPE_2D,
                                             .format = kTextureFormat,
                                             .extent = {kTextureWidth, 1, 1},
                                             .mipLevels = 1,
                                             .arrayLayers = 1,
                                             .samples = VK_SAMPLE_COUNT_1_BIT,
                                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                                             .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                                      VK_IMAGE_USAGE_SAMPLED_BIT,
                                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
                Check(vkCreateImage(device, &info, nullptr, &texture.handle), "vkCreateImage");
                VkMemoryRequirements requirements{};
                vkGetImageMemoryRequirements(device, texture.handle, &requirements);
                Allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, texture.memory);
                Check(vkBindImageMemory(device, texture.handle, texture.memory, 0),
                      "vkBindImageMemory");
                const VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                                 .image = texture.handle,
                                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                                 .format = kTextureFormat,
                                                 .subresourceRange = kColorRange};
                Check(vkCreateImageView(device, &view, nullptr, &texture.view),
                      "vkCreateImageView");
                const VkSamplerCreateInfo sampler{
                    .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                    .magFilter = filter,
                    .minFilter = filter,
                    .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                    .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                    .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                    .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
                Check(vkCreateSampler(device, &sampler, nullptr, &texture.sampler),
                      "vkCreateSampler");
            }

            void CreateInputs(const Fixture& fixture)
            {
                CreateBuffer(upload, kUploadSize,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
                CreateBuffer(output, kOutputSize,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                CreateBuffer(readback, kOutputSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
                void* mapped = nullptr;
                Check(vkMapMemory(device, upload.memory, 0, VK_WHOLE_SIZE, 0, &mapped),
                      "vkMapMemory upload");
                std::memcpy(mapped, fixture.upload.data(), fixture.upload.size());
                const VkMappedMemoryRange range{.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                                                .memory = upload.memory,
                                                .size = VK_WHOLE_SIZE};
                const auto flushed = vkFlushMappedMemoryRanges(device, 1, &range);
                vkUnmapMemory(device, upload.memory);
                Check(flushed, "vkFlushMappedMemoryRanges");

                for (const auto views : kBufferViewGroups)
                {
                    for (const auto& view : views)
                    {
                        WriteBuffer(view.slot, upload.handle, view.offset, view.size);
                    }
                }
                WriteBuffer(kOutputSlot, output.handle, kOutputOffset, kLaneCount * sizeof(Record));
                for (uint32_t index = 0; index < textures.size(); ++index)
                {
                    auto& texture = textures[index];
                    CreateTexture(texture, index == 0 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
                    const VkDescriptorImageInfo image{.imageView = texture.view,
                                                      .imageLayout =
                                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    const VkDescriptorImageInfo sampler{.sampler = texture.sampler};
                    const VkWriteDescriptorSet writes[]{
                        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                         .dstSet = globalSet,
                         .dstBinding = 2,
                         .dstArrayElement = kFirstTextureSlot + index,
                         .descriptorCount = 1,
                         .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                         .pImageInfo = &image},
                        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                         .dstSet = globalSet,
                         .dstBinding = 0,
                         .dstArrayElement = 1 + index,
                         .descriptorCount = 1,
                         .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
                         .pImageInfo = &sampler}};
                    vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
                }
            }

            void WriteBuffer(uint32_t slot, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size)
            {
                const VkDescriptorBufferInfo view{buffer, offset, size};
                const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                                 .dstSet = globalSet,
                                                 .dstBinding = 2,
                                                 .dstArrayElement = slot,
                                                 .descriptorCount = 1,
                                                 .descriptorType =
                                                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                 .pBufferInfo = &view};
                vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            }

            std::vector<std::byte> Dispatch(const Fixture& fixture);
        };

        void ImageBarrier(VkCommandBuffer command, VkImage image, VkImageLayout before,
                          VkImageLayout after, VkPipelineStageFlags2 sourceStage,
                          VkAccessFlags2 sourceAccess, VkPipelineStageFlags2 targetStage,
                          VkAccessFlags2 targetAccess)
        {
            const VkImageMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                                .srcStageMask = sourceStage,
                                                .srcAccessMask = sourceAccess,
                                                .dstStageMask = targetStage,
                                                .dstAccessMask = targetAccess,
                                                .oldLayout = before,
                                                .newLayout = after,
                                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                .image = image,
                                                .subresourceRange = kColorRange};
            const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                              .imageMemoryBarrierCount = 1,
                                              .pImageMemoryBarriers = &barrier};
            vkCmdPipelineBarrier2(command, &dependency);
        }

        void BufferBarrier(VkCommandBuffer command, VkBuffer buffer,
                           VkPipelineStageFlags2 sourceStage, VkAccessFlags2 sourceAccess,
                           VkPipelineStageFlags2 targetStage, VkAccessFlags2 targetAccess)
        {
            const VkBufferMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                                 .srcStageMask = sourceStage,
                                                 .srcAccessMask = sourceAccess,
                                                 .dstStageMask = targetStage,
                                                 .dstAccessMask = targetAccess,
                                                 .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                 .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                 .buffer = buffer,
                                                 .size = VK_WHOLE_SIZE};
            const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                              .bufferMemoryBarrierCount = 1,
                                              .pBufferMemoryBarriers = &barrier};
            vkCmdPipelineBarrier2(command, &dependency);
        }

        std::vector<std::byte> Context::Dispatch(const Fixture& fixture)
        {
            const VkCommandPoolCreateInfo poolInfo{.sType =
                                                       VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                                   .queueFamilyIndex = queueFamily};
            Check(vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool),
                  "vkCreateCommandPool");
            const VkCommandBufferAllocateInfo allocation{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool = commandPool,
                .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1};
            VkCommandBuffer command{};
            Check(vkAllocateCommandBuffers(device, &allocation, &command),
                  "vkAllocateCommandBuffers");
            const VkCommandBufferBeginInfo begin{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            Check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
            for (uint32_t index = 0; index < textures.size(); ++index)
            {
                const auto image = textures[index].handle;
                ImageBarrier(command, image, VK_IMAGE_LAYOUT_UNDEFINED,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE,
                             VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COPY_BIT,
                             VK_ACCESS_2_TRANSFER_WRITE_BIT);
                const VkBufferImageCopy copy{
                    .bufferOffset = kTextureOffset + index * kViewAlignment,
                    .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                    .imageExtent = {kTextureWidth, 1, 1}};
                vkCmdCopyBufferToImage(command, upload.handle, image,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                ImageBarrier(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                             VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            }
            const VkBufferCopy initialize{kOutputInitializer, 0, kOutputSize};
            vkCmdCopyBuffer(command, upload.handle, output.handle, 1, &initialize);
            BufferBarrier(command, output.handle, VK_PIPELINE_STAGE_2_COPY_BIT,
                          VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1,
                                    &globalSet, 0, nullptr);
            const VkDescriptorBufferInfo constants{upload.handle, kPassOffset, kPassSize};
            const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                             .dstBinding = 0,
                                             .descriptorCount = 1,
                                             .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                             .pBufferInfo = &constants};
            const auto push = reinterpret_cast<PFN_vkCmdPushDescriptorSet>(
                vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSet"));
            if (!push)
            {
                throw std::runtime_error(
                    "vkCmdPushDescriptorSet unavailable after enabling pushDescriptor");
            }
            push(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 1, 1, &write);
            vkCmdPushConstants(command, layout, kShaderStages, 0, kPushSize, fixture.push.data());
            vkCmdDispatch(command, 1, 1, 1);
            BufferBarrier(command, output.handle,
                          VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            const VkBufferCopy copy{0, 0, kOutputSize};
            vkCmdCopyBuffer(command, output.handle, readback.handle, 1, &copy);
            BufferBarrier(command, readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT,
                          VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                          VK_ACCESS_2_HOST_READ_BIT);
            Check(vkEndCommandBuffer(command), "vkEndCommandBuffer");
            const VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            Check(vkCreateFence(device, &fenceInfo, nullptr, &fence), "vkCreateFence");
            VkQueue queue{};
            vkGetDeviceQueue(device, queueFamily, 0, &queue);
            const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                      .commandBufferCount = 1,
                                      .pCommandBuffers = &command};
            Check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
            pending = true;
            Check(vkWaitForFences(device, 1, &fence, VK_TRUE, 30'000'000'000),
                  "vkWaitForFences readback");
            pending = false;
            std::vector<std::byte> bytes(kOutputSize);
            void* mapped = nullptr;
            Check(vkMapMemory(device, readback.memory, 0, VK_WHOLE_SIZE, 0, &mapped),
                  "vkMapMemory readback");
            const VkMappedMemoryRange range{.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                                            .memory = readback.memory,
                                            .size = VK_WHOLE_SIZE};
            const auto invalidated = vkInvalidateMappedMemoryRanges(device, 1, &range);
            if (invalidated == VK_SUCCESS)
            {
                std::memcpy(bytes.data(), mapped, bytes.size());
            }
            vkUnmapMemory(device, readback.memory);
            Check(invalidated, "vkInvalidateMappedMemoryRanges");
            return bytes;
        }
    }

    std::vector<std::byte> RunBindlessProbe(std::span<const uint32_t> shader,
                                            const Fixture& fixture, Capacity capacity,
                                            std::string_view adapterFilter)
    {
        std::atomic_uint messages{};
        std::vector<std::byte> bytes;
        {
            Context context;
            context.CreateInstance(messages);
            context.CreateDevice(capacity, adapterFilter);
            context.CreateBindings(capacity);
            context.CreatePipeline(shader);
            context.CreateInputs(fixture);
            bytes = context.Dispatch(fixture);
        }
        const auto findings = messages.load();
        std::cout << "Vulkan validation warnings/errors " << findings << '\n';
        if (findings != 0)
        {
            throw std::runtime_error("Vulkan validation reported a warning or error");
        }
        return bytes;
    }
}
