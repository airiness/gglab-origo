#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <iterator>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace origo::rhi
{
    // A device creation that found the adapter unsuitable only after creating the native device,
    // for example without a host-visible memory type for its readback buffer.
    struct AdapterRejection
    {
        std::vector<std::string> reasons;
    };

    struct AdapterSelection
    {
        // Discrete, then integrated, then other adapters; each kind ordered by UUID. Adapters
        // with the same UUID keep their enumeration order.
        std::vector<AdapterCandidate> candidates;
        // Indices into candidates in the order to try them. A requested UUID allows only the
        // adapters with that UUID.
        std::vector<size_t> attempts;
        std::optional<AdapterUuid> requested;
    };

    [[nodiscard]] AdapterSelection SelectAdapters(std::vector<AdapterCandidate> candidates,
                                                  std::optional<AdapterUuid> requested = {});

    // Explains why no attempt produced a device. The role names the device in the message, such
    // as "offscreen device".
    [[nodiscard]] RhiError DescribeSelectionFailure(const AdapterSelection& selection,
                                                    std::string_view deviceRole);

    // Calls `create` with the AdapterId of each attempt in order and returns the first device. A
    // rejection is recorded on its candidate before the next attempt; a backend error ends the
    // selection. `create` returns std::variant<Device, AdapterRejection, RhiError>.
    template <class Device, class Create>
    [[nodiscard]] std::variant<Device, RhiError>
    CreateOnSelectedAdapter(AdapterSelection& selection, std::string_view deviceRole,
                            Create&& create)
    {
        for (const size_t index : selection.attempts)
        {
            auto& candidate = selection.candidates[index];
            auto created = create(std::as_const(candidate.id));
            if (auto* rejection = std::get_if<AdapterRejection>(&created))
            {
                candidate.rejectionReasons.insert(
                    candidate.rejectionReasons.end(),
                    std::make_move_iterator(rejection->reasons.begin()),
                    std::make_move_iterator(rejection->reasons.end()));
                continue;
            }
            if (auto* error = std::get_if<RhiError>(&created))
            {
                return std::move(*error);
            }
            return std::get<Device>(std::move(created));
        }
        return DescribeSelectionFailure(selection, deviceRole);
    }
}
