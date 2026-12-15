#include "ConsumptionReference.h"

#include "ScenePublication.h"

#include <origo/core/Require.h>

#include <bit>
#include <cmath>
#include <format>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace origo::render::test
{
    uint32_t ExpectedStatus(ConsumptionFault fault)
    {
        switch (fault)
        {
        case ConsumptionFault::None:
        case ConsumptionFault::ExtraLoad:
        case ConsumptionFault::DuplicateLoad:
            return SceneAbi::kWorkSuccess;
        case ConsumptionFault::DirectoryGeneration:
            return SceneAbi::kWorkDirectoryGeneration;
        case ConsumptionFault::InvalidAddress:
            return SceneAbi::kWorkInvalidAddress;
        case ConsumptionFault::DirectoryOverlap:
            return SceneAbi::kWorkDirectoryOverlap;
        case ConsumptionFault::PositionRange:
            return SceneAbi::kWorkPositionRange;
        case ConsumptionFault::SectionRange:
            return SceneAbi::kWorkSectionRange;
        }
        throw std::logic_error("Unknown consumption fault");
    }

    namespace
    {
        using core::Require;

        bool Uncertain(const FrustumInstance& instance, const glm::mat4& worldToClip)
        {
            const auto planes = EvaluateCorners(instance, worldToClip);
            bool outside = false;
            for (size_t i = 0; i < planes.maximum.size(); ++i)
            {
                if (planes.maximum[i] < -2 * planes.margin[i])
                {
                    return false;
                }
                outside |= planes.maximum[i] < 0;
            }
            return outside;
        }

        struct Difference : std::runtime_error
        {
            Difference(uint64_t sequence, size_t position, std::string_view name,
                       const std::string& detail)
                : std::runtime_error(std::format("Sequence {} check[{}].{}: {}", sequence, position,
                                                 name, detail)),
                  index(position), field(name)
            {
            }

            size_t index;
            std::string_view field;
        };

        void CheckPositions(uint64_t sequence, size_t index, const GeometryWorkCheck& sample,
                            const glm::mat4& objectToWorld, const glm::vec4& local, bool success)
        {
            for (int row = 0; row < 4; ++row)
            {
                const auto actual = std::bit_cast<uint32_t>(sample.localPosition[row]);
                const auto expected = std::bit_cast<uint32_t>(local[row]);
                if (actual != expected || !std::isfinite(sample.localPosition[row]))
                {
                    throw Difference(sequence, index, "localPosition",
                                     std::format("row {} expected {:#010x}, got {:#010x}", row,
                                                 expected, actual));
                }
                const float world = sample.worldPosition[row];
                if (!success)
                {
                    if (const auto bits = std::bit_cast<uint32_t>(world))
                    {
                        throw Difference(
                            sequence, index, "worldPosition",
                            std::format("row {} expected zero, got {:#010x}", row, bits));
                    }
                    continue;
                }

                double value = 0;
                double scale = 0;
                for (int column = 0; column < 4; ++column)
                {
                    const double term = double(objectToWorld[column][row]) * local[column];
                    value += term;
                    scale += std::abs(term);
                }
                // Four FP32 products and three adds (or fewer roundings with FMA):
                // gamma(7) < 8u, u = 2^-24. Bound cancellation by the sum of magnitudes.
                // Allow a flushed subnormal result at each of the seven operations.
                const double tolerance =
                    8 * 0x1p-24 * scale + 7 * std::numeric_limits<float>::min();
                if (!std::isfinite(world) || !std::isfinite(value) ||
                    std::abs(world - value) > tolerance)
                {
                    throw Difference(sequence, index, "worldPosition",
                                     std::format("row {} expected {} +/- {}, got {}", row, value,
                                                 tolerance, world));
                }
            }
        }

        void CheckSamples(const ConsumptionInputs& inputs, const ObservedWork& result,
                          uint32_t expectedStatus, std::optional<GeometryWorkItem> target)
        {
            const auto& compact = result.compact.value();
            Require(result.checks.size() == compact.list.size() &&
                        compact.effectiveCount <= compact.list.size(),
                    "Inconsistent consumption array lengths");
            const auto prefix = std::span{compact.list}.first(compact.effectiveCount);
            // Check every block against enabled CPU inputs before using any GPU-provided key.
            // Selection and reservations are checked separately by the scene-specific reference.
            CheckCompactPrefix(inputs.enabled, prefix);
            const uint64_t sequence = result.publication.sequence;
            bool matched = false;
            for (size_t i = 0; i < prefix.size(); ++i)
            {
                const auto& item = prefix[i];
                const bool selected = !target || item == *target;
                matched |= selected;
                const auto status = selected ? expectedStatus : SceneAbi::kWorkSuccess;
                const bool success = status == SceneAbi::kWorkSuccess;
                const bool loadedIndices = success || status == SceneAbi::kWorkPositionRange;
                const auto& sample = result.checks[i];
                const auto check = [&](std::string_view field, uint32_t expected, uint32_t actual)
                {
                    if (actual != expected)
                    {
                        throw Difference(sequence, i, field,
                                         std::format("expected {}, got {}", expected, actual));
                    }
                };
                check("instanceSlot", item.instanceSlot, sample.instanceSlot);
                check("instanceGeneration", item.instanceGeneration, sample.instanceGeneration);
                check("sectionIndex", item.sectionIndex, sample.sectionIndex);
                check("geometryGeneration", item.geometryGeneration, sample.geometryGeneration);
                check("status", status, static_cast<uint32_t>(sample.status));

                const auto& instance = inputs.instances[item.instanceSlot];
                const auto& section = inputs.sections[instance.firstSection + item.sectionIndex];
                const auto mapSlot = instance.frustum.base + item.sectionIndex;
                const auto& fixed = result.fixed.at(mapSlot);
                if (fixed != item && !(inputs.cull && fixed == GeometryWorkItem{} &&
                                       Uncertain(instance.frustum, result.worldToClip)))
                {
                    throw Difference(
                        sequence, i, "fixed",
                        std::format("map {} expected ({},{},{},{}), got ({},{},{},{})", mapSlot,
                                    item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                                    item.geometryGeneration, fixed.instanceSlot, fixed.sectionIndex,
                                    fixed.instanceGeneration, fixed.geometryGeneration));
                }
                check("geometrySlot", instance.geometrySlot, sample.geometrySlot);
                // Directory and section errors must stop before any dependent reads. A failed
                // position load still has the complete material, section and first triangle.
                check("mapSlot", loadedIndices ? mapSlot : 0, sample.mapSlot);
                check("materialSlot", loadedIndices ? section.material.GetSlot() : 0,
                      sample.materialSlot);
                check("materialGeneration", loadedIndices ? section.material.GetGeneration() : 0,
                      sample.materialGeneration);
                check("firstTriangle", loadedIndices ? section.firstTriangle : 0,
                      sample.firstTriangle);
                check("triangleCount", loadedIndices ? section.triangleCount : 0,
                      sample.triangleCount);
                const auto& data = *instance.data;
                const size_t first = size_t{section.firstTriangle} * 3;
                const uint32_t index0 = loadedIndices ? data.triangleIndices[first] : 0;
                check("index0", index0, sample.index0);
                check("index1", loadedIndices ? data.triangleIndices[first + 1] : 0, sample.index1);
                check("index2", loadedIndices ? data.triangleIndices[first + 2] : 0, sample.index2);
                const auto local = success ? glm::vec4(data.positions[index0], 1) : glm::vec4(0);
                CheckPositions(sequence, i, sample, instance.frustum.objectToWorld, local, success);
            }
            Require(!target || matched, "Expected fault target missing from the effective prefix");
        }

        glm::vec4 Position(const shader::SharedVector<float, 4>& value)
        {
            const auto& c = value.components;
            return {c[0], c[1], c[2], c[3]};
        }
    }

    void CheckConsumption(const ConsumptionInputs& inputs, const ObservedWork& result,
                          ConsumptionFault fault, std::optional<GeometryWorkItem> target)
    {
        Require(result.publication.sceneId == inputs.sceneId &&
                    result.publication.revision == inputs.revision,
                "Wrong frozen scene for consumption");
        CheckSamples(inputs, result, ExpectedStatus(fault), target);
    }

    void CheckDetailedContents(const FrustumInputs& frozen, const ConsumptionInputs& geometry,
                               GeometryWorkResult result)
    {
        auto& data = std::get<GeometryWorkDetails>(result.value);
        Require(result.request.inspection == GeometryWorkInspection::Detailed &&
                    result.request.frustumCulling == geometry.cull &&
                    result.materialMapCapacity == frozen.maps &&
                    data.list.size() == result.capacity && data.checks.size() == result.capacity &&
                    data.statistics.observedSequence == result.publication.sequence,
                "Incomplete or mismatched public Detailed work");
        ObservedWork work{std::move(result.publication),
                          result.view,
                          result.worldToClip,
                          std::move(data.fixed),
                          ObservedWork::Compact{data.statistics, std::move(data.list)},
                          {},
                          std::move(data.checks)};
        if (geometry.cull)
        {
            const auto report = CheckFrustumResult(frozen, work);
            Require(!report.uncertain && report.retained.size() == frozen.instances.size(),
                    "Expected unambiguous visibility for the whole fixed scene");
        }
        else
        {
            CheckAllResult(frozen, work);
        }
        CheckConsumption(geometry, work);
    }

    void CheckConsumption(const ConsumptionInputs& inputs, ObservedWork& result,
                          std::span<const SceneAbi::WorkCheck> records, ConsumptionFault fault)
    {
        result.checks.reserve(records.size());
        for (const auto& record : records)
        {
            if (record.padding0 || record.padding1)
            {
                throw Difference(
                    result.publication.sequence, result.checks.size(), "padding",
                    std::format("expected 0/0, got {}/{}", record.padding0, record.padding1));
            }
            result.checks.push_back(
                {record.instanceSlot, record.instanceGeneration, record.sectionIndex,
                 record.mapSlot, record.geometrySlot, record.geometryGeneration,
                 record.materialSlot, record.materialGeneration, record.firstTriangle,
                 record.triangleCount, record.index0, record.index1, record.index2,
                 static_cast<GeometryWorkStatus>(record.status), Position(record.localPosition),
                 Position(record.worldPosition)});
        }
        CheckConsumption(inputs, result, fault);
    }

    void ExpectConsumptionDifference(const ConsumptionInputs& inputs, const ObservedWork& result,
                                     std::string_view field, size_t index)
    {
        try
        {
            CheckSamples(inputs, result, SceneAbi::kWorkSuccess, {});
        }
        catch (const Difference& difference)
        {
            std::cout << "Expected consumption difference: " << difference.what() << '\n';
            Require(difference.index == index && difference.field == field,
                    "Unexpected first consumption difference");
            return;
        }
        Require(false, "Mismatched consumption content accepted");
    }
}
