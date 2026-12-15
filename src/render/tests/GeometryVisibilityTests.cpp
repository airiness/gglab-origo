#include "GeometryVisibilityTests.h"

#include "SceneCancellation.h"
#include "SceneGpu.h"
#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <iostream>

namespace origo::render::detail
{
    struct SceneGpuTestAccess
    {
        static const auto& Geometry(const SceneGpu& gpu) { return *gpu.m_Geometry->m_Buffer; }

        static const rendergraph::ExecutionPlan& PendingPlan(const SceneGpu& gpu)
        {
            return *gpu.m_PendingPublishCancellation->m_Plan;
        }
    };
}

namespace origo::render::test
{
    namespace
    {
        namespace rg = rendergraph;
        using core::Require;
        using Stage = rhi::PipelineStage;
        using Scope = rhi::AccessScope;
        using Access = rhi::Access;
        using Gpu = detail::SceneGpuTestAccess;
        constexpr auto kBoth = Stage::VertexShader | Stage::ComputeShader;
        constexpr Scope kUpload{Stage::Copy, Access::CopyWrite};
        constexpr Scope kVisible{kBoth, Access::ShaderRead};
        constexpr rhi::BufferRange kStore{0, 2048};
        // Four 32-byte directory entries, then two 768-byte cubes and an untouched tail.
        constexpr std::array kDirectory{rhi::BufferRange{0, 32}, rhi::BufferRange{32, 32}};
        constexpr std::array kBlock{rhi::BufferRange{128, 768}, rhi::BufferRange{896, 768}};
        constexpr SceneViewRequest kDirect{.view = {.extent = {16, 16}},
                                           .includeGraphDiagnostics = true};
        constexpr SceneViewRequest kDetailed{
            .view = kDirect.view,
            .includeGraphDiagnostics = true,
            .geometryWork = GeometryWorkRequest{.inspection = GeometryWorkInspection::Detailed,
                                                .frustumCulling = false}};

        void CheckPoint(const rhi::Queue& queue, std::optional<rhi::SyncPoint> actual,
                        rhi::SyncPoint expected)
        {
            Require(actual && queue.Owns(*actual) && queue.Owns(expected) &&
                        actual->GetValue() == expected.GetValue(),
                    "Geometry use is not tied to the submitted graphics point");
        }

        void CheckHistory(const rg::GpuAccessHistory& history, Stage readers)
        {
            Require(history.writer == kUpload && history.visible.size() == 1 &&
                        history.visible.front() == kVisible && history.readers.size() == 1 &&
                        history.readers.front() == Scope{readers, Access::ShaderRead},
                    "Geometry visibility, actual readers or last writer differ");
        }

        void CheckContents(const rg::ImportSnapshot& snapshot, uint64_t original, bool partial)
        {
            uint64_t offset = 0;
            while (offset < kStore.sizeBytes)
            {
                const auto piece = std::ranges::find_if(
                    snapshot.ranges, [&](const auto& entry)
                    { return std::get<rhi::BufferRange>(entry.range).offsetBytes == offset; });
                Require(piece != snapshot.ranges.end(), "Geometry snapshot has a gap");
                const auto range = std::get<rhi::BufferRange>(piece->range);
                const bool changed = partial && (range == kDirectory[1] || range == kBlock[1]);
                Require(range.sizeBytes &&
                            piece->contentRevision == (changed ? snapshot.stateRevision : original),
                        "A read or partial upload changed the wrong content revision");
                offset += range.sizeBytes;
            }
            Require(offset == kStore.sizeBytes, "Geometry content exceeds the store");
            if (partial)
            {
                for (const auto range : {kDirectory[1], kBlock[1]})
                {
                    Require(std::ranges::find(snapshot.ranges, rg::ResourceRange{range},
                                              &rg::ImportedRange::range) != snapshot.ranges.end(),
                            "Partial upload did not publish both updated intervals");
                }
            }
        }

        // Both receipt diagnostics and a retained, rejected batch expose the actual recording.
        struct Recording
        {
            std::span<const rg::PlannedResource> resources;
            std::span<const rg::PlannedPass> passes;
            std::span<const rg::PlannedAccess> exports;
            const rg::SynchronizationPlan& sync;
            const rg::GraphRunRecord& run;
            size_t id = FindGeometry();

            size_t FindGeometry() const
            {
                const auto it =
                    std::ranges::find(resources, "Scene geometry", &rg::PlannedResource::name);
                Require(it != resources.end() && it->origin == rg::ResourceOrigin::Imported &&
                            std::get<rhi::BufferDesc>(it->spec).sizeBytes == kStore.sizeBytes,
                        "Expected the persistent geometry buffer");
                return static_cast<size_t>(it - resources.begin());
            }

