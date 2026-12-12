#pragma once

#include <cstdint>
#include <limits>
#include <optional>

namespace origo::core
{
    [[nodiscard]] constexpr std::optional<std::uint64_t> TryAdd(std::uint64_t left,
                                                                std::uint64_t right) noexcept
    {
        if (right > (std::numeric_limits<std::uint64_t>::max)() - left)
        {
            return std::nullopt;
        }
        return left + right;
    }

    [[nodiscard]] constexpr std::optional<std::uint64_t> TryMultiply(std::uint64_t left,
                                                                     std::uint64_t right) noexcept
    {
        if (left != 0 && right > (std::numeric_limits<std::uint64_t>::max)() / left)
        {
            return std::nullopt;
        }
        return left * right;
    }

    [[nodiscard]] constexpr std::optional<std::uint64_t>
    TryAlignUp(std::uint64_t value, std::uint64_t alignment) noexcept
    {
        if (alignment == 0)
        {
            return std::nullopt;
        }
        const auto remainder = value % alignment;
        return TryAdd(value, remainder == 0 ? 0 : alignment - remainder);
    }

    // The offset is relative to the containing range. An empty range may start at the end.
    [[nodiscard]] constexpr bool ContainsByteRange(std::uint64_t capacityBytes,
                                                   std::uint64_t offsetBytes,
                                                   std::uint64_t sizeBytes) noexcept
    {
        return offsetBytes <= capacityBytes && sizeBytes <= capacityBytes - offsetBytes;
    }
}
