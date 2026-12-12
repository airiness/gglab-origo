#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace origo::core
{
    inline constexpr std::uint64_t kFnv1aOffsetBasis = 14695981039346656037ull;

    constexpr void AppendFnv1aByte(std::uint64_t& hash, unsigned char byte) noexcept
    {
        constexpr std::uint64_t kPrime = 1099511628211ull;
        hash = (hash ^ byte) * kPrime;
    }

    constexpr void AppendFnv1aBytes(std::uint64_t& hash, std::span<const std::byte> bytes) noexcept
    {
        for (const auto byte : bytes)
        {
            AppendFnv1aByte(hash, std::to_integer<unsigned char>(byte));
        }
    }

    constexpr void AppendFnv1aLittleEndian64(std::uint64_t& hash, std::uint64_t value) noexcept
    {
        for (unsigned shift = 0; shift < 64; shift += 8)
        {
            AppendFnv1aByte(hash, static_cast<unsigned char>(value >> shift));
        }
    }
}
