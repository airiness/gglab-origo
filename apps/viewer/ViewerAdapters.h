#pragma once

#include <origo/core/Require.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Bindless.h>

#include <algorithm>

namespace origo::viewer
{
    // Include reserved slots, resident tables, in-flight scene views, composite and overlay.
    inline rhi::BindlessDesc ViewerBindings(bool mesh)
    {
        return {.resourceCapacity = 256, .samplerCapacity = 8, .meshShader = mesh};
    }

    inline void CheckMeshBindings(const std::optional<rhi::BindlessInfo>& binding,
                                  rhi::BindlessStrategy expected)
    {
        core::Require(binding && binding->strategy == expected,
                      "Mesh requires the selected backend's bindless strategy");
        core::Require(binding->meshShader.has_value(),
                      "Mesh shaders were not enabled on the Viewer device");
    }

    inline rhi::AdapterSelection SelectViewerAdapters(std::vector<rhi::AdapterCandidate> candidates,
                                                      std::optional<rhi::AdapterRequest> requested,
                                                      bool mesh = false)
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
        if (mesh)
        {
            for (auto& candidate : candidates)
            {
                if (!candidate.meshShader && candidate.rejectionReasons.empty())
                {
                    candidate.rejectionReasons.emplace_back("missing Mesh shader limits");
                }
            }
        }
        auto selection = rhi::SelectAdapters(std::move(candidates), requested);
        // Once selected, a failed Mesh device creation must not try a different adapter.
        if (mesh && selection.attempts.size() > 1)
        {
            selection.attempts.resize(1);
        }
        return selection;
    }
}
