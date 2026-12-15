#include "GeometryWorkDecoder.h"

#include <algorithm>
#include <cstring>

namespace origo::render::detail
{
    namespace
    {
        GeometryWorkStatus DecodeWorkStatus(uint32_t status)
        {
            switch (status)
            {
            case SceneAbi::kWorkUnwritten:
                return GeometryWorkStatus::Unwritten;
            case SceneAbi::kWorkSuccess:
                return GeometryWorkStatus::Success;
            case SceneAbi::kWorkDirectoryGeneration:
                return GeometryWorkStatus::DirectoryGeneration;
            case SceneAbi::kWorkInvalidAddress:
                return GeometryWorkStatus::InvalidAddress;
            case SceneAbi::kWorkDirectoryOverlap:
                return GeometryWorkStatus::DirectoryOverlap;
            case SceneAbi::kWorkPositionRange:
                return GeometryWorkStatus::PositionRange;
            case SceneAbi::kWorkSectionRange:
                return GeometryWorkStatus::SectionRange;
            case SceneAbi::kWorkInvalidInstance:
                return GeometryWorkStatus::InvalidInstance;
            case SceneAbi::kWorkInvalidGeometry:
                return GeometryWorkStatus::InvalidGeometry;
            case SceneAbi::kWorkBlockRange:
                return GeometryWorkStatus::BlockRange;
            case SceneAbi::kWorkInvalidMaterial:
                return GeometryWorkStatus::InvalidMaterial;
            case SceneAbi::kWorkIndexRange:
                return GeometryWorkStatus::IndexRange;
            case SceneAbi::kWorkNonFinitePosition:
                return GeometryWorkStatus::NonFinitePosition;
            default:
                return GeometryWorkStatus::Unknown;
            }
        }

        std::optional<GeometryWorkError>
        ValidateConsumption(std::span<const GeometryWorkCheck> checks,
                            const GeometryWorkStatistics& stats)
        {
            const auto prefix = checks.first(stats.effectiveCount);
            const auto invalid = [](const auto& check)
            { return check.status != GeometryWorkStatus::Success; };
            const auto failures = static_cast<uint32_t>(std::ranges::count_if(prefix, invalid));
            if (failures != stats.invalidWorkItems)
            {
                return GeometryWorkError{"diagnostics", "invalidWorkItems", stats.invalidWorkItems,
                                         failures};
            }
            if (failures)
            {
                const auto first = std::ranges::find_if(prefix, invalid);
                return GeometryWorkError{"checks", "status", static_cast<uint32_t>(first->status),
                                         SceneAbi::kWorkSuccess,
                                         static_cast<uint32_t>(first - prefix.begin())};
            }
            if (stats.invalidInputs)
            {
                return GeometryWorkError{"counts", "invalidInputs", stats.invalidInputs, 0};
            }
            return {};
        }

        glm::vec4 DecodePosition(const shader::SharedVector<float, 4>& position)
        {
            const auto& c = position.components;
            return {c[0], c[1], c[2], c[3]};
        }

    }

    std::optional<GeometryWorkError> DecodeStatistics(const GeometryWorkPlan& plan,
                                                      const SceneAbi::WorkDiagnostics& diagnostics,
                                                      const SceneAbi::WorkCounts& counts,
                                                      const SceneAbi::WorkBucket& bucket,
                                                      GeometryWorkStatistics& result)
    {
        const auto invalid = [](std::string_view resource, std::string_view field, uint64_t actual,
                                uint64_t expected)
        { return GeometryWorkError{resource, field, actual, expected}; };
        if (counts.testedInstances > plan.instances)
        {
            return invalid("counts", "testedInstances", counts.testedInstances, plan.instances);
        }
        if (counts.invalidInputs > plan.instances - counts.testedInstances)
        {
            return invalid("counts", "invalidInputs", counts.invalidInputs,
                           plan.instances - counts.testedInstances);
        }
        if (plan.layout == WorkLayout::Statistics && counts.invalidInputs)
        {
            return invalid("counts", "invalidInputs", counts.invalidInputs, 0);
        }
        if (counts.passedInstances > counts.testedInstances ||
            (!plan.request.frustumCulling && counts.passedInstances != counts.testedInstances))
        {
            return invalid("counts", "passedInstances", counts.passedInstances,
                           counts.testedInstances);
        }
        const auto maxFallbacks = plan.request.frustumCulling ? counts.passedInstances : 0u;
        if (diagnostics.numericFallbacks > maxFallbacks)
        {
            return invalid("diagnostics", "numericFallbacks", diagnostics.numericFallbacks,
                           maxFallbacks);
        }
        if (!plan.ConsumesCompact() && diagnostics.invalidWorkItems)
        {
            return invalid("diagnostics", "invalidWorkItems", diagnostics.invalidWorkItems, 0);
        }
        const auto requested = counts.requestedCount;
        if (requested > plan.maps)
        {
            return invalid("counts", "requestedCount", requested, plan.maps);
        }
        if (requested < counts.passedInstances || (!counts.passedInstances && requested))
        {
            return invalid("counts", "requestedCount", requested, counts.passedInstances);
        }
        if (bucket.requestedCount != requested)
        {
            return invalid("bucket", "requestedCount", bucket.requestedCount, requested);
        }
        const auto effective = std::min(requested, plan.capacity);
        const auto dropped = requested - effective;
        const uint32_t overflow = dropped != 0;
        if (bucket.effectiveCount != effective)
        {
            return invalid("bucket", "effectiveCount", bucket.effectiveCount, effective);
        }
        if (bucket.droppedCount != dropped)
        {
            return invalid("bucket", "droppedCount", bucket.droppedCount, dropped);
        }
        if (bucket.overflow != overflow)
        {
            return invalid("bucket", "overflow", bucket.overflow, overflow);
        }
        if (diagnostics.invalidWorkItems > effective)
        {
            return invalid("diagnostics", "invalidWorkItems", diagnostics.invalidWorkItems,
                           effective);
        }
        result.testedInstances = counts.testedInstances;
        result.passedInstances = counts.passedInstances;
        result.requestedCount = requested;
        result.invalidInputs = counts.invalidInputs;
        result.effectiveCount = bucket.effectiveCount;
        result.droppedCount = bucket.droppedCount;
        result.overflow = bucket.overflow;
        result.numericFallbacks = diagnostics.numericFallbacks;
        result.invalidWorkItems = diagnostics.invalidWorkItems;
        return {};
    }

