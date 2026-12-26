#include "SceneObservations.h"

#include "GeometryWorkDecoder.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace origo::render::detail
{
    GeometryWorkAvailability GeometryWorkObservations::Inspect(const GeometryWorkPlan* plan,
                                                               WorkAdmission unavailable) const
    {
        GeometryWorkAvailability result{unavailable, m_Budget, m_OutstandingBytes, m_Groups.size()};
        if (plan)
        {
            const auto bytes = plan->observationBytes;
            result.requiredBytes = bytes;
            result.capacity = plan->capacity;
            if (!m_Budget.maxOutstandingGroups || bytes > m_Budget.maxOutstandingBytes)
            {
                result.admission = WorkAdmission::OverLimit;
            }
            else if (m_Groups.size() >= m_Budget.maxOutstandingGroups ||
                     m_OutstandingBytes > m_Budget.maxOutstandingBytes - bytes)
            {
                result.admission = WorkAdmission::Busy;
            }
            else
            {
                result.admission = WorkAdmission::Available;
            }
        }
        return result;
    }

    std::optional<GeometryWorkBudgetError>
    GeometryWorkObservations::Reserve(Reservation& reservation, const SceneViewDesc& view,
                                      const GeometryWorkPlan& plan) const
    {
        ORIGO_DEV_ASSERT(!reservation.IsGranted());
        const auto admission = Inspect(&plan).admission;
        if (admission == WorkAdmission::OverLimit)
        {
            return GeometryWorkBudgetError{plan.observationBytes, 1, m_Budget};
        }
        if (admission == WorkAdmission::Available)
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
                                                  std::vector<GeometryWorkResult>& results,
                                                  bool reliable)
    {
        ORIGO_DEV_ASSERT(results.empty());
        for (auto& group : m_Groups)
        {
            if (group.publication->point.GetValue() > completed)
            {
                break;
            }
            const auto& plan = group.plan;
            results.push_back({*group.publication, group.view, group.worldToClip, plan.request,
                               plan.maps, plan.capacity, GeometryWorkStatistics{}});
            // In reliable mode the host already owns the outer nodes. Never let a
            // single large Detailed allocation prevent an unrelated delivery.
            const auto prepare = [&]
            {
                if (plan.ReturnsDetails())
                {
                    auto& data = results.back().value.emplace<GeometryWorkDetails>();
                    data.fixed.resize(plan.maps);
                    if (plan.ReturnsList())
                    {
                        data.list.resize(plan.capacity);
                    }
                    if (plan.stages.consume)
                    {
                        data.checks.resize(plan.capacity);
                    }
                }
                if (group.reads.inspection)
                {
                    group.reads.inspection->Prepare(plan.instances, plan.capacity);
                }
            };
            try
            {
                prepare();
            }
            catch (const std::bad_alloc&)
            {
                if (!reliable)
                {
                    throw;
                }
                try
                {
                    prepare();
                }
                catch (const std::bad_alloc&)
                {
                    results.back().value.emplace<GeometryWorkFailure>(SceneSessionError{
                        SceneSessionErrorKind::InvalidWork,
                        SceneError{SceneErrorKind::OutOfMemory, "poll scene", "workResult"}});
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
                    const GeometryWorkPlan& plan, uint64_t sequence, GeometryWorkStatistics& result)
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
            if (auto error = DecodeStatistics(plan, diagnostics, counts, bucket, result))
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork, *error};
            }
            return {};
        }

        struct MappedArray
        {
            std::optional<rhi::ReadbackBufferMapping> mapping;
            std::span<const std::byte> bytes;

            std::optional<SceneSessionError> Map(rhi::Device& device,
                                                 const std::optional<SceneReadback>& source,
                                                 std::string_view name)
            {
                if (!source)
                {
                    return {};
                }
                auto mapped = MapSceneObservation(device, *source, source->sizeBytes, name);
                if (auto* error = std::get_if<SceneSessionError>(&mapped))
                {
                    return std::move(*error);
                }
                mapping.emplace(std::get<rhi::ReadbackBufferMapping>(std::move(mapped)));
                bytes = mapping->GetBytes();
                return {};
            }
        };

        std::optional<SceneSessionError> ReadArrays(rhi::Device& device,
                                                    const GeometryWorkReadbacks& reads,
                                                    const GeometryWorkPlan& plan,
                                                    GeometryWorkResult& result,
                                                    GeometryWorkDetails& data)
        {
            MappedArray list, checks, instances, items;
            if (auto error = list.Map(device, reads.list, "list"))
            {
                return error;
            }
            if (auto error = ReadWork(device, reads.fixed, "fixed", std::span{data.fixed}))
            {
                return error;
            }
            if (auto error = checks.Map(device, reads.checks, "checks"))
            {
                return error;
            }
            const auto listBytes = std::span{data.list}.size_bytes();
            const auto checkBytes = data.checks.size() * sizeof(SceneAbi::WorkCheck);
            if (list.bytes.size() < listBytes || checks.bytes.size() < checkBytes)
            {
                return SceneSessionError{
                    SceneSessionErrorKind::InvalidWork,
                    list.bytes.size() < listBytes
                        ? GeometryWorkError{"list", "mappedBytes", list.bytes.size(), listBytes}
                        : GeometryWorkError{"checks", "mappedBytes", checks.bytes.size(),
                                            checkBytes}};
            }
            if (listBytes)
            {
                std::memcpy(data.list.data(), list.bytes.data(), listBytes);
            }
            if (reads.inspection)
            {
                if (auto error = items.Map(device, reads.itemData, "itemData"))
                {
                    return error;
                }
                if (auto error = instances.Map(device, reads.instanceData, "instanceData"))
                {
                    return error;
                }
                if (auto error = reads.inspection->Inspect(
                        result.publication, {list.bytes.subspan(listBytes), checks.bytes,
                                             instances.bytes, items.bytes}))
                {
                    return SceneSessionError{SceneSessionErrorKind::InvalidWork, *error};
                }
            }
            if (plan.stages.consume)
            {
                if (auto error = DecodeChecks(plan, checks.bytes.first(checkBytes), data))
                {
                    // Only complete, sequence-matched arrays can be retained as evidence.
                    result.value = GeometryWorkFailure{{SceneSessionErrorKind::InvalidWork, *error},
                                                       std::move(data)};
                }
            }
            return {};
        }
    }

    std::optional<SceneSessionError>
    GeometryWorkObservations::Read(rhi::Device& device, Group& group, GeometryWorkResult& result)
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
        for (const auto& role : kWorkReadbacks)
        {
            const auto& read = reads.*role.target;
            const auto expected = plan.*role.bytes;
            const auto bytes = read && read->record ? read->sizeBytes : 0;
            if (bytes != expected || (!expected && read))
            {
                return SceneSessionError{
                    SceneSessionErrorKind::InvalidWork,
                    GeometryWorkError{role.name, "readbackBytes", bytes, expected}};
            }
        }
        // Read the verified shape, never re-derive it from the public request.
        if (plan.inspection.Enabled() != bool(reads.inspection))
        {
            return SceneSessionError{SceneSessionErrorKind::InvalidWork,
                                     GeometryWorkError{"inspection", "presence",
                                                       bool(reads.inspection),
                                                       plan.inspection.Enabled()}};
        }
        auto* data = std::get_if<GeometryWorkDetails>(&result.value);
        if (plan.stages.compact)
        {
            auto& stats = data ? data->statistics : std::get<GeometryWorkStatistics>(result.value);
            if (auto error = ReadCompact(device, reads, plan, group.publication->sequence, stats))
            {
                return error;
            }
        }
        if (!data)
        {
            return {};
        }
        return ReadArrays(device, reads, plan, result, *data);
    }

    std::optional<SceneSessionError>
    GeometryWorkObservations::Deliver(rhi::Device& device, std::vector<GeometryWorkResult>& results)
    {
        auto group = m_Groups.begin();
        for (auto it = results.begin(); it != results.end(); ++it, ++group)
        {
            ORIGO_DEV_ASSERT(group != m_Groups.end() &&
                             group->publication->sequence == it->publication.sequence);
            if (std::holds_alternative<GeometryWorkFailure>(it->value))
            {
                continue;
            }
            if (auto error = Read(device, *group, *it))
            {
                if (error->kind == SceneSessionErrorKind::Terminal)
                {
                    results.erase(it, results.end());
                    return error;
                }
                it->value = GeometryWorkFailure{std::move(*error)};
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
