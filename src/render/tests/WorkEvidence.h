#pragma once

#include "CompactWorkInspection.h"

#include <origo/render/test/FixedWorkFixture.h>

namespace origo::render::test
{
    struct WorkDetails
    {
        std::vector<SceneAbi::WorkCheck> checks;
        std::vector<std::byte> itemData;
    };

    // One instance per submission. No RHI resource or borrowed mapping escapes Poll.
    class WorkEvidence final : public detail::CompactWorkInspection
    {
    public:
        explicit WorkEvidence(const CompactOptions& options);
        void Prepare(uint32_t instances, uint32_t capacity) override;
        [[nodiscard]] std::optional<GeometryWorkError>
        Inspect(const ScenePublishReceipt& publication,
                detail::WorkAuxiliaryData data) noexcept override;

        [[nodiscard]] const WorkDetails& Details() const;
        [[nodiscard]] bool IsReady() const { return m_Point.has_value(); }
        [[nodiscard]] std::span<const WorkReservation>
        Reservations(const rhi::Queue& queue, const ScenePublishReceipt& publication) const;

    private:
        uint64_t m_SceneId = 0;
        uint64_t m_Revision = 0;
        uint64_t m_Sequence = 0;
        std::optional<rhi::SyncPoint> m_Point;
        std::vector<WorkReservation> m_Records;
        bool m_Consume;
        WorkDetails m_Details;
    };
}
