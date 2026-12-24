#include "GraphChecks.h"
#include <origo/app/ExecutionRun.h>
#include <origo/rhi/test/ExecutionReceipt.h>
#include <origo/rhi/test/TestDevice.h>
#if ORIGO_TEST_GRAPH_CAPTURE
#include <origo/app/GraphCapture.h>
#include <origo/capture/EvidenceIndex.h>
#endif
#if ORIGO_TEST_GRAPH_SNAPSHOTS
#include <origo/capture/Package.h>
#endif
#if ORIGO_TEST_GRAPH_PROFILE
#include <origo/app/GraphProfile.h>
#if ORIGO_TEST_GRAPH_CAPTURE
#include <origo/app/ProfileProjection.h>
#endif
#endif

#include <algorithm>
#include <iostream>

namespace origo::checks
{
    namespace
    {
        using Fixture = rhi::test::TestDevice;
        using Status = rhi::AcquireStatus;
        constexpr rhi::Extent2D kExtent{97, 61};
        enum class Case
        {
            Present,
            NotReady,
            Timeout,
            OutOfDate,
            AcquireError,
            RecordError,
            Reject,
            Retry,
            Expired,
            Failed
        };
        struct Trace
        {
            rg::CommandCounts counts{};
            rg::ExecutionObservation observation;
            rg::TimingRequest timing;
            Trace(rg::ExecutionIds& ids, uint64_t op, rg::GpuTimings& pool)
                : observation{ids, op, {}, &counts}, timing{pool, rg::TimingMode::All}
            {
            }
        };
        struct Operation
        {
            Trace primary, output;
            std::optional<Source> source;
            std::optional<Status> skipped;
#if ORIGO_TEST_GRAPH_CAPTURE
            std::optional<capture::Submission> evidence;
#endif
            size_t draws = 0;
            Operation(rg::ExecutionIds& ids, rg::GpuTimings& pool, uint64_t op)
                : primary(ids, op, pool), output(ids, op, pool)
            {
            }
        };
#if ORIGO_TEST_GRAPH_PROFILE
        namespace p = profiling;
        p::AcquireSkip SkipReason(std::optional<Status> skipped)
        {
            if (!skipped)
            {
                return p::AcquireSkip::None;
            }
            if (*skipped == Status::NotReady)
            {
                return p::AcquireSkip::NotReady;
            }
            if (*skipped == Status::Timeout)
            {
                return p::AcquireSkip::Timeout;
            }
            return p::AcquireSkip::OutOfDate;
        }
#endif

