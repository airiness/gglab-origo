#include "WorkEvidence.h"

#include "ConsumptionInspection.h"
#include "shaders/FixedWorkLayout.h"

#include <origo/core/Require.h>

#include <cstring>
#include <limits>
#include <type_traits>

namespace origo::render::test
{
    namespace
    {
        constexpr uint32_t kListGuardEntries = 1;
        using Record = SceneTestAbi::WorkReservation;
        static_assert(std::is_trivially_copyable_v<WorkReservation>);
        static_assert(sizeof(Record) == sizeof(WorkReservation));
        static_assert(offsetof(Record, decision) == offsetof(WorkReservation, decision));
        static_assert(offsetof(Record, reservationBase) ==
                      offsetof(WorkReservation, reservationBase));
        static_assert(offsetof(Record, requestedSections) ==
                      offsetof(WorkReservation, requestedSections));
        static_assert(offsetof(Record, writtenSections) ==
                      offsetof(WorkReservation, writtenSections));

        std::optional<GeometryWorkError> CheckGuard(const GeometryWorkItem& item)
        {
            struct Word
            {
                std::string_view field;
                uint32_t actual;
                uint32_t expected;
            };
            for (const auto word :
                 {Word{"guard.instanceSlot", item.instanceSlot, SceneTestAbi::kGuardSlot},
                  Word{"guard.sectionIndex", item.sectionIndex, SceneTestAbi::kGuardSection},
                  Word{"guard.instanceGeneration", item.instanceGeneration,
                       SceneTestAbi::kGuardInstanceGeneration},
                  Word{"guard.geometryGeneration", item.geometryGeneration,
                       SceneTestAbi::kGuardGeometryGeneration}})
            {
                if (word.actual != word.expected)
                {
                    return GeometryWorkError{"list", word.field, word.actual, word.expected};
                }
            }
            return {};
        }
    }

    WorkEvidence::WorkEvidence(const CompactOptions& options)
        : CompactWorkInspection({options.guard ? kListGuardEntries : 0u,
                                 options.record ? uint32_t{sizeof(Record)} : 0u,
                                 options.traceLoads ? uint32_t{sizeof(SceneTestAbi::WorkLoad)} : 0u,
                                 options.traceLoads ? 1u : 0u},
                                options.guard ? 1u : 0u,
                                options.invalidSlot.value_or(std::numeric_limits<uint32_t>::max()),
                                EncodeFault(options.fault)),
          m_Consume(options.consume)
    {
        core::Require(options.guard || options.record || options.consume, "Empty work inspection");
        core::Require(!options.invalidSlot || options.record,
                      "Invalid input requires a decision record");
    }

    void WorkEvidence::Prepare(uint32_t instances, uint32_t capacity)
    {
        if (layout.instanceStrideBytes)
        {
            m_Records.resize(instances);
        }
        if (m_Consume && capacity)
        {
            m_Details.checks.resize(capacity + layout.checkSuffixEntries);
            m_Details.itemData.resize(size_t{capacity} * layout.itemStrideBytes);
        }
    }

    std::optional<GeometryWorkError> WorkEvidence::Inspect(const ScenePublishReceipt& publication,
                                                           detail::WorkAuxiliaryData data) noexcept
    {
        const auto suffix = data.listSuffix;
        const auto instanceData = data.instanceData;
        const auto expected = layout.listSuffixEntries * sizeof(GeometryWorkItem);
        if (suffix.size() != expected)
        {
            return GeometryWorkError{"list", "guardBytes", suffix.size(), expected};
        }
        if (!suffix.empty())
        {
            GeometryWorkItem item;
            std::memcpy(&item, suffix.data(), sizeof(item));
            if (auto error = CheckGuard(item))
            {
                return error;
            }
        }
        const auto bytes = std::span{m_Records}.size_bytes();
        if (instanceData.size() != bytes)
        {
            return GeometryWorkError{"reservations", "bytes", instanceData.size(), bytes};
        }
        if (bytes)
        {
            std::memcpy(m_Records.data(), instanceData.data(), bytes);
        }
        const auto copy = [](auto& target, std::span<const std::byte> source)
        {
            const auto size = std::span{target}.size_bytes();
            if (size && size == source.size())
            {
                std::memcpy(target.data(), source.data(), size);
            }
            return size == source.size();
        };
        if (!copy(m_Details.checks, data.checks) || !copy(m_Details.itemData, data.itemData))
        {
            return GeometryWorkError{
                "inspection", "arrayBytes", data.checks.size() + data.itemData.size(),
                std::span{m_Details.checks}.size_bytes() + m_Details.itemData.size()};
        }
        m_SceneId = publication.sceneId;
        m_Revision = publication.revision;
        m_Sequence = publication.sequence;
        m_Point = publication.point;
        return {};
    }

    const WorkDetails& WorkEvidence::Details() const
    {
        core::Require(IsReady(), "An incomplete work observation has no evidence");
        return m_Details;
    }

    std::span<const WorkReservation>
    WorkEvidence::Reservations(const rhi::Queue& queue,
                               const ScenePublishReceipt& publication) const
    {
        core::Require(m_Point && queue.Owns(*m_Point) && queue.Owns(publication.point) &&
                          m_Point->GetValue() == publication.point.GetValue() &&
                          m_SceneId == publication.sceneId && m_Revision == publication.revision &&
                          m_Sequence == publication.sequence,
                      "Work evidence does not belong to this submission");
        return m_Records;
    }
}
