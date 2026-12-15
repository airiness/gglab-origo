#include "DetailedObservationTests.h"

#include "SceneObservations.h"
#include "WorkReadbackIds.h"
#include "consumer/GeometryFixture.h"
#include "shaders/SceneLayout.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/render/test/WorkBudget.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <iostream>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        constexpr uint32_t kMaps = 25;
        constexpr SceneViewRequest kRequest{
            .view = {.extent = {16, 16}},
            .geometryWork = GeometryWorkRequest{.inspection = GeometryWorkInspection::Detailed}};

        void CheckPrograms(const SceneShaderArtifacts& shaders)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            auto scene = std::get<RenderScene>(RenderScene::Create({1, 1, 1, 1}));
            const auto create = [&](const SceneShaderArtifacts& programs)
            { return SceneSession::Create(backend.GetDevice(), scene, programs, 1024, {176}); };
            const auto reject = [&](const SceneShaderArtifacts& programs)
            {
                const auto result = create(programs);
                Require(std::get<SceneSessionError>(result).kind ==
                            SceneSessionErrorKind::InvalidWork,
                        "Malformed Detailed program set was not rejected");
            };
            auto incomplete = shaders;
            for (auto member :
                 {&SceneShaderArtifacts::clearFixedWork, &SceneShaderArtifacts::buildFixedWork,
                  &SceneShaderArtifacts::clearWorkChecks, &SceneShaderArtifacts::consumeWork})
            {
                auto missing = shaders;
                missing.*member = {};
                reject(missing);
                incomplete.*member = {};
            }
            auto wrong = shaders;
            std::swap(wrong.consumeWork, wrong.buildFixedWork);
            reject(wrong);
            auto session = std::get<std::unique_ptr<SceneSession>>(create(incomplete));
            const auto failure = session->SubmitView(kRequest);
            Require(std::get<SceneSessionError>(failure).kind ==
                            SceneSessionErrorKind::InvalidWork &&
                        !backend.GetBeginAttempts() && !session->GetState().sequence &&
                        session->Close().canDestroy,
                    "Detailed silently fell back to statistics");
        }

        void CheckMissingCopy()
        {
            // Own the RHI copies here. Dropping a recording must not require mutating a
            // session's pending group or making another target's record stand in for it.
            rhi::test::TestDevice backend;
            auto& device = backend.GetDevice();
            auto& queue = device.GetGraphicsQueue();
            constexpr auto bytes = WorkBudget{kMaps, kMaps}.ConsumptionBytes();
            const auto plan = std::get<detail::GeometryWorkPlan>(
                detail::PlanGeometryWork({2, 1, 1, kMaps}, detail::WorkLayout::Detailed, kMaps,
                                         {65'536, 256, 256, 256}, 65'536));
            detail::GeometryWorkObservations observations({bytes, 1});
            detail::GeometryWorkObservations::Reservation slot;
            Require(!observations.Reserve(slot, kRequest.view, plan, *kRequest.geometryWork) &&
                        slot.IsGranted(),
                    "Could not reserve a Detailed group");
            auto source = std::get<rhi::OwnedBuffer>(device.CreateBuffer(
                {bytes, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource}));
            auto commands = std::get<rhi::CommandList>(queue.Begin());
            detail::SceneReadbacks reads;
            std::vector<rendergraph::RecordedReadback> records;
            rendergraph::ResourceIndex index = 0;
            for (const auto& role : detail::kWorkReadbacks)
            {
                const auto size = plan.*role.bytes;
                if (!size)
                {
                    continue;
                }
                auto& target =
                    (reads.work.*role.target)
                        .emplace(index++,
                                 std::get<rhi::OwnedBuffer>(device.CreateReadbackBuffer(size)),
                                 size);
                const auto buffer = target.buffer.GetHandle();
                const auto record = std::get<rhi::ReadbackRecord>(
                    commands.CopyBufferToReadback(source.GetHandle(), buffer, {0, 0, size}));
                Require(!commands.Barrier(buffer,
                                          {rhi::PipelineStage::Copy, rhi::Access::CopyWrite},
                                          {rhi::PipelineStage::Host, rhi::Access::HostRead}),
                        "Could not export a Detailed copy");
                if (role.target != &detail::GeometryWorkReadbacks::checks)
                {
                    records.push_back({target.resource, buffer, record});
                }
            }
            const auto point = std::get<rhi::SyncPoint>(queue.Submit(std::move(commands)));
            Require(records.size() == 5 && !reads.Route(records) && !reads.work.checks->record,
                    "Missing checks were routed as a complete group");
            observations.Commit(slot, {1, 1, 1, point, {}, 0, SceneProbeStatus::None}, glm::mat4(1),
                                std::move(reads.work));
            backend.Complete(point);
            std::vector<GeometryWorkResult> results;
            observations.PrepareResults(point.GetValue(), results);
            Require(!observations.Deliver(device, results) && results.size() == 1 &&
                        !observations.HasPending() && !results.front().rejected &&
                        !backend.GetMapAttempts() && !backend.HasBackendViolations(),
                    "Incomplete Detailed group reached mapping or remained pending");
            const auto& failure = std::get<SceneSessionError>(results.front().value);
            const auto& error = std::get<GeometryWorkError>(failure.cause);
            Require(failure.kind == SceneSessionErrorKind::InvalidWork &&
                        error.resource == "checks" && error.field == "readbackBytes" &&
                        !error.actual && error.expected == 2400,
                    "Missing checks did not report the expected copy range");
        }

        enum class Fault
        {
            None,
            Sequence,
            Map,
            WrongItem,
            Tail,
            FailureCount,
            InvalidInput
        };

        ScenePublishReceipt Submit(SceneSession& session, rhi::test::TestDevice& backend,
                                   Fault fault)
        {
            const auto before = backend.GetReadbackIds().size();
            auto frame = std::get<SceneViewReceipt>(session.SubmitView(kRequest));
            Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted,
                    "Expected a complete Detailed reservation");
            const WorkReadbackIds ids(backend.GetReadbackIds().subspan(before), 0, true,
                                      {.consume = true});
            const auto serial = static_cast<uint32_t>(frame.publication.sequence);
            const SceneAbi::WorkDiagnostics diagnostics{0, fault == Fault::FailureCount ? 1u : 0u,
                                                        serial, fault == Fault::Sequence ? 1u : 0u};
            backend.SetReadbackBytes(ids.diagnostics, core::Bytes(diagnostics));
            backend.SetReadbackBytes(
                ids.counts,
                core::Bytes(SceneAbi::WorkCounts{1, 1, 6, fault == Fault::InvalidInput ? 1u : 0u}));
            backend.SetReadbackBytes(ids.bucket, core::Bytes(SceneAbi::WorkBucket{6, 6, 0, 0}));
            std::array<SceneAbi::WorkItem, kMaps> list{};
            std::array<SceneAbi::WorkCheck, kMaps> checks{};
            for (uint32_t i = 0; i < 6; ++i)
            {
                list[i] = {0, i, 1, 1};
                checks[i] = {.instanceGeneration = 1,
                             .sectionIndex = i,
                             .mapSlot = i,
                             .geometryGeneration = 1,
                             .materialGeneration = 1,
                             .firstTriangle = 2 * i,
                             .triangleCount = 2,
                             .index0 = 4 * i,
                             .index1 = 4 * i + 1,
                             .index2 = 4 * i + 2,
                             .status = SceneAbi::kWorkSuccess};
            }
            backend.SetReadbackBytes(ids.fixed, core::Bytes(list));
            if (fault == Fault::WrongItem)
            {
                std::swap(list[2], list[3]);
            }
            if (fault == Fault::Tail)
            {
                checks[6].mapSlot = 5;
            }
            backend.SetReadbackBytes(ids.list, core::Bytes(list));
            backend.SetReadbackBytes(ids.checks, core::Bytes(checks));
            if (fault == Fault::Map)
            {
                backend.FailReadback(ids.checks, rhi::RhiErrorKind::Backend);
            }
            backend.Complete(frame.publication.point);
            return std::move(frame.publication);
        }

        void CheckFailure(const GeometryWorkResult& result, Fault fault)
        {
            const auto& failure = std::get<SceneSessionError>(result.value);
            Require(failure.kind == SceneSessionErrorKind::InvalidWork,
                    "Wrong observation failure class");
            if (fault == Fault::Map)
            {
                Require(!result.rejected && std::get<rhi::RhiError>(failure.cause).kind ==
                                                rhi::RhiErrorKind::Backend,
                        "A partial observation escaped a failed checks mapping");
                return;
            }
            const auto& error = std::get<GeometryWorkError>(failure.cause);
            std::cout << "Detailed rejection sequence=" << result.publication.sequence << ' '
                      << error.resource << '.' << error.field << " actual=" << error.actual
                      << " expected=" << error.expected << '\n';
            if (fault == Fault::Sequence)
            {
                Require(!result.rejected && error.field == "sequence" &&
                            error.expected == result.publication.sequence &&
                            error.actual == (error.expected | (uint64_t{1} << 32)),
                        "A foreign root was matched by its low word");
                return;
            }
            const auto& rejected = result.rejected.value();
            const auto& stats = rejected.statistics.value();
            Require(stats.observedSequence == result.publication.sequence &&
                        stats.effectiveCount == 6 && rejected.fixed->size() == kMaps &&
                        rejected.list->size() == kMaps && rejected.checks->size() == kMaps,
                    "Missing rejected data");
            if (fault == Fault::WrongItem)
            {
                Require(error.itemIndex == 2 && error.field == "sectionIndex" &&
                            error.actual == 2 && error.expected == 3 &&
                            rejected.list->at(2).sectionIndex == 3 &&
                            rejected.checks->at(2).sectionIndex == 2,
                        "Unpaired list and checks accepted");
            }
            else if (fault == Fault::Tail)
            {
                Require(error.itemIndex == 6 && error.field == "unwrittenTail" &&
                            rejected.checks->at(6).mapSlot == 5,
                        "A nonzero check tail was hidden");
            }
            else if (fault == Fault::FailureCount)
            {
                Require(error.field == "invalidWorkItems" && stats.invalidWorkItems == 1 &&
                            error.actual == 1 && !error.expected,
                        "Inconsistent consumer count accepted");
            }
            else
            {
                Require(error.field == "invalidInputs" && stats.invalidInputs == 1 &&
                            error.actual == 1 && !error.expected,
                        "Input failure lost the original counts");
            }
        }
    }

    void CheckDetailedObservations(const SceneShaderArtifacts& shaders)
    {
        CheckPrograms(shaders);
        CheckMissingCopy();
        rhi::test::TestDevice backend(rhi::BindlessDesc{96, 8});
        auto scene = std::get<RenderScene>(RenderScene::Create({2, 1, 1, kMaps}));
        const auto faces = Faces(std::get<MaterialId>(scene.CreateMaterial({{1, 0, 0, 1}})));
        const auto cube = Cube();
        const auto geometry = std::get<GeometryId>(
            scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), faces},
                                 {cube.positions, cube.triangleIndices, cube.normals}));
        static_cast<void>(std::get<InstanceId>(scene.CreateInstance({geometry})));
        auto session = std::get<std::unique_ptr<SceneSession>>(
            SceneSession::Create(backend.GetDevice(), scene, shaders, 1024,
                                 {2 * WorkBudget{kMaps, kMaps}.ConsumptionBytes()}));
        for (auto fault : {Fault::Sequence, Fault::Map, Fault::WrongItem, Fault::Tail,
                           Fault::FailureCount, Fault::InvalidInput})
        {
            const auto before = backend.GetMapAttempts();
            const auto bad = Submit(*session, backend, fault);
            const auto good = Submit(*session, backend, Fault::None);
            const auto poll = session->Poll();
            Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                        poll.geometryWork.size() == 2 &&
                        poll.geometryWork[0].publication.sequence == bad.sequence &&
                        poll.geometryWork[1].publication.sequence == good.sequence &&
                        backend.GetMapAttempts() - before ==
                            (fault == Fault::Sequence ? 7u : 12u) &&
                        session->Poll().geometryWork.empty(),
                    "Incorrect mapping or publication order");
            CheckFailure(poll.geometryWork[0], fault);
            const auto& data = std::get<GeometryWorkData>(poll.geometryWork[1].value);
            Require(!poll.geometryWork[1].rejected &&
                        data.statistics->observedSequence == good.sequence &&
                        data.checks->at(2).sectionIndex == 2 && data.list->at(2).sectionIndex == 2,
                    "An observation failure contaminated its neighbor");
        }
        Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                "Rejected Detailed observations did not settle");
    }
}
