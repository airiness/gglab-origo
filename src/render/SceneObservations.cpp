#include "SceneObservations.h"

#include "SceneDeviceError.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace origo::render::detail
{
    std::variant<rhi::ReadbackBufferMapping, SceneSessionError>
    MapSceneObservation(rhi::Device& device, const SceneReadback& read, uint64_t expectedBytes)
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
            return invalid("readbackSize");
        }
        return std::move(mapping);
    }

    std::optional<GeometryWorkBudgetError>
    GeometryWorkObservations::Reserve(Reservation& reservation, const SceneViewDesc& view,
                                      const GeometryWorkPlan& plan) const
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
            reservation.m_Group.emplace_back(Group{view, plan, {}});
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
            results.push_back({*group.publication, group.view, group.worldToClip,
                               std::vector<GeometryWorkItem>(group.plan.maps)});
            if (group.plan.append)
            {
                auto& compact = results.back().compact.emplace();
                compact.list.resize(group.plan.listCopyBytes / sizeof(GeometryWorkItem));
                if (group.plan.reservationBytes)
                {
                    compact.reservations.resize(group.plan.instances);
                }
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
            auto mapped = MapSceneObservation(device, *source, bytes);
            if (auto* error = std::get_if<SceneSessionError>(&mapped))
            {
                return std::move(*error);
            }
            const auto data = std::get<rhi::ReadbackBufferMapping>(mapped).GetBytes();
            std::memcpy(destination.data(), data.data(), data.size());
            return {};
        }

        std::optional<SceneSessionError> ReadCompact(rhi::Device& device,
                                                     const GeometryWorkReadbacks& reads,
                                                     const GeometryWorkPlan& plan,
                                                     uint64_t sequence,
                                                     GeometryWorkResult::Compact& result)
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
            if (counts.passedInstances > counts.testedInstances)
            {
                return invalid("counts", "passedInstances", counts.passedInstances,
                               counts.testedInstances);
            }
            if (diagnostics.numericFallbacks > counts.passedInstances)
            {
                return invalid("diagnostics", "numericFallbacks", diagnostics.numericFallbacks,
                               counts.passedInstances);
            }
            if (diagnostics.invalidWorkItems)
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
            result.testedInstances = counts.testedInstances;
            result.passedInstances = counts.passedInstances;
            result.requestedCount = requested;
            result.invalidInputs = counts.invalidInputs;
            result.effectiveCount = bucket.effectiveCount;
            result.droppedCount = bucket.droppedCount;
            result.overflow = bucket.overflow;
            result.numericFallbacks = diagnostics.numericFallbacks;
            result.invalidWorkItems = diagnostics.invalidWorkItems;
            if (plan.listCopyBytes)
            {
                if (auto error = ReadWork(device, reads.list, "list", std::span{result.list}))
                {
                    return error;
                }
                if (plan.guard)
                {
                    constexpr GeometryWorkItem kGuard{0x13579bdf, 0x2468ace0, 0x76543210,
                                                      0x11223344};
                    if (result.list.back() != kGuard)
                    {
                        return invalid("list", "guard", result.list.back().instanceSlot,
                                       kGuard.instanceSlot);
                    }
                    result.list.pop_back();
                }
            }
            if (plan.reservationBytes)
            {
                using Record = GeometryWorkResult::Compact::Reservation;
                static_assert(sizeof(Record) == sizeof(SceneAbi::WorkReservation));
                static_assert(offsetof(Record, decision) == 0 &&
                              offsetof(Record, reservationBase) == 4 &&
                              offsetof(Record, requestedSections) == 8 &&
                              offsetof(Record, writtenSections) == 12);
                return ReadWork(device, reads.reservations, "reservations",
                                std::span{result.reservations});
            }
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
              Target{reads.reservations, "reservations", plan.reservationBytes}})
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
        if (result.compact)
        {
            if (auto error = ReadCompact(device, group.reads, group.plan,
                                         group.publication->sequence, *result.compact))
            {
                return error;
            }
        }
        auto& items = std::get<std::vector<GeometryWorkItem>>(result.fixed);
        return ReadWork(device, group.reads.fixed, "fixed", std::span{items});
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
                it->fixed = std::move(*error);
                it->compact.reset();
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
