#include "ViewerDiagnostics.h"

#include "ViewerError.h"

#include <stdexcept>

namespace origo::viewer
{
    namespace
    {
        using Json = nlohmann::json;

        const char* InputStatus(rendergraph::ShaderInputStatus status)
        {
            using enum rendergraph::ShaderInputStatus;
            switch (status)
            {
            case NotRequested:
                return "not-requested";
            case Available:
                return "available";
            case InvalidLayout:
                return "invalid-layout";
            case OutOfMemory:
                return "out-of-memory";
            }
            return "unknown";
        }

        Json DescribeInputs(const rendergraph::RecordedShaderInputs& inputs)
        {
            auto values = Json::object();
            auto views = Json::object();
            for (const auto& field : inputs.fields)
            {
                if (const auto* value = std::get_if<uint32_t>(&field.value))
                {
                    values[field.name] = *value;
                    continue;
                }
                const auto& view = std::get<rendergraph::RecordedView>(field.value);
                views[field.name] = {{"access", view.access},
                                     {"kind", view.kind},
                                     {"offsetBytes", view.bytes.offsetBytes},
                                     {"sizeBytes", view.bytes.sizeBytes},
                                     {"strideBytes", view.strideBytes}};
            }
            return {{"programId", std::to_string(inputs.programId)},
                    {"variantId", std::to_string(inputs.variantId)},
                    {"uint32", std::move(values)},
                    {"views", std::move(views)}};
        }

        Json DescribeSection(const render::SceneSectionBinding& binding)
        {
            return {{"instance", ObjectId(binding.target.instance)},
                    {"sectionIndex", binding.target.sectionIndex},
                    {"geometry", ObjectId(binding.geometry)},
                    {"defaultMaterial", ObjectId(binding.defaultMaterial)},
                    {"overrideMaterial", binding.overrideMaterial
                                             ? ObjectId(*binding.overrideMaterial)
                                             : Json(nullptr)},
                    {"effectiveMaterial", ObjectId(binding.effectiveMaterial)}};
        }

        void DescribeStatistics(Json& record, const render::GeometryWorkStatistics& stats)
        {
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

        Json DescribeItems(std::span<const render::GeometryWorkItem> items)
        {
            auto values = Json::array();
            for (const auto& item : items)
            {
                values.push_back({{"instanceSlot", item.instanceSlot},
                                  {"sectionIndex", item.sectionIndex},
                                  {"instanceGeneration", item.instanceGeneration},
                                  {"geometryGeneration", item.geometryGeneration}});
            }
            return values;
        }

        void DescribeDetails(Json& record, const render::GeometryWorkDetails& data)
        {
            DescribeStatistics(record, data.statistics);
            record["fixed"] = DescribeItems(data.fixed);
            record["list"] = DescribeItems(data.list);
            auto& checks = record["checks"] = Json::array();
            for (const auto& check : data.checks)
            {
                const auto& local = check.localPosition;
                const auto& world = check.worldPosition;
                checks.push_back({{"instanceSlot", check.instanceSlot},
                                  {"instanceGeneration", check.instanceGeneration},
                                  {"sectionIndex", check.sectionIndex},
                                  {"mapSlot", check.mapSlot},
                                  {"geometrySlot", check.geometrySlot},
                                  {"geometryGeneration", check.geometryGeneration},
                                  {"materialSlot", check.materialSlot},
                                  {"materialGeneration", check.materialGeneration},
                                  {"firstTriangle", check.firstTriangle},
                                  {"triangleCount", check.triangleCount},
                                  {"index0", check.index0},
                                  {"index1", check.index1},
                                  {"index2", check.index2},
                                  {"status", check.status},
                                  {"localPosition", {local.x, local.y, local.z, local.w}},
                                  {"worldPosition", {world.x, world.y, world.z, world.w}}});
            }
        }
    }

    nlohmann::json DescribeAdapter(const rhi::AdapterInfo& adapter)
    {
        Json result{{"name", adapter.name}};
        if (adapter.deviceUuid)
        {
            result["uuid"] = rhi::FormatAdapterUuid(*adapter.deviceUuid);
        }
        if (adapter.deviceLuid)
        {
            result["luid"] = "luid:" + rhi::FormatAdapterLuid(*adapter.deviceLuid);
        }
        if (adapter.driver)
        {
            result["driver"] = {{"name", adapter.driver->name}, {"info", adapter.driver->info}};
        }
        for (const auto& detail : adapter.backendDetails)
        {
            result["details"][detail.key] = detail.value;
        }
        return result;
    }

