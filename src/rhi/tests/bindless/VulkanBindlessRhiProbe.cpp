#include "BindlessRhiProbe.h"

#include "VulkanBindless.h"
#include "VulkanCommandList.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"
#include "RhiTestAccess.h"

#include <vk_mem_alloc.h>

#include <cstring>
#include <format>

namespace origo::rhi::test
{
    using detail::RhiTestAccess;

    namespace
    {
        void CheckVk(VkResult result, const char* operation)
        {
            if (result != VK_SUCCESS)
            {
                throw std::runtime_error(
                    std::format("{}: VkResult {}", operation, static_cast<int>(result)));
            }
        }

        void CheckLayoutLimits()
        {
            constexpr BindlessDesc request{10, 3};
            VkPhysicalDeviceLimits limits{};
            limits.maxPerStageDescriptorUniformBuffers = 1;
            limits.maxDescriptorSetUniformBuffers = 1;
            limits.maxPerStageResources = 1;
            limits.maxBoundDescriptorSets = 2;
            limits.maxPushConstantsSize = kPushSize;
            limits.maxUniformBufferRange = kPassSize;
            limits.maxStorageBufferRange = 4;
            VkPhysicalDeviceVulkan12Properties indexing{};
            indexing.maxPerStageDescriptorUpdateAfterBindUniformBuffers = 1;
            indexing.maxDescriptorSetUpdateAfterBindUniformBuffers = 1;
            indexing.maxPerStageDescriptorUpdateAfterBindSamplers = request.samplerCapacity;
            indexing.maxDescriptorSetUpdateAfterBindSamplers = request.samplerCapacity;
            indexing.maxPerStageDescriptorUpdateAfterBindSampledImages = request.resourceCapacity;
            indexing.maxDescriptorSetUpdateAfterBindSampledImages = request.resourceCapacity;
            indexing.maxPerStageDescriptorUpdateAfterBindStorageBuffers = request.resourceCapacity;
            indexing.maxDescriptorSetUpdateAfterBindStorageBuffers = request.resourceCapacity;
            indexing.maxPerStageUpdateAfterBindResources = request.resourceCapacity + 1;
            indexing.maxUpdateAfterBindDescriptorsInAllPools =
                request.resourceCapacity + request.samplerCapacity;
            std::vector<std::string> reasons;
            vulkan::CheckBindlessLayoutLimits(request, limits, indexing, 1, reasons);
            if (!reasons.empty())
            {
                throw std::runtime_error("exact Vulkan layout budget was rejected");
            }
            --indexing.maxPerStageUpdateAfterBindResources;
            vulkan::CheckBindlessLayoutLimits(request, limits, indexing, 1, reasons);
            if (reasons.size() != 1 ||
                !reasons.front().starts_with("maxPerStageUpdateAfterBindResources"))
            {
                throw std::runtime_error(
                    "Vulkan layout did not count the push UBO in the combined budget");
            }
            reasons.clear();
            ++indexing.maxPerStageUpdateAfterBindResources;
            --indexing.maxUpdateAfterBindDescriptorsInAllPools;
            vulkan::CheckBindlessLayoutLimits(request, limits, indexing, 1, reasons);
            if (reasons.size() != 1 ||
                !reasons.front().starts_with("maxUpdateAfterBindDescriptorsInAllPools"))
            {
                throw std::runtime_error(
                    "Vulkan descriptor pool budget was not checked independently");
            }
        }

