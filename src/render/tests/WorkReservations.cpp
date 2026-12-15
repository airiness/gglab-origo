#include <origo/render/test/FrustumReference.h>

#include "shaders/FixedWorkLayout.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <format>
#include <iostream>

namespace origo::render::test
{
    void CheckReservations(const FrustumInputs& inputs, const ObservedWork& result,
                           std::span<const GeometryWorkItem> expected,
                           std::span<const uint32_t> fallbacks, std::optional<uint32_t> invalidSlot)
    {
        using core::Require;
        const auto& compact = result.compact.value();
        const auto& records = result.reservations;
        Require(records.size() == inputs.slots && compact.effectiveCount <= compact.list.size(),
                "Incomplete reservation observation");
        std::vector<uint32_t> decisions(inputs.slots, SceneTestAbi::kWorkEmpty);
        std::vector<const FrustumInstance*> instances(inputs.slots);
        for (const auto slot : inputs.disabled)
        {
            decisions.at(slot) = SceneTestAbi::kWorkDisabled;
        }
        for (const auto& instance : inputs.instances)
        {
            const auto slot = instance.first.instanceSlot;
            instances.at(slot) = &instance;
            decisions.at(slot) =
                slot == invalidSlot ? SceneTestAbi::kWorkInvalid : SceneTestAbi::kWorkCulled;
        }
        for (const auto& item : expected)
        {
            decisions.at(item.instanceSlot) = SceneTestAbi::kWorkPassed;
        }
        for (const auto slot : fallbacks)
        {
            decisions.at(slot) = SceneTestAbi::kWorkFallback;
        }

        // Identify every misplaced decision, including blocks beyond the visible prefix.
        std::string mismatches;
        std::cout << "Reservations sequence=" << result.publication.sequence
                  << " slot:decision:base:requested:written";
        for (uint32_t slot = 0; slot < inputs.slots; ++slot)
        {
            const auto& r = records[slot];
            std::cout << ' ' << slot << ':' << r.decision << ':' << r.reservationBase << ':'
                      << r.requestedSections << ':' << r.writtenSections;
            if (r.decision != decisions[slot])
            {
                mismatches +=
                    std::format(" slot {} expected {} got {}", slot, decisions[slot], r.decision);
            }
        }
        std::cout << '\n';
        if (!mismatches.empty())
        {
            throw std::runtime_error("Reservation decision mismatch:" + mismatches);
        }

        uint64_t requested = 0;
        uint64_t written = 0;
        uint32_t invalid = 0;
        uint32_t tested = 0;
        uint32_t fallbackCount = 0;
        std::vector<uint32_t> order;
        for (uint32_t slot = 0; slot < inputs.slots; ++slot)
        {
            const auto& r = records[slot];
            const bool pass = r.decision == SceneTestAbi::kWorkPassed ||
                              r.decision == SceneTestAbi::kWorkFallback;
            tested += pass || r.decision == SceneTestAbi::kWorkCulled;
            invalid += r.decision == SceneTestAbi::kWorkInvalid;
            fallbackCount += r.decision == SceneTestAbi::kWorkFallback;
            if (!pass)
            {
                Require(!r.requestedSections && !r.writtenSections, "Skipped slot reserved work");
                continue;
            }
            Require(instances[slot] && r.requestedSections == instances[slot]->sections,
                    "Reservation size differs from frozen geometry");
            order.push_back(slot);
            requested += r.requestedSections;
            written += r.writtenSections;
        }
        Require(tested == compact.testedInstances && order.size() == compact.passedInstances &&
                    invalid == compact.invalidInputs && fallbackCount == compact.numericFallbacks &&
                    requested == compact.requestedCount && written == compact.effectiveCount,
                "Reservation totals disagree with Append");
        std::ranges::sort(order, {}, [&](auto slot) { return records[slot].reservationBase; });
        uint64_t cursor = 0;
        const uint64_t capacity = compact.list.size();
        for (const auto slot : order)
        {
            const auto& r = records[slot];
            Require(r.reservationBase == cursor, "Reservation gap or overlap");
            const auto end = cursor + r.requestedSections;
            const auto length = std::min(capacity, end) - std::min(capacity, cursor);
            Require(length == r.writtenSections, "Wrong reservation intersection");
            auto item = instances[slot]->first;
            for (uint32_t section = 0; section < length; ++section)
            {
                item.sectionIndex = section;
                Require(compact.list.at(cursor + section) == item,
                        "Reservation and raw list disagree");
            }
            cursor = end;
        }
        Require(cursor == requested, "Reservations did not cover the full demand");
    }
}
