#pragma once

#include <origo/profiling/Definition.h>

#include <span>
#include <type_traits>
#include <vector>

namespace origo::profiling
{
    enum class ValueType
    {
        Ticks,
        Unsigned,
        Signed,
        Real,
        Boolean
    };

    struct Entry
    {
        Metadata metadata;
        ValueType type;
    };

    // Finish registration before sharing the dictionary. Keep it alive through the last block.
    class Dictionary
    {
    public:
        explicit Dictionary(uint32_t capacity);
        Dictionary(const Dictionary&) = delete;
        Dictionary& operator=(const Dictionary&) = delete;

        template <const auto& Spec> [[nodiscard]] auto Register() noexcept
        {
            using T = typename std::remove_cvref_t<decltype(Spec)>::Value;
            constexpr Entry entry{Spec.metadata, TypeOf<T>()};
            const auto [index, status] = Insert(entry);
            return Id<T>{status == DefinitionStatus::Ready ? this : nullptr, index, status};
        }

        [[nodiscard]] std::span<const Entry> Entries() const noexcept { return m_Entries; }
        [[nodiscard]] uint64_t Rejected() const noexcept { return m_Rejected; }

    private:
        template <typename T> static consteval ValueType TypeOf()
        {
            if constexpr (std::same_as<T, void>)
            {
                return ValueType::Ticks;
            }
            else if constexpr (std::same_as<T, uint64_t>)
            {
                return ValueType::Unsigned;
            }
            else if constexpr (std::same_as<T, int64_t>)
            {
                return ValueType::Signed;
            }
            else if constexpr (std::same_as<T, double>)
            {
                return ValueType::Real;
            }
            else
            {
                static_assert(std::same_as<T, bool>);
                return ValueType::Boolean;
            }
        }

        struct Resolution
        {
            uint32_t index;
            DefinitionStatus status;
        };

        Resolution Insert(const Entry& entry) noexcept;

        std::vector<Entry> m_Entries;
        uint32_t m_Capacity;
        uint64_t m_Rejected = 0;
    };
}
