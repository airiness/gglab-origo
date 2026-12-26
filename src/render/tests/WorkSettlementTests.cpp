#include "WorkSettlementTests.h"

#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"

#include <origo/core/Bytes.h>
#include <origo/core/Platform.h>
#include <origo/render/test/SceneCancellation.h>
#if ORIGO_PLATFORM(WINDOWS)
#include <origo/rhi/test/AllocationCounter.h>
#endif
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <cstring>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        constexpr uint32_t kProbeFace = 4;

        template <typename Value, typename Error> Value Take(std::variant<Value, Error> result)
        {
            core::Require(std::holds_alternative<Value>(result), "Expected operation to succeed");
            return std::get<Value>(std::move(result));
        }

        enum class CollectionPath
        {
            Retry,
            Poll,
            Close
        };

        constexpr std::array kMapErrors{rhi::RhiErrorKind::Backend, rhi::RhiErrorKind::DeviceLost,
                                        rhi::RhiErrorKind::ExecutionUnknown};

        struct MixedSubmission
        {
            rhi::test::TestDevice backend{rhi::BindlessDesc{64, 8}};
            RenderScene scene = Take(RenderScene::Create({1, 1, 1, kCubeFaces}));
            MaterialId material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
            GeometryId mesh;
            InstanceId instance;
            WorkCase config;
            std::optional<FixedWorkFixture> work;
            std::array<SceneProbeRequest, 1> probes;
            SceneViewRequest request{{.extent = {16, 16}}, probes, true};
            std::unique_ptr<SceneSession> session;

            MixedSubmission(const SceneShaderArtifacts& shaders, WorkMode mode,
                            const std::filesystem::path& directory = {})
                : config(mode)
            {
                const auto cube = Cube();
                const auto faces = Faces(material);
                mesh = Take(scene.CreateGeometry(
                    {kCubeVertices, kCubeTriangles, glm::vec3(-1), glm::vec3(1), faces},
                    {cube.positions, cube.triangleIndices, cube.normals}));
                instance = Take(scene.CreateInstance({mesh}));
                probes[0] = {instance, kProbeFace};
                if (const auto* inspection = std::get_if<GeometryWorkInspection>(&mode))
                {
                    request.geometryWork = GeometryWorkRequest{.inspection = *inspection};
                }
                else
                {
                    work.emplace(backend.GetDevice(), directory);
                }
                session = Take(SceneSession::Create(
                    backend.GetDevice(), scene, shaders, 1024,
                    {.maxOutstandingBytes = 2 * config.Bytes({kCubeFaces, kCubeFaces})}));
            }

            auto Submit()
            {
                return work ? work->Submit(*session, request, std::get<FixedWorkMode>(config.mode))
                            : session->SubmitView(request);
            }

            SceneViewReceipt SubmitMixed()
            {
                auto frame = Take(Submit());
                Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted &&
                            frame.publication.probeStatus == SceneProbeStatus::Submitted,
                        "Expected both work and probe observations to enter the queue");
                return frame;
            }

            WorkReadbackIds Script(const ScenePublishReceipt& receipt, size_t before, bool enabled)
            {
                const WorkCase shape(request.geometryWork
                                         ? WorkMode{request.geometryWork->inspection}
                                         : config.mode);
                const WorkReadbackIds ids(backend.GetReadbackIds().subspan(before), probes.size(),
                                          shape.compact, {.consume = shape.detailed},
                                          shape.statistics);
                const auto data = ProbeRecord(receipt, instance, mesh, material, enabled);
                backend.SetReadbackBytes(ids.firstProbe, core::Bytes(data));
                const CubeWorkScript<kCubeFaces> script(receipt, instance, mesh, material, enabled);
                if (!shape.statistics)
                {
                    backend.SetReadbackBytes(ids.fixed, core::Bytes(script.items));
                    if (shape.compact)
                    {
                        backend.SetReadbackBytes(ids.list, core::Bytes(script.items));
                    }
                }
                if (shape.compact)
                {
                    backend.SetReadbackBytes(ids.counts, core::Bytes(script.counts));
                    backend.SetReadbackBytes(ids.bucket, core::Bytes(script.bucket));
                    backend.SetReadbackBytes(ids.diagnostics, core::Bytes(script.diagnostics));
                }
                if (shape.detailed)
                {
                    backend.SetReadbackBytes(ids.checks, core::Bytes(script.checks));
                }
                return ids;
            }

            void CheckMixedDelivery(size_t failures, bool terminal, bool retainColor = false)
            {
                auto buffer = session->CreatePollBuffer();
                const auto first = SubmitMixed().publication;
                Script(first, 0, true);
                const auto before = backend.GetReadbackIds().size();
                request.geometryWork->inspection = GeometryWorkInspection::Statistics;
                std::optional<SceneViewReceipt> held{SubmitMixed()};
                const auto second = held->publication;
                if (!retainColor)
                {
                    held.reset();
                }
                const auto ids = Script(second, before, true);
                if (terminal)
                {
                    backend.FailReadback(ids.diagnostics, rhi::RhiErrorKind::ExecutionUnknown,
                                         []
                                         {
#if ORIGO_PLATFORM(WINDOWS)
                                             rhi::test::AllocationCounter::FailNextAllocation();
#endif
                                             throw std::bad_alloc{};
                                         });
                }
                backend.Complete(second.point);
#if ORIGO_PLATFORM(WINDOWS)
                if (failures)
                {
                    rhi::test::AllocationCounts counts;
                    rhi::test::AllocationCounter counter(backend, second.point.GetValue(), counts);
                    counter.FailNextAllocationOfSize(kCubeFaces * sizeof(GeometryWorkCheck),
                                                     failures);
                    session->PollInto(buffer);
                    Require(!counter.RemainingFailures(),
                            "Detailed allocation fault was not exercised");
                }
                else
#endif
                {
                    session->PollInto(buffer);
                }
#if ORIGO_PLATFORM(WINDOWS)
                if (terminal)
                {
                    static_cast<void>(rhi::test::AllocationCounter::ClearPendingFailure());
                }
#endif
                Require(buffer.probes.size() == 2 &&
                            Take(buffer.probes[0].value).material == material &&
                            Take(buffer.probes[1].value).material == material &&
                            buffer.geometryWork.size() == (terminal ? 1u : 2u) &&
                            buffer.geometryWork[0].publication.sequence == first.sequence,
                        "A ready prefix was lost");
                const auto& value = buffer.geometryWork[0].value;
                if (failures == 2)
                {
                    const auto& error = std::get<GeometryWorkFailure>(value).error;
                    Require(std::get<SceneError>(error.cause).kind == SceneErrorKind::OutOfMemory,
                            "Persistent allocation failure did not settle the item");
                }
                else
                {
                    Require(std::get<GeometryWorkDetails>(value).statistics.observedSequence ==
                                first.sequence,
                            "Detailed result did not survive retry or terminal suffix");
                }
                if (terminal)
                {
                    Require(buffer.settlement.diagnostic &&
                                buffer.settlement.diagnostic->kind ==
                                    SceneSessionErrorKind::Terminal &&
                                backend.RetainsNativeDevice() && !buffer.settlement.probesPending &&
                                !buffer.settlement.geometryWorkPending,
                            "Map diagnostic failure escaped quarantine");
                    if (retainColor)
                    {
                        const auto blocked = session->Close();
                        Require(!blocked.canDestroy &&
                                    blocked.status == SceneCloseStatus::Faulted &&
                                    !blocked.settlement.probesPending &&
                                    !blocked.settlement.geometryWorkPending,
                                "A color lease must block destruction only");
                        held.reset();
                    }
                }
                else
                {
                    Require(std::get<GeometryWorkStatistics>(buffer.geometryWork[1].value)
                                    .observedSequence == second.sequence,
                            "A large item blocked the smaller result");
                }
                session->PollInto(buffer);
                const auto closed = session->Close();
                Require(buffer.probes.empty() && buffer.geometryWork.empty() && closed.canDestroy &&
                            !backend.HasBackendViolations(),
                        "Mixed delivery repeated or prevented shutdown");
                session.reset();
                const auto shutdown = std::move(backend.GetDevice()).Shutdown();
                Require(bool(shutdown) == terminal, "Device fault was lost");
            }

            void CheckIsolation(const ScenePublishReceipt& first, bool probe)
            {
                backend.Complete(first.point);
                const auto result = session->Poll();
                Require(!result.settlement.diagnostic && result.geometryWork.size() == 1 &&
                            result.probes.size() == 1 &&
                            result.geometryWork.front().publication.sequence == first.sequence &&
                            result.probes.front().publication.sequence == first.sequence &&
                            session->GetState().sequence == first.sequence,
                        "A failed map damaged the other destination or publication");
                const auto& workValue = result.geometryWork.front().value;
                const auto& probeValue = result.probes.front().value;
                if (probe)
                {
                    const auto& error = std::get<SceneSessionError>(probeValue);
                    const auto& details = std::get<GeometryWorkDetails>(workValue);
                    Require(std::get<rhi::RhiError>(error.cause).kind ==
                                    rhi::RhiErrorKind::Backend &&
                                details.checks.at(kProbeFace).status == GeometryWorkStatus::Success,
                            "Probe failure damaged the work group");
                }
                else
                {
                    const auto& failure = std::get<GeometryWorkFailure>(workValue);
                    const auto& error = std::get<rhi::RhiError>(failure.error.cause);
                    Require(!failure.evidence && error.kind == rhi::RhiErrorKind::Backend &&
                                Take(probeValue).material == material,
                            "Partial work escaped or damaged a probe");
                }
                const auto again = session->Poll();
                const auto closed = session->Close();
                Require(again.probes.empty() && again.geometryWork.empty() && closed.canDestroy &&
                            closed.status == SceneCloseStatus::Closed,
                        "An observation error was delivered twice or blocked close");
            }

            void CheckTerminal(const ScenePublishReceipt& first, bool probe, rhi::RhiErrorKind kind)
            {
                // Keep a second mixed submission in flight when the first group faults.
                const auto second = SubmitMixed().publication;
                backend.Complete(first.point);
                const auto failed = session->Poll();
                const auto& diagnostic = failed.settlement.diagnostic;
                Require(
                    diagnostic && diagnostic->kind == SceneSessionErrorKind::Terminal &&
                        std::get<rhi::RhiError>(diagnostic->cause).kind == kind &&
                        failed.geometryWork.empty() && failed.probes.size() == (probe ? 0u : 1u) &&
                        (probe || (failed.probes.front().publication.sequence == first.sequence &&
                                   Take(failed.probes.front().value).material == material)) &&
                        !failed.settlement.probesPending &&
                        !failed.settlement.geometryWorkPending && !failed.settlement.pendingPoint,
                    "A terminal map must preserve only already delivered observations");
                const auto closed = session->Close();
                const auto again = session->Poll();
                Require(closed.status == SceneCloseStatus::Faulted && closed.canDestroy &&
                            again.probes.empty() && again.geometryWork.empty() &&
                            std::get<SceneSessionError>(Submit()).kind ==
                                SceneSessionErrorKind::Terminal &&
                            session->GetState().sequence == second.sequence &&
                            backend.GetSubmitAttempts() == 2 && !backend.GetWaitAttempts() &&
                            backend.RetainsNativeDevice() ==
                                (kind == rhi::RhiErrorKind::ExecutionUnknown),
                        "Quarantine retried a mixed submission or lost its in-flight ownership");
            }

            void CheckMapFailure(rhi::RhiErrorKind kind, uint64_t WorkReadbackIds::* target)
            {
                const auto first = SubmitMixed().publication;
                const auto ids = Script(first, 0, true);
                const auto copies = backend.GetReadbackIds().size();
                const bool probe = target == &WorkReadbackIds::firstProbe;
                const bool terminal = kind != rhi::RhiErrorKind::Backend;
                Require(ids.*target != 0, "Missing map fault target");
                backend.FailReadback(ids.*target, kind);
                if (terminal)
                {
                    CheckTerminal(first, probe, kind);
                }
                else
                {
                    CheckIsolation(first, probe);
                }

                // Probe first, then fixed or diagnostics. Detailed checks map last.
                const auto workMaps = target == &WorkReadbackIds::checks ? copies : 2u;
                const auto expectedMaps = probe ? (terminal ? 1u : copies) : workMaps;
                Require(backend.GetMapAttempts() == expectedMaps,
                        "Unexpected map count after fault");
                session.reset();
                work.reset();
                const auto shutdown = std::move(backend.GetDevice()).Shutdown();
                Require((terminal ? shutdown && shutdown->kind == kind : !shutdown) &&
                            !backend.HasBackendViolations(),
                        "Fault settlement lost the original error or released in-flight resources");
            }

            void CheckViewBindings(const ScenePublishReceipt& first)
            {
                const auto& graph =
                    *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(first.graphDiagnostics);
                size_t viewReads = 0;
                for (size_t i = 0; i < graph.run.commands.size(); ++i)
                {
                    const auto& command = graph.run.commands[i];
                    if (command.name != "Build fixed work" && command.name != "Append work" &&
                        command.name != "Consume work" && command.name != "Draw geometry section")
                    {
                        continue;
                    }
                    const auto bytes = backend.GetRecordedConstantBytes(i);
                    SceneAbi::SceneViewConstants view{};
                    Require(bytes.size() >= sizeof(view), "Missing frozen view constants");
                    std::memcpy(&view, bytes.data(), sizeof(view));
                    Require(view.scene.serialLow == first.sequence && view.scene.serialHigh == 0 &&
                                view.scene.revisionLow == first.revision,
                            "Wrong frozen scene root");
                    ++viewReads;
                }
                Require(viewReads ==
                            kCubeFaces + !config.statistics + config.compact + config.detailed,
                        "Unexpected frozen view reader count");
            }

            void CheckDelivery(const ScenePublishReceipt& first, size_t copies)
            {
                const auto delivered = session->Poll();
                const auto& value = delivered.geometryWork.at(0).value;
                const auto* valueArrays = std::get_if<GeometryWorkDetails>(&value);
                const auto& valueStats =
                    valueArrays ? valueArrays->statistics : std::get<GeometryWorkStatistics>(value);
                Require(delivered.settlement.cancellationPending &&
                            !delivered.settlement.pendingPoint &&
                            !delivered.settlement.geometryWorkPending &&
                            !delivered.settlement.probesPending && delivered.probes.size() == 1 &&
                            delivered.geometryWork.size() == 1 &&
                            delivered.probes[0].publication.sequence == first.sequence &&
                            Take(delivered.probes[0].value).material == material &&
                            delivered.geometryWork[0].publication.sequence == first.sequence &&
                            delivered.geometryWork[0].view.extent == rhi::Extent2D{16, 16} &&
                            bool(valueArrays) == !config.statistics &&
                            (!valueArrays ||
                             valueArrays->fixed.at(kProbeFace).sectionIndex == kProbeFace) &&
                            (!config.compact || (valueStats.requestedCount == kCubeFaces &&
                                                 valueStats.observedSequence == first.sequence)) &&
                            (!valueArrays ||
                             valueArrays->list.size() == (config.compact ? kCubeFaces : 0u)) &&
                            (!valueArrays || !config.compact ||
                             valueArrays->list.at(kProbeFace).sectionIndex == kProbeFace) &&
                            (!valueArrays ||
                             valueArrays->checks.size() == (config.detailed ? kCubeFaces : 0u)) &&
                            (!config.detailed ||
                             (valueArrays->checks.at(kProbeFace).sectionIndex == kProbeFace &&
                              valueArrays->checks.at(kProbeFace).status ==
                                  GeometryWorkStatus::Success &&
                              valueArrays->checks.at(kProbeFace).index0 ==
                                  kProbeFace * kFaceVertices)) &&
                            backend.GetMapAttempts() == copies,
                        "Earlier observations did not survive cancellation");
            }

            void CheckCancellation(CollectionPath path)
            {
                const auto first = SubmitMixed().publication;
                static_cast<void>(Script(first, 0, true));
                const size_t copies = backend.GetReadbackIds().size();
                CheckViewBindings(first);
                CancelControl cancel;
                request.view.extent = {32, 32};
                Require(!scene.SetRasterEnabled(instance, false),
                        "Failed to disable the next view");
                backend.RejectNextSubmit();
                const auto attempt = Submit();
                Require(std::get<SceneSessionError>(attempt).kind ==
                                SceneSessionErrorKind::CancellationPending &&
                            session->GetState().sequence == first.sequence &&
                            cancel.attempts == 1 &&
                            backend.GetLastSubmittedValue() == first.point.GetValue() &&
                            backend.GetReadbackIds().size() == 2 * copies,
                        "Cancellation published a view or did not retain a second mixed batch");
                const auto early = session->Poll();
                Require(
                    early.settlement.cancellationPending && early.settlement.geometryWorkPending &&
                        early.settlement.probesPending && early.settlement.pendingPoint &&
                        early.settlement.pendingPoint->GetValue() == first.point.GetValue() &&
                        early.probes.empty() && early.geometryWork.empty() &&
                        !backend.GetMapAttempts(),
                    "An in-flight observation was mapped or cancellation invented a wait point");
                if (path == CollectionPath::Close)
                {
                    const auto closing = session->Close();
                    Require(!closing.canDestroy && closing.settlement.pendingPoint &&
                                Take(backend.GetDevice().GetGraphicsQueue().Wait(
                                    *closing.settlement.pendingPoint, 0)) ==
                                    rhi::CompletionStatus::Timeout,
                            "The pending publication must time out before completion");
                    const auto timeout = session->Close();
                    Require(timeout.status == SceneCloseStatus::Pending && !timeout.canDestroy &&
                                timeout.settlement.cancellationPending &&
                                timeout.settlement.probesPending &&
                                timeout.settlement.geometryWorkPending &&
                                timeout.settlement.pendingPoint &&
                                timeout.settlement.pendingPoint->GetValue() ==
                                    first.point.GetValue() &&
                                !backend.GetMapAttempts(),
                            "Timeout released or mapped pending work");
                }
                backend.Complete(first.point);
                if (path == CollectionPath::Close)
                {
                    const auto close = session->Close();
                    Require(!close.canDestroy && !close.settlement.pendingPoint &&
                                close.settlement.geometryWorkPending &&
                                close.settlement.probesPending && !backend.GetMapAttempts(),
                            "Close consumed the completed observation");
                }
                else if (path == CollectionPath::Retry)
                {
                    Require(std::get<SceneSessionError>(Submit()).kind ==
                                SceneSessionErrorKind::CancellationPending,
                            "Retry slipped past cancellation");
                }
                CheckDelivery(first, copies);
                cancel.allow = true;
                const auto settled = session->Poll();
                Require(!settled.settlement.cancellationPending && settled.geometryWork.empty() &&
                            settled.probes.empty() && backend.GetMapAttempts() == copies,
                        "Cancelled observations reached delivery");
                if (path != CollectionPath::Close)
                {
                    const auto before = backend.GetReadbackIds().size();
                    const auto retry = SubmitMixed();
                    Require(retry.publication.sequence == first.sequence + 1 &&
                                retry.raster.draws == 0 &&
                                retry.publication.revision > first.revision,
                            "Cancellation must preserve the edit and release its reservation");
                    Script(retry.publication, before, false);
                    backend.Complete(retry.publication.point);
                    const auto result = session->Poll();
                    const auto& workData = result.geometryWork.at(0).value;
                    const auto* workDataArrays = std::get_if<GeometryWorkDetails>(&workData);
                    const auto& workDataStats = workDataArrays
                                                    ? workDataArrays->statistics
                                                    : std::get<GeometryWorkStatistics>(workData);
                    Require(
                        result.geometryWork.size() == 1 && result.probes.size() == 1 &&
                            result.probes.front().publication.sequence ==
                                retry.publication.sequence &&
                            !Take(result.probes.front().value).IsRasterEnabled() &&
                            result.geometryWork.front().publication.sequence ==
                                retry.publication.sequence &&
                            result.geometryWork.front().view.extent == rhi::Extent2D{32, 32} &&
                            (!config.compact ||
                             (!workDataStats.requestedCount &&
                              workDataStats.observedSequence == retry.publication.sequence)) &&
                            (!config.detailed ||
                             (workDataArrays && workDataArrays->checks.size() == kCubeFaces &&
                              std::ranges::all_of(
                                  workDataArrays->checks, [](const auto& check)
                                  { return check.status == GeometryWorkStatus::Unwritten; }))) &&
                            !result.settlement.probesPending &&
                            !result.settlement.geometryWorkPending &&
                            backend.GetMapAttempts() == 2 * copies,
                        "The corrected view lost its observations or reused the rejected batch");
                }
                const auto again = session->Poll();
                const auto closed = session->Close();
                Require(again.geometryWork.empty() && again.probes.empty() &&
                            backend.GetMapAttempts() ==
                                (path == CollectionPath::Close ? copies : 2 * copies) &&
                            closed.status == SceneCloseStatus::Closed && closed.canDestroy &&
                            !backend.HasBackendViolations(),
                        "Mixed observations were repeated or leaked at close");
            }
        };
    }

    void CheckFixedSettlement(const SceneShaderArtifacts& raster,
                              const SceneShaderArtifacts& compact,
                              const std::filesystem::path& directory)
    {
        // Exercise each result shape once. The detailed case covers all collection paths.
        MixedSubmission(raster, FixedWorkMode::All, directory)
            .CheckCancellation(CollectionPath::Poll);
        MixedSubmission(compact, FixedWorkMode::CompareFrustum, directory)
            .CheckCancellation(CollectionPath::Poll);
        MixedSubmission(compact, GeometryWorkInspection::Statistics)
            .CheckCancellation(CollectionPath::Poll);
        for (auto kind : kMapErrors)
        {
            MixedSubmission(raster, FixedWorkMode::All, directory)
                .CheckMapFailure(kind, &WorkReadbackIds::fixed);
            MixedSubmission(compact, GeometryWorkInspection::Statistics)
                .CheckMapFailure(kind, &WorkReadbackIds::diagnostics);
        }
    }

    void CheckDetailedSettlement(const SceneShaderArtifacts& shaders)
    {
        MixedSubmission(shaders, GeometryWorkInspection::Detailed)
            .CheckMixedDelivery(0, true, true);
        {
            MixedSubmission sample(shaders, GeometryWorkInspection::Detailed);
            rendergraph::GpuTimings timings(sample.backend.GetDevice(), {1, 2, 16, 1});
            rendergraph::TimingRequest timing{timings, rendergraph::TimingMode::Graph};
            rendergraph::ExecutionIds ids{7};
            SceneExecution execution{{ids, ids.Next()}};
            execution.timing = &timing;
            const auto stale = [&]
            {
                timing.decision.actual = rendergraph::TimingMode::Graph;
                timing.decision.recording.generation = 42;
            };
            const auto cleared = [&]
            {
                return timing.decision.actual == rendergraph::TimingMode::Off &&
                       !timing.decision.recording.generation;
            };
            std::array<SceneProbeRequest, 5> tooMany{};
            stale();
            Require(std::holds_alternative<SceneSessionError>(
                        sample.session->Publish(tooMany, false, &execution)) &&
                        cleared(),
                    "Publish preflight retained prior timing");
            sample.request.probes = tooMany;
            stale();
            Require(std::holds_alternative<SceneSessionError>(
                        sample.session->SubmitView(sample.request, &execution)) &&
                        cleared(),
                    "View preflight retained prior timing");
        }
        MixedSubmission(shaders, GeometryWorkInspection::Detailed).CheckMixedDelivery(0, true);
#if ORIGO_PLATFORM(WINDOWS)
        MixedSubmission(shaders, GeometryWorkInspection::Detailed).CheckMixedDelivery(1, false);
        MixedSubmission(shaders, GeometryWorkInspection::Detailed).CheckMixedDelivery(2, false);
#endif
        for (auto path : {CollectionPath::Retry, CollectionPath::Poll, CollectionPath::Close})
        {
            MixedSubmission(shaders, GeometryWorkInspection::Detailed).CheckCancellation(path);
        }
        for (auto kind : kMapErrors)
        {
            MixedSubmission(shaders, GeometryWorkInspection::Detailed)
                .CheckMapFailure(kind, &WorkReadbackIds::firstProbe);
            MixedSubmission(shaders, GeometryWorkInspection::Detailed)
                .CheckMapFailure(kind, &WorkReadbackIds::checks);
        }
    }
}
