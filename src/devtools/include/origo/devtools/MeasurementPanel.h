#pragma once

#include <origo/profiling/MeasurementSummary.h>

#include <array>
#include <string>
#include <vector>

namespace origo::devtools
{
    struct MeasurementSettings
    {
        profiling::Anchor anchor = profiling::Anchor::Scene;
        int warmup = 2;
        int members = profiling::kDefaultMeasurementMembers;
        int attempts = 2 * profiling::kDefaultMeasurementMembers;
        int deadlineMs = 30'000;
        profiling::TimingDetail timing = profiling::TimingDetail::Graph;
        bool requireScene = true;
        bool requireOutput = false;
        bool requireWork = false;
    };

    struct MeasurementLimits
    {
        const profiling::History& history;
        size_t maxMembers;
        bool gpu;
        bool work;
        bool detailed;
        uint64_t workBytes;
        std::optional<uint32_t> workCapacity;
        bool selectedScene;
        bool selectedOutput;
        bool independent = false;

        [[nodiscard]] const char* Refusal(const MeasurementSettings& settings) const;
    };

    struct MeasurementView
    {
        MeasurementLimits limits;
        const profiling::MeasurementWindow* window;
        const profiling::MeasurementSummary* review;
        uint64_t firstWarmup;
        uint64_t firstMember;
        const std::string& message;
    };

    struct MeasurementCommand
    {
        enum class Kind
        {
            None,
            Start,
            Stop,
            Export,
            Reset
        };
        Kind kind = Kind::None;
        MeasurementSettings settings;
        std::string path;
    };

    // Optional window diagnostics. Each frame owns its labels and screen coordinates;
    // the host can consume them after drawing without borrowing ImGui's last item.
    struct PanelItem
    {
        std::string name;
        std::array<float, 4> rect;
    };
    using PanelLayout = std::vector<PanelItem>;

    // Borrows one host update. Only the host can admit members, seal or export a window.
    class MeasurementPanel
    {
    public:
        MeasurementPanel() = default;
        explicit MeasurementPanel(MeasurementSettings settings) : m_Draft(settings) {}
        [[nodiscard]] MeasurementCommand Draw(const MeasurementView& view,
                                              PanelLayout* layout = nullptr);
        [[nodiscard]] profiling::OperationKey Selected() const { return m_Selected; }

    private:
        MeasurementSettings m_Draft;
        profiling::OperationKey m_Selected{};
        std::array<char, 512> m_Path{};
        bool m_IssuesOnly = false;
    };
}
