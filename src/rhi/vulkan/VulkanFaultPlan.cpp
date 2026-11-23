#include "VulkanFaultPlan.h"

#if ORIGO_DEVELOPMENT_BUILD
#include <algorithm>
#include <cstdio>
#include <format>

namespace origo::rhi::vulkan
{
    std::optional<VkResult> FaultPlan::TryInject(FaultOperation operation, const char* api,
                                                 const char* context, std::uint64_t timelineValue)
    {
        if (m_Rules.empty())
        {
            return {};
        }
        const auto call = ++m_CallCounts[static_cast<std::size_t>(operation)];
        const auto rule = std::ranges::find_if(
            m_Rules,
            [&](const FaultRule& candidate)
            {
                return candidate.operation == operation &&
                       (candidate.call == call || (candidate.andLater && candidate.call < call));
            });
        if (rule == m_Rules.end())
        {
            return {};
        }

        const auto message = std::format(
            "[simulation] {}: {} at timeline {}, call {}; skipped Vulkan call (VkResult {})\n", api,
            context, timelineValue, call, static_cast<int>(rule->result));
        std::fputs(message.c_str(), stderr);
        return rule->result;
    }
}
#endif
