#include "WindowDiagnostics.h"
#include "ViewerDiagnostics.h"
#include "WindowOutput.h"

#include <algorithm>
#include <imgui.h>

namespace origo::viewer
{
    nlohmann::json WindowConditions::Describe() const
    {
        using Json = nlohmann::json;
        const bool fixed = pacing.pacing == app::FramePacing::FixedRate;
        const char* present = "unknown";
        switch (surface.presentMode)
        {
        case rhi::PresentMode::Fifo:
            present = "fifo";
            break;
        case rhi::PresentMode::Mailbox:
            present = "mailbox";
            break;
        }
        return {{"framePacing", fixed ? "fixed-rate" : "uncapped"},
                {"targetHz", fixed ? Json(pacing.targetHz) : Json(nullptr)},
                {"presentMode", present},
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
        Json record{{"event", "window-output"},
                    {"scene", output.scene},
                    {"sceneRevision", output.revision},
                    {"sceneSubmissionSequence", output.sceneSequence},
                    {"sceneSubmissionPoint", output.scenePoint.GetValue()},
                    {"colorRevision", output.colorRevision},
                    {"outputSubmissionPoint", output.point.GetValue()},
                    {"generation", output.target.generation},
                    {"extent", {output.target.extent.width, output.target.extent.height}},
                    {"draws", output.drawCount},
                    {"graph", output.graph.has_value()},
                    {"passes", passes},
                    {"presentExport", presentExport},
                    {"status", PresentName(output)}};
        if (includeGraph && output.graph)
        {
            record["graphSnapshot"] = DescribeGraph(*output.graph, output.run);
            record["targetFormat"] = output.target.format;
        }
        Emit(record);
    }
}
