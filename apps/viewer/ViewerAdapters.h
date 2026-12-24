#pragma once

#include <origo/core/Require.h>
#include <origo/rhi/AdapterSelection.h>

#include <algorithm>

namespace origo::viewer
{
    inline rhi::AdapterSelection SelectViewerAdapters(std::vector<rhi::AdapterCandidate> candidates,
                                                      std::optional<rhi::AdapterRequest> requested)
    {
        // An explicit Viewer selector names one device, even if only one of several
        // matching GPUs is eligible. SelectAdapters already disallows duplicate LUIDs.
        if (requested && std::holds_alternative<rhi::AdapterUuid>(*requested))
        {
            const auto& uuid = std::get<rhi::AdapterUuid>(*requested);
            const auto matches =
                std::ranges::count_if(candidates, [&](const auto& candidate)
                                      { return candidate.adapter.deviceUuid == uuid; });
            core::Require(matches <= 1, "Requested adapter UUID matches more than one adapter");
        }
        return rhi::SelectAdapters(std::move(candidates), requested);
    }
}
