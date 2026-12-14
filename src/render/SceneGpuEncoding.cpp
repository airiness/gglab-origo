#include "SceneGpuEncoding.h"

#include "ScenePublication.h"

#include <origo/core/DevAssert.h>

#ifdef ORIGO_RENDER_SCENE_SHADERS
#include <SceneShaders/ClearSceneTable.h>
#include <SceneShaders/ProbeScene.h>
#include <SceneShaders/ScatterSceneTable.h>
#endif

#include <glm/geometric.hpp>

#include <algorithm>
#include <cstring>
#include <span>

namespace origo::render::detail
{
    namespace
    {
        static_assert(sizeof(SceneAbi::InstanceRecord) == 96);
        static_assert(sizeof(SceneAbi::GeometryRecord) == 64);
        static_assert(sizeof(SceneAbi::MaterialRecord) == 32);
        static_assert(sizeof(SceneAbi::MaterialMapRecord) == 16);
        static_assert(sizeof(SceneAbi::InstanceUpdate) == 112);
        static_assert(sizeof(SceneAbi::GeometryUpdate) == 80);
        static_assert(sizeof(SceneAbi::MaterialUpdate) == 48);
        static_assert(sizeof(SceneAbi::MaterialMapUpdate) == 32);
        static_assert(sizeof(SceneAbi::SceneRoot) == 48);
        static_assert(offsetof(SceneAbi::InstanceUpdate, record) == 16);
        static_assert(offsetof(SceneAbi::InstanceRecord, objectToWorld) == 16);
        static_assert(offsetof(SceneAbi::InstanceRecord, materialMapBase) == 80);

        SceneAbi::InstanceRecord Encode(const SceneObjectWrite<SceneInstanceRecord>& write)
        {
            const auto& record = write.record;
            return {.generation = record.generation,
                    .geometrySlot = record.geometrySlot,
                    .geometryGeneration = record.geometryGeneration,
                    .flags = record.rasterEnabled ? SceneAbi::kRasterEnabled : 0,
                    .objectToWorld = EncodeMatrix(record.objectToWorld),
                    .materialMapBase = record.materialMapBase};
        }

        SceneAbi::GeometryRecord Encode(const SceneObjectWrite<SceneGeometryRecord>& write)
        {
            const auto& record = write.record;
            const auto layout = record.data ? GetGeometryLayout(*record.data) : GeometryLayout{};
            return {.generation = record.generation,
                    .vertexCount = record.vertexCount,
                    .triangleCount = record.triangleCount,
                    .sectionCount = record.sectionCount,
                    .boundsMin = {{record.boundsMin.x, record.boundsMin.y, record.boundsMin.z, 0}},
                    .boundsMax = {{record.boundsMax.x, record.boundsMax.y, record.boundsMax.z, 0}},
                    .positionOffsetBytes = 0,
                    .indexOffsetBytes = layout.indexOffsetBytes,
                    .normalOffsetBytes = layout.normalOffsetBytes,
                    .flags = record.data ? SceneAbi::kGeometryHasData |
                                               (record.data->normals.empty()
                                                    ? 0u
                                                    : SceneAbi::kGeometryHasNormals)
                                         : 0u};
        }

        SceneAbi::MaterialRecord Encode(const SceneObjectWrite<SceneMaterialRecord>& write)
        {
            const auto& color = write.record.linearRgba;
            return {.generation = write.record.generation,
                    .baseColor = {{color.r, color.g, color.b, color.a}}};
        }

        SceneAbi::MaterialMapRecord Encode(const SceneMaterialMapWrite& write)
        {
            return {.materialSlot = write.materialSlot,
                    .materialGeneration = write.materialGeneration};
        }

        template <typename GpuUpdate, typename CpuWrite>
        std::vector<std::byte> EncodeBatch(const std::vector<CpuWrite>& writes,
                                           const SceneScatterBatch& batch)
        {
            const auto source =
                std::span{writes}.subspan(static_cast<std::size_t>(batch.firstUpdate), batch.count);
            std::vector<std::byte> bytes(source.size() * sizeof(GpuUpdate));
            auto* destination = bytes.data();
            for (const auto& write : source)
            {
                const GpuUpdate encoded{.slot = write.slot, .record = Encode(write)};
                std::memcpy(destination, &encoded, sizeof(encoded));
                destination += sizeof(encoded);
            }
            return bytes;
        }
    }

