#include "ProfilerHistory.h"

#include <origo/rendergraph/GpuTimings.h>

#include <algorithm>
#include <cmath>

namespace origo::devtools::detail
{
    namespace
    {
        namespace p = profiling;
        namespace rg = rendergraph;

        std::string_view Text(const auto& name)
        {
            return {name.data(), static_cast<size_t>(std::ranges::find(name, '\0') - name.begin())};
        }

        std::span<const p::PassTime> Timed(const p::GpuRecord& gpu)
        {
            // Pending records reserve count entries before their names and indices arrive.
            return std::span(gpu.passes)
                .first(gpu.state == p::Availability::Available ? gpu.count : 0);
        }

        bool AllOccurrences(const p::GpuRecord& gpu, std::string_view name)
        {
            return gpu.state == p::Availability::Available &&
                   (gpu.actual == p::TimingDetail::All ||
                    (gpu.actual == p::TimingDetail::Selected && Text(gpu.target) == name &&
                     !gpu.targetOccurrence));
        }
    }

    const char* DescribeMatch(MatchState state)
    {
        using enum MatchState;
        switch (state)
        {
        case Measured:
            return "Measured";
        case Untimed:
            return "Found, not timed";
        case Missing:
            return "Not found";
        case Ambiguous:
            return "Ambiguous - reselect";
        case Pending:
            return "Pending";
        case NotExecuted:
            return "Not executed";
        case Failed:
            return "Timing failed";
        case Unknown:
            return "Unknown";
        }
        return "Unknown";
    }

    std::optional<PassTarget> IdentifyPass(const ProfileView& view, GraphRole role, size_t index)
    {
        const auto& graph = role == GraphRole::Output ? view.output : view.scene;
        if (!view.sample || graph.key.role != role || graph.key.origin != view.sample->key)
        {
            return {};
        }
        const auto& sample = *view.sample;
        const auto& gpu = role == GraphRole::Output ? sample.outputGraph : sample.sceneGraph;
        if (graph.key.submission != gpu.id || !gpu.id.point)
        {
            return {};
        }
        if (graph.plan)
        {
            const auto& passes = graph.plan->passes;
            if (index >= passes.size())
            {
                return {};
            }
            const auto& pass = passes[index];
            const auto before = std::span(passes).first(index);
            const auto occurrence = std::ranges::count(before, pass.name, &rg::PlannedPass::name);
            return PassTarget{sample.scene,
                              role,
                              pass.name,
                              static_cast<size_t>(occurrence),
                              static_cast<uint32_t>(pass.kind),
                              std::ranges::count(passes, pass.name, &rg::PlannedPass::name),
                              std::string(sample.Workload())};
        }
        const auto passes = Timed(gpu);
        const auto it = std::ranges::find(passes, index, &p::PassTime::index);
        if (it == passes.end())
        {
            return {};
        }
        PassTarget target{sample.scene, role, std::string(Text(it->name)),   it->occurrence,
                          it->kind,     {},   std::string(sample.Workload())};
        if (it->occurrenceCount)
        {
            target.occurrenceCount = it->occurrenceCount;
        }
        else if (AllOccurrences(gpu, target.name))
        {
            target.occurrenceCount = std::ranges::count_if(
                passes, [&](const auto& row) { return Text(row.name) == target.name; });
        }
        return target;
    }

    PassMatch ResolvePass(const ProfileView& view, const PassTarget& target)
    {
        using enum MatchState;
        const bool output = target.role == GraphRole::Output;
        const auto& graph = output ? view.output : view.scene;
        if (!view.sample || graph.key.role != target.role || view.sample->scene != target.scene ||
            view.sample->Workload() != target.workload)
        {
            return {Missing};
        }
        const auto& gpu = output ? view.sample->outputGraph : view.sample->sceneGraph;
        if (graph.key.origin != view.sample->key || graph.key.submission != gpu.id)
        {
            return {Unknown};
        }
        if (!gpu.id.point)
        {
            return {gpu.attempt == p::Attempt::Unknown ? Unknown : NotExecuted};
        }
        size_t index = kAbsent, names = 0;
        if (graph.plan)
        {
            for (size_t i = 0; i < graph.plan->passes.size(); ++i)
            {
                const auto& pass = graph.plan->passes[i];
                if (pass.name != target.name)
                {
                    continue;
                }
                if (names == target.occurrence)
                {
                    if (static_cast<uint32_t>(pass.kind) != target.kind)
                    {
                        return {Ambiguous};
                    }
                    index = i;
                }
                ++names;
            }
            if (index == kAbsent)
            {
                return {Missing};
            }
        }
        const p::PassTime* measured = nullptr;
        for (const auto& row : Timed(gpu))
        {
            if (Text(row.name) != target.name)
            {
                continue;
            }
            if (!graph.plan)
            {
                ++names;
            }
            if (row.occurrence == target.occurrence)
            {
                if (measured || row.kind != target.kind || (index != kAbsent && index != row.index))
                {
                    return {Ambiguous};
                }
                index = row.index;
                measured = &row;
            }
        }
        const bool complete = graph.plan || AllOccurrences(gpu, target.name);
        if (complete && index == kAbsent)
        {
            return {Missing};
        }
        if (target.occurrenceCount && ((complete && names != *target.occurrenceCount) ||
                                       (measured && measured->occurrenceCount &&
                                        measured->occurrenceCount != *target.occurrenceCount)))
        {
            return {Ambiguous};
        }
        if (graph.recorded &&
            std::ranges::find(graph.recorded->passes, index) == graph.recorded->passes.end())
        {
            return {NotExecuted, index};
        }
        if (measured)
        {
            const auto ns = measured->body.nanoseconds;
            return std::isfinite(ns) && ns >= 0 ? PassMatch{Measured, index, ns}
                                                : PassMatch{Failed, index};
        }
        if (gpu.state == p::Availability::Pending)
        {
            if (index != kAbsent &&
                (gpu.actual == p::TimingDetail::Graph ||
                 (gpu.actual == p::TimingDetail::Selected &&
                  (Text(gpu.target) != target.name ||
                   (gpu.targetOccurrence && gpu.targetOccurrence != target.occurrence)))))
            {
                return {Untimed, index};
            }
            return {Pending, index};
        }
        if (index == kAbsent && gpu.issue == static_cast<uint32_t>(rg::TimingIssue::MissingPass) &&
            Text(gpu.target) == target.name &&
            (!gpu.targetOccurrence || gpu.targetOccurrence == target.occurrence))
        {
            return {Missing};
        }
        if (gpu.state != p::Availability::Available && gpu.state != p::Availability::NotSelected)
        {
            return {Failed, index};
        }
        return {index == kAbsent ? Unknown : Untimed, index};
    }
}
