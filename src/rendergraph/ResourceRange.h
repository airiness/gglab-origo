#pragma once

#include <origo/rendergraph/Graph.h>

namespace origo::rendergraph::detail
{
    [[nodiscard]] rhi::Extent2D MipExtent(const rhi::TextureDesc& spec, uint32_t mip);
    [[nodiscard]] ResourceRange WholeRange(const PlannedResource& resource);
    [[nodiscard]] bool Contains(const ResourceRange& outer, const ResourceRange& inner);
    [[nodiscard]] bool RangeLess(const ResourceRange& left, const ResourceRange& right);
    // Intersect and Subtract require ranges that passed Contains against their resource.
    [[nodiscard]] std::optional<ResourceRange> Intersect(const ResourceRange& left,
                                                         const ResourceRange& right);
    [[nodiscard]] std::vector<ResourceRange> Subtract(const ResourceRange& range,
                                                      const ResourceRange& hole);
}
