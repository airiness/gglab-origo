#include <origo/profiling/Recorder.h>
#include <origo/profiling/Session.h>

#include "AllocationProbe.h"
#include "Definitions.h"
#include <origo/core/Require.h>

#include <iostream>
#include <new>
#include <stdexcept>

namespace
{
    using namespace origo::profiling;
    using namespace origo::profiling::test;
    using origo::core::Require;

    constexpr Sampling kBoth{true, true};
    constexpr Sampling kCpu{true, false};
    constexpr Sampling kCounters{false, true};

    struct FakeClock
    {
        std::span<const uint64_t> ticks;
        size_t reads = 0;

        static uint64_t Read(void* state) noexcept
        {
            auto& clock = *static_cast<FakeClock*>(state);
            const auto index = clock.reads++;
            return index < clock.ticks.size() ? clock.ticks[index] : UINT64_MAX;
        }

        Clock Get() noexcept { return {this, Read, 10'000'000}; }
    };

    constexpr auto kConflict = []
    {
        auto other = kBytes;
        other.metadata.unit = "items";
        return other;
    }();
    constexpr auto kNewVersion = []
    {
        auto other = kConflict;
        other.metadata.version = 2;
        return other;
    }();
    constexpr auto kOtherProducer = []
    {
        auto other = kBytes;
        other.metadata.producer = "another";
        return other;
    }();
    constexpr Definition<double> kWrongType{kBytes.metadata};
    constexpr Definition<double> kRealBalance{kBalance.metadata};

    void CheckDictionary()
    {
        Dictionary dictionary(4);
        const auto bytes = dictionary.Register<kBytes>();
        Require(bytes.Status() == DefinitionStatus::Ready && bytes.Index() == 0, "first ID");
        Require(dictionary.Register<kConflict>().Status() == DefinitionStatus::Conflict,
                "conflicting units");
        Require(dictionary.Register<kWrongType>().Status() == DefinitionStatus::Invalid,
                "incompatible semantic and type");
        Require(dictionary.Register<kNewVersion>().Index() == 1, "independent version");
        Require(dictionary.Register<kOtherProducer>().Index() == 2, "independent producer");
        Require(dictionary.Register<kBalance>().Index() == 3, "last slot");
        Require(dictionary.Register<kRealBalance>().Status() == DefinitionStatus::Conflict,
                "same key with changed numeric type");
        Require(dictionary.Register<kFull>().Status() == DefinitionStatus::Full,
                "dictionary exhausted");
        Require(dictionary.Register<kBytes>().Index() == bytes.Index() &&
                    dictionary.Entries().size() == 4 && dictionary.Rejected() == 4 &&
                    dictionary.Entries()[0].metadata == kBytes.metadata &&
                    dictionary.Entries()[3].type == ValueType::Signed,
                "existing definitions survive");
    }

    void ReturnEarly(Context context, ScopeId work)
    {
        ORIGO_PROFILE_SCOPE(context, work);
        if (context.ScopesEnabled())
        {
            return;
        }
        throw std::logic_error("expected active scope");
    }

    void CheckTree()
    {
        Dictionary dictionary(3);
        const auto work = dictionary.Register<kWork>();
        const auto wait = dictionary.Register<kWait>();
        const auto bytes = dictionary.Register<kBytes>();
        constexpr uint64_t kTicks[]{100, 110, 150, 160, 170, 180, 210, 240};
        FakeClock clock{kTicks};
        Recorder recorder(dictionary, 4, 1, clock.Get());
        const auto context = recorder.Begin(17, kBoth);
        {
            ORIGO_PROFILE_SCOPE(context, work);
            ReturnEarly(context, work);
            {
                ORIGO_PROFILE_SCOPE(context, work);
                ORIGO_PROFILE_COUNTER(context, bytes, uint64_t{12});
                ORIGO_PROFILE_SCOPE(context, wait);
            }
        }
        const auto block = recorder.Finish().value();
        Require(block.dictionary == &dictionary && block.operation == 17 &&
                    block.ticksPerSecond == 10'000'000 && block.scopes.size() == 4 &&
                    block.counters.size() == 1 && block.diagnostics.droppedScopes == 0 &&
                    block.diagnostics.clockReads == 8 && clock.reads == 8,
                "exact fit");
        const auto nodes = block.scopes;
        Require(nodes[0].parent == kNoScope && nodes[0].ElapsedTicks() == 140 &&
                    nodes[0].SelfTicks() == 50,
                "only direct children subtract from self");
        Require(nodes[1].parent == 0 && nodes[1].SelfTicks() == 40 && nodes[2].parent == 0 &&
                    nodes[2].SelfTicks() == 40 && nodes[3].definition == wait.Index() &&
                    nodes[3].parent == 2 && nodes[3].SelfTicks() == 10,
                "nested wait and early return");
        Require(block.counters[0].scope == 2 && block.counters[0].definition == bytes.Index(),
                "counter attached to its enclosing scope");
    }

