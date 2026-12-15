#include "ConsumptionInspection.h"

#include "WorkEvidence.h"
#include "ConsumptionReference.h"
#include "shaders/FixedWorkLayout.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <iostream>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        using Load = SceneTestAbi::WorkLoad;
        static_assert(sizeof(Load) == 16);

        bool ExpectsFailure(ConsumptionFault fault)
        {
            return ExpectedStatus(fault) != SceneAbi::kWorkSuccess;
        }
    }

    uint32_t EncodeFault(ConsumptionFault fault)
    {
        switch (fault)
        {
        case ConsumptionFault::None:
            return SceneTestAbi::kFaultNone;
        case ConsumptionFault::DirectoryGeneration:
            return SceneTestAbi::kFaultDirectoryGeneration;
        case ConsumptionFault::InvalidAddress:
            return SceneTestAbi::kFaultInvalidAddress;
        case ConsumptionFault::DirectoryOverlap:
            return SceneTestAbi::kFaultDirectoryOverlap;
        case ConsumptionFault::PositionRange:
            return SceneTestAbi::kFaultPositionRange;
        case ConsumptionFault::SectionRange:
            return SceneTestAbi::kFaultSectionRange;
        case ConsumptionFault::ExtraLoad:
            return SceneTestAbi::kFaultExtraLoad;
        case ConsumptionFault::DuplicateLoad:
            return SceneTestAbi::kFaultDuplicateLoad;
        }
        throw std::logic_error("Unknown consumption fault");
    }

    GeometryWorkDetails DeliveredWork(const FixedWorkSubmission& request,
                                      GeometryWorkResult& result)
    {
        const auto& receipt = request.publication;
        const auto& inspection = request.inspection;
        auto* rejection = std::get_if<GeometryWorkFailure>(&result.value);
        const auto* failure = rejection ? &rejection->error : nullptr;
        const auto* error = failure ? std::get_if<GeometryWorkError>(&failure->cause) : nullptr;
        if (failure && !(error && error->resource == "checks" && error->field == "status" &&
                         failure->kind == SceneSessionErrorKind::InvalidWork &&
                         ExpectsFailure(request.options.fault)))
        {
            if (error)
            {
                throw std::runtime_error(std::format("Sequence {}: {}.{} is {} (expected {})",
                                                     receipt.sequence, error->resource,
                                                     error->field, error->actual, error->expected));
            }
            throw std::runtime_error("Work observation failed");
        }
        Require(bool(failure) == ExpectsFailure(request.options.fault),
                "Invalid consumer inputs were delivered as successful work");
        if (request.options.consume)
        {
            Require(inspection && inspection->IsReady() && request.inputs &&
                        (!rejection || rejection->evidence),
                    "Missing consumption evidence");
        }
        if (!failure)
        {
            return std::get<GeometryWorkDetails>(std::move(result.value));
        }
        const auto& evidence = inspection->Details();
        auto& failed = rejection->evidence.value();
        const auto& stats = failed.statistics;
        const auto prefix = std::span{evidence.checks}.first(stats.effectiveCount);
        const auto first = std::ranges::find_if(prefix, [](const auto& check)
                                                { return check.status != SceneAbi::kWorkSuccess; });
        Require(stats.effectiveCount && stats.invalidWorkItems == stats.effectiveCount &&
                    !stats.invalidInputs && first != prefix.end() && first == prefix.begin() &&
                    error->actual == first->status && error->expected == SceneAbi::kWorkSuccess,
                "Consumer failure did not retain the first rejected item and actual counts");
        std::cout << std::format(
            "Rejected consumption sequence={} point={} first={} status={} invalid={}/{} "
            "R/E/D={}/{}/{} fallbacks={} observed={}\n",
            receipt.sequence, receipt.point.GetValue(), first - prefix.begin(), error->actual,
            stats.invalidInputs, stats.invalidWorkItems, stats.requestedCount, stats.effectiveCount,
            stats.droppedCount, stats.numericFallbacks, stats.observedSequence);
        return std::move(failed);
    }

    void CheckLoadCounts(const ObservedWork& observation)
    {
        const auto& work = observation.compact.value();
        Require(observation.loads.size() == work.list.size(),
                "Missing physical list access records");
        for (size_t index = 0; index < observation.loads.size(); ++index)
        {
            const uint32_t expected = index < work.effectiveCount ? 1 : 0;
            if (observation.loads[index] != expected)
            {
                throw std::runtime_error(std::format("Sequence {} loads[{}] is {} (expected {})",
                                                     observation.publication.sequence, index,
                                                     observation.loads[index], expected));
            }
        }
    }

    void CheckConsumptionEvidence(const FixedWorkSubmission& request, ObservedWork& observation)
    {
        const auto& evidence = request.inspection->Details();
        const auto& work = observation.compact.value();
        const auto capacity = work.list.size();
        const auto effective = work.effectiveCount;
        const bool trace = request.options.traceLoads;
        const auto fault = request.options.fault;
        Require(evidence.checks.size() == capacity + (capacity && trace) &&
                    evidence.itemData.size() == (trace ? capacity * sizeof(Load) : 0),
                "Consumer readback length differs from the physical views");
        const SceneAbi::WorkCheck empty{};
        for (size_t index = effective; index < capacity; ++index)
        {
            Require(!std::memcmp(&evidence.checks[index], &empty, sizeof(empty)),
                    "Consumer wrote outside the effective prefix");
        }
        if (capacity && trace)
        {
            const SceneAbi::WorkCheck guard{.status = SceneTestAbi::kGuardSlot};
            Require(!std::memcmp(&evidence.checks.back(), &guard, sizeof(guard)),
                    "Consumer overwrote the check guard");
        }
        CheckConsumption(*request.inputs, observation, std::span{evidence.checks}.first(capacity),
                         fault);
        if (trace)
        {
            observation.loads.reserve(capacity);
            for (size_t index = 0; index < capacity; ++index)
            {
                Load record;
                std::memcpy(&record, evidence.itemData.data() + index * sizeof(Load), sizeof(Load));
                const auto item = record.count ? work.list[index] : GeometryWorkItem{};
                Require(record.instanceSlot == item.instanceSlot &&
                            record.sectionIndex == item.sectionIndex &&
                            record.instanceGeneration == item.instanceGeneration,
                        "Load trace payload differs from the actual list element");
                observation.loads.push_back(record.count);
            }
            // Negative cases verify the precise rejected index and count at the call site.
            if (fault != ConsumptionFault::ExtraLoad && fault != ConsumptionFault::DuplicateLoad)
            {
                CheckLoadCounts(observation);
            }
        }
        const auto& receipt = observation.publication;
        std::cout << std::format("Consumption scene={} revision={} sequence={} point={} C/E={}/{} "
                                 "fault={} checks={} loadBytes={} guard={} loads:",
                                 receipt.sceneId, receipt.revision, receipt.sequence,
                                 receipt.point.GetValue(), capacity, effective, EncodeFault(fault),
                                 capacity * sizeof(empty), evidence.itemData.size(),
                                 capacity && trace ? sizeof(empty) : 0);
        for (auto count : observation.loads)
        {
            std::cout << ' ' << count;
        }
        std::cout << '\n';
    }
}