    nlohmann::json DescribeMeshLimits(const std::optional<rhi::MeshShaderLimits>& limits)
    {
        if (!limits)
        {
            return nullptr;
        }
        return {{"localSize", limits->localSize},
                {"invocations", limits->invocations},
                {"outputVertices", limits->outputVertices},
                {"outputPrimitives", limits->outputPrimitives},
                {"outputMemoryBytes", limits->outputMemoryBytes},
                {"sharedMemoryBytes", limits->sharedMemoryBytes},
                {"groupCount", limits->groupCount},
                {"totalGroupCount", limits->totalGroupCount}};
    }

    nlohmann::json DescribeDrawing(uint64_t directDraws, uint64_t directTriangles,
                                   const std::optional<render::SceneMeshReceipt>& mesh,
                                   const char* drawsKey)
    {
        if (!mesh)
        {
            return {{drawsKey, directDraws}, {"triangles", directTriangles}};
        }
        // A recorded argument read says nothing about the number of groups the GPU consumed.
        return {{"sceneProducer", "mesh"},
                {"directDraws", directDraws},
                {"directTriangles", directTriangles},
                {"mesh",
                 {{"capacity", mesh->capacity},
                  {"frustumCulling", mesh->frustumCulling},
                  {"mayTruncate", mesh->mayTruncate},
                  {"indirectDraws", mesh->indirectDraws},
                  {"groups", nullptr},
                  {"triangles", nullptr}}}};
    }

    const char* InspectionName(render::GeometryWorkInspection inspection)
    {
        return inspection == render::GeometryWorkInspection::Detailed ? "Detailed" : "Statistics";
    }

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

    bool SameSubmission(const render::ScenePublishReceipt& actual,
                        const render::ScenePublishReceipt& receipt, const rhi::Queue& queue)
    {
        return actual.sceneId == receipt.sceneId && actual.sequence == receipt.sequence &&
               queue.Owns(actual.point) && queue.Owns(receipt.point) &&
               actual.point.GetValue() == receipt.point.GetValue();
    }

