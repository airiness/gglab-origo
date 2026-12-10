#pragma once

#include <origo/render/SceneView.h>

#include <iostream>

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    inline void Emit(const nlohmann::json& record)
    {
        std::cout << "ORIGO_VIEWER " << record.dump() << std::endl;
    }

    [[nodiscard]] nlohmann::json DescribeView(const render::SceneViewDesc& view);
    [[nodiscard]] nlohmann::json DescribeGraph(const rendergraph::GraphSnapshot& graph,
                                               const rendergraph::GraphRunRecord& run);

    template <typename Id> nlohmann::json ObjectId(Id id)
    {
        return {
            {"scene", id.GetSceneId()}, {"slot", id.GetSlot()}, {"generation", id.GetGeneration()}};
    }
}
