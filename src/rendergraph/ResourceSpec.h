#pragma once

#include <origo/rendergraph/Graph.h>

namespace origo::rendergraph::detail
{
    using ResourceSpec = decltype(PlannedResource::spec);

    // Debug names are labels and do not affect resource compatibility.
    [[nodiscard]] inline bool MatchesResourceSpec(const ResourceSpec& spec,
                                                  const rhi::TextureDesc& texture)
    {
        const auto* expected = std::get_if<rhi::TextureDesc>(&spec);
        return expected && expected->width == texture.width && expected->height == texture.height &&
               expected->format == texture.format && expected->usage == texture.usage &&
               expected->mipCount == texture.mipCount && expected->layerCount == texture.layerCount;
    }

    [[nodiscard]] inline bool MatchesResourceSpec(const ResourceSpec& spec,
                                                  const rhi::BufferDesc& buffer)
    {
        const auto* expected = std::get_if<rhi::BufferDesc>(&spec);
        return expected && expected->sizeBytes == buffer.sizeBytes &&
               expected->memoryUsage == buffer.memoryUsage && expected->usage == buffer.usage;
    }

    [[nodiscard]] inline bool MatchesResourceSpec(const ResourceSpec& first,
                                                  const ResourceSpec& second)
    {
        return std::visit([&second](const auto& desc) { return MatchesResourceSpec(second, desc); },
                          first);
    }
}
