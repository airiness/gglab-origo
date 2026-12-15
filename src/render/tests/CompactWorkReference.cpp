#include <origo/render/test/FrustumReference.h>

#include <origo/core/Require.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <iostream>
#include <set>
#include <tuple>
#include <unordered_map>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        using Items = std::span<const GeometryWorkItem>;

        auto Key(const GeometryWorkItem& item)
        {
            return std::tuple{item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                              item.geometryGeneration};
        }

        void CheckMembers(Items expected, Items actual)
        {
            std::vector<GeometryWorkItem> left(expected.begin(), expected.end());
            std::vector<GeometryWorkItem> right(actual.begin(), actual.end());
            std::ranges::sort(left, {}, Key);
            std::ranges::sort(right, {}, Key);
            Require(left == right, "Work item multisets differ");
        }
    }

    void CheckCompactPrefix(Items expected, Items list)
    {
        Require(list.size() <= expected.size(), "Prefix exceeds reference demand");
        std::unordered_map<uint32_t, Items> remaining;
        for (size_t first = 0; first < expected.size();)
        {
            const auto slot = expected[first].instanceSlot;
            auto end = first + 1;
            while (end < expected.size() && expected[end].instanceSlot == slot)
            {
                ++end;
            }
            Require(remaining.emplace(slot, expected.subspan(first, end - first)).second,
                    "Repeated CPU reference block");
            first = end;
        }

        // Do not reorder either list before testing contiguity and local order.
        for (size_t index = 0; index < list.size();)
        {
            const auto slot = list[index].instanceSlot;
            const auto it = remaining.find(slot);
            if (it == remaining.end())
            {
                throw std::runtime_error(
                    std::format("Unexpected or repeated slot {} at compact[{}]", slot, index));
            }
            const auto block = it->second;
            const auto length = std::min(block.size(), list.size() - index);
            for (size_t section = 0; section < length; ++section, ++index)
            {
                const auto& item = list[index];
                if (item != block[section] || !item.instanceGeneration ||
                    !item.geometryGeneration || item.sectionIndex != section)
                {
                    throw std::runtime_error(std::format(
                        "compact[{}] expected ({},{},{},{}), got ({},{},{},{})", index, slot,
                        section, block[section].instanceGeneration,
                        block[section].geometryGeneration, item.instanceSlot, item.sectionIndex,
                        item.instanceGeneration, item.geometryGeneration));
                }
            }
            remaining.erase(it);
        }
        if (list.size() == expected.size())
        {
            Require(remaining.empty(), "Missing instance block");
            CheckMembers(expected, list);
        }
    }

    void CheckCompactBlocks(Items expected, Items list)
    {
        Require(expected.size() <= list.size(), "Missing compact work");
        CheckCompactPrefix(expected, list.first(expected.size()));
        Require(std::ranges::all_of(list.subspan(expected.size()),
                                    [](const auto& item) { return item == GeometryWorkItem{}; }),
                "Nonzero compact tail");
    }

    void CheckCompactWork(const ObservedWork& result, Items expected, size_t tested,
                          size_t fallbacks, bool exact, Items previous, size_t invalid,
                          std::span<const uint32_t> ambiguous, size_t invalidWorkItems)
    {
        const auto& fixed = result.fixed;
        const auto& compact = result.compact.value();
        const auto& receipt = result.publication;
        const size_t passed = std::ranges::count(expected, 0u, &GeometryWorkItem::sectionIndex);
        const size_t requested = compact.requestedCount;
        const auto effective = std::min(requested, compact.list.size());
        Require(compact.list.size() <= fixed.size() && requested <= fixed.size() &&
                    compact.observedSequence == receipt.sequence &&
                    compact.testedInstances == tested && compact.numericFallbacks == fallbacks &&
                    compact.invalidInputs == invalid &&
                    compact.invalidWorkItems == invalidWorkItems &&
                    compact.effectiveCount == effective &&
                    compact.droppedCount == requested - effective &&
                    compact.overflow == (requested != effective ? 1u : 0u),
                "Compact counts or identity disagree with the frozen reference");
        // An absent boundary instance may have reserved an entirely truncated block.
        // Check feasibility without assigning such a block to any particular slot.
        if (ambiguous.empty())
        {
            Require(compact.passedInstances == passed && requested == expected.size(),
                    "Unexpected pass count or demand");
        }
        else
        {
            std::set<std::pair<size_t, size_t>> possible{{passed, expected.size()}};
            for (auto sections : ambiguous)
            {
                const auto prior = possible;
                for (auto [count, total] : prior)
                {
                    possible.emplace(count + 1, total + sections);
                }
            }
            Require(possible.contains({compact.passedInstances, requested}),
                    "No legal boundary selection explains the counts");
        }
        const Items list = compact.list;
        const auto prefix = list.first(effective);
        CheckCompactPrefix(expected, prefix);
        const auto tail = list.subspan(effective);
        if (previous.empty())
        {
            Require(std::ranges::all_of(tail, [](auto item) { return item == GeometryWorkItem{}; }),
                    "Nonzero compact tail");
        }
        else
        {
            Require(
                previous.size() == list.size() &&
                    (tail.empty() || !std::memcmp(tail.data(), previous.subspan(effective).data(),
                                                  tail.size_bytes())),
                "Retained tail changed");
        }
        if (exact)
        {
            std::vector<GeometryWorkItem> members;
            for (const auto& item : fixed)
            {
                if (item != GeometryWorkItem{})
                {
                    members.push_back(item);
                }
            }
            CheckMembers(members, expected);
            if (!compact.overflow)
            {
                CheckMembers(members, prefix);
            }
        }
        std::cout << std::format(
            "Append scene={} revision={} sequence={} point={} observed={} tested/passed={}/{} "
            "requested/effective/dropped={}/{}/{} overflow={} invalid={}/{} fallbacks={} tail={} "
            "raw:",
            receipt.sceneId, receipt.revision, receipt.sequence, receipt.point.GetValue(),
            compact.observedSequence, compact.testedInstances, compact.passedInstances,
            compact.requestedCount, compact.effectiveCount, compact.droppedCount, compact.overflow,
            compact.invalidInputs, compact.invalidWorkItems, compact.numericFallbacks, tail.size());
        for (const auto& item : prefix)
        {
            std::cout << ' ' << item.instanceSlot << ':' << item.sectionIndex << ':'
                      << item.instanceGeneration << ':' << item.geometryGeneration;
        }
        std::cout << '\n';
    }
}
