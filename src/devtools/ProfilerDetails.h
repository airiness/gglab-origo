#pragma once

#include "ProfilerHistory.h"
#include <origo/devtools/ProfilerPanel.h>

#include <string>

namespace origo::devtools::detail
{
    struct CpuBreakdown
    {
        struct Row
        {
            std::optional<uint64_t> elapsed, self;
            bool hasChildren = false;
        };
        std::array<Row, profiling::kMaxScopes> rows{};
        uint64_t begin = UINT64_MAX, end = 0;
        bool validTree = true;
    };

    struct QueueBreakdown
    {
        struct Body
        {
            size_t ordinal;
            uint64_t offset, ticks;
        };
        uint64_t ticks = 0, uncovered = 0;
        std::array<Body, profiling::kMaxTimedPasses> bodies{};
    };

    [[nodiscard]] CpuBreakdown AnalyzeCpu(const profiling::Sample& sample);
    [[nodiscard]] std::optional<QueueBreakdown> AnalyzeQueue(const profiling::GpuRecord& gpu,
                                                             bool byDuration);
    [[nodiscard]] std::string FormatCounter(const profiling::CounterValue* value);
    [[nodiscard]] const char* Name(profiling::Availability state);
    void DrawTimingIssues(const profiling::GpuRecord& graph);
    void DrawIdentity(const profiling::Sample& sample, profiling::Cursor cutoff);
    [[nodiscard]] bool MatchedColor(const profiling::Sample& sample);

    class ProfilerDetails
    {
    public:
        void Draw(const ProfileView& view, ProfilerHistory& history, ProfilerAction& action,
                  const GraphRequest& request = {}, bool recording = false,
                  std::string_view pacing = {});
        void Locate(ProfileGraphKey key, std::optional<size_t> pass = {});
        [[nodiscard]] std::optional<size_t> Selected(ProfileGraphKey key) const;

    private:
        void DrawQueue(const ProfileView& view, bool output, ProfilerAction& action);
        void DrawGraph(const ProfileView& view, bool output, ProfilerHistory& history,
                       ProfilerAction& action, const GraphRequest& request, bool recording);
        struct Selection
        {
            ProfileGraphKey graph;
            size_t pass;
        };
        std::array<std::optional<Selection>, 2> m_Selected;
        std::optional<ProfileGraphKey> m_Navigate;
        bool m_RevealGraph = false, m_RevealTime = false, m_NarrowGraph = false;
        bool m_ByDuration = false, m_Timeline = false;
    };
}
