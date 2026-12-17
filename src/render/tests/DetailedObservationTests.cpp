#include "DetailedObservationTests.h"

#include "GeometryWorkDecoder.h"
#include "SceneGpu.h"
#include "SceneObservationTests.h"
#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"
#include "consumer/GeometryFixture.h"
#include "shaders/SceneLayout.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/render/test/WorkBudget.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>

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

        void CheckDecoderRanges(const detail::GeometryWorkPlan& plan)
        {
            GeometryWorkDetails data;
            data.checks.resize(1);
            SceneAbi::WorkCheck record{};
            const auto bytes = core::Bytes(record);
            CheckWorkError(detail::DecodeChecks(plan, {}, data),
                           {"checks", "mappedBytes", 0, kCheckBytes});
            CheckWorkError(detail::DecodeChecks(plan, bytes, data), {"checks", "entries", 1, 0});
            data.list.resize(1);
            data.statistics.effectiveCount = 2;
            CheckWorkError(detail::DecodeChecks(plan, bytes, data),
                           {"checks", "effectiveCount", 2, 1});
            data.statistics.effectiveCount = 0;
            data.list[0] = {0, 0, 1, 1};
            CheckWorkError(detail::DecodeChecks(plan, bytes, data),
                           {"list", "unwrittenTail", 1, 0, 0});
            data.statistics.effectiveCount = 1;
            record.instanceGeneration = record.geometryGeneration = record.materialGeneration = 1;
            record.status = SceneAbi::kWorkSuccess;
            Require(!detail::DecodeChecks(plan, bytes, data), "Valid zero slots were rejected");
            const auto reject = [&](uint32_t SceneAbi::WorkCheck::* field, uint32_t value,
                                    std::string_view name, uint32_t expected = 0)
            {
                const auto original = record.*field;
                record.*field = value;
                CheckWorkError(detail::DecodeChecks(plan, bytes, data),
                               {"checks", name, value, expected, 0});
                record.*field = original;
            };
            // Valid in isolation, but not the key at this list index.
            reject(&SceneAbi::WorkCheck::instanceSlot, 1, "instanceSlot");
            reject(&SceneAbi::WorkCheck::instanceGeneration, 2, "instanceGeneration", 1);
            reject(&SceneAbi::WorkCheck::geometryGeneration, 2, "geometryGeneration", 1);
            reject(&SceneAbi::WorkCheck::padding0, 1, "padding0");
            reject(&SceneAbi::WorkCheck::padding1, 1, "padding1");
            reject(&SceneAbi::WorkCheck::materialGeneration, 0, "materialGeneration", 1);
            reject(&SceneAbi::WorkCheck::materialSlot, 1, "materialSlot");
            reject(&SceneAbi::WorkCheck::geometrySlot, 1, "geometrySlot");
            reject(&SceneAbi::WorkCheck::mapSlot, kMaps, "mapSlot", kMaps - 1);
            data.list[0].sectionIndex = 1;
            reject(&SceneAbi::WorkCheck::sectionIndex, 1, "sectionIndex");
        }

        void CheckMissingCopy(const detail::GeometryWorkPlan& plan)
        {
            // Own the RHI copies here. Dropping a recording must not require mutating a
            // session's pending group or making another target's record stand in for it.
            rhi::test::TestDevice backend;
            auto& device = backend.GetDevice();
            auto& queue = device.GetGraphicsQueue();
            constexpr auto bytes = WorkBudget{kMaps, kMaps}.ConsumptionBytes();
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
            Require(failure.kind == SceneSessionErrorKind::InvalidWork,
                    "Missing checks did not reject the observation");
            CheckWorkError(std::get<GeometryWorkError>(failure.cause),
                           {"checks", "readbackBytes", 0, kMaps * kCheckBytes});
        }

        using Script = CubeWorkScript<kMaps>;
        using Corrupt = void (*)(Script&);

        struct DetailedReadbacks
        {
            SceneSession& session;
            rhi::test::TestDevice& backend;
            InstanceId instance;
            GeometryId geometry;
            MaterialId material;

            ScenePublishReceipt Submit(Corrupt corrupt = nullptr, bool failMap = false) const
            {
                const auto before = backend.GetReadbackIds().size();
                auto frame = std::get<SceneViewReceipt>(session.SubmitView(kRequest));
                Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted,
                        "Expected a complete Detailed reservation");
                const WorkReadbackIds ids(backend.GetReadbackIds().subspan(before), 0, true,
                                          {.consume = true});
                Script script(frame.publication, instance, geometry, material, true);
                // Keep the fixed reference independent of mutations to the compact list.
                backend.SetReadbackBytes(ids.fixed, core::Bytes(script.items));
                if (corrupt)
                {
                    corrupt(script);
                }
                backend.SetReadbackBytes(ids.diagnostics, core::Bytes(script.diagnostics));
                backend.SetReadbackBytes(ids.counts, core::Bytes(script.counts));
                backend.SetReadbackBytes(ids.bucket, core::Bytes(script.bucket));
                backend.SetReadbackBytes(ids.list, core::Bytes(script.items));
                backend.SetReadbackBytes(ids.checks, core::Bytes(script.checks));
                if (failMap)
                {
                    backend.FailReadback(ids.checks, rhi::RhiErrorKind::Backend);
                }
                backend.Complete(frame.publication.point);
                return std::move(frame.publication);
            }

            GeometryWorkFailure Reject(Corrupt corrupt, size_t maps = kDetailedCopies,
                                       bool failMap = false) const
            {
                const auto before = backend.GetMapAttempts();
                const auto bad = Submit(corrupt, failMap);
                const auto good = Submit();
                auto poll = session.Poll();
                Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                            poll.geometryWork.size() == 2 &&
                            poll.geometryWork[0].publication.sequence == bad.sequence &&
                            poll.geometryWork[1].publication.sequence == good.sequence &&
                            backend.GetMapAttempts() - before == maps + kDetailedCopies &&
                            session.Poll().geometryWork.empty(),
                        "Incorrect mapping or publication order");
                const auto& data = std::get<GeometryWorkDetails>(poll.geometryWork[1].value);
                Require(data.statistics.observedSequence == good.sequence &&
                            data.checks.at(2).sectionIndex == 2 &&
                            data.list.at(2).sectionIndex == 2,
                        "An observation failure contaminated its neighbor");
                auto* failure = std::get_if<GeometryWorkFailure>(&poll.geometryWork[0].value);
                Require(failure && failure->error.kind == SceneSessionErrorKind::InvalidWork,
                        "Expected a rejected Detailed observation");
                Require(!failure->evidence ||
                            failure->evidence->statistics.observedSequence == bad.sequence,
                        "Rejected evidence belongs to another publication");
                return std::move(*failure);
            }

            GeometryWorkDetails RejectComplete(Corrupt corrupt, GeometryWorkError expected) const
            {
                auto failure = Reject(corrupt);
                CheckWorkError(std::get<GeometryWorkError>(failure.error.cause), expected);
                Require(failure.evidence.has_value(), "Lost a complete rejected observation");
                const auto& data = *failure.evidence;
                Require(data.statistics.effectiveCount == kCubeFaces &&
                            data.fixed.size() == kMaps && data.list.size() == kMaps &&
                            data.checks.size() == kMaps &&
                            data.checks[kCubeFaces - 1].sectionIndex == kCubeFaces - 1,
                        "Incomplete rejection evidence after the first bad item");
                return std::move(*failure.evidence);
            }
        };

        void CheckRejections(const DetailedReadbacks& f)
        {
            const auto serial = f.session.GetState().sequence + 1;
            const auto sequence =
                f.Reject([](Script& s) { s.diagnostics.observedSequenceHigh ^= 1; }, 1);
            CheckWorkError(std::get<GeometryWorkError>(sequence.error.cause),
                           {"diagnostics", "sequence", serial ^ (uint64_t{1} << 32), serial});
            const auto counts =
                f.Reject([](Script& s) { s.diagnostics.invalidWorkItems = kCubeFaces + 1; }, 3);
            CheckWorkError(std::get<GeometryWorkError>(counts.error.cause),
                           {"diagnostics", "invalidWorkItems", kCubeFaces + 1, kCubeFaces});
            const auto map = f.Reject(nullptr, kDetailedCopies, true);
            Require(!sequence.evidence && !counts.evidence && !map.evidence &&
                        std::get<rhi::RhiError>(map.error.cause).kind == rhi::RhiErrorKind::Backend,
                    "Untrusted or incomplete Detailed data escaped as evidence");

            const auto unpaired =
                f.RejectComplete([](Script& s) { std::swap(s.items[2], s.items[3]); },
                                 {"checks", "sectionIndex", 2, 3, 2});
            Require(unpaired.list[2].sectionIndex == 3 && unpaired.checks[2].sectionIndex == 2 &&
                        unpaired.fixed[2].sectionIndex == 2,
                    "Unpaired list and checks were hidden");
            const auto tail = f.RejectComplete([](Script& s) { s.checks[kCubeFaces].mapSlot = 5; },
                                               {"checks", "unwrittenTail", 1, 0, kCubeFaces});
            const auto list = f.RejectComplete([](Script& s) { s.items[kCubeFaces] = s.items[0]; },
                                               {"list", "unwrittenTail", 1, 0, kCubeFaces});
            Require(tail.checks[kCubeFaces].mapSlot == 5 &&
                        list.list[kCubeFaces].instanceGeneration,
                    "A nonzero check or list tail was hidden");

            // Matching keys still have to be valid for the frozen scene.
            const auto invalid = [&](Corrupt corrupt, GeometryWorkError expected)
            {
                const auto evidence = f.RejectComplete(corrupt, expected);
                Require(evidence.checks[1].status == GeometryWorkStatus::Success,
                        "Two invalid records vouched for each other");
            };
            invalid([](Script& s)
                    { s.items[1].instanceGeneration = s.checks[1].instanceGeneration = 0; },
                    {"checks", "instanceGeneration", 0, 1, 1});
            invalid([](Script& s)
                    { s.items[1].geometryGeneration = s.checks[1].geometryGeneration = 0; },
                    {"checks", "geometryGeneration", 0, 1, 1});
            invalid([](Script& s) { s.items[1].instanceSlot = s.checks[1].instanceSlot = 2; },
                    {"checks", "instanceSlot", 2, 1, 1});
            const auto empty = f.RejectComplete(
                [](Script& s)
                {
                    s.items[0] = {};
                    s.checks[0].instanceGeneration = s.checks[0].geometryGeneration = 0;
                },
                {"checks", "instanceGeneration", 0, 1, 0});
            Require(empty.list.front() == GeometryWorkItem{} &&
                        empty.checks.front().status == GeometryWorkStatus::Success,
                    "A matching unwritten item was accepted as successful");

            const auto gpu = f.RejectComplete(
                [](Script& s)
                {
                    s.items[1].instanceGeneration = s.checks[1].instanceGeneration = 0;
                    s.checks[1].status = SceneAbi::kWorkInvalidInstance;
                },
                {"checks", "status", SceneAbi::kWorkInvalidInstance, SceneAbi::kWorkSuccess, 1});
            const auto unknown =
                f.RejectComplete([](Script& s) { s.checks[1].status = 0xf00du; },
                                 {"checks", "unknownStatus", 0xf00du, SceneAbi::kWorkSuccess, 1});
            Require(gpu.checks[1].status == GeometryWorkStatus::InvalidInstance &&
                        unknown.checks[1].status == GeometryWorkStatus::Unknown,
                    "A bad failure count or key hid the GPU status");
            const auto failures =
                f.RejectComplete([](Script& s) { s.diagnostics.invalidWorkItems = 1; },
                                 {"diagnostics", "invalidWorkItems", 1, 0});
            const auto inputs = f.RejectComplete([](Script& s) { s.counts.invalidInputs = 1; },
                                                 {"counts", "invalidInputs", 1, 0});
            Require(failures.statistics.invalidWorkItems == 1 &&
                        inputs.statistics.invalidInputs == 1,
                    "Rejected work lost the original counts");
        }
    }

    void CheckDetailedObservations(const SceneShaderArtifacts& shaders)
    {
        CheckPrograms(shaders);
        const auto plan = std::get<detail::GeometryWorkPlan>(
            detail::PlanGeometryWork({2, 1, 1, kMaps}, {true, true, true}, *kRequest.geometryWork,
                                     {65'536, 256, 256, 256}, 65'536));
        CheckDecoderRanges(plan);
        CheckMissingCopy(plan);
        rhi::test::TestDevice backend(rhi::BindlessDesc{96, 8});
        auto scene = std::get<RenderScene>(RenderScene::Create({2, 1, 1, kMaps}));
        const auto material = std::get<MaterialId>(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto faces = Faces(material);
        const auto cube = Cube();
        const auto geometry = std::get<GeometryId>(scene.CreateGeometry(
            {kCubeVertices, kCubeTriangles, glm::vec3(-1), glm::vec3(1), faces},
            {cube.positions, cube.triangleIndices, cube.normals}));
        const auto instance = std::get<InstanceId>(scene.CreateInstance({geometry}));
        RunWorkSession(backend.GetDevice(), scene, shaders, 1024,
                       {2 * WorkBudget{kMaps, kMaps}.ConsumptionBytes()}, [&](SceneSession& session)
                       { CheckRejections({session, backend, instance, geometry, material}); });
        Require(!backend.HasBackendViolations(), "Rejected Detailed observations did not settle");
    }
}
