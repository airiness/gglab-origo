#include <origo/render/test/FrustumReference.h>

#include <origo/core/Require.h>

#include <algorithm>
#include <format>
#include <iostream>
#include <map>
#include <tuple>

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

    void CheckCompactBlocks(Items expected, Items list)
    {
        Require(expected.size() <= list.size(), "Missing compact work");
        std::map<uint32_t, Items> remaining;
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
        for (size_t index = 0; index < expected.size();)
        {
            const auto slot = list[index].instanceSlot;
            const auto it = remaining.find(slot);
            if (it == remaining.end())
            {
                throw std::runtime_error(
                    std::format("Unexpected or repeated slot {} at compact[{}]", slot, index));
            }
            const auto block = it->second;
            Require(block.size() <= expected.size() - index, "Incomplete compact block");
            for (size_t section = 0; section < block.size(); ++section, ++index)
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
        Require(remaining.empty(), "Missing instance block");
        Require(std::ranges::all_of(list.subspan(expected.size()),
                                    [](const auto& item) { return item == GeometryWorkItem{}; }),
                "Nonzero compact tail");
        CheckMembers(expected, list.first(expected.size()));
    }

    void CheckCompactWork(const GeometryWorkResult& result, Items expected, size_t tested,
                          size_t fallbacks, bool exact)
    {
        const auto& fixed = std::get<std::vector<GeometryWorkItem>>(result.fixed);
        const auto& compact = result.compact.value();
        const auto& receipt = result.publication;
        const auto passed = std::ranges::count(expected, 0u, &GeometryWorkItem::sectionIndex);
        Require(compact.list.size() == fixed.size() && expected.size() <= fixed.size() &&
                    compact.observedSequence == receipt.sequence &&
                    compact.testedInstances == tested && compact.passedInstances == passed &&
                    compact.numericFallbacks == fallbacks && !compact.invalidInputs &&
                    !compact.invalidWorkItems && compact.requestedCount == expected.size() &&
                    compact.effectiveCount == expected.size() && !compact.droppedCount &&
                    !compact.overflow,
                "Compact counts or identity disagree with the frozen reference");
        CheckCompactBlocks(expected, compact.list);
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
            CheckMembers(members, Items(compact.list).first(expected.size()));
        }
        std::cout << std::format(
            "Append scene={} revision={} sequence={} point={} observed={} tested/passed={}/{} "
            "requested/effective/dropped={}/{}/{} overflow={} invalid={}/{} fallbacks={} tail={} "
            "raw:",
            receipt.sceneId, receipt.revision, receipt.sequence, receipt.point.GetValue(),
            compact.observedSequence, compact.testedInstances, compact.passedInstances,
            compact.requestedCount, compact.effectiveCount, compact.droppedCount, compact.overflow,
            compact.invalidInputs, compact.invalidWorkItems, compact.numericFallbacks,
            compact.list.size() - expected.size());
        for (const auto& item : Items(compact.list).first(std::min<size_t>(expected.size(), 25)))
        {
            std::cout << ' ' << item.instanceSlot << ':' << item.sectionIndex << ':'
                      << item.instanceGeneration << ':' << item.geometryGeneration;
        }
        std::cout << (expected.size() > 25 ? " ...\n" : "\n");
    }
}