        class VulkanGate final : public GatedReadback
        {
        public:
            VulkanGate(const vulkan::Device& device, const vulkan::Buffer& readback)
                : m_Device(device.device), m_Queue(device.graphics.queue),
                  m_Timeline(device.graphics.timeline), m_Allocator(device.allocator),
                  m_Readback(readback.allocation)
            {
                const VkSemaphoreTypeCreateInfo timeline{
                    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
                const VkSemaphoreCreateInfo info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
                                                 .pNext = &timeline};
                CheckVk(vkCreateSemaphore(m_Device, &info, nullptr, &m_Gate),
                        "create gate semaphore");
                const VkSemaphoreSubmitInfo wait{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                                 .semaphore = m_Gate,
                                                 .value = 1,
                                                 .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
                const VkSubmitInfo2 gated{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                                          .waitSemaphoreInfoCount = 1,
                                          .pWaitSemaphoreInfos = &wait};
                const auto result = vkQueueSubmit2(m_Queue, 1, &gated, VK_NULL_HANDLE);
                if (result != VK_SUCCESS)
                {
                    vkDestroySemaphore(m_Device, m_Gate, nullptr);
                    CheckVk(result, "enqueue gate semaphore wait");
                }
            }

            ~VulkanGate() override
            {
                if (!m_Opened)
                {
                    static_cast<void>(Open());
                }
                if (m_Finished || vkQueueWaitIdle(m_Queue) == VK_SUCCESS)
                {
                    vkDestroySemaphore(m_Device, m_Gate, nullptr);
                }
            }

            void Release() override { CheckVk(Open(), "release queue gate"); }

            std::vector<std::byte> Finish(uint64_t value) override
            {
                Release();
                const VkSemaphoreWaitInfo wait{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                               .semaphoreCount = 1,
                                               .pSemaphores = &m_Timeline,
                                               .pValues = &value};
                CheckVk(vkWaitSemaphores(m_Device, &wait, 5'000'000'000),
                        "wait on retained queue timeline");
                m_Finished = true;
                std::vector<std::byte> bytes(kOutputSize);
                void* mapped = nullptr;
                CheckVk(vmaMapMemory(m_Allocator, m_Readback, &mapped), "map retained readback");
                const auto result =
                    vmaInvalidateAllocation(m_Allocator, m_Readback, 0, bytes.size());
                if (result == VK_SUCCESS)
                {
                    std::memcpy(bytes.data(), mapped, bytes.size());
                }
                vmaUnmapMemory(m_Allocator, m_Readback);
                CheckVk(result, "invalidate retained readback");
                return bytes;
            }

        private:
            VkResult Open()
            {
                const VkSemaphoreSignalInfo signal{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
                                                   .semaphore = m_Gate,
                                                   .value = 1};
                const auto result = vkSignalSemaphore(m_Device, &signal);
                m_Opened = result == VK_SUCCESS;
                return result;
            }

            VkDevice m_Device;
            VkQueue m_Queue;
            VkSemaphore m_Timeline;
            VmaAllocator m_Allocator;
            VmaAllocation m_Readback;
            VkSemaphore m_Gate = VK_NULL_HANDLE;
            bool m_Opened = false;
            bool m_Finished = false;
        };

        class VulkanCompute final : public ComputeDispatch
        {
        public:
            using ComputeDispatch::ComputeDispatch;

            std::unique_ptr<GatedReadback> Block(Device& device, BufferHandle readback) override
            {
                return std::make_unique<VulkanGate>(
                    static_cast<const vulkan::Device&>(RhiTestAccess::GetDeviceBackend(device)),
                    static_cast<const vulkan::Buffer&>(
                        RhiTestAccess::GetBufferBackend(device, readback)));
            }
        };
    }

    void RecordTestDispatch(Queue& queue)
    {
        vkCmdDispatch(
            static_cast<const vulkan::GraphicsCommands&>(RhiTestAccess::GetCommands(queue))
                .commands,
            1, 1, 1);
    }

    void RecordTestDraw(Device& device, TextureHandle)
    {
        const auto commands = static_cast<const vulkan::GraphicsCommands&>(
                                  RhiTestAccess::GetCommands(device.GetGraphicsQueue()))
                                  .commands;
        const VkViewport viewport{0, 4, 4, -4, 0, 1};
        const VkRect2D rect{{0, 0}, {4, 4}};
        vkCmdSetViewport(commands, 0, 1, &viewport);
        vkCmdSetScissor(commands, 0, 1, &rect);
        vkCmdDraw(commands, 3, 1, 0, 0);
    }

    BackendKind GetProbeBackend()
    {
        return BackendKind::Vulkan;
    }

    std::unique_ptr<ComputeDispatch> CreateComputeDispatch(OwnedComputePipeline pipeline)
    {
        CheckLayoutLimits();
        return std::make_unique<VulkanCompute>(std::move(pipeline));
    }
}
