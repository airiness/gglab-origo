#pragma once

#include <cstddef>
#include <memory>
#include <span>

namespace origo::core
{
    // Borrows the complete object representation, including padding, for the object's lifetime.
    template <typename T> [[nodiscard]] std::span<const std::byte> Bytes(const T& object) noexcept
    {
        return std::as_bytes(std::span{std::addressof(object), 1});
    }
}
