#include "SceneObservationTests.h"

#include "SceneObservations.h"
#include "consumer/GeometryFixture.h"
#include "shaders/SceneLayout.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/render/test/FixedWorkFixture.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <exception>
#include <format>
#include <source_location>

namespace origo::render::test
{
    namespace
    {
        namespace rg = rendergraph;
        using core::Require;
        using Status = GeometryWorkObservationStatus;
        constexpr uint32_t kFaces = 6;
        constexpr uint64_t kItemBytes = 16;
        constexpr uint64_t kCubeBytes = kFaces * kItemBytes;
        constexpr uint64_t kStorageBytes = 1024;
        constexpr uint32_t kDirectDescriptors = 19;
        constexpr uint32_t kWorkDescriptors = kDirectDescriptors + 2;
        constexpr SceneViewDesc kView{.extent = {16, 16}};

        template <typename T, typename... Errors>
        T Take(std::variant<T, Errors...> result,
               std::source_location caller = std::source_location::current())
        {
            if (!std::holds_alternative<T>(result))
            {
                throw std::runtime_error(
                    std::format("{}({}): observation operation failed (alternative {})",
                                caller.file_name(), caller.line(), result.index()));
            }
            return std::get<T>(std::move(result));
        }

        void CheckRouting()
        {
            // The test owns the copies and their opaque serials. Never borrow a session's groups.
            rhi::test::TestDevice backend;
            auto& device = backend.GetDevice();
            auto source = Take(device.CreateBuffer(
                {kItemBytes, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource}));
            auto& queue = device.GetGraphicsQueue();
            auto commands = Take(queue.Begin());
            const auto destination = [&](rg::ResourceIndex index)
            {
                return detail::SceneReadback{
                    index, Take(device.CreateReadbackBuffer(kItemBytes)), kItemBytes, {}};
            };
            const auto copy = [&](const detail::SceneReadback& target)
            {
                const auto handle = target.buffer.GetHandle();
                const auto record = Take(
                    commands.CopyBufferToReadback(source.GetHandle(), handle, {0, 0, kItemBytes}));
                Require(!commands.Barrier(handle,
                                          {rhi::PipelineStage::Copy, rhi::Access::CopyWrite},
                                          {rhi::PipelineStage::Host, rhi::Access::HostRead}),
                        "Could not prepare a readback destination");
                return rg::RecordedReadback{target.resource, handle, record};
            };
            detail::SceneReadbacks reads;
            reads.probes.push_back(destination(3));
            reads.fixed = destination(8);
            const auto extra = destination(11);
            const auto a = copy(reads.probes.front());
            const auto b = copy(*reads.fixed);
            const auto c = copy(extra);
            const auto point = Take(queue.Submit(std::move(commands)));
            const auto& probe = reads.probes.front();
            Require(!reads.Route(std::array{b, a}) && probe.record && reads.fixed->record,
                    "Routing depended on copy order");
            Require(!reads.Route(std::array{b, a, b}) && probe.record && !reads.fixed->record,
                    "Duplicate work invalidated the wrong result");
            auto wrong = a;
            wrong.buffer = b.buffer;
            Require(!reads.Route(std::array{wrong, b}) && !probe.record && reads.fixed->record,
                    "A mismatched handle escaped routing");
            const auto orphan = reads.Route(std::array{b, c, a});
            Require(orphan && orphan->field == "unclaimedReadback" && probe.record &&
                        reads.fixed->record,
                    "An unclaimed record was lost or damaged independent targets");
            Require(!reads.Route(std::array{a}) && probe.record && !reads.fixed->record,
                    "Missing work escaped routing");

            detail::GeometryWorkObservations observations({kItemBytes});
            detail::GeometryWorkObservations::Reservation reservation;
            Require(!observations.Reserve(reservation, kView, 1) && reservation.IsGranted(),
                    "Could not reserve one work item");
            const ScenePublishReceipt receipt{1, 1, 1, point, {}, 0, SceneProbeStatus::Submitted};
            observations.Commit(reservation, receipt, glm::mat4(1), std::move(*reads.fixed));
            backend.Complete(point);
            std::vector<GeometryWorkResult> results;
            observations.PrepareResults(point.GetValue(), results);
            Require(!observations.Deliver(device, results) && results.size() == 1 &&
                        std::get<SceneError>(std::get<SceneSessionError>(results[0].fixed).cause)
                                .field == "readbackRecord" &&
                        !backend.GetMapAttempts() && !observations.HasPending(),
                    "Missing work must deliver one observation error without mapping");
            Require(std::holds_alternative<rhi::ReadbackBufferMapping>(
                        detail::MapSceneObservation(device, probe, kItemBytes)) &&
                        !backend.HasBackendViolations(),
                    "The independent copy did not retain its original record and owner");
        }

