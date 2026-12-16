#include "WorkSettlementTests.h"

#include "SceneCancellation.h"
#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"

#include <origo/core/Bytes.h>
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

        struct MapFault
        {
            rhi::RhiErrorKind kind;
            bool failChecks;
        };

        constexpr std::array kPaths{CollectionPath::Retry, CollectionPath::Poll,
                                    CollectionPath::Close};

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
                const WorkReadbackIds ids(backend.GetReadbackIds().subspan(before), probes.size(),
                                          config.compact, {.consume = config.detailed},
                                          config.statistics);
                const auto data = ProbeRecord(receipt, instance, mesh, material, enabled);
                backend.SetReadbackBytes(ids.firstProbe, core::Bytes(data));
                const CubeWorkScript<kCubeFaces> script(receipt, instance, mesh, material, enabled);
                if (!config.statistics)
                {
                    backend.SetReadbackBytes(ids.fixed, core::Bytes(script.items));
                    if (config.compact)
                    {
                        backend.SetReadbackBytes(ids.list, core::Bytes(script.items));
                    }
                }
                if (config.compact)
                {
                    backend.SetReadbackBytes(ids.counts, core::Bytes(script.counts));
                    backend.SetReadbackBytes(ids.bucket, core::Bytes(script.bucket));
                    backend.SetReadbackBytes(ids.diagnostics, core::Bytes(script.diagnostics));
                }
                if (config.detailed)
                {
                    backend.SetReadbackBytes(ids.checks, core::Bytes(script.checks));
                }
                return ids;
            }
            void CheckTerminal(MapFault fault)
            {
                const auto first = SubmitMixed().publication;
                const auto ids = Script(first, 0, true);
                const size_t copies = backend.GetReadbackIds().size();
                backend.FailReadback(fault.failChecks ? ids.checks : ids.firstProbe, fault.kind);
                // Keep a second mixed submission in flight when the first group faults.
                const auto second = SubmitMixed().publication;
                backend.Complete(first.point);
                const auto failed = session->Poll();
                const auto& diagnostic = failed.settlement.diagnostic;
                Require(diagnostic && diagnostic->kind == SceneSessionErrorKind::Terminal &&
                            std::get<rhi::RhiError>(diagnostic->cause).kind == fault.kind &&
                            failed.geometryWork.empty() &&
                            failed.probes.size() == (fault.failChecks ? 1u : 0u) &&
                            (!fault.failChecks ||
                             (failed.probes.front().publication.sequence == first.sequence &&
                              Take(failed.probes.front().value).material == material)) &&
                            !failed.settlement.probesPending &&
                            !failed.settlement.geometryWorkPending &&
                            !failed.settlement.pendingPoint,
                        "A terminal map must preserve only already delivered observations");
                const auto closed = session->Close();
                const auto again = session->Poll();
                Require(closed.status == SceneCloseStatus::Faulted && closed.canDestroy &&
                            again.probes.empty() && again.geometryWork.empty() &&
                            std::get<SceneSessionError>(Submit()).kind ==
                                SceneSessionErrorKind::Terminal &&
                            session->GetState().sequence == second.sequence &&
                            backend.GetSubmitAttempts() == 2 && !backend.GetWaitAttempts() &&
                            backend.GetMapAttempts() == (fault.failChecks ? copies : 1u) &&
                            backend.RetainsNativeDevice() ==
                                (fault.kind == rhi::RhiErrorKind::ExecutionUnknown),
                        "Quarantine retried a mixed submission or lost its in-flight ownership");
                session.reset();
                const auto shutdown = std::move(backend.GetDevice()).Shutdown();
                Require(shutdown && shutdown->kind == fault.kind && !backend.HasBackendViolations(),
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
        for (auto path : kPaths)
        {
            MixedSubmission(raster, FixedWorkMode::All, directory).CheckCancellation(path);
            MixedSubmission(compact, FixedWorkMode::CompareFrustum, directory)
                .CheckCancellation(path);
            MixedSubmission(compact, GeometryWorkInspection::Statistics).CheckCancellation(path);
        }
    }

    void CheckDetailedSettlement(const SceneShaderArtifacts& shaders)
    {
        for (auto path : kPaths)
        {
            MixedSubmission(shaders, GeometryWorkInspection::Detailed).CheckCancellation(path);
        }
        for (auto kind : {rhi::RhiErrorKind::DeviceLost, rhi::RhiErrorKind::ExecutionUnknown})
        {
            for (bool failChecks : {false, true})
            {
                MixedSubmission(shaders, GeometryWorkInspection::Detailed)
                    .CheckTerminal({kind, failChecks});
            }
        }
    }
}
