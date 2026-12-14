#include "SceneObservations.h"

#include "FixedGeometryWork.h"
#include "SceneDeviceError.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <cstring>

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
                                      uint32_t capacity) const
    {
        ORIGO_DEV_ASSERT(!reservation.IsGranted());
        const auto bytes = FixedGeometryWork::GetSizeBytes(capacity);
        if (!m_Budget.maxOutstandingGroups || bytes > m_Budget.maxOutstandingBytes)
        {
            return GeometryWorkBudgetError{bytes, 1, m_Budget};
        }
        if (m_Groups.size() < m_Budget.maxOutstandingGroups &&
            m_OutstandingBytes <= m_Budget.maxOutstandingBytes - bytes)
        {
            reservation.m_Group.emplace_back(Group{view, capacity, {}});
        }
        return {};
    }

    void GeometryWorkObservations::Commit(Reservation& reservation,
                                          const ScenePublishReceipt& publication,
                                          const glm::mat4& worldToClip,
                                          SceneReadback fixed) noexcept
    {
        ORIGO_DEV_ASSERT(reservation.IsGranted());
        auto& group = reservation.m_Group.front();
        group.publication = publication;
        group.worldToClip = worldToClip;
        group.fixed.emplace(std::move(fixed));
        m_OutstandingBytes += FixedGeometryWork::GetSizeBytes(group.capacity);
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
                               std::vector<GeometryWorkItem>(group.capacity)});
        }
    }

    std::optional<SceneSessionError>
    GeometryWorkObservations::Read(rhi::Device& device, const Group& group,
                                   std::span<GeometryWorkItem> items)
    {
        ORIGO_DEV_ASSERT(items.size() == group.capacity);
        auto mapped = MapSceneObservation(device, *group.fixed,
                                          FixedGeometryWork::GetSizeBytes(group.capacity));
        if (auto* error = std::get_if<SceneSessionError>(&mapped))
        {
            return std::move(*error);
        }
        const auto bytes = std::get<rhi::ReadbackBufferMapping>(mapped).GetBytes();
        for (size_t i = 0; i < items.size(); ++i)
        {
            SceneAbi::WorkItem item;
            std::memcpy(&item, bytes.data() + i * sizeof(item), sizeof(item));
            items[i] = {item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                        item.geometryGeneration};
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
            auto& items = std::get<std::vector<GeometryWorkItem>>(it->fixed);
            if (auto error = Read(device, *group, items))
            {
                if (error->kind == SceneSessionErrorKind::Terminal)
                {
                    results.erase(it, results.end());
                    return error;
                }
                it->fixed = std::move(*error);
            }
        }
        while (m_Groups.begin() != group)
        {
            m_OutstandingBytes -= FixedGeometryWork::GetSizeBytes(m_Groups.front().capacity);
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