        // One consumer of Poll. Match both readers (the run record checks and History)
        // against the original observations, even after the active workload has changed.
        struct Sequence
        {
            rhi::Device& device;
            rg::ExecutionIds ids;
            rg::GpuTimings timings{device, {4, 4, 128, 4}};
#if ORIGO_TEST_GRAPH_CAPTURE
            // Two operations, one pending and one settled version each. No Work storage.
            static constexpr capture::RetentionBudget kRetention{2, 4, 4, 0, 8 * 1024};
            capture::EvidenceIndex evidenceIndex{ids.Run(), {2, 16, 4096, 0, 0, 0}, kRetention};
#endif
            Background background;
            std::optional<Snapshot> last;
#if ORIGO_TEST_GRAPH_PROFILE
            p::History history{ids.Run(), 1,
                               app::ProfileHistoryBudget(4, 8, 2, app::kProfileBudgetBytes)};
#endif
            Sequence(rhi::Device& gpu, std::span<const std::byte> shader, uint64_t run)
                : device(gpu), ids(run), background(gpu, kExtent, shader)
            {
            }
            void Publish(Operation& op, bool window)
            {
#if ORIGO_TEST_GRAPH_CAPTURE
                const auto& graphics = device.GetGraphicsQueue();
                const auto primary = app::CaptureGraph(graphics, op.source->point,
                                                       op.primary.observation, &op.primary.timing);
                Require(primary.has_value(), "missing independent submission");
                auto& evidence = op.evidence.emplace(*primary, op.source->revision);
                if (op.output.observation.result.point)
                {
                    const auto output = app::CaptureGraph(graphics, *last->run.point,
                                                          op.output.observation, &op.output.timing);
                    Require(output && graphics.Owns(last->input.point) &&
                                evidence.BindOutput(*output, last->input.point.GetValue(),
                                                    last->input.revision, window),
                            "wrong independent color source");
                }
                if (op.skipped)
                {
                    using Skip = capture::AcquireSkip;
                    evidence.skipped = *op.skipped == Status::NotReady  ? Skip::NotReady
                                       : *op.skipped == Status::Timeout ? Skip::Timeout
                                                                        : Skip::OutOfDate;
                }
                Require(evidenceIndex.Append(evidence), "independent publication was not indexed");
#endif
#if ORIGO_TEST_GRAPH_PROFILE
                p::Sample row{};
                row.key = {ids.Run(), 1, op.primary.observation.operation};
                row.step = history.Size() + 1;
                row.attempt = p::Attempt::Submitted;
                row.color = op.source->revision;
                row.draws = op.draws;
                std::ranges::copy(op.draws ? std::string_view("Quadrants")
                                           : std::string_view("Clear"),
                                  row.workload.begin());
                row.acquireSkip = SkipReason(op.skipped);
                app::DescribeGraph(row.sceneGraph, op.primary.observation, op.primary.timing);
                app::DescribeGraph(row.outputGraph, op.output.observation, op.output.timing);
                if (row.outputGraph.id.point)
                {
                    row.producerColor = last->input.revision;
                    row.producerPoint = last->input.point.GetValue();
                    row.presentation =
                        window ? p::Presentation::Pending : p::Presentation::Offscreen;
                }
                Require(history.Append(row).has_value(), "history rejected operation");
#else
                (void)op;
                (void)window;
#endif
            }
            void Drain(Operation& a, Operation& b)
            {
                std::array<const Trace*, 4> traces{&a.primary, &a.output, &b.primary, &b.output};
                constexpr std::array<std::string_view, 4> names{"Quadrants", "Composite", "Clear",
                                                                "Composite"};
                const size_t count = b.output.observation.result.point ? 4 : 3;
                Require(timings.Pending() == count, "missing or extra timing group");
                std::array<std::unique_ptr<rg::GpuTimingResult>, 4> results;
                for (size_t poll = 0; poll < count; ++poll)
                {
                    auto delivery = timings.Poll();
                    Require(delivery && delivery->point &&
                                device.GetGraphicsQueue().Owns(*delivery->point),
                            "missing timing or wrong queue");
                    const auto iter = std::ranges::find_if(
                        traces,
                        [&](auto trace) { return trace->observation.result.key == delivery->key; });
                    const auto index = static_cast<size_t>(iter - traces.begin());
                    const auto measured = delivery->Measure();
                    Require(index < count && !results[index] &&
                                delivery->point->GetValue() == (*iter)->observation.result.point &&
                                std::holds_alternative<rhi::TimestampDelta>(measured),
                            "duplicate, foreign or misattributed timing");
                    const auto mode = (*iter)->timing.mode;
                    const auto& plan = delivery->plan;
                    Require(plan.decision.actual == mode, "unexpected timing fallback");
                    if (mode == rg::TimingMode::Graph)
                    {
                        Require(plan.passes.empty(), "unrequested pass timing");
                    }
                    else
                    {
                        Require(plan.passes.size() == 1 && plan.passes.front().name == names[index],
                                "wrong timed pass");
                        if (mode == rg::TimingMode::Selected)
                        {
                            const auto& pass = plan.passes.front();
                            Require(index == 2 && !pass.occurrence &&
                                        std::holds_alternative<rhi::TimestampDelta>(
                                            delivery->Measure(pass.pass)),
                                    "wrong one-shot timing");
                        }
                    }
#if ORIGO_TEST_GRAPH_CAPTURE
                    const auto& graphics = device.GetGraphicsQueue();
                    const auto ns = std::get<rhi::TimestampDelta>(measured).nanoseconds;
                    auto& original = index < 2 ? *a.evidence : *b.evidence;
                    auto& other = index < 2 ? *b.evidence : *a.evidence;
                    Require(!app::CaptureTiming(other, graphics, *delivery, ns) &&
                                app::CaptureTiming(original, graphics, *delivery, ns) &&
                                !app::CaptureTiming(original, graphics, *delivery, ns),
                            "independent timing misattributed or repeated");
                    Require(evidenceIndex.Update(original),
                            "late timing missed the independent history");
#endif
                    results[index] = std::move(delivery);
                }
                Require(!timings.Pending(), "undrained GPU timing");
#if ORIGO_TEST_GRAPH_CAPTURE
#if ORIGO_TEST_GRAPH_PROFILE
                app::ProfileProjection projection(evidenceIndex);
                Require(!projection.Sync(history) && !evidenceIndex.Usage().profileGaps,
                        "independent profile projection failed");
#endif
                for (const auto* op : {&a, &b})
                {
                    const auto& row = *op->evidence;
                    const auto* indexed = evidenceIndex.Find(row.primary.id);
                    Require(indexed && indexed->submission == row &&
                                indexed->payload == capture::PayloadState::Absent &&
                                indexed->profile.has_value() == bool(ORIGO_TEST_GRAPH_PROFILE) &&
                                (!indexed->profile || indexed->profile->draws == op->draws),
                            "independent history changed output or invented scene data");
                    Require(!row.Pending() && !row.publication && !row.counts &&
                                row.work == capture::Delivery::NotSelected &&
                                row.primary.id.point == op->source->point.GetValue() &&
                                row.primary.nanoseconds &&
                                (row.output ? row.output->id.point : 0) ==
                                    op->output.observation.result.point &&
                                (!row.output || row.output->nanoseconds),
                            "independent graph borrowed an output, scene or Work");
                }
#endif
#if ORIGO_TEST_GRAPH_PROFILE
                Require(history.Size() == 2 && history.Pending() == 2,
                        "one row per operation required");
                const auto selected = history.At(1);
                Require(history.Hold(selected), "hold current workload");
                const auto& queue = device.GetGraphicsQueue();
                auto deliver = [&](p::Handle h, const rg::GpuTimingResult& result)
                { return app::DeliverTiming(history, h, queue, result, 3, 100); };
                auto foreign = *results[0];
                ++foreign.key.run;
                Require(!deliver(history.At(0), foreign) && !deliver(selected, *results[0]),
                        "accepted wrong run or operation");
                {
                    Fixture unrelated;
                    auto& other = unrelated.GetDevice().GetGraphicsQueue();
                    auto sameValue = Take(other.Submit(Take(other.Begin())));
                    unrelated.Complete(sameValue);
                    foreign = *results[0];
                    foreign.point = sameValue;
#if ORIGO_TEST_GRAPH_CAPTURE
                    auto pending = *a.evidence;
                    pending.primary.timing = capture::Delivery::Pending;
                    pending.primary.nanoseconds.reset();
                    Require(!app::CaptureTiming(pending, queue, foreign, 1.0) &&
                                !app::CaptureGraph(queue, sameValue, a.primary.observation,
                                                   &a.primary.timing),
                            "accepted a foreign queue with the same numeric point");
#endif
                    Require(sameValue.GetValue() == results[0]->point->GetValue() &&
                                !deliver(history.At(0), foreign),
                            "accepted equal point from a different queue");
                }
                foreign = *results[0];
                foreign.point = results[1]->point;
                Require(!deliver(history.At(0), foreign), "accepted mismatched point");
                foreign.key = results[1]->key;
                foreign.point = results[0]->point;
                Require(!deliver(history.At(0), foreign), "accepted wrong graph role");
                for (size_t index : {1u, 2u, 0u, 3u})
                {
                    if (!results[index])
                    {
                        continue;
                    }
                    const auto handle = history.At(index / 2);
                    Require(deliver(handle, *results[index]) && !deliver(handle, *results[index]),
                            "delivery was not unique");
                    Require(history.At(1) == selected &&
                                history.Find(selected)->Workload() == "Clear",
                            "late update displaced workload");
                }
#if ORIGO_TEST_GRAPH_CAPTURE
                const auto settled = evidenceIndex.Head();
                Require(!projection.Sync(history) && settled == evidenceIndex.Head(),
                        "independent timing reported twice");
#endif
                history.Release(selected);
                Require(history.Pending() == 0 && history.Size() == 2,
                        "pending or duplicate sample");
                for (size_t i = 0; i < 2; ++i)
                {
                    const auto& op = i ? b : a;
                    const auto& row = *history.Find(history.At(i));
                    Require(row.sceneGraph.state == p::Availability::Available &&
                                row.sceneGraph.id.point == op.source->point.GetValue() &&
                                row.color == op.source->revision && row.draws == 1 - i &&
                                row.Workload() == names[2 * i] &&
                                row.acquireSkip == SkipReason(op.skipped),
                            "wrong independent history");
                    Require(!row.scene && !row.sequence && !row.revision && !row.triangles &&
                                !row.workCapacity &&
                                row.work.state == p::Availability::NotSelected &&
                                row.worldToView == std::array<float, 16>{} &&
                                !row.verticalFovRadians && !row.nearPlaneMeters,
                            "fabricated scene, camera or geometry");
                    if (op.output.observation.result.point)
                    {
                        Require(row.outputGraph.state == p::Availability::Available &&
                                    row.outputGraph.id.point ==
                                        op.output.observation.result.point &&
                                    row.producerPoint == row.sceneGraph.id.point &&
                                    row.producerColor == row.color,
                                "lost output after submit");
                    }
                    else
                    {
                        Require(!row.outputGraph.id.point && !row.producerPoint &&
                                    !row.producerColor &&
                                    row.presentation == p::Presentation::NoOutput &&
                                    row.outputGraph.state != p::Availability::Available,
                                "cleanup or skip became output");
                    }
                }
#endif
            }
        };
        // A later readback, timing delivery or export failure cannot erase a real submission.
        void ReportReceipt(const char* name, const char* role, const Trace& trace,
                           const Operation& op)
        {
            const auto& r = trace.observation.result;
            std::cout << "Graph receipt " << name << ' ' << role << ' ' << r.key.run << ' '
                      << r.key.operation << ' ' << r.key.graph << ' ' << r.key.submission << ' '
                      << r.point << ' ' << op.source->revision << std::endl;
        }

