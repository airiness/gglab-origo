#include "VulkanBindless.h"

#include "BindlessLimits.h"

#include "VulkanCommandList.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"
#include "VulkanResults.h"

#include <algorithm>
#include <format>
#include <iterator>

namespace origo::rhi::vulkan
{
    namespace
    {
        namespace abi = shader::bindless;
        constexpr VkShaderStageFlags kBindlessStages =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        VkShaderStageFlags BindlessStages(bool mesh)
        {
            return mesh ? kBindlessStages | VK_SHADER_STAGE_MESH_BIT_EXT : kBindlessStages;
        }

        constexpr std::array kMutableTypes{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
        constexpr VkFormat kSampledFormat = VK_FORMAT_R8G8B8A8_UNORM;

        struct LayoutShape
        {
            VkDescriptorSetLayoutBinding sampler;
            VkDescriptorSetLayoutBinding resource;
            VkDescriptorSetLayoutBinding pass;
        };

        LayoutShape DescribeLayouts(const BindlessDesc& desc)
        {
            const auto stages = BindlessStages(desc.meshShader);
            return {{abi::kVulkanSamplerBinding, VK_DESCRIPTOR_TYPE_SAMPLER, desc.samplerCapacity,
                     stages},
                    {abi::kVulkanResourceBinding, VK_DESCRIPTOR_TYPE_MUTABLE_EXT,
                     desc.resourceCapacity, stages},
                    {abi::kVulkanPassBinding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages}};
        }

        template <typename Features> struct RequiredFeature
        {
            VkBool32 Features::* member;
            const char* name;
        };

        constexpr RequiredFeature<VkPhysicalDeviceFeatures> kRequiredCore[]{
            {&VkPhysicalDeviceFeatures::shaderSampledImageArrayDynamicIndexing,
             "shaderSampledImageArrayDynamicIndexing"},
            {&VkPhysicalDeviceFeatures::shaderStorageBufferArrayDynamicIndexing,
             "shaderStorageBufferArrayDynamicIndexing"},
        };

        constexpr RequiredFeature<VkPhysicalDeviceVulkan12Features> kRequiredIndexing[]{
            {&VkPhysicalDeviceVulkan12Features::shaderSampledImageArrayNonUniformIndexing,
             "shaderSampledImageArrayNonUniformIndexing"},
            {&VkPhysicalDeviceVulkan12Features::shaderStorageBufferArrayNonUniformIndexing,
             "shaderStorageBufferArrayNonUniformIndexing"},
            {&VkPhysicalDeviceVulkan12Features::descriptorBindingSampledImageUpdateAfterBind,
             "descriptorBindingSampledImageUpdateAfterBind"},
            {&VkPhysicalDeviceVulkan12Features::descriptorBindingStorageBufferUpdateAfterBind,
             "descriptorBindingStorageBufferUpdateAfterBind"},
            {&VkPhysicalDeviceVulkan12Features::descriptorBindingUpdateUnusedWhilePending,
             "descriptorBindingUpdateUnusedWhilePending"},
            {&VkPhysicalDeviceVulkan12Features::descriptorBindingPartiallyBound,
             "descriptorBindingPartiallyBound"},
            {&VkPhysicalDeviceVulkan12Features::runtimeDescriptorArray, "runtimeDescriptorArray"},
        };

        void RecordMissingFeature(bool available, const char* feature,
                                  std::vector<std::string>& reasons)
        {
            if (!available)
            {
                reasons.emplace_back(std::string(feature) + " unavailable");
            }
        }

        void CheckLimit(uint64_t requested, uint64_t limit, const char* name,
                        std::vector<std::string>& reasons)
        {
            if (requested > limit)
            {
                reasons.push_back(std::format("{} needs {}, supports {}", name, requested, limit));
            }
        }

        VkSamplerAddressMode ToNative(SamplerAddress address)
        {
            return address == SamplerAddress::Clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                                    : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }

        template <typename Handle, auto Destroy>
        struct DescriptorPayload final : detail::DescriptorBackend
        {
            explicit DescriptorPayload(Device& owner) : owner(owner) {}
            ~DescriptorPayload() override
            {
                if (handle && !owner.retainNative)
                {
                    Destroy(owner.device, handle, nullptr);
                }
            }
            Device& owner;
            Handle handle = VK_NULL_HANDLE;
        };
    }

