#include <origo/core/Platform.h>
#include <origo/core/Require.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/test/TestDevice.h>
#if ORIGO_PLATFORM(WINDOWS)
#include <origo/rhi/test/AllocationCounter.h>
#endif

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace
{
    namespace rhi = origo::rhi;
    using namespace origo::rendergraph;
    using origo::core::Require;

    constexpr uint32_t kMarkerCount = 2 * (1 + 3);
    constexpr uint64_t kPageBytes = kMarkerCount * sizeof(uint64_t);
    constexpr TimingBudget kBudget{1, kMarkerCount, kPageBytes, 1};
    const rhi::TextureDesc kColor{7, 5};

    struct Fixture
    {
        rhi::test::TestDevice fixture;
        rhi::Device& device = fixture.GetDevice();
        rhi::OwnedTexture texture = std::get<rhi::OwnedTexture>(device.CreateTexture(kColor));
        ImportedResource state{texture.GetHandle()};
        GpuTimings pool{device, kBudget};
        TimingRequest request{pool, TimingMode::All};
        ExecutionIds ids{17};
        ExecutionObservation observation{ids, ids.Next()};
        CapturePool captures{
            device, {1, std::get<rhi::CopyFootprint>(device.GetCopyFootprint(kColor)).sizeBytes}};
        size_t preambles = 0;

        RecordingResult Record(TimingRequest& timing, bool capture = false,
                               std::optional<CaptureDiagnostic>* skipped = nullptr)
        {
            Graph graph;
            auto image =
                graph.ImportTexture("Color", texture.GetHandle(), kColor, state.GetSnapshot());
            const auto first = graph.AddPass("Clear", PassKind::Graphics);
            auto a = graph.UseAttachment(first, image, {}, {});
            const auto middle = graph.AddPass("Other", PassKind::Graphics);
            auto b = graph.UseAttachment(middle, a.version, {}, {});
            const auto last = graph.AddPass("Clear", PassKind::Graphics);
            auto c = graph.UseAttachment(last, b.version, {}, {});
            graph.Export(c.version, {Usage::CopySource}, TextureRange{});
            const auto plan = std::get<ExecutionPlan>(graph.Compile());
            const std::array imports{ImportBinding{image.GetResourceIndex(), state}};
            const std::array requests{CaptureRequest{c.token, PassBoundary::After, TextureRange{}}};
            const auto preamble = [&]() -> std::optional<rhi::RhiError>
            {
                ++preambles;
                return {};
            };
            return RecordOffscreen(
                plan, device, imports, {},
                RecordingOptions{
                    .preamble = preamble,
                    .capturePool = capture ? &captures : nullptr,
                    .captures = std::span<const CaptureRequest>{requests}.first(capture ? 1 : 0),
                    .skippedCapture = skipped,
                    .timing = &timing,
                    .observation = &observation});
        }

        ExecutionBatch Batch(bool capture = false,
                             std::optional<CaptureDiagnostic>* skipped = nullptr)
        {
            return std::get<ExecutionBatch>(Record(request, capture, skipped));
        }
    };

    void TestIntervals()
    {
        Fixture f;
        const std::array targets{TimingTarget{"Clear", 1}, TimingTarget{"Clear", 0},
                                 TimingTarget{"Clear", 0}};
        f.request.mode = TimingMode::Selected;
        f.request.targets = targets;
        auto original = f.Batch();
        auto batch = std::move(original);
        const auto key = batch.GetExecution().key;
        f.fixture.RejectNextSubmit();
        Require(std::holds_alternative<SubmitNotEnqueued>(batch.Submit(&f.observation)) &&
                    f.pool.Pending() == 1 && !f.pool.Poll(),
                "a refusal must retain a single recording");
        const auto rejected = batch.GetExecution().key;
        const auto sent = std::get<SubmittedGraph>(batch.Submit(&f.observation));
        Require(f.preambles == 1 && !f.pool.Poll() && f.fixture.GetWaitAttempts() == 0,
                "pending measurement waited or re-recorded");
        f.fixture.Complete(sent.point);
        Require(std::holds_alternative<rhi::RhiError>(f.Record(f.request)) &&
                    f.request.decision.issue == TimingIssue::Busy && f.preambles == 1,
                "completion without collection must retain the page");
        auto result = f.pool.Poll();
        Require(
            result && !result->error && result->key == batch.GetExecution().key &&
                result->key.graph == key.graph && result->key.submission > rejected.submission &&
                result->point->GetValue() == sent.point.GetValue() && result->ticks.size() == 6 &&
                result->plan.passes.size() == 2 && result->plan.passes[0].pass == 0 &&
                result->plan.passes[1].pass == 2 && result->plan.passes[1].occurrence == 1 &&
                result->plan.passes[1].occurrenceCount == 2 && !f.pool.Poll() && !f.pool.Pending(),
            "incorrect selection or submission identity");
        const auto trace = f.fixture.GetCommandTrace();
        Require(trace == "reset 0 barrier 1 begin end 2 barrier begin end barrier 3 begin end 4 "
                         "barrier 5 resolve submit submit read ",
                "unexpected command order: " + trace);
        result->ticks = {100, 107, 118, 151, 171, 190};
        result->upperBoundNs = 1000;
        Require(std::get<rhi::TimestampDelta>(result->Measure()).ticks == 90 &&
                    std::get<rhi::TimestampDelta>(result->Measure(0)).ticks == 11 &&
                    std::get<rhi::TimestampDelta>(result->Measure(2)).ticks == 20 &&
                    std::holds_alternative<rhi::TimestampError>(result->Measure(1)),
                "graph and selected bodies must use their own pairs");
        result->clock.stage = rhi::TimestampStage::AllCommands;
        result->clock.validBits = 8;
        result->clock.nanosecondsPerTick = 2;
        result->clock.ticksPerSecond = 1;
        result->upperBoundNs = 400;
        result->ticks = {250, 250, 250, 255, 3, 3};
        std::array<rhi::TimestampDelta, 2> bodies{};
        Require(std::get<rhi::TimestampDelta>(result->MeasureAll(bodies)).nanoseconds == 18 &&
                    !bodies[0].ticks && bodies[1].nanoseconds == 8,
                "Lost a zero-length body or wrap at the graph boundary");
        const auto invalid = [&]
        {
            for (const auto& measurement :
                 {result->Measure(), result->Measure(0), result->MeasureAll(bodies)})
            {
                Require(std::get<rhi::TimestampError>(measurement) ==
                            rhi::TimestampError::InvalidRange,
                        "Published a duration from an inconsistent recording");
            }
        };
        result->ticks = {250, 255, 2, 1, 3, 4};
        invalid(); // Overlap across wrap.
        result->ticks = {250, 1, 3, 251, 253, 4};
        invalid(); // Non-overlapping but out of order.
        result->ticks = {250, 249, 251, 1, 2, 4};
        invalid();
        result->ticks = {250, 251, 253, 1, 5, 4};
        invalid();
        result->ticks = {250, 251, 253, 3, 1, 4};
        invalid();
        result->ticks = {250, 251, 253, 1, 3, 4};
        result->clock.stage = rhi::TimestampStage::EndOfPipe;
        result->clock.ticksPerSecond = 1'000'000'000;
        result->upperBoundNs = 100;
        Require(std::get<rhi::TimestampDelta>(result->Measure()).nanoseconds == 10,
                "Used the inactive clock conversion");
        Require(std::holds_alternative<rhi::TimestampError>(result->MeasureAll({})),
                "Accepted incomplete body storage");
        result->plan.decision.actual = TimingMode::Graph;
        invalid();
        result->plan.decision.actual = TimingMode::All;
        invalid(); // Pass 1 is missing.
        result->plan.decision.actual = TimingMode::Selected;
        std::swap(result->plan.passes[0].pass, result->plan.passes[1].pass);
        invalid();
        std::swap(result->plan.passes[0].pass, result->plan.passes[1].pass);
        std::swap(result->plan.passes[0].body.end, result->plan.passes[1].body.end);
        Require(std::holds_alternative<rhi::TimestampError>(result->Measure(0)) &&
                    std::holds_alternative<rhi::TimestampError>(result->Measure(2)),
                "swapping the end indices must invalidate both intervals");
    }

    void TestCaptureOrder()
    {
        Fixture f;
        Graph graph;
        auto image = graph.ImportTexture("Image", f.texture.GetHandle(), kColor, {});
        auto init = graph.AddPass("Initialize", PassKind::Graphics);
        auto a = graph.UseAttachment(init, image, {}, {});
        auto update = graph.AddPass("Update", PassKind::Graphics);
        auto b = graph.UseAttachment(update, a.version, {}, {.load = rhi::AttachmentLoadOp::Load});
        const std::array imports{ImportBinding{image.GetResourceIndex(), f.state}};
        const std::array requests{CaptureRequest{b.token, PassBoundary::Before, TextureRange{}},
                                  CaptureRequest{b.token, PassBoundary::After, TextureRange{}}};
        const std::array targets{TimingTarget{"Update"}};
        const auto plan = std::get<ExecutionPlan>(graph.Compile({.attachmentLoadStore = true}));
        const auto bytes =
            std::get<rhi::CopyFootprint>(f.device.GetCopyFootprint(kColor)).sizeBytes;
        CapturePool captures(f.device, {2, 2 * bytes});
        TimingRequest timing{f.pool, TimingMode::Selected, targets};
        const auto preamble = [&]() -> std::optional<rhi::RhiError>
        {
            Require(f.fixture.GetCommandTrace().empty() && f.pool.Pending() == 1,
                    "preamble must precede reset");
            ++f.preambles;
            return {};
        };
        CommandCounts counts;
        f.observation.commands = &counts;
        auto batch = std::get<ExecutionBatch>(
            RecordOffscreen(plan, f.device, imports, {},
                            RecordingOptions{.preamble = preamble,
                                             .capturePool = &captures,
                                             .captures = requests,
                                             .timing = &timing,
                                             .observation = &f.observation}));
        auto output = std::get<SubmittedGraph>(batch.Submit(&f.observation));
        f.fixture.Complete(output.point);
        auto sample = f.pool.Poll();
        const auto trace = f.fixture.GetCommandTrace();
        Require(sample && f.preambles == 1 && output.captures.size() == 2 &&
                    trace.starts_with("reset 0 barrier begin end ") &&
                    trace.find("copy ") < trace.find("1 begin end 2 ") &&
                    trace.rfind("copy ") > trace.find("1 begin end 2 ") &&
                    trace.ends_with("3 resolve submit read ") && f.fixture.GetSubmitAttempts() == 1,
                "captures must surround the timed body inside one graph: " + trace);
        Require(f.observation.result.point == output.point.GetValue(),
                "expected a submitted observation before preflight rejection");
        const auto invalid =
            RecordOffscreen(plan, f.device, imports, {},
                            RecordingOptions{.captures = requests, .observation = &f.observation});
        Require(std::holds_alternative<rhi::RhiError>(invalid) &&
                    f.observation.result.status == ExecutionStatus::None &&
                    f.observation.result.key == ExecutionKey{} && !f.observation.result.point &&
                    !counts.passes && !counts.resolvedBarriers,
                "capture preflight rejection retained a previous observation");
    }

    void TestAdmission()
    {
        Fixture f;
        const std::array targets{TimingTarget{"Clear", 2}};
        TimingRequest missing{f.pool, TimingMode::Selected, targets};
        Require(std::holds_alternative<rhi::RhiError>(f.Record(missing)) &&
                    missing.decision.issue == TimingIssue::MissingPass &&
                    missing.decision.missingTarget == 0 && !f.fixture.GetBeginAttempts(),
                "missing target must fail before recording");
        missing.fallback = TimingFallback::Graph;
        auto fallback = std::get<ExecutionBatch>(f.Record(missing));
        const auto point = std::get<SubmittedGraph>(fallback.Submit()).point;
        Require(std::holds_alternative<rhi::RhiError>(f.Record(missing)) &&
                    missing.decision.issue == TimingIssue::Busy && !missing.decision.missingTarget,
                "Busy fallback retained a missing-target index");
        f.fixture.Complete(point);
        auto result = f.pool.Poll();
        Require(result && result->plan.missingName == "Clear" &&
                    result->plan.missingOccurrence == 2 &&
                    result->plan.decision.actual == TimingMode::Graph && result->ticks.size() == 2,
                "graph-only fallback must retain the missing target");
        GpuTimings small(f.device, {1, kMarkerCount - 1, kPageBytes, 1});
        TimingRequest full{small, TimingMode::All};
        Require(std::holds_alternative<rhi::RhiError>(f.Record(full)) &&
                    full.decision.issue == TimingIssue::LimitExceeded && !small.Pending(),
                "required passes cannot be truncated");
        full.fallback = TimingFallback::Graph;
        auto reduced = std::get<ExecutionBatch>(f.Record(full));
        Require(full.decision.actual == TimingMode::Graph && !reduced.Cancel() && !small.Pending(),
                "explicit graph fallback must cancel cleanly");
        f.fixture.FailNextBegin();
        Require(std::holds_alternative<rhi::RhiError>(f.Record(f.request, true)) &&
                    !f.pool.Pending(),
                "failed begin leaked a page");
        f.fixture.FailNextTimestampWrite();
        auto broken = f.Batch(true);
        Require(broken.GetRecordingFailure() &&
                    broken.GetRecordingFailure()->stage == RecordingStage::Timestamps &&
                    std::holds_alternative<rhi::RhiError>(broken.Submit()) && !broken.Cancel() &&
                    !f.pool.Pending(),
                "a partial page must require cancellation");
        for (size_t marker : {1u, 2u})
        {
            f.fixture.FailNextTimestampWrite(marker);
            auto body = f.Batch();
            const auto& failure = body.GetRecordingFailure();
            Require(failure && failure->stage == RecordingStage::Timestamps && failure->pass == 0 &&
                        !body.Cancel() && !f.pool.Pending(),
                    "Body marker failure lost its pass or stage");
        }
        auto measured = f.Batch(true);
        auto sent = std::get<SubmittedGraph>(measured.Submit());
        f.fixture.Complete(sent.point);
        auto first = f.pool.Poll();
        Require(first && first->ticks.size() == kMarkerCount && sent.captures.size() == 1,
                "both reservations must recover");
        std::optional<CaptureDiagnostic> skipped;
        auto timedOnly = f.Batch(true, &skipped);
        const auto next = std::get<SubmittedGraph>(timedOnly.Submit());
        Require(skipped && skipped->code == CaptureErrorCode::BudgetExceeded &&
                    next.captures.empty() && f.pool.Pending() == 1,
                "capture exhaustion must permit timing");
        sent.captures.front().Discard();
        f.request.fallback = TimingFallback::Skip;
        auto copiedOnly = f.Batch(true);
        auto last = std::get<SubmittedGraph>(copiedOnly.Submit());
        Require(f.request.decision.actual == TimingMode::Off &&
                    f.request.decision.issue == TimingIssue::Busy && last.captures.size() == 1 &&
                    f.pool.Pending() == 1,
                "timing exhaustion must permit capture");
        f.fixture.Complete(last.point);
        f.pool.Stop();
        auto second = f.pool.Poll();
        Require(second && second->recording.page == first->recording.page &&
                    second->recording.generation > first->recording.generation &&
                    second->point->GetValue() == next.point.GetValue() &&
                    first->point->GetValue() == sent.point.GetValue() && !f.pool.Pending() &&
                    std::holds_alternative<CaptureData>(last.captures.front().Read()) &&
                    !f.fixture.HasBackendViolations(),
                "delivery must outlive page reuse");
        f.request.fallback = TimingFallback::Fail;
        Require(std::holds_alternative<rhi::RhiError>(f.Record(f.request)) &&
                    f.request.decision.issue == TimingIssue::Stopped,
                "stop must prevent new samples");
    }

    void TestFault(rhi::RhiErrorKind kind)
    {
        Fixture f;
        GpuTimings pool(f.device, {2, kMarkerCount, 2 * kPageBytes, 2});
        TimingRequest request{pool, TimingMode::Graph};
        auto prior = std::get<ExecutionBatch>(f.Record(request));
        const auto sent = std::get<SubmittedGraph>(prior.Submit());
        auto failed = std::get<ExecutionBatch>(f.Record(request, true));
        f.fixture.FailNextSubmit(kind);
        f.fixture.SetAfterSubmit([] { throw std::bad_alloc{}; });
        const auto failure = std::get<rhi::RhiError>(failed.Submit());
        auto terminal = pool.Poll();
        Require(failure.kind == kind && !failed.HasPendingList() && !failed.GetRunRecord().point &&
                    f.state.GetLastUse()->GetValue() == sent.point.GetValue() && terminal &&
                    terminal->error == kind && terminal->ticks.empty() && !pool.Pending() &&
                    !pool.Poll() && !f.fixture.GetWaitAttempts() &&
                    f.fixture.GetCommandTrace().find("read") == std::string::npos &&
                    std::holds_alternative<rhi::RhiError>(f.Record(request)),
                "terminal submission must isolate previous pages and all current reservations");
    }

    void TestDeliveryOrder()
    {
        Fixture f;
        GpuTimings pool(f.device, {2, kMarkerCount, 2 * kPageBytes, 2});
        TimingRequest request{pool, TimingMode::Graph};
        const auto submit = [&]
        {
            auto batch = std::get<ExecutionBatch>(f.Record(request));
            return std::get<SubmittedGraph>(batch.Submit()).point;
        };
        const auto first = submit();
        const auto second = submit();
        f.fixture.Complete(second);
        auto held = pool.Poll();
        const auto third = submit();
        f.fixture.Complete(third);
        auto older = pool.Poll();
        auto newer = pool.Poll();
        Require(held && older && newer && !pool.Pending() &&
                    held->point->GetValue() == first.GetValue() &&
                    older->point->GetValue() == second.GetValue() &&
                    newer->point->GetValue() == third.GetValue() &&
                    newer->recording.page == held->recording.page &&
                    newer->recording.generation > held->recording.generation &&
                    !f.fixture.HasBackendViolations(),
                "a reused page must not starve an older submitted result");
    }

    void TestQueryFailure()
    {
        Fixture f;
        auto batch = f.Batch();
        const auto point = std::get<SubmittedGraph>(batch.Submit()).point;
        f.fixture.FailNextQuery(rhi::RhiErrorKind::Backend);
        Require(!f.pool.Poll() && f.pool.Pending() == 1 && !f.pool.Poll() &&
                    !f.fixture.GetWaitAttempts() &&
                    f.fixture.GetCommandTrace().find("read") == std::string::npos &&
                    std::holds_alternative<rhi::RhiError>(f.Record(f.request)) &&
                    f.request.decision.issue == TimingIssue::Busy,
                "a recoverable query error must keep the unfinished page reserved");
        f.fixture.Complete(point);
        const auto result = f.pool.Poll();
        Require(result && !result->error && result->point->GetValue() == point.GetValue() &&
                    result->ticks.size() == kMarkerCount && !f.pool.Pending() && !f.pool.Poll(),
                "retry must deliver the original recording exactly once");
        auto next = f.Batch();
        Require(!next.Cancel() && !f.fixture.HasBackendViolations(),
                "a recovered query quarantined the page");
    }

    void TestTerminalQuery(rhi::RhiErrorKind kind)
    {
        Fixture f;
        auto batch = f.Batch();
        const auto point = std::get<SubmittedGraph>(batch.Submit()).point;
        f.fixture.FailNextQuery(kind);
        const auto result = f.pool.Poll();
        Require(result && result->point->GetValue() == point.GetValue() && result->error == kind &&
                    result->ticks.empty() && !f.pool.Pending() && !f.pool.Poll() &&
                    f.fixture.GetCommandTrace().find("read") == std::string::npos &&
                    std::holds_alternative<rhi::RhiError>(f.Record(f.request)),
                "a terminal query must isolate the page and settle once without reading it");
    }

    void TestReadFailure()
    {
        Fixture f;
        auto batch = f.Batch();
        const auto submitted = std::get<SubmittedGraph>(batch.Submit());
        f.fixture.Complete(submitted.point);
        f.fixture.FailNextTimestampRead();
        auto result = f.pool.Poll();
        Require(result && result->error && result->ticks.empty() && !f.pool.Poll() &&
                    !f.pool.Pending(),
                "read failure must deliver only one error and no stale prefix");
        auto next = f.Batch();
        Require(!next.Cancel(), "consumed failed read must allow reuse");
    }

#if ORIGO_PLATFORM(WINDOWS)
    void TestAllocations()
    {
        for (TimingMode mode : {TimingMode::Off, TimingMode::Graph, TimingMode::All})
        {
            Fixture f;
            f.request.mode = mode;
            std::vector<RecordedReadback> readbacks;
            std::vector<CaptureReadback> captures;
            rhi::test::AllocationCounts counts;
            const auto point = [&]
            {
                rhi::test::AllocationCounter counter(f.fixture, 1, counts);
                auto batch = f.Batch(mode == TimingMode::All);
                return std::get<rhi::SyncPoint>(batch.Submit(readbacks, captures, &f.observation));
            }();
            Require(point.GetValue() == 1 && counts.beforeEnqueue && !counts.afterEnqueue,
                    "offscreen settlement allocated after enqueue");
            f.fixture.Complete(point);
            Require(static_cast<bool>(f.pool.Poll()) == (mode != TimingMode::Off),
                    "allocation check must span the actual submission");
        }

        // Arm only after the first clock probe so unrelated business allocations of the
        // same size cannot consume a fault intended for the timing metadata or page.
        constexpr uint32_t pageCapacity = 509;
        constexpr size_t scratchBytes = pageCapacity * sizeof(uint64_t);
        for (const size_t size : {sizeof(TimedPass), scratchBytes, sizeof(GpuTimingResult)})
        {
            Fixture f;
            GpuTimings pool(f.device, {1, pageCapacity, scratchBytes, 1});
            TimingRequest request{pool, TimingMode::All};
            rhi::test::AllocationCounts counts;
            const auto failed = [&]
            {
                rhi::test::AllocationCounter counter(f.fixture, 1, counts);
                f.fixture.SetTimestampProbe([&] { counter.FailNextAllocationOfSize(size); });
                return f.Record(request, true);
            }();
            f.fixture.SetTimestampProbe({});
            Require(std::holds_alternative<rhi::RhiError>(failed) &&
                        request.decision.issue == TimingIssue::AllocationFailed &&
                        !pool.Pending() && !f.fixture.GetBeginAttempts() && !f.state.GetLastUse(),
                    "failed timing preparation must release all preflight storage");
            auto retry = std::get<ExecutionBatch>(f.Record(request, true));
            Require(!retry.Cancel() && !pool.Pending(),
                    "retry after reservation failure leaked storage");
        }
    }
#endif

    void TestUnsupported()
    {
        Fixture f;
        f.fixture.SetTimestampValidBits(0);
        f.request.mode = TimingMode::Off;
        auto off = f.Batch();
        Require(!off.Cancel() && !f.pool.Pending(), "off must not allocate any queries");
        f.request.mode = TimingMode::Graph;
        f.request.fallback = TimingFallback::Skip;
        auto skipped = f.Batch();
        Require(f.request.decision.issue == TimingIssue::Unsupported &&
                    f.request.decision.unsupportedClock == rhi::TimestampSupport::NoValidBits &&
                    !skipped.Cancel() &&
                    f.fixture.GetCommandTrace().find("reset") == std::string::npos,
                "optional timing must preserve execution on unsupported queues");
    }
}

int main()
try
{
    TestIntervals();
    TestQueryFailure();
    TestTerminalQuery(rhi::RhiErrorKind::DeviceLost);
    TestTerminalQuery(rhi::RhiErrorKind::ExecutionUnknown);
    TestCaptureOrder();
    TestAdmission();
    TestDeliveryOrder();
    TestReadFailure();
    TestUnsupported();
#if ORIGO_PLATFORM(WINDOWS)
    TestAllocations();
#endif
    TestFault(rhi::RhiErrorKind::ExecutionUnknown);
    TestFault(rhi::RhiErrorKind::DeviceLost);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
