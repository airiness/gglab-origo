#pragma once

#if ORIGO_DEVELOPMENT_BUILD
#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <vector>

namespace origo::rhi::vulkan
{
    enum class FaultOperation
    {
        ClearSubmit,
        CleanupSubmit,
        Present,
        GraphicsWait,
        ShutdownTimelineWait,
        ShutdownIdleWait,
        Count
    };

    struct FaultRule
    {
        FaultOperation operation;
        std::uint64_t call;
        VkResult result;
    };

    class FaultPlan
    {
    public:
        FaultPlan() = default;
        explicit FaultPlan(std::initializer_list<FaultRule> rules) : m_Rules(rules) {}

        // Each operation counts native call attempts, including skipped calls, starting at one.
        // The timeline value and retry attempt are only used for diagnostics.
        [[nodiscard]] std::optional<VkResult> TryInject(FaultOperation operation, const char* api,
                                                        const char* context,
                                                        std::uint64_t timelineValue,
                                                        unsigned attempt);

        void Disable() { m_Rules.clear(); }

    private:
        std::vector<FaultRule> m_Rules;
        std::array<std::uint64_t, static_cast<std::size_t>(FaultOperation::Count)> m_CallCounts{};
    };
}
#endif
