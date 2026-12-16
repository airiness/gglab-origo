#include <origo/render/test/FrustumReference.h>

#include <origo/core/Require.h>

#include "shaders/FixedWorkLayout.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>

namespace origo::render::test
{
    FrustumPlanes EvaluateCorners(const FrustumInstance& instance, const glm::mat4& worldToClip)
    {
        const glm::dmat4 w(instance.objectToWorld);
        const glm::dmat4 v(worldToClip);
        FrustumPlanes planes{};
        planes.maximum.fill(-std::numeric_limits<double>::infinity());
        for (unsigned mask = 0; mask < 8; ++mask)
        {
            glm::dvec4 point(1);
            for (int axis = 0; axis < 3; ++axis)
            {
                point[axis] = ((mask >> axis) & 1 ? instance.boundsMax : instance.boundsMin)[axis];
            }
            const auto world = w * point;
            const auto c = v * world;
            const std::array distances{c.w + c.x, c.w - c.x, c.w + c.y, c.w - c.y, c.w - c.z};
            for (size_t i = 0; i < distances.size(); ++i)
            {
                planes.maximum[i] = std::max(planes.maximum[i], distances[i]);
            }
        }

        // Sum the magnitudes of individual V_ij W_jk X_k terms, before any cancellation.
        std::array<double, 4> scale{};
        for (int k = 0; k < 4; ++k)
        {
            const double magnitude =
                k == 3 ? 1.0
                       : std::max(std::abs(instance.boundsMin[k]), std::abs(instance.boundsMax[k]));
            for (int j = 0; j < 4; ++j)
            {
                for (int i = 0; i < 4; ++i)
                {
                    scale[i] += std::abs(v[j][i] * w[k][j]) * magnitude;
                }
            }
        }
        for (size_t i = 0; i < planes.margin.size(); ++i)
        {
            planes.margin[i] = 32 * 0x1p-24 * (scale[3] + scale[i / 2]);
        }
        return planes;
    }

    namespace
    {
        using core::Require;

        std::string Describe(const ObservedWork& result, const FrustumInstance& instance,
                             const FrustumPlanes& planes, uint32_t seed, bool fallback, bool kept)
        {
            const auto& receipt = result.publication;
            std::ostringstream out;
            out << std::setprecision(17) << "seed=" << seed << " scene=" << receipt.sceneId
                << " revision=" << receipt.revision << " sequence=" << receipt.sequence
                << " point=" << receipt.point.GetValue() << " slot=" << instance.first.instanceSlot
                << " fallback=" << fallback << " kept=" << kept << " W,V (column-major):";
            for (const auto& matrix : {instance.objectToWorld, result.worldToClip})
            {
                for (float value : math::ToColumnMajorArray(matrix))
                {
                    out << ' ' << value;
                }
                out << ';';
            }
            out << " AABB=";
            for (auto end : {instance.boundsMin, instance.boundsMax})
            {
                out << " (" << end.x << ',' << end.y << ',' << end.z << ')';
            }
            out << " maxima/margins=";
            for (size_t i = 0; i < planes.maximum.size(); ++i)
            {
                out << ' ' << planes.maximum[i] << '/' << planes.margin[i];
            }
            return out.str();
        }

