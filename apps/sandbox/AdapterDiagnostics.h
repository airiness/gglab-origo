#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <span>
#include <string>

namespace origo::sandbox
{
    // The UUID, or "luid:" and the LUID for an adapter without one.
    std::string FormatAdapterIdentity(const rhi::AdapterInfo& adapter);
    void PrintAdapterCandidates(std::span<const rhi::AdapterCandidate> candidates);
}