        std::vector<std::byte> Produce(Sequence& seq, Operation& op, bool pattern, Fixture* fixture)
        {
            Frame frame;
            const auto color = seq.background.Produce(frame, pattern);
            const auto plan = frame.Compile();
            auto& trace = op.primary;
            const std::array reads{
                rg::CaptureRequest{color.token, rg::PassBoundary::After, rg::TextureRange{}}};
            rg::CapturePool pool(
                seq.device, {1, Take(seq.device.GetCopyFootprint(seq.background.desc)).sizeBytes});
            auto batch =
                frame.Record(seq.device, plan,
                             {.capturePool = &pool,
                              .captures = fixture ? std::span<const rg::CaptureRequest>{}
                                                  : std::span<const rg::CaptureRequest>(reads),
                              .timing = &trace.timing,
                              .observation = &trace.observation});
            auto submitted = Submit(batch, &trace.observation);
            op.source = seq.background.Published();
            if (!fixture)
            {
                ReportReceipt(pattern ? "quadrants" : "clear", "primary", trace, op);
            }
            op.draws = batch.GetRunRecord().commands.size();
            Require(op.source->point.GetValue() == submitted.point.GetValue() &&
                        trace.observation.result.point == submitted.point.GetValue() &&
                        op.draws == (pattern ? 1u : 0u),
                    "independent point or draw count");
#if ORIGO_TEST_GRAPH_PROFILE
            Require(trace.counts.draws == op.draws, "instrumented draw count mismatch");
#endif
            if (fixture)
            {
                fixture->Complete(submitted.point);
                return {};
            }
            auto pixels = ReadPixels(seq.device, submitted, kExtent);
            CheckPixels(pixels, kExtent, pattern);
            return pixels;
        }

