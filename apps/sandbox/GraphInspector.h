#pragma once

#include <origo/rendergraph/Synchronization.h>

#include <cstdint>
#include <optional>

namespace origo::sandbox
{
    // Borrowed for one ImGui frame.
    struct GraphInspection
    {
        const char* caseName;
        uint64_t colorSubmission;
        uint64_t outputSubmission;
        const rendergraph::GraphSnapshot& graph;
    };

    void DrawGraphInspector(const std::optional<GraphInspection>& submission);
}
