#include "SceneShaderFixture.h"
#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/WorkBudget.h>

#include "WorkEvidence.h"
#include "SceneGpu.h"
#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"
#include "shaders/FixedWorkLayout.h"

#include <origo/core/Bytes.h>
#if defined(ORIGO_TEST_PROFILING)
#include <origo/profiling/Session.h>
#endif
#include <origo/render/SceneSession.h>
#include <origo/rhi/test/AllocationCounter.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace
{
    using namespace origo;
    using namespace origo::render;

    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            std::cerr << message << std::endl;
            std::_Exit(EXIT_FAILURE);
        }
    }

    template <typename Value, typename Error> Value Take(std::variant<Value, Error> result)
    {
        Require(std::holds_alternative<Value>(result), "Expected operation to succeed");
        return std::get<Value>(std::move(result));
    }

    auto MeasureHandoff(rhi::test::TestDevice& backend, const char* label, auto submit)
    {
        const auto submitted = backend.GetLastSubmittedValue();
        rhi::test::AllocationCounts counts;
        auto result = [&]
        {
            rhi::test::AllocationCounter counter(backend, submitted + 1, counts);
            return Take(submit());
        }();
        std::cout << label << " allocations before enqueue: " << counts.beforeEnqueue
                  << ", after enqueue: " << counts.afterEnqueue << '\n';
        Require(backend.GetLastSubmittedValue() > submitted && counts.beforeEnqueue > 0,
                "Measurement did not span a successful submission");
        Require(counts.afterEnqueue == 0,
                "Scene submission must not allocate after successful enqueue");
        return result;
    }

    void CheckCaptureHandoff(rhi::test::TestDevice& backend, SceneSession& session,
                             SceneViewDesc view, GeometryWorkRequest work)
    {
        using Target = WorkCaptureTarget;
        using Ticket = rendergraph::CaptureReadback;
        constexpr size_t kSlots = 2;
        rendergraph::CapturePool pool(backend.GetDevice(),
                                      {kSlots, kSlots * sizeof(SceneAbi::WorkCounts)});
        const auto submit = [&](const char* label, Target target)
        {
            const SceneViewRequest request{.view = view,
                                           .geometryWork = work,
                                           .workCapture = WorkCaptureRequest{target, pool, true}};
            const auto sequence = session.GetState().sequence;
            auto frame =
                MeasureHandoff(backend, label, [&] { return session.SubmitView(request); });
            Require(frame.publication.sequence == sequence + 1 &&
                        frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted,
                    "Capture changed the submission");
            backend.Complete(frame.publication.point);
            Require(session.Poll().geometryWork.size() == 1, "Missing Work delivery");
            return std::move(frame.workCapture);
        };
        auto first = submit("Single capture", Target::CountsBeforeFinalize);
        auto& single = std::get<Ticket>(first);
        Require(single.GetPoint() &&
                    single.GetPoint()->GetValue() == backend.GetLastSubmittedValue() &&
                    single.GetCapture().position == rendergraph::PassBoundary::Before,
                "Single ticket lost its point or capture");
        // A completed but still held ticket leaves only one slot for a two-copy request.
        const auto denied = submit("Capture fallback", Target::CountsAroundAppend);
        const auto& error = std::get<rendergraph::CaptureDiagnostic>(denied);
        Require(error.code == rendergraph::CaptureErrorCode::BudgetExceeded && error.busy &&
                    error.request == 1,
                "Partial reservation did not fall back");
        single.Discard();
        auto next = submit("Paired capture", Target::CountsAroundAppend);
        auto& pair = std::get<WorkCapturePair>(next);
        for (auto* ticket : {&pair.before, &pair.after})
        {
            Require(ticket->GetPoint() &&
                        ticket->GetPoint()->GetValue() == backend.GetLastSubmittedValue() &&
                        ticket->GetCapture().position == (ticket == &pair.before
                                                              ? rendergraph::PassBoundary::Before
                                                              : rendergraph::PassBoundary::After),
                    "Paired ticket lost its point or capture");
            ticket->Discard();
        }
        const auto reused = submit("Reused capture pair", Target::CountsAroundAppend);
        Require(std::holds_alternative<WorkCapturePair>(reused),
                "Discarded tickets still occupied the capture pool");
    }

    void CheckCandidateFailures(rhi::test::TestDevice& backend, SceneSession& session,
                                const SceneViewRequest& request)
    {
        const auto submitted = backend.GetLastSubmittedValue();
        const auto readbacks = backend.GetReadbackIds().size();
        const auto state = session.GetState();
        for (auto bytes : {sizeof(detail::SceneGpu::Work), sizeof(detail::SceneProbeQuery)})
        {
            rendergraph::ExecutionIds ids(1);
            SceneExecution execution{{ids, ids.Next()}};
            rendergraph::CommandCounts counts{.passes = 1};
            execution.graph.commands = &counts;
            execution.graph.result.point = 7;
            const auto result = [&]
            {
                rhi::test::AllocationCounts trial;
                rhi::test::AllocationCounter counter(backend, submitted + 1, trial);
                counter.FailNextAllocationOfSize(bytes);
                return session.SubmitView(request, &execution);
            }();
            Require(!execution.graph.result.point &&
                        counts.passes == (ORIGO_EXPECT_SCENE_COUNTS ? 0u : 1u),
                    "Preflight must clear execution identity and only reset enabled counts");
            const auto& error = std::get<SceneSessionError>(result);
            const auto& cause = std::get<SceneError>(error.cause);
            Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                        cause.kind == SceneErrorKind::OutOfMemory &&
                        cause.operation == "prepare scene submission" && cause.field == "candidate",
                    "Candidate allocation failure lost its cause");
            const auto after = session.GetState();
            const auto poll = session.Poll();
            Require(backend.GetLastSubmittedValue() == submitted &&
                        backend.GetReadbackIds().size() == readbacks &&
                        after.sequence == state.sequence &&
                        after.publishedRevision == state.publishedRevision &&
                        state.acceptedRevision == after.acceptedRevision &&
                        !poll.settlement.geometryWorkPending && !poll.settlement.probesPending &&
                        !poll.settlement.diagnostic && poll.probes.empty() &&
                        poll.geometryWork.empty(),
                    "Failed candidate changed publication state");
            std::cout << "Candidate OOM bytes=" << bytes << " sequence=" << after.sequence
                      << " outstanding groups=0\n";
        }
    }