        void CheckOutcome(const Operation& op, bool expected, const Snapshot& last, uint64_t prior)
        {
            const auto& result = op.output.observation.result;
            Require(expected == (result.point != 0) &&
                        expected == (result.status == rg::ExecutionStatus::Submitted),
                    "unexpected output submission");
            Require(last.run.point->GetValue() == (expected ? result.point : prior),
                    "last successful output replaced");
        }

#if ORIGO_TEST_GRAPH_SNAPSHOTS
        struct Selection
        {
            capture::HoldKey hold;
            capture::SnapshotReader early;

            void Select(Sequence& seq, const Operation& op)
            {
                auto& index = seq.evidenceIndex;
                const auto operation = op.primary.observation.operation;
                const auto cutoff = index.Head({operation, operation});
                const auto pending = seq.timings.Pending();
                std::array<capture::IndexedEvidence, 1> rows{};
                const auto page = index.Browse({cutoff}, rows);
                const auto& row = rows.front().submission;
                Require(page.status == capture::PageStatus::Ready && page.written == 1 &&
                            !page.more && row == *op.evidence && !row.publication && !row.counts,
                        "wrong independent selection");
                hold = index.Hold(row.primary.id).key;
                early = index.Freeze(hold);
                Require(early && early->row.submission == row && !early->scene &&
                            early->cutoff == cutoff.position &&
                            row.primary.timing == capture::Delivery::Pending &&
                            index.Head(cutoff.range) == cutoff && seq.timings.Pending() == pending,
                        "query consumed an observation or changed the cutoff");
            }

