#pragma once

#include <concepts>
#include <cstdint>
#include <limits>
#include <string_view>
#include <variant>

namespace origo::profiling
{
    enum class Kind
    {
        Scope,
        Count,
        Gauge,
        Flag
    };

    enum class Aggregation
    {
        Distribution,
        Sum,
        Last,
        Peak,
        Raw
    };

    struct Metadata
    {
        std::string_view producer;
        std::string_view key;
        uint32_t version;
        Kind kind;
        std::string_view unit;
        std::string_view meaning;
        std::string_view domain;
        std::string_view source;
        Aggregation aggregation;
        std::string_view availability;

        bool operator==(const Metadata&) const = default;
    };

    template <typename T>
    concept CounterType = std::same_as<T, uint64_t> || std::same_as<T, int64_t> ||
                          std::same_as<T, double> || std::same_as<T, bool>;

    // Register a constexpr definition once. Only its dictionary-local ID reaches the writer.
    template <typename T = void>
        requires(std::same_as<T, void> || CounterType<T>)
    struct Definition
    {
        using Value = T;
        Metadata metadata;
    };

    enum class DefinitionStatus
    {
        Invalid,
        Ready,
        Conflict,
        Full
    };

    class Dictionary;

    template <typename T> class Id
    {
    public:
        constexpr Id() = default;

        [[nodiscard]] DefinitionStatus Status() const noexcept { return m_Status; }
        [[nodiscard]] uint32_t Index() const noexcept { return m_Index; }
        [[nodiscard]] const Dictionary* Owner() const noexcept { return m_Owner; }

    private:
        friend class Dictionary;

        Id(const Dictionary* owner, uint32_t index, DefinitionStatus status) noexcept
            : m_Owner(owner), m_Index(index), m_Status(status)
        {
        }

        const Dictionary* m_Owner = nullptr;
        uint32_t m_Index = 0;
        DefinitionStatus m_Status = DefinitionStatus::Invalid;
    };

    using ScopeId = Id<void>;
    template <CounterType T> using CounterId = Id<T>;

    enum class Unavailable
    {
        Missing,
        Overflow
    };

    using CounterValue = std::variant<uint64_t, int64_t, double, bool, Unavailable>;

    // For producer-local totals. Once an input overflows, a later add cannot restore a valid sum.
    class Count
    {
    public:
        void Add(uint64_t amount) noexcept
        {
            if (amount > (std::numeric_limits<uint64_t>::max)() - m_Total)
            {
                m_Overflow = true;
                return;
            }
            m_Total += amount;
        }

        void MarkOverflow() noexcept { m_Overflow = true; }
        [[nodiscard]] bool Overflowed() const noexcept { return m_Overflow; }
        [[nodiscard]] CounterValue Value() const noexcept
        {
            return m_Overflow ? CounterValue{Unavailable::Overflow} : CounterValue{m_Total};
        }

    private:
        uint64_t m_Total = 0;
        bool m_Overflow = false;
    };
}
