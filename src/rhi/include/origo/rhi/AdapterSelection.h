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

    // A UUID request allows every adapter with that UUID. A LUID request must match exactly one
    // adapter, and matches a Vulkan adapter only when the driver reports a valid LUID.
    using AdapterRequest = std::variant<AdapterUuid, AdapterLuid>;

    // Reads the text FormatAdapterRequest writes: a UUID, or "luid:" and sixteen hexadecimal
    // digits.
    [[nodiscard]] std::optional<AdapterRequest> ParseAdapterRequest(std::string_view text);
    [[nodiscard]] std::string FormatAdapterRequest(const AdapterRequest& request);

    struct AdapterSelection
    {
        // Discrete, then integrated, then other adapters. Within a kind, adapters with a UUID
        // come in UUID order and keep their enumeration order for equal UUIDs; the others come in
        // LUID order.
        std::vector<AdapterCandidate> candidates;
        // Indices into candidates in the order to try them, limited to the requested adapters.
        std::vector<size_t> attempts;
        std::optional<AdapterRequest> requested;
    };

    [[nodiscard]] AdapterSelection SelectAdapters(std::vector<AdapterCandidate> candidates,
                                                  std::optional<AdapterRequest> requested = {});

    // Explains why no attempt produced a device. The role names the device in the message, such
    // as "offscreen device".
    [[nodiscard]] RhiError DescribeSelectionFailure(const AdapterSelection& selection,
                                                    std::string_view deviceRole);

    // Calls `create` with the AdapterId of each attempt in order and returns the first device. A
    // rejection is recorded on its candidate before the next attempt; a backend error ends the
    // selection. `create` returns std::variant<Device, AdapterRejection, RhiError>.
    template <typename Device, typename Create>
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