    void CheckModes()
    {
        Dictionary dictionary(5);
        const auto work = dictionary.Register<kWork>();
        const auto bytes = dictionary.Register<kBytes>();
        const auto balance = dictionary.Register<kBalance>();
        const auto ratio = dictionary.Register<kRatio>();
        const auto full = dictionary.Register<kFull>();
        constexpr uint64_t kTicks[]{5, 5};
        FakeClock clock{kTicks};
        Recorder recorder(dictionary, 1, 7, clock.Get());
        int evaluated = 0;
        {
            const auto off = recorder.Begin(1, {});
            ORIGO_PROFILE_SCOPE(off, (++evaluated, work));
            ORIGO_PROFILE_COUNTER(off, bytes, (++evaluated, uint64_t{1}));
        }
        Require(!recorder.Finish() && !evaluated && !clock.reads, "off must do no work");
        const auto context = recorder.Begin(2, kCounters);
        {
            ORIGO_PROFILE_SCOPE(context, (++evaluated, work));
            ORIGO_PROFILE_COUNTER(context, bytes, UINT64_MAX);
            ORIGO_PROFILE_COUNTER(context, balance, INT64_MIN);
            ORIGO_PROFILE_COUNTER(context, ratio, 0.375);
            ORIGO_PROFILE_COUNTER(context, full, false);
            ORIGO_PROFILE_COUNTER(context, full, Unavailable::Missing);
            Count count;
            count.Add(UINT64_MAX - 1);
            count.Add(1);
            ORIGO_PROFILE_COUNTER(context, bytes, count);
            count.Add(1);
            count.Add(0);
            ORIGO_PROFILE_COUNTER(context, bytes, count);
        }
        const auto block = recorder.Finish().value();
        Require(!evaluated && !clock.reads && block.diagnostics.clockReads == 0 &&
                    block.operation == 2 && block.scopes.empty() && block.counters.size() == 7,
                "counters alone retain the operation without reading time");
        const auto values = block.counters;
        Require(values[0].scope == kNoScope && std::get<uint64_t>(values[0].value) == UINT64_MAX &&
                    std::get<int64_t>(values[1].value) == INT64_MIN &&
                    std::get<double>(values[2].value) == 0.375 &&
                    !std::get<bool>(values[3].value) &&
                    std::get<Unavailable>(values[4].value) == Unavailable::Missing &&
                    std::get<uint64_t>(values[5].value) == UINT64_MAX &&
                    std::get<Unavailable>(values[6].value) == Unavailable::Overflow,
                "lossless types, missing and overflow");
        {
            const auto cpu = recorder.Begin(3, kCpu);
            ORIGO_PROFILE_SCOPE(cpu, work);
            ORIGO_PROFILE_COUNTER(cpu, (++evaluated, bytes), (++evaluated, uint64_t{2}));
            ORIGO_PROFILE_COUNTER(context, bytes, uint64_t{42});
        }
        const auto next = recorder.Finish().value();
        Require(!evaluated && next.scopes.size() == 1 && next.scopes[0].SelfTicks() == 0 &&
                    next.counters.empty() && clock.reads == 2 && recorder.StaleUses() == 1,
                "CPU only, stale context and zero duration");
    }

