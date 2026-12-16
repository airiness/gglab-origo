#pragma once

#include "GeometryWorkPlan.h"

#include <origo/render/SceneSubmission.h>

#include <span>

namespace origo::render::detail
{
    // Borrowed only while the entire observation is mapped. The receiver owns the
    // interpretation and storage of any auxiliary output.
    struct WorkAuxiliaryData
    {
        std::span<const std::byte> listSuffix;
        std::span<const std::byte> checks;
        std::span<const std::byte> instanceData;
        std::span<const std::byte> itemData;
    };

    // An optional receiver for the complete observation. The session owns all GPU
    // resources. Only owned CPU data can leave Inspect.
    class CompactWorkInspection
    {
    public:
        explicit CompactWorkInspection(WorkInspectionLayout layout) : layout(layout) {}
        virtual ~CompactWorkInspection() = default;

        const WorkInspectionLayout layout;

        // Prepare can be retried before any mapping. No borrowed span survives Inspect.
        virtual void Prepare(uint32_t instances, uint32_t capacity) = 0;
        [[nodiscard]] virtual std::optional<GeometryWorkError>
        Inspect(const ScenePublishReceipt& publication, WorkAuxiliaryData data) noexcept = 0;
    };
}
