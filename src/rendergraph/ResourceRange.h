#pragma once

#include <origo/rendergraph/Graph.h>

#include <span>

namespace origo::rendergraph::detail
{
    [[nodiscard]] ResourceRange WholeRange(const PlannedResource& resource);
    void NormalizeImportSnapshot(ImportSnapshot& snapshot, const PlannedResource& resource);
    [[nodiscard]] bool Contains(const ResourceRange& outer, const ResourceRange& inner);
    [[nodiscard]] bool RangeLess(const ResourceRange& left, const ResourceRange& right);
    // Compute the exclusive end of a checked byte range.
    [[nodiscard]] constexpr uint64_t BufferRangeEnd(rhi::BufferRange range)
    {
        return range.offsetBytes + range.sizeBytes;
    }
    // The covering ranges are valid buffer intervals sorted by offset.
    [[nodiscard]] bool CoversBytes(std::span<const rhi::BufferRange> ranges,
                                   rhi::BufferRange wanted);
    [[nodiscard]] bool CoversBytes(std::span<const ResourceRange> ranges, rhi::BufferRange wanted);
    // Intersect and Subtract require ranges that passed Contains against their resource.
    [[nodiscard]] std::optional<ResourceRange> Intersect(const ResourceRange& left,
                                                         const ResourceRange& right);
    [[nodiscard]] std::vector<ResourceRange> Subtract(const ResourceRange& range,
                                                      const ResourceRange& hole);
}