    void BindlessFeatures::Enable(VkPhysicalDeviceFeatures& base,
                                  VkPhysicalDeviceVulkan12Features& features12,
                                  VkPhysicalDeviceVulkan13Features& features13)
    {
        for (const auto& feature : kRequiredCore)
        {
            base.*feature.member = VK_TRUE;
        }
        for (const auto& feature : kRequiredIndexing)
        {
            features12.*feature.member = VK_TRUE;
        }
        mutableType.mutableDescriptorType = VK_TRUE;
        mutableType.pNext = features13.pNext;
        features14.pushDescriptor = VK_TRUE;
        features14.pNext = &mutableType;
        features13.pNext = &features14;
    }

    std::optional<uint32_t> FindGraphicsComputeQueue(VkPhysicalDevice gpu)
    {
        uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
        constexpr auto flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        for (uint32_t index = 0; index < count; ++index)
        {
            if ((families[index].queueFlags & flags) == flags && families[index].queueCount)
            {
                return index;
            }
        }
        return {};
    }

    void CheckBindlessLayoutLimits(const BindlessDesc& request,
                                   const VkPhysicalDeviceLimits& limits,
                                   const VkPhysicalDeviceVulkan12Properties& indexing,
                                   uint32_t maxPushDescriptors, std::vector<std::string>& reasons)
    {
        const auto layout = DescribeLayouts(request);
        const auto samplers = layout.sampler.descriptorCount;
        const auto resources = layout.resource.descriptorCount;
        const auto constants = layout.pass.descriptorCount;
        // Every binding uses the same stage visibility. Only the pushed UBO is counted in
        // the ordinary limits. Mutable entries count in both supported type limits, but once
        // in the per-stage resource budget. Standalone samplers have their own limits.
        CheckLimit(constants, limits.maxPerStageDescriptorUniformBuffers,
                   "maxPerStageDescriptorUniformBuffers", reasons);
        CheckLimit(constants, limits.maxDescriptorSetUniformBuffers,
                   "maxDescriptorSetUniformBuffers", reasons);
        CheckLimit(constants, limits.maxPerStageResources, "maxPerStageResources", reasons);
        CheckLimit(constants, indexing.maxPerStageDescriptorUpdateAfterBindUniformBuffers,
                   "maxPerStageDescriptorUpdateAfterBindUniformBuffers", reasons);
        CheckLimit(constants, indexing.maxDescriptorSetUpdateAfterBindUniformBuffers,
                   "maxDescriptorSetUpdateAfterBindUniformBuffers", reasons);
        CheckLimit(samplers, indexing.maxPerStageDescriptorUpdateAfterBindSamplers,
                   "maxPerStageDescriptorUpdateAfterBindSamplers", reasons);
        CheckLimit(samplers, indexing.maxDescriptorSetUpdateAfterBindSamplers,
                   "maxDescriptorSetUpdateAfterBindSamplers", reasons);
        CheckLimit(resources, indexing.maxPerStageDescriptorUpdateAfterBindSampledImages,
                   "maxPerStageDescriptorUpdateAfterBindSampledImages", reasons);
        CheckLimit(resources, indexing.maxDescriptorSetUpdateAfterBindSampledImages,
                   "maxDescriptorSetUpdateAfterBindSampledImages", reasons);
        CheckLimit(resources, indexing.maxPerStageDescriptorUpdateAfterBindStorageBuffers,
                   "maxPerStageDescriptorUpdateAfterBindStorageBuffers", reasons);
        CheckLimit(resources, indexing.maxDescriptorSetUpdateAfterBindStorageBuffers,
                   "maxDescriptorSetUpdateAfterBindStorageBuffers", reasons);
        CheckLimit(uint64_t{resources} + constants, indexing.maxPerStageUpdateAfterBindResources,
                   "maxPerStageUpdateAfterBindResources", reasons);
        CheckLimit(uint64_t{resources} + samplers, indexing.maxUpdateAfterBindDescriptorsInAllPools,
                   "maxUpdateAfterBindDescriptorsInAllPools", reasons);
        CheckLimit(abi::kVulkanSetCount, limits.maxBoundDescriptorSets, "maxBoundDescriptorSets",
                   reasons);
        CheckLimit(constants, maxPushDescriptors, "maxPushDescriptors", reasons);
        CheckLimit(abi::kPushDataSizeBytes, limits.maxPushConstantsSize, "maxPushConstantsSize",
                   reasons);
        CheckLimit(detail::kPassConstantRangeGranularityBytes, limits.maxUniformBufferRange,
                   "maxUniformBufferRange", reasons);
        CheckLimit(sizeof(uint32_t), limits.maxStorageBufferRange, "maxStorageBufferRange",
                   reasons);
    }