#if defined(ORIGO_TEST_PROFILING)
    constexpr profiling::Definition<> kHandoff{{"test", "handoff", 1, profiling::Kind::Scope,
                                                "tick", "Synchronous handoff", "operation", "CPU",
                                                profiling::Aggregation::Distribution, "test"}};
#endif

    void CheckPublication(rhi::test::TestDevice& backend, SceneSession& session,
                          const SceneViewRequest& request, GeometryId geometry, MaterialId material)
    {
        const auto instance = request.probes.front().instance;
        const auto first = MeasureHandoff(backend, "Publish",
                                          [&] { return session.Publish(request.probes, true); });
        Require(first.sequence == 1 && first.probeStatus == SceneProbeStatus::Submitted &&
                    first.point.GetValue() == backend.GetLastSubmittedValue() &&
                    std::holds_alternative<std::shared_ptr<const SceneGraphDiagnostics>>(
                        first.graphDiagnostics),
                "Scene submission must hand off the probe group and recorded submission");

        Require(session.Poll().probes.empty() && backend.GetMapAttempts() == 0,
                "An incomplete probe must not be mapped");
        auto value = test::ProbeRecord(first, instance, geometry, material, true);
        value.baseColor = {{1, 0, 0, 1}};
        value.transformedPoint = {{1, 2, 3, 1}};
        backend.SetNextReadbackBytes(core::Bytes(value));
        backend.Complete(first.point);
        const auto completed = session.Poll();
        Require(completed.probes.size() == 1 && backend.GetMapAttempts() == 1,
                "The completed probe must be delivered exactly once");
        const auto& result = completed.probes.front();
        const auto decoded = Take(result.value);
        Require(result.publication.point.GetValue() == first.point.GetValue() &&
                    result.publication.sequence == first.sequence &&
                    result.publication.revision == first.revision &&
                    result.request.instance == instance && decoded.geometry == geometry &&
                    decoded.material == material &&
                    decoded.transformedPoint == glm::vec4(1, 2, 3, 1),
                "The completed probe must keep its publication identity and data");
        const SceneViewRequest plain{.view = request.view, .includeGraphDiagnostics = true};
        rendergraph::ExecutionIds ids(7);
        rendergraph::CommandCounts counts;
        SceneExecution execution{{ids, ids.Next()}};
        execution.graph.commands = &counts;
#if defined(ORIGO_TEST_PROFILING)
        profiling::Session recorder(ids.Run(), 1, 1, 8, 1);
        const auto scope = recorder.Definitions().Register<kHandoff>();
        execution.freeze = execution.build = execution.compile = scope;
        execution.graph.recordScope = execution.graph.submitScope = scope;
        recorder.Select({true, true});
        execution.graph.cpu = recorder.Begin(execution.graph.operation);
        recorder.Select({}); // Stop before enqueue. The active attempt keeps its selection.
#endif
        for (const auto uploads : {1u, 0u})
        {
            const auto frame =
                MeasureHandoff(backend, uploads ? "First upload" : "Resident draw",
                               [&] { return session.SubmitView(plain, &execution); });
            const auto reader = execution.graph.result;
            Require(reader.key.submission && reader.key.operation == execution.graph.operation &&
                        reader.point == frame.publication.point.GetValue(),
                    "The reader must retain the actual scene submission");
            Require(ORIGO_EXPECT_SCENE_COUNTS ? counts.passes && counts.draws
                                              : !counts.passes && !counts.draws,
                    "Command counters must respect the instrumentation build option");
#if defined(ORIGO_TEST_PROFILING)
            if (uploads)
            {
                const auto block = recorder.Finish().value();
                Require(block.key.operation == reader.key.operation &&
                            block.records.scopes.size() == 5,
                        "Stopping profiling must preserve the active attempt");
            }
            else
            {
                Require(!recorder.Finish(), "A reader-only attempt must not write a block");
            }
#endif
            Require(frame.raster.geometryUploads == uploads && !frame.publication.uploadBytes &&
                        frame.publication.revision == first.revision,
                    "Expected first geometry upload followed by a resident draw");
            backend.Complete(frame.publication.point);
            if (uploads)
            {
                execution.graph.operation = ids.Next();
#if defined(ORIGO_TEST_PROFILING)
                execution.graph.cpu = recorder.Begin(execution.graph.operation);
#endif
            }
        }
    }

    void CheckPollFailure(rhi::test::TestDevice& backend, SceneSession& session, size_t failBytes)
    {
        const auto failed = [&]
        {
            rhi::test::AllocationCounts counts;
            rhi::test::AllocationCounter counter(backend, backend.GetLastSubmittedValue(), counts);
            counter.FailNextAllocationOfSize(failBytes);
            return session.Poll();
        }();
        const auto& diagnostic = failed.settlement.diagnostic;
        Require(diagnostic && diagnostic->kind == SceneSessionErrorKind::Retry,
                "Poll must allow retry after result allocation fails");
        const auto& cause = std::get<SceneError>(diagnostic->cause);
        Require(cause.kind == SceneErrorKind::OutOfMemory && cause.field == "observationResults" &&
                    failed.probes.empty() && failed.geometryWork.empty() &&
                    failed.settlement.probesPending && failed.settlement.geometryWorkPending,
                "Failed result preparation must preserve both pending groups");
    }

    void CheckMixed(const SceneShaderArtifacts& shaders, const std::filesystem::path& directory,
                    test::WorkMode mode, test::WorkBudget budget, size_t failBytes,
                    bool rawChecks = false)
    {
        const test::WorkCase config(mode);
        const auto statistics = config.statistics;
        const auto detailed = config.detailed;
        const auto compact = config.compact;
        const auto capacity = budget.capacity;
        const auto instanceCapacity = std::max(1u, budget.recordedInstances);
        const auto workBytes = config.Bytes(budget, rawChecks);
        rhi::test::TestDevice backend{rhi::BindlessDesc{64, 8}};
        auto scene = Take(RenderScene::Create({instanceCapacity, 1, 1, budget.maps}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const std::array sections{GeometrySection{0, 1, material}};
        constexpr std::array<glm::vec3, 3> positions{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
        constexpr std::array<uint32_t, 3> indices{0, 1, 2};
        const auto geometry =
            Take(scene.CreateGeometry({3, 1, {}, {1, 1, 0}, sections}, {positions, indices}));
        const auto instance = Take(scene.CreateInstance({geometry, glm::mat4(1.0f)}));
        auto session = Take(SceneSession::Create(backend.GetDevice(), scene, shaders, 1024,
                                                 {.maxOutstandingBytes = workBytes}));
        const std::array requests{SceneProbeRequest{instance, 0}};
        SceneViewRequest request{{.extent = {16, 16}}, requests, true};
        const test::CompactOptions options{.capacity =
                                               compact ? std::optional{capacity} : std::nullopt,
                                           .record = budget.recordedInstances != 0,
                                           .consume = rawChecks || detailed};
        std::optional<test::FixedWorkFixture> work;
        if (const auto* inspection = std::get_if<GeometryWorkInspection>(&mode))
        {
            request.geometryWork =
                GeometryWorkRequest{.inspection = *inspection, .capacity = capacity};
        }
        else
        {
            work.emplace(backend.GetDevice(), directory);
        }
        // Only one session needs to cross from unpublished to resident before the mixed submit.
        if (detailed && capacity)
        {
            CheckCandidateFailures(backend, *session, request);
            CheckPublication(backend, *session, request, geometry, material);
            CheckCaptureHandoff(backend, *session, request.view, *request.geometryWork);
            CheckCandidateFailures(backend, *session, request);
        }
        if (detailed)
        {
            request.bindingInputs = requests.front();
        }
        std::cout << "Work bytes=" << workBytes << " detailed=" << detailed
                  << " record=" << options.record << " Poll OOM bytes=" << failBytes << '\n';
        const auto before = backend.GetReadbackIds().size();
        const auto mapsBefore = backend.GetMapAttempts();
        std::shared_ptr<const test::WorkEvidence> inspection;
        const auto sequence = session->GetState().sequence;
        const auto submit = [&]
        {
            return work ? work->Submit(*session, request, std::get<test::FixedWorkMode>(mode),
                                       options, &inspection)
                        : session->SubmitView(request);
        };
        const auto observed = MeasureHandoff(backend, "Mixed", submit).publication;
        Require(detailed ? std::holds_alternative<std::shared_ptr<const SceneBindingInputs>>(
                               observed.bindingInputs)
                         : std::holds_alternative<std::monostate>(observed.bindingInputs),
                "Only the requested publications should retain binding inputs");
        Require(observed.sequence == sequence + 1 &&
                    observed.probeStatus == SceneProbeStatus::Submitted &&
                    observed.point.GetValue() == backend.GetLastSubmittedValue(),
                "A mixed observation must advance the publication once");
        const auto value = test::ProbeRecord(observed, instance, geometry, material, true);
        std::vector<SceneAbi::WorkItem> items(budget.maps);
        items.front() = {instance.GetSlot(), 0, instance.GetGeneration(), geometry.GetGeneration()};
        const auto created = backend.GetReadbackIds().subspan(before);
        const test::WorkReadbackIds ids(created, requests.size(), compact, options, statistics);
        if (!statistics)
        {
            backend.SetReadbackBytes(ids.fixed, std::as_bytes(std::span{items}));
        }
        backend.SetReadbackBytes(ids.firstProbe, core::Bytes(value));
        const auto written = std::min(1u, capacity);
        if (compact)
        {
            if (capacity && !statistics)
            {
                backend.SetReadbackBytes(ids.list, std::as_bytes(std::span{items}.first(capacity)));
            }
            backend.SetReadbackBytes(ids.counts, core::Bytes(SceneAbi::WorkCounts{1, 1, 1, 0}));
            backend.SetReadbackBytes(ids.bucket, core::Bytes(SceneAbi::WorkBucket{
                                                     1, written, 1 - written, 1 - written}));
            backend.SetReadbackBytes(
                ids.diagnostics, core::Bytes(SceneAbi::WorkDiagnostics{0, 0, value.serialLow, 0}));
            if (options.consume && capacity)
            {
                const SceneAbi::WorkCheck check{.instanceGeneration = instance.GetGeneration(),
                                                .geometryGeneration = geometry.GetGeneration(),
                                                .materialGeneration = material.GetGeneration(),
                                                .triangleCount = 1,
                                                .index1 = 1,
                                                .index2 = 2,
                                                .status = SceneAbi::kWorkSuccess,
                                                .localPosition = {{0, 0, 0, 1}},
                                                .worldPosition = {{0, 0, 0, 1}}};
                backend.SetReadbackBytes(ids.checks, core::Bytes(check));
            }
            if (options.record)
            {
                std::vector<SceneTestAbi::WorkReservation> records(
                    instanceCapacity, {SceneTestAbi::kWorkEmpty, 0, 0, 0});
                records.front() = {SceneTestAbi::kWorkPassed, 0, 1, written};
                backend.SetReadbackBytes(ids.reservations, std::as_bytes(std::span{records}));
            }
        }
        backend.Complete(observed.point);
        const auto closing = session->Close();
        Require(!closing.canDestroy && !closing.settlement.pendingPoint &&
                    closing.settlement.geometryWorkPending && closing.settlement.probesPending,
                "Close consumed a completed observation");
        CheckPollFailure(backend, *session, failBytes);
        Require((!inspection || !inspection->IsReady()) && backend.GetMapAttempts() == mapsBefore,
                "Poll mapped an observation before preparing both results");
        const auto retry = session->Poll();
        Require(retry.probes.size() == 1 && retry.geometryWork.size() == 1 &&
                    Take(retry.probes.front().value).geometry == geometry &&
                    retry.probes.front().publication.sequence == observed.sequence &&
                    retry.geometryWork.front().publication.sequence == observed.sequence &&
                    retry.probes.front().publication.bindingInputs == observed.bindingInputs &&
                    retry.geometryWork.front().publication.bindingInputs ==
                        observed.bindingInputs &&
                    !retry.settlement.diagnostic && !retry.settlement.probesPending &&
                    !retry.settlement.geometryWorkPending,
                "Retry did not return both original observations");
        const auto& outcome = retry.geometryWork.front().value;
        const auto* data = std::get_if<GeometryWorkDetails>(&outcome);
        const auto& stats = data ? data->statistics : std::get<GeometryWorkStatistics>(outcome);
        std::vector<GeometryWorkItem> expected(budget.maps);
        expected.front() = {instance.GetSlot(), 0, instance.GetGeneration(),
                            geometry.GetGeneration()};
        Require(
            bool(data) == !statistics && (!data || data->fixed == expected) &&
                (!data || std::ranges::equal(data->list, std::span{expected}.first(capacity))) &&
                (!compact || (stats.requestedCount == 1 && stats.effectiveCount == written)),
            "Retry lost work items or counts");
        Require(bool(inspection) == (options.record || rawChecks),
                "Unexpected work evidence after retry");
        if (options.record)
        {
            const auto records =
                inspection->Reservations(backend.GetDevice().GetGraphicsQueue(), observed);
            Require(records.size() == instanceCapacity &&
                        records.front().writtenSections == written,
                    "Retry lost the reservation records");
        }
        if (rawChecks)
        {
            const auto& checks = inspection->Details().checks;
            Require(checks.size() == capacity && !checks.empty() &&
                        checks.front().status == SceneAbi::kWorkSuccess,
                    "Retry lost raw checks");
        }
        if (detailed)
        {
            Require(data && data->checks.size() == capacity &&
                        (!capacity || (data->checks.front().status == GeometryWorkStatus::Success &&
                                       data->checks.front().index2 == 2)),
                    "Retry lost decoded checks");
        }
        const auto again = session->Poll();
        Require(again.probes.empty() && again.geometryWork.empty() &&
                    backend.GetMapAttempts() == mapsBefore + created.size(),
                "Retry delivered an observation twice");
        Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                "The published scene must close without abandoning resources");
    }
}

int main(int argc, char** argv)
{
    std::cout << std::unitbuf;
#if defined(_ITERATOR_DEBUG_LEVEL)
    std::cout << "_ITERATOR_DEBUG_LEVEL=" << _ITERATOR_DEBUG_LEVEL << '\n';
#endif
    Require(argc == 3, "Expected scene and test shader directories");
    const std::filesystem::path directory(argv[1]);
    test::SceneShaderFixture fixture(directory);
    auto programs = fixture.Compact(fixture.Raster(fixture.Metadata()));
    using origo::render::test::FixedWorkMode;
    // Select by delivered storage, not by the culling flag. Use distinct array sizes:
    // a single 16-byte item would hit an MSVC Debug container proxy before Poll's reserve.
    CheckMixed(programs, argv[2], FixedWorkMode::All, {1, 0}, sizeof(SceneProbeResult));
    CheckMixed(programs, argv[2], FixedWorkMode::CompareFrustum, {3, 2},
               2 * sizeof(GeometryWorkItem));
    CheckMixed(programs, argv[2], FixedWorkMode::CompareAll, {1, 0, 2},
               2 * sizeof(test::WorkReservation));
    CheckMixed(programs, argv[2], FixedWorkMode::CompareAll, {1, 1, 3},
               3 * sizeof(test::WorkReservation));
    CheckMixed(programs, argv[2], GeometryWorkInspection::Statistics, {1, 1},
               sizeof(GeometryWorkResult));
    CheckMixed(programs, argv[2], FixedWorkMode::CompareAll, {1, 1}, sizeof(SceneAbi::WorkCheck),
               true);
    programs = fixture.Detailed(programs);
    CheckMixed(programs, argv[2], GeometryWorkInspection::Detailed, {2, 0},
               2 * sizeof(GeometryWorkItem));
    CheckMixed(programs, argv[2], GeometryWorkInspection::Detailed, {1, 1},
               sizeof(GeometryWorkCheck));
    return EXIT_SUCCESS;
}