    std::optional<GeometryWorkError> DecodeChecks(std::span<const std::byte> bytes,
                                                  GeometryWorkDetails& data)
    {
        const auto& stats = data.statistics;
        auto& checks = data.checks;
        if (bytes.size() != checks.size() * sizeof(SceneAbi::WorkCheck))
        {
            return GeometryWorkError{"checks", "mappedBytes", bytes.size(),
                                     checks.size() * sizeof(SceneAbi::WorkCheck)};
        }
        if (data.list.size() != checks.size())
        {
            return GeometryWorkError{"checks", "entries", checks.size(), data.list.size()};
        }
        if (stats.effectiveCount > checks.size())
        {
            return GeometryWorkError{"checks", "effectiveCount", stats.effectiveCount,
                                     checks.size()};
        }
        // Read directly into the preallocated semantic result. A mapped byte span need
        // not satisfy the alignment of the shader record. Keep all items on rejection.
        std::optional<GeometryWorkError> mismatch;
        for (uint32_t i = 0; i < checks.size(); ++i)
        {
            SceneAbi::WorkCheck record;
            std::memcpy(&record, bytes.data() + i * sizeof(record), sizeof(record));
            checks[i] = {record.instanceSlot,
                         record.instanceGeneration,
                         record.sectionIndex,
                         record.mapSlot,
                         record.geometrySlot,
                         record.geometryGeneration,
                         record.materialSlot,
                         record.materialGeneration,
                         record.firstTriangle,
                         record.triangleCount,
                         record.index0,
                         record.index1,
                         record.index2,
                         DecodeWorkStatus(record.status),
                         DecodePosition(record.localPosition),
                         DecodePosition(record.worldPosition)};
            if (mismatch)
            {
                continue;
            }
            if (checks[i].status == GeometryWorkStatus::Unknown)
            {
                mismatch = GeometryWorkError{"checks", "unknownStatus", record.status,
                                             SceneAbi::kWorkSuccess, i};
                continue;
            }
            if (i >= stats.effectiveCount)
            {
                constexpr SceneAbi::WorkCheck empty{};
                if (std::memcmp(&record, &empty, sizeof(record)))
                {
                    mismatch = GeometryWorkError{"checks", "unwrittenTail", 1, 0, i};
                }
                continue;
            }
            const auto& item = data.list[i];
            const auto match = [&](std::string_view field, uint32_t actual, uint32_t expected)
            {
                if (!mismatch && actual != expected)
                {
                    mismatch = GeometryWorkError{"checks", field, actual, expected, i};
                }
            };
            match("instanceSlot", record.instanceSlot, item.instanceSlot);
            match("instanceGeneration", record.instanceGeneration, item.instanceGeneration);
            match("sectionIndex", record.sectionIndex, item.sectionIndex);
            match("geometryGeneration", record.geometryGeneration, item.geometryGeneration);
            match("padding0", record.padding0, 0);
            match("padding1", record.padding1, 0);
        }
        if (mismatch)
        {
            return mismatch;
        }
        return ValidateConsumption(std::span{checks}, stats);
    }

}