    void CheckCapacity()
    {
        Dictionary dictionary(2);
        const auto work = dictionary.Register<kWork>();
        const auto bytes = dictionary.Register<kBytes>();
        constexpr uint64_t kTicks[]{100, 110, 150, 240};
        FakeClock clock{kTicks};
        Recorder recorder(dictionary, 2, 1, clock.Get());
        {
            const auto context = recorder.Begin(1, kBoth);
            ORIGO_PROFILE_SCOPE(context, work);
            ORIGO_PROFILE_COUNTER(context, bytes, uint64_t{1});
            ReturnEarly(context, work);
            ORIGO_PROFILE_COUNTER(context, bytes, uint64_t{2});
            ORIGO_PROFILE_SCOPE(context, work);
        }
        const auto block = recorder.Finish().value();
        Require(block.scopes.size() == 2 && block.scopes[0].ElapsedTicks() == 140 &&
                    !block.scopes[0].SelfTicks() && block.scopes[1].SelfTicks() == 40 &&
                    block.scopes[1].parent == 0 && block.diagnostics.droppedScopes == 1 &&
                    block.diagnostics.droppedCounters == 1 && clock.reads == 4 &&
                    block.counters.size() == 1 && std::get<uint64_t>(block.counters[0].value) == 1,
                "one short must preserve earlier records and flag incomplete self time");
        Recorder empty(dictionary, 0, 0, clock.Get());
        {
            const auto context = empty.Begin(2, kBoth);
            ORIGO_PROFILE_SCOPE(context, work);
            ORIGO_PROFILE_SCOPE(context, work);
            ORIGO_PROFILE_COUNTER(context, bytes, uint64_t{0});
        }
        const auto lost = empty.Finish().value();
        Require(lost.diagnostics.droppedScopes == 2 && lost.diagnostics.droppedCounters == 1 &&
                    !lost.diagnostics.invalidNesting && clock.reads == 4,
                "diagnostics survive exhausted storage");
    }

    void CheckOwnership()
    {
        Dictionary dictionary(2);
        const auto work = dictionary.Register<kWork>();
        const auto bytes = dictionary.Register<kBytes>();
        Dictionary other(2);
        const auto wrong = other.Register<kWork>();
        const auto foreign = other.Register<kBytes>();
        Recorder recorder(dictionary, 3, 3);
        const auto context = recorder.Begin(1, kBoth);
        Require(!recorder.Begin(2, kBoth).ScopesEnabled(), "cannot overwrite an active block");
        {
            ORIGO_PROFILE_SCOPE(context, work);
            {
                ORIGO_PROFILE_SCOPE(context, wrong);
                ORIGO_PROFILE_SCOPE(context, work);
                ORIGO_PROFILE_COUNTER(context, bytes, uint64_t{8});
            }
            ORIGO_PROFILE_COUNTER(context, foreign, uint64_t{2});
            ReturnEarly(context, work);
        }
        bool independent = false;
        uint64_t evaluated = 0;
        std::thread worker(
            [&]
            {
                ORIGO_PROFILE_SCOPE(context, work);
                ORIGO_PROFILE_COUNTER(context, bytes, ++evaluated);
                const auto rejected = recorder.Finish();
                Recorder local(dictionary, 1, 0);
                ReturnEarly(local.Begin(9, kCpu), work);
                const auto own = local.Finish().value();
                independent = !rejected && own.scopes.size() == 1 && own.operation == 9 &&
                              own.thread == std::this_thread::get_id();
            });
        worker.join();
        const auto block = recorder.Finish().value();
        Require(independent && !evaluated && recorder.WrongThreadUses() == 3 &&
                    block.operation == 1 && block.scopes.size() == 2 &&
                    block.scopes[1].parent == 0 && !block.scopes[0].SelfTicks() &&
                    block.counters.empty() && block.diagnostics.invalidDefinitions == 2 &&
                    block.diagnostics.droppedScopes == 2 && block.diagnostics.droppedCounters == 2,
                "reject foreign thread and dictionary");

        const auto next = recorder.Begin(3, kCpu);
        std::optional<Scope> pending;
        pending.emplace(next, [&]() noexcept { return work; });
        std::thread destroy([&] { pending.reset(); });
        destroy.join();
        const auto failed = recorder.Finish().value();
        Require(recorder.WrongThreadUses() == 4 && failed.diagnostics.invalidNesting &&
                    failed.scopes.empty() && failed.diagnostics.droppedScopes == 1,
                "foreign destructor cannot publish half a scope");
        ReturnEarly(recorder.Begin(4, kCpu), work);
        Require(recorder.Finish()->scopes.size() == 1, "writer recovers after rejected block");

        const auto unordered = recorder.Begin(5, kBoth);
        pending.emplace(unordered, [&]() noexcept { return work; });
        {
            ORIGO_PROFILE_SCOPE(unordered, work);
            ORIGO_PROFILE_COUNTER(unordered, bytes, uint64_t{1});
            pending.reset();
        }
        const auto broken = recorder.Finish().value();
        Require(broken.diagnostics.invalidNesting && broken.scopes.empty() &&
                    broken.counters.empty() && broken.diagnostics.droppedScopes == 2 &&
                    broken.diagnostics.droppedCounters == 1,
                "out-of-order scopes invalidate attached counters");
    }