            void Export(Sequence& seq, const Operation& op, const std::filesystem::path& root,
                        const char* name)
            {
                auto& index = seq.evidenceIndex;
                auto late = index.Freeze(hold);
                Require(late && index.Release(hold) && late->row.submission == *op.evidence &&
                            late->cutoff > early->cutoff && !late->scene &&
                            early->row.submission.primary.timing == capture::Delivery::Pending,
                        "independent delivery crossed a freeze boundary");
                const auto save = [&](const auto& reader, const char* suffix)
                {
                    capture::StagedPackage::StageSnapshot(*reader,
                                                          root / (std::string(name) + suffix))
                        .Publish();
                };
                save(early, "-pending");
                save(late, "-settled");
                early = {};
            }
        };
#endif

        void Hardware(rhi::Device& device, std::span<const std::byte> shader,
                      const std::filesystem::path& snapshots, uint64_t run)
        {
            Sequence seq(device, shader, run);
            Operation a(seq.ids, seq.timings, seq.ids.Next());
            if (!snapshots.empty())
            {
                a.primary.timing.mode = a.output.timing.mode = rg::TimingMode::Graph;
            }
            const auto pixels = Produce(seq, a, true, nullptr);
            Frame frame;
            auto target = frame.graph.CreateTexture(
                "Output", {kExtent.width, kExtent.height, kFormat,
                           rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySource});
            auto color = seq.background.Composite(frame, target);
            auto plan = frame.Compile();
            seq.last.emplace(
                Snapshot{rg::SnapshotGraph(plan, {}), {}, seq.background.Imported(frame, plan)});
            rg::TransientPool transients(device);
            rg::CapturePool pool(device,
                                 {1, Take(device.GetCopyFootprint(seq.background.desc)).sizeBytes});
            const std::array reads{
                rg::CaptureRequest{color.token, rg::PassBoundary::After, rg::TextureRange{}}};
            auto& trace = a.output;
            auto batch = frame.Record(device, plan,
                                      {.transients = &transients,
                                       .capturePool = &pool,
                                       .captures = reads,
                                       .timing = &trace.timing,
                                       .observation = &trace.observation});
            auto submitted = Submit(batch, &trace.observation);
            ReportReceipt("quadrants", "output", trace, a);
            std::move(batch).TransferRecording(seq.last->run, &seq.last->graph.synchronization);
            VerifyOutput(device, *seq.last, *a.source, submitted.point);
            Require(ReadPixels(device, submitted, kExtent) == pixels,
                    "composite differs from producer readback");
            seq.Publish(a, false);
            CheckOutcome(a, true, *seq.last, 0);
            Operation b(seq.ids, seq.timings, seq.ids.Next());
#if ORIGO_TEST_GRAPH_SNAPSHOTS
            Selection first, second;
            constexpr std::array targets{rg::TimingTarget{"Clear", 0}};
            if (!snapshots.empty())
            {
                first.Select(seq, a);
                // Apply the pass request only to the next primary. Keep the same timing
                // pool, queue and single Poll path as the graph-only observation.
                b.primary.timing.mode = rg::TimingMode::Selected;
                b.primary.timing.targets = targets;
            }
#endif
            Produce(seq, b, false, nullptr);
            // Deliberately do not request an image. No acquire status should be invented.
            seq.Publish(b, false);
            Require(b.source->point.GetValue() == submitted.point.GetValue() + 1 &&
                        b.source->revision > a.source->revision,
                    "skipped frame must advance only the producer");
            CheckOutcome(b, false, *seq.last, submitted.point.GetValue());
#if ORIGO_TEST_GRAPH_SNAPSHOTS
            if (!snapshots.empty())
            {
                second.Select(seq, b);
            }
#endif
            seq.Drain(a, b);
#if ORIGO_TEST_GRAPH_SNAPSHOTS
            if (!snapshots.empty())
            {
                first.Export(seq, a, snapshots, "quadrants");
                second.Export(seq, b, snapshots, "clear");
                Require(!seq.evidenceIndex.Retained().activeBytes, "leaked independent snapshots");
            }
#endif
            std::cout << "Quadrants: producer=" << a.source->point.GetValue()
                      << " color=" << a.source->revision << " output=" << submitted.point.GetValue()
                      << " draws=" << a.draws << "\nClear: producer=" << b.source->point.GetValue()
                      << " color=" << b.source->revision << " acquire=skipped draws=" << b.draws
                      << "\n";
        }