        struct Fixture
        {
            Fixture(rhi::test::TestDevice& backend, const SceneShaderArtifacts& shaders,
                    const std::filesystem::path& directory, GeometryWorkBudget budget)
                : backend(backend), work(backend.GetDevice(), directory)
            {
                const auto cube = Cube();
                const auto faces = Faces(material);
                geometry = Take(
                    scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), faces},
                                         {cube.positions, cube.triangleIndices, cube.normals}));
                instance = Take(scene.CreateInstance({geometry}));
                requests = {SceneProbeRequest{instance, 4}, SceneProbeRequest{instance, 3}};
                session = Take(SceneSession::Create(backend.GetDevice(), scene, shaders,
                                                    kStorageBytes, budget));
            }

            ~Fixture()
            {
                // A failed assertion must not be replaced by the session's destruction check.
                if (std::uncaught_exceptions())
                {
                    auto closed = session->Close();
                    if (closed.settlement.pendingPoint)
                    {
                        backend.Complete(*closed.settlement.pendingPoint);
                    }
                    static_cast<void>(session->Poll());
                    static_cast<void>(session->Close());
                }
            }

            auto Submit(size_t count = 0)
            {
                return work.Submit(*session, {kView, std::span(requests).first(count), true});
            }

            void ScriptProbe(const ScenePublishReceipt& receipt, uint64_t resource)
            {
                SceneAbi::ProbeResult data{};
                data.valid = 1;
                data.revisionLow = static_cast<uint32_t>(receipt.revision);
                data.serialLow = static_cast<uint32_t>(receipt.sequence);
                data.instanceSlot = instance.GetSlot();
                data.instanceGeneration = instance.GetGeneration();
                data.geometrySlot = geometry.GetSlot();
                data.geometryGeneration = geometry.GetGeneration();
                data.materialSlot = material.GetSlot();
                data.materialGeneration = material.GetGeneration();
                backend.SetReadbackBytes(resource, core::Bytes(data));
            }

            void Close()
            {
                const auto closed = session->Close();
                Require(closed.canDestroy && closed.status == SceneCloseStatus::Closed &&
                            !backend.HasBackendViolations(),
                        "Observation fixture did not settle");
            }

            rhi::test::TestDevice& backend;
            FixedWorkFixture work;
            RenderScene scene = Take(RenderScene::Create({1, 1, 1, kFaces}));
            MaterialId material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
            GeometryId geometry;
            InstanceId instance;
            std::array<SceneProbeRequest, 2> requests{};
            std::unique_ptr<SceneSession> session;
        };

        void CheckAffineView(const SceneShaderArtifacts& shaders,
                             const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {kCubeBytes, 1});
            auto& session = *f.session;
            const auto revision = session.GetState().acceptedRevision;
            auto view = kView;
            for (int column = 0; column < 4; ++column)
            {
                view = kView;
                view.worldToView[column].w += 0.125f;
                const auto error = std::get<SceneSessionError>(
                    f.work.Submit(session, {view}, FixedWorkMode::Frustum));
                const auto state = session.GetState();
                Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                            std::get<SceneError>(error.cause).field == "worldToView" &&
                            !state.publishedRevision && !state.sequence &&
                            state.acceptedRevision == revision && !backend.GetBeginAttempts() &&
                            backend.GetReadbackIds().empty() &&
                            !session.Poll().settlement.geometryWorkPending,
                        "Non-affine culling must fail before recording or charging the session");
            }
            {
                const auto retry = Take(f.work.Submit(session, {kView}, FixedWorkMode::Frustum));
                Require(
                    retry.geometryWorkStatus == Status::Submitted &&
                        retry.publication.sequence == 1 && retry.publication.revision == revision &&
                        retry.publication.uploadCounts[0] == 1 && retry.raster.draws == kFaces,
                    "A corrected view must publish all original edits with the sole work group");
                backend.Complete(retry.publication.point);
            }
            Require(session.Poll().geometryWork.size() == 1, "Missing corrected observation");
            {
                const auto all = Take(f.work.Submit(session, {view}));
                Require(all.geometryWorkStatus == Status::Submitted && all.raster.draws == kFaces,
                        "Unculled work must still accept a finite non-affine view");
                backend.Complete(all.publication.point);
            }
            Require(session.Poll().geometryWork.size() == 1, "Missing unculled observation");
            {
                const auto direct = Take(session.SubmitView({view}));
                Require(direct.geometryWorkStatus == Status::None && direct.raster.draws == kFaces,
                        "Direct submission must still accept a finite non-affine view");
                backend.Complete(direct.publication.point);
            }
            f.Close();
        }

        void CheckBudget(const SceneShaderArtifacts& shaders,
                         const std::filesystem::path& directory)
        {
            for (const auto limits :
                 {GeometryWorkBudget{kCubeBytes - 1}, GeometryWorkBudget{kCubeBytes, 0}})
            {
                rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
                Fixture f(backend, shaders, directory, limits);
                const auto error = std::get<SceneSessionError>(f.Submit(1));
                const auto& demand = std::get<GeometryWorkBudgetError>(error.cause);
                Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                            demand.requiredBytes == kCubeBytes && demand.requiredGroups == 1 &&
                            demand.capacity.maxOutstandingBytes == limits.maxOutstandingBytes &&
                            demand.capacity.maxOutstandingGroups == limits.maxOutstandingGroups &&
                            !f.backend.GetBeginAttempts() && f.backend.GetReadbackIds().empty(),
                        "Permanent budget failure must identify the request and both limits");
                {
                    const auto direct = Take(f.session->SubmitView({.view = kView}));
                    Require(direct.geometryWorkStatus == Status::None &&
                                direct.publication.sequence == 1 &&
                                f.backend.GetReadbackIds().empty(),
                            "Plain views must not request work");
                    f.backend.Complete(direct.publication.point);
                }
                f.Close();
            }
            for (const auto limits :
                 {GeometryWorkBudget{2 * kCubeBytes, 3}, GeometryWorkBudget{3 * kCubeBytes, 2}})
            {
                rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
                Fixture f(backend, shaders, directory, limits);
                for (unsigned i = 0; i < 2; ++i)
                {
                    const auto frame = Take(f.Submit());
                    Require(frame.geometryWorkStatus == Status::Submitted,
                            "The first two groups must fit");
                    f.backend.Complete(frame.publication.point);
                }
                const auto before = f.backend.GetReadbackIds().size();
                const auto dispatches = f.backend.GetDispatchAttempts();
                {
                    const auto full = Take(f.Submit(1));
                    const auto& receipt = full.publication;
                    const auto& graph = std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                                            receipt.graphDiagnostics)
                                            ->graph;
                    const auto passes = [&](std::string_view name)
                    { return std::ranges::count(graph.passes, name, &rg::PlannedPass::name); };
                    Require(full.geometryWorkStatus == Status::BudgetFull &&
                                receipt.probeStatus == SceneProbeStatus::Submitted &&
                                f.backend.GetReadbackIds().size() == before + 1 &&
                                f.backend.GetDispatchAttempts() == dispatches + 3 &&
                                passes("Clear fixed work") == 1 &&
                                passes("Build fixed work") == 1 && passes("Copy fixed work") == 0 &&
                                passes("Copy scene probe result") == 1 &&
                                std::ranges::count_if(
                                    graph.exports, [](const auto& access)
                                    { return access.use.usage == rg::Usage::HostRead; }) == 1,
                            "A full work budget must omit only the work copy and destination");
                    f.ScriptProbe(receipt, f.backend.GetReadbackIds().back());
                    f.backend.Complete(receipt.point);
                }
                const auto ready = f.session->Poll();
                Require(ready.geometryWork.size() == 2 && ready.probes.size() == 1 &&
                            ready.geometryWork[0].publication.sequence == 1 &&
                            ready.geometryWork[1].publication.sequence == 2 &&
                            ready.probes[0].publication.sequence == 3 &&
                            Take(ready.probes[0].value).material == f.material,
                        "The two budgets must settle independently");
                const auto next = Take(f.Submit()).publication;
                f.backend.Complete(next.point);
                const auto again = f.session->Poll();
                Require(again.geometryWork.size() == 1 &&
                            again.geometryWork[0].publication.sequence == next.sequence,
                        "Delivery did not release both limits");
                f.Close();
            }
        }

        void CheckFullProbeBudget(const SceneShaderArtifacts& shaders,
                                  const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {kCubeBytes});
            for (unsigned i = 0; i < 2; ++i)
            {
                const auto receipt = Take(f.session->Publish(std::span(f.requests).first(1)));
                f.ScriptProbe(receipt, backend.GetReadbackIds().back());
                backend.Complete(receipt.point);
            }
            {
                const auto frame = Take(f.Submit(1));
                Require(frame.publication.probeStatus == SceneProbeStatus::BudgetFull &&
                            frame.geometryWorkStatus == Status::Submitted &&
                            backend.GetReadbackIds().size() == 3,
                        "Full probes must not suppress work or allocate another probe");
                backend.Complete(frame.publication.point);
                const auto result = f.session->Poll();
                Require(result.probes.size() == 2 && result.geometryWork.size() == 1 &&
                            result.geometryWork.front().publication.sequence ==
                                frame.publication.sequence &&
                            Take(result.probes.front().value).material == f.material &&
                            Take(result.probes.back().value).material == f.material,
                        "A full probe budget changed work delivery");
            }
            f.Close();
        }

        void CheckFullWorkDescriptors(const SceneShaderArtifacts& shaders,
                                      const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{kWorkDescriptors, 8});
            Fixture f(backend, shaders, directory, {kCubeBytes});
            const auto first = Take(f.Submit()).publication;
            backend.Complete(first.point);
            // Reclaim the initial dispatch descriptors without polling away the ready group.
            Require(Take(backend.GetDevice().GetGraphicsQueue().Query(first.point)) ==
                        rhi::CompletionStatus::Completed,
                    "The initial descriptor set has not retired");
            // A no-edit redraw needs the reserved slot, four tables, one raw SRV and both UAVs.
            constexpr uint32_t kRedrawDescriptors = 1 + 4 + 1 + 2;
            auto& device = backend.GetDevice();
            const auto buffer = Take(
                device.CreateBuffer({16, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead}));
            std::vector<rhi::OwnedDescriptor<rhi::DescriptorKind::RawBufferSrv>> held;
            for (uint32_t i = 0; i < kWorkDescriptors - kRedrawDescriptors + 1; ++i)
            {
                held.push_back(Take(device.CreateRawBufferSrv(buffer.GetHandle(), {0, 16})));
            }
            const auto failure = std::get<SceneSessionError>(f.Submit());
            Require(failure.kind == SceneSessionErrorKind::Retry &&
                        std::get<rhi::RhiError>(failure.cause).kind ==
                            rhi::RhiErrorKind::OutOfDescriptors,
                    "BudgetFull incorrectly skipped a work UAV");
            held.pop_back();
            {
                const auto redraw = Take(f.Submit());
                Require(redraw.geometryWorkStatus == Status::BudgetFull &&
                            redraw.publication.sequence == first.sequence + 1 &&
                            !redraw.publication.uploadBytes && backend.GetReadbackIds().size() == 1,
                        "A full observation budget changed the descriptor requirement");
                backend.Complete(redraw.publication.point);
                const auto result = f.session->Poll();
                Require(result.geometryWork.size() == 1 &&
                            result.geometryWork.front().publication.sequence == first.sequence,
                        "A rejected redraw or suppressed copy was delivered");
            }
            f.Close();
        }

        void CheckDescriptors(const SceneShaderArtifacts& shaders,
                              const std::filesystem::path& directory)
        {
            for (uint32_t queries : {0u, 1u, 2u})
            {
                const auto required = kWorkDescriptors + queries;
                for (const auto capacity : {required - 1, required})
                {
                    rhi::test::TestDevice backend(rhi::BindlessDesc{capacity, 8});
                    Fixture f(backend, shaders, directory, {kCubeBytes});
                    if (capacity < required)
                    {
                        const auto failure = std::get<SceneSessionError>(f.Submit(queries));
                        const auto demand = std::get<SceneDescriptorCapacityError>(failure.cause);
                        Require(failure.kind == SceneSessionErrorKind::InvalidWork &&
                                    demand.required == required && demand.capacity == capacity &&
                                    !f.backend.GetBeginAttempts() &&
                                    !f.session->GetState().sequence,
                                "Every fixed work pass needs its own UAV before recording");
                    }
                    else
                    {
                        auto& device = f.backend.GetDevice();
                        const auto buffer = Take(device.CreateBuffer(
                            {16, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead}));
                        const auto held =
                            Take(device.CreateRawBufferSrv(buffer.GetHandle(), {0, 16}));
                        const auto failure = std::get<SceneSessionError>(f.Submit(queries));
                        Require(failure.kind == SceneSessionErrorKind::Retry &&
                                    std::get<rhi::RhiError>(failure.cause).kind ==
                                        rhi::RhiErrorKind::OutOfDescriptors,
                                "Temporary descriptor pressure must be retryable");
                    }
                    const bool exact = capacity == required;
                    {
                        const auto frame = exact ? Take(f.Submit(queries))
                                                 : Take(f.session->SubmitView({.view = kView}));
                        Require(frame.publication.sequence == 1 && frame.raster.draws == kFaces &&
                                    frame.raster.geometryUploads == 1 &&
                                    frame.publication.uploadBytes &&
                                    frame.geometryWorkStatus ==
                                        (exact ? Status::Submitted : Status::None),
                                "Rejected work consumed the reservation or lost accepted edits");
                        f.backend.Complete(frame.publication.point);
                        const auto results = f.session->Poll();
                        Require(results.geometryWork.size() == (exact ? 1u : 0u) &&
                                    results.probes.size() == (exact ? queries : 0u),
                                "Incorrect observation count after retry");
                    }
                    f.Close();
                }
            }
        }

        void CheckMapFailure(const SceneShaderArtifacts& shaders,
                             const std::filesystem::path& directory, bool failWork,
                             rhi::RhiErrorKind kind)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            {
                Fixture f(backend, shaders, directory, {2 * kCubeBytes});
                const auto receipt = Take(f.Submit(1)).publication;
                const auto ids = f.backend.GetReadbackIds();
                f.ScriptProbe(receipt, ids[0]);
                f.backend.FailReadback(ids[failWork ? 1 : 0], kind);
                if (kind != rhi::RhiErrorKind::Backend)
                {
                    // Leave the second mixed batch in flight when the first batch faults.
                    const auto second = Take(f.Submit(1));
                    Require(second.geometryWorkStatus == Status::Submitted &&
                                second.publication.probeStatus == SceneProbeStatus::Submitted,
                            "Both types of observation must be in flight at the fault");
                }
                f.backend.Complete(receipt.point);
                const auto result = f.session->Poll();
                if (kind != rhi::RhiErrorKind::Backend)
                {
                    Require(result.settlement.diagnostic &&
                                result.settlement.diagnostic->kind ==
                                    SceneSessionErrorKind::Terminal &&
                                result.geometryWork.empty() &&
                                result.probes.size() == (failWork ? 1u : 0u) &&
                                !result.settlement.geometryWorkPending &&
                                !result.settlement.probesPending,
                            "A terminal map must stop delivery and settle the remaining groups");
                    const auto closed = f.session->Close();
                    Require(closed.canDestroy && closed.status == SceneCloseStatus::Faulted &&
                                f.session->Poll().geometryWork.empty() &&
                                f.backend.GetMapAttempts() == (failWork ? 2u : 1u),
                            "A terminal observation was retried");
                }
                else
                {
                    Require(!result.settlement.diagnostic && result.geometryWork.size() == 1 &&
                                result.probes.size() == 1 &&
                                std::holds_alternative<SceneSessionError>(
                                    result.geometryWork[0].fixed) == failWork &&
                                std::holds_alternative<SceneSessionError>(result.probes[0].value) !=
                                    failWork &&
                                f.session->GetState().sequence == receipt.sequence,
                            "One failed map damaged the other destination or publication");
                    const auto again = f.session->Poll();
                    Require(again.probes.empty() && again.geometryWork.empty() &&
                                f.backend.GetMapAttempts() == 2,
                            "An observation error was delivered twice");
                    f.Close();
                }
            }
            const auto shutdown = std::move(backend.GetDevice()).Shutdown();
            Require((kind == rhi::RhiErrorKind::Backend ? !shutdown
                                                        : shutdown && shutdown->kind == kind) &&
                        !backend.HasBackendViolations(),
                    "Shutdown lost the original fault or released an in-flight resource");
        }

        void CheckFixtureFailure(const SceneShaderArtifacts& shaders,
                                 const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            const FixedWorkFixture work(backend.GetDevice(), directory);
            auto scene = Take(RenderScene::Create({1, 1, 1, 1}));
            struct ExpectedFailure
            {
            };
            try
            {
                work.Run(scene, shaders, kStorageBytes, {kItemBytes},
                         [&](SceneSession& session)
                         {
                             const auto frame = Take(work.Submit(session, {.view = kView}));
                             backend.Complete(frame.publication.point);
                             throw ExpectedFailure{};
                         });
            }
            catch (const ExpectedFailure&)
            {
                Require(backend.GetMapAttempts() == 1 && !backend.HasBackendViolations(),
                        "A failed validation bypassed fixture settlement");
                return;
            }
            Require(false, "Fixture cleanup hid the original failure");
        }
    }

    void CheckSceneObservations(const SceneShaderArtifacts& shaders,
                                const std::filesystem::path& testShaders)
    {
        CheckRouting();
        CheckFixtureFailure(shaders, testShaders);
        CheckAffineView(shaders, testShaders);
        CheckBudget(shaders, testShaders);
        CheckFullProbeBudget(shaders, testShaders);
        CheckDescriptors(shaders, testShaders);
        CheckFullWorkDescriptors(shaders, testShaders);
        for (bool failWork : {false, true})
        {
            for (auto kind : {rhi::RhiErrorKind::Backend, rhi::RhiErrorKind::DeviceLost,
                              rhi::RhiErrorKind::ExecutionUnknown})
            {
                CheckMapFailure(shaders, testShaders, failWork, kind);
            }
        }
    }
}
