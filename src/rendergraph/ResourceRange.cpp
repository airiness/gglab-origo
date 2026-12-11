#include "ResourceRange.h"

#include <origo/core/CheckedArithmetic.h>

#include <algorithm>
#include <functional>
#include <tuple>

namespace origo::rendergraph::detail
{
    namespace
    {
        bool ContainsInterval(uint32_t first, uint32_t count, uint32_t innerFirst,
                              uint32_t innerCount)
        {
            return innerFirst >= first && innerCount != 0 && innerCount <= count &&
                   innerFirst - first <= count - innerCount;
        }

        template <typename Range, typename Projection>
        bool CoversProjectedBytes(std::span<const Range> ranges, rhi::BufferRange wanted,
                                  Projection bytes)
        {
            const auto wantedEnd = core::TryAdd(wanted.offsetBytes, wanted.sizeBytes);
            if (wanted.sizeBytes == 0 || !wantedEnd)
            {
                return false;
            }
            auto cursor = wanted.offsetBytes;
            for (const auto& range : ranges)
            {
                const auto current = bytes(range);
                if (current.offsetBytes > cursor)
                {
                    return false;
                }
                cursor = std::max(cursor, BufferRangeEnd(current));
                if (cursor >= *wantedEnd)
                {
                    return true;
                }
            }
            return false;
        }
    }

    bool CoversBytes(std::span<const rhi::BufferRange> ranges, rhi::BufferRange wanted)
    {
        return CoversProjectedBytes(ranges, wanted, std::identity{});
    }

    bool CoversBytes(std::span<const ResourceRange> ranges, rhi::BufferRange wanted)
    {
        return CoversProjectedBytes(ranges, wanted, [](const ResourceRange& range)
                                    { return std::get<rhi::BufferRange>(range); });
    }

    ResourceRange WholeRange(const PlannedResource& resource)
    {
        if (const auto* texture = std::get_if<rhi::TextureDesc>(&resource.spec))
        {
            const auto aspect = texture->format == rhi::TextureFormat::D32Float
                                    ? TextureAspect::Depth
                                    : TextureAspect::Color;
            return TextureRange{aspect, 0, texture->mipCount, 0, texture->layerCount};
        }
        return rhi::BufferRange{0, std::get<rhi::BufferDesc>(resource.spec).sizeBytes};
    }

    void NormalizeImportSnapshot(ImportSnapshot& snapshot, const PlannedResource& resource)
    {
        if (!snapshot.borrowedRange)
        {
            snapshot.borrowedRange = WholeRange(resource);
        }
        std::ranges::stable_sort(snapshot.ranges, RangeLess, &ImportedRange::range);
    }

    bool Contains(const ResourceRange& outer, const ResourceRange& inner)
    {
        if (const auto* texture = std::get_if<TextureRange>(&outer))
        {
            const auto* range = std::get_if<TextureRange>(&inner);
            return range && texture->aspect == range->aspect &&
                   ContainsInterval(texture->firstMip, texture->mipCount, range->firstMip,
                                    range->mipCount) &&
                   ContainsInterval(texture->firstLayer, texture->layerCount, range->firstLayer,
                                    range->layerCount);
        }
        const auto& buffer = std::get<rhi::BufferRange>(outer);
        const auto* range = std::get_if<rhi::BufferRange>(&inner);
        return range && range->sizeBytes != 0 && range->offsetBytes >= buffer.offsetBytes &&
               core::ContainsByteRange(buffer.sizeBytes, range->offsetBytes - buffer.offsetBytes,
                                       range->sizeBytes);
    }

    bool RangeLess(const ResourceRange& left, const ResourceRange& right)
    {
        if (left.index() != right.index())
        {
            return left.index() < right.index();
        }
        if (const auto* a = std::get_if<TextureRange>(&left))
        {
            const auto& b = std::get<TextureRange>(right);
            return std::tie(a->aspect, a->firstMip, a->firstLayer, a->mipCount, a->layerCount) <
                   std::tie(b.aspect, b.firstMip, b.firstLayer, b.mipCount, b.layerCount);
        }
        const auto& a = std::get<rhi::BufferRange>(left);
        const auto& b = std::get<rhi::BufferRange>(right);
        return std::tie(a.offsetBytes, a.sizeBytes) < std::tie(b.offsetBytes, b.sizeBytes);
    }

    std::optional<ResourceRange> Intersect(const ResourceRange& left, const ResourceRange& right)
    {
        if (const auto* a = std::get_if<TextureRange>(&left))
        {
            const auto* b = std::get_if<TextureRange>(&right);
            if (!b || a->aspect != b->aspect)
            {
                return {};
            }
            const auto firstMip = std::max(a->firstMip, b->firstMip);
            const auto lastMip = std::min(a->firstMip + a->mipCount, b->firstMip + b->mipCount);
            const auto firstLayer = std::max(a->firstLayer, b->firstLayer);
            const auto lastLayer =
                std::min(a->firstLayer + a->layerCount, b->firstLayer + b->layerCount);
            if (firstMip < lastMip && firstLayer < lastLayer)
            {
                return TextureRange{a->aspect, firstMip, lastMip - firstMip, firstLayer,
                                    lastLayer - firstLayer};
            }
            return {};
        }
        const auto& a = std::get<rhi::BufferRange>(left);
        const auto* b = std::get_if<rhi::BufferRange>(&right);
        if (b)
        {
            const auto begin = std::max(a.offsetBytes, b->offsetBytes);
            const auto end = std::min(BufferRangeEnd(a), BufferRangeEnd(*b));
            if (begin < end)
            {
                return rhi::BufferRange{begin, end - begin};
            }
        }
        return {};
    }

    std::vector<ResourceRange> Subtract(const ResourceRange& range, const ResourceRange& hole)
    {
        std::vector<ResourceRange> result;
        if (const auto* texture = std::get_if<TextureRange>(&range))
        {
            const auto& inside = std::get<TextureRange>(hole);
            const auto add =
                [&](uint32_t firstMip, uint32_t endMip, uint32_t firstLayer, uint32_t endLayer)
            {
                if (firstMip < endMip && firstLayer < endLayer)
                {
                    result.emplace_back(TextureRange{texture->aspect, firstMip, endMip - firstMip,
                                                     firstLayer, endLayer - firstLayer});
                }
            };
            const auto endMip = texture->firstMip + texture->mipCount;
            const auto endLayer = texture->firstLayer + texture->layerCount;
            const auto holeEndMip = inside.firstMip + inside.mipCount;
            const auto holeEndLayer = inside.firstLayer + inside.layerCount;
            add(texture->firstMip, inside.firstMip, texture->firstLayer, endLayer);
            add(holeEndMip, endMip, texture->firstLayer, endLayer);
            add(inside.firstMip, holeEndMip, texture->firstLayer, inside.firstLayer);
            add(inside.firstMip, holeEndMip, holeEndLayer, endLayer);
        }
        else
        {
            const auto& buffer = std::get<rhi::BufferRange>(range);
            const auto& inside = std::get<rhi::BufferRange>(hole);
            const auto end = BufferRangeEnd(buffer);
            const auto holeEnd = BufferRangeEnd(inside);
            if (buffer.offsetBytes < inside.offsetBytes)
            {
                result.emplace_back(
                    rhi::BufferRange{buffer.offsetBytes, inside.offsetBytes - buffer.offsetBytes});
            }
            if (holeEnd < end)
            {
                result.emplace_back(rhi::BufferRange{holeEnd, end - holeEnd});
            }
        }
        return result;
    }
}