        void WindowAttempt(Sequence& seq, Operation& op, Fixture& fixture, rhi::Swapchain& chain,
                           Case mode)
        {
            if (mode == Case::NotReady)
            {
                fixture.SkipNextAcquire(Status::NotReady);
            }
            if (mode == Case::Timeout)
            {
                fixture.SkipNextAcquire(Status::Timeout);
            }
            if (mode == Case::OutOfDate)
            {
                fixture.SkipNextAcquire(Status::OutOfDate);
            }
            if (mode == Case::AcquireError)
            {
                fixture.FailNextAcquire();
            }
            auto acquired = chain.Acquire(0);
            if (const auto* skip = std::get_if<Status>(&acquired))
            {
                op.skipped = *skip;
                Require((mode == Case::NotReady && *skip == Status::NotReady) ||
                            (mode == Case::Timeout && *skip == Status::Timeout) ||
                            (mode == Case::OutOfDate && *skip == Status::OutOfDate),
                        "wrong acquire skip reason");
                seq.Publish(op, true);
                return;
            }
            if (mode == Case::AcquireError)
            {
                Require(std::get<rhi::RhiError>(acquired).operation == "fake acquire",
                        "missing acquire failure");
                seq.Publish(op, true);
                return;
            }
            Frame frame;
            const auto info = chain.GetInfo();
            const auto target =
                frame.graph.ImportAcquiredTexture("Window",
                                                  {info.extent.width, info.extent.height,
                                                   info.format, rhi::TextureUsage::ColorAttachment},
                                                  {});
            const auto color = seq.background.Composite(frame, target);
            frame.graph.Export(color.version, {rg::Usage::Present}, rg::TextureRange{});
            const auto plan = frame.Compile();
            Snapshot snap{rg::SnapshotGraph(plan, {}), {}, seq.background.Imported(frame, plan)};
            if (mode == Case::RecordError)
            {
                frame.callbacks.front().record = rg::GraphicsCallback{
                    [](rg::GraphicsContext&)
                    { throw std::runtime_error("injected recording failure"); }};
            }
            auto& trace = op.output;
            auto batch = Take(rg::RecordWindowed(
                plan, seq.device, chain, Take(std::move(acquired)), frame.imports, frame.callbacks,
                {.timing = &trace.timing, .observation = &trace.observation}));
            std::vector<rg::RecordedReadback> reads;
            std::vector<rg::CaptureReadback> captures;
            if (mode == Case::RecordError || mode == Case::Reject)
            {
                if (mode == Case::Reject)
                {
                    Check(batch.GetRecordingError());
                    fixture.RejectNextSubmit();
                    Require(std::holds_alternative<rg::SubmitNotEnqueued>(
                                batch.SubmitWindow(reads, captures, &trace.observation)) &&
                                trace.observation.result.status == rg::ExecutionStatus::NotEnqueued,
                            "missing explicit rejection");
                }
                else
                {
                    Require(batch.GetRecordingError().has_value(), "missing record failure");
                }
                auto cleanup = Take<rhi::ReturnedImage>(batch.CancelWindow());
                trace.observation.result = batch.GetExecution();
                Require(!batch.GetRunRecord().point &&
                            cleanup.point.GetValue() == op.source->point.GetValue() + 1 &&
                            seq.background.Published().point.GetValue() ==
                                op.source->point.GetValue(),
                        "cleanup published an output");
                Require(Take(chain.Present(std::move(cleanup.image))) ==
                            rhi::PresentStatus::Presented,
                        "return failed");
                fixture.Complete(cleanup.point);
                seq.Publish(op, true);
                return;
            }
            Check(batch.GetRecordingError());
            auto submitted = Take(batch.SubmitWindow(reads, captures, &trace.observation));
            std::move(batch).TransferRecording(snap.run, &snap.graph.synchronization);
            VerifyOutput(seq.device, snap, *op.source, submitted.point);
            if (seq.last)
            {
                const auto verify = [&]
                { VerifyOutput(seq.device, snap, *op.source, submitted.point); };
                auto& revision =
                    snap.graph.passes.front().accesses.front().sources.front().importedRevision;
                revision = seq.last->input.revision;
                MustReject("stale sampled color", verify);
                revision = op.source->revision;
                snap.input.point = seq.last->input.point;
                MustReject("wrong producer identity", verify);
                snap.input.point = op.source->point;
                MustReject("wrong producer identity", [&]
                           { VerifyOutput(seq.device, *seq.last, *op.source, submitted.point); });
                MustReject("wrong output point", [&]
                           { VerifyOutput(seq.device, snap, *op.source, *seq.last->run.point); });
            }
            seq.last.emplace(std::move(snap));
            seq.Publish(op, true);
            if (mode == Case::Retry)
            {
                fixture.RejectNextPresent();
            }
            if (mode == Case::Expired)
            {
                fixture.InvalidateNextPresent();
            }
            if (mode == Case::Failed)
            {
                fixture.FailNextPresent();
            }
            auto present = chain.Present(std::move(submitted.image));
            if (mode == Case::Retry)
            {
                auto refused = std::get<rhi::PresentNotEnqueued>(std::move(present));
#if ORIGO_TEST_GRAPH_PROFILE
                Require(seq.history.Find(seq.history.At(1))->presentation ==
                            p::Presentation::Pending,
                        "retry must keep the same pending operation");
#endif
                Require(Take(chain.Present(std::move(refused.image))) ==
                            rhi::PresentStatus::Presented,
                        "retry failed");
            }
            else if (mode == Case::Failed)
            {
                Require(std::get<rhi::RhiError>(present).operation == "fake present",
                        "present error lost");
            }
            else
            {
                Require(Take(std::move(present)) == (mode == Case::Expired
                                                         ? rhi::PresentStatus::OutOfDate
                                                         : rhi::PresentStatus::Presented),
                        "unexpected present status");
            }
#if ORIGO_TEST_GRAPH_PROFILE
            auto handle = seq.history.At(seq.history.Size() - 1);
            auto id = seq.history.Find(handle)->outputGraph.id;
            const auto status = mode == Case::Expired  ? p::Presentation::OutOfDate
                                : mode == Case::Failed ? p::Presentation::Failed
                                                       : p::Presentation::Presented;
            Require(seq.history.Present(handle, id, status) &&
                        seq.history.Find(handle)->presentation == status &&
                        seq.history.Find(handle)->outputGraph.id == id,
                    "presentation replaced submission");
#endif
#if ORIGO_TEST_GRAPH_CAPTURE
            const auto outcome = mode == Case::Expired  ? capture::Presentation::OutOfDate
                                 : mode == Case::Failed ? capture::Presentation::Failed
                                                        : capture::Presentation::Presented;
            Require(op.evidence->Present(app::GraphIdentity(trace.observation.result.key,
                                                            submitted.point.GetValue()),
                                         outcome),
                    "wrong independent presentation");
            Require(seq.evidenceIndex.Update(*op.evidence), "presentation did not reach history");
#endif
            fixture.Complete(submitted.point);
        }

