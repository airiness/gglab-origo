#pragma once

#include <origo/profiling/Definition.h>

#include <type_traits>

namespace origo::profiling
{
    namespace detail
    {
        // Type erasure keeps producers independent of storage, clock and Runtime linkage.
        struct Writer
        {
            virtual uint32_t BeginScope(uint64_t generation, ScopeId id) noexcept = 0;
            virtual void EndScope(uint64_t generation, uint32_t index) noexcept = 0;
            virtual CounterValue* ReserveCounter(uint64_t generation, const Dictionary* owner,
                                                 uint32_t index) noexcept = 0;

        protected:
            ~Writer() = default;
        };

        inline constexpr uint32_t kInactive = UINT32_MAX;
    }

    // A borrow for one operation on the recorder's thread. Never retain it past the recorder.
    class Context
    {
    public:
        constexpr Context() = default;

        [[nodiscard]] bool ScopesEnabled() const noexcept { return m_Scopes != nullptr; }
        [[nodiscard]] bool CountersEnabled() const noexcept { return m_Counters != nullptr; }

        template <CounterType T, typename Read>
            requires(std::is_nothrow_invocable_v<Read&> &&
                     (std::same_as<std::invoke_result_t<Read&>, T> ||
                      std::same_as<std::invoke_result_t<Read&>, Unavailable> ||
                      (std::same_as<T, uint64_t> &&
                       std::same_as<std::invoke_result_t<Read&>, Count>)))
        void Write(CounterId<T> id, Read&& read) const noexcept
        {
            if (!m_Counters)
            {
                return;
            }
            // The value expression must be a non-throwing read, never a reentrant recording call.
            if (auto* slot = m_Counters->ReserveCounter(m_Generation, id.Owner(), id.Index()))
            {
                if constexpr (std::same_as<std::invoke_result_t<Read&>, Count>)
                {
                    *slot = read().Value();
                }
                else
                {
                    *slot = read();
                }
            }
        }

    private:
        friend class Recorder;
        friend class Scope;

        Context(detail::Writer* scopes, detail::Writer* counters, uint64_t generation) noexcept
            : m_Scopes(scopes), m_Counters(counters), m_Generation(generation)
        {
        }

        detail::Writer* m_Scopes = nullptr;
        detail::Writer* m_Counters = nullptr;
        uint64_t m_Generation = 0;
    };

    class Scope
    {
    public:
        template <typename Resolve>
            requires(std::is_nothrow_invocable_v<Resolve&> &&
                     std::same_as<std::invoke_result_t<Resolve&>, ScopeId>)
        Scope(Context context, Resolve&& resolve) noexcept
            : m_Writer(context.m_Scopes), m_Generation(context.m_Generation)
        {
            if (m_Writer)
            {
                m_Index = m_Writer->BeginScope(m_Generation, resolve());
            }
        }

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

        ~Scope() noexcept
        {
            if (m_Index != detail::kInactive)
            {
                m_Writer->EndScope(m_Generation, m_Index);
            }
        }

    private:
        detail::Writer* m_Writer;
        uint64_t m_Generation;
        uint32_t m_Index = detail::kInactive;
    };
}

// Define ORIGO_DISABLE_PROFILING on the producer target to remove even the context expression.
// Keep the same signatures and business types in both builds.
#if defined(ORIGO_DISABLE_PROFILING)
#define ORIGO_PROFILE_SCOPE(context, id) ((void)0)
#define ORIGO_PROFILE_COUNTER(context, id, ...) ((void)0)
#else
#define ORIGO_PROFILE_JOIN_IMPL(a, b) a##b
#define ORIGO_PROFILE_JOIN(a, b) ORIGO_PROFILE_JOIN_IMPL(a, b)
#define ORIGO_PROFILE_SCOPE(context, id)                                                           \
    const ::origo::profiling::Scope ORIGO_PROFILE_JOIN(origoProfileScope, __LINE__)                \
    {                                                                                              \
        (context), [&]() noexcept(noexcept(id)) { return (id); }                                   \
    }
#define ORIGO_PROFILE_COUNTER(context, id, ...)                                                    \
    do                                                                                             \
    {                                                                                              \
        if (const auto origoProfileContext = (context); origoProfileContext.CountersEnabled())     \
        {                                                                                          \
            origoProfileContext.Write((id), [&]() noexcept(noexcept((__VA_ARGS__)))                \
                                      { return (__VA_ARGS__); });                                  \
        }                                                                                          \
    } while (false)
#endif
