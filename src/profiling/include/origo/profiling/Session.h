#pragma once

#include <origo/profiling/Recorder.h>

namespace origo::profiling
{
    // Durable identity for a producer result. Never carry a Context across a call boundary.
    struct OperationKey
    {
        uint64_t run;
        uint64_t dictionary;
        uint64_t operation;
        bool operator==(const OperationKey&) const = default;
    };

    struct OperationBlock
    {
        OperationKey key;
        Block records;
    };

    // One host thread. An operation takes a snapshot of the switches. A change affects the next
    // Begin only. Existing keys remain interpretable even while new sampling is off.
    class Session
    {
    public:
        Session(uint64_t run, uint64_t generation, uint32_t definitions, uint32_t scopes,
                uint32_t counters, Clock clock = Clock::Steady());

        [[nodiscard]] Dictionary& Definitions() noexcept { return m_Definitions; }
        [[nodiscard]] const Entry* Resolve(OperationKey key, uint32_t index) const noexcept;
        void Select(Sampling sampling) noexcept { m_Next = sampling; }
        [[nodiscard]] bool Enabled() const noexcept { return m_Next.scopes || m_Next.counters; }
        [[nodiscard]] Context Begin(uint64_t operation) noexcept;
        [[nodiscard]] std::optional<OperationBlock> Finish() noexcept;

    private:
        uint64_t m_Run;
        uint64_t m_Generation;
        Dictionary m_Definitions;
        Recorder m_Writer;
        Sampling m_Next{};
    };
}
