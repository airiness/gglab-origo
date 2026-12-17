#include "BindlessRhiProbe.h"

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

    }

    std::unique_ptr<GatedReadback> BlockQueue(Device& device, BufferHandle readback)
    {
        return std::make_unique<VulkanGate>(
            static_cast<const vulkan::Device&>(RhiTestAccess::GetDeviceBackend(device)),
            static_cast<const vulkan::Buffer&>(RhiTestAccess::GetBufferBackend(device, readback)));
    }

    BackendKind GetProbeBackend()
    {
        return BackendKind::Vulkan;
    }
}