        void CheckOffscreenSettlement(std::span<const std::byte> shader)
        {
            Fixture fixture(kBindings);
            auto& device = fixture.GetDevice();
            Background bg(device, kExtent, shader);
            Frame frame;
            bg.Produce(frame, true);
            const auto plan = frame.Compile();
            const auto check = [&](rg::ExecutionBatch batch, std::string_view error)
            {
                MustReject(error, [&] { Submit(batch); });
                Require(!batch.HasPendingList() && !batch.GetRunRecord().point &&
                            !bg.state.GetLastUse() && !fixture.GetLastSubmittedValue(),
                        "failed offscreen submission left a pending or published graph");
            };
            check(frame.Record(
                      device, plan,
                      {.preamble = [] { return rhi::RhiError{"test", "recording failed"}; }}),
                  "test: recording failed");
            fixture.FailNextEnd();
            check(frame.Record(device, plan), "fake end: recording could not be finalized");
            fixture.RejectNextSubmit();
            check(frame.Record(device, plan), "fake submit: not enqueued");
            auto next = frame.Record(device, plan);
            fixture.Complete(Submit(next).point);
            Require(fixture.GetLastSubmittedValue() == 1 && fixture.GetSubmitAttempts() == 2 &&
                        !fixture.HasBackendViolations(),
                    "failed cancellation blocked reuse");
        }