            rg::AccessLocation Find(std::string_view name) const
            {
                const auto pass = std::ranges::find(passes, name, &rg::PlannedPass::name);
                Require(pass != passes.end(), "Missing geometry pass");
                const auto index = static_cast<size_t>(pass - passes.begin());
                const auto& accesses = pass->accesses;
                const auto it = std::ranges::find_if(accesses, [&](const auto& access)
                                                     { return access.input.resource == id; });
                Require(it != accesses.end() &&
                            std::ranges::find(run.passes, index) != run.passes.end(),
                        "Geometry access was not recorded");
                return {rg::Boundary::Pass, index, static_cast<size_t>(it - accesses.begin())};
            }

            const rg::PlannedAccess& At(rg::AccessLocation location) const
            {
                return passes[location.index].accesses[location.access];
            }

            void CheckBarrier(rg::AccessLocation earlier, rg::AccessLocation later,
                              rg::HazardKind kind, Scope source, Scope destination) const
            {
                const auto covers = [&](const rg::PlannedBarrier& barrier)
                {
                    if (barrier.resource != id || barrier.beforePass != later.index ||
                        barrier.physicalRange != rg::ResourceRange{kStore} ||
                        barrier.source != source || barrier.destination != destination)
                    {
                        return false;
                    }
                    return std::ranges::any_of(
                        barrier.hazards,
                        [&](size_t index)
                        {
                            const auto& hazard = sync.hazards.at(index);
                            return hazard.kind == kind && hazard.resource == id &&
                                   hazard.earlier == earlier && hazard.later == later &&
                                   hazard.physicalRange == barrier.physicalRange;
                        });
                };
                Require(
                    std::ranges::any_of(sync.barriers, covers) &&
                        std::ranges::any_of(run.barriers, covers, &rg::RecordedBarrier::barrier),
                    "Missing planned or recorded whole-store geometry dependency");
            }

            void CheckBindings(rg::AccessLocation location, rg::VersionId version,
                               Stage stage) const
            {
                const auto& access = At(location);
                Require(access.mode == rg::AccessMode::Read && access.input == version &&
                            access.use == rg::AccessUse{rg::Usage::ShaderResource, stage} &&
                            access.ranges.size() == 1 &&
                            access.ranges.front() == rg::ResourceRange{kStore},
                        "Geometry reader did not declare the entire final version");
                size_t commands = 0;
                for (const auto& command : run.commands)
                {
                    if (command.pass == location.index)
                    {
                        Require(std::ranges::count(command.accesses, location.access) == 1 &&
                                    std::holds_alternative<rhi::DrawArguments>(command.arguments) ==
                                        (stage == Stage::VertexShader),
                                "A recorded draw or consume dispatch omitted the geometry binding");
                        ++commands;
                    }
                }
                Require(commands == (stage == Stage::VertexShader ? kCubeFaces : 1u),
                        "Expected one draw per cube face or a single consume dispatch");
            }

            void CheckReaders(rg::VersionId version, Stage readers) const
            {
                const auto output = std::ranges::find_if(exports, [&](const auto& entry)
                                                         { return entry.input.resource == id; });
                Require(output != exports.end() && output->input == version &&
                            output->use == rg::AccessUse{rg::Usage::ShaderResource, kBoth} &&
                            output->ranges.size() == 1 &&
                            output->ranges.front() == rg::ResourceRange{kStore},
                        "Geometry must export both shader stages over the entire final version");
                CheckBindings(Find("Geometry Pass"), version, Stage::VertexShader);
                if (readers == kBoth)
                {
                    CheckBindings(Find("Consume work"), version, Stage::ComputeShader);
                }
                const auto& final = sync.finalAccess.at(id);
                Require(final.size() == 1 && final.front().range == rg::ResourceRange{kStore},
                        "Expected whole-buffer physical history");
                CheckHistory(final.front().gpu, readers);
            }

