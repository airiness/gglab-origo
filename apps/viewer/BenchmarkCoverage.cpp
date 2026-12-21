#include "BenchmarkCoverage.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <nlohmann/json.hpp>

namespace origo::viewer
{
    namespace p = profiling;
    using core::Require;

    void BenchmarkCoverage::Configure(ViewerProfile& profile, std::string_view mode)
    {
        ViewerRecording selection{{mode != "counters", mode != "scopes"}};
        using enum rendergraph::TimingMode;
        if (mode == "selected")
        {
            selection.gpu = Selected;
            std::ranges::copy("Geometry Pass", selection.scene.begin());
            std::ranges::copy("Composite scene color", selection.output.begin());
        }
        else if (mode == "graph" || mode == "all")
        {
            selection.gpu = mode == "graph" ? Graph : All;
        }
        else
        {
            Require(mode == "counters" || mode == "scopes" || mode == "both",
                    "Invalid benchmark recording mode");
        }
        profile.Configure(selection);
    }

    void BenchmarkCoverage::Checkpoint(const p::History& history, uint32_t completed)
    {
        // Only long runs reach this point. Leave the younger half for in-flight deliveries.
        if (completed - m_Operations == kHistory)
        {
            Require(history.Size() == kHistory, "Short benchmark history");
            Read(history, 0, kHistory / 2);
        }
    }

    void BenchmarkCoverage::Finish(const p::History& history, uint32_t frames)
    {
        const auto remaining = frames - m_Operations;
        Require(!history.Pending() && !history.Rejected() && remaining <= history.Size(),
                "Unsettled benchmark history");
        Read(history, history.Size() - remaining, remaining);
        m_Evicted = history.Evicted();
    }

    void BenchmarkCoverage::Read(const p::History& history, size_t first, size_t count)
    {
        using enum p::Availability;
        for (size_t index = first; index < first + count; ++index)
        {
            const auto* row = history.Find(history.At(index));
            Require(row && row->Eligible() && !row->Pending() &&
                        row->presentation == p::Presentation::Offscreen &&
                        row->sceneGraph.id.point == row->producerPoint &&
                        row->producerColor == row->color &&
                        row->outputGraph.id.point == row->producerPoint + 1,
                    "Invalid benchmark submission");
            if (!m_Operations)
            {
                m_FirstSequence = row->sequence;
            }
            Require(row->sequence == m_FirstSequence + m_Operations, "Benchmark history gap");
            ++m_Operations;
            m_Scopes += row->scopeCount;
            m_Counters += row->counterCount;
            for (const auto& counter : std::span(row->counters).first(row->counterCount))
            {
                const auto key = history.Definitions()[counter.definition].metadata.key;
                if (key == "graph.dispatches")
                {
                    m_Dispatches += std::get<uint64_t>(counter.value);
                }
                else if (key == "graph.bufferCopyBytes")
                {
                    m_Copies += std::get<uint64_t>(counter.value);
                }
                else if (key == "graph.barriers")
                {
                    m_Barriers += std::get<uint64_t>(counter.value);
                }
            }
            for (const auto* graph : {&row->sceneGraph, &row->outputGraph})
            {
                if (graph->requested == p::TimingDetail::Off)
                {
                    Require(graph->state == NotSelected, "Unexpected benchmark timing");
                    continue;
                }
                Require(graph->state == Available && graph->requested == graph->actual &&
                            graph->collected >= row->step,
                        "Incomplete benchmark timing coverage");
                ++m_Graphs;
                m_Passes += graph->count;
                m_MaxAge = std::max(m_MaxAge, graph->collected - row->step);
            }
            m_SceneNs += row->sceneGraph.graph.nanoseconds;
            m_OutputNs += row->outputGraph.graph.nanoseconds;
            const auto& work = row->work;
            Require(work.state == Available || work.state == NotSelected ||
                        work.state == BudgetFull,
                    "Invalid benchmark work delivery");
            m_Full += work.state == BudgetFull;
            m_Work += work.state == Available;
            m_Requested += work.requested;
            m_Effective += work.effective;
            m_Dropped += work.dropped;
        }
    }

    nlohmann::json BenchmarkCoverage::Describe(std::string_view mode) const
    {
        return {{"mode", mode},
                {"operations", m_Operations},
                {"firstSequence", m_FirstSequence},
                {"scopes", m_Scopes},
                {"counters", m_Counters},
                {"graphs", m_Graphs},
                {"passes", m_Passes},
                {"markers", rendergraph::kMarkersPerInterval * (m_Graphs + m_Passes)},
                {"maxAgeSteps", m_MaxAge},
                {"sceneNs", m_SceneNs},
                {"outputNs", m_OutputNs},
                {"dispatches", m_Dispatches},
                {"bufferCopyBytes", m_Copies},
                {"barriers", m_Barriers},
                {"work", m_Work},
                {"budgetFull", m_Full},
                {"requested", m_Requested},
                {"effective", m_Effective},
                {"dropped", m_Dropped},
                {"history", kHistory},
                {"evicted", m_Evicted}};
    }
}
