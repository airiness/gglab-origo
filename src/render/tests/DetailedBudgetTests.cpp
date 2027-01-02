#include "DetailedBudgetTests.h"

#include "SceneShaderFixture.h"
#include "WorkBarrierTests.h"
#include "WorkDispatchChecks.h"
#include "WorkGraphChecks.h"
#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"
#include "consumer/GeometryFixture.h"
#include "shaders/SceneLayout.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/render/test/WorkBudget.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <utility>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        using Status = GeometryWorkObservationStatus;
        using Probe = SceneProbeStatus;
        constexpr SceneViewDesc kView{.extent = {16, 16}};
        constexpr GeometryWorkRequest kDetailed{.inspection = GeometryWorkInspection::Detailed};
        constexpr GeometryWorkRequest kStatistics{};
        constexpr uint32_t kMaps = 25;
        constexpr uint32_t kDefaultDescriptors = 64;
        constexpr uint64_t kDetailedBytes = WorkBudget{kMaps, kMaps}.ConsumptionBytes();
        static_assert(kDetailedBytes == 3'248 && kDetailedBytes + kStatisticsBytes == 3'296);

        struct ExpectedGroup
        {
            uint64_t sequence;
            GeometryWorkRequest request = kDetailed;
        };

        struct Fixture
        {
            Fixture(const SceneShaderArtifacts& shaders, GeometryWorkBudget budget,
                    uint32_t maps = kMaps, uint32_t descriptors = kDefaultDescriptors)
                : backend(rhi::BindlessDesc{descriptors, 8}, false, 65'536), maps(maps),
                  scene(std::get<RenderScene>(RenderScene::Create({1, 1, 1, maps})))
            {
                const auto cube = Cube();
                const auto faces = Faces(material);
                geometry = std::get<GeometryId>(scene.CreateGeometry(
                    {kCubeVertices, kCubeTriangles, glm::vec3(-1), glm::vec3(1), faces},
                    {cube.positions, cube.triangleIndices, cube.normals}));
                probe = {std::get<InstanceId>(scene.CreateInstance({geometry})), 0};
                session = std::get<std::unique_ptr<SceneSession>>(
                    SceneSession::Create(backend.GetDevice(), scene, shaders, 1024, budget));
            }

            ~Fixture()
            {
                // Preserve the original failure if a check throws with undelivered groups.
                if (std::uncaught_exceptions())
                {
                    const auto closed = session->Close();
                    if (closed.settlement.pendingPoint)
                    {
                        backend.Complete(*closed.settlement.pendingPoint);
                    }
                    static_cast<void>(session->Poll());
                    static_cast<void>(session->Close());
                }
            }

            void ScriptProbe(const ScenePublishReceipt& receipt, uint64_t id)
            {
                const auto result = ProbeRecord(receipt, probe.instance, geometry, material, true);
                backend.SetReadbackBytes(id, core::Bytes(result));
            }

            // Complete the frame and retire its descriptors, but do not release either budget.
            SceneViewReceipt Submit(std::optional<GeometryWorkRequest> work, Status expected,
                                    Probe expectedProbe = Probe::None)
            {
                const auto before = backend.GetReadbackIds().size();
                const auto sequence = session->GetState().sequence;
                const bool detailed = work && work->inspection == GeometryWorkInspection::Detailed;
                auto frame = std::get<SceneViewReceipt>(session->SubmitView(
                    {.view = kView,
                     .probes = std::span(&probe, expectedProbe == Probe::None ? 0u : 1u),
                     .includeGraphDiagnostics = detailed,
                     .geometryWork = work}));
                const auto& receipt = frame.publication;
                Require(frame.geometryWorkStatus == expected &&
                            receipt.probeStatus == expectedProbe &&
                            receipt.sequence == sequence + 1 && frame.raster.draws == kCubeFaces,
                        "Detailed work and probe budgets must not change publication or drawing");
                if (detailed)
                {
                    // Also checks the recorded dispatches and absence of copies when full.
                    CheckDetailedGraph(frame, 1, maps, work->capacity.value_or(maps));
                }
                const auto created = backend.GetReadbackIds().subspan(before);
                const size_t probes = expectedProbe == Probe::Submitted ? 1 : 0;
                uint64_t probeId = 0;
                if (expected == Status::Submitted)
                {
                    const WorkReadbackIds ids(created, probes, true,
                                              {.capacity = work->capacity, .consume = detailed},
                                              !detailed);
                    probeId = ids.firstProbe;
                    // The controlled backend's zeroed ranges represent an empty visible set.
                    backend.SetReadbackBytes(
                        ids.diagnostics, core::Bytes(SceneAbi::WorkDiagnostics{
                                             0, 0, static_cast<uint32_t>(receipt.sequence), 0}));
                }
                else
                {
                    Require(created.size() == probes, "Unobserved work allocated readbacks");
                    probeId = probes ? created.front() : 0;
                }
                if (probes)
                {
                    ScriptProbe(receipt, probeId);
                }
                backend.Complete(receipt.point);
                Require(std::get<rhi::CompletionStatus>(
                            backend.GetDevice().GetGraphicsQueue().Query(receipt.point)) ==
                            rhi::CompletionStatus::Completed,
                        "Completed frame still holds its transient descriptors");
                return frame;
            }

            SceneSessionError Reject(GeometryWorkRequest work = kDetailed, bool temporary = false,
                                     std::span<const SceneProbeRequest> probes = {})
            {
                const auto sequence = session->GetState().sequence;
                const auto submissions = backend.GetSubmitAttempts();
                const auto begins = backend.GetBeginAttempts();
                auto error = std::get<SceneSessionError>(
                    session->SubmitView({.view = kView, .probes = probes, .geometryWork = work}));
                Require(session->GetState().sequence == sequence &&
                            backend.GetSubmitAttempts() == submissions &&
                            (temporary ? error.kind == SceneSessionErrorKind::Retry
                                       : error.kind == SceneSessionErrorKind::InvalidWork &&
                                             backend.GetBeginAttempts() == begins),
                        "Rejected Detailed work advanced publication or had the wrong recovery");
                return error;
            }

            void Deliver(std::initializer_list<ExpectedGroup> groups,
                         std::initializer_list<uint64_t> probes = {})
            {
                const auto poll = session->Poll();
                Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                            !poll.settlement.probesPending &&
                            poll.geometryWork.size() == groups.size() &&
                            poll.probes.size() == probes.size(),
                        "Unexpected observations after completing all submissions");
                for (const auto& [sequence, request] : groups)
                {
                    const auto group =
                        std::ranges::find_if(poll.geometryWork, [&](const auto& entry)
                                             { return entry.publication.sequence == sequence; });
                    Require(group != poll.geometryWork.end(),
                            "Expected work observation not delivered");
                    const auto* data = std::get_if<GeometryWorkDetails>(&group->value);
                    const auto& stats =
                        data ? data->statistics : std::get<GeometryWorkStatistics>(group->value);
                    const auto capacity = request.capacity.value_or(maps);
                    const bool detailed = request.inspection == GeometryWorkInspection::Detailed;
                    Require(group->request.inspection == request.inspection &&
                                group->request.frustumCulling == request.frustumCulling &&
                                group->materialMapCapacity == maps && group->capacity == capacity &&
                                stats.observedSequence == sequence && bool(data) == detailed &&
                                (!data ||
                                 (data->fixed.size() == maps && data->list.size() == capacity &&
                                  data->checks.size() == capacity && !stats.effectiveCount &&
                                  std::ranges::all_of(data->list, [](const auto& item)
                                                      { return item == GeometryWorkItem{}; }) &&
                                  std::ranges::all_of(
                                      data->checks, [](const auto& check)
                                      { return check.status == GeometryWorkStatus::Unwritten; }))),
                            "Observation was downgraded, truncated or delivered with the wrong "
                            "identity");
                }
                for (const auto sequence : probes)
                {
                    Require(std::ranges::any_of(
                                poll.probes,
                                [&](const auto& result)
                                {
                                    return result.publication.sequence == sequence &&
                                           std::get<SceneProbeValue>(result.value).material ==
                                               material;
                                }),
                            "Work pressure suppressed an accepted probe");
                }
            }

            void Close()
            {
                const auto closed = session->Close();
                Require(closed.canDestroy && closed.status == SceneCloseStatus::Closed &&
                            !backend.HasBackendViolations(),
                        "Detailed budget fixture did not settle");
            }

            rhi::test::TestDevice backend;
            uint32_t maps;
            RenderScene scene;
            MaterialId material = std::get<MaterialId>(scene.CreateMaterial({{1, 0, 0, 1}}));
            GeometryId geometry;
            SceneProbeRequest probe{};
            std::unique_ptr<SceneSession> session;
        };

        void CheckResidentDispatches(const SceneShaderArtifacts& shaders)
        {
            // One six-section cube. Distinguish capacity (two groups at C=65) from both
            // scene capacity (four) and possible demand (at most one group, even before cull).
            constexpr uint32_t kMapSlots = 193;
            Fixture f(shaders, {WorkBudget{kMapSlots, 65}.ConsumptionBytes(), 1}, kMapSlots);
            const auto revision = f.Submit(std::nullopt, Status::None).publication.revision;
            const auto& backend = f.backend;
            for (const auto [capacity, cull] : {std::pair{65u, true},
                                                {64u, true},
                                                {8u, true},
                                                {7u, true},
                                                {7u, false},
                                                {0u, true}})
            {
                const GeometryWorkRequest request{.inspection = GeometryWorkInspection::Detailed,
                                                  .frustumCulling = cull,
                                                  .capacity = capacity};
                const auto sequence = f.session->GetState().sequence + 1;
                const auto maps = backend.GetMapAttempts();
                std::optional<ResidentWorkInputs> observed;
                for (const auto status : {Status::Submitted, Status::BudgetFull})
                {
                    const auto waits = backend.GetWaitAttempts();
                    const auto begins = backend.GetBeginAttempts();
                    const auto submissions = backend.GetSubmitAttempts();
                    const auto dispatches = backend.GetDispatchAttempts();
                    auto frame = f.Submit(request, status);
                    const auto& receipt = frame.publication;
                    Require(receipt.revision == revision && !receipt.uploadBytes &&
                                !frame.raster.geometryUploadBytes &&
                                backend.GetWaitAttempts() == waits &&
                                backend.GetMapAttempts() == maps &&
                                backend.GetBeginAttempts() == begins + 1 &&
                                backend.GetSubmitAttempts() == submissions + 1 &&
                                backend.GetLastSubmittedValue() == receipt.point.GetValue() &&
                                backend.GetDispatchAttempts() ==
                                    dispatches + DetailedDispatches(capacity),
                            "Detailed compute waited, mapped, re-recorded or split a submission");
                    std::cout << "Resident Detailed sequence=" << receipt.sequence
                              << " C=" << capacity << " cull=" << cull
                              << " submitted=" << (status == Status::Submitted)
                              << " waits=" << backend.GetWaitAttempts() - waits
                              << " maps=" << backend.GetMapAttempts() - maps
                              << " begins=" << backend.GetBeginAttempts() - begins
                              << " submissions=" << backend.GetSubmitAttempts() - submissions
                              << " dispatches=" << backend.GetDispatchAttempts() - dispatches
                              << '\n';
                    auto inputs = CheckWorkDispatches(backend, dispatches, shaders, receipt,
                                                      kMapSlots, request);
                    if (status == Status::Submitted)
                    {
                        observed.emplace(std::move(inputs));
                    }
                    else
                    {
                        Require(observed == inputs,
                                "BudgetFull changed the resident buffers or frozen view");
                    }
                    CheckResidentRecording(receipt, kMapSlots, capacity, status);
                    if (capacity == 65)
                    {
                        CheckDetailedMutations(std::move(frame), 1, kMapSlots, capacity);
                    }
                }
                f.Deliver({{sequence, request}});
                Require(backend.GetMapAttempts() == maps + DetailedCopies(capacity) &&
                            f.session->Poll().geometryWork.empty(),
                        "Expected one completed group and no mapping for BudgetFull");
            }
            f.Close();
        }

        void CheckStorageRange(const SceneShaderArtifacts& shaders)
        {
            constexpr GeometryWorkRequest kFits{.inspection = GeometryWorkInspection::Detailed,
                                                .capacity = 682};
            static_assert(WorkBudget{683, 682}.ConsumptionBytes() == 87'360);
            static_assert(WorkBudget{683, 683}.ConsumptionBytes() == 87'472);
            Fixture f(shaders, {87'472, 1}, 683);
            const auto reject = [&]
            {
                const auto before = f.backend.GetReadbackIds().size();
                const auto failure =
                    f.Reject({.inspection = GeometryWorkInspection::Detailed, .capacity = 683});
                const auto& limit = std::get<GeometryWorkError>(failure.cause);
                Require(limit.resource == "checks" && limit.field == "maxStorageRangeBytes" &&
                            limit.actual == 65'568 && limit.expected == 65'536 &&
                            f.backend.GetReadbackIds().size() == before,
                        "Observation pressure hid the physical check view limit");
            };
            reject();
            f.Submit(kFits, Status::Submitted);
            reject();
            f.Submit(kFits, Status::BudgetFull);
            f.Deliver({{1, kFits}});
            f.Submit(kFits, Status::Submitted);
            f.Deliver({{3, kFits}});
            f.Close();
        }

        enum class UpgradeCase
        {
            Admitted,
            DescriptorShortage,
            ColorPass,
            MaterialEdit,
            ObservationTooLarge,
            ObservationBusy
        };

        void CheckUpgradePressure(const SceneShaderArtifacts& shaders, uint32_t descriptors,
                                  UpgradeCase scenario)
        {
            const bool fits = scenario == UpgradeCase::Admitted;
            const bool edit = scenario == UpgradeCase::MaterialEdit;
            const bool tooLarge = scenario == UpgradeCase::ObservationTooLarge;
            const bool busy = scenario == UpgradeCase::ObservationBusy;
            constexpr auto demand = WorkBudget{kMaps, kCubeFaces}.ConsumptionBytes();
            GeometryWorkBudget budget{kDetailedBytes, 1};
            if (tooLarge || busy)
            {
                budget = {tooLarge ? demand - 1 : demand, 2};
            }
            Fixture f(shaders, budget, kMaps, descriptors);
            if (busy)
            {
                // The uncollected group leaves room for Statistics but not Detailed.
                f.Submit(kStatistics, Status::Submitted);
            }
            else
            {
                f.Submit(std::nullopt, Status::None);
            }
            SceneUpdateCounts uploads{};
            if (edit)
            {
                // The scatter pass pushes an otherwise exact fit over the heap limit.
                Require(!f.scene.SetMaterialColor(f.material, {0, 1, 0, 1}),
                        "Material edit failed");
                uploads[static_cast<size_t>(SceneTable::Material)] = 1;
            }
            const auto revision = f.session->GetState().acceptedRevision;
            auto& gpu = f.backend;
            rendergraph::CapturePool pool(gpu.GetDevice(), {1, kMetadataBytes});
            constexpr GeometryWorkRequest detailed{.inspection = GeometryWorkInspection::Detailed,
                                                   .frustumCulling = false,
                                                   .capacity = kCubeFaces};
            SceneViewRequest request{.view = kView, .geometryWork = detailed};
            rhi::OwnedGraphicsPipeline pipeline;
            if (scenario == UpgradeCase::ColorPass)
            {
                pipeline = MakeColorPipeline(gpu.GetDevice());
                request.view.colorPass = pipeline.GetHandle();
                request.includeGraphDiagnostics = true;
            }
            if (tooLarge)
            {
                request.allowStatisticsFallback = true;
            }
            else
            {
                request.workCapture =
                    WorkCaptureRequest{WorkCaptureTarget::CountsBeforeFinalize, pool, true};
            }
            const auto begins = gpu.GetBeginAttempts();
            const auto submissions = gpu.GetSubmitAttempts();
            const auto dispatches = gpu.GetDispatchAttempts();
            const auto bytes = gpu.GetRecordedBufferCopyBytes();
            const auto waits = gpu.GetWaitAttempts();
            const auto reads = gpu.GetReadbackIds().size();
            {
                const auto result = f.session->SubmitView(request);
                const auto* frame = std::get_if<SceneViewReceipt>(&result);
                Require(frame && frame->publication.sequence == 2 &&
                            frame->publication.revision == revision &&
                            frame->publication.uploadCounts == uploads &&
                            frame->raster.draws == kCubeFaces &&
                            frame->geometryWorkStatus == Status::Submitted &&
                            gpu.GetBeginAttempts() == begins + 1 &&
                            gpu.GetSubmitAttempts() == submissions + 1 &&
                            gpu.GetWaitAttempts() == waits,
                        "Optional Detailed blocked the redraw or changed the frozen update");
                const auto refusal = busy ? WorkAdmission::Busy : WorkAdmission::OverLimit;
                Require(fits ? !frame->rejectedUpgrade &&
                                   std::holds_alternative<rendergraph::CaptureReadback>(
                                       frame->workCapture)
                             : frame->rejectedUpgrade == refusal &&
                                   std::holds_alternative<std::monostate>(frame->workCapture),
                        "Capture receipt disagreed with upgrade admission");
                if (scenario == UpgradeCase::ColorPass)
                {
                    const auto& snapshot = *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                        frame->publication.graphDiagnostics);
                    const auto draws = std::ranges::count_if(
                        snapshot.run.commands, [](const auto& command)
                        { return std::holds_alternative<rhi::DrawArguments>(command.arguments); });
                    Require(draws == kCubeFaces + 1 && frame->raster.geometryUploads == 0,
                            "Statistics rebuild must preserve exactly one color draw");
                }
                constexpr auto upgradedBytes = demand + kMetadataBytes;
                constexpr size_t kCompactDispatches = 3;
                Require(gpu.GetRecordedBufferCopyBytes() - bytes ==
                                (fits ? upgradedBytes : kStatisticsBytes) &&
                            gpu.GetDispatchAttempts() - dispatches ==
                                (fits ? DetailedDispatches(kCubeFaces) : kCompactDispatches) + edit,
                        "Unexpected physical work for the admitted plan");
                const auto created = gpu.GetReadbackIds().subspan(reads);
                const auto copies =
                    fits ? DetailedCopies(kCubeFaces) : kStatisticsBytes / kMetadataBytes;
                Require(created.size() == copies + (fits ? 1u : 0u),
                        "Unexpected upgrade readback count");
                const WorkReadbackIds ids(created.first(copies), 0, true,
                                          {.capacity = kCubeFaces, .consume = fits}, !fits);
                gpu.SetReadbackBytes(ids.diagnostics,
                                     core::Bytes(SceneAbi::WorkDiagnostics{0, 0, 2, 0}));
                gpu.Complete(frame->publication.point);
            }
            auto expected = detailed;
            if (!fits)
            {
                expected.inspection = GeometryWorkInspection::Statistics;
            }
            if (busy)
            {
                f.Deliver({{1, kStatistics}, {2, expected}});
            }
            else
            {
                f.Deliver({{2, expected}});
            }
            f.Close();
        }

        void CheckUpgradeErrors(const SceneShaderArtifacts& shaders)
        {
            Fixture f(shaders, {kDetailedBytes, 1});
            f.Submit(std::nullopt, Status::None);
            auto& gpu = f.backend;
            const auto begins = gpu.GetBeginAttempts();
            const auto submissions = gpu.GetSubmitAttempts();
            const auto waits = gpu.GetWaitAttempts();
            // The resident redraw creates a view constant buffer, then fixed and
            // compact readbacks before the first shared copy (counts).
            constexpr size_t kViewBuffers = 1;
            constexpr size_t kDetailedCopiesBeforeCounts = 2;
            const auto reject = [&](size_t skip, bool optional)
            {
                gpu.FailNextBufferCreation(skip);
                const auto result = f.session->SubmitView({.view = kView,
                                                           .geometryWork = kDetailed,
                                                           .allowStatisticsFallback = optional});
                const auto& error = std::get<SceneSessionError>(result);
                Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                            std::get<rhi::RhiError>(error.cause).kind ==
                                rhi::RhiErrorKind::Backend &&
                            gpu.GetBeginAttempts() == begins &&
                            gpu.GetSubmitAttempts() == submissions &&
                            gpu.GetWaitAttempts() == waits && f.session->GetState().sequence == 1 &&
                            !f.session->InspectGeometryWork(kView, kDetailed).outstandingGroups,
                        "Required buffer failure was hidden by a retry");
            };
            reject(0, true);
            reject(kViewBuffers, false);
            reject(kViewBuffers + kDetailedCopiesBeforeCounts, true);
            gpu.FailNextBufferCreation(kViewBuffers, rhi::RhiErrorKind::DeviceLost);
            const auto failed = f.session->SubmitView(
                {.view = kView, .geometryWork = kDetailed, .allowStatisticsFallback = true});
            const auto closed = f.session->Close();
            Require(std::get<SceneSessionError>(failed).kind == SceneSessionErrorKind::Terminal &&
                        closed.status == SceneCloseStatus::Faulted && closed.canDestroy &&
                        gpu.GetBeginAttempts() == begins &&
                        gpu.GetSubmitAttempts() == submissions && !gpu.HasBackendViolations(),
                    "Device loss was retried as Statistics");
        }

        void CheckDescriptors(const SceneShaderArtifacts& shaders)
        {
            // Redraw: null, four permanent tables, one raw view shared by six draws,
            // fixed clear/build, compact clear/append/finalize and check clear/consume.
            constexpr uint32_t kResident = 1 + 4;
            constexpr uint32_t kRaster = 1;
            constexpr uint32_t kFixed = 2;
            constexpr uint32_t kCompact = 8;
            constexpr uint32_t kConsumer = 1 + 5;
            constexpr uint32_t kRequired = kResident + kRaster + kFixed + kCompact + kConsumer;
            static_assert(kRequired == 22);
            CheckUpgradePressure(shaders, kRequired - 1, UpgradeCase::DescriptorShortage);
            CheckUpgradePressure(shaders, kRequired, UpgradeCase::Admitted);
            CheckUpgradePressure(shaders, kRequired, UpgradeCase::MaterialEdit);
            // The extra sampled view no longer fits Detailed. Rebuild the same frozen view.
            CheckUpgradePressure(shaders, kRequired, UpgradeCase::ColorPass);
            {
                Fixture f(shaders, {kDetailedBytes - 1, 1}, kMaps, kRequired - 1);
                f.Submit(std::nullopt, Status::None);
                const auto before = f.backend.GetReadbackIds().size();
                Require(std::holds_alternative<SceneDescriptorCapacityError>(f.Reject().cause) &&
                            f.backend.GetReadbackIds().size() == before,
                        "An undersized budget hid permanent descriptor exhaustion");
                const auto mixed = f.Reject(kDetailed, false, std::span{&f.probe, 1});
                Require(std::get<SceneDescriptorCapacityError>(mixed.cause).required ==
                                kRequired + 1 &&
                            f.backend.GetReadbackIds().size() == before,
                        "Probe readback was allocated before checking the mixed descriptor demand");
                f.Close();
            }
            for (const auto capacity : {kRequired - 1, kRequired})
            {
                Fixture f(shaders, {kDetailedBytes, 1}, kMaps, capacity);
                f.Submit(std::nullopt, Status::None);
                if (capacity < kRequired)
                {
                    const auto reject = [&]
                    {
                        const auto before = f.backend.GetReadbackIds().size();
                        const auto error = f.Reject();
                        const auto& demand = std::get<SceneDescriptorCapacityError>(error.cause);
                        Require(demand.required == kRequired && demand.capacity == capacity &&
                                    f.backend.GetReadbackIds().size() == before,
                                "Permanent descriptor shortage lost the Detailed bindings");
                    };
                    reject();
                    f.Submit(kStatistics, Status::Submitted);
                    reject();
                    f.Deliver({{2, kStatistics}});
                }
                else
                {
                    auto& device = f.backend.GetDevice();
                    const auto buffer = std::get<rhi::OwnedBuffer>(device.CreateBuffer(
                        {16, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead}));
                    for (auto status : {Status::Submitted, Status::BudgetFull})
                    {
                        {
                            const auto held =
                                device.CreateRawBufferSrv(buffer.GetHandle(), {0, 16});
                            Require(!std::holds_alternative<rhi::RhiError>(held),
                                    "Could not occupy the last descriptor");
                            const auto error = f.Reject(kDetailed, true);
                            Require(std::get<rhi::RhiError>(error.cause).kind ==
                                        rhi::RhiErrorKind::OutOfDescriptors,
                                    "Externally held descriptor did not cause retryable pressure");
                        }
                        f.Submit(kDetailed, status);
                    }
                    f.Deliver({{2}});
                }
                f.Close();
            }
        }

        void CheckDelayedCapacity(const SceneShaderArtifacts& shaders)
        {
            // Hold two completed publications until the first Poll. Expanding the
            // compact list must never turn missing observations into faster samples.
            constexpr uint32_t kSlotCount = 12;
            constexpr auto kHalf = kSlotCount / 2;
            constexpr auto kSmall = 2 * WorkBudget{kSlotCount, kHalf}.ConsumptionBytes();
            constexpr auto kLarge = 2 * WorkBudget{kSlotCount, kSlotCount}.ConsumptionBytes();
            static_assert(kSmall == 1824 && kLarge == 3168);
            struct Case
            {
                uint64_t bytes;
                uint32_t capacity;
                Status second;
            };
            for (const auto& [bytes, capacity, second] :
                 {Case{kSmall, kHalf, Status::Submitted},
                  Case{kSmall, kSlotCount, Status::BudgetFull},
                  Case{kLarge, kHalf, Status::Submitted},
                  Case{kLarge, kSlotCount, Status::Submitted},
                  Case{kLarge - 1, kSlotCount, Status::BudgetFull}})
            {
                Fixture fixture(shaders, {bytes, 2}, kSlotCount);
                const GeometryWorkRequest request{.inspection = GeometryWorkInspection::Detailed,
                                                  .capacity = capacity};
                const auto first = fixture.Submit(request, Status::Submitted).publication;
                auto& backend = fixture.backend;
                const auto dispatches = backend.GetDispatchAttempts();
                const auto maps = backend.GetMapAttempts();
                const auto next = fixture.Submit(request, second).publication;
                const auto groups = second == Status::Submitted ? 2u : 1u;
                const auto active = fixture.session->InspectGeometryWork(kView, request);
                Require(first.revision == next.revision &&
                            first.point.GetValue() < next.point.GetValue() &&
                            backend.GetDispatchAttempts() - dispatches ==
                                DetailedDispatches(capacity) &&
                            backend.GetMapAttempts() == maps &&
                            active.outstandingGroups == groups &&
                            active.outstandingBytes ==
                                groups * WorkBudget{kSlotCount, capacity}.ConsumptionBytes(),
                        "GPU completion changed uncollected Work or resident dispatches");
                if (groups == 2)
                {
                    fixture.Deliver({{1, request}, {2, request}});
                }
                else
                {
                    fixture.Deliver({{1, request}});
                }
                Require(backend.GetMapAttempts() - maps == groups * DetailedCopies(capacity) &&
                            fixture.session->Poll().geometryWork.empty() &&
                            !fixture.session->InspectGeometryWork(kView, request).outstandingBytes,
                        "wrong mapping count, repeated delivery or held storage");
                fixture.Submit(request, Status::Submitted);
                fixture.Deliver({{3, request}});
                fixture.Close();
                std::cout << "Delayed capacity=" << capacity << " budget=" << bytes
                          << " accepted=" << groups << "/2 bytes=" << active.outstandingBytes
                          << " afterPoll=1/1\n";
            }
        }

        void CheckObservationLimits(const SceneShaderArtifacts& shaders)
        {
            CheckUpgradePressure(shaders, kDefaultDescriptors, UpgradeCase::ObservationTooLarge);
            CheckUpgradePressure(shaders, kDefaultDescriptors, UpgradeCase::ObservationBusy);

            // Withdrawing an optional upgrade still subjects Statistics to its own limits.
            constexpr SceneViewRequest kOptional{
                .view = kView, .geometryWork = kDetailed, .allowStatisticsFallback = true};
            {
                Fixture f(shaders, {kStatisticsBytes - 1, 1});
                const auto submissions = f.backend.GetSubmitAttempts();
                const auto result = f.session->SubmitView(kOptional);
                const auto& error = std::get<SceneSessionError>(result);
                const auto& demand = std::get<GeometryWorkBudgetError>(error.cause);
                Require(demand.requiredBytes == kStatisticsBytes &&
                            f.backend.GetSubmitAttempts() == submissions &&
                            !f.session->GetState().sequence,
                        "Upgrade bypassed or obscured the Statistics budget");
                f.Close();
            }
            {
                Fixture f(shaders, {kDetailedBytes, 1});
                f.Submit(kStatistics, Status::Submitted);
                const auto bytes = f.backend.GetRecordedBufferCopyBytes();
                {
                    const auto result = f.session->SubmitView(kOptional);
                    const auto& frame = std::get<SceneViewReceipt>(result);
                    Require(frame.rejectedUpgrade == WorkAdmission::Busy &&
                                frame.geometryWorkStatus == Status::BudgetFull &&
                                frame.publication.sequence == 2 &&
                                frame.raster.draws == kCubeFaces &&
                                f.backend.GetRecordedBufferCopyBytes() == bytes,
                            "Full observation groups changed the redraw or recorded extra copies");
                    f.backend.Complete(frame.publication.point);
                }
                f.Deliver({{1, kStatistics}});
                f.Close();
            }

            for (const auto budget :
                 {GeometryWorkBudget{kDetailedBytes - 1, 2}, GeometryWorkBudget{kDetailedBytes, 0}})
            {
                Fixture f(shaders, budget);
                const auto failure = f.Reject();
                const auto& demand = std::get<GeometryWorkBudgetError>(failure.cause);
                Require(demand.requiredBytes == kDetailedBytes && demand.requiredGroups == 1 &&
                            demand.capacity.maxOutstandingBytes == budget.maxOutstandingBytes &&
                            demand.capacity.maxOutstandingGroups == budget.maxOutstandingGroups &&
                            f.backend.GetReadbackIds().empty(),
                        "Impossible single Detailed observation was treated as temporary");
                f.Close();
            }

            // One group remains, but only 48 bytes fit until Poll delivers both groups.
            Fixture bytes(shaders, {kDetailedBytes + kStatisticsBytes, 2});
            CheckLateTableVisibility(bytes.Submit(kDetailed, Status::Submitted), kMaps);
            bytes.Submit(kDetailed, Status::BudgetFull, Probe::Submitted);
            bytes.Submit(kStatistics, Status::Submitted, Probe::Submitted);
            bytes.Deliver({{1}, {3, kStatistics}}, {2, 3});
            bytes.Submit(kDetailed, Status::Submitted);
            bytes.Deliver({{4}});
            bytes.Close();

            // Two full groups would fit in bytes. Fill the independent probe budget first.
            Fixture groups(shaders, {2 * kDetailedBytes, 1});
            groups.Submit(std::nullopt, Status::None, Probe::Submitted);
            groups.Submit(std::nullopt, Status::None, Probe::Submitted);
            groups.Submit(kDetailed, Status::Submitted, Probe::BudgetFull);
            groups.Submit(kDetailed, Status::BudgetFull);
            groups.Deliver({{3}}, {1, 2});
            groups.Submit(kDetailed, Status::Submitted, Probe::Submitted);
            groups.Deliver({{5}}, {5});
            groups.Close();
        }
    }

    void CheckDetailedBudget(const SceneShaderArtifacts& shaders)
    {
        CheckResidentDispatches(shaders);
        CheckStorageRange(shaders);
        CheckDescriptors(shaders);
        CheckUpgradeErrors(shaders);
        CheckObservationLimits(shaders);
        CheckDelayedCapacity(shaders);
    }
}
