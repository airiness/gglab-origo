#include <origo/profiling/Recorder.h>

#include <origo/core/CheckedArithmetic.h>

#include <chrono>
#include <stdexcept>

namespace origo::profiling
{
    namespace
    {
        constexpr uint32_t kSkippedScope = UINT32_MAX - 1;

        void Increment(uint64_t& count) noexcept
        {
            if (count != UINT64_MAX)
            {
                ++count;
            }
        }

        uint64_t ReadSteady(void*) noexcept
        {
            using namespace std::chrono;
            return static_cast<uint64_t>(
                duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
        }
    }

    Clock Clock::Steady() noexcept
    {
        return {nullptr, ReadSteady, 1'000'000'000};
    }

    std::optional<uint64_t> ScopeRecord::ElapsedTicks() const noexcept
    {
        if (!validTime || end < begin)
        {
            return std::nullopt;
        }
        return end - begin;
    }

    std::optional<uint64_t> ScopeRecord::SelfTicks() const noexcept
    {
        const auto elapsed = ElapsedTicks();
        if (!complete || !elapsed || *elapsed < childTicks)
        {
            return std::nullopt;
        }
        return *elapsed - childTicks;
    }

    Recorder::Recorder(const Dictionary& dictionary, uint32_t scopeCapacity,
                       uint32_t counterCapacity, Clock clock)
        : m_Dictionary(dictionary), m_Thread(std::this_thread::get_id()), m_Clock(clock),
          m_ScopeCapacity(scopeCapacity), m_CounterCapacity(counterCapacity)
    {
        if (!clock.read || !clock.ticksPerSecond || scopeCapacity > kSkippedScope)
        {
            throw std::invalid_argument("Invalid profiling clock or scope capacity");
        }
        if (scopeCapacity)
        {
            m_Scopes = std::make_unique<ScopeRecord[]>(scopeCapacity);
        }
        if (counterCapacity)
        {
            m_Counters = std::make_unique<CounterRecord[]>(counterCapacity);
        }
    }

    uint64_t Recorder::WrongThreadUses() const noexcept
    {
        return m_WrongThreadUses.load(std::memory_order_relaxed);
    }

    bool Recorder::OnOwnerThread() noexcept
    {
        if (std::this_thread::get_id() == m_Thread)
        {
            return true;
        }
        auto count = WrongThreadUses();
        while (count != UINT64_MAX && !m_WrongThreadUses.compare_exchange_weak(
                                          count, count + 1, std::memory_order_relaxed))
        {
        }
        return false;
    }

    bool Recorder::Accept(uint64_t generation) noexcept
    {
        if (!OnOwnerThread())
        {
            return false;
        }
        if (m_Active && generation == m_Generation)
        {
            return true;
        }
        Increment(m_StaleUses);
        return false;
    }

    Context Recorder::Begin(uint64_t operation, Sampling sampling) noexcept
    {
        if ((!sampling.scopes && !sampling.counters) || !OnOwnerThread() || m_Active ||
            m_Generation == UINT64_MAX)
        {
            return {};
        }
        ++m_Generation;
        m_Operation = operation;
        m_Sampling = sampling;
        m_Diagnostics = {};
        m_ScopeCount = 0;
        m_CounterCount = 0;
        m_Top = kNoScope;
        m_SkippedDepth = 0;
        m_LastTick = 0;
        m_ClockRegressed = false;
        m_Active = true;
        return {sampling.scopes ? this : nullptr, sampling.counters ? this : nullptr, m_Generation};
    }

    std::optional<Block> Recorder::Finish() noexcept
    {
        if (!OnOwnerThread() || !m_Active)
        {
            return std::nullopt;
        }
        m_Active = false;
        if (m_Top != kNoScope || m_SkippedDepth || m_Diagnostics.invalidNesting)
        {
            // A missing or out-of-order destructor invalidates the stack and every attached index.
            m_Diagnostics.invalidNesting = true;
            m_Diagnostics.droppedScopes =
                core::TryAdd(m_Diagnostics.droppedScopes, m_ScopeCount).value_or(UINT64_MAX);
            m_Diagnostics.droppedCounters =
                core::TryAdd(m_Diagnostics.droppedCounters, m_CounterCount).value_or(UINT64_MAX);
            m_ScopeCount = 0;
            m_CounterCount = 0;
        }
        return Block{&m_Dictionary,
                     m_Thread,
                     m_Operation,
                     m_Clock.ticksPerSecond,
                     m_Sampling,
                     {m_Scopes.get(), m_ScopeCount},
                     {m_Counters.get(), m_CounterCount},
                     m_Diagnostics};
    }

    uint64_t Recorder::ReadClock() noexcept
    {
        Increment(m_Diagnostics.clockReads);
        const auto tick = m_Clock.read(m_Clock.state);
        // A backwards step between siblings can leave both durations positive but overlapping.
        // Reject timings ending after that step until the next operation.
        m_ClockRegressed |= tick < m_LastTick;
        m_LastTick = tick;
        return tick;
    }

    uint32_t Recorder::BeginScope(uint64_t generation, ScopeId id) noexcept
    {
        if (!Accept(generation))
        {
            return detail::kInactive;
        }
        if (id.Owner() != &m_Dictionary || m_SkippedDepth || m_ScopeCount == m_ScopeCapacity)
        {
            if (id.Owner() != &m_Dictionary)
            {
                Increment(m_Diagnostics.invalidDefinitions);
            }
            if (m_Top != kNoScope)
            {
                m_Scopes[m_Top].complete = false;
            }
            // Suppress the entire subtree. Never reparent a sample to a retained ancestor.
            Increment(m_Diagnostics.droppedScopes);
            Increment(m_SkippedDepth);
            return kSkippedScope;
        }
        const auto index = m_ScopeCount++;
        m_Scopes[index] = {id.Index(), m_Top, ReadClock()};
        m_Top = index;
        return index;
    }

    void Recorder::EndScope(uint64_t generation, uint32_t index) noexcept
    {
        if (!Accept(generation))
        {
            return;
        }
        if (index == kSkippedScope && m_SkippedDepth)
        {
            --m_SkippedDepth;
            return;
        }
        if (m_Top != index || m_SkippedDepth)
        {
            m_Diagnostics.invalidNesting = true;
            return;
        }
        auto& record = m_Scopes[index];
        record.end = ReadClock();
        m_Top = record.parent;
        const auto elapsed = record.ElapsedTicks();
        if (m_ClockRegressed || !elapsed || *elapsed < record.childTicks)
        {
            record.validTime = false;
            Increment(m_Diagnostics.invalidTimes);
        }
        if (m_Top != kNoScope)
        {
            auto& parent = m_Scopes[m_Top];
            const auto total = core::TryAdd(parent.childTicks, elapsed.value_or(0));
            if (!record.validTime || !total || record.begin < parent.begin)
            {
                parent.complete = false;
            }
            else
            {
                parent.childTicks = *total;
                parent.complete &= record.complete;
            }
        }
    }

    CounterValue* Recorder::ReserveCounter(uint64_t generation, const Dictionary* owner,
                                           uint32_t index) noexcept
    {
        if (!Accept(generation))
        {
            return nullptr;
        }
        if (owner != &m_Dictionary || m_SkippedDepth || m_CounterCount == m_CounterCapacity)
        {
            if (owner != &m_Dictionary)
            {
                Increment(m_Diagnostics.invalidDefinitions);
            }
            Increment(m_Diagnostics.droppedCounters);
            return nullptr;
        }
        auto& record = m_Counters[m_CounterCount++];
        record.definition = index;
        record.scope = m_Top;
        return &record.value;
    }
}