            void CheckUpload(size_t slot, Stage previous) const
            {
                const auto upload = Find("Upload geometry");
                const auto& write = At(upload);
                const std::array<rg::ResourceRange, 2> ranges{kDirectory[slot], kBlock[slot]};
                Require(write.mode == rg::AccessMode::Write && write.output &&
                            write.use.usage == rg::Usage::CopyDestination &&
                            write.coverage == rg::WriteCoverage::FullOverwrite &&
                            std::ranges::is_permutation(write.ranges, ranges),
                        "Geometry copy must overwrite only this directory entry and block");
                if (slot == 0)
                {
                    CheckBarrier(Find("Clear geometry"), upload, rg::HazardKind::WriteAfterWrite,
                                 {Stage::ComputeShader, Access::ShaderReadWrite}, kUpload);
                }
                else
                {
                    const rg::AccessLocation imported{rg::Boundary::Import, id};
                    CheckBarrier(imported, upload, rg::HazardKind::WriteAfterWrite, kUpload,
                                 kUpload);
                    CheckBarrier(imported, upload, rg::HazardKind::WriteAfterRead,
                                 {previous, Access::ShaderRead}, kUpload);
                    for (const auto& recorded : run.barriers)
                    {
                        const auto& barrier = recorded.barrier;
                        if (barrier.resource == id && barrier.beforePass == upload.index &&
                            barrier.source.access == Access::ShaderRead)
                        {
                            Require(barrier.source.stage == previous,
                                    "Upload synchronized a reader that was never submitted");
                        }
                    }
                }
                CheckBarrier(upload, Find("Geometry Pass"), rg::HazardKind::ReadAfterWrite, kUpload,
                             kVisible);
                CheckReaders(*write.output, Stage::VertexShader);
            }

            void CheckImport(const rg::ImportSnapshot& previous) const
            {
                // Graph imports normalize range order; the owner need not store it sorted.
                const auto& initial = resources[id].initial;
                Require(initial.stateRevision == previous.stateRevision &&
                            initial.borrowedRange == previous.borrowedRange &&
                            std::ranges::is_permutation(initial.ranges, previous.ranges),
                        "Geometry did not import the last committed snapshot");
            }

            void CheckReadOnly(const rg::ImportSnapshot& initial) const
            {
                CheckImport(initial);
                for (const auto& pass : passes)
                {
                    for (const auto& access : pass.accesses)
                    {
                        Require(access.input.resource != id || access.mode == rg::AccessMode::Read,
                                "Detailed rewrote the resident geometry");
                    }
                }
                CheckReaders({id, 0}, kBoth);
            }
        };

        Recording Submitted(const SceneViewReceipt& frame, const rg::ImportedResource& geometry,
                            const rhi::Queue& queue, Stage readers)
        {
            const auto& diagnostics = *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                frame.publication.graphDiagnostics);
            const auto& graph = diagnostics.graph;
            const Recording recording{graph.resources, graph.passes, graph.exports,
                                      graph.synchronization, diagnostics.run};
            CheckPoint(queue, recording.run.point, frame.publication.point);
            CheckPoint(queue, geometry.GetLastUse(), frame.publication.point);
            const auto& snapshot = geometry.GetSnapshot();
            Require(snapshot.stateRevision ==
                        recording.resources[recording.id].initial.stateRevision + 1,
                    "A successful view must advance geometry state exactly once");
            for (const auto& piece : snapshot.ranges)
            {
                CheckHistory(piece.gpu.value(), readers);
            }
            return recording;
        }

        void CheckNarrowVisibility(const detail::SceneGpu& gpu, rhi::Device& device)
        {
            const auto& buffer = Gpu::Geometry(gpu);
            auto snapshot = buffer.state.GetSnapshot();
            for (auto& piece : snapshot.ranges)
            {
                piece.gpu->visible.front().stage = Stage::VertexShader;
            }
            const auto handle = buffer.owner.GetHandle();
            rg::ImportedResource narrow(handle, snapshot, buffer.state.GetLastUse());
            rg::Graph graph;
            const auto input = graph.ImportBuffer("Vertex only", handle, buffer.desc, snapshot);
            const auto pass = graph.AddPass("Consume work", rg::PassKind::Compute);
            static_cast<void>(
                graph.Read(pass, input, {rg::Usage::ShaderResource, Stage::ComputeShader}, kStore));
            const auto plan = std::get<rg::ExecutionPlan>(graph.Compile());
            const auto error = std::get<rg::GraphDiagnostic>(rg::PlanSynchronization(plan));
            const std::array imports{rg::ImportBinding{input.GetResourceIndex(), narrow}};
            const auto recorded = rg::RecordOffscreen(plan, device, imports, {});
            const auto* failure = std::get_if<rhi::RhiError>(&recorded);
            Require(error.code == rg::DiagnosticCode::MissingVisibility && error.pass == 0 &&
                        error.range == rg::ResourceRange{kStore} &&
                        error.missingScope == Scope{Stage::ComputeShader, Access::ShaderRead} &&
                        failure &&
                        failure->message.find("lacks visibility for Compute") != std::string::npos,
                    "Vertex-only visibility must fail synchronization planning and recording");
        }

