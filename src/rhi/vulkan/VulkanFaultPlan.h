#pragma once

#include <origo/core/DevAssert.h>

#include <vulkan/vulkan.h>

#include <cstdint>

#if ORIGO_DEVELOPMENT_BUILD
#include <array>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <vector>
#endif

namespace origo::rhi::vulkan
{
    // The native calls a development fault plan can replace. Shutdown waits count separately, so a
    // shutdown case does not depend on how many frames ran before it.
    enum class FaultOperation
    {
        Submit,
        Present,
        TimelineWait,
        ShutdownTimelineWait,
        ShutdownIdleWait,
        // The old-generation collection after a rebuild has created its new generation.
        RebuildCollect,
        Count
    };

#if ORIGO_DEVELOPMENT_BUILD
    struct FaultRule
    {
        FaultOperation operation;
        std::uint64_t call;
        VkResult result;
        // Also replace every later call of the operation.
        bool andLater = false;
    };

    class FaultPlan
    {
    public:
        FaultPlan() = default;
        explicit FaultPlan(std::initializer_list<FaultRule> rules) : m_Rules(rules) {}

        // Each operation counts its native calls after the plan is installed, starting at one, including
        // the calls this plan skips. The timeline value is only used for diagnostics.
        [[nodiscard]] std::optional<VkResult> TryInject(FaultOperation operation, const char* api,
                                                        const char* context,
                                                        std::uint64_t timelineValue);

        // Teardown fallbacks call this before deciding from real results.
        void Disable() { m_Rules.clear(); }

    private:
        std::vector<FaultRule> m_Rules;
        std::array<std::uint64_t, static_cast<std::size_t>(FaultOperation::Count)> m_CallCounts{};
    };
#endif
}
