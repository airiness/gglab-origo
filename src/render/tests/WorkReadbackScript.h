#pragma once

#include "consumer/GeometryFixture.h"
#include "shaders/SceneLayout.h"

#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/WorkBudget.h>

namespace origo::render::test
{
    // One fixture can exercise the public API or the independent fixed/reference kernels.
    using WorkMode = std::variant<FixedWorkMode, GeometryWorkInspection>;

    struct WorkCase
    {
        explicit WorkCase(WorkMode mode)
            : mode(mode), statistics(mode == WorkMode{GeometryWorkInspection::Statistics}),
              detailed(mode == WorkMode{GeometryWorkInspection::Detailed}),
              compact(statistics || detailed || ComparesCompact(std::get<FixedWorkMode>(mode)))
        {
        }

        [[nodiscard]] uint64_t Bytes(WorkBudget budget, bool consume = false) const
        {
            if (statistics)
            {
                return kStatisticsBytes;
            }
            if (detailed || consume)
            {
                return budget.ConsumptionBytes();
            }
            return compact ? budget.ComparisonBytes() : budget.maps * kItemBytes;
        }

        const WorkMode mode;
        const bool statistics;
        const bool detailed;
        const bool compact;
    };

    inline SceneAbi::ProbeResult ProbeRecord(const ScenePublishReceipt& receipt,
                                             InstanceId instance, GeometryId geometry,
                                             MaterialId material, bool enabled)
    {
        SceneAbi::ProbeResult data{};
        data.valid = 1;
        data.revisionLow = static_cast<uint32_t>(receipt.revision);
        data.revisionHigh = static_cast<uint32_t>(receipt.revision >> 32);
        data.serialLow = static_cast<uint32_t>(receipt.sequence);
        data.serialHigh = static_cast<uint32_t>(receipt.sequence >> 32);
        data.instanceSlot = instance.GetSlot();
        data.instanceGeneration = instance.GetGeneration();
        data.geometrySlot = geometry.GetSlot();
        data.geometryGeneration = geometry.GetGeneration();
        data.materialSlot = material.GetSlot();
        data.materialGeneration = material.GetGeneration();
        data.flags = enabled ? SceneAbi::kRasterEnabled : 0;
        return data;
    }

    // A single identity-transformed cube, starting at map zero. Tests corrupt individual
    // fields only after constructing an otherwise consistent readback group.
    template <size_t Maps> struct CubeWorkScript
    {
        static_assert(Maps >= kCubeFaces);
        std::array<SceneAbi::WorkItem, Maps> items{};
        std::array<SceneAbi::WorkCheck, Maps> checks{};
        SceneAbi::WorkCounts counts{};
        SceneAbi::WorkBucket bucket{};
        SceneAbi::WorkDiagnostics diagnostics{};

        CubeWorkScript(const ScenePublishReceipt& receipt, InstanceId instance, GeometryId geometry,
                       MaterialId material, bool enabled)
        {
            const auto count = enabled ? kCubeFaces : 0u;
            counts = {enabled, enabled, count, 0};
            bucket = {count, count, 0, 0};
            diagnostics = {0, 0, static_cast<uint32_t>(receipt.sequence),
                           static_cast<uint32_t>(receipt.sequence >> 32)};
            const auto cube = Cube();
            for (uint32_t i = 0; i < count; ++i)
            {
                items[i] = {instance.GetSlot(), i, instance.GetGeneration(),
                            geometry.GetGeneration()};
                const auto first = kFaceVertices * i;
                const auto& position = cube.positions[first];
                checks[i] = {.instanceSlot = instance.GetSlot(),
                             .instanceGeneration = instance.GetGeneration(),
                             .sectionIndex = i,
                             .mapSlot = i,
                             .geometrySlot = geometry.GetSlot(),
                             .geometryGeneration = geometry.GetGeneration(),
                             .materialSlot = material.GetSlot(),
                             .materialGeneration = material.GetGeneration(),
                             .firstTriangle = kFaceTriangles * i,
                             .triangleCount = kFaceTriangles,
                             .index0 = first,
                             .index1 = first + 1,
                             .index2 = first + 2,
                             .status = SceneAbi::kWorkSuccess,
                             .localPosition = {{position.x, position.y, position.z, 1}},
                             .worldPosition = {{position.x, position.y, position.z, 1}}};
            }
        }
    };
}
