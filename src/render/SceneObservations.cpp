#include "SceneObservations.h"

#include "CompactWorkInspection.h"
#include "SceneDeviceError.h"
#include "WorkConsumption.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace origo::render::detail
{
    std::variant<rhi::ReadbackBufferMapping, SceneSessionError>
    MapSceneObservation(rhi::Device& device, const SceneReadback& read, uint64_t expectedBytes,
                        std::string_view workResource)
    {
        const auto invalid = [](std::string_view field)
        {
            return SceneSessionError{
                SceneSessionErrorKind::InvalidWork,
                SceneError{SceneErrorKind::InvalidScene, "read scene observation", field}};
        };
        if (!read.record)
        {
            return invalid("readbackRecord");
        }
        if (read.sizeBytes != expectedBytes)
        {
            return invalid("readbackSize");
        }
        auto mapped = device.MapReadback(read.buffer.GetHandle(), *read.record);
        if (auto* failure = std::get_if<rhi::RhiError>(&mapped))
        {
            // A nonterminal map failure is delivered once, not retried as a new submission.
            const auto kind = RequiresQuarantine(*failure) ? SceneSessionErrorKind::Terminal
                                                           : SceneSessionErrorKind::InvalidWork;
            return SceneSessionError{kind, std::move(*failure)};
        }
        auto& mapping = std::get<rhi::ReadbackBufferMapping>(mapped);
        if (mapping.GetBytes().size() != expectedBytes)
        {
            if (!workResource.empty())
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork,
                                         GeometryWorkError{workResource, "mappedBytes",
                                                           mapping.GetBytes().size(),
                                                           expectedBytes}};
            }
            return invalid("readbackSize");
        }
        return std::move(mapping);
    }

    std::optional<GeometryWorkBudgetError>
    GeometryWorkObservations::Reserve(Reservation& reservation, const SceneViewDesc& view,
                                      const GeometryWorkPlan& plan,
                                      GeometryWorkRequest request) const
    {
        ORIGO_DEV_ASSERT(!reservation.IsGranted());
        const auto bytes = plan.observationBytes;
        if (!m_Budget.maxOutstandingGroups || bytes > m_Budget.maxOutstandingBytes)
        {
            return GeometryWorkBudgetError{bytes, 1, m_Budget};
        }
        if (m_Groups.size() < m_Budget.maxOutstandingGroups &&
            m_OutstandingBytes <= m_Budget.maxOutstandingBytes - bytes)
        {
            reservation.m_Group.emplace_back(Group{view, plan, request, {}});
        }
        return {};
    }

    void GeometryWorkObservations::Commit(Reservation& reservation,
                                          const ScenePublishReceipt& publication,
                                          const glm::mat4& worldToClip,
                                          GeometryWorkReadbacks reads) noexcept
    {
        ORIGO_DEV_ASSERT(reservation.IsGranted());
        auto& group = reservation.m_Group.front();
        group.publication = publication;
        group.worldToClip = worldToClip;
        group.reads = std::move(reads);
        m_OutstandingBytes += group.plan.observationBytes;
        m_Groups.splice(m_Groups.end(), reservation.m_Group);
    }

    void GeometryWorkObservations::PrepareResults(uint64_t completed,
                                                  std::vector<GeometryWorkResult>& results) const
    {
        ORIGO_DEV_ASSERT(results.empty());
        for (const auto& group : m_Groups)
        {
            if (group.publication->point.GetValue() > completed)
            {
                break;
            }
            const auto& plan = group.plan;
            results.push_back({*group.publication, group.view, group.worldToClip, group.request,
                               plan.maps, plan.capacity, GeometryWorkData{}});
            auto& data = std::get<GeometryWorkData>(results.back().value);
            if (plan.GeneratesFixed())
            {
                data.fixed.emplace(plan.maps);
            }
            if (plan.ReturnsList())
            {
                data.list.emplace(plan.listCopyBytes / sizeof(GeometryWorkItem));
            }
            if (plan.GeneratesCompact())
            {
                data.statistics.emplace();
            }
            if (group.reads.inspection)
            {
                group.reads.inspection->Prepare(plan.instances);
            }
            if (auto& consumption = group.reads.consumption)
            {
                consumption->checks.resize(plan.checkBytes / sizeof(SceneAbi::WorkCheck));
                consumption->loads.resize(plan.loadBytes);
            }
        }
    }

    namespace
    {
        template <typename T>
        std::optional<SceneSessionError> ReadWork(rhi::Device& device,
                                                  const std::optional<SceneReadback>& source,
                                                  std::string_view name, std::span<T> destination)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            const auto bytes = destination.size_bytes();
            if (!source || !source->record || source->sizeBytes != bytes)
            {
                return SceneSessionError{
                    SceneSessionErrorKind::InvalidWork,
                    GeometryWorkError{name, "readbackBytes",
                                      source && source->record ? source->sizeBytes : 0, bytes}};
            }
            auto mapped = MapSceneObservation(device, *source, bytes, name);
            if (auto* error = std::get_if<SceneSessionError>(&mapped))
            {
                return std::move(*error);
            }
            const auto data = std::get<rhi::ReadbackBufferMapping>(mapped).GetBytes();
            std::memcpy(destination.data(), data.data(), data.size());
            return {};
        }

        std::optional<SceneSessionError>
        ReadCompact(rhi::Device& device, const GeometryWorkReadbacks& reads,
                    const GeometryWorkPlan& plan, const GeometryWorkRequest& request,
                    uint64_t sequence, GeometryWorkStatistics& result)
        {
            SceneAbi::WorkDiagnostics diagnostics;
            SceneAbi::WorkCounts counts;
            SceneAbi::WorkBucket bucket;
            if (auto error =
                    ReadWork(device, reads.diagnostics, "diagnostics", std::span{&diagnostics, 1}))
            {
                return error;
            }
            const auto invalid = [](std::string_view resource, std::string_view field,
                                    uint64_t actual, uint64_t expected)
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork,
                                         GeometryWorkError{resource, field, actual, expected}};
            };
            result.observedSequence = diagnostics.observedSequenceLow |
                                      (uint64_t{diagnostics.observedSequenceHigh} << 32);
            if (result.observedSequence != sequence)
            {
                return invalid("diagnostics", "sequence", result.observedSequence, sequence);
            }
            if (auto error = ReadWork(device, reads.counts, "counts", std::span{&counts, 1}))
            {
                return error;
            }
            if (auto error = ReadWork(device, reads.bucket, "bucket", std::span{&bucket, 1}))
            {
                return error;
            }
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
                (!request.frustumCulling && counts.passedInstances != counts.testedInstances))
            {
                return invalid("counts", "passedInstances", counts.passedInstances,
                               counts.testedInstances);
            }
            const auto maxFallbacks = request.frustumCulling ? counts.passedInstances : 0u;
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

        std::optional<SceneSessionError> FinishConsumption(WorkConsumptionResult& consumption,
                                                           GeometryWorkResult& result)
        {
            auto& data = std::get<GeometryWorkData>(result.value);
            const auto& stats = *data.statistics;
            uint32_t failures = 0;
            for (uint32_t index = 0; index < stats.effectiveCount; ++index)
            {
                const auto status = consumption.checks[index].status;
                if (status != SceneAbi::kWorkSuccess)
                {
                    if (!failures)
                    {
                        consumption.firstFailure = index;
                    }
                    ++failures;
                }
            }
            // Stash only fully decoded data, never a short map or another publication's arrays.
            consumption.publication = result.publication;
            std::optional<GeometryWorkError> error;
            if (failures != stats.invalidWorkItems)
            {
                error = GeometryWorkError{"diagnostics", "invalidWorkItems", stats.invalidWorkItems,
                                          failures};
            }
            else if (failures)
            {
                const auto index = *consumption.firstFailure;
                error = GeometryWorkError{"checks", "status", consumption.checks[index].status,
                                          SceneAbi::kWorkSuccess};
            }
            else if (stats.invalidInputs)
            {
                error = GeometryWorkError{"counts", "invalidInputs", stats.invalidInputs, 0};
            }
            if (error)
            {
                consumption.failed.emplace(std::move(data));
                return SceneSessionError{SceneSessionErrorKind::InvalidWork, *error};
            }
            return {};
        }

        std::optional<SceneSessionError> InspectCompact(rhi::Device& device,
                                                        const GeometryWorkReadbacks& reads,
                                                        const GeometryWorkPlan& plan,
                                                        GeometryWorkResult& result)
        {
            auto& list = *std::get<GeometryWorkData>(result.value).list;
            const auto suffix = std::span{list}.subspan(plan.capacity);
            std::optional<rhi::ReadbackBufferMapping> mapping;
            if (plan.instanceDataBytes)
            {
                auto mapped = MapSceneObservation(device, *reads.instanceData,
                                                  plan.instanceDataBytes, "instanceData");
                if (auto* error = std::get_if<SceneSessionError>(&mapped))
                {
                    return std::move(*error);
                }
                mapping.emplace(std::get<rhi::ReadbackBufferMapping>(std::move(mapped)));
            }
            const auto bytes = mapping ? mapping->GetBytes() : std::span<const std::byte>{};
            if (auto error = reads.inspection->Inspect(result.publication, suffix, bytes))
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork, *error};
            }
            list.resize(plan.capacity);
            return {};
        }
    }

    std::optional<SceneSessionError> GeometryWorkObservations::Read(rhi::Device& device,
                                                                    const Group& group,
                                                                    GeometryWorkResult& result)
    {
        static_assert(sizeof(GeometryWorkItem) == sizeof(SceneAbi::WorkItem));
        static_assert(offsetof(GeometryWorkItem, instanceSlot) ==
                      offsetof(SceneAbi::WorkItem, instanceSlot));
        static_assert(offsetof(GeometryWorkItem, sectionIndex) ==
                      offsetof(SceneAbi::WorkItem, sectionIndex));
        static_assert(offsetof(GeometryWorkItem, instanceGeneration) ==
                      offsetof(SceneAbi::WorkItem, instanceGeneration));
        static_assert(offsetof(GeometryWorkItem, geometryGeneration) ==
                      offsetof(SceneAbi::WorkItem, geometryGeneration));
        // Reject incomplete groups before mapping any member, even an equal-sized one.
        const auto& plan = group.plan;
        const auto& reads = group.reads;
        struct Target
        {
            const std::optional<SceneReadback>& source;
            std::string_view name;
            uint64_t bytes;
        };
        for (const auto& target :
             {Target{reads.fixed, "fixed", plan.fixedBytes},
              Target{reads.list, "list", plan.listCopyBytes},
              Target{reads.counts, "counts", plan.countsBytes},
              Target{reads.bucket, "bucket", plan.bucketBytes},
              Target{reads.diagnostics, "diagnostics", plan.diagnosticsBytes},
              Target{reads.instanceData, "instanceData", plan.instanceDataBytes},
              Target{reads.checks, "checks", plan.checkBytes},
              Target{reads.loads, "loads", plan.loadBytes}})
        {
            const auto& read = target.source;
            const auto bytes = read && read->record ? read->sizeBytes : 0;
            if (bytes != target.bytes || (!target.bytes && read))
            {
                return SceneSessionError{
                    SceneSessionErrorKind::InvalidWork,
                    GeometryWorkError{target.name, "readbackBytes", bytes, target.bytes}};
            }
        }
        if (bool(reads.consumption) != plan.ConsumesCompact())
        {
            return SceneSessionError{SceneSessionErrorKind::InvalidWork,
                                     GeometryWorkError{"checks", "presence",
                                                       bool(reads.consumption),
                                                       plan.ConsumesCompact()}};
        }
        const bool inspected = plan.inspection.Enabled();
        if (inspected != bool(reads.inspection))
        {
            return SceneSessionError{
                SceneSessionErrorKind::InvalidWork,
                GeometryWorkError{"inspection", "presence", bool(reads.inspection), inspected}};
        }
        auto& data = std::get<GeometryWorkData>(result.value);
        if (data.statistics)
        {
            if (auto error = ReadCompact(device, reads, plan, group.request,
                                         group.publication->sequence, *data.statistics))
            {
                return error;
            }
        }
        if (plan.listCopyBytes)
        {
            if (auto error = ReadWork(device, reads.list, "list", std::span{*data.list}))
            {
                return error;
            }
        }
        if (plan.GeneratesFixed())
        {
            if (auto error = ReadWork(device, reads.fixed, "fixed", std::span{*data.fixed}))
            {
                return error;
            }
        }
        if (plan.checkBytes)
        {
            if (auto error =
                    ReadWork(device, reads.checks, "checks", std::span{reads.consumption->checks}))
            {
                return error;
            }
        }
        if (plan.loadBytes)
        {
            if (auto error =
                    ReadWork(device, reads.loads, "loads", std::span{reads.consumption->loads}))
            {
                return error;
            }
        }
        if (reads.inspection)
        {
            if (auto error = InspectCompact(device, reads, plan, result))
            {
                return error;
            }
        }
        if (reads.consumption)
        {
            return FinishConsumption(*reads.consumption, result);
        }
        return {};
    }

    std::optional<SceneSessionError>
    GeometryWorkObservations::Deliver(rhi::Device& device, std::vector<GeometryWorkResult>& results)
    {
        auto group = m_Groups.begin();
        for (auto it = results.begin(); it != results.end(); ++it, ++group)
        {
            ORIGO_DEV_ASSERT(group != m_Groups.end() &&
                             group->publication->sequence == it->publication.sequence);
            if (auto error = Read(device, *group, *it))
            {
                if (error->kind == SceneSessionErrorKind::Terminal)
                {
                    results.erase(it, results.end());
                    return error;
                }
                it->value = std::move(*error);
            }
        }
        while (m_Groups.begin() != group)
        {
            m_OutstandingBytes -= m_Groups.front().plan.observationBytes;
            m_Groups.pop_front();
        }
        return {};
    }

    void GeometryWorkObservations::Abandon() noexcept
    {
        m_Groups.clear();
        m_OutstandingBytes = 0;
    }
}