    std::variant<BindlessInfo, RhiError> QueryBindless(VkPhysicalDevice gpu,
                                                       const BindlessDesc& request,
                                                       std::vector<std::string>& reasons)
    {
        uint32_t count = 0;
        auto result = vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
        if (result != VK_SUCCESS)
        {
            return Error("vkEnumerateDeviceExtensionProperties", "bindless extensions", result);
        }
        std::vector<VkExtensionProperties> extensions(count);
        result = vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data());
        if (result != VK_SUCCESS)
        {
            return Error("vkEnumerateDeviceExtensionProperties", "bindless extensions", result);
        }
        RecordMissingFeature(
            std::ranges::any_of(extensions,
                                [](const VkExtensionProperties& extension)
                                {
                                    return std::string_view(extension.extensionName) ==
                                           VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME;
                                }),
            VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME, reasons);

        const bool queryMesh =
            request.meshShader &&
            std::ranges::any_of(extensions,
                                [](const VkExtensionProperties& extension)
                                {
                                    return std::string_view(extension.extensionName) ==
                                           VK_EXT_MESH_SHADER_EXTENSION_NAME;
                                });
        VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
        BindlessFeatures additional;
        if (queryMesh)
        {
            additional.mutableType.pNext = &meshFeatures;
        }
        additional.features14.pNext = &additional.mutableType;
        VkPhysicalDeviceVulkan12Features indexing{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        indexing.pNext = &additional.features14;
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        features.pNext = &indexing;
        vkGetPhysicalDeviceFeatures2(gpu, &features);
        for (const auto& feature : kRequiredCore)
        {
            RecordMissingFeature(features.features.*feature.member, feature.name, reasons);
        }
        for (const auto& feature : kRequiredIndexing)
        {
            RecordMissingFeature(indexing.*feature.member, feature.name, reasons);
        }
        RecordMissingFeature(additional.features14.pushDescriptor, "pushDescriptor", reasons);
        RecordMissingFeature(additional.mutableType.mutableDescriptorType, "mutableDescriptorType",
                             reasons);

        if (request.meshShader)
        {
            RecordMissingFeature(queryMesh, VK_EXT_MESH_SHADER_EXTENSION_NAME, reasons);
            if (queryMesh)
            {
                RecordMissingFeature(meshFeatures.meshShader, "meshShader", reasons);
            }
        }
        VkFormatProperties format{};
        vkGetPhysicalDeviceFormatProperties(gpu, kSampledFormat, &format);
        constexpr auto required =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        RecordMissingFeature((format.optimalTilingFeatures & required) == required,
                             "RGBA8 sampling and linear filtering", reasons);

        VkPhysicalDevicePushDescriptorProperties push{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES};
        VkPhysicalDeviceVulkan12Properties limits12{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
        VkPhysicalDeviceMeshShaderPropertiesEXT mesh{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT};
        if (meshFeatures.meshShader)
        {
            push.pNext = &mesh;
        }
        limits12.pNext = &push;
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &limits12;
        vkGetPhysicalDeviceProperties2(gpu, &properties);
        const auto& limits = properties.properties.limits;
        CheckBindlessLayoutLimits(request, limits, limits12, push.maxPushDescriptors, reasons);
        BindlessInfo info{BindlessStrategy::VulkanMutableV1, request.resourceCapacity,
                          request.samplerCapacity,           limits.minStorageBufferOffsetAlignment,
                          limits.maxStorageBufferRange,      limits.minUniformBufferOffsetAlignment,
                          limits.maxUniformBufferRange};
        if (meshFeatures.meshShader)
        {
            info.meshShader = MeshShaderLimits{std::to_array(mesh.maxMeshWorkGroupSize),
                                               mesh.maxMeshWorkGroupInvocations,
                                               mesh.maxMeshOutputVertices,
                                               mesh.maxMeshOutputPrimitives,
                                               mesh.maxMeshOutputMemorySize,
                                               mesh.maxMeshSharedMemorySize,
                                               std::to_array(mesh.maxMeshWorkGroupCount),
                                               mesh.maxMeshWorkGroupTotalCount};
        }
        return info;
    }

    Bindless::Bindless(Device& owner, BindlessInfo info) : m_Owner(owner), m_Info(info)
    {
    }

    Bindless::~Bindless()
    {
        if (!m_Owner.retainNative)
        {
            const auto device = m_Owner.device;
            vkDestroyDescriptorPool(device, m_Pool, nullptr);
            vkDestroyPipelineLayout(device, m_Layout, nullptr);
            for (auto layout : m_SetLayouts)
            {
                vkDestroyDescriptorSetLayout(device, layout, nullptr);
            }
        }
    }

    std::optional<RhiError> Bindless::Initialize()
    {
        const auto device = m_Owner.device;
        m_PushDescriptors = reinterpret_cast<PFN_vkCmdPushDescriptorSet>(
            vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSet"));
        if (!m_PushDescriptors)
        {
            return RhiError{"vkGetDeviceProcAddr",
                            "vkCmdPushDescriptorSet unavailable on the enabled device"};
        }
        const auto layout = DescribeLayouts(
            {m_Info.resourceCapacity, m_Info.samplerCapacity, m_Info.meshShader.has_value()});
        const std::array globalBindings{layout.sampler, layout.resource};
        const VkMutableDescriptorTypeListEXT types[]{
            {}, {static_cast<uint32_t>(kMutableTypes.size()), kMutableTypes.data()}};
        const VkMutableDescriptorTypeCreateInfoEXT mutableInfo{
            .sType = VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT,
            .mutableDescriptorTypeListCount = static_cast<uint32_t>(std::size(types)),
            .pMutableDescriptorTypeLists = types};
        constexpr VkDescriptorBindingFlags flags =
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
        std::array<VkDescriptorBindingFlags, globalBindings.size()> bindingFlags;
        bindingFlags.fill(flags);
        const VkDescriptorSetLayoutBindingFlagsCreateInfo bindings{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            .pNext = &mutableInfo,
            .bindingCount = static_cast<uint32_t>(bindingFlags.size()),
            .pBindingFlags = bindingFlags.data()};
        std::array<VkDescriptorSetLayoutCreateInfo, abi::kVulkanSetCount> descriptions{};
        descriptions[abi::kVulkanGlobalSet] = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext = &bindings,
            .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
            .bindingCount = static_cast<uint32_t>(globalBindings.size()),
            .pBindings = globalBindings.data()};
        descriptions[abi::kVulkanPassSet] = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT,
            .bindingCount = 1,
            .pBindings = &layout.pass};
        for (size_t index = 0; index < descriptions.size(); ++index)
        {
            VkDescriptorSetLayoutSupport support{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
            vkGetDescriptorSetLayoutSupport(device, &descriptions[index], &support);
            if (!support.supported)
            {
                return RhiError{
                    "vkGetDescriptorSetLayoutSupport",
                    std::format("bindless set {} unsupported on the enabled device", index)};
            }
            VkDescriptorSetLayout native = VK_NULL_HANDLE;
            const auto result =
                vkCreateDescriptorSetLayout(device, &descriptions[index], nullptr, &native);
            if (result != VK_SUCCESS)
            {
                return Error("vkCreateDescriptorSetLayout", "bindless layout", result);
            }
            m_SetLayouts[index] = native;
        }
        const VkPushConstantRange pushRange{.stageFlags = layout.pass.stageFlags,
                                            .offset = abi::kVulkanPushOffsetBytes,
                                            .size = abi::kPushDataSizeBytes};
        const VkPipelineLayoutCreateInfo pipeline{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = static_cast<uint32_t>(m_SetLayouts.size()),
            .pSetLayouts = m_SetLayouts.data(),
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &pushRange};
        VkPipelineLayout nativeLayout = VK_NULL_HANDLE;
        auto result = vkCreatePipelineLayout(device, &pipeline, nullptr, &nativeLayout);
        if (result != VK_SUCCESS)
        {
            return Error("vkCreatePipelineLayout", "bindless layout", result);
        }
        m_Layout = nativeLayout;

        const VkDescriptorPoolSize sizes[]{
            {VK_DESCRIPTOR_TYPE_SAMPLER, layout.sampler.descriptorCount},
            {VK_DESCRIPTOR_TYPE_MUTABLE_EXT, layout.resource.descriptorCount}};
        const VkDescriptorPoolCreateInfo pool{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .pNext = &mutableInfo,
            .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
            .maxSets = 1,
            .poolSizeCount = static_cast<uint32_t>(std::size(sizes)),
            .pPoolSizes = sizes};
        VkDescriptorPool nativePool = VK_NULL_HANDLE;
        result = vkCreateDescriptorPool(device, &pool, nullptr, &nativePool);
        if (result != VK_SUCCESS)
        {
            return Error("vkCreateDescriptorPool", "bindless pool", result);
        }
        m_Pool = nativePool;
        const VkDescriptorSetAllocateInfo allocation{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_Pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &m_SetLayouts[abi::kVulkanGlobalSet]};
        result = vkAllocateDescriptorSets(device, &allocation, &m_Set);
        if (result != VK_SUCCESS)
        {
            return Error("vkAllocateDescriptorSets", "bindless descriptors", result);
        }
        return {};
    }

    Bindless::WriteResult Bindless::WriteTexture(uint32_t index, detail::TextureBackend& texture,
                                                 uint32_t mip)
    {
        auto payload =
            std::make_unique<DescriptorPayload<VkImageView, vkDestroyImageView>>(m_Owner);
        const VkImageViewCreateInfo view{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = static_cast<const Image&>(texture).image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = kSampledFormat,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1}};
        VkImageView native = VK_NULL_HANDLE;
        const auto result = vkCreateImageView(m_Owner.device, &view, nullptr, &native);
        if (result != VK_SUCCESS)
        {
            return Error("vkCreateImageView", "bindless sampled texture", result);
        }
        payload->handle = native;
        const VkDescriptorImageInfo image{.imageView = native,
                                          .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = m_Set,
                                         .dstBinding = abi::kVulkanResourceBinding,
                                         .dstArrayElement = index,
                                         .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                         .pImageInfo = &image};
        vkUpdateDescriptorSets(m_Owner.device, 1, &write, 0, nullptr);
        return payload;
    }

