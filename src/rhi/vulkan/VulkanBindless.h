#pragma once

#include "Backend.h"

#include <vulkan/vulkan_core.h>

namespace origo::rhi::vulkan
{
    struct Device;

    struct BindlessFeatures
    {
        void Enable(VkPhysicalDeviceFeatures& base, VkPhysicalDeviceVulkan12Features& features12,
                    VkPhysicalDeviceVulkan13Features& features13);

        VkPhysicalDeviceVulkan14Features features14{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
        VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutableType{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT};
    };

    [[nodiscard]] std::optional<uint32_t> FindGraphicsComputeQueue(VkPhysicalDevice gpu);
    [[nodiscard]] std::variant<BindlessInfo, RhiError>
    QueryBindless(VkPhysicalDevice gpu, const BindlessDesc& request,
                  std::vector<std::string>& reasons);

    void CheckBindlessLayoutLimits(const BindlessDesc& request,
                                   const VkPhysicalDeviceLimits& limits,
                                   const VkPhysicalDeviceVulkan12Properties& indexing,
                                   uint32_t maxPushDescriptors, std::vector<std::string>& reasons);

    class Bindless final : public detail::BindlessBackend
    {
    public:
        Bindless(Device& owner, BindlessInfo info);
        ~Bindless() override;

        [[nodiscard]] std::optional<RhiError> Initialize();
        BindlessInfo GetInfo() const override { return m_Info; }
        detail::PipelineResult CreatePipeline(const ComputePipelineDesc& desc) override;
        detail::PipelineResult CreatePipeline(const detail::RasterPipelineDesc& desc) override;
        [[nodiscard]] VkPipelineLayout GetLayout() const { return m_Layout; }
        WriteResult WriteTexture(uint32_t index, detail::TextureBackend& texture,
                                 uint32_t mip) override;
        WriteResult WriteBuffer(uint32_t index, DescriptorKind kind, detail::BufferBackend& buffer,
                                BufferRange range, uint32_t strideBytes) override;
        WriteResult WriteSampler(uint32_t index, const SamplerDesc& desc) override;
        void RecordBindings(detail::CommandStorage& storage,
                            const detail::PreparedBindings& bindings,
                            detail::BindPoint point) override;
        void RetainNativeUntilExit() override;

    private:
        Device& m_Owner;
        BindlessInfo m_Info;
        std::array<VkDescriptorSetLayout, shader::bindless::kVulkanSetCount> m_SetLayouts{};
        VkPipelineLayout m_Layout = VK_NULL_HANDLE;
        VkDescriptorPool m_Pool = VK_NULL_HANDLE;
        VkDescriptorSet m_Set = VK_NULL_HANDLE;
        PFN_vkCmdPushDescriptorSet m_PushDescriptors = nullptr;
    };
}
