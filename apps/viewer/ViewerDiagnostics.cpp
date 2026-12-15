#include "ViewerDiagnostics.h"

#include "ViewerError.h"

namespace origo::viewer
{
    const char* WorkStatusName(render::GeometryWorkObservationStatus status)
    {
        using Status = render::GeometryWorkObservationStatus;
        switch (status)
        {
        case Status::None:
            return "None";
        case Status::Submitted:
            return "Submitted";
        case Status::BudgetFull:
            return "BudgetFull";
        }
        std::terminate();
    }

    bool MatchesWork(const render::GeometryWorkResult& result,
                     const render::ScenePublishReceipt& receipt, const render::SceneViewDesc& view,
                     const render::GeometryWorkRequest& request, const rhi::Queue& queue)
    {
        const auto& actual = result.publication;
        return actual.sceneId == receipt.sceneId && actual.revision == receipt.revision &&
               actual.sequence == receipt.sequence && queue.Owns(actual.point) &&
               queue.Owns(receipt.point) && actual.point.GetValue() == receipt.point.GetValue() &&
               result.view.worldToView == view.worldToView && result.view.extent == view.extent &&
               result.view.verticalFovRadians == view.verticalFovRadians &&
               result.view.nearPlaneMeters == view.nearPlaneMeters &&
               result.view.clearColor == view.clearColor &&
               result.view.directionalLight.has_value() == view.directionalLight.has_value() &&
               (!view.directionalLight ||
                (result.view.directionalLight->towardLight == view.directionalLight->towardLight &&
                 result.view.directionalLight->ambient == view.directionalLight->ambient &&
                 result.view.directionalLight->intensity == view.directionalLight->intensity)) &&
               result.request.inspection == request.inspection &&
               result.request.frustumCulling == request.frustumCulling &&
               result.request.capacity == request.capacity &&
               result.capacity == request.capacity.value_or(result.materialMapCapacity);
    }

    nlohmann::json DescribeWork(const render::GeometryWorkResult& result)
    {
        const auto& receipt = result.publication;
        nlohmann::json record{{"event", "geometry-work"},
                              {"scene", receipt.sceneId},
                              {"revision", receipt.revision},
                              {"sequence", receipt.sequence},
                              {"point", receipt.point.GetValue()},
                              {"queue", "graphics"},
                              {"worldToClip", math::ToColumnMajorArray(result.worldToClip)},
                              {"materialMapCapacity", result.materialMapCapacity},
                              {"capacity", result.capacity},
                              {"frustumCulling", result.request.frustumCulling}};
        record.update(DescribeView(result.view));
        if (const auto* error = std::get_if<render::SceneSessionError>(&result.value))
        {
            record["error"] = FormatError(*error);
        }
        else
        {
            const auto& stats = std::get<render::GeometryWorkData>(result.value).statistics.value();
            record.update({{"observedSequence", stats.observedSequence},
                           {"testedInstances", stats.testedInstances},
                           {"passedInstances", stats.passedInstances},
                           {"requestedCount", stats.requestedCount},
                           {"effectiveCount", stats.effectiveCount},
                           {"droppedCount", stats.droppedCount},
                           {"overflow", stats.overflow},
                           {"invalidInputs", stats.invalidInputs},
                           {"invalidWorkItems", stats.invalidWorkItems},
                           {"numericFallbacks", stats.numericFallbacks}});
        }
        return record;
    }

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