        void ScriptDetailed(rhi::test::TestDevice& backend, const ScenePublishReceipt& second,
                            InstanceId instance, GeometryId mesh, MaterialId material)
        {
            const WorkReadbackIds ids(backend.GetReadbackIds(), 0, true, {.consume = true});
            const CubeWorkScript<kCubeFaces> data(second, instance, mesh, material, true);
            backend.SetReadbackBytes(ids.diagnostics, core::Bytes(data.diagnostics));
            backend.SetReadbackBytes(ids.counts, core::Bytes(data.counts));
            backend.SetReadbackBytes(ids.bucket, core::Bytes(data.bucket));
            backend.SetReadbackBytes(ids.fixed, core::Bytes(data.items));
            backend.SetReadbackBytes(ids.list, core::Bytes(data.items));
            backend.SetReadbackBytes(ids.checks, core::Bytes(data.checks));
        }

        void Exercise(const SceneShaderArtifacts& shaders, rhi::Device& device,
                      rhi::test::TestDevice* backend, bool cancel)
        {
            auto& queue = device.GetGraphicsQueue();
            const auto complete = [&](rhi::SyncPoint point)
            {
                if (backend)
                {
                    backend->Complete(point);
                    return;
                }
                Require(std::get<rhi::CompletionStatus>(queue.Wait(point, 5'000'000'000)) ==
                            rhi::CompletionStatus::Completed,
                        "Geometry submission timeout");
            };
            auto scene = std::get<RenderScene>(RenderScene::Create({1, 4, 1, kCubeFaces}));
            const auto material = std::get<MaterialId>(scene.CreateMaterial({{1, 0, 0, 1}}));
            const auto create = [&]
            {
                const auto cube = Cube();
                const auto faces = Faces(material);
                return std::get<GeometryId>(scene.CreateGeometry(
                    {kCubeVertices, kCubeTriangles, glm::vec3(-1), glm::vec3(1), faces},
                    {cube.positions, cube.triangleIndices, cube.normals}));
            };
            const auto mesh = create();
            const auto instance = std::get<InstanceId>(scene.CreateInstance({mesh}));
            auto session = std::get<std::unique_ptr<SceneSession>>(
                SceneSession::Create(device, scene, shaders, kStore.sizeBytes,
                                     {WorkBudget{kCubeFaces, kCubeFaces}.ConsumptionBytes()}));
            const auto& gpu = GetSessionGpu(*session);
            const auto first = [&]
            {
                auto frame = std::get<SceneViewReceipt>(session->SubmitView(kDirect));
                Require(frame.raster.geometryUploads == 1 &&
                            frame.raster.geometryClearBytes == kStore.sizeBytes &&
                            frame.geometryWorkStatus == GeometryWorkObservationStatus::None,
                        "A must initialize and draw without work generation");
                Submitted(frame, Gpu::Geometry(gpu).state, queue, Stage::VertexShader)
                    .CheckUpload(0, Stage::None);
                return std::move(frame.publication);
            }();
            const auto& geometry = Gpu::Geometry(gpu).state;
            const auto original = geometry.GetSnapshot();
            CheckContents(original, original.stateRevision, false);
            if (!cancel)
            {
                CheckNarrowVisibility(gpu, device);
                auto frame = std::get<SceneViewReceipt>(session->SubmitView(kDetailed));
                const auto& second = frame.publication;
                Require(
                    second.sequence == first.sequence + 1 && second.revision == first.revision &&
                        second.point.GetValue() > first.point.GetValue() && !second.uploadBytes &&
                        !frame.raster.geometryUploads && !frame.raster.geometryClearBytes &&
                        frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted,
                    "B must consume A's geometry without edits, clear or upload");
                Submitted(frame, geometry, queue, kBoth).CheckReadOnly(original);
                CheckContents(geometry.GetSnapshot(), original.stateRevision, false);
                if (backend)
                {
                    ScriptDetailed(*backend, second, instance, mesh, material);
                }
                complete(first.point);
                // Only the controlled backend can hold B at an incomplete point.
                if (backend)
                {
                    const auto polled = session->Poll();
                    Require(polled.geometryWork.empty() && polled.settlement.geometryWorkPending &&
                                !backend->GetMapAttempts(),
                            "B mapped before GPU completion");
                }
            }
            else
            {
                CancelControl pending;
                backend->RejectNextSubmit();
                const auto error = std::get<SceneSessionError>(session->SubmitView(kDetailed));
                Require(error.kind == SceneSessionErrorKind::CancellationPending &&
                            pending.original && !pending.original->GetRunRecord().point &&
                            geometry.GetSnapshot() == original,
                        "Rejected B must not commit its recorded state");
                CheckPoint(queue, geometry.GetLastUse(), first.point);
                const auto& plan = Gpu::PendingPlan(gpu);
                Recording{plan.GetResources(), plan.GetPasses(), plan.GetExports(),
                          pending.original->GetSynchronization(), pending.original->GetRunRecord()}
                    .CheckReadOnly(original);
                pending.allow = true;
                const auto polled = session->Poll();
                Require(!polled.settlement.cancellationPending &&
                            !polled.settlement.geometryWorkPending && polled.geometryWork.empty() &&
                            session->GetState().sequence == first.sequence &&
                            geometry.GetSnapshot() == original,
                        "Cancelled B leaked history or publication");
                CheckPoint(queue, geometry.GetLastUse(), first.point);
            }

            const auto prior = geometry.GetSnapshot();
            const auto priorPoint = geometry.GetLastUse().value();
            Require(!scene.SetInstanceGeometry(instance, create()),
                    "Could not stage the second cube");
            {
                auto frame = std::get<SceneViewReceipt>(session->SubmitView(kDirect));
                const auto recording = Submitted(frame, geometry, queue, Stage::VertexShader);
                recording.CheckImport(prior);
                Require(frame.publication.sequence == first.sequence + (cancel ? 1 : 2) &&
                            frame.publication.point.GetValue() > priorPoint.GetValue() &&
                            frame.publication.revision > first.revision &&
                            frame.raster.geometryUploads == 1 && !frame.raster.geometryClearBytes &&
                            (!backend || !backend->GetWaitAttempts()),
                        "C must import the last submitted state and upload only the new cube");
                recording.CheckUpload(1, cancel ? Stage::VertexShader : kBoth);
                CheckContents(geometry.GetSnapshot(), original.stateRevision, true);
                complete(frame.publication.point);
            }
            const auto polled = session->Poll();
            if (cancel)
            {
                Require(polled.geometryWork.empty() && !backend->GetMapAttempts(),
                        "Cancelled B delivered an observation");
            }
            else
            {
                Require(polled.geometryWork.size() == 1 &&
                            polled.geometryWork.front().publication.sequence == first.sequence + 1,
                        "Missing Detailed observation for B");
                const auto& data = std::get<GeometryWorkDetails>(polled.geometryWork.front().value);
                Require(data.statistics.effectiveCount == kCubeFaces &&
                            data.statistics.observedSequence == first.sequence + 1,
                        "B did not consume the original cube");
                for (uint32_t i = 0; i < kCubeFaces; ++i)
                {
                    const auto& check = data.checks.at(i);
                    Require(
                        check.geometrySlot == mesh.GetSlot() &&
                            check.geometryGeneration == mesh.GetGeneration() &&
                            check.sectionIndex == i && check.materialSlot == material.GetSlot() &&
                            check.index0 == i * kFaceVertices && check.index1 == check.index0 + 1 &&
                            check.index2 == check.index0 + 2 &&
                            check.status == GeometryWorkStatus::Success,
                        "C changed B's original geometry or material");
                }
            }
            const auto finalRevision = geometry.GetSnapshot().stateRevision;
            const auto finalPoint = geometry.GetLastUse().value();
            Require(session->Close().canDestroy && (!backend || !backend->HasBackendViolations()),
                    "Geometry visibility sequence did not settle");
            std::cout << "Geometry A -> " << (cancel ? "cancelled" : "submitted")
                      << " Detailed B -> partial C: state " << original.stateRevision << " -> "
                      << prior.stateRevision << " -> " << finalRevision << ", last use "
                      << first.point.GetValue() << " -> " << priorPoint.GetValue() << " -> "
                      << finalPoint.GetValue() << ", copy waits for CopyWrite + "
                      << (cancel ? "Vertex" : "Vertex|Compute") << " across " << kStore.sizeBytes
                      << " bytes\n";
        }
    }

    void CheckGeometryVisibility(const SceneShaderArtifacts& shaders)
    {
        for (const bool cancel : {false, true})
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Exercise(shaders, backend.GetDevice(), &backend, cancel);
        }
    }

    void CheckGeometryVisibility(const SceneShaderArtifacts& shaders, rhi::Device& device)
    {
        Exercise(shaders, device, nullptr, false);
    }
}
