#include "WindowDiagnostics.h"
#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#include <origo/viewer/ViewerScene.h>
#include "WindowConditions.h"
#include "WindowOutput.h"

#include <algorithm>
#include <imgui.h>

namespace origo::viewer
{
    const char* PresentModeName(rhi::PresentMode mode)
    {
        switch (mode)
        {
        case rhi::PresentMode::Fifo:
            return "fifo";
        case rhi::PresentMode::Mailbox:
            return "mailbox";
        case rhi::PresentMode::Immediate:
            return "immediate";
        }
        return "unknown";
    }

    nlohmann::json DescribeWindowConditions(const WindowConditions& conditions)
    {
        using Json = nlohmann::json;
        const auto& pacing = conditions.pacing;
        const auto& surface = conditions.surface;
        const bool fixed = pacing.pacing == app::FramePacing::FixedRate;
        return {{"framePacing", fixed ? "fixed-rate" : "uncapped"},
                {"targetHz", fixed ? Json(pacing.targetHz) : Json(nullptr)},
                {"vsyncRequested", conditions.VsyncName()},
                {"presentMode", PresentModeName(surface.presentMode)},
                {"generation", surface.generation},
                {"extent", {surface.extent.width, surface.extent.height}}};
    }

    const char* PresentName(const OutputSubmission& output)
    {
        const auto status = output.presentation;
        if (!status)
        {
            return output.presentationFailed ? "failed" : "pending";
        }
        switch (*status)
        {
        case rhi::PresentStatus::Presented:
            return "presented";
        case rhi::PresentStatus::Suboptimal:
            return "suboptimal";
        case rhi::PresentStatus::OutOfDate:
            return "out-of-date";
        }
        return "unknown";
    }

    void ReportControl(bool diagnostics, const char* name)
    {
        if (diagnostics && ImGui::IsItemVisible())
        {
            const auto low = ImGui::GetItemRectMin();
            const auto high = ImGui::GetItemRectMax();
            Emit({{"event", "control"}, {"name", name}, {"rect", {low.x, low.y, high.x, high.y}}});
        }
    }