    Bindless::WriteResult Bindless::WriteBuffer(uint32_t index, DescriptorKind,
                                                detail::BufferBackend& buffer, BufferRange range,
                                                uint32_t)
    {
        const VkDescriptorBufferInfo bufferInfo{static_cast<const Buffer&>(buffer).buffer,
                                                range.offsetBytes, range.sizeBytes};
        const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = m_Set,
                                         .dstBinding = abi::kVulkanResourceBinding,
                                         .dstArrayElement = index,
                                         .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                         .pBufferInfo = &bufferInfo};
        vkUpdateDescriptorSets(m_Owner.device, 1, &write, 0, nullptr);
        return {};
    }

    Bindless::WriteResult Bindless::WriteSampler(uint32_t index, const SamplerDesc& desc)
    {
        auto payload = std::make_unique<DescriptorPayload<VkSampler, vkDestroySampler>>(m_Owner);
        const auto filter =
            desc.filter == SamplerFilter::Point ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        const VkSamplerCreateInfo sampler{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                          .magFilter = filter,
                                          .minFilter = filter,
                                          .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                          .addressModeU = ToNative(desc.addressU),
                                          .addressModeV = ToNative(desc.addressV),
                                          .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkSampler native = VK_NULL_HANDLE;
        const auto result = vkCreateSampler(m_Owner.device, &sampler, nullptr, &native);
        if (result != VK_SUCCESS)
        {
            return Error("vkCreateSampler", "bindless sampler", result);
        }
        payload->handle = native;
        const VkDescriptorImageInfo samplerInfo{.sampler = native};
        const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = m_Set,
                                         .dstBinding = abi::kVulkanSamplerBinding,
                                         .dstArrayElement = index,
                                         .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
                                         .pImageInfo = &samplerInfo};
        vkUpdateDescriptorSets(m_Owner.device, 1, &write, 0, nullptr);
        return payload;
    }