    void CheckClock()
    {
        Dictionary dictionary(1);
        const auto work = dictionary.Register<kWork>();
        constexpr uint64_t kTicks[]{UINT64_MAX - 1, UINT64_MAX, 20, 10};
        FakeClock clock{kTicks};
        Recorder recorder(dictionary, 1, 0, clock.Get());
        ReturnEarly(recorder.Begin(1, kCpu), work);
        Require(recorder.Finish()->scopes[0].SelfTicks() == 1, "subtract before conversion");
        ReturnEarly(recorder.Begin(2, kCpu), work);
        const auto bad = recorder.Finish().value();
        Require(!bad.scopes[0].ElapsedTicks() && bad.diagnostics.invalidTimes == 1,
                "a clock regression must not underflow");
        constexpr uint64_t kOverlap[]{100, 110, 150, 140, 160, 240};
        FakeClock overlap{kOverlap};
        Recorder siblings(dictionary, 3, 0, overlap.Get());
        {
            const auto context = siblings.Begin(3, kCpu);
            ORIGO_PROFILE_SCOPE(context, work);
            ReturnEarly(context, work);
            ReturnEarly(context, work);
        }
        const auto broken = siblings.Finish().value();
        Require(!broken.scopes[0].SelfTicks() && broken.scopes[1].SelfTicks() == 40 &&
                    !broken.scopes[2].ElapsedTicks() && broken.diagnostics.invalidTimes == 2,
                "overlapping siblings must not be subtracted twice");
        try
        {
            Recorder invalid(dictionary, 1, 1, {nullptr, FakeClock::Read, 0});
            throw std::logic_error("accepted zero clock frequency");
        }
        catch (const std::invalid_argument&)
        {
        }
    }

    void CheckSession()
    {
        FakeClock clock{{}};
        Session first(91, 1, 1, 0, 1, clock.Get());
        const auto bytes = first.Definitions().Register<kBytes>();
        const auto off = first.Begin(1);
        first.Select(kCounters);
        ORIGO_PROFILE_COUNTER(off, bytes, uint64_t{112});
        Require(!first.Finish(), "enabling cannot synthesize a record for an earlier operation");
        const auto active = first.Begin(2);
        first.Select({});
        ORIGO_PROFILE_COUNTER(active, bytes, uint64_t{112});
        const auto observed = first.Finish().value();
        const auto saved = observed.key;
        const auto index = observed.records.counters.front().definition;
        Require(!first.Begin(3).CountersEnabled() && !first.Finish() &&
                    saved == OperationKey{91, 1, 2} && !clock.reads,
                "switch at operation boundaries");

        Session rebuilt(91, 2, 1, 0, 1);
        Session restarted(92, 1, 1, 0, 1);
        Require(rebuilt.Definitions().Register<kFull>().Index() == index &&
                    restarted.Definitions().Register<kFull>().Index() == index &&
                    !rebuilt.Resolve(saved, index) && !restarted.Resolve(saved, index) &&
                    first.Resolve(saved, index)->metadata == kBytes.metadata &&
                    !first.Resolve(saved, index + 1),
                "late results require their original dictionary");
    }

    void CheckAllocations()
    {
        StartProbe();
        void* scalar = ::operator new(1);
        void* aligned = ::operator new[](64, std::align_val_t{64});
        const auto detected = StopProbe();
        ::operator delete(scalar);
        ::operator delete[](aligned, std::align_val_t{64});
        Require(detected == 2, "allocation probe missed positive controls");

        Dictionary dictionary(2);
        Recorder recorder(dictionary, 1, 1);
        StartProbe();
        const auto work = dictionary.Register<kWork>();
        const auto bytes = dictionary.Register<kBytes>();
        uint64_t dropped = 0;
        for (uint64_t i = 0; i < 256; ++i)
        {
            const auto context = recorder.Begin(i, kBoth);
            {
                ORIGO_PROFILE_SCOPE(context, work);
                ORIGO_PROFILE_COUNTER(context, bytes, i);
                ORIGO_PROFILE_SCOPE(context, work);
                ORIGO_PROFILE_COUNTER(context, bytes, i);
            }
            const auto block = recorder.Finish().value();
            dropped += block.diagnostics.droppedCounters + block.diagnostics.droppedScopes;
        }
        Require(StopProbe() == 0 && dropped == 512, "preallocated writing and handoff allocated");
    }
}

int main()
{
    try
    {
        CheckDictionary();
        CheckTree();
        CheckModes();
        CheckCapacity();
        CheckOwnership();
        CheckClock();
        CheckSession();
        CheckAllocations();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
