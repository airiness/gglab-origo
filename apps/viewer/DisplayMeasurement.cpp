#include "DisplayMeasurement.h"
#include "ViewerDiagnostics.h"
#include "WindowDiagnostics.h"

#include <origo/core/Require.h>

#include <algorithm>

namespace origo::viewer
{
    namespace
    {
        using Display = devtools::ProfilerDisplay;
        using core::Require;
        namespace p = profiling;
        using Json = nlohmann::json;

        // Emit only after shutdown. The measured frames do no JSON formatting or file I/O.
        Json Describe(const p::Sample& row, const p::History& history)
        {
            Json cost;
            for (const auto& scope : std::span(row.scopes).first(row.scopeCount))
            {
                const auto key = history.Definitions()[scope.definition].metadata.key;
                if (key == "ui")
                {
                    cost["uiNs"] = scope.ElapsedTicks().value() * 1e9 /
                                   static_cast<double>(row.ticksPerSecond);
                }
            }
            for (const auto& counter : std::span(row.counters).first(row.counterCount))
            {
                const auto key = history.Definitions()[counter.definition].metadata.key;
                if (key.starts_with("graph.") || key.starts_with("output."))
                {
                    cost[std::string(key)] = std::get<uint64_t>(counter.value);
                }
            }
            return cost;
        }

        Json Graph(const p::GpuRecord& gpu, const p::Sample& row)
        {
            if (gpu.state != p::Availability::Available)
            {
                return {{"unavailable", static_cast<int>(gpu.state)}};
            }
            Json passes = Json::array();
            for (const auto& pass : std::span(gpu.passes).first(gpu.count))
            {
                passes.push_back({std::string(pass.name.begin(),
                                              std::find(pass.name.begin(), pass.name.end(), '\0')),
                                  pass.body.nanoseconds});
            }
            return {{"point", gpu.id.point},
                    {"ns", gpu.graph.nanoseconds},
                    {"passes", std::move(passes)},
                    {"ageSteps", gpu.collected - row.step},
                    {"ageNs", gpu.collectedNs - row.host->startNs}};
        }
    }

    DisplayMeasurement::DisplayMeasurement(std::string_view mode, devtools::ProfilerPanel& panel,
                                           const WindowConditions& conditions)
        : m_Display(mode == "hidden"    ? Display::Hidden
                    : mode == "compact" ? Display::Compact
                                        : Display::Expanded),
          m_Conditions(conditions)
    {
        m_Frames.reserve(kWarmup + kMembers);
        panel.Show(m_Display);
    }

    float DisplayMeasurement::ToolHeight(float available, const devtools::ProfilerPanel& panel)
    {
        // Keep the scene controls identical across hidden, compact and expanded runs.
        if (m_Frames.empty())
        {
            m_ToolHeight = std::max(1.0f, available - panel.ExpandedHeight());
        }
        return m_ToolHeight;
    }

    void DisplayMeasurement::Observe(devtools::ProfileInspection& reader, p::Handle handle,
                                     const devtools::ProfilerPanel& panel, int vertices,
                                     int indices)
    {
        Require(panel.Display() == m_Display, "Display changed during measurement");
        m_Frames.push_back({handle, vertices, indices});
        m_PeakPending = std::max(m_PeakPending, reader.Records().Pending());
        // Use the same settled selection in all runs, including the hidden baseline.
        if (m_Frames.size() == kWarmup)
        {
            Require(reader.Hold(m_Frames[kHeldIndex].handle).Accepted(),
                    "Cannot hold comparison sample");
        }
    }

    void DisplayMeasurement::Report(const devtools::ProfileInspection& reader) const
    {
        const auto& history = reader.Records();
        Require(Done() && !history.Pending() && !history.Rejected() && !history.Evicted() &&
                    reader.Selected().handle == m_Frames[kHeldIndex].handle,
                "Incomplete display measurement");
        Json header{{"event", "display-measurement"},
                    {"run", history.Head().run},
                    {"mode", m_Display == Display::Hidden    ? "hidden"
                             : m_Display == Display::Compact ? "compact"
                                                             : "expanded"},
                    {"warmup", kWarmup},
                    {"members", kMembers},
                    {"held", reader.Selected().handle.key.operation},
                    {"sampleBytes", sizeof(p::Sample)},
                    {"historySlots", history.SlotCount()},
                    {"peakSamples", history.Size()},
                    {"peakPending", m_PeakPending},
                    {"frameBufferBytes", m_Frames.capacity() * sizeof(Frame)},
                    {"snapshotAvailableBytes", history.SnapshotBytesAvailable()},
                    {"toolHeight", m_ToolHeight}};
        header.update(DescribeWindowConditions(m_Conditions));
        Emit(header);
        for (const auto& frame : m_Frames)
        {
            const auto* row = history.Find(frame.handle);
            Require(row && row->host, "Lost window sample");
            const auto view = reader.Preview(frame.handle);
            Emit({{"event", "display-sample"},
                  {"operation", row->key.operation},
                  {"sequence", row->sequence},
                  {"revision", row->revision},
                  {"step", row->step},
                  {"configuration", row->configuration},
                  {"valid", row->Eligible()},
                  {"presented", row->presentation == p::Presentation::Presented},
                  {"retained", view.scene.plan || view.output.plan},
                  {"color", row->color},
                  {"producer", row->producerPoint},
                  {"import", row->producerColor},
                  {"extent", {row->width, row->height}},
                  {"camera", row->worldToView},
                  {"fov", row->verticalFovRadians},
                  {"draws", row->draws},
                  {"triangles", row->triangles},
                  {"uploads", row->uploadBytes},
                  {"vertices", frame.vertices},
                  {"indices", frame.indices},
                  {"cost", Describe(*row, history)},
                  {"scene", Graph(row->sceneGraph, *row)},
                  {"output", Graph(row->outputGraph, *row)},
                  {"startNs", row->host->startNs},
                  {"intervalNs", row->host->intervalNs.value_or(0)},
                  {"eventWaits", row->host->eventWait.calls},
                  {"eventWaitNs", row->host->eventWait.nanoseconds},
                  {"deliveryNs", row->host->profileDelivery.nanoseconds}});
        }
    }
}