        void Contracts(std::span<const std::byte> shader)
        {
            CheckOffscreenSettlement(shader);
            using enum Case;
            for (auto mode : {NotReady, Timeout, OutOfDate, AcquireError, RecordError, Reject,
                              Retry, Expired, Failed})
            {
                Fixture fixture(kBindings, true, 1024 * 1024);
                auto chain = fixture.MakeSwapchain(kExtent);
                Sequence seq(fixture.GetDevice(), shader, app::NewExecutionRun());
                Operation a(seq.ids, seq.timings, seq.ids.Next());
                Produce(seq, a, true, &fixture);
                WindowAttempt(seq, a, fixture, chain, Present);
                CheckOutcome(a, true, *seq.last, 0);
                const auto prior = fixture.GetLastSubmittedValue();
                Operation b(seq.ids, seq.timings, seq.ids.Next());
                Produce(seq, b, false, &fixture);
                WindowAttempt(seq, b, fixture, chain, mode);
                const bool submitted = mode == Retry || mode == Expired || mode == Failed;
                const bool returned = mode == Reject || mode == RecordError;
                const size_t points = submitted || returned ? 4 : 3;
                CheckOutcome(b, submitted, *seq.last, prior);
                Require(prior == 2 && fixture.GetLastSubmittedValue() == points &&
                            fixture.GetSubmitAttempts() == points + (mode == Reject) &&
                            fixture.GetPresentAttempts() == points - 2 + (mode == Retry),
                        "unexpected submit or present count");
                if (!submitted)
                {
                    auto& result = b.output.observation.result;
                    const auto saved = result;
                    result.point = prior + 2;
                    result.status = rg::ExecutionStatus::Submitted;
                    MustReject("unexpected output submission",
                               [&] { CheckOutcome(b, false, *seq.last, prior); });
                    result = saved;
                }
                seq.Drain(a, b);
                Require(fixture.GetObservationCounts().timestampReads == (submitted ? 4u : 3u) &&
                            !fixture.HasBackendViolations(),
                        "extra timing reader or backend violation");
                Check(std::move(chain).Shutdown());
            }
        }

    }
}
int main(int argc, char** argv)
{
    using namespace origo;
    using namespace origo::checks;
    try
    {
        Require(argc >= 3, "expected shader and test mode");
        if (argc == 3 && std::string_view(argv[2]) == "--contracts")
        {
            Contracts(ReadShader(argv[1]));
            return 0;
        }
        std::filesystem::path snapshots;
        auto args = std::span(argv + 2, static_cast<size_t>(argc - 2));
#if ORIGO_TEST_GRAPH_SNAPSHOTS
        if (args.size() >= 2 && std::string_view(args.front()) == "--snapshots")
        {
            snapshots = args[1];
            Require(!snapshots.empty(), "missing snapshot directory");
            args = args.subspan(2);
        }
#endif
        auto options = Parse(args);
        Require(!options.window, "independent test is offscreen");
        const auto run = app::NewExecutionRun();
        rhi::tests::ReportRun(run);
        auto shader = ReadShader(argv[1]);
        auto instance = Take(rhi::Instance::Create({options.backend}));
        auto device = OpenDevice(instance, options);
        if (!device)
        {
            return kNoAdapter;
        }
        rhi::tests::ReportExecutionDevice(instance, *device);
        Hardware(*device, shader, snapshots, run);
        Check(std::move(*device).Shutdown());
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
