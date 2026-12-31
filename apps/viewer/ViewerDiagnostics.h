#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/AdapterInfo.h>

#include <iostream>

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    [[nodiscard]] nlohmann::json DescribeAdapter(const rhi::AdapterInfo& adapter);
    [[nodiscard]] nlohmann::json
    DescribeMeshLimits(const std::optional<rhi::MeshShaderLimits>& limits);
    [[nodiscard]] nlohmann::json
    DescribeDrawing(uint64_t directDraws, uint64_t directTriangles,
                    const std::optional<render::SceneMeshReceipt>& mesh,
                    const char* drawsKey = "draws");
    [[nodiscard]] const char* InspectionName(render::GeometryWorkInspection inspection);
    [[nodiscard]] const char* WorkStatusName(render::GeometryWorkObservationStatus status);
    [[nodiscard]] nlohmann::json DescribeWork(const render::GeometryWorkResult& result);
    [[nodiscard]] nlohmann::json DescribeBinding(const render::SceneBindingResult& result);
    [[nodiscard]] nlohmann::json DescribeEdit(const render::SceneOverrideEdit& edit);
    [[nodiscard]] bool SameSubmission(const render::ScenePublishReceipt& actual,
                                      const render::ScenePublishReceipt& receipt,
                                      const rhi::Queue& queue);
    [[nodiscard]] bool MatchesWork(const render::GeometryWorkResult& result,
                                   const render::ScenePublishReceipt& receipt,
                                   const render::SceneViewDesc& view,
                                   const render::GeometryWorkRequest& request,
                                   const rhi::Queue& queue);
    inline void Emit(const nlohmann::json& record)
    {
        std::cout << "ORIGO_VIEWER " << record.dump() << std::endl;
    }

    [[nodiscard]] nlohmann::json DescribeProbeValue(const render::SceneProbeValue& value);
    [[nodiscard]] nlohmann::json DescribeView(const render::SceneViewDesc& view);
    [[nodiscard]] nlohmann::json DescribeGraph(const rendergraph::GraphSnapshot& graph,
                                               const rendergraph::GraphRunRecord& run);

    template <typename Id> nlohmann::json ObjectId(Id id)
    {
        return {
            {"scene", id.GetSceneId()}, {"slot", id.GetSlot()}, {"generation", id.GetGeneration()}};
    }
}