        FrustumReport Compare(const FrustumInputs& inputs, const ObservedWork& result,
                              std::span<const uint32_t> fallbacks, uint32_t seed, bool replay,
                              bool cull = true, std::span<const GeometryWorkItem> previous = {},
                              std::optional<uint32_t> invalidSlot = {}, size_t invalidWorkItems = 0)
        {
            const auto& actual = result.fixed;
            Require(result.publication.sceneId == inputs.sceneId &&
                        result.publication.revision == inputs.revision &&
                        actual.size() == inputs.maps,
                    "Wrong scene snapshot or fixed work capacity");
            FrustumReport report;
            std::vector<bool> occupied(inputs.maps);
            std::vector<GeometryWorkItem> expected;
            std::vector<uint32_t> ambiguous;
            std::vector<bool> visible(inputs.slots);
            if (result.compact)
            {
                const auto& compact = *result.compact;
                Require(compact.effectiveCount <= compact.list.size(), "Invalid prefix length");
                for (const auto& item : std::span{compact.list}.first(compact.effectiveCount))
                {
                    if (item.instanceSlot < inputs.slots && item.instanceGeneration)
                    {
                        visible[item.instanceSlot] = true;
                    }
                }
            }
            for (const auto& instance : inputs.instances)
            {
                const auto planes = EvaluateCorners(instance, result.worldToClip);
                const auto slot = instance.first.instanceSlot;
                const bool fallback = std::ranges::find(fallbacks, slot) != fallbacks.end();
                const bool kept = actual.at(instance.base) != GeometryWorkItem{};
                bool outside = false;
                bool clear = false;
                for (size_t i = 0; i < planes.maximum.size(); ++i)
                {
                    outside |= cull && planes.maximum[i] < 0;
                    clear |= cull && planes.maximum[i] < -2 * planes.margin[i];
                }
                const auto describe = [&]
                { return Describe(result, instance, planes, seed, fallback, kept); };
                if (replay && kept != fallback)
                {
                    throw std::runtime_error("Fallback mismatch: " + describe());
                }
                if (!replay && !kept && (!outside || fallback))
                {
                    throw std::runtime_error("False cull: " + describe());
                }
                if (!replay && kept && clear && !fallback)
                {
                    throw std::runtime_error("Missed rejection: " + describe());
                }
                for (uint32_t i = 0; i < instance.sections; ++i)
                {
                    const auto index = instance.base + i;
                    Require(!occupied.at(index), "Overlapping reference intervals");
                    occupied[index] = true;
                    const auto item =
                        kept ? GeometryWorkItem{slot, i, instance.first.instanceGeneration,
                                                instance.first.geometryGeneration}
                             : GeometryWorkItem{};
                    if (actual[index] != item)
                    {
                        const auto& got = actual[index];
                        throw std::runtime_error(std::format(
                            "Map {} expected ({},{},{},{}), got ({},{},{},{}): {}", index,
                            item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                            item.geometryGeneration, got.instanceSlot, got.sectionIndex,
                            got.instanceGeneration, got.geometryGeneration, describe()));
                    }
                }
                if (kept)
                {
                    report.retained.push_back(slot);
                }
                else
                {
                    ++report.rejected;
                }
                const bool uncertain = outside && !clear && !fallback;
                if (result.compact)
                {
                    const auto& compact = *result.compact;
                    const bool recorded = !result.reservations.empty();
                    bool selected = fallback || !outside;
                    if (uncertain)
                    {
                        const bool unknown = !recorded && compact.overflow && !visible.at(slot);
                        if (unknown)
                        {
                            ambiguous.push_back(instance.sections);
                        }
                        selected = recorded ? result.reservations.at(slot).decision ==
                                                  SceneTestAbi::kWorkPassed
                                            : visible.at(slot);
                        std::cout << "Boundary choices: fixed=" << kept << " compact="
                                  << (unknown    ? "unknown"
                                      : selected ? "1"
                                                 : "0")
                                  << ' ' << describe() << '\n';
                    }
                    selected &= slot != invalidSlot;
                    if (selected)
                    {
                        for (uint32_t section = 0; section < instance.sections; ++section)
                        {
                            auto item = instance.first;
                            item.sectionIndex = section;
                            expected.push_back(item);
                        }
                    }
                }
                if (!replay && uncertain)
                {
                    ++report.uncertain;
                    if (!result.compact)
                    {
                        std::cout << "Boundary: " << describe() << '\n';
                    }
                }
                if (kept && outside)
                {
                    ++report.extraInstances;
                    report.extraSections += instance.sections;
                }
            }
            for (size_t i = 0; i < actual.size(); ++i)
            {
                Require(occupied[i] || actual[i] == GeometryWorkItem{},
                        "Unexpected work in a hole");
            }
            if (result.compact)
            {
                const size_t invalid = invalidSlot ? 1 : 0;
                CheckCompactWork(result, expected, inputs.instances.size() - invalid,
                                 fallbacks.size(), !report.uncertain && !invalid, previous, invalid,
                                 ambiguous, invalidWorkItems);
                if (!result.reservations.empty())
                {
                    CheckReservations(inputs, result, expected, fallbacks, invalidSlot);
                }
            }
            return report;
        }
    }

    void CheckAllResult(const FrustumInputs& inputs, const ObservedWork& result,
                        std::span<const GeometryWorkItem> previous,
                        std::optional<uint32_t> invalidSlot)
    {
        Compare(inputs, result, {}, 0, false, false, previous, invalidSlot);
    }

    void CheckFallbacks(const FrustumInputs& inputs, const ObservedWork& replay,
                        std::span<const uint32_t> expectedSlots, uint32_t seed)
    {
        const auto report = Compare(inputs, replay, expectedSlots, seed, true);
        core::Require(std::ranges::equal(report.retained, expectedSlots),
                      "Missing fallback instance");
        std::cout << "Fallback replay: sequence=" << replay.publication.sequence
                  << " instances=" << report.retained.size() << '\n';
    }

    FrustumReport CheckFrustumResult(const FrustumInputs& inputs, const ObservedWork& result,
                                     std::span<const uint32_t> fallbackSlots, uint32_t seed,
                                     size_t invalidWorkItems)
    {
        auto report =
            Compare(inputs, result, fallbackSlots, seed, false, true, {}, {}, invalidWorkItems);
        std::cout << "Frustum: seed=" << seed << " sequence=" << result.publication.sequence
                  << " extent=" << result.view.extent.width << 'x' << result.view.extent.height
                  << " kept=" << report.retained.size() << " rejected=" << report.rejected
                  << " uncertain=" << report.uncertain
                  << " falseCulls=0 extraInstances=" << report.extraInstances
                  << " extraSections=" << report.extraSections
                  << " fallbacks=" << fallbackSlots.size() << '\n';
        return report;
    }
}
