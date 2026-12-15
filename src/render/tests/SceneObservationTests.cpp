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
#include <iostream>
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
        constexpr uint64_t kComparisonBytes = 2 * kCubeBytes + 48;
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

        constexpr detail::SceneStorageLimits kLimits{65'536, 256, 256, 256};

        void CheckWorkPlan()
        {
            using namespace detail;
            constexpr SceneDesc scene{2, 1, 1, 683};
            constexpr uint64_t kMaxBufferBytes = 1 << 20;
            const auto plan = [&](WorkLayout layout, uint32_t capacity)
            { return PlanGeometryWork(scene, layout, capacity, kLimits, kMaxBufferBytes); };
            const auto tables = Take(PlanSceneTables(scene, kLimits));
            const auto stats = Take(plan(WorkLayout::Statistics, 683));
            const auto full = Take(plan(WorkLayout::Detailed, 682));
            const auto error = std::get<GeometryWorkError>(plan(WorkLayout::Detailed, 683));
            Require(tables.back().sizeBytes == 10'928 && !stats.fixedBytes &&
                        stats.listBytes == 10'928 && !stats.checkBytes &&
                        stats.observationBytes == 48 && full.fixedBytes == 10'928 &&
                        full.listBytes == 10'912 && full.checkBytes == 65'472 &&
                        full.observationBytes == 87'360 && error.resource == "checks" &&
                        error.field == "maxStorageRangeBytes" && error.actual == 65'568 &&
                        error.expected == 65'536,
                    "A single view limit was confused with total work bytes");
            for (const auto& p : {stats, full})
            {
                Require(p.countsBytes == 16 && p.bucketBytes == 16 && p.diagnosticsBytes == 16,
                        "Work metadata needs three distinct views");
                GeometryWorkObservations::Reservation reservation;
                GeometryWorkObservations enough({p.observationBytes});
                GeometryWorkObservations shortByOne({p.observationBytes - 1});
                const auto demand = shortByOne.Reserve(reservation, kView, p);
                Require(demand && demand->requiredBytes == p.observationBytes &&
                            !reservation.IsGranted() && !enough.Reserve(reservation, kView, p) &&
                            reservation.IsGranted(),
                        "Readback budget must be checked against copied ranges only");
            }
            const auto zero = Take(plan(WorkLayout::Comparison, 0));
            const auto over = std::get<GeometryWorkError>(PlanGeometryWork(
                {4097, 1, 1, 1}, WorkLayout::Comparison, 0, kLimits, kMaxBufferBytes, true));
            const auto guard = std::get<GeometryWorkError>(
                PlanGeometryWork({1, 1, 1, 4096}, WorkLayout::Comparison, 4096, kLimits,
                                 kMaxBufferBytes, false, true));
            Require(zero.append && !zero.listCopyBytes && zero.listBytes == 16 &&
                        zero.observationBytes == 10976 && over.resource == "reservations" &&
                        over.actual == 65552 && guard.resource == "list" && guard.actual == 65552,
                    "Physical limits must include the dummy, guard and reservation array");
            auto limits = kLimits;
            limits.maxDispatchGroupsX = 1;
            const auto failure = [&](SceneDesc input, uint64_t bytes)
            {
                return std::get<GeometryWorkError>(PlanGeometryWork(
                    input, WorkLayout::Comparison, input.materialMapCapacity, limits, bytes));
            };
            Require(failure({65, 1, 1, 1}, 1000).resource == "generation" &&
                        failure({1, 1, 1, 65}, 2000).field == "groupsX" &&
                        failure({1, 1, 1, 64}, 1023).field == "maxBufferBytes",
                    "Work planning lost the instance, clear or allocation limit");
            limits.storageOffsetAlignmentBytes = 0;
            Require(failure(scene, kMaxBufferBytes).field == "storageOffsetAlignmentBytes",
                    "Invalid storage alignment accepted");
            std::cout << "Work plan: list=" << stats.listBytes << " detailed=" << full.fixedBytes
                      << '/' << full.listBytes << '/' << full.checkBytes
                      << " rejected=" << error.resource << ' ' << error.actual << " > "
                      << error.expected << '\n';
        }

        void CheckRouting(bool compact, bool record = false)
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
            auto& fixed = reads.work.fixed;
            fixed = destination(8);
            const auto extra = destination(11);
            const auto a = copy(reads.probes.front());
            const auto b = copy(*fixed);
            const auto c = copy(extra);
            if (compact)
            {
                reads.work.list = destination(12);
                reads.work.counts = destination(13);
                reads.work.bucket = destination(14);
                reads.work.diagnostics = destination(15);
                const auto list = copy(*reads.work.list);
                const auto counts = copy(*reads.work.counts);
                const auto bucket = copy(*reads.work.bucket);
                const auto diagnostics = copy(*reads.work.diagnostics);
                if (record)
                {
                    reads.work.reservations = destination(16);
                    const auto evidence = copy(*reads.work.reservations);
                    Require(!reads.Route(
                                std::array{evidence, diagnostics, counts, a, bucket, b, list}) &&
                                reads.work.reservations->record,
                            "Shuffled reservation missing");
                    auto swapped = evidence;
                    swapped.buffer = list.buffer;
                    Require(!reads.Route(
                                std::array{list, swapped, diagnostics, counts, a, bucket, b}) &&
                                !reads.work.reservations->record && reads.work.list->record,
                            "A swapped reservation buffer was accepted");
                }
                const auto otherValid = [&]
                {
                    return reads.probes.front().record && fixed->record &&
                           reads.work.list->record && reads.work.counts->record &&
                           reads.work.bucket->record;
                };
                Require(!reads.Route(std::array{list, diagnostics, counts, a, bucket, b}) &&
                            otherValid() && reads.work.diagnostics->record,
                        "Shuffled work routing failed");
                auto stale = diagnostics;
                stale.buffer = counts.buffer;
                Require(!reads.Route(std::array{list, stale, counts, a, bucket, b}) &&
                            otherValid() && !reads.work.diagnostics->record,
                        "Wrong handle damaged other work targets");
                Require(!reads.Route(std::array{list, counts, a, bucket, b}) && otherValid() &&
                            !reads.work.diagnostics->record,
                        "Missing work target was claimed");
                if (record)
                {
                    Require(!reads.Route(std::array{list, diagnostics, counts, a, bucket, b}) &&
                                otherValid() && !reads.work.reservations->record,
                            "Missing reservations were accepted");
                }
            }
            const auto point = Take(queue.Submit(std::move(commands)));
            const auto& probe = reads.probes.front();
            if (!compact)
            {
                Require(!reads.Route(std::array{b, a}) && probe.record && fixed->record,
                        "Routing depended on copy order");
                Require(!reads.Route(std::array{b, a, b}) && probe.record && !fixed->record,
                        "Duplicate work invalidated the wrong result");
                auto wrong = a;
                wrong.buffer = b.buffer;
                Require(!reads.Route(std::array{wrong, b}) && !probe.record && fixed->record,
                        "A mismatched handle escaped routing");
                const auto orphan = reads.Route(std::array{b, c, a});
                Require(orphan && orphan->field == "unclaimedReadback" && probe.record &&
                            fixed->record,
                        "An unclaimed record was lost or damaged independent targets");
                Require(!reads.Route(std::array{a}) && probe.record && !fixed->record,
                        "Missing work escaped routing");
            }

            detail::GeometryWorkObservations observations({record    ? 96u
                                                           : compact ? 80u
                                                                     : kItemBytes});
            detail::GeometryWorkObservations::Reservation reservation;
            const auto plan = Take(detail::PlanGeometryWork(
                {1, 1, 1, 1}, compact ? detail::WorkLayout::Comparison : detail::WorkLayout::Fixed,
                1, kLimits, kItemBytes, record));
            Require(!observations.Reserve(reservation, kView, plan) && reservation.IsGranted(),
                    "Could not reserve one work item");
            const ScenePublishReceipt receipt{1, 1, 1, point, {}, 0, SceneProbeStatus::Submitted};
            observations.Commit(reservation, receipt, glm::mat4(1), std::move(reads.work));
            backend.Complete(point);
            std::vector<GeometryWorkResult> results;
            observations.PrepareResults(point.GetValue(), results);
            Require(
                !observations.Deliver(device, results) && results.size() == 1 &&
                    std::get<GeometryWorkError>(std::get<SceneSessionError>(results[0].fixed).cause)
                            .resource == (record    ? "reservations"
                                          : compact ? "diagnostics"
                                                    : "fixed") &&
                    !results[0].compact && !backend.GetMapAttempts() && !observations.HasPending(),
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

            auto Submit(size_t count = 0, bool compact = false, CompactOptions options = {})
            {
                auto result =
                    work.Submit(*session, {kView, std::span(requests).first(count), true},
                                compact ? FixedWorkMode::CompareAll : FixedWorkMode::All, options);
                const auto* frame = std::get_if<SceneViewReceipt>(&result);
                if (compact && frame && frame->geometryWorkStatus == Status::Submitted)
                {
                    const auto capacity = options.capacity.value_or(kFaces);
                    const size_t copies = 4 + (capacity != 0) + options.record;
                    const auto ids = backend.GetReadbackIds().last(copies);
                    const auto raw = capacity ? 2 : 1;
                    backend.SetReadbackBytes(ids[raw],
                                             core::Bytes(SceneAbi::WorkCounts{1, 1, kFaces, 0}));
                    backend.SetReadbackBytes(ids[raw + 1], core::Bytes(SceneAbi::WorkBucket{
                                                               kFaces, capacity, kFaces - capacity,
                                                               capacity < kFaces ? 1u : 0u}));
                    backend.SetReadbackBytes(
                        ids[raw + 2],
                        core::Bytes(SceneAbi::WorkDiagnostics{
                            0, 0, static_cast<uint32_t>(frame->publication.sequence), 0}));
                    if (options.record)
                    {
                        backend.SetReadbackBytes(ids.back(),
                                                 core::Bytes(SceneAbi::WorkReservation{
                                                     SceneAbi::kWorkPassed, 0, kFaces, capacity}));
                    }
                }
                return result;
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
                         const std::filesystem::path& directory, bool compact)
        {
            const auto bytes = compact ? kComparisonBytes : kCubeBytes;
            for (const auto limits : {GeometryWorkBudget{bytes - 1}, GeometryWorkBudget{bytes, 0}})
            {
                rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
                Fixture f(backend, shaders, directory, limits);
                const auto error = std::get<SceneSessionError>(f.Submit(1, compact));
                const auto& demand = std::get<GeometryWorkBudgetError>(error.cause);
                Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                            demand.requiredBytes == bytes && demand.requiredGroups == 1 &&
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
                 {GeometryWorkBudget{2 * bytes, 3}, GeometryWorkBudget{3 * bytes, 2}})
            {
                rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
                Fixture f(backend, shaders, directory, limits);
                for (unsigned i = 0; i < 2; ++i)
                {
                    const auto frame = Take(f.Submit(0, compact));
                    Require(frame.geometryWorkStatus == Status::Submitted,
                            "The first two groups must fit");
                    f.backend.Complete(frame.publication.point);
                }
                const auto before = f.backend.GetReadbackIds().size();
                const auto dispatches = f.backend.GetDispatchAttempts();
                {
                    const auto full = Take(f.Submit(1, compact));
                    const auto& receipt = full.publication;
                    const auto& graph = std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                                            receipt.graphDiagnostics)
                                            ->graph;
                    const auto passes = [&](std::string_view name)
                    { return std::ranges::count(graph.passes, name, &rg::PlannedPass::name); };
                    Require(full.geometryWorkStatus == Status::BudgetFull &&
                                receipt.probeStatus == SceneProbeStatus::Submitted &&
                                f.backend.GetReadbackIds().size() == before + 1 &&
                                before == (compact ? 10u : 2u) &&
                                f.backend.GetDispatchAttempts() == dispatches + (compact ? 6 : 3) &&
                                passes("Append work") == (compact ? 1 : 0) &&
                                passes("Finalize work") == (compact ? 1 : 0) &&
                                passes("Clear compact work") == (compact ? 1 : 0) &&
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
                            ready.geometryWork[0].compact.has_value() == compact &&
                            ready.geometryWork[1].compact.has_value() == compact &&
                            ready.probes[0].publication.sequence == 3 &&
                            Take(ready.probes[0].value).material == f.material,
                        "The two budgets must settle independently");
                const auto next = Take(f.Submit(0, compact)).publication;
                f.backend.Complete(next.point);
                const auto again = f.session->Poll();
                Require(again.geometryWork.size() == 1 &&
                            again.geometryWork[0].publication.sequence == next.sequence,
                        "Delivery did not release both limits");
                f.Close();
            }
        }

        void CheckObservationValidation(const SceneShaderArtifacts& shaders,
                                        const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {kComparisonBytes, 1});
            const auto reject = [&](size_t target, const auto& value, std::string_view field,
                                    uint64_t actual, uint64_t expected)
            {
                const auto receipt = Take(f.Submit(1, true)).publication;
                const auto ids = backend.GetReadbackIds().last(6);
                f.ScriptProbe(receipt, ids.front());
                backend.SetReadbackBytes(ids[target], core::Bytes(value));
                backend.Complete(receipt.point);
                const auto result = f.session->Poll();
                const auto& group = result.geometryWork.at(0);
                const auto& failure = std::get<SceneSessionError>(group.fixed);
                const auto& error = std::get<GeometryWorkError>(failure.cause);
                Require(!result.settlement.diagnostic && !group.compact &&
                            failure.kind == SceneSessionErrorKind::InvalidWork &&
                            group.publication.sequence == receipt.sequence &&
                            error.field == field && error.actual == actual &&
                            error.expected == expected &&
                            Take(result.probes.at(0).value).material == f.material &&
                            f.session->Poll().geometryWork.empty(),
                        "A malformed work observation changed its identity or damaged a probe");
                std::cout << "Expected work error " << error.resource << '.' << error.field
                          << " actual=" << error.actual << " expected=" << error.expected << '\n';
            };
            reject(5, SceneAbi::WorkDiagnostics{0, 0, 1, 1}, "sequence", 0x100000001ull, 1);
            reject(3, SceneAbi::WorkCounts{1, 2, 6, 0}, "passedInstances", 2, 1);
            reject(3, SceneAbi::WorkCounts{1, 1, 7, 0}, "requestedCount", 7, 6);
            reject(4, SceneAbi::WorkBucket{5, 5, 0, 0}, "requestedCount", 5, 6);
            reject(4, SceneAbi::WorkBucket{6, 0xffffffffu, 0, 0}, "effectiveCount", 0xffffffffu, 6);
            reject(4, SceneAbi::WorkBucket{6, 6, 1, 0}, "droppedCount", 1, 0);
            reject(4, SceneAbi::WorkBucket{6, 6, 0, 1}, "overflow", 1, 0);
            reject(5, SceneAbi::WorkDiagnostics{2, 0, 8, 0}, "numericFallbacks", 2, 1);
            reject(5, SceneAbi::WorkDiagnostics{0, 1, 9, 0}, "invalidWorkItems", 1, 0);
            f.Close();
        }

        void CheckTruncatedObservations(const SceneShaderArtifacts& shaders,
                                        const std::filesystem::path& directory)
        {
            for (const bool record : {false, true})
            {
                const uint64_t bytes = 144 + (record ? 16 : 0);
                const CompactOptions zero{.capacity = 0, .record = record};
                {
                    rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
                    Fixture f(backend, shaders, directory, {bytes - 1});
                    const auto error = std::get<SceneSessionError>(f.Submit(0, true, zero));
                    Require(std::get<GeometryWorkBudgetError>(error.cause).requiredBytes == bytes &&
                                !backend.GetBeginAttempts(),
                            "Incorrect zero-capacity charge");
                    f.Close();
                }
                rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
                Fixture f(backend, shaders, directory, {bytes, 1});
                const auto reject = [&]
                {
                    const auto attempts = backend.GetBeginAttempts();
                    const auto sequence = f.session->GetState().sequence;
                    const auto size = backend.GetReadbackIds().size();
                    const auto failure = std::get<SceneSessionError>(
                        f.Submit(0, true, {.capacity = 7, .record = record}));
                    const auto error = std::get<GeometryWorkError>(failure.cause);
                    Require(failure.kind == SceneSessionErrorKind::InvalidWork &&
                                error.resource == "list" && error.field == "capacity" &&
                                error.actual == 7 && error.expected == 6 &&
                                attempts == backend.GetBeginAttempts() &&
                                size == backend.GetReadbackIds().size() &&
                                sequence == f.session->GetState().sequence,
                            "Invalid capacity consumed a submission or was masked by budget");
                };
                reject();
                const auto first = Take(f.Submit(0, true, zero)).publication;
                Require(first.sequence == 1 && first.uploadBytes &&
                            backend.GetReadbackIds().size() == (record ? 5u : 4u),
                        "Corrected capacity must publish the original edits");
                backend.Complete(first.point);
                reject();
                const auto dispatches = backend.GetDispatchAttempts();
                {
                    const auto full = Take(f.Submit(0, true, zero));
                    Require(full.geometryWorkStatus == Status::BudgetFull &&
                                backend.GetReadbackIds().size() == (record ? 5u : 4u) &&
                                backend.GetDispatchAttempts() == dispatches + 5 &&
                                full.raster.draws == kFaces,
                            "BudgetFull skipped zero-capacity computation");
                    backend.Complete(full.publication.point);
                }
                const auto polled = f.session->Poll();
                const auto& compact = polled.geometryWork.at(0).compact.value();
                Require(polled.geometryWork.size() == 1 && compact.observedSequence == 1 &&
                            compact.list.empty() && compact.requestedCount == 6 &&
                            !compact.effectiveCount && compact.droppedCount == 6 &&
                            compact.overflow == 1 &&
                            compact.reservations.size() == (record ? 1u : 0u),
                        "Zero capacity was confused with an absent observation");
                const auto third = Take(f.Submit(1, true, zero)).publication;
                const auto ids = backend.GetReadbackIds().last(record ? 6 : 5);
                f.ScriptProbe(third, ids.front());
                backend.FailReadback(ids.back(), rhi::RhiErrorKind::Backend);
                backend.Complete(third.point);
                const auto failed = f.session->Poll();
                Require(!failed.geometryWork.at(0).compact &&
                            std::holds_alternative<SceneSessionError>(
                                failed.geometryWork.at(0).fixed) &&
                            Take(failed.probes.at(0).value).material == f.material &&
                            f.session->Poll().geometryWork.empty(),
                        "Failed work was delivered or damaged its probe");
                f.Close();
                std::cout
                    << "Zero capacity record=" << record << " bytes=" << bytes
                    << " rejected C=7 idle/full, submitted, budget full, isolated map failure\n";
            }
            for (uint32_t slots : {30u, 31u})
            {
                rhi::test::TestDevice backend(rhi::BindlessDesc{slots, 8});
                Fixture f(backend, shaders, directory, {192});
                const CompactOptions options{.capacity = 2, .record = true};
                if (slots == 30)
                {
                    const auto failure = std::get<SceneSessionError>(f.Submit(0, true, options));
                    Require(std::get<SceneDescriptorCapacityError>(failure.cause).required == 31 &&
                                !backend.GetBeginAttempts(),
                            "Record views missing from descriptor demand");
                }
                else
                {
                    const auto first = Take(f.Submit(0, true, options)).publication;
                    backend.Complete(first.point);
                    const auto result = f.session->Poll();
                    const auto& compact = *result.geometryWork.at(0).compact;
                    Require(compact.effectiveCount == 2 && compact.droppedCount == 4 &&
                                compact.overflow && compact.reservations.at(0).writtenSections == 2,
                            "Valid truncation rejected");
                    for (const auto bucket :
                         {SceneAbi::WorkBucket{6, 3, 3, 1}, SceneAbi::WorkBucket{6, 2, 3, 1},
                          SceneAbi::WorkBucket{6, 2, 4, 0}, SceneAbi::WorkBucket{6, 2, 4, 2}})
                    {
                        const auto receipt = Take(f.Submit(0, true, options)).publication;
                        backend.SetReadbackBytes(backend.GetReadbackIds().last(6)[3],
                                                 core::Bytes(bucket));
                        backend.Complete(receipt.point);
                        const auto bad = f.session->Poll();
                        const auto& group = bad.geometryWork.at(0);
                        const auto error = std::get<GeometryWorkError>(
                            std::get<SceneSessionError>(group.fixed).cause);
                        Require(!group.compact && error.resource == "bucket",
                                "Corrupt truncation accepted");
                        std::cout << "Expected truncated " << error.field
                                  << " actual=" << error.actual << " expected=" << error.expected
                                  << '\n';
                    }
                }
                f.Close();
            }
        }

        void CheckFullProbeBudget(const SceneShaderArtifacts& shaders,
                                  const std::filesystem::path& directory, bool compact)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {compact ? kComparisonBytes : kCubeBytes});
            for (unsigned i = 0; i < 2; ++i)
            {
                const auto receipt = Take(f.session->Publish(std::span(f.requests).first(1)));
                f.ScriptProbe(receipt, backend.GetReadbackIds().back());
                backend.Complete(receipt.point);
            }
            {
                const auto frame = Take(f.Submit(1, compact));
                Require(frame.publication.probeStatus == SceneProbeStatus::BudgetFull &&
                            frame.geometryWorkStatus == Status::Submitted &&
                            backend.GetReadbackIds().size() == (compact ? 7u : 3u),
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
                                      const std::filesystem::path& directory, bool compact)
        {
            const auto extra = compact ? 8u : 0u;
            rhi::test::TestDevice backend(rhi::BindlessDesc{kWorkDescriptors + extra, 8});
            Fixture f(backend, shaders, directory, {compact ? kComparisonBytes : kCubeBytes});
            const auto first = Take(f.Submit(0, compact)).publication;
            backend.Complete(first.point);
            // Reclaim the initial dispatch descriptors without polling away the ready group.
            Require(Take(backend.GetDevice().GetGraphicsQueue().Query(first.point)) ==
                        rhi::CompletionStatus::Completed,
                    "The initial descriptor set has not retired");
            // Reserved slot, four tables, one raw SRV, two fixed UAVs and any compact views.
            const uint32_t redrawDescriptors = 1 + 4 + 1 + 2 + extra;
            auto& device = backend.GetDevice();
            const auto buffer = Take(
                device.CreateBuffer({16, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead}));
            std::vector<rhi::OwnedDescriptor<rhi::DescriptorKind::RawBufferSrv>> held;
            for (uint32_t i = 0; i < kWorkDescriptors + extra - redrawDescriptors + 1; ++i)
            {
                held.push_back(Take(device.CreateRawBufferSrv(buffer.GetHandle(), {0, 16})));
            }
            const auto failure = std::get<SceneSessionError>(f.Submit(0, compact));
            Require(failure.kind == SceneSessionErrorKind::Retry &&
                        std::get<rhi::RhiError>(failure.cause).kind ==
                            rhi::RhiErrorKind::OutOfDescriptors,
                    "BudgetFull incorrectly skipped a work UAV");
            held.pop_back();
            {
                const auto redraw = Take(f.Submit(0, compact));
                Require(redraw.geometryWorkStatus == Status::BudgetFull &&
                            redraw.publication.sequence == first.sequence + 1 &&
                            !redraw.publication.uploadBytes &&
                            backend.GetReadbackIds().size() == (compact ? 5u : 1u),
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
                              const std::filesystem::path& directory, bool compact)
        {
            for (uint32_t queries : {0u, 1u, 2u})
            {
                const auto required = kWorkDescriptors + queries + (compact ? 8 : 0);
                for (const auto capacity : {required - 1, required})
                {
                    rhi::test::TestDevice backend(rhi::BindlessDesc{capacity, 8});
                    Fixture f(backend, shaders, directory,
                              {compact ? kComparisonBytes : kCubeBytes});
                    if (capacity < required)
                    {
                        const auto failure =
                            std::get<SceneSessionError>(f.Submit(queries, compact));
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
                        const auto failure =
                            std::get<SceneSessionError>(f.Submit(queries, compact));
                        Require(failure.kind == SceneSessionErrorKind::Retry &&
                                    std::get<rhi::RhiError>(failure.cause).kind ==
                                        rhi::RhiErrorKind::OutOfDescriptors,
                                "Temporary descriptor pressure must be retryable");
                    }
                    const bool exact = capacity == required;
                    {
                        const auto frame = exact ? Take(f.Submit(queries, compact))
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
                             rhi::RhiErrorKind kind, bool compact)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            {
                Fixture f(backend, shaders, directory,
                          {2 * (compact ? kComparisonBytes : kCubeBytes)});
                const auto receipt = Take(f.Submit(1, compact)).publication;
                const auto ids = f.backend.GetReadbackIds();
                f.ScriptProbe(receipt, ids[0]);
                f.backend.FailReadback(failWork ? ids.back() : ids.front(), kind);
                if (kind != rhi::RhiErrorKind::Backend)
                {
                    // Leave the second mixed batch in flight when the first batch faults.
                    const auto second = Take(f.Submit(1, compact));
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
                                f.backend.GetMapAttempts() == (compact && !failWork ? 6u : 2u),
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
        CheckWorkPlan();
        CheckRouting(true, true);
        CheckTruncatedObservations(shaders, testShaders);
        CheckObservationValidation(shaders, testShaders);
        CheckFixtureFailure(shaders, testShaders);
        CheckAffineView(shaders, testShaders);
        for (bool compact : {false, true})
        {
            CheckFullProbeBudget(shaders, testShaders, compact);
            CheckFullWorkDescriptors(shaders, testShaders, compact);
            CheckRouting(compact);
            CheckBudget(shaders, testShaders, compact);
            CheckDescriptors(shaders, testShaders, compact);
            for (bool failWork : {false, true})
            {
                for (auto kind : {rhi::RhiErrorKind::Backend, rhi::RhiErrorKind::DeviceLost,
                                  rhi::RhiErrorKind::ExecutionUnknown})
                {
                    CheckMapFailure(shaders, testShaders, failWork, kind, compact);
                }
            }
            std::cout << "Settled work: compact=" << compact
                      << " descriptors=" << (compact ? 29 : 21)
                      << " plus probes; routing/budget/map faults passed\n";
        }
    }
}