    void Bindless::RecordBindings(detail::CommandStorage& storage,
                                  const detail::PreparedBindings& bindings,
                                  detail::BindPoint bindPoint)
    {
        const auto commands = static_cast<GraphicsCommands&>(storage).commands;
        const auto point = bindPoint == detail::BindPoint::Compute
                               ? VK_PIPELINE_BIND_POINT_COMPUTE
                               : VK_PIPELINE_BIND_POINT_GRAPHICS;
        vkCmdBindDescriptorSets(commands, point, m_Layout, abi::kVulkanGlobalSet, 1, &m_Set, 0,
                                nullptr);
        if (bindings.constants)
        {
            const auto& constants = *bindings.constants;
            const VkDescriptorBufferInfo buffer{
                static_cast<const Buffer&>(*constants.buffer).buffer, constants.range.offsetBytes,
                constants.range.sizeBytes};
            const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                             .dstBinding = abi::kVulkanPassBinding,
                                             .descriptorCount = 1,
                                             .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                             .pBufferInfo = &buffer};
            m_PushDescriptors(commands, point, m_Layout, abi::kVulkanPassSet, 1, &write);
        }
        vkCmdPushConstants(commands, m_Layout, BindlessStages(m_Info.meshShader.has_value()),
                           abi::kVulkanPushOffsetBytes, abi::kPushDataSizeBytes,
                           bindings.push.data());
    }

    void Bindless::RetainNativeUntilExit()
    {
        m_Owner.RetainNativeUntilExit();
    }
}
