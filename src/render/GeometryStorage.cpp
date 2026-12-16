#include "GeometryStorage.h"

#include "ScenePublication.h"

#include <origo/core/CheckedArithmetic.h>

#include <algorithm>
#include <cstring>
#include <limits>

namespace origo::render::detail
{
    namespace
    {
        static_assert(sizeof(SceneAbi::GeometryClearRecord) == kGeometryBlockAlignment);
        static_assert(kGeometryBlockAlignment == 16);
        static_assert(sizeof(GeometryDescription) == 48);
        static_assert(offsetof(GeometryDescription, boundsMin) == 16);
        static_assert(offsetof(GeometryDescription, boundsMax) == 32);
        static_assert(sizeof(GeometryAddress) == SceneAbi::kGeometryAddressStrideBytes);
        static_assert(offsetof(GeometryAddress, positionOffsetBytes) ==
                      SceneAbi::kGeometryStreamsOffsetBytes);
        static_assert(SceneAbi::kGeometryIndexStrideBytes == sizeof(uint32_t));
        static_assert(SceneAbi::kTriangleCorners == 3);

        constexpr uint64_t kMaxBytes = std::numeric_limits<uint32_t>::max();
        constexpr uint64_t kTriangleBytes =
            SceneAbi::kTriangleCorners * SceneAbi::kGeometryIndexStrideBytes;
    }

    std::optional<GeometryStorageLayout> PlanGeometryStorage(uint64_t geometryCapacity,
                                                             uint64_t sizeBytes,
                                                             uint64_t maxStorageRangeBytes,
                                                             uint64_t maxBufferBytes) noexcept
    {
        const auto directory = core::TryMultiply(geometryCapacity, sizeof(GeometryAddress));
        const auto limit = std::min({maxStorageRangeBytes, maxBufferBytes, kMaxBytes});
        if (!directory || !*directory || *directory > sizeBytes ||
            sizeBytes > limit - limit % kGeometryBlockAlignment ||
            sizeBytes % kGeometryBlockAlignment != 0)
        {
            return {};
        }
        return GeometryStorageLayout{static_cast<uint32_t>(*directory),
                                     static_cast<uint32_t>(sizeBytes)};
    }

    std::optional<GeometryBlockLayout> PlanGeometryBlock(uint64_t vertexCount,
                                                         uint64_t triangleCount,
                                                         uint64_t sectionCount,
                                                         bool hasNormals) noexcept
    {
        if (!vertexCount || !sectionCount || sectionCount > triangleCount)
        {
            return {};
        }
        const auto positions = core::TryMultiply(vertexCount, SceneAbi::kGeometryVectorStrideBytes);
        const auto indices = core::TryMultiply(triangleCount, kTriangleBytes);
        const auto sections =
            core::TryMultiply(sectionCount, SceneAbi::kGeometrySectionStrideBytes);
        if (!positions || !indices || !sections)
        {
            return {};
        }
        const auto endIndices = core::TryAdd(*positions, *indices);
        const auto streams =
            endIndices ? core::TryAdd(*endIndices, hasNormals ? *positions : 0) : std::nullopt;
        const auto end = streams ? core::TryAdd(*streams, *sections) : std::nullopt;
        const auto bytes = end ? core::TryAlignUp(*end, kGeometryBlockAlignment) : std::nullopt;
        if (!bytes || *bytes > kMaxBytes)
        {
            return {};
        }
        return GeometryBlockLayout{{static_cast<uint32_t>(*positions),
                                    hasNormals ? static_cast<uint32_t>(*endIndices) : 0u, *streams},
                                   static_cast<uint32_t>(*bytes)};
    }

    GeometryDescription EncodeGeometryDescription(const SceneGeometryRecord& geometry) noexcept
    {
        return {geometry.generation,
                geometry.vertexCount,
                geometry.triangleCount,
                geometry.sectionCount,
                {{geometry.boundsMin.x, geometry.boundsMin.y, geometry.boundsMin.z, 0}},
                {{geometry.boundsMax.x, geometry.boundsMax.y, geometry.boundsMax.z, 0}}};
    }

    std::optional<PackedGeometry> PackGeometry(const SceneGeometryRecord& geometry,
                                               std::span<const GeometrySection> sections,
                                               GeometryStorageLayout storage,
                                               uint64_t blockBaseBytes)
    {
        if (!geometry.generation || !geometry.data || sections.size() != geometry.sectionCount ||
            blockBaseBytes < storage.directoryBytes || blockBaseBytes % kGeometryBlockAlignment)
        {
            return {};
        }
        const auto& data = *geometry.data;
        const bool normals = !data.normals.empty();
        const auto layout = PlanGeometryBlock(geometry.vertexCount, geometry.triangleCount,
                                              geometry.sectionCount, normals);
        if (!layout ||
            !core::ContainsByteRange(storage.sizeBytes, blockBaseBytes, layout->blockBytes) ||
            data.positions.size() != geometry.vertexCount ||
            data.triangleIndices.size() !=
                uint64_t{geometry.triangleCount} * SceneAbi::kTriangleCorners ||
            (normals && data.normals.size() != geometry.vertexCount))
        {
            return {};
        }

        uint64_t end = 0;
        for (const auto& section : sections)
        {
            if (section.firstTriangle != end || !section.triangleCount)
            {
                return {};
            }
            end += section.triangleCount;
        }
        if (end != geometry.triangleCount)
        {
            return {};
        }

        const auto& streams = layout->streams;
        const GeometryAddress address{geometry.generation,
                                      static_cast<uint32_t>(blockBaseBytes),
                                      layout->blockBytes,
                                      kAddressValid | (normals ? kAddressHasNormals : 0u),
                                      0,
                                      streams.indexOffsetBytes,
                                      streams.normalOffsetBytes,
                                      static_cast<uint32_t>(streams.sizeBytes)};
        std::vector<std::byte> bytes(layout->blockBytes);
        EncodeGeometryStreams(data, streams, bytes);
        auto* output = bytes.data() + address.sectionOffsetBytes;
        for (const auto& section : sections)
        {
            const uint32_t range[]{section.firstTriangle, section.triangleCount};
            static_assert(sizeof(range) == SceneAbi::kGeometrySectionStrideBytes);
            std::memcpy(output, range, sizeof(range));
            output += sizeof(range);
        }
        return PackedGeometry{address, std::move(bytes)};
    }
}
