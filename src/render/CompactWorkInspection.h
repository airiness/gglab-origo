#pragma once

#include "GeometryWorkPlan.h"

#include <origo/render/SceneSession.h>

#include <span>

namespace origo::render::detail
{
    // Owned by one observation until Poll has decoded all of its buffers. On a data
    // error the decoded arrays travel with the checks, never as a successful result.
    struct WorkDetails
    {
        std::vector<SceneAbi::WorkCheck> checks;
        std::vector<std::byte> itemData;
        std::optional<GeometryWorkData> rejected;
    };

    // An optional receiver for the complete observation. The session owns all GPU
    // resources. Only owned CPU data can leave Inspect.
    class CompactWorkInspection
    {
    public:
        CompactWorkInspection(uint32_t listSuffixEntries, uint32_t instanceStrideBytes,
                              uint32_t clearParameter, uint32_t appendParameter)
            : listSuffixEntries(listSuffixEntries), instanceStrideBytes(instanceStrideBytes),
              clearParameter(clearParameter), appendParameter(appendParameter)
        {
        }
        virtual ~CompactWorkInspection() = default;

        const uint32_t listSuffixEntries;
        const uint32_t instanceStrideBytes;
        const uint32_t clearParameter;
        const uint32_t appendParameter;

        // Prepare can be retried before any mapping. Neither borrowed span survives Inspect.
        virtual void Prepare(uint32_t instances) = 0;
        [[nodiscard]] virtual std::optional<GeometryWorkError>
        Inspect(const ScenePublishReceipt& publication, std::span<const GeometryWorkItem> suffix,
                std::span<const std::byte> instanceData, WorkDetails details) noexcept = 0;
    };
}
