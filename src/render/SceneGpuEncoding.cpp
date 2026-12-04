#include "SceneGpuEncoding.h"

#include "ScenePublication.h"

#include <origo/core/DevAssert.h>

#ifdef ORIGO_RENDER_SCENE_SHADERS
#include <SceneShaders/ClearSceneTable.h>
#include <SceneShaders/ProbeScene.h>
#include <SceneShaders/ScatterSceneTable.h>
#endif

#include <algorithm>
#include <cstring>
#include <span>

namespace origo::render::detail
{
    namespace
    {
        static_assert(sizeof(SceneAbi::InstanceRecord) == 96);
        static_assert(sizeof(SceneAbi::GeometryRecord) == 48);
        static_assert(sizeof(SceneAbi::MaterialRecord) == 32);
        static_assert(sizeof(SceneAbi::MaterialMapRecord) == 16);
        static_assert(sizeof(SceneAbi::InstanceUpdate) == 112);
        static_assert(sizeof(SceneAbi::GeometryUpdate) == 64);
        static_assert(sizeof(SceneAbi::MaterialUpdate) == 48);
        static_assert(sizeof(SceneAbi::MaterialMapUpdate) == 32);
        static_assert(sizeof(SceneAbi::SceneRoot) == 48);
        static_assert(offsetof(SceneAbi::InstanceUpdate, record) == 16);
        static_assert(offsetof(SceneAbi::InstanceRecord, objectToWorld) == 16);
        static_assert(offsetof(SceneAbi::InstanceRecord, materialMapBase) == 80);

        SceneAbi::InstanceRecord Encode(const SceneObjectWrite<SceneInstanceRecord>& write)
        {
            const auto& record = write.record;
            const auto values = math::ToColumnMajorArray(record.objectToWorld);
            shader::ColumnMajorFloat4x4 matrix{};
            for (std::size_t column = 0; column < 4; ++column)
            {
                std::copy_n(values.data() + 4 * column, 4, matrix.columns[column].components);
            }
            return {.generation = record.generation,
                    .geometrySlot = record.geometrySlot,
                    .geometryGeneration = record.geometryGeneration,
                    .flags = record.rasterEnabled ? SceneAbi::kRasterEnabled : 0,
                    .objectToWorld = matrix,
                    .materialMapBase = record.materialMapBase};
        }

        SceneAbi::GeometryRecord Encode(const SceneObjectWrite<SceneGeometryRecord>& write)
        {
            const auto& record = write.record;
            return {.generation = record.generation,
                    .vertexCount = record.vertexCount,
                    .triangleCount = record.triangleCount,
                    .sectionCount = record.sectionCount,
                    .boundsMin = {{record.boundsMin.x, record.boundsMin.y, record.boundsMin.z, 0}},
                    .boundsMax = {{record.boundsMax.x, record.boundsMax.y, record.boundsMax.z, 0}}};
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