    void ReportPublication(const ViewerScene& scene, const render::SceneViewReceipt& frame,
                           const render::SceneViewDesc& view, std::optional<CourtyardShot> shot,
                           bool animationPlaying)
    {
        using Json = nlohmann::json;
        const auto& receipt = frame.publication;
        const auto* graph = std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
            &receipt.graphDiagnostics);
        const bool hostRead =
            graph && *graph &&
            std::ranges::any_of(
                (*graph)->run.barriers,
                [](const rendergraph::RecordedBarrier& recorded)
                {
                    const auto& barrier = recorded.barrier;
                    return !barrier.beforePass &&
                           barrier.source ==
                               rhi::AccessScope{rhi::PipelineStage::Copy, rhi::Access::CopyWrite} &&
                           barrier.destination ==
                               rhi::AccessScope{rhi::PipelineStage::Host, rhi::Access::HostRead};
                });
        const auto phase = scene.GetAnimationPhaseSeconds();
        const auto& raster = frame.raster;
        Json record{{"event", "window-publication"},
                    {"scene", receipt.sceneId},
                    {"preset", scene.GetName()},
                    {"selectedInstance", ObjectId(scene.GetSelected().id)},
                    {"sequence", receipt.sequence},
                    {"geometryWorkStatus", WorkStatusName(frame.geometryWorkStatus)},
                    {"revision", receipt.revision},
                    {"point", receipt.point.GetValue()},
                    {"bytes", receipt.uploadBytes},
                    {"uploads", receipt.uploadCounts},
                    {"colorRevision", frame.color.GetContentRevision()},
                    {"geometryUploads", raster.geometryUploads},
                    {"geometryBytes", raster.geometryUploadBytes},
                    {"geometryClearBytes", raster.geometryClearBytes},
                    {"geometryDirectoryBytes", raster.geometryDirectoryBytes},
                    {"geometrySectionBytes", raster.geometrySectionBytes},
                    {"geometryPaddingBytes", raster.geometryPaddingBytes},
                    {"geometryClearDispatches", raster.geometryClearDispatches},
                    {"animationPhaseSeconds", phase ? Json(*phase) : Json(nullptr)},
                    {"animationPlaying", animationPlaying},
                    {"rasterDraws", raster.draws},
                    {"triangles", raster.triangles},
                    {"graph", graph && *graph},
                    {"hostRead", hostRead},
                    {"probeStatus", static_cast<int>(receipt.probeStatus)}};
        record.update(DescribeView(view));
        if (shot)
        {
            record["shot"] = GetShotName(*shot);
            if (graph && *graph)
            {
                record["graphSnapshot"] = DescribeGraph((*graph)->graph, (*graph)->run);
            }
        }
        Emit(record);
    }

    void ReportProbe(const ViewerScene& scene, const render::SceneProbeResult& probe)
    {
        const auto& receipt = probe.publication;
        nlohmann::json record{{"event", "window-probe"},
                              {"sequence", receipt.sequence},
                              {"revision", receipt.revision},
                              {"point", receipt.point.GetValue()},
                              {"key", scene.GetInstanceName(probe.request.instance)},
                              {"section", probe.request.sectionIndex},
                              {"instance", ObjectId(probe.request.instance)}};
        if (const auto* value = std::get_if<render::SceneProbeValue>(&probe.value))
        {
            record.update(DescribeProbeValue(*value));
        }
        else
        {
            record["error"] = FormatError(std::get<render::SceneSessionError>(probe.value));
        }
        Emit(record);
    }

    nlohmann::json DescribeSkippedOutput(const render::ScenePublishReceipt& scene,
                                         uint64_t colorRevision, rhi::AcquireStatus status)
    {
        const char* reason = "unknown";
        switch (status)
        {
        case rhi::AcquireStatus::Timeout:
            reason = "timeout";
            break;
        case rhi::AcquireStatus::NotReady:
            reason = "not-ready";
            break;
        case rhi::AcquireStatus::OutOfDate:
            reason = "out-of-date";
            break;
        }
        return {{"event", "window-no-output"},
                {"scene", scene.sceneId},
                {"revision", scene.revision},
                {"sceneSubmissionPoint", scene.point.GetValue()},
                {"sceneSubmissionSequence", scene.sequence},
                {"colorRevision", colorRevision},
                {"acquireSkip", reason}};
    }

    void ReportWindowOutput(const OutputSubmission& output, bool includeGraph)
    {
        using Json = nlohmann::json;
        std::vector<std::string> passes;
        if (output.graph)
        {
            for (const auto pass : output.run.passes)
            {
                passes.push_back(output.graph->passes[pass].name);
            }
        }
        const bool presentExport = std::ranges::any_of(
            output.run.barriers,
            [](const rendergraph::RecordedBarrier& barrier)
            {
                return !barrier.barrier.beforePass && barrier.barrier.texture &&
                       barrier.barrier.texture->after == rhi::ImageLayout::Present;
            });
        const auto image = render::FitScene(output.sceneExtent, output.target.extent).value();
        Json record{{"event", "window-output"},
                    {"scene", output.scene},
                    {"sceneRevision", output.revision},
                    {"sceneSubmissionSequence", output.sceneSequence},
                    {"sceneSubmissionPoint", output.scenePoint.GetValue()},
                    {"colorRevision", output.colorRevision},
                    {"outputSubmissionPoint", output.point.GetValue()},
                    {"generation", output.target.generation},
                    {"extent", {output.target.extent.width, output.target.extent.height}},
                    {"sceneExtent", {output.sceneExtent.width, output.sceneExtent.height}},
                    {"image", {image.x, image.y, image.width, image.height}},
                    {"targetFormat", output.target.format},
                    {"draws", output.drawCount},
                    {"graph", output.graph.has_value()},
                    {"passes", passes},
                    {"presentExport", presentExport},
                    {"status", PresentName(output)}};
        if (includeGraph && output.graph)
        {
            record["graphSnapshot"] = DescribeGraph(*output.graph, output.run);
        }
        Emit(record);
    }
}
