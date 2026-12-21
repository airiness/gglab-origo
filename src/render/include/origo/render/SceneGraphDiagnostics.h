#pragma once

#include <origo/render/RenderScene.h>
#include <origo/rendergraph/Execution.h>

#include <memory>
#include <variant>

namespace origo::render
{
    struct SceneGraphDiagnostics
    {
        rendergraph::GraphSnapshot graph;
        rendergraph::GraphRunRecord run;
        // Main barriers before transient reuse, for comparison with the resolved snapshot.
        std::optional<std::vector<rendergraph::PlannedBarrier>> baseBarriers;
    };

    // A successful receipt carries either no request, an immutable snapshot, or a capture error.
    using SceneGraphDiagnosticsResult =
        std::variant<std::monostate, std::shared_ptr<const SceneGraphDiagnostics>, SceneError>;
}