    GeometryLayout GetGeometryLayout(const GeometryData& data) noexcept
    {
        constexpr uint64_t kVectorBytes = sizeof(float) * 3;
        const auto indexOffset = data.positions.size() * kVectorBytes;
        const auto positionsAndIndices =
            indexOffset + data.triangleIndices.size() * sizeof(uint32_t);
        return {static_cast<uint32_t>(indexOffset),
                data.normals.empty() ? 0u : static_cast<uint32_t>(positionsAndIndices),
                positionsAndIndices + data.normals.size() * kVectorBytes};
    }

    void EncodeGeometryStreams(const GeometryData& data, const GeometryLayout& layout,
                               std::span<std::byte> bytes) noexcept
    {
        ORIGO_DEV_ASSERT(bytes.size() >= layout.sizeBytes);
        const auto packVectors =
            [&](std::span<const glm::vec3> vectors, uint32_t offset, bool normalize)
        {
            auto* destination = bytes.data() + offset;
            for (const auto& input : vectors)
            {
                // Normalize normals in FP64 so any accepted finite nonzero FP32 input
                // has unit length before GPU rounding or flush-to-zero.
                const auto v = normalize ? glm::vec3(glm::normalize(glm::dvec3(input))) : input;
                const float components[]{v.x, v.y, v.z};
                std::memcpy(destination, components, sizeof(components));
                destination += sizeof(components);
            }
        };
        packVectors(data.positions, 0, false);
        const auto indices = std::as_bytes(std::span{data.triangleIndices});
        std::memcpy(bytes.data() + layout.indexOffsetBytes, indices.data(), indices.size());
        packVectors(data.normals, layout.normalOffsetBytes, true);
    }

    shader::ColumnMajorFloat4x4 EncodeMatrix(const glm::mat4& matrix) noexcept
    {
        const auto values = math::ToColumnMajorArray(matrix);
        shader::ColumnMajorFloat4x4 encoded{};
        for (std::size_t column = 0; column < 4; ++column)
        {
            std::copy_n(values.data() + 4 * column, 4, encoded.columns[column].components);
        }
        return encoded;
    }

    SceneUpdateCounts CountSceneUpdates(const FrozenSceneUpdate& update)
    {
        return {update.instances.size(), update.geometries.size(), update.materials.size(),
                update.materialMaps.size()};
    }

    SceneAbi::SceneRoot
    EncodeSceneRoot(const SceneTableAllocations& tables,
                    const std::array<uint32_t, kSceneTables.size()>& descriptors, uint64_t revision,
                    uint64_t serial)
    {
        return {descriptors[0],
                descriptors[1],
                descriptors[2],
                descriptors[3],
                tables[0].capacity,
                tables[1].capacity,
                tables[2].capacity,
                tables[3].capacity,
                static_cast<uint32_t>(revision),
                static_cast<uint32_t>(revision >> 32),
                static_cast<uint32_t>(serial),
                static_cast<uint32_t>(serial >> 32)};
    }

    std::vector<std::byte> EncodeSceneRootSlice(const SceneAbi::SceneRoot& root,
                                                std::size_t sliceBytes)
    {
        ORIGO_DEV_ASSERT(sliceBytes >= sizeof(root));
        std::vector<std::byte> bytes(sliceBytes);
        std::memcpy(bytes.data(), &root, sizeof(root));
        return bytes;
    }

    std::vector<std::byte> EncodeSceneScatterBatch(const FrozenSceneUpdate& update,
                                                   const SceneScatterBatch& batch)
    {
        switch (batch.table)
        {
        case SceneTable::Instance:
            return EncodeBatch<SceneAbi::InstanceUpdate>(update.instances, batch);
        case SceneTable::Geometry:
            return EncodeBatch<SceneAbi::GeometryUpdate>(update.geometries, batch);
        case SceneTable::Material:
            return EncodeBatch<SceneAbi::MaterialUpdate>(update.materials, batch);
        case SceneTable::MaterialMap:
            return EncodeBatch<SceneAbi::MaterialMapUpdate>(update.materialMaps, batch);
        }
        return {};
    }
}
