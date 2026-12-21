#include "ContractTestSupport.h"

#include <origo/core/Platform.h>
#if ORIGO_PLATFORM(WINDOWS)
#include <origo/rhi/test/AllocationCounter.h>
#endif

#include <iostream>
#include <limits>

namespace
{
    using namespace origo::rhi;
    using namespace origo::rhi::tests;
    using origo::core::Require;

    void Invalid(const auto& result)
    {
        const auto* error = std::get_if<RhiError>(&result);
        Require(error && error->kind == RhiErrorKind::InvalidUsage,
                "invalid timestamp request accepted");
    }

    void Invalid(const std::optional<RhiError>& error)
    {
        Require(error && error->kind == RhiErrorKind::InvalidUsage,
                "timestamp command should be rejected");
    }

    void Arithmetic()
    {
        TimestampCapabilities clock{TimestampStage::AllCommands, 8, 2.5, 0, 11};
        TimestampRecording id{11, 2, 1, 4};
        TimestampSample first{id, 0, 254}, last{id, 1, 259};
        auto measure = [&](std::optional<uint64_t> bound = 100)
        { return MeasureTimestamps(clock, first, last, bound); };
        auto delta = std::get<TimestampDelta>(measure());
        Require(delta.ticks == 5 && delta.nanoseconds == 12.5,
                "modular delta with dirty high bits");
        last.ticks = 3;
        Require(std::get<TimestampDelta>(measure()).ticks == 5, "short wrap");
        Require(std::get<TimestampError>(measure(640)) == TimestampError::AmbiguousWrap &&
                    std::get<TimestampError>(measure({})) == TimestampError::AmbiguousWrap,
                "one full wrap or missing proof");
        Require(std::get<TimestampError>(measure(8)) == TimestampError::InvalidRange,
                "delta exceeds host bound plus one tick");
        last.ticks = first.ticks;
        Require(std::get<TimestampDelta>(measure()).ticks == 0, "zero ticks remain a sample");
        clock.nanosecondsPerTick = 10;
        Require(std::get<TimestampError>(measure(2555)) == TimestampError::AmbiguousWrap &&
                    std::get<TimestampDelta>(measure(2549)).ticks == 0,
                "quantized endpoints can hide a complete 8-bit wrap");
        last.ticks = first.ticks + 1;
        Require(std::get<TimestampDelta>(measure(1)).nanoseconds == 10,
                "one quantized tick may exceed the host bound");
        clock = {TimestampStage::EndOfPipe, 64, 0, 1000000000, 11};
        first.ticks = UINT64_MAX - 1;
        last.ticks = 1;
        Require(std::get<TimestampDelta>(measure()).ticks == 3, "64 bit natural wrap");
        last.ticks = UINT64_MAX;
        Require(std::get<TimestampDelta>(measure()).nanoseconds == 1.0,
                "subtract before floating conversion");
        for (auto wrong : {TimestampRecording{10, 2, 1, 4}, TimestampRecording{11, 3, 1, 4},
                           TimestampRecording{11, 2, 2, 4}})
        {
            last.recording = wrong;
            Require(std::get<TimestampError>(measure()) == TimestampError::MismatchedRecording,
                    "mixed identity");
        }
        last.recording = id;
        last.index = id.count;
        Require(std::get<TimestampError>(measure()) == TimestampError::InvalidRange,
                "invalid endpoint");
        last.index = 1;
        clock.ticksPerSecond = 0;
        Require(std::get<TimestampError>(measure()) == TimestampError::InvalidClock,
                "zero frequency");
        for (auto period : {0., -1., std::numeric_limits<double>::infinity(),
                            std::numeric_limits<double>::quiet_NaN()})
        {
            clock = {TimestampStage::AllCommands, 36, period, 0, 11};
            Require(std::get<TimestampError>(measure()) == TimestampError::InvalidClock,
                    "invalid period");
        }
        clock = {TimestampStage::AllCommands, 65, 1};
        Require(clock.Support() == TimestampSupport::InvalidClock, "out-of-range bit width");

        first.ticks = 0;
        last.ticks = 1000;
        clock = {TimestampStage::EndOfPipe, 64, 0, 10'000'000, id.domain};
        Require(std::get<TimestampDelta>(measure(100'000)).nanoseconds == 100'000,
                "1000 ticks at 10 MHz must take 100 microseconds");
        clock = {TimestampStage::AllCommands, 64, 2, 0, id.domain};
        Require(std::get<TimestampDelta>(measure(2000)).nanoseconds == 2000,
                "1000 ticks at 2 ns per tick must take 2 microseconds");
    }

    void Unsupported()
    {
        fake::Gpu gpu;
        gpu.clock.validBits = 0;
        gpu.clock.maxCount = 42;
        gpu.Plan(Operation::TimestampClock, 1, RhiError{"clock", "probe failed"});
        {
            auto instance = fake::CreateInstance(gpu);
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            Require(std::holds_alternative<RhiError>(queue.GetTimestampCapabilities()),
                    "probe failure");
            Require(Take(queue.GetTimestampCapabilities()).Support() ==
                            TimestampSupport::NoValidBits &&
                        !Take(queue.GetTimestampCapabilities()).maxCount &&
                        std::holds_alternative<RhiError>(device.CreateTimestampPage(queue, 2)) &&
                        !gpu.CountCalls(Operation::CreateTimestampPage),
                    "unsupported must not allocate");
            auto point = Take(queue.Submit(Take(queue.Begin())));
            gpu.Complete(point.GetValue());
            Check(std::move(device).Shutdown());
        }
        RequireClean(gpu);
    }

    TimestampRecording Record(CommandList& list, TimestampPage& page)
    {
        const auto id = Take(list.BeginTimestamps(page, 2));
        Check(list.WriteTimestamp(id, 0));
        Check(list.WriteTimestamp(id, 1));
        Check(list.EndTimestamps(id));
        return id;
    }

    void Lifecycle()
    {
        fake::Gpu gpu, other;
        gpu.clock = {TimestampStage::EndOfPipe, 64, 0, 100000000};
        {
            auto instance = fake::CreateInstance(gpu);
            auto second = fake::CreateInstance(other);
            auto device = CreateDevice(instance);
            auto foreign = CreateDevice(second);
            auto& queue = device.GetGraphicsQueue();
            auto& wrong = foreign.GetGraphicsQueue();
            const auto clock = Take(queue.GetTimestampCapabilities());
            Invalid(device.CreateTimestampPage(wrong, 2));
            Invalid(device.CreateTimestampPage(queue, 0));
            Invalid(device.CreateTimestampPage(queue, clock.maxCount + 1));
            Invalid(device.CreateTimestampPage(queue, UINT32_MAX));
            auto page = Take(device.CreateTimestampPage(queue, 8));
            auto spare = Take(device.CreateTimestampPage(queue, 4));
            auto foreignPage = Take(foreign.CreateTimestampPage(wrong, 2));
            Invalid(std::move(device).Shutdown());
            const auto wrongPoint = Take(wrong.Submit(Take(wrong.Begin())));
            auto list = Take(queue.Begin());
            Invalid(list.BeginTimestamps(foreignPage, 2));
            Invalid(list.BeginTimestamps(page, 0));
            Invalid(list.BeginTimestamps(page, 9));
            const auto id = Take(list.BeginTimestamps(page, 2));
            Invalid(list.BeginTimestamps(spare, 2));
            Invalid(list.WriteTimestamp(id, 1));
            Check(list.WriteTimestamp(id, 0));
            Invalid(list.WriteTimestamp(id, 0));
            Invalid(list.EndTimestamps(id));
            Invalid(queue.Submit(std::move(list)));
            Check(list.WriteTimestamp(id, 1));
            Invalid(list.WriteTimestamp(id, 2));
            Check(list.EndTimestamps(id));
            Invalid(list.WriteTimestamp(id, 1));
            Invalid(list.EndTimestamps(id));
            gpu.Plan(Operation::Submit, 1, detail::NativeNotEnqueued{RhiError{"submit", "retry"}});
            auto retry = Take<NotEnqueued>(queue.Submit(std::move(list)));
            Invalid(retry.list.WriteTimestamp(id, 1));
            const auto first = Take(queue.Submit(std::move(retry.list)));
            RequireCalls(gpu, Operation::ResolveTimestamps, {2}, "resolve once across retry");
            RequireCalls(gpu, Operation::ResetTimestamps, {2}, "reset only planned slots");
            RequireCalls(gpu, Operation::WriteTimestamp, {0, 1}, "write only valid prefix");
            std::array<uint64_t, 2> ticks{91, 92};
            Invalid(queue.TryReadTimestamps(page, id, wrongPoint, ticks));
            Invalid(wrong.TryReadTimestamps(page, id, wrongPoint, ticks));
            Invalid(queue.TryReadTimestamps(spare, id, first, ticks));
            Invalid(queue.TryReadTimestamps(page, id, first, std::span(ticks).first(1)));
            Require(Take(queue.TryReadTimestamps(page, id, first, ticks)) ==
                            CompletionStatus::Pending &&
                        ticks[0] == 91 && ticks[1] == 92 &&
                        !gpu.CountCalls(Operation::ReadTimestamps) &&
                        !gpu.CountCalls(Operation::Wait) && !gpu.CountCalls(Operation::Map),
                    "early read touched results");
            auto next = Take(queue.Begin());
            Invalid(next.BeginTimestamps(page, 2));
            const auto spareId = Record(next, spare);
            const auto secondPoint = Take(queue.Submit(std::move(next)));
            Invalid(queue.TryReadTimestamps(page, id, secondPoint, ticks));
            gpu.Complete(secondPoint.GetValue());
            Require(Take(queue.TryReadTimestamps(spare, spareId, secondPoint, ticks)) ==
                            CompletionStatus::Completed &&
                        ticks[0] == 102,
                    "second page must have independent results");
            auto third = Take(queue.Begin());
            Invalid(third.BeginTimestamps(page, 2));
            Require(Take(queue.TryReadTimestamps(page, id, first, ticks)) ==
                            CompletionStatus::Completed &&
                        ticks[0] == 100 && ticks[1] == 101,
                    "original values survived");
            Invalid(queue.TryReadTimestamps(page, id, first, ticks));
            auto moved = std::move(page);
            Invalid(third.BeginTimestamps(page, 2));
            const auto fresh = Take(third.BeginTimestamps(moved, 2));
            Require(fresh.generation == id.generation + 1 && fresh.page == id.page,
                    "reuse must advance generation");
            Invalid(third.WriteTimestamp(id, 0));
            Check(third.WriteTimestamp(fresh, 0));
            Require(!Take(queue.Cancel(std::move(third))), "cancel should not signal");
            auto last = Take(queue.Begin());
            auto valid = Record(last, moved);
            const auto finalPoint = Take(queue.Submit(std::move(last)));
            gpu.Complete(finalPoint.GetValue());
            Invalid(queue.TryReadTimestamps(moved, fresh, finalPoint, ticks));
            Invalid(queue.TryReadTimestamps(moved, id, first, ticks));
            Require(Take(queue.TryReadTimestamps(moved, valid, finalPoint, ticks)) ==
                            CompletionStatus::Completed &&
                        ticks[0] == 105 && !gpu.CountCalls(Operation::Wait) &&
                        gpu.CountCalls(Operation::ReadTimestamps) == 3 &&
                        gpu.CountCalls(Operation::Map) == 3 &&
                        gpu.CountCalls(Operation::Unmap) == 3,
                    "cancelled prefix was reused");
        }
        RequireClean(gpu);
        RequireClean(other);
    }

    void RenderingAndRetirement()
    {
        fake::Gpu gpu;
        {
            auto instance = fake::CreateInstance(gpu);
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            auto target = Take(device.CreateTexture({4, 4}));
            Check(list.Barrier(target.GetHandle(), {ImageLayout::Undefined,
                                                    ImageLayout::ColorAttachment,
                                                    {PipelineStage::None, Access::None},
                                                    {PipelineStage::ColorAttachmentOutput,
                                                     Access::ColorAttachmentWrite}}));
            {
                auto page = Take(device.CreateTimestampPage(queue, 4));
                Check(list.BeginRendering(target.GetHandle(), {}));
                Invalid(list.BeginTimestamps(page, 2));
                Check(list.EndRendering());
                auto id = Take(list.BeginTimestamps(page, 2));
                Check(list.WriteTimestamp(id, 0));
                Check(list.BeginRendering(target.GetHandle(), {}));
                Invalid(list.WriteTimestamp(id, 1));
                Invalid(list.EndTimestamps(id));
                Check(list.EndRendering());
                Check(list.WriteTimestamp(id, 1));
                Check(list.EndTimestamps(id));
            }
            Require(gpu.live.timestampPages == 1, "pending commands lost a page");
            const auto point = Take(queue.Submit(std::move(list)));
            Require(gpu.live.timestampPages == 1, "in-flight storage retired early");
            gpu.Complete(point.GetValue());
            Require(Take(queue.Query(point)) == CompletionStatus::Completed &&
                        !gpu.live.timestampPages,
                    "completion must release an abandoned page");
        }
        RequireClean(gpu);
    }

    void Failures()
    {
        for (const auto fault :
             {Operation::CreateTimestampPage, Operation::ResetTimestamps, Operation::WriteTimestamp,
              Operation::ResolveTimestamps, Operation::ReadTimestamps, Operation::Map})
        {
            fake::Gpu gpu;
            const RhiError failure{"timestamp", "scripted failure"};
            if (fault == Operation::Map)
            {
                gpu.clock = {TimestampStage::EndOfPipe, 64, 0, 100000000};
            }
            gpu.Plan(fault, 1, failure);
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                if (fault == Operation::CreateTimestampPage)
                {
                    RequireError(Take<RhiError>(device.CreateTimestampPage(queue, 4)), failure);
                }
                auto page = Take(device.CreateTimestampPage(queue, 4));
                auto list = Take(queue.Begin());
                if (fault == Operation::ResetTimestamps || fault == Operation::WriteTimestamp)
                {
                    auto recording = list.BeginTimestamps(page, 2);
                    if (fault == Operation::ResetTimestamps)
                    {
                        RequireError(Take<RhiError>(std::move(recording)), failure);
                    }
                    else
                    {
                        RequireError(list.WriteTimestamp(Take(std::move(recording)), 0).value(),
                                     failure);
                    }
                    Invalid(queue.Submit(std::move(list)));
                    Require(!Take(queue.Cancel(std::move(list))) &&
                                !gpu.CountCalls(Operation::ResolveTimestamps),
                            "failed recording must not resolve");
                }
                else if (fault == Operation::ResolveTimestamps)
                {
                    Record(list, page);
                    RequireError(Take<RhiError>(queue.Submit(std::move(list))), failure);
                    Invalid(queue.Submit(std::move(list)));
                    Require(!Take(queue.Cancel(std::move(list))) &&
                                !gpu.CountCalls(Operation::Submit),
                            "failed resolve cannot be submitted");
                }
                else
                {
                    auto id = Record(list, page);
                    const auto point = Take(queue.Submit(std::move(list)));
                    gpu.Complete(point.GetValue());
                    std::array<uint64_t, 2> ticks{};
                    auto read = queue.TryReadTimestamps(page, id, point, ticks);
                    if (fault == Operation::ReadTimestamps || fault == Operation::Map)
                    {
                        RequireError(Take<RhiError>(std::move(read)), failure);
                        Require(!ticks[0] && !ticks[1], "read failure published partial data");
                        Invalid(queue.TryReadTimestamps(page, id, point, ticks));
                    }
                    else
                    {
                        Require(Take(std::move(read)) == CompletionStatus::Completed,
                                "expected results");
                    }
                }
                auto retry = Take(queue.Begin());
                Record(retry, page);
                Require(!Take(queue.Cancel(std::move(retry))), "release after failure");
            }
            RequireClean(gpu);
        }
    }

    void ReadDiagnosticFailure()
    {
        for (const auto kind :
             {RhiErrorKind::Backend, RhiErrorKind::ExecutionUnknown, RhiErrorKind::DeviceLost})
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                {
                    auto page = Take(device.CreateTimestampPage(queue, 2));
                    auto list = Take(queue.Begin());
                    const auto recording = Record(list, page);
                    const auto point = Take(queue.Submit(std::move(list)));
                    gpu.Complete(point.GetValue());
                    gpu.timestampReadFailure.emplace(
                        kind,
                        []
                        {
#if ORIGO_PLATFORM(WINDOWS)
                            test::AllocationCounter::FailUntilCleared();
#endif
                            throw std::bad_alloc{};
                        });
                    std::array<uint64_t, 2> ticks{41, 42};
                    std::optional<RhiErrorKind> reported;
                    try
                    {
                        auto value = queue.TryReadTimestamps(page, recording, point, ticks);
                        reported = std::get<RhiError>(value).kind;
                    }
                    catch (const std::bad_alloc&)
                    {
                        // Debug iterator proxies can fail even for short strings.
                    }
#if ORIGO_PLATFORM(WINDOWS)
                    const bool injected = test::AllocationCounter::ClearPendingFailure();
                    Require(injected, "Timestamp diagnostic injection did not run");
#endif
                    Require((!reported || *reported == kind) && ticks[0] == 41 && ticks[1] == 42,
                            "Timestamp failure published partial data or lost classification");
                    if (kind == RhiErrorKind::Backend)
                    {
                        Require(!device.GetFaultKind(), "Recoverable read quarantined the device");
                        auto retry = Take(queue.Begin());
                        Record(retry, page);
                        Require(!Take(queue.Cancel(std::move(retry))), "Expected cancellation");
                    }
                    else
                    {
                        Require(device.GetFaultKind() == kind &&
                                    Take<RhiError>(queue.Begin()).kind == kind &&
                                    gpu.retainDevice == (kind == RhiErrorKind::ExecutionUnknown),
                                "Nested timestamp diagnostic failure lost the device fault");
                    }
                }
                auto failure = std::move(device).Shutdown();
                Require(kind == RhiErrorKind::Backend ? !failure : failure && failure->kind == kind,
                        "Timestamp fault lost at shutdown");
            }
            RequireNoViolations(gpu);
        }
    }

    void Terminal()
    {
        for (auto kind : {RhiErrorKind::ExecutionUnknown, RhiErrorKind::DeviceLost})
        {
            for (bool save : {false, true})
            {
                fake::Gpu gpu;
                gpu.Plan(
                    Operation::Submit, 2,
                    RhiError{
                        "signal", "a diagnostic large enough to require allocation", {}, kind});
                {
                    auto instance = fake::CreateInstance(gpu);
                    auto device = CreateDevice(instance);
                    auto& queue = device.GetGraphicsQueue();
                    {
                        auto prior = Take(device.CreateTimestampPage(queue, 2));
                        auto pending = Take(queue.Begin());
                        const auto original = Record(pending, prior);
                        auto first = Take(queue.Submit(std::move(pending)));
                        auto page = Take(device.CreateTimestampPage(queue, 2));
                        auto list = Take(queue.Begin());
                        Record(list, page);
                        gpu.afterSubmit = [] { throw std::bad_alloc{}; };
#if ORIGO_PLATFORM(WINDOWS)
                        if (save)
                        {
                            gpu.afterSubmit = test::AllocationCounter::FailNextAllocation;
                        }
#else
                        static_cast<void>(save);
#endif
                        auto failure = Take<RhiError>(queue.Submit(std::move(list)));
                        std::array<uint64_t, 2> ticks{};
                        Require(failure.kind == kind &&
                                    Take<RhiError>(
                                        queue.TryReadTimestamps(prior, original, first, ticks))
                                            .kind == kind &&
                                    Take<RhiError>(queue.Begin()).kind == kind &&
                                    !gpu.CountCalls(Operation::ReadTimestamps) &&
                                    !gpu.CountCalls(Operation::Wait) &&
                                    !gpu.CountCalls(Operation::Reset),
                                "a terminal fault must also protect earlier pending pages");
                    }
                    auto shutdown = std::move(device).Shutdown();
                    Require(shutdown && shutdown->kind == kind,
                            "wrapper leak or missing terminal fault");
                }
                if (kind == RhiErrorKind::ExecutionUnknown)
                {
                    RequireNoViolations(gpu);
                    Require(gpu.live.timestampPages == 2 && gpu.live.devices == 1 &&
                                gpu.live.storages == 2 && gpu.live.instances == 1,
                            "unprotected native page dependencies");
                }
                else
                {
                    RequireClean(gpu);
                }
            }
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "expected timestamp scenario");
        const std::string_view test = argv[1];
        if (test == "arithmetic")
        {
            Arithmetic();
        }
        else if (test == "unsupported")
        {
            Unsupported();
        }
        else if (test == "lifecycle")
        {
            Lifecycle();
        }
        else if (test == "retirement")
        {
            RenderingAndRetirement();
        }
        else if (test == "failures")
        {
            Failures();
        }
        else if (test == "terminal")
        {
            ReadDiagnosticFailure();
            Terminal();
        }
        else
        {
            throw std::runtime_error("unknown timestamp scenario");
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
