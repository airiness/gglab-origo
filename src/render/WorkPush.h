#pragma once

#include <origo/core/Bytes.h>

#include <cstdint>
#include <span>

namespace origo::render::detail
{
    // A kernel with an auxiliary output can append one binding block. Ordinary
    // pipelines receive only their own reflected constants, including their padding.
    template <typename Indices> struct WorkPush
    {
        Indices indices;
        uint32_t data = 0;
        uint32_t count = 0;
        uint32_t parameter = 0;
        uint32_t padding = 0;

        [[nodiscard]] std::span<const std::byte> Bytes(bool extended) const
        {
            return extended ? core::Bytes(*this) : core::Bytes(indices);
        }
    };
}
