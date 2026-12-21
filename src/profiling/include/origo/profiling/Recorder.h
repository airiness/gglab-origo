#pragma once

#include <origo/profiling/Context.h>
#include <origo/profiling/Dictionary.h>

#include <atomic>
#include <memory>
#include <optional>
#include <thread>

namespace origo::profiling
{
    struct Clock
    {
        void* state;
        uint64_t (*read)(void*) noexcept;
        uint64_t ticksPerSecond;

        [[nodiscard]] static Clock Steady() noexcept;
    };

    struct Sampling
    {
        bool scopes = false;
        bool counters = false;
    };

    inline constexpr uint32_t kNoScope = UINT32_MAX;

    struct ScopeRecord
    {
        uint32_t definition;
        uint32_t parent;
        uint64_t begin;
        uint64_t end = 0;
        uint64_t childTicks = 0;
        bool validTime = true;
        bool complete = true;

        [[nodiscard]] std::optional<uint64_t> ElapsedTicks() const noexcept;
        [[nodiscard]] std::optional<uint64_t> SelfTicks() const noexcept;
    };

    struct CounterRecord
    {
        uint32_t definition;
        uint32_t scope;
        CounterValue value;
    };

    struct Diagnostics
    {
        uint64_t clockReads = 0;
        uint64_t droppedScopes = 0;
        uint64_t droppedCounters = 0;
        uint64_t invalidDefinitions = 0;
        uint64_t invalidTimes = 0;
        bool invalidNesting = false;
    };

    // A read-only view until the next Begin. Synchronize with the reader before reusing the writer.
    struct Block
    {
        const Dictionary* dictionary;
        std::thread::id thread;
        uint64_t operation;
        uint64_t ticksPerSecond;
        Sampling sampling;
        std::span<const ScopeRecord> scopes;
        std::span<const CounterRecord> counters;
        Diagnostics diagnostics;
    };

    // Construct one recorder per writing thread. Only construction reserves storage.
    class Recorder final : private detail::Writer
    {
    public:
        Recorder(const Dictionary& dictionary, uint32_t scopeCapacity, uint32_t counterCapacity,
                 Clock clock = Clock::Steady());

        [[nodiscard]] Context Begin(uint64_t operation, Sampling sampling) noexcept;
        [[nodiscard]] std::optional<Block> Finish() noexcept;
        // Lifetime totals include rejected writes outside an operation.
        [[nodiscard]] uint64_t WrongThreadUses() const noexcept;
        [[nodiscard]] uint64_t StaleUses() const noexcept { return m_StaleUses; }

    private:
        bool OnOwnerThread() noexcept;
        bool Accept(uint64_t generation) noexcept;
        uint64_t ReadClock() noexcept;
        uint32_t BeginScope(uint64_t generation, ScopeId id) noexcept override;
        void EndScope(uint64_t generation, uint32_t index) noexcept override;
        CounterValue* ReserveCounter(uint64_t generation, const Dictionary* owner,
                                     uint32_t index) noexcept override;

        const Dictionary& m_Dictionary;
        const std::thread::id m_Thread;
        const Clock m_Clock;
        const uint32_t m_ScopeCapacity;
        const uint32_t m_CounterCapacity;
        std::unique_ptr<ScopeRecord[]> m_Scopes;
        std::unique_ptr<CounterRecord[]> m_Counters;
        std::atomic<uint64_t> m_WrongThreadUses{0};
        uint64_t m_StaleUses = 0;
        uint64_t m_Generation = 0;
        uint64_t m_Operation = 0;
        Sampling m_Sampling;
        Diagnostics m_Diagnostics;
        uint32_t m_ScopeCount = 0;
        uint32_t m_CounterCount = 0;
        uint32_t m_Top = kNoScope;
        uint64_t m_SkippedDepth = 0;
        uint64_t m_LastTick = 0;
        bool m_ClockRegressed = false;
        bool m_Active = false;
    };
}
