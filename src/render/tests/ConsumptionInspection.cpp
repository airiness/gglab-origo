#include "ConsumptionInspection.h"

#include "ConsumptionReference.h"
#include "shaders/FixedWorkLayout.h"

#include <origo/core/Require.h>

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
            return fault >= ConsumptionFault::DirectoryGeneration &&
                   fault <= ConsumptionFault::SectionRange;
        }
    }

    detail::ConsumptionInspectionLayout ConsumptionLayout(const CompactOptions& options)
    {
        return options.traceLoads ? detail::ConsumptionInspectionLayout{1, sizeof(Load)}
                                  : detail::ConsumptionInspectionLayout{};
    }

    GeometryWorkData& DeliveredWork(const rhi::Queue& queue, const FixedWorkSubmission& request,
                                    GeometryWorkResult& result)
    {
        const auto& receipt = request.publication;
        const auto& evidence = request.consumption;
        const auto* failure = std::get_if<SceneSessionError>(&result.value);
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
            Require(evidence && evidence->publication && request.inputs,
                    "Missing consumption evidence");
            const auto& owner = *evidence->publication;
            Require(owner.sceneId == receipt.sceneId && owner.revision == receipt.revision &&
                        owner.sequence == receipt.sequence && queue.Owns(owner.point) &&
                        owner.point.GetValue() == receipt.point.GetValue() &&
                        evidence->failed.has_value() == bool(failure),
                    "Consumer evidence differs from the original publication");
        }
        if (!failure)
        {
            return std::get<GeometryWorkData>(result.value);
        }
        auto& failed = evidence->failed.value();
        const auto& stats = failed.statistics.value();
        Require(stats.effectiveCount && stats.invalidWorkItems == stats.effectiveCount &&
                    !stats.invalidInputs && evidence->firstFailure == 0 &&
                    error->actual == evidence->checks.front().status &&
                    error->expected == SceneAbi::kWorkSuccess,
                "Consumer failure did not retain the first rejected item and actual counts");
        std::cout << std::format(
            "Rejected consumption sequence={} point={} first={} status={} invalid={}/{} "
            "R/E/D={}/{}/{} fallbacks={} observed={}\n",
            receipt.sequence, receipt.point.GetValue(), *evidence->firstFailure, error->actual,
            stats.invalidInputs, stats.invalidWorkItems, stats.requestedCount, stats.effectiveCount,
            stats.droppedCount, stats.numericFallbacks, stats.observedSequence);
        return failed;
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
        const auto& evidence = *request.consumption;
        const auto& work = observation.compact.value();
        const auto capacity = work.list.size();
        const auto effective = work.effectiveCount;
        const bool trace = request.options.traceLoads;
        const auto fault = request.options.fault;
        Require(evidence.checks.size() == capacity + (capacity && trace) &&
                    evidence.loads.size() == (trace ? capacity * sizeof(Load) : 0),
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
                std::memcpy(&record, evidence.loads.data() + index * sizeof(Load), sizeof(Load));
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
                                 receipt.point.GetValue(), capacity, effective,
                                 static_cast<uint32_t>(fault), capacity * sizeof(empty),
                                 evidence.loads.size(), capacity && trace ? sizeof(empty) : 0);
        for (auto count : observation.loads)
        {
            std::cout << ' ' << count;
        }
        std::cout << '\n';
    }
}
