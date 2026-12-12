#include "TestExitCode.h"

#include "ContractTestSupport.h"
#include "DynamicBufferTests.h"
#include "RhiTestAccess.h"
#include "vulkan/VulkanDevice.h"
#include "vulkan/VulkanResources.h"
#include "vulkan/VulkanResults.h"

#include <origo/core/Require.h>

#include <vk_mem_alloc.h>

#include <cstdio>
#include <cstdlib>
#include <iostream>

namespace
{
    namespace rhi = origo::rhi;
    using rhi::detail::RhiTestAccess;
    using namespace rhi::tests;

    constexpr uint64_t kGateValue = 1;
    constexpr uint64_t kWaitNs = 5'000'000'000;

    void CheckVulkan(VkResult result, const char* operation)
    {
        if (result != VK_SUCCESS)
        {
            CheckError(rhi::vulkan::Error(operation, "queue gate", result));
        }
    }

    class QueueGate
    {
    public:
        explicit QueueGate(const rhi::vulkan::Device& native) : m_Native(native)
        {
            VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            semaphore.pNext = &type;
            CheckVulkan(vkCreateSemaphore(m_Native.device, &semaphore, nullptr, &m_Semaphore),
                        "vkCreateSemaphore");
            const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            const auto result = vkCreateFence(m_Native.device, &fence, nullptr, &m_Fence);
            if (result != VK_SUCCESS)
            {
                vkDestroySemaphore(m_Native.device, m_Semaphore, nullptr);
                CheckVulkan(result, "vkCreateFence");
            }
        }

        QueueGate(const QueueGate&) = delete;
        QueueGate& operator=(const QueueGate&) = delete;

        ~QueueGate()
        {
            if (m_Submitted)
            {
                const auto signal = m_Released ? VK_SUCCESS : Signal();
                const auto completion =
                    signal == VK_SUCCESS
                        ? vkWaitForFences(m_Native.device, 1, &m_Fence, VK_TRUE, kWaitNs)
                        : signal;
                if (completion != VK_SUCCESS && completion != VK_ERROR_DEVICE_LOST)
                {
                    std::fprintf(stderr, "Vulkan queue gate did not drain: VkResult %d\n",
                                 static_cast<int>(completion));
                    std::abort();
                }
            }
            vkDestroyFence(m_Native.device, m_Fence, nullptr);
            vkDestroySemaphore(m_Native.device, m_Semaphore, nullptr);
        }

        void Block()
        {
            // The wait covers later commands on this queue. The fence protects the test semaphore.
            VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            wait.semaphore = m_Semaphore;
            wait.value = kGateValue;
            wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
            CheckVulkan(vkQueueSubmit2(m_Native.graphics.queue, 1, &submit, m_Fence),
                        "vkQueueSubmit2");
            m_Submitted = true;
        }

        void Release()
        {
            CheckVulkan(Signal(), "vkSignalSemaphore");
            m_Released = true;
        }

    private:
        VkResult Signal() const
        {
            VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
            signal.semaphore = m_Semaphore;
            signal.value = kGateValue;
            return vkSignalSemaphore(m_Native.device, &signal);
        }

        const rhi::vulkan::Device& m_Native;
        VkSemaphore m_Semaphore = VK_NULL_HANDLE;
        VkFence m_Fence = VK_NULL_HANDLE;
        bool m_Submitted = false;
        bool m_Released = false;
    };

    void CheckDynamicAllocation(rhi::Device& device, size_t index, rhi::BufferHandle handle)
    {
        const auto& buffer = static_cast<const rhi::vulkan::Buffer&>(
            RhiTestAccess::GetBufferBackend(device, handle));
        VmaAllocationInfo allocation{};
        vmaGetAllocationInfo(buffer.owner.allocator, buffer.allocation, &allocation);
        VkPhysicalDeviceMemoryProperties memory{};
        vkGetPhysicalDeviceMemoryProperties(buffer.owner.gpu, &memory);
        const auto type = memory.memoryTypes[allocation.memoryType];
        const auto flags = type.propertyFlags;
        origo::core::Require((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0,
                             "Dynamic Vulkan memory is not host visible");
        std::cout << "Dynamic slot " << index << " allocation: Vulkan memory type "
                  << allocation.memoryType << ", heap " << type.heapIndex << " of "
                  << memory.memoryHeapCount << ", flags=0x" << std::hex << flags << std::dec
                  << ", DEVICE_LOCAL=" << bool(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                  << ", HOST_VISIBLE=" << bool(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                  << ", HOST_COHERENT=" << bool(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
                  << ", HOST_CACHED=" << bool(flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) << '\n';
    }
}

int main(int argc, char** argv)
{
    try
    {
        std::optional<rhi::AdapterRequest> requested;
        if (argc == 3 && std::string_view(argv[1]) == "--adapter")
        {
            requested = rhi::ParseAdapterRequest(argv[2]);
            origo::core::Require(requested.has_value(), "Expected an adapter UUID or LUID");
        }
        else
        {
            origo::core::Require(argc == 1, "Usage: origo-rhi-vulkan-queue-tests [--adapter ID]");
        }
        auto instance = Take(rhi::Instance::Create({.backend = rhi::BackendKind::Vulkan}));
        const auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters()), requested);
        for (const size_t index : selection.attempts)
        {
            const auto& candidate = selection.candidates[index];
            std::cout << "Adapter: " << candidate.adapter.name << '\n';
            auto device = Take(instance.CreateDevice(candidate.id));
            {
                QueueGate gate(static_cast<const rhi::vulkan::Device&>(
                    RhiTestAccess::GetDeviceBackend(device)));
                CheckDynamicBufferSlots(device,
                                        {[&] { gate.Block(); }, [&] { gate.Release(); },
                                         [&](size_t slot, rhi::BufferHandle handle)
                                         { CheckDynamicAllocation(device, slot, handle); }});
            }
            Check(std::move(device).Shutdown());
        }
        if (selection.attempts.empty())
        {
            std::cout << rhi::DescribeSelectionFailure(selection, "Vulkan queue test").message
                      << '\n';
            return static_cast<int>(origo::rhi::tests::ExitCode::NoAdapter);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
