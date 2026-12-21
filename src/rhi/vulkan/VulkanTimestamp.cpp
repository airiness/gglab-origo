#include "VulkanCommandList.h"
#include "VulkanDevice.h"
#include "VulkanResults.h"

#include <vector>

namespace origo::rhi::vulkan
{
    namespace
    {
        struct TimestampPool final : detail::TimestampBackend
        {
            explicit TimestampPool(Device& owner) : owner(owner) {}
            ~TimestampPool() override
            {
                if (!owner.retainNative && pool)
                {
                    vkDestroyQueryPool(owner.device, pool, nullptr);
                }
            }

            std::optional<RhiError> Reset(detail::CommandStorage& storage, uint32_t count) override
            {
                vkCmdResetQueryPool(static_cast<GraphicsCommands&>(storage).commands, pool, 0,
                                    count);
                return {};
            }

            std::optional<RhiError> Write(detail::CommandStorage& storage, uint32_t index) override
            {
                vkCmdWriteTimestamp2(static_cast<GraphicsCommands&>(storage).commands,
                                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, pool, index);
                return {};
            }

            std::optional<RhiError> Resolve(detail::CommandStorage&, uint32_t) override
            {
                return {};
            }

            std::optional<RhiError> Read(std::span<uint64_t> ticks,
                                         RhiErrorKind& failureKind) override
            {
                const auto result = vkGetQueryPoolResults(
                    owner.device, pool, 0, static_cast<uint32_t>(ticks.size()), ticks.size_bytes(),
                    ticks.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
                if (result != VK_SUCCESS)
                {
                    failureKind = result == VK_ERROR_DEVICE_LOST ? RhiErrorKind::DeviceLost
                                                                 : RhiErrorKind::Backend;
                    return Error("vkGetQueryPoolResults", "timestamps after queue completion",
                                 result);
                }
                return {};
            }

            Device& owner;
            VkQueryPool pool = VK_NULL_HANDLE;
        };
    }

    std::variant<TimestampCapabilities, RhiError> GraphicsQueue::TimestampClock()
    {
        uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(owner.gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(owner.gpu, &count, families.data());
        if (familyIndex >= count)
        {
            return RhiError{"query timestamps", "selected queue family missing"};
        }
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(owner.gpu, &properties);
        return TimestampCapabilities{TimestampStage::AllCommands,
                                     families[familyIndex].timestampValidBits,
                                     properties.limits.timestampPeriod};
    }

    detail::TimestampPageResult GraphicsQueue::CreateTimestampPage(uint32_t capacity)
    {
        auto page = std::make_unique<TimestampPool>(owner);
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = capacity;
        VkQueryPool pool = VK_NULL_HANDLE;
        const auto result = vkCreateQueryPool(owner.device, &info, nullptr, &pool);
        if (result != VK_SUCCESS)
        {
            return Error("vkCreateQueryPool", "timestamps", result);
        }
        page->pool = pool;
        return page;
    }
}
