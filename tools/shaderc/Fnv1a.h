#pragma once

#include <cstdint>

namespace origo::shaderc
{
    inline constexpr std::uint64_t kFnv1aOffsetBasis = 14695981039346656037ull;
    inline constexpr std::uint64_t kFnv1aPrime = 1099511628211ull;

    inline void AppendFnv1aByte(std::uint64_t& hash, unsigned char byte)
    {
        hash = (hash ^ byte) * kFnv1aPrime;
    }
}
