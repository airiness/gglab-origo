#include "ViewerDiagnostics.h"

#include <origo/render/SceneSession.h>

namespace origo::viewer
{
    nlohmann::json DescribeProbeValue(const render::SceneProbeValue& value)
    {
        const auto& rgba = value.baseColor;
        const auto& point = value.transformedPoint;
        return {{"geometry", ObjectId(value.geometry)},
                {"material", ObjectId(value.material)},
                {"rasterEnabled", value.IsRasterEnabled()},
                {"rgba", {rgba.x, rgba.y, rgba.z, rgba.w}},
                {"transformedPoint", {point.x, point.y, point.z, point.w}}};
    }

    nlohmann::json DescribeView(const render::SceneViewDesc& view)
    {
        nlohmann::json record{{"worldToView", math::ToColumnMajorArray(view.worldToView)},
                              {"extent", {view.extent.width, view.extent.height}},
                              {"verticalFovRadians", view.verticalFovRadians},
                              {"nearPlaneMeters", view.nearPlaneMeters},
                              {"clearColor", view.clearColor},
                              {"directionalLight", view.directionalLight.has_value()}};
        if (view.directionalLight)
        {
            const auto& light = *view.directionalLight;
            record["light"] = {
                {"towardLight", {light.towardLight.x, light.towardLight.y, light.towardLight.z}},
                {"ambient", light.ambient},
                {"intensity", light.intensity}};
        }
        return record;
    }

    nlohmann::json DescribeGraph(const rendergraph::GraphSnapshot& graph,
                                 const rendergraph::GraphRunRecord& run)
    {
        using Json = nlohmann::json;
        const auto describeAccess = [](const rendergraph::PlannedAccess& access)
        {
            Json value{{"resource", access.input.resource},
                       {"inputVersion", access.input.version},
                       {"usage", access.use.usage},
                       {"stages", access.use.stages},
                       {"mode", access.mode}};
            if (access.output)
            {
                value["outputVersion"] = access.output->version;
            }
            auto sources = Json::array();
            for (const auto& source : access.sources)
            {
                Json record{{"version", source.version}};
                if (source.producer)
                {
                    record["producer"] = *source.producer;
                }
                if (source.importedRevision)
                {
                    record["importedRevision"] = *source.importedRevision;
                }
                sources.push_back(std::move(record));
            }
            value["sources"] = std::move(sources);
            return value;
        };
        auto resources = Json::array();
        for (const auto& resource : graph.resources)
        {
            resources.push_back({{"name", resource.name}, {"origin", resource.origin}});
        }
        auto passes = Json::array();
        for (const auto index : run.passes)
        {
            const auto& pass = graph.passes[index];
            auto accesses = Json::array();
            for (const auto& access : pass.accesses)
            {
                accesses.push_back(describeAccess(access));
            }
            passes.push_back({{"index", index},
                              {"name", pass.name},
                              {"kind", pass.kind},
                              {"accesses", std::move(accesses)}});
        }
        auto exports = Json::array();
        for (const auto& access : graph.exports)
        {
            exports.push_back(describeAccess(access));
        }
        return {{"snapshotSchemaVersion", graph.schemaVersion},
                {"point", run.point ? Json(run.point->GetValue()) : Json(nullptr)},
                {"resources", std::move(resources)},
                {"passes", std::move(passes)},
                {"exports", std::move(exports)},
                {"synchronization", rendergraph::DumpSynchronization(graph.synchronization)}};
    }
}
