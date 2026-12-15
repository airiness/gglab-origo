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
        CompactWorkInspection(WorkInspectionLayout layout, uint32_t clearParameter,
                              uint32_t appendParameter, uint32_t consumeParameter)
            : layout(layout), clearParameter(clearParameter), appendParameter(appendParameter),
              consumeParameter(consumeParameter)
        {
        }
        virtual ~CompactWorkInspection() = default;

        const WorkInspectionLayout layout;
        const uint32_t clearParameter;
        const uint32_t appendParameter;
        const uint32_t consumeParameter;

        // Prepare can be retried before any mapping. No borrowed span survives Inspect.
        virtual void Prepare(uint32_t instances, uint32_t capacity) = 0;
        [[nodiscard]] virtual std::optional<GeometryWorkError>
        Inspect(const ScenePublishReceipt& publication, WorkAuxiliaryData data) noexcept = 0;
    };
}
