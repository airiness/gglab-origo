#include "AdapterDiagnostics.h"

#include <origo/rhi/AdapterSelection.h>

#include <iostream>

namespace origo::sandbox
{
    std::string FormatAdapterIdentity(const rhi::AdapterInfo& adapter)
    {
        if (adapter.deviceUuid)
        {
            return rhi::FormatAdapterUuid(*adapter.deviceUuid);
        }
        if (adapter.deviceLuid)
        {
            return rhi::FormatAdapterRequest(*adapter.deviceLuid);
        }
        return "no UUID or LUID";
    }

    void PrintAdapterCandidates(std::span<const rhi::AdapterCandidate> candidates)
    {
        for (const auto& candidate : candidates)
        {
            std::cout << "Candidate: " << FormatAdapterIdentity(candidate.adapter) << " ("
                      << candidate.adapter.name << ")\n";
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "  Rejected: " << reason << '\n';
            }
        }
    }
}
