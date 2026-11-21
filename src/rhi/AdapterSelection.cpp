#include <origo/rhi/AdapterSelection.h>

#include <algorithm>
#include <format>
#include <tuple>

namespace origo::rhi
{
    AdapterSelection SelectAdapters(std::vector<AdapterCandidate> candidates,
                                    std::optional<AdapterUuid> requested)
    {
        std::ranges::stable_sort(
            candidates, {}, [](const AdapterCandidate& candidate)
            { return std::tie(candidate.adapter.kind, candidate.adapter.deviceUuid); });
        AdapterSelection selection{std::move(candidates), {}, requested};
        for (size_t index = 0; index < selection.candidates.size(); ++index)
        {
            const auto& candidate = selection.candidates[index];
            if (requested && candidate.adapter.deviceUuid != *requested)
            {
                continue;
            }
            if (candidate.rejectionReasons.empty())
            {
                selection.attempts.push_back(index);
            }
        }
        return selection;
    }

    RhiError DescribeSelectionFailure(const AdapterSelection& selection,
                                      std::string_view deviceRole)
    {
        if (!selection.requested)
        {
            return {"adapter selection",
                    std::format("no adapter meets the {} requirements", deviceRole),
                    {}};
        }
        const bool found =
            std::ranges::any_of(selection.candidates, [&](const AdapterCandidate& candidate)
                                { return candidate.adapter.deviceUuid == *selection.requested; });
        if (!found)
        {
            return {"adapter selection", "requested adapter UUID not found", {}};
        }
        return {"adapter selection",
                std::format("requested adapter does not meet the {} requirements", deviceRole),
                {}};
    }
}
