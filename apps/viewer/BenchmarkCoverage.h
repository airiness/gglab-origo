#pragma once

#include "ViewerProfile.h"

#include <nlohmann/json_fwd.hpp>

namespace origo::viewer
{
    // Audit the existing rolling history, without pinning samples or opening a measurement window.
    class BenchmarkCoverage
    {
    public:
        static constexpr uint32_t kHistory = ViewerProfile::kInteractiveGroups;
        static void Configure(ViewerProfile& profile, std::string_view mode);
        void Checkpoint(const profiling::History& history, uint32_t completed);
        void Finish(const profiling::History& history, uint32_t frames);
        [[nodiscard]] nlohmann::json Describe(std::string_view mode) const;

    private:
        void Read(const profiling::History& history, size_t first, size_t count);

        uint64_t m_Operations = 0, m_FirstSequence = 0, m_Evicted = 0;
        uint64_t m_Scopes = 0, m_Counters = 0, m_Graphs = 0, m_Passes = 0;
        uint64_t m_Dispatches = 0, m_Copies = 0, m_Barriers = 0, m_Full = 0;
        uint64_t m_Work = 0, m_Requested = 0, m_Effective = 0, m_Dropped = 0;
        uint64_t m_MaxAge = 0;
        double m_SceneNs = 0, m_OutputNs = 0;
    };
}
