#include "DetailedObservationTests.h"

#include "GeometryWorkDecoder.h"
#include "SceneGpu.h"
#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"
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
        constexpr size_t kDetailedCopies = 6; // Three metadata buffers, fixed, list, checks.
        constexpr SceneViewRequest kRequest{
            .view = {.extent = {16, 16}},
            .geometryWork = GeometryWorkRequest{.inspection = GeometryWorkInspection::Detailed}};

        void CheckPrograms(const SceneShaderArtifacts& shaders)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            auto scene = std::get<RenderScene>(RenderScene::Create({1, 1, 1, 1}));
            const auto create = [&](const SceneShaderArtifacts& programs)
            {
                return SceneSession::Create(backend.GetDevice(), scene, programs, 1024,
                                            {WorkBudget{1, 1}.ConsumptionBytes()});
            };
            const auto reject = [&](const SceneShaderArtifacts& programs)
            {
                const auto result = create(programs);
                Require(std::get<SceneSessionError>(result).kind ==
                            SceneSessionErrorKind::InvalidWork,
                        "Malformed Detailed program set was not rejected");
            };
            auto incomplete = shaders;
            for (auto member : {&DetailedWorkShaders::clearFixed, &DetailedWorkShaders::buildFixed,
                                &DetailedWorkShaders::clearChecks, &DetailedWorkShaders::consume})
            {
                auto missing = shaders;
                missing.work->detailed.value().*member = {};
                reject(missing);
            }
            incomplete.work->detailed.reset();
            auto wrong = shaders;
            std::swap(wrong.work->detailed->consume, wrong.work->detailed->buildFixed);
            reject(wrong);
            auto session = std::get<std::unique_ptr<SceneSession>>(create(incomplete));
            const auto failure = session->SubmitView(kRequest);
            Require(std::get<SceneSessionError>(failure).kind ==
                            SceneSessionErrorKind::InvalidWork &&
                        !backend.GetBeginAttempts() && !session->GetState().sequence &&
                        session->Close().canDestroy,
                    "Detailed silently fell back to statistics");

            constexpr SceneDesc desc{1, 1, 1, kMaps};
            auto other = std::get<RenderScene>(RenderScene::Create(desc));
            auto gpu = std::get<std::unique_ptr<detail::SceneGpu>>(
                detail::SceneGpu::Create(other, backend.GetDevice(), shaders, 1024));
            const auto request = *kRequest.geometryWork;
            auto work = gpu->GetWorkPrograms(request.inspection);
            constexpr detail::SceneStorageLimits limits{65'536, 256, 256, 256};
            Require(std::holds_alternative<detail::GeometryWorkPlan>(
                        work.Plan(request, desc, limits, 65'536)),
                    "Valid Detailed capability rejected");
            work.consumer.reset();
            Require(
                std::get<GeometryWorkError>(work.Plan(request, desc, limits, 65'536)).resource ==
                        "consumer" &&
                    !gpu->Close(),
                "Detailed without a consumer was planned as a comparison");
        }

        void CheckDecoderRanges()
        {
            const auto plan = std::get<detail::GeometryWorkPlan>(
                detail::PlanGeometryWork({2, 1, 1, kMaps}, {true, true, true},
                                         *kRequest.geometryWork, {65'536, 256, 256, 256}, 65'536));
            GeometryWorkDetails data;
            data.checks.resize(1);
            SceneAbi::WorkCheck record{};
            const auto bytes = core::Bytes(record);
            Require(detail::DecodeChecks(plan, {}, data).value().field == "mappedBytes" &&
                        detail::DecodeChecks(plan, bytes, data).value().field == "entries",
                    "Decoder accepted a missing check or list entry");
            data.list.resize(1);
            data.statistics.effectiveCount = 2;
            Require(detail::DecodeChecks(plan, bytes, data).value().field == "effectiveCount",
                    "Decoder accepted an oversized prefix");
            data.statistics.effectiveCount = 0;
            data.list[0] = {0, 0, 1, 1};
            const auto error = detail::DecodeChecks(plan, bytes, data).value();
            Require(error.resource == "list" && error.itemIndex == 0 &&
                        error.field == "unwrittenTail",
                    "Empty prefix accepted a stale list");
            data.statistics.effectiveCount = 1;
            record.instanceGeneration = record.geometryGeneration = record.materialGeneration = 1;
            record.status = SceneAbi::kWorkSuccess;
            Require(!detail::DecodeChecks(plan, bytes, data), "Valid zero slots were rejected");
            const auto reject =
                [&](uint32_t SceneAbi::WorkCheck::* field, uint32_t value, std::string_view name)
            {
                const auto original = record.*field;
                record.*field = value;
                const auto cause = detail::DecodeChecks(plan, bytes, data).value();
                Require(cause.field == name && cause.actual == value && cause.itemIndex == 0,
                        "Invalid successful check lost its field or index");
                record.*field = original;
            };
            reject(&SceneAbi::WorkCheck::materialGeneration, 0, "materialGeneration");
            reject(&SceneAbi::WorkCheck::materialSlot, 1, "materialSlot");
            reject(&SceneAbi::WorkCheck::geometrySlot, 1, "geometrySlot");
            reject(&SceneAbi::WorkCheck::mapSlot, kMaps, "mapSlot");
            data.list[0].sectionIndex = 1;
            reject(&SceneAbi::WorkCheck::sectionIndex, 1, "sectionIndex");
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
                detail::PlanGeometryWork({2, 1, 1, kMaps}, {true, true, true},
                                         *kRequest.geometryWork, {65'536, 256, 256, 256}, 65'536));
            detail::GeometryWorkObservations observations({bytes, 1});
            detail::GeometryWorkObservations::Reservation slot;
            Require(!observations.Reserve(slot, kRequest.view, plan) && slot.IsGranted(),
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
            Require(records.size() == kDetailedCopies - 1 && !reads.Route(records) &&
                        !reads.work.checks->record,
                    "Missing checks were routed as a complete group");
            observations.Commit(slot, {1, 1, 1, point, {}, 0, SceneProbeStatus::None}, glm::mat4(1),
                                std::move(reads.work));
            backend.Complete(point);
            std::vector<GeometryWorkResult> results;
            observations.PrepareResults(point.GetValue(), results);
            Require(!observations.Deliver(device, results) && results.size() == 1 &&
                        !observations.HasPending() &&
                        !std::get<GeometryWorkFailure>(results.front().value).evidence &&
                        !backend.GetMapAttempts() && !backend.HasBackendViolations(),
                    "Incomplete Detailed group reached mapping or remained pending");
            const auto& failure = std::get<GeometryWorkFailure>(results.front().value).error;
            const auto& error = std::get<GeometryWorkError>(failure.cause);
            Require(failure.kind == SceneSessionErrorKind::InvalidWork &&
                        error.resource == "checks" && error.field == "readbackBytes" &&
                        !error.actual && error.expected == kMaps * kCheckBytes,
                    "Missing checks did not report the expected copy range");
        }

        enum class Fault
        {
            None,
            Sequence,
            Map,
            WrongItem,
            Tail,
            ListTail,
            ZeroInstance,
            ZeroGeometry,
            UnwrittenItem,
            BadSlot,
            GpuError,
            UnknownStatus,
            FailureCount,
            InvalidInput
        };

        ScenePublishReceipt Submit(SceneSession& session, rhi::test::TestDevice& backend,
                                   Fault fault, InstanceId instance, GeometryId geometry,
                                   MaterialId material)
        {
            const auto before = backend.GetReadbackIds().size();
            auto frame = std::get<SceneViewReceipt>(session.SubmitView(kRequest));
            Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted,
                    "Expected a complete Detailed reservation");
            const WorkReadbackIds ids(backend.GetReadbackIds().subspan(before), 0, true,
                                      {.consume = true});
            CubeWorkScript<kMaps> script(frame.publication, instance, geometry, material, true);
            script.diagnostics.invalidWorkItems = fault == Fault::FailureCount;
            if (fault == Fault::Sequence)
            {
                script.diagnostics.observedSequenceHigh ^= 1;
            }
            script.counts.invalidInputs = fault == Fault::InvalidInput;
            backend.SetReadbackBytes(ids.diagnostics, core::Bytes(script.diagnostics));
            backend.SetReadbackBytes(ids.counts, core::Bytes(script.counts));
            backend.SetReadbackBytes(ids.bucket, core::Bytes(script.bucket));
            auto& list = script.items;
            auto& checks = script.checks;
            backend.SetReadbackBytes(ids.fixed, core::Bytes(list));
            if (fault == Fault::WrongItem)
            {
                std::swap(list[2], list[3]);
            }
            if (fault == Fault::UnknownStatus)
            {
                checks[1].status = 0xf00du;
            }
            if (fault == Fault::Tail)
            {
                checks[kCubeFaces].mapSlot = 5;
            }
            if (fault == Fault::ListTail)
            {
                list[kCubeFaces] = list[0];
            }
            if (fault == Fault::ZeroInstance || fault == Fault::GpuError)
            {
                list[1].instanceGeneration = checks[1].instanceGeneration = 0;
                if (fault == Fault::GpuError)
                {
                    checks[1].status = SceneAbi::kWorkInvalidInstance;
                }
            }
            if (fault == Fault::ZeroGeometry)
            {
                list[1].geometryGeneration = checks[1].geometryGeneration = 0;
            }
            if (fault == Fault::UnwrittenItem)
            {
                list[0] = {};
                checks[0].instanceGeneration = checks[0].geometryGeneration = 0;
            }
            if (fault == Fault::BadSlot)
            {
                list[1].instanceSlot = checks[1].instanceSlot = 2;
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
            const auto& rejection = std::get<GeometryWorkFailure>(result.value);
            const auto& failure = rejection.error;
            Require(failure.kind == SceneSessionErrorKind::InvalidWork,
                    "Wrong observation failure class");
            if (fault == Fault::Map)
            {
                Require(!rejection.evidence && std::get<rhi::RhiError>(failure.cause).kind ==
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
                Require(!rejection.evidence && error.field == "sequence" &&
                            error.expected == result.publication.sequence &&
                            error.actual == (error.expected | (uint64_t{1} << 32)),
                        "A foreign root was matched by its low word");
                return;
            }
            const auto& rejected = rejection.evidence.value();
            const auto& stats = rejected.statistics;
            Require(stats.observedSequence == result.publication.sequence &&
                        stats.effectiveCount == kCubeFaces && rejected.fixed.size() == kMaps &&
                        rejected.list.size() == kMaps && rejected.checks.size() == kMaps,
                    "Missing rejected data");
            if (fault == Fault::WrongItem)
            {
                Require(error.itemIndex == 2 && error.field == "sectionIndex" &&
                            error.actual == 2 && error.expected == 3 &&
                            rejected.list.at(2).sectionIndex == 3 &&
                            rejected.checks.at(2).sectionIndex == 2,
                        "Unpaired list and checks accepted");
            }
            else if (fault == Fault::Tail)
            {
                Require(error.itemIndex == kCubeFaces && error.field == "unwrittenTail" &&
                            rejected.checks.at(kCubeFaces).mapSlot == 5,
                        "A nonzero check tail was hidden");
            }
            else if (fault == Fault::ListTail)
            {
                Require(error.resource == "list" && error.itemIndex == kCubeFaces &&
                            error.field == "unwrittenTail" &&
                            rejected.list.at(kCubeFaces).instanceGeneration != 0,
                        "A nonzero list tail was hidden");
            }
            else if (fault == Fault::ZeroInstance || fault == Fault::ZeroGeometry ||
                     fault == Fault::BadSlot)
            {
                const auto field = fault == Fault::ZeroInstance   ? "instanceGeneration"
                                   : fault == Fault::ZeroGeometry ? "geometryGeneration"
                                                                  : "instanceSlot";
                Require(error.itemIndex == 1 && error.field == field &&
                            rejected.checks.at(1).status == GeometryWorkStatus::Success,
                        "Two invalid records vouched for each other");
            }
            else if (fault == Fault::GpuError)
            {
                Require(error.itemIndex == 1 && error.field == "status" &&
                            error.actual == SceneAbi::kWorkInvalidInstance,
                        "A bad failure count hid the GPU error");
            }
            else if (fault == Fault::UnwrittenItem)
            {
                Require(error.itemIndex == 0 && error.field == "instanceGeneration" &&
                            rejected.list.front() == GeometryWorkItem{} &&
                            rejected.checks.front().status == GeometryWorkStatus::Success,
                        "A matching unwritten item was accepted as successful");
            }
            else if (fault == Fault::UnknownStatus)
            {
                Require(error.itemIndex == 1 && error.field == "unknownStatus" &&
                            error.actual == 0xf00du &&
                            rejected.checks.at(1).status == GeometryWorkStatus::Unknown,
                        "Unknown status did not retain the wire value and failing index");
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
        CheckDecoderRanges();
        CheckMissingCopy();
        rhi::test::TestDevice backend(rhi::BindlessDesc{96, 8});
        auto scene = std::get<RenderScene>(RenderScene::Create({2, 1, 1, kMaps}));
        const auto material = std::get<MaterialId>(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto faces = Faces(material);
        const auto cube = Cube();
        const auto geometry = std::get<GeometryId>(scene.CreateGeometry(
            {kCubeVertices, kCubeTriangles, glm::vec3(-1), glm::vec3(1), faces},
            {cube.positions, cube.triangleIndices, cube.normals}));
        const auto instance = std::get<InstanceId>(scene.CreateInstance({geometry}));
        auto session = std::get<std::unique_ptr<SceneSession>>(
            SceneSession::Create(backend.GetDevice(), scene, shaders, 1024,
                                 {2 * WorkBudget{kMaps, kMaps}.ConsumptionBytes()}));
        for (auto fault :
             {Fault::Sequence, Fault::Map, Fault::WrongItem, Fault::Tail, Fault::UnknownStatus,
              Fault::FailureCount, Fault::InvalidInput, Fault::ListTail, Fault::ZeroInstance,
              Fault::ZeroGeometry, Fault::UnwrittenItem, Fault::BadSlot, Fault::GpuError})
        {
            const auto before = backend.GetMapAttempts();
            const auto bad = Submit(*session, backend, fault, instance, geometry, material);
            const auto good = Submit(*session, backend, Fault::None, instance, geometry, material);
            const auto poll = session->Poll();
            Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                        poll.geometryWork.size() == 2 &&
                        poll.geometryWork[0].publication.sequence == bad.sequence &&
                        poll.geometryWork[1].publication.sequence == good.sequence &&
                        backend.GetMapAttempts() - before ==
                            kDetailedCopies + (fault == Fault::Sequence ? 1u : kDetailedCopies) &&
                        session->Poll().geometryWork.empty(),
                    "Incorrect mapping or publication order");
            CheckFailure(poll.geometryWork[0], fault);
            const auto& data = std::get<GeometryWorkDetails>(poll.geometryWork[1].value);
            Require(data.statistics.observedSequence == good.sequence &&
                        data.checks.at(2).sectionIndex == 2 && data.list.at(2).sectionIndex == 2,
                    "An observation failure contaminated its neighbor");
        }
        Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                "Rejected Detailed observations did not settle");
    }
}
