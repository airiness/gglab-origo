#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/WorkBudget.h>

#include "WorkEvidence.h"
#include "WorkReadbackIds.h"
#include "shaders/FixedWorkLayout.h"

#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>
#include <origo/render/SceneSession.h>
#include <origo/rhi/test/AllocationCounter.h>
#include <origo/rhi/test/TestDevice.h>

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

    std::vector<std::byte> Load(const std::filesystem::path& path)
    {
        auto loaded = core::ReadBinaryFile(path);
        const auto* error = std::get_if<core::BinaryFileError>(&loaded);
        Require(!error || *error != core::BinaryFileError::Read,
                "Could not read scene shader container");
        auto* bytes = std::get_if<std::vector<std::byte>>(&loaded);
        Require(bytes && !bytes->empty(), "Could not open scene shader container");
        return std::move(*bytes);
    }

    void CheckHandoff(const SceneShaderArtifacts& shaders, const std::filesystem::path& directory,
                      std::variant<test::FixedWorkMode, GeometryWorkInspection> mode,
                      test::CompactOptions options = {}, uint32_t instanceCapacity = 1)
    {
        rhi::test::TestDevice backend{rhi::BindlessDesc{64, 8}};
        auto scene = Take(RenderScene::Create({instanceCapacity, 1, 1, 1}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const std::array sections{GeometrySection{0, 1, material}};
        constexpr std::array<glm::vec3, 3> positions{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
        constexpr std::array<uint32_t, 3> indices{0, 1, 2};
        const auto geometry =
            Take(scene.CreateGeometry({3, 1, {}, {1, 1, 0}, sections}, {positions, indices}));
        const auto instance = Take(scene.CreateInstance({geometry, glm::mat4(1.0f)}));
        const auto* publicMode = std::get_if<GeometryWorkInspection>(&mode);
        const bool statistics = publicMode && *publicMode == GeometryWorkInspection::Statistics;
        const bool detailed = publicMode && *publicMode == GeometryWorkInspection::Detailed;
        const bool compact =
            publicMode || test::ComparesCompact(std::get<test::FixedWorkMode>(mode));
        options.consume = options.consume || detailed;
        const auto capacity = options.capacity.value_or(1);
        const test::WorkBudget budget{1, capacity, options.record ? instanceCapacity : 0u};
        const uint64_t recordBytes = test::kReservationBytes * budget.recordedInstances;
        const uint64_t checkBytes = options.consume ? test::kCheckBytes * capacity : 0;
        const uint64_t workBytes = statistics        ? test::kStatisticsBytes
                                   : options.consume ? budget.ConsumptionBytes()
                                   : compact         ? budget.ComparisonBytes()
                                                     : test::kItemBytes;
        auto session = Take(SceneSession::Create(backend.GetDevice(), scene, shaders, 1024,
                                                 {.maxOutstandingBytes = workBytes}));
        const std::array requests{SceneProbeRequest{instance, 0}};
        rhi::test::AllocationCounts counts;
        auto publication = [&]
        {
            rhi::test::AllocationCounter counter(backend, backend.GetLastSubmittedValue() + 1,
                                                 counts);
            return session->Publish(requests, true);
        }();

        std::cout << "Scene submission handoff allocations before enqueue: " << counts.beforeEnqueue
                  << ", after enqueue: " << counts.afterEnqueue << '\n';
        Require(counts.beforeEnqueue > 0 && counts.afterEnqueue == 0,
                "Scene submission must not allocate after successful enqueue");
        const auto first = Take(std::move(publication));
        Require(first.probeStatus == SceneProbeStatus::Submitted &&
                    first.point.GetValue() == backend.GetLastSubmittedValue() &&
                    std::holds_alternative<std::shared_ptr<const SceneGraphDiagnostics>>(
                        first.graphDiagnostics),
                "Scene submission must hand off the probe group and recorded submission");

        Require(session->Poll().probes.empty() && backend.GetMapAttempts() == 0,
                "An incomplete probe must not be mapped");
        SceneAbi::ProbeResult value{};
        value.valid = 1;
        value.revisionLow = static_cast<uint32_t>(first.revision);
        value.serialLow = static_cast<uint32_t>(first.sequence);
        value.instanceSlot = instance.GetSlot();
        value.instanceGeneration = instance.GetGeneration();
        value.geometrySlot = geometry.GetSlot();
        value.geometryGeneration = geometry.GetGeneration();
        value.materialSlot = material.GetSlot();
        value.materialGeneration = material.GetGeneration();
        value.flags = SceneAbi::kRasterEnabled;
        value.baseColor = {{1, 0, 0, 1}};
        value.transformedPoint = {{1, 2, 3, 1}};
        backend.SetNextReadbackBytes(core::Bytes(value));
        backend.Complete(first.point);
        const auto completed = session->Poll();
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
        for (const bool initialize : {true, false})
        {
            rhi::test::AllocationCounts viewCounts;
            const auto frame = Take(
                [&]
                {
                    rhi::test::AllocationCounter counter(
                        backend, backend.GetLastSubmittedValue() + 1, viewCounts);
                    return session->SubmitView(
                        {.view = {.extent = {16, 16}}, .includeGraphDiagnostics = true});
                }());
            std::cout << "Geometry uploads: " << frame.raster.geometryUploads
                      << ", allocations after enqueue: " << viewCounts.afterEnqueue << '\n';
            Require(viewCounts.beforeEnqueue > 0 && viewCounts.afterEnqueue == 0 &&
                        frame.raster.geometryUploads == (initialize ? 1u : 0u) &&
                        !frame.publication.uploadBytes &&
                        frame.publication.revision == first.revision,
                    "Geometry residency and reader handoff must not allocate after enqueue");
            backend.Complete(frame.publication.point);
        }
        std::optional<test::FixedWorkFixture> work;
        if (!publicMode)
        {
            work.emplace(backend.GetDevice(), directory);
        }
        rhi::test::AllocationCounts combined;
        const auto before = backend.GetReadbackIds().size();
        std::shared_ptr<const test::WorkEvidence> inspection;
        const auto observed =
            Take(
                [&]
                {
                    rhi::test::AllocationCounter counter(
                        backend, backend.GetLastSubmittedValue() + 1, combined);
                    if (publicMode)
                    {
                        return session->SubmitView(
                            {.view = {.extent = {16, 16}},
                             .probes = requests,
                             .includeGraphDiagnostics = true,
                             .geometryWork = GeometryWorkRequest{.inspection = *publicMode,
                                                                 .capacity = options.capacity}});
                    }
                    return work->Submit(*session, {{.extent = {16, 16}}, requests, true},
                                        std::get<test::FixedWorkMode>(mode), options, &inspection);
                }())
                .publication;
        Require(combined.beforeEnqueue && combined.afterEnqueue == 0,
                "A mixed observation allocated after successful enqueue");
        value.serialLow = static_cast<uint32_t>(observed.sequence);
        const SceneAbi::WorkItem item{instance.GetSlot(), 0, instance.GetGeneration(),
                                      geometry.GetGeneration()};
        const auto created = backend.GetReadbackIds().subspan(before);
        const test::WorkReadbackIds ids(created, requests.size(), compact, options, statistics);
        if (!statistics)
        {
            backend.SetReadbackBytes(ids.fixed, core::Bytes(item));
        }
        backend.SetReadbackBytes(ids.firstProbe, core::Bytes(value));
        if (compact)
        {
            if (capacity && !statistics)
            {
                backend.SetReadbackBytes(ids.list, core::Bytes(item));
            }
            backend.SetReadbackBytes(ids.counts, core::Bytes(SceneAbi::WorkCounts{1, 1, 1, 0}));
            backend.SetReadbackBytes(ids.bucket, core::Bytes(SceneAbi::WorkBucket{
                                                     1, capacity, 1 - capacity, 1 - capacity}));
            backend.SetReadbackBytes(
                ids.diagnostics, core::Bytes(SceneAbi::WorkDiagnostics{0, 0, value.serialLow, 0}));
            if (checkBytes)
            {
                const SceneAbi::WorkCheck check{.instanceGeneration = item.instanceGeneration,
                                                .geometryGeneration = item.geometryGeneration,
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
                records.front() = {SceneTestAbi::kWorkPassed, 0, 1, capacity};
                backend.SetReadbackBytes(ids.reservations, std::as_bytes(std::span{records}));
            }
        }
        backend.Complete(observed.point);
        const auto closing = session->Close();
        Require(!closing.canDestroy && !closing.settlement.pendingPoint &&
                    closing.settlement.geometryWorkPending && closing.settlement.probesPending,
                "Close consumed a completed observation");
        const auto failed = [&]
        {
            rhi::test::AllocationCounts delivery;
            rhi::test::AllocationCounter counter(backend, backend.GetLastSubmittedValue(),
                                                 delivery);
            // A larger slot count isolates evidence preparation from the one-item fixed/list arrays.
            counter.FailNextAllocationOfSize(statistics ? sizeof(GeometryWorkResult)
                                             : detailed && capacity
                                                 ? sizeof(GeometryWorkCheck) * capacity
                                             : checkBytes           ? checkBytes
                                             : instanceCapacity > 1 ? recordBytes
                                                                    : sizeof(GeometryWorkItem));
            return session->Poll();
        }();
        Require((!inspection || !inspection->IsReady()) && failed.probes.empty() &&
                    failed.geometryWork.empty() && failed.settlement.probesPending &&
                    failed.settlement.geometryWorkPending && failed.settlement.diagnostic &&
                    failed.settlement.diagnostic->kind == SceneSessionErrorKind::Retry &&
                    std::get<SceneError>(failed.settlement.diagnostic->cause).kind ==
                        SceneErrorKind::OutOfMemory &&
                    backend.GetMapAttempts() == 1,
                "Poll lost a group or mapped a probe before preparing work delivery");
        const auto retry = session->Poll();
        const auto& data = std::get<GeometryWorkData>(retry.geometryWork.at(0).value);
        const auto records =
            inspection ? inspection->Reservations(backend.GetDevice().GetGraphicsQueue(), observed)
                       : std::span<const test::WorkReservation>{};
        Require(retry.probes.size() == 1 && retry.geometryWork.size() == 1 &&
                    Take(retry.probes.front().value).geometry == geometry &&
                    data.fixed.has_value() == !statistics &&
                    (!data.fixed ||
                     *data.fixed == std::vector<GeometryWorkItem>{{instance.GetSlot(), 0,
                                                                   instance.GetGeneration(),
                                                                   geometry.GetGeneration()}}) &&
                    data.statistics.has_value() == compact &&
                    (!compact || data.statistics->requestedCount == 1) &&
                    bool(inspection) == (!publicMode && (options.record || options.consume)) &&
                    (!inspection || !options.consume ||
                     (inspection->Details().checks.size() == capacity &&
                      (!capacity ||
                       inspection->Details().checks.front().status == SceneAbi::kWorkSuccess))) &&
                    (!detailed ||
                     (data.checks && data.checks->size() == capacity &&
                      (!capacity || (data.checks->front().status == GeometryWorkStatus::Success &&
                                     data.checks->front().index2 == 2)))) &&
                    (!options.record || (records.size() == instanceCapacity &&
                                         records.front().writtenSections == capacity)) &&
                    data.list.has_value() == (compact && !statistics) &&
                    (!data.list ||
                     *data.list == (capacity ? *data.fixed : std::vector<GeometryWorkItem>{})) &&
                    retry.probes.front().publication.sequence == observed.sequence &&
                    retry.geometryWork.front().publication.sequence == observed.sequence &&
                    !retry.settlement.diagnostic && !retry.settlement.probesPending &&
                    !retry.settlement.geometryWorkPending,
                "Retry lost an observation after allocation failed");
        const auto again = session->Poll();
        Require(again.probes.empty() && again.geometryWork.empty() &&
                    backend.GetMapAttempts() == created.size() + 1,
                "Retry delivered an observation twice");
        std::cout << "Mixed handoff work bytes=" << workBytes << " detailed=" << detailed
                  << " record=" << options.record
                  << " allocations after enqueue: " << combined.afterEnqueue << '\n';
        Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                "The published scene must close without abandoning resources");
    }
}

int main(int argc, char** argv)
{
    Require(argc == 3, "Expected scene and test shader directories");
    const std::filesystem::path directory(argv[1]);
    const auto clear = Load(directory / "ClearSceneTable.orsc");
    const auto scatter = Load(directory / "ScatterSceneTable.orsc");
    const auto probe = Load(directory / "ProbeScene.orsc");
    const auto geometry = Load(directory / "Geometry.orsc");
    const auto composite = Load(directory / "Composite.orsc");
    const auto clearGeometry = Load(directory / "ClearGeometry.orsc");
    const auto reset = Load(directory / "ClearCompactWork.orsc");
    const auto append = Load(directory / "AppendWork.orsc");
    const auto finalize = Load(directory / "FinalizeWork.orsc");
    SceneShaderArtifacts programs{clear,         scatter, probe,  geometry, composite,
                                  clearGeometry, reset,   append, finalize};
    using origo::render::test::FixedWorkMode;
    for (auto mode : {FixedWorkMode::All, FixedWorkMode::Frustum, FixedWorkMode::CompareAll,
                      FixedWorkMode::CompareFrustum})
    {
        CheckHandoff(programs, argv[2], mode);
    }
    for (const auto capacity : {0u, 1u})
    {
        CheckHandoff(programs, argv[2], FixedWorkMode::CompareAll,
                     {.capacity = capacity, .record = true});
    }
    CheckHandoff(programs, argv[2], FixedWorkMode::CompareAll, {.capacity = 1, .record = true}, 3);
    CheckHandoff(programs, argv[2], GeometryWorkInspection::Statistics);
    CheckHandoff(programs, argv[2], FixedWorkMode::CompareAll, {.consume = true});
    const auto clearFixed = Load(directory / "ClearFixedWork.orsc");
    const auto buildFixed = Load(directory / "BuildFixedWork.orsc");
    const auto clearChecks = Load(directory / "ClearWorkChecks.orsc");
    const auto consume = Load(directory / "ConsumeWork.orsc");
    programs.clearFixedWork = clearFixed;
    programs.buildFixedWork = buildFixed;
    programs.clearWorkChecks = clearChecks;
    programs.consumeWork = consume;
    for (const auto capacity : {0u, 1u})
    {
        CheckHandoff(programs, argv[2], GeometryWorkInspection::Detailed, {.capacity = capacity});
    }
    return EXIT_SUCCESS;
}