    bool MatchesWork(const render::GeometryWorkResult& result,
                     const render::ScenePublishReceipt& receipt, const render::SceneViewDesc& view,
                     const render::GeometryWorkRequest& request, const rhi::Queue& queue)
    {
        const auto& actual = result.publication;
        const auto projection = math::PerspectiveReverseZInfinite(
            view.verticalFovRadians,
            static_cast<float>(view.extent.width) / static_cast<float>(view.extent.height),
            view.nearPlaneMeters);
        return SameSubmission(actual, receipt, queue) && actual.revision == receipt.revision &&
               result.view.worldToView == view.worldToView && result.view.extent == view.extent &&
               result.worldToClip == projection * view.worldToView &&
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

    nlohmann::json DescribeEdit(const render::SceneOverrideEdit& edit)
    {
        return {{"revision", edit.revision},
                {"previousOverride",
                 edit.previousOverride ? ObjectId(*edit.previousOverride) : Json(nullptr)},
                {"binding", DescribeSection(edit.binding)}};
    }

    nlohmann::json DescribeBinding(const render::SceneBindingResult& result)
    {
        if (const auto* error = std::get_if<render::SceneErrorKind>(&result))
        {
            return {{"error", *error}};
        }
        if (std::holds_alternative<std::monostate>(result))
        {
            return nullptr;
        }
        const auto& input = *std::get<std::shared_ptr<const render::SceneBindingInputs>>(result);
        const auto& p = input.position;
        const auto& color = input.linearRgba;
        Json upload = nullptr;
        if (const auto& u = input.upload)
        {
            upload = {{"revision", u->revision},
                      {"slot", u->slot},
                      {"materialSlot", u->materialSlot},
                      {"materialGeneration", u->materialGeneration},
                      {"sizeBytes", u->sizeBytes}};
        }
        return {{"sequence", input.sequence},
                {"revision", input.revision},
                {"binding", DescribeSection(input.binding)},
                {"mapSlot", input.mapSlot},
                {"firstTriangle", input.firstTriangle},
                {"triangleCount", input.triangleCount},
                {"indices", input.indices},
                {"position", {p.x, p.y, p.z}},
                {"objectToWorld", math::ToColumnMajorArray(input.objectToWorld)},
                {"linearRgba", {color.r, color.g, color.b, color.a}},
                {"rasterEnabled", input.rasterEnabled},
                {"upload", std::move(upload)}};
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
                              {"inspection", InspectionName(result.request.inspection)},
                              {"worldToClip", math::ToColumnMajorArray(result.worldToClip)},
                              {"materialMapCapacity", result.materialMapCapacity},
                              {"capacity", result.capacity},
                              {"frustumCulling", result.request.frustumCulling}};
        record.update(DescribeView(result.view));
        if (!std::holds_alternative<std::monostate>(receipt.bindingInputs))
        {
            record["bindingInputs"] = DescribeBinding(receipt.bindingInputs);
        }
        if (const auto* error = std::get_if<render::GeometryWorkFailure>(&result.value))
        {
            record["error"] = FormatError(error->error);
            if (const auto* issue = std::get_if<render::GeometryWorkError>(&error->error.cause))
            {
                record["failure"] = {{"resource", issue->resource},
                                     {"field", issue->field},
                                     {"actual", issue->actual},
                                     {"expected", issue->expected}};
                if (issue->itemIndex)
                {
                    record["failure"]["itemIndex"] = *issue->itemIndex;
                }
            }
            if (error->evidence)
            {
                DescribeDetails(record["evidence"], *error->evidence);
            }
        }
        else if (const auto* data = std::get_if<render::GeometryWorkDetails>(&result.value))
        {
            DescribeDetails(record, *data);
        }
        else
        {
            DescribeStatistics(record, std::get<render::GeometryWorkStatistics>(result.value));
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
        // This is the Viewer wire format. The graph's in-memory schema is independent.
        constexpr uint32_t kCommandSchemaVersion = 1;
        auto commands = Json::array();
        for (const auto& command : run.commands)
        {
            Json value{
                {"pass", command.pass}, {"name", command.name}, {"accesses", command.accesses}};
            if (const auto* groups = std::get_if<std::array<uint32_t, 3>>(&command.arguments))
            {
                value["kind"] = "dispatch";
                value["groups"] = *groups;
            }
            else if (const auto* draw = std::get_if<rhi::DrawArguments>(&command.arguments))
            {
                value["kind"] = "draw";
                value["draw"] = {{"firstVertex", draw->firstVertex},
                                 {"vertexCount", draw->vertexCount},
                                 {"firstInstance", draw->firstInstance},
                                 {"instanceCount", draw->instanceCount}};
            }
            else if (const auto* mesh =
                         std::get_if<rendergraph::RecordedMeshDraw>(&command.arguments))
            {
                // The device reads its group counts at this pass-local argument location.
                const auto rectangle = [](const auto& rect)
                {
                    return Json{{"x", rect.x},
                                {"y", rect.y},
                                {"width", rect.width},
                                {"height", rect.height}};
                };
                value["kind"] = "mesh-indirect";
                value["meshDraw"] = {{"argumentAccess", mesh->argumentAccess},
                                     {"offsetBytes", mesh->bytes.offsetBytes},
                                     {"sizeBytes", mesh->bytes.sizeBytes},
                                     {"viewport", rectangle(mesh->viewport)},
                                     {"scissor", rectangle(mesh->scissor)}};
            }
            else
            {
                throw std::runtime_error("Unsupported Viewer graph command");
            }
            commands.push_back(std::move(value));
        }
        for (const auto& inputs : run.shaderInputs)
        {
            commands.at(inputs.commandIndex)["inputs"] = DescribeInputs(inputs);
        }
        auto exports = Json::array();
        for (const auto& access : graph.exports)
        {
            exports.push_back(describeAccess(access));
        }
        return {{"snapshotSchemaVersion", graph.schemaVersion},
                {"runSchemaVersion", run.schemaVersion},
                {"commandSchemaVersion", kCommandSchemaVersion},
                {"shaderInputs", InputStatus(run.inputStatus)},
                {"point", run.point ? Json(run.point->GetValue()) : Json(nullptr)},
                {"resources", std::move(resources)},
                {"passes", std::move(passes)},
                {"commands", std::move(commands)},
                {"exports", std::move(exports)},
                {"synchronization", rendergraph::DumpSynchronization(graph.synchronization)}};
    }
}
