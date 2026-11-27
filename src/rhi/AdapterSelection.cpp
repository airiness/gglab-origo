#include <origo/rhi/AdapterSelection.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <tuple>

namespace origo::rhi
{
    namespace
    {
        constexpr std::array<size_t, 4> kUuidGroupStarts{4, 6, 8, 10};
        constexpr std::string_view kLuidPrefix = "luid:";

        bool Matches(const AdapterInfo& adapter, const AdapterRequest& request)
        {
            if (const auto* uuid = std::get_if<AdapterUuid>(&request))
            {
                return adapter.deviceUuid == *uuid;
            }
            return adapter.deviceLuid == std::get<AdapterLuid>(request);
        }

        // A dash precedes each byte that starts a new group.
        template <size_t Size, size_t Dashes>
        std::optional<std::array<uint8_t, Size>>
        ParseBytes(std::string_view text, const std::array<size_t, Dashes>& groupStarts)
        {
            if (text.size() != 2 * Size + Dashes)
            {
                return {};
            }
            std::array<uint8_t, Size> bytes{};
            size_t offset = 0;
            for (size_t index = 0; index < bytes.size(); ++index)
            {
                if (std::ranges::find(groupStarts, index) != groupStarts.end() &&
                    text[offset++] != '-')
                {
                    return {};
                }
                const char* start = text.data() + offset;
                const auto [end, error] = std::from_chars(start, start + 2, bytes[index], 16);
                if (error != std::errc{} || end != start + 2)
                {
                    return {};
                }
                offset += 2;
            }
            return bytes;
        }
    }

    std::string FormatAdapterUuid(const AdapterUuid& uuid)
    {
        std::string text;
        for (size_t i = 0; i < uuid.size(); ++i)
        {
            if (std::ranges::find(kUuidGroupStarts, i) != kUuidGroupStarts.end())
            {
                text += '-';
            }
            text += std::format("{:02x}", uuid[i]);
        }
        return text;
    }

    std::string FormatAdapterLuid(const AdapterLuid& luid)
    {
        std::string text;
        for (const uint8_t byte : luid)
        {
            text += std::format("{:02x}", byte);
        }
        return text;
    }

    std::optional<AdapterRequest> ParseAdapterRequest(std::string_view text)
    {
        if (text.starts_with(kLuidPrefix))
        {
            if (auto luid = ParseBytes<8>(text.substr(kLuidPrefix.size()), std::array<size_t, 0>{}))
            {
                return *luid;
            }
            return {};
        }
        if (auto uuid = ParseBytes<16>(text, kUuidGroupStarts))
        {
            return *uuid;
        }
        return {};
    }

    std::string FormatAdapterRequest(const AdapterRequest& request)
    {
        if (const auto* uuid = std::get_if<AdapterUuid>(&request))
        {
            return FormatAdapterUuid(*uuid);
        }
        return std::string(kLuidPrefix) + FormatAdapterLuid(std::get<AdapterLuid>(request));
    }

    AdapterSelection SelectAdapters(std::vector<AdapterCandidate> candidates,
                                    std::optional<AdapterRequest> requested)
    {
        std::ranges::stable_sort(candidates, {},
                                 [](const AdapterCandidate& candidate)
                                 {
                                     const auto& adapter = candidate.adapter;
                                     // The LUID orders only adapters without a UUID.
                                     const auto luid = adapter.deviceUuid
                                                           ? std::optional<AdapterLuid>{}
                                                           : adapter.deviceLuid;
                                     return std::tuple(adapter.kind, adapter.deviceUuid, luid);
                                 });
        AdapterSelection selection{std::move(candidates), {}, requested};
        const auto matches =
            requested
                ? std::ranges::count_if(selection.candidates, [&](const AdapterCandidate& candidate)
                                        { return Matches(candidate.adapter, *requested); })
                : 0;
        if (requested && std::holds_alternative<AdapterLuid>(*requested) && matches > 1)
        {
            return selection;
        }
        for (size_t index = 0; index < selection.candidates.size(); ++index)
        {
            const auto& candidate = selection.candidates[index];
            if (requested && !Matches(candidate.adapter, *requested))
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
        const auto& requested = *selection.requested;
        const char* identity = std::holds_alternative<AdapterUuid>(requested) ? "UUID" : "LUID";
        const auto matches =
            std::ranges::count_if(selection.candidates, [&](const AdapterCandidate& candidate)
                                  { return Matches(candidate.adapter, requested); });
        if (matches == 0)
        {
            return {
                "adapter selection", std::format("requested adapter {} not found", identity), {}};
        }
        if (std::holds_alternative<AdapterLuid>(requested) && matches > 1)
        {
            return {
                "adapter selection", "requested adapter LUID matches more than one adapter", {}};
        }
        return {"adapter selection",
                std::format("requested adapter does not meet the {} requirements", deviceRole),
                {}};
    }
}
