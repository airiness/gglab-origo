#pragma once

#include "ViewerProfile.h"
#include "WindowConditions.h"

#include <origo/devtools/ProfilerPanel.h>

#include <string_view>
#include <vector>

namespace origo::viewer
{
    // Compare the three display states with identical instrumentation and scene tools.
    // Buffer the draw counts until both submissions and all deliveries have settled.
    class DisplayMeasurement
    {
    public:
        static constexpr size_t kWarmup = 120;
        static constexpr size_t kMembers = 300;
        static constexpr size_t kHeldIndex = kWarmup / 2 - 1;

        DisplayMeasurement(std::string_view mode, devtools::ProfilerPanel& panel,
                           const WindowConditions& conditions);
        [[nodiscard]] float ToolHeight(float available, const devtools::ProfilerPanel& panel);
        void Observe(devtools::ProfileInspection& reader, profiling::Handle handle,
                     const devtools::ProfilerPanel& panel, int vertices, int indices);
        [[nodiscard]] bool Done() const { return m_Frames.size() == kWarmup + kMembers; }
        void Report(const devtools::ProfileInspection& reader) const;

    private:
        struct Frame
        {
            profiling::Handle handle;
            int vertices;
            int indices;
        };
        devtools::ProfilerDisplay m_Display;
        WindowConditions m_Conditions;
        float m_ToolHeight = 0;
        std::vector<Frame> m_Frames;
        size_t m_PeakPending = 0;
    };
}
