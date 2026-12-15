#include "WorkEvidence.h"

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
        : CompactWorkInspection(options.guard ? kListGuardEntries : 0u,
                                options.record ? uint32_t{sizeof(Record)} : 0u,
                                options.guard ? 1u : 0u,
                                options.invalidSlot.value_or(std::numeric_limits<uint32_t>::max()))
    {
        core::Require(options.guard || options.record || options.consume, "Empty work inspection");
        core::Require(!options.invalidSlot || options.record,
                      "Invalid input requires a decision record");
    }

    void WorkEvidence::Prepare(uint32_t instances)
    {
        if (instanceStrideBytes)
        {
            m_Records.resize(instances);
        }
    }

    std::optional<GeometryWorkError> WorkEvidence::Inspect(const ScenePublishReceipt& publication,
                                                           std::span<const GeometryWorkItem> suffix,
                                                           std::span<const std::byte> instanceData,
                                                           detail::WorkDetails details) noexcept
    {
        if (suffix.size() != listSuffixEntries)
        {
            return GeometryWorkError{"list", "guardCount", suffix.size(), listSuffixEntries};
        }
        if (!suffix.empty())
        {
            if (auto error = CheckGuard(suffix.front()))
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
        if (details.rejected)
        {
            auto& list = *details.rejected->list;
            list.resize(list.size() - suffix.size());
        }
        m_Details = std::move(details);
        m_SceneId = publication.sceneId;
        m_Revision = publication.revision;
        m_Sequence = publication.sequence;
        m_Point = publication.point;
        return {};
    }

    const detail::WorkDetails& WorkEvidence::Details() const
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
