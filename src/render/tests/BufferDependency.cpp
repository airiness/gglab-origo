#include "BufferDependency.h"

#include <algorithm>

namespace origo::render::test
{
    namespace rg = rendergraph;

    bool Covers(rhi::AccessScope available, rhi::AccessScope required)
    {
        return available == required ||
               (required.access == rhi::Access::ShaderRead && available.access == required.access &&
                rhi::IsShaderReadStages(available.stage) &&
                (available.stage & required.stage) == required.stage);
    }

    const rg::PlannedBarrier*
    BufferDependency::Find(const rg::SynchronizationPlan& plan, const rg::GraphRunRecord& run,
                           std::optional<rg::AccessLocation> sharedReader) const
    {
        const auto matches = [&](const rg::GpuHazard& hazard, rg::AccessLocation reader)
        {
            return hazard.kind == kind && hazard.resource == resource &&
                   hazard.physicalRange == range && hazard.earlier == earlier &&
                   hazard.later == reader;
        };
        if (!std::ranges::any_of(plan.hazards, [&](const auto& h) { return matches(h, later); }))
        {
            return nullptr;
        }
        const auto covers = [&](const rg::PlannedBarrier& b)
        {
            if (b.texture || b.resource != resource || b.physicalRange != range ||
                b.source != source || !Covers(b.destination, destination))
            {
                return false;
            }
            const auto boundary = b.beforePass.value_or(run.passes.size());
            if ((b.beforePass && boundary >= run.passes.size()) ||
                (earlier.boundary == rg::Boundary::Pass && boundary <= earlier.index))
            {
                return false;
            }
            const auto linked = [&](rg::AccessLocation reader)
            {
                return (reader.boundary == rg::Boundary::Export || boundary <= reader.index) &&
                       std::ranges::any_of(
                           b.hazards, [&](size_t i)
                           { return i < plan.hazards.size() && matches(plan.hazards[i], reader); });
            };
            return linked(later) ||
                   (sharedReader && sharedReader->index < later.index && linked(*sharedReader));
        };
        if (!std::ranges::any_of(plan.barriers, covers))
        {
            return nullptr;
        }
        const auto recorded = std::ranges::find_if(
            run.barriers, [&](const auto& entry)
            { return !entry.capture && !entry.afterCopy && covers(entry.barrier); });
        return recorded == run.barriers.end() ? nullptr : &recorded->barrier;
    }
}
