#pragma once

#include <concepts>
#include <type_traits>

namespace origo::core
{
    // Find the opt-in in the enum's namespace via argument-dependent lookup.
    template <typename Enum>
    inline constexpr bool kEnableEnumFlags = requires {
        { EnableEnumFlags(std::type_identity<Enum>{}) } -> std::same_as<std::true_type>;
    };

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

// Invoke in the enum's namespace to opt in and define the bitwise operators.
#define ORIGO_DEFINE_ENUM_FLAG_OPERATORS(EnumType)                                                 \
    constexpr ::std::true_type EnableEnumFlags(::std::type_identity<EnumType>) noexcept            \
    {                                                                                              \
        return {};                                                                                 \
    }                                                                                              \
    constexpr EnumType operator|(EnumType lhs, EnumType rhs) noexcept                              \
    {                                                                                              \
        return ::origo::core::CombineFlags(lhs, rhs);                                              \
    }                                                                                              \
    constexpr EnumType operator&(EnumType lhs, EnumType rhs) noexcept                              \
    {                                                                                              \
        return ::origo::core::IntersectFlags(lhs, rhs);                                            \
    }
