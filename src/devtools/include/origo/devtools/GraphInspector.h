#pragma once

#include <origo/rendergraph/Synchronization.h>

#include <cstdint>
#include <optional>
#include <span>

namespace origo::rendergraph
{
    struct GraphRunRecord;
}

namespace origo::devtools
{
    struct GraphSubmissionLabel
    {
        const char* label;
        uint64_t value;
    };

    // Borrowed for one ImGui frame.
    struct GraphInspection
    {
        const char* nameLabel;
        const char* name;
        std::span<const GraphSubmissionLabel> submissions;
        const rendergraph::GraphSnapshot& graph;
        // Use the graph's resolved synchronization when supplying a recording.
        const rendergraph::GraphRunRecord* run = nullptr;
        const std::vector<rendergraph::PlannedBarrier>* baseBarriers = nullptr;
        bool completed = false;
    };

    // Both the input and the click result are local to this exact graph. Reveal only on
    // navigation, so the reader can scroll away from a selected pass.
    std::optional<rendergraph::PassIndex>
    DrawGraphInspector(const std::optional<GraphInspection>& submission,
                       std::optional<rendergraph::PassIndex> selected = {}, bool reveal = false);
}
