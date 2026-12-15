#pragma once

#include "GeometryWorkPlan.h"

#include <span>

namespace origo::render
{
    struct GeometryWorkItem;
    struct ScenePublishReceipt;
}

namespace origo::render::detail
{
    // A single comparison dispatch can produce additional per-instance data and a list suffix.
    // The session owns all GPU copies. Only a complete, validated group reaches Inspect.
    class CompactWorkInspection
    {
    public:
        CompactWorkInspection(WorkInspectionLayout layout, uint32_t clearParameter,
                              uint32_t appendParameter)
            : layout(layout), clearParameter(clearParameter), appendParameter(appendParameter)
        {
        }
        virtual ~CompactWorkInspection() = default;

        const WorkInspectionLayout layout;
        const uint32_t clearParameter;
        const uint32_t appendParameter;

        // Prepare can be retried before any mapping. Neither borrowed span survives Inspect.
        virtual void Prepare(uint32_t instances) = 0;
        [[nodiscard]] virtual std::optional<GeometryWorkError>
        Inspect(const ScenePublishReceipt& publication, std::span<const GeometryWorkItem> suffix,
                std::span<const std::byte> instanceData) noexcept = 0;
    };
}
