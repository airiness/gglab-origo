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
    };

    void DrawGraphInspector(const std::optional<GraphInspection>& submission);
}
