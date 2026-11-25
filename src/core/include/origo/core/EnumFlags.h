#pragma once

#include <type_traits>

namespace origo::core
{
    // Specialize for enums whose values represent a bit mask.
    template <typename Enum> inline constexpr bool kEnableEnumFlags = false;

    template <typename Enum>
    concept EnumFlags = std::is_enum_v<Enum> && kEnableEnumFlags<Enum>;

    template <typename Enum>
        requires EnumFlags<Enum>
    [[nodiscard]] constexpr Enum CombineFlags(Enum lhs, Enum rhs) noexcept
    {
        using Underlying = std::underlying_type_t<Enum>;
        return static_cast<Enum>(static_cast<Underlying>(lhs) | static_cast<Underlying>(rhs));
    }

    template <typename Enum>
        requires EnumFlags<Enum>
    [[nodiscard]] constexpr Enum IntersectFlags(Enum lhs, Enum rhs) noexcept
    {
        using Underlying = std::underlying_type_t<Enum>;
        return static_cast<Enum>(static_cast<Underlying>(lhs) & static_cast<Underlying>(rhs));
    }

    template <typename Enum>
        requires EnumFlags<Enum>
    [[nodiscard]] constexpr bool HasAnyFlags(Enum value, Enum mask) noexcept
    {
        return core::IntersectFlags(value, mask) != Enum{};
    }
}

// Invoke in the enum's namespace after specializing kEnableEnumFlags.
#define ORIGO_DEFINE_ENUM_FLAG_OPERATORS(EnumType)                                                 \
    constexpr EnumType operator|(EnumType lhs, EnumType rhs) noexcept                              \
    {                                                                                              \
        return ::origo::core::CombineFlags(lhs, rhs);                                              \
    }                                                                                              \
    constexpr EnumType operator&(EnumType lhs, EnumType rhs) noexcept                              \
    {                                                                                              \
        return ::origo::core::IntersectFlags(lhs, rhs);                                            \
    }
