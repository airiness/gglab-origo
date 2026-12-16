#include "SceneObservationTests.h"

#include "WorkEvidence.h"
#include "SceneGpuEncoding.h"
#include "GeometryWork.h"
#include "SceneObservations.h"
#include "WorkBarrierTests.h"
#include "WorkReadbackIds.h"
#include "WorkReadbackScript.h"
#include "consumer/GeometryFixture.h"
#include "shaders/FixedWorkLayout.h"

#include <origo/core/Bytes.h>
#include <origo/render/test/WorkBudget.h>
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
        constexpr uint32_t kFaces = kCubeFaces;
        constexpr uint64_t kCubeBytes = kFaces * kItemBytes;
        constexpr uint64_t kComparisonBytes = WorkBudget{kFaces, kFaces}.ComparisonBytes();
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
            constexpr WorkStages kAppend{.compact = true};
            constexpr WorkStages kCompare{.fixed = true, .compact = true};
            constexpr WorkStages kConsume{.fixed = true, .compact = true, .consume = true};
            constexpr auto kDetails = GeometryWorkInspection::Detailed;
            const auto plan = [&](WorkStages stages, uint32_t capacity)
            {
                return PlanGeometryWork(scene, stages,
                                        {.inspection = stages.fixed
                                                           ? GeometryWorkInspection::Detailed
                                                           : GeometryWorkInspection::Statistics,
                                         .capacity = capacity},
                                        kLimits, kMaxBufferBytes);
            };
            GeometryWorkPrograms missing;
            missing.consumer.emplace();
            const auto rejected =
                std::get<GeometryWorkError>(missing.Plan({}, scene, kLimits, kMaxBufferBytes));
            missing.fixed.emplace();
            missing.compact.emplace();
            const auto incomplete =
                std::get<GeometryWorkError>(missing.Plan({}, scene, kLimits, kMaxBufferBytes));
            const auto mismatch = std::get<GeometryWorkError>(
                PlanGeometryWork(scene, kCompare, {.inspection = kDetails, .capacity = 1}, kLimits,
                                 kMaxBufferBytes, {.itemStrideBytes = kLoadBytes}));
            Require(rejected.field == "programs" && incomplete.field == "programs" &&
                        mismatch.resource == "itemData" && mismatch.field == "instrumentation",
                    "An incomplete work program set or incompatible inspection was accepted");
            const auto tables = Take(PlanSceneTables(scene, kLimits));
            const auto stats = Take(plan(kAppend, 683));
            const auto full = Take(plan(kConsume, 682));
            const auto error = std::get<GeometryWorkError>(plan(kConsume, 683));
            const auto metadata = Take(
                PlanGeometryWork(scene, kConsume, {.capacity = 682}, kLimits, kMaxBufferBytes));
            Require(metadata.checkBytes == full.checkBytes &&
                        metadata.fixedBytes == full.fixedBytes && !metadata.fixedCopyBytes &&
                        !metadata.listCopyBytes && !metadata.checkCopyBytes &&
                        metadata.observationBytes == stats.observationBytes,
                    "Readback selection changed the execution resources");
            Require(!stats.stages.fixed && stats.stages.compact && !stats.CopiesList() &&
                        !stats.listCopyBytes && full.stages.fixed && full.stages.compact &&
                        full.CopiesList() && full.listCopyBytes == 10'912,
                    "Execution and list delivery must follow the selected layout");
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
            const auto zero = Take(plan(kCompare, 0));
            const auto over = std::get<GeometryWorkError>(
                PlanGeometryWork({4097, 1, 1, 1}, kCompare, {.inspection = kDetails, .capacity = 0},
                                 kLimits, kMaxBufferBytes, {.instanceStrideBytes = 16}));
            const auto guard = std::get<GeometryWorkError>(PlanGeometryWork(
                {1, 1, 1, 4096}, kCompare, {.inspection = kDetails, .capacity = 4096}, kLimits,
                kMaxBufferBytes, {.listSuffixEntries = 1}));
            const auto protectedZero = Take(PlanGeometryWork(
                scene, kCompare, {.inspection = kDetails, .capacity = 0}, kLimits, kMaxBufferBytes,
                {.listSuffixEntries = 1, .instanceStrideBytes = 16}));
            Require(protectedZero.stages.compact && protectedZero.CopiesList() &&
                        protectedZero.listCopyBytes == 16 && !protectedZero.capacity &&
                        protectedZero.instanceDataBytes == 32 &&
                        protectedZero.observationBytes == 11024,
                    "Extra inspection ranges changed the logical list capacity");
            Require(zero.stages.compact && !zero.CopiesList() && !zero.listCopyBytes &&
                        zero.listBytes == 16 && zero.observationBytes == 10976 &&
                        over.resource == "instanceData" && over.actual == 65552 &&
                        guard.resource == "list" && guard.actual == 65552,
                    "Physical limits must include the dummy, guard and reservation array");
            auto limits = kLimits;
            limits.maxDispatchGroupsX = 1;
            const auto failure = [&](SceneDesc input, uint64_t bytes)
            {
                return std::get<GeometryWorkError>(PlanGeometryWork(
                    input, kCompare,
                    {.inspection = kDetails, .capacity = input.materialMapCapacity}, limits,
                    bytes));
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

        enum class EvidenceCase
        {
            Absent,
            Complete,
            Missing,
            WrongHandle,
            SwappedRecords,
            ShortDeclaration,
            ShortCopy
        };

        void CheckEvidenceIdentity(const WorkEvidence& inspection, const rhi::Queue& queue,
                                   const ScenePublishReceipt& receipt)
        {
            const auto reject = [&](const rhi::Queue& owner, const ScenePublishReceipt& other)
            {
                try
                {
                    static_cast<void>(inspection.Reservations(owner, other));
                }
                catch (const std::runtime_error&)
                {
                    return;
                }
                Require(false, "Another submission claimed the recorded dispatch");
            };
            for (auto field : {&ScenePublishReceipt::sceneId, &ScenePublishReceipt::revision,
                               &ScenePublishReceipt::sequence})
            {
                auto other = receipt;
                ++(other.*field);
                reject(queue, other);
            }

            // Either the claimed receipt or the saved evidence can be foreign to the caller.
            rhi::test::TestDevice backend;
            auto& foreign = backend.GetDevice().GetGraphicsQueue();
            auto other = receipt;
            other.point = Take(foreign.Submit(Take(foreign.Begin())));
            backend.Complete(other.point);
            Require(other.point.GetValue() == receipt.point.GetValue() && !queue.Owns(other.point),
                    "Expected equal values on distinct queues");
            reject(queue, other);
            reject(foreign, other);
            std::cout << "Append evidence rejected scene, revision, sequence and foreign queue "
                         "mismatches\n";
        }

        void CheckRoutedGroup(const GeometryWorkResult& result, bool compact, EvidenceCase trial,
                              const WorkEvidence* inspection, const rhi::Queue& queue,
                              size_t mapAttempts)
        {
            if (trial == EvidenceCase::Complete)
            {
                const auto records = inspection->Reservations(queue, result.publication);
                Require(std::get<GeometryWorkDetails>(result.value).statistics.observedSequence ==
                                result.publication.sequence &&
                            records.size() == 1 &&
                            records.front().decision == SceneTestAbi::kWorkEmpty &&
                            mapAttempts == 6,
                        "Shuffled evidence not delivered");
                CheckEvidenceIdentity(*inspection, queue, result.publication);
                return;
            }
            const auto& failure = std::get<GeometryWorkFailure>(result.value).error;
            Require(failure.kind == SceneSessionErrorKind::InvalidWork &&
                        (!inspection || !inspection->IsReady()),
                    "Partial observation escaped");
            if (trial == EvidenceCase::SwappedRecords)
            {
                Require(std::holds_alternative<rhi::RhiError>(failure.cause) && mapAttempts == 3,
                        "RHI accepted a foreign copy record");
                return;
            }
            const auto& error = std::get<GeometryWorkError>(failure.cause);
            const bool mapped = trial == EvidenceCase::ShortCopy;
            const bool shortRange = mapped || trial == EvidenceCase::ShortDeclaration;
            Require(error.resource == (inspection ? "instanceData"
                                       : compact  ? "diagnostics"
                                                  : "fixed") &&
                        error.field == (mapped ? "mappedBytes" : "readbackBytes") &&
                        error.actual == (shortRange ? 12u : 0u) && error.expected == 16 &&
                        mapAttempts == (mapped ? 6u : 0u),
                    "Incorrect error or mapping count for an incomplete group");
        }

        void CheckRouting(bool compact, EvidenceCase trial = EvidenceCase::Absent)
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
            const auto copy = [&](const detail::SceneReadback& target, uint64_t bytes = kItemBytes)
            {
                const auto handle = target.buffer.GetHandle();
                const auto record =
                    Take(commands.CopyBufferToReadback(source.GetHandle(), handle, {0, 0, bytes}));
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
            const bool record = trial != EvidenceCase::Absent;
            std::shared_ptr<WorkEvidence> inspection;
            if (compact)
            {
                reads.work.list = destination(12);
                reads.work.counts = destination(13);
                reads.work.bucket = destination(14);
                reads.work.diagnostics = destination(15);
                auto list = copy(*reads.work.list);
                const auto counts = copy(*reads.work.counts);
                const auto bucket = copy(*reads.work.bucket);
                const auto diagnostics = copy(*reads.work.diagnostics);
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
                    backend.SetReadbackBytes(backend.GetReadbackIds().back(),
                                             core::Bytes(SceneAbi::WorkDiagnostics{0, 0, 1, 0}));
                    inspection = std::make_shared<WorkEvidence>(CompactOptions{.record = true});
                    reads.work.inspection = inspection;
                    auto& output = reads.work.instanceData;
                    output = destination(16);
                    const auto bytes = trial == EvidenceCase::ShortCopy ? 12u : 16u;
                    auto evidence = copy(*output, bytes);
                    backend.SetReadbackBytes(backend.GetReadbackIds().back(),
                                             core::Bytes(SceneTestAbi::WorkReservation{
                                                             SceneTestAbi::kWorkEmpty, 0, 0, 0})
                                                 .first(bytes));
                    if (trial == EvidenceCase::ShortDeclaration)
                    {
                        output->sizeBytes = 12;
                    }
                    if (trial == EvidenceCase::WrongHandle)
                    {
                        evidence.buffer = list.buffer;
                    }
                    if (trial == EvidenceCase::SwappedRecords)
                    {
                        std::swap(evidence.record, list.record);
                    }
                    const std::array shuffled{list, diagnostics, counts, a, bucket, b, evidence};
                    const bool missing = trial == EvidenceCase::Missing;
                    Require(!reads.Route(std::span{shuffled}.first(shuffled.size() - missing)) &&
                                otherValid() && reads.work.diagnostics->record &&
                                output->record.has_value() ==
                                    (!missing && trial != EvidenceCase::WrongHandle),
                            "A reservation record was lost or attributed to the wrong target");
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

            const WorkBudget budget{1, 1, record ? 1u : 0u};
            detail::GeometryWorkObservations observations(
                {compact ? budget.ComparisonBytes() : kItemBytes});
            detail::GeometryWorkObservations::Reservation reservation;
            const auto plan = Take(detail::PlanGeometryWork(
                {1, 1, 1, 1}, {.fixed = true, .compact = compact},
                {.inspection = GeometryWorkInspection::Detailed, .capacity = 1}, kLimits,
                kItemBytes, {.instanceStrideBytes = record ? uint32_t{kReservationBytes} : 0u}));
            Require(!observations.Reserve(reservation, kView, plan) && reservation.IsGranted(),
                    "Could not reserve one work item");
            const ScenePublishReceipt receipt{1, 1, 1, point, {}, 0, SceneProbeStatus::Submitted};
            observations.Commit(reservation, receipt, glm::mat4(1), std::move(reads.work));
            backend.Complete(point);
            std::vector<GeometryWorkResult> results;
            observations.PrepareResults(point.GetValue(), results);
            Require(!observations.Deliver(device, results) && results.size() == 1 &&
                        !observations.HasPending() &&
                        results.front().publication.sequence == receipt.sequence,
                    "Work must settle once with the original identity");
            const auto& result = results.front();
            CheckRoutedGroup(result, compact, trial, inspection.get(), queue,
                             backend.GetMapAttempts());
            std::cout << "Readback routing: compact=" << compact << " evidence=" << int(trial)
                      << " maps=" << backend.GetMapAttempts()
                      << " success=" << std::holds_alternative<GeometryWorkDetails>(result.value)
                      << '\n';
            results.clear();
            observations.PrepareResults(point.GetValue(), results);
            detail::GeometryWorkObservations::Reservation retry;
            Require(results.empty() && !observations.Reserve(retry, kView, plan) &&
                        retry.IsGranted(),
                    "Delivery repeated or the group budget was not released");
            Require(std::holds_alternative<rhi::ReadbackBufferMapping>(
                        detail::MapSceneObservation(device, probe, kItemBytes)) &&
                        !backend.HasBackendViolations(),
                    "The independent copy did not retain its original record and owner");
        }

        void CheckStatisticsRouting(EvidenceCase trial, uint64_t sequence)
        {
            // Synthetic root and scripted bytes: exercise both halves of CPU encoding and delivery.
            const auto root = detail::EncodeSceneRoot({}, {}, 1, sequence);
            Require(root.serialLow == static_cast<uint32_t>(sequence) &&
                        root.serialHigh == sequence >> 32,
                    "Incorrect root serial");
            rhi::test::TestDevice backend;
            auto& device = backend.GetDevice();
            auto& queue = device.GetGraphicsQueue();
            const auto source = Take(
                device.CreateBuffer({16, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource}));
            auto commands = Take(queue.Begin());
            detail::SceneReadbacks reads;
            const auto copy = [&](auto& target, rg::ResourceIndex index, uint64_t bytes)
            {
                target.emplace(index, Take(device.CreateReadbackBuffer(16)), 16, std::nullopt);
                const auto handle = target->buffer.GetHandle();
                auto record =
                    Take(commands.CopyBufferToReadback(source.GetHandle(), handle, {0, 0, bytes}));
                Require(!commands.Barrier(handle,
                                          {rhi::PipelineStage::Copy, rhi::Access::CopyWrite},
                                          {rhi::PipelineStage::Host, rhi::Access::HostRead}),
                        "Host barrier failed");
                return rg::RecordedReadback{index, handle, record};
            };
            auto counts = copy(reads.work.counts, 7, 16);
            auto bucket = copy(reads.work.bucket, 9, trial == EvidenceCase::ShortCopy ? 12 : 16);
            auto diagnostics = copy(reads.work.diagnostics, 11, 16);
            const auto point = Take(queue.Submit(std::move(commands)));
            backend.SetReadbackBytes(
                backend.GetReadbackIds().back(),
                core::Bytes(SceneAbi::WorkDiagnostics{0, 0, root.serialLow, root.serialHigh}));
            if (trial == EvidenceCase::SwappedRecords)
            {
                std::swap(counts.record, bucket.record);
            }
            if (trial == EvidenceCase::WrongHandle)
            {
                bucket.buffer = counts.buffer;
            }
            if (trial == EvidenceCase::ShortDeclaration)
            {
                reads.work.bucket->sizeBytes = 12;
            }
            const std::array shuffled{diagnostics, counts, bucket};
            Require(!reads.Route(std::span{shuffled}.first(trial == EvidenceCase::Missing ? 2 : 3)),
                    "Unexpected unclaimed statistics record");
            detail::GeometryWorkObservations observations({kStatisticsBytes, 1});
            detail::GeometryWorkObservations::Reservation reservation;
            const auto plan = Take(detail::PlanGeometryWork({1, 1, 1, 1}, {.compact = true},
                                                            {.capacity = 1}, kLimits, 16));
            Require(!observations.Reserve(reservation, kView, plan) && reservation.IsGranted(),
                    "Missing statistics reservation");
            const ScenePublishReceipt receipt{1, 1, sequence, point, {}, 0, SceneProbeStatus::None};
            observations.Commit(reservation, receipt, glm::mat4(1), std::move(reads.work));
            backend.Complete(point);
            std::vector<GeometryWorkResult> results;
            observations.PrepareResults(point.GetValue(), results);
            Require(!observations.Deliver(device, results) && results.size() == 1 &&
                        !observations.HasPending() &&
                        results.front().publication.sequence == sequence &&
                        !backend.HasBackendViolations(),
                    "Statistics did not settle with the original identity");
            const auto& value = results.front().value;
            const auto attempts = backend.GetMapAttempts();
            if (trial == EvidenceCase::Complete)
            {
                Require(attempts == 3 &&
                            std::get<GeometryWorkStatistics>(value).observedSequence == sequence,
                        "Lost a sequence word");
            }
            else if (trial == EvidenceCase::SwappedRecords)
            {
                Require(attempts == 1 && std::holds_alternative<rhi::RhiError>(
                                             std::get<GeometryWorkFailure>(value).error.cause),
                        "Accepted exchanged equal-length credentials");
            }
            else
            {
                const auto error =
                    std::get<GeometryWorkError>(std::get<GeometryWorkFailure>(value).error.cause);
                const bool shortCopy = trial == EvidenceCase::ShortCopy;
                Require(error.resource == "bucket" &&
                            error.field == (shortCopy ? "mappedBytes" : "readbackBytes") &&
                            error.actual ==
                                (shortCopy || trial == EvidenceCase::ShortDeclaration ? 12u : 0u) &&
                            error.expected == 16 && attempts == (shortCopy ? 3u : 0u),
                        "Malformed statistics escaped");
            }
            std::cout << "Statistics routing trial=" << int(trial)
                      << " synthetic sequence=" << sequence << " low/high=" << root.serialLow << '/'
                      << root.serialHigh << " maps=" << attempts << '\n';
        }

        struct Fixture
        {
            Fixture(rhi::test::TestDevice& backend, const SceneShaderArtifacts& shaders,
                    const std::filesystem::path& directory, GeometryWorkBudget budget,
                    bool statistics = false)
                : backend(backend), work(backend.GetDevice(), directory), statistics(statistics)
            {
                const auto cube = Cube();
                const auto faces = Faces(material);
                geometry = Take(scene.CreateGeometry(
                    {kCubeVertices, kCubeTriangles, glm::vec3(-1), glm::vec3(1), faces},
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
                const auto before = backend.GetReadbackIds().size();
                ids.reset();
                const auto probesRequested = std::span(requests).first(count);
                auto result =
                    statistics
                        ? session->SubmitView(
                              {.view = kView,
                               .probes = probesRequested,
                               .includeGraphDiagnostics = true,
                               .geometryWork = GeometryWorkRequest{.capacity = options.capacity}})
                        : work.Submit(*session, {kView, probesRequested, true},
                                      compact ? FixedWorkMode::CompareAll : FixedWorkMode::All,
                                      options, &inspection);
                const auto* frame = std::get_if<SceneViewReceipt>(&result);
                if (compact && frame && frame->geometryWorkStatus == Status::Submitted)
                {
                    const auto capacity = options.capacity.value_or(kFaces);
                    const auto probes =
                        frame->publication.probeStatus == SceneProbeStatus::Submitted ? count : 0;
                    ids.emplace(backend.GetReadbackIds().subspan(before), probes, compact, options,
                                statistics);
                    backend.SetReadbackBytes(ids->counts,
                                             core::Bytes(SceneAbi::WorkCounts{1, 1, kFaces, 0}));
                    backend.SetReadbackBytes(ids->bucket, core::Bytes(SceneAbi::WorkBucket{
                                                              kFaces, capacity, kFaces - capacity,
                                                              capacity < kFaces ? 1u : 0u}));
                    backend.SetReadbackBytes(
                        ids->diagnostics,
                        core::Bytes(SceneAbi::WorkDiagnostics{
                            0, 0, static_cast<uint32_t>(frame->publication.sequence), 0}));
                    if (options.record)
                    {
                        backend.SetReadbackBytes(
                            ids->reservations,
                            core::Bytes(SceneTestAbi::WorkReservation{SceneTestAbi::kWorkPassed, 0,
                                                                      kFaces, capacity}));
                    }
                }
                return result;
            }

            void ScriptProbe(const ScenePublishReceipt& receipt, uint64_t resource)
            {
                const auto data = ProbeRecord(receipt, instance, geometry, material, true);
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
            bool statistics;
            std::optional<WorkReadbackIds> ids;
            std::shared_ptr<const WorkEvidence> inspection;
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
                Require(
                    ready.geometryWork.size() == 2 && ready.probes.size() == 1 &&
                        ready.geometryWork[0].publication.sequence == 1 &&
                        ready.geometryWork[1].publication.sequence == 2 &&
                        std::get<GeometryWorkDetails>(ready.geometryWork[0].value).list.size() ==
                            (compact ? kFaces : 0u) &&
                        std::get<GeometryWorkDetails>(ready.geometryWork[1].value).list.size() ==
                            (compact ? kFaces : 0u) &&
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
                                        const std::filesystem::path& directory, bool statistics)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory,
                      {statistics ? kStatisticsBytes : kComparisonBytes, 1}, statistics);
            const auto reject = [&](uint64_t WorkReadbackIds::* target, const auto& value,
                                    std::string_view field, uint64_t actual, uint64_t expected)
            {
                const auto receipt = Take(f.Submit(1, true)).publication;
                f.ScriptProbe(receipt, f.ids->firstProbe);
                backend.SetReadbackBytes(f.ids.value().*target, core::Bytes(value));
                backend.Complete(receipt.point);
                const auto result = f.session->Poll();
                const auto& group = result.geometryWork.at(0);
                const auto& rejection = std::get<GeometryWorkFailure>(group.value);
                Require(!rejection.evidence, "Unverified statistics escaped as evidence");
                const auto& failure = rejection.error;
                const auto& error = std::get<GeometryWorkError>(failure.cause);
                Require(!result.settlement.diagnostic &&
                            failure.kind == SceneSessionErrorKind::InvalidWork &&
                            group.publication.sequence == receipt.sequence &&
                            group.publication.sceneId == receipt.sceneId &&
                            group.publication.revision == receipt.revision &&
                            group.publication.point.GetValue() == receipt.point.GetValue() &&
                            backend.GetDevice().GetGraphicsQueue().Owns(group.publication.point) &&
                            group.view.extent == kView.extent &&
                            group.materialMapCapacity == kFaces && group.capacity == kFaces &&
                            group.request.frustumCulling == statistics && error.field == field &&
                            error.actual == actual && error.expected == expected &&
                            Take(result.probes.at(0).value).material == f.material &&
                            f.session->Poll().geometryWork.empty(),
                        "A malformed work observation changed its identity or damaged a probe");
                std::cout << "Expected work error " << error.resource << '.' << error.field
                          << " actual=" << error.actual << " expected=" << error.expected << '\n';
            };
            reject(&WorkReadbackIds::diagnostics, SceneAbi::WorkDiagnostics{0, 0, 1, 1}, "sequence",
                   0x100000001ull, 1);
            reject(&WorkReadbackIds::counts, SceneAbi::WorkCounts{1, 2, 6, 0}, "passedInstances", 2,
                   1);
            reject(&WorkReadbackIds::counts, SceneAbi::WorkCounts{1, 1, 7, 0}, "requestedCount", 7,
                   6);
            reject(&WorkReadbackIds::bucket, SceneAbi::WorkBucket{5, 5, 0, 0}, "requestedCount", 5,
                   6);
            reject(&WorkReadbackIds::bucket, SceneAbi::WorkBucket{6, 0xffffffffu, 0, 0},
                   "effectiveCount", 0xffffffffu, 6);
            reject(&WorkReadbackIds::bucket, SceneAbi::WorkBucket{6, 6, 1, 0}, "droppedCount", 1,
                   0);
            reject(&WorkReadbackIds::bucket, SceneAbi::WorkBucket{6, 6, 0, 1}, "overflow", 1, 0);
            reject(&WorkReadbackIds::diagnostics, SceneAbi::WorkDiagnostics{2, 0, 8, 0},
                   "numericFallbacks", 2, statistics ? 1u : 0u);
            reject(&WorkReadbackIds::diagnostics, SceneAbi::WorkDiagnostics{0, 1, 9, 0},
                   "invalidWorkItems", 1, 0);
            if (statistics)
            {
                reject(&WorkReadbackIds::counts, SceneAbi::WorkCounts{0, 0, 0, 1}, "invalidInputs",
                       1, 0);
            }
            f.Close();
        }

        const GeometryWorkResult& FindGroup(const ScenePollResult& poll,
                                            const ScenePublishReceipt& receipt)
        {
            const auto it = std::ranges::find_if(
                poll.geometryWork,
                [&](const auto& result)
                {
                    const auto& publication = result.publication;
                    return publication.sceneId == receipt.sceneId &&
                           publication.revision == receipt.revision &&
                           publication.sequence == receipt.sequence &&
                           publication.point.GetValue() == receipt.point.GetValue();
                });
            Require(it != poll.geometryWork.end(), "Lost a statistics group");
            return *it;
        }

        void CheckCullingObservations(const SceneShaderArtifacts& shaders,
                                      const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {2 * kStatisticsBytes, 2}, true);
            const auto check = [&](uint32_t passed, uint32_t fallbacks, uint32_t capacity)
            {
                const auto start = backend.GetReadbackIds().size();
                const auto first =
                    Take(f.session->SubmitView(
                             {.view = kView,
                              .probes = std::span{f.requests}.first(1),
                              .geometryWork = GeometryWorkRequest{.frustumCulling = false,
                                                                  .capacity = capacity}}))
                        .publication;
                const WorkReadbackIds ids(backend.GetReadbackIds().subspan(start), 1, true, {},
                                          true);
                f.ScriptProbe(first, ids.firstProbe);
                const auto requested = passed * kFaces;
                const auto effective = std::min(requested, capacity);
                backend.SetReadbackBytes(
                    ids.counts, core::Bytes(SceneAbi::WorkCounts{1, passed, requested, 0}));
                backend.SetReadbackBytes(
                    ids.bucket,
                    core::Bytes(SceneAbi::WorkBucket{requested, effective, requested - effective,
                                                     requested > effective ? 1u : 0u}));
                backend.SetReadbackBytes(
                    ids.diagnostics, core::Bytes(SceneAbi::WorkDiagnostics{
                                         fallbacks, 0, static_cast<uint32_t>(first.sequence), 0}));
                backend.Complete(first.point);

                // The next request enables culling. A fallback is legal for this group only.
                const auto second = Take(f.Submit(0, true)).publication;
                backend.SetReadbackBytes(f.ids->diagnostics,
                                         core::Bytes(SceneAbi::WorkDiagnostics{
                                             1, 0, static_cast<uint32_t>(second.sequence), 0}));
                backend.Complete(second.point);
                const auto poll = f.session->Poll();
                const auto& group = FindGroup(poll, first);
                const auto& next = FindGroup(poll, second);
                const auto& other = std::get<GeometryWorkStatistics>(next.value);
                const auto drained = f.session->Poll();
                Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                            poll.geometryWork.size() == 2 && poll.probes.size() == 1 &&
                            poll.probes.front().publication.sequence == first.sequence &&
                            Take(poll.probes.front().value).material == f.material &&
                            backend.GetDevice().GetGraphicsQueue().Owns(group.publication.point) &&
                            group.view.extent == kView.extent && !group.request.frustumCulling &&
                            group.request.capacity == capacity && group.capacity == capacity &&
                            group.materialMapCapacity == kFaces && next.request.frustumCulling &&
                            other.observedSequence == second.sequence &&
                            other.numericFallbacks == 1 && drained.geometryWork.empty() &&
                            drained.probes.empty(),
                        "Culling validation lost a receipt, probe or sibling group");
                const auto* failure = std::get_if<GeometryWorkFailure>(&group.value);
                std::cout << "Unculled statistics: passed=" << passed << " fallbacks=" << fallbacks
                          << " capacity=" << capacity << " rejected=" << bool(failure) << '\n';
                if (!passed || fallbacks)
                {
                    Require(failure && failure->error.kind == SceneSessionErrorKind::InvalidWork,
                            "Accepted culling or a numeric fallback with culling disabled");
                    const auto& error = std::get<GeometryWorkError>(failure->error.cause);
                    Require(error.resource == (passed ? "diagnostics" : "counts") &&
                                error.field == (passed ? "numericFallbacks" : "passedInstances") &&
                                error.actual == (passed ? fallbacks : 0u) &&
                                error.expected == (passed ? 0u : 1u),
                            "Wrong unculled statistics diagnostic");
                }
                else
                {
                    const auto& stats = std::get<GeometryWorkStatistics>(group.value);
                    Require(stats.observedSequence == first.sequence &&
                                stats.passedInstances == 1 && stats.requestedCount == kFaces &&
                                stats.effectiveCount == capacity &&
                                stats.droppedCount == kFaces - capacity && !stats.numericFallbacks,
                            "Valid unculled statistics were lost");
                }
            };
            check(1, 0, kFaces);
            check(1, 0, 0);
            check(0, 0, kFaces);
            check(1, 1, kFaces);
            check(1, 2, kFaces);
            f.Close();
        }

        void CheckRetainedList(const SceneShaderArtifacts& shaders,
                               const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {kComparisonBytes, 1});
            const auto list = f.work.CreateList(kFaces);
            const CompactOptions initialize{.retained = list};
            const CompactOptions preserve{.retained = list, .preserve = true};
            const auto reject = [&](const CompactOptions& options)
            {
                const auto attempts = backend.GetBeginAttempts();
                const auto sequence = f.session->GetState().sequence;
                try
                {
                    static_cast<void>(f.Submit(0, true, options));
                }
                catch (const std::runtime_error&)
                {
                    Require(attempts == backend.GetBeginAttempts() &&
                                sequence == f.session->GetState().sequence,
                            "Invalid list reuse reached recording");
                    return;
                }
                Require(false, "Invalid retained list accepted");
            };
            reject(preserve);
            const auto first = Take(f.Submit(0, true, initialize)).publication;
            reject(preserve);
            backend.Complete(first.point);
            Require(std::holds_alternative<GeometryWorkDetails>(
                        f.session->Poll().geometryWork.at(0).value),
                    "Retained list initialization failed");
            reject(initialize);
            reject({.capacity = kFaces - 1, .retained = list, .preserve = true});
            const auto next = Take(f.Submit(0, true, preserve)).publication;
            backend.Complete(next.point);
            Require(next.sequence == first.sequence + 1 &&
                        std::holds_alternative<GeometryWorkDetails>(
                            f.session->Poll().geometryWork.at(0).value),
                    "Completed list could not be reused");
            f.Close();
            std::cout
                << "Retained list rejected undefined, pending, reinitialized and resized storage\n";
        }

        void CheckGuardErrors(const SceneShaderArtifacts& shaders,
                              const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory,
                      {WorkBudget{kFaces, 0, 1, true}.ComparisonBytes(), 1});
            // Independent literal values catch coordinated changes to the shared shader constants.
            constexpr std::array words{0x13579bdfu, 0x2468ace0u, 0x76543210u, 0x11223344u};
            constexpr std::array fields{"guard.instanceSlot", "guard.sectionIndex",
                                        "guard.instanceGeneration", "guard.geometryGeneration"};
            for (size_t i = 0; i <= words.size(); ++i)
            {
                auto data = words;
                if (i < words.size())
                {
                    data[i] = 0;
                }
                const auto receipt =
                    Take(f.Submit(1, true, {.capacity = 0, .record = true, .guard = true}))
                        .publication;
                f.ScriptProbe(receipt, f.ids->firstProbe);
                backend.SetReadbackBytes(f.ids->list, core::Bytes(data));
                backend.Complete(receipt.point);
                const auto result = f.session->Poll();
                const auto& group = result.geometryWork.at(0);
                Require(group.publication.sequence == receipt.sequence &&
                            Take(result.probes.at(0).value).material == f.material &&
                            f.session->Poll().geometryWork.empty(),
                        "Guard damaged independent delivery");
                if (i == words.size())
                {
                    const auto& queue = backend.GetDevice().GetGraphicsQueue();
                    Require(std::get<GeometryWorkDetails>(group.value).list.empty() &&
                                f.inspection &&
                                f.inspection->Reservations(queue, receipt).size() == 1,
                            "Valid zero-capacity guard or evidence lost");
                    continue;
                }
                const auto error = std::get<GeometryWorkError>(
                    std::get<GeometryWorkFailure>(group.value).error.cause);
                Require(!f.inspection->IsReady() && error.resource == "list" &&
                            error.field == fields[i] && !error.actual && error.expected == words[i],
                        "Guard diagnostic did not report the changed word");
                std::cout << "Expected guard error: " << error.field << " actual=" << error.actual
                          << " expected=" << error.expected << '\n';
            }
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
                const auto evidence = f.inspection;
                const auto& queue = backend.GetDevice().GetGraphicsQueue();
                Require(bool(evidence) == record && (!evidence || !evidence->IsReady()),
                        "Premature zero-capacity evidence");
                Require(first.sequence == 1 && first.uploadBytes &&
                            backend.GetReadbackIds().size() == (record ? 5u : 4u),
                        "Corrected capacity must publish the original edits");
                backend.Complete(first.point);
                reject();
                const auto dispatches = backend.GetDispatchAttempts();
                {
                    const auto full = Take(f.Submit(0, true, zero));
                    Require(!f.inspection && full.geometryWorkStatus == Status::BudgetFull &&
                                backend.GetReadbackIds().size() == (record ? 5u : 4u) &&
                                backend.GetDispatchAttempts() == dispatches + 5 &&
                                full.raster.draws == kFaces,
                            "BudgetFull skipped zero-capacity computation");
                    backend.Complete(full.publication.point);
                }
                const auto polled = f.session->Poll();
                const auto& data = std::get<GeometryWorkDetails>(polled.geometryWork.at(0).value);
                const auto& compact = data.statistics;
                const auto records = evidence ? evidence->Reservations(queue, first)
                                              : std::span<const WorkReservation>{};
                Require(polled.geometryWork.size() == 1 && compact.observedSequence == 1 &&
                            data.list.empty() && compact.requestedCount == 6 &&
                            !compact.effectiveCount && compact.droppedCount == 6 &&
                            compact.overflow == 1 &&
                            (!record || (records.size() == 1 && !records.front().writtenSections)),
                        "Zero capacity was confused with an absent observation");
                const auto third = Take(f.Submit(1, true, zero)).publication;
                f.ScriptProbe(third, f.ids->firstProbe);
                backend.FailReadback(record ? f.ids->reservations : f.ids->diagnostics,
                                     rhi::RhiErrorKind::Backend);
                backend.Complete(third.point);
                const auto failed = f.session->Poll();
                Require((!f.inspection || !f.inspection->IsReady()) &&
                            std::holds_alternative<GeometryWorkFailure>(
                                failed.geometryWork.at(0).value) &&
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
                    const auto compact =
                        std::get<GeometryWorkDetails>(result.geometryWork.at(0).value).statistics;
                    const auto& queue = backend.GetDevice().GetGraphicsQueue();
                    Require(f.inspection != nullptr, "Missing reservation evidence");
                    const auto records = f.inspection->Reservations(queue, first);
                    Require(compact.effectiveCount == 2 && compact.droppedCount == 4 &&
                                compact.overflow && records.size() == 1 &&
                                records.front().writtenSections == 2,
                            "Valid truncation rejected");
                    for (const auto bucket :
                         {SceneAbi::WorkBucket{6, 3, 3, 1}, SceneAbi::WorkBucket{6, 2, 3, 1},
                          SceneAbi::WorkBucket{6, 2, 4, 0}, SceneAbi::WorkBucket{6, 2, 4, 2}})
                    {
                        const auto receipt = Take(f.Submit(0, true, options)).publication;
                        backend.SetReadbackBytes(f.ids->bucket, core::Bytes(bucket));
                        backend.Complete(receipt.point);
                        const auto bad = f.session->Poll();
                        const auto& group = bad.geometryWork.at(0);
                        const auto error = std::get<GeometryWorkError>(
                            std::get<GeometryWorkFailure>(group.value).error.cause);
                        Require(!f.inspection->IsReady() && error.resource == "bucket",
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
                                  const std::filesystem::path& directory, bool compact,
                                  bool statistics = false)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory,
                      {statistics ? kStatisticsBytes
                       : compact  ? kComparisonBytes
                                  : kCubeBytes},
                      statistics);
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
                            backend.GetReadbackIds().size() == (statistics ? 5u
                                                                : compact  ? 7u
                                                                           : 3u),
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
                                      const std::filesystem::path& directory, bool compact,
                                      bool statistics = false)
        {
            const auto extra = (statistics ? 0u : 2u) + (compact ? 8u : 0u);
            rhi::test::TestDevice backend(rhi::BindlessDesc{kDirectDescriptors + extra, 8});
            Fixture f(backend, shaders, directory,
                      {statistics ? kStatisticsBytes
                       : compact  ? kComparisonBytes
                                  : kCubeBytes},
                      statistics);
            const auto first = Take(f.Submit(0, compact)).publication;
            backend.Complete(first.point);
            // Reclaim the initial dispatch descriptors without polling away the ready group.
            Require(Take(backend.GetDevice().GetGraphicsQueue().Query(first.point)) ==
                        rhi::CompletionStatus::Completed,
                    "The initial descriptor set has not retired");
            // Reserved slot, four tables, one raw SRV and the selected generation views.
            const uint32_t redrawDescriptors = 1 + 4 + 1 + extra;
            auto& device = backend.GetDevice();
            const auto buffer = Take(
                device.CreateBuffer({16, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead}));
            std::vector<rhi::OwnedDescriptor<rhi::DescriptorKind::RawBufferSrv>> held;
            for (uint32_t i = 0; i < kDirectDescriptors + extra - redrawDescriptors + 1; ++i)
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
                            backend.GetReadbackIds().size() == (statistics ? 3u
                                                                : compact  ? 5u
                                                                           : 1u),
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
                              const std::filesystem::path& directory, bool compact,
                              bool statistics = false)
        {
            for (uint32_t queries : {0u, 1u, 2u})
            {
                const auto required = (statistics ? kDirectDescriptors : kWorkDescriptors) +
                                      queries + (compact ? 8 : 0);
                for (const auto capacity : {required - 1, required})
                {
                    rhi::test::TestDevice backend(rhi::BindlessDesc{capacity, 8});
                    Fixture f(backend, shaders, directory,
                              {statistics ? kStatisticsBytes
                               : compact  ? kComparisonBytes
                                          : kCubeBytes},
                              statistics);
                    if (capacity < required)
                    {
                        const auto failure =
                            std::get<SceneSessionError>(f.Submit(queries, compact));
                        const auto demand = std::get<SceneDescriptorCapacityError>(failure.cause);
                        Require(failure.kind == SceneSessionErrorKind::InvalidWork &&
                                    demand.required == required && demand.capacity == capacity &&
                                    !f.backend.GetBeginAttempts() &&
                                    !f.session->GetState().sequence,
                                "Every work pass needs its own bindings before recording");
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
                             rhi::RhiErrorKind kind, bool compact, bool statistics = false)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            {
                Fixture f(backend, shaders, directory,
                          {2 * (statistics ? kStatisticsBytes
                                : compact  ? kComparisonBytes
                                           : kCubeBytes)},
                          statistics);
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
                                std::holds_alternative<GeometryWorkFailure>(
                                    result.geometryWork[0].value) == failWork &&
                                std::holds_alternative<SceneSessionError>(result.probes[0].value) !=
                                    failWork &&
                                f.session->GetState().sequence == receipt.sequence,
                            "One failed map damaged the other destination or publication");
                    const auto again = f.session->Poll();
                    Require(again.probes.empty() && again.geometryWork.empty() &&
                                f.backend.GetMapAttempts() ==
                                    (compact && !failWork ? (statistics ? 4u : 6u) : 2u),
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

        void CheckStatisticsBudget(const SceneShaderArtifacts& shaders,
                                   const std::filesystem::path& directory)
        {
            for (const auto budget : {GeometryWorkBudget{kStatisticsBytes - 1, 2},
                                      GeometryWorkBudget{kStatisticsBytes, 0},
                                      GeometryWorkBudget{2 * kStatisticsBytes, 1},
                                      GeometryWorkBudget{kStatisticsBytes, 2},
                                      GeometryWorkBudget{2 * kStatisticsBytes, 2}})
            {
                rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
                Fixture f(backend, shaders, directory, budget, true);
                const auto reject = [&]
                {
                    const auto begins = backend.GetBeginAttempts();
                    const auto ids = backend.GetReadbackIds().size();
                    const auto sequence = f.session->GetState().sequence;
                    for (const auto request :
                         {GeometryWorkRequest{.capacity = 7},
                          GeometryWorkRequest{.inspection =
                                                  static_cast<GeometryWorkInspection>(42)}})
                    {
                        const auto error = std::get<SceneSessionError>(
                            f.session->SubmitView({.view = kView, .geometryWork = request}));
                        const auto& cause = std::get<GeometryWorkError>(error.cause);
                        Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                                    (request.capacity
                                         ? cause.resource == "list" && cause.field == "capacity" &&
                                               cause.actual == 7 && cause.expected == 6
                                         : cause.field == "inspection" && cause.actual == 42) &&
                                    backend.GetBeginAttempts() == begins &&
                                    backend.GetReadbackIds().size() == ids &&
                                    f.session->GetState().sequence == sequence,
                                "Invalid request hidden by budget");
                    }
                };
                reject();
                const auto groups = std::min<size_t>(budget.maxOutstandingGroups,
                                                     budget.maxOutstandingBytes / kStatisticsBytes);
                if (!groups)
                {
                    const auto error = std::get<SceneSessionError>(f.Submit(0, true));
                    const auto& demand = std::get<GeometryWorkBudgetError>(error.cause);
                    Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                                demand.requiredBytes == 48 && demand.requiredGroups == 1 &&
                                demand.capacity.maxOutstandingBytes == budget.maxOutstandingBytes &&
                                demand.capacity.maxOutstandingGroups ==
                                    budget.maxOutstandingGroups &&
                                !backend.GetBeginAttempts() && backend.GetReadbackIds().empty(),
                            "Wrong permanent statistics demand");
                    const auto plain = Take(f.session->SubmitView({.view = kView})).publication;
                    Require(plain.sequence == 1 && plain.uploadBytes &&
                                backend.GetReadbackIds().empty() &&
                                plain.graphDiagnostics.index() == 0,
                            "Plain view lost accepted edits or requested observations");
                    backend.Complete(plain.point);
                    f.Close();
                    continue;
                }
                for (size_t i = 0; i < groups; ++i)
                {
                    const auto frame = Take(f.Submit(0, true));
                    Require(frame.geometryWorkStatus == Status::Submitted &&
                                frame.publication.sequence == i + 1,
                            "Missing statistics group");
                    CheckStatisticsGraph(frame, 1, kFaces, kFaces);
                    backend.Complete(frame.publication.point);
                }
                reject();
                const auto dispatches = backend.GetDispatchAttempts();
                const auto full = [&]
                {
                    const auto frame = Take(f.Submit(1, true, {.capacity = 0}));
                    Require(frame.geometryWorkStatus == Status::BudgetFull &&
                                frame.publication.probeStatus == SceneProbeStatus::Submitted &&
                                frame.raster.draws == 6 &&
                                backend.GetReadbackIds().size() == groups * 3 + 1 &&
                                backend.GetDispatchAttempts() == dispatches + 4,
                            "BudgetFull suppressed statistics computation or probe");
                    CheckStatisticsGraph(frame, 1, kFaces, 0);
                    return frame.publication;
                }();
                f.ScriptProbe(full, backend.GetReadbackIds().back());
                backend.Complete(full.point);
                const auto ready = f.session->Poll();
                Require(ready.geometryWork.size() == groups && ready.probes.size() == 1 &&
                            Take(ready.probes.front().value).material == f.material &&
                            ready.probes.front().publication.sequence == full.sequence &&
                            !ready.settlement.geometryWorkPending,
                        "BudgetFull affected another group");
                for (const auto& group : ready.geometryWork)
                {
                    const auto& data = std::get<GeometryWorkStatistics>(group.value);
                    Require(data.observedSequence == group.publication.sequence &&
                                group.publication.sequence < full.sequence,
                            "Invalid statistics group");
                }
                const auto next = Take(f.Submit(0, true)).publication;
                backend.Complete(next.point);
                const auto retry = f.session->Poll();
                Require(next.sequence == full.sequence + 1 && retry.geometryWork.size() == 1 &&
                            std::get<GeometryWorkStatistics>(retry.geometryWork.front().value)
                                    .observedSequence == next.sequence &&
                            f.session->Poll().geometryWork.empty(),
                        "Budget recovery lost a group");
                f.Close();
                std::cout << "Statistics budget " << budget.maxOutstandingBytes << '/'
                          << budget.maxOutstandingGroups << " groups=" << groups
                          << " full=" << full.sequence << " next=" << next.sequence << '\n';
            }
        }

        void CheckStatisticsBarriers(const SceneShaderArtifacts& shaders,
                                     const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {kStatisticsBytes, 1}, true);
            auto frame = Take(f.Submit(0, true));
            const auto receipt = frame.publication;
            CheckStatisticsMutations(std::move(frame), kFaces);
            backend.Complete(receipt.point);
            const auto poll = f.session->Poll();
            Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                        poll.geometryWork.size() == 1 &&
                        std::get<GeometryWorkStatistics>(FindGroup(poll, receipt).value)
                                .observedSequence == receipt.sequence,
                    "Barrier mutations affected the original statistics group");
            f.Close();
            std::cout << "Statistics barrier fixture settled its original observation\n";
        }

        void CheckConsumptionBarriers(const SceneShaderArtifacts& shaders,
                                      const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            // One extra check is the write sentinel. The load trace is a separate 16 B per slot.
            Fixture f(backend, shaders, directory, {WorkBudget{kFaces, kFaces}.TracedBytes(), 1});
            auto frame =
                f.work.SubmitFrame(*f.session, kView, 1, kFaces, kFaces, FixedWorkMode::CompareAll,
                                   {}, {.consume = true, .traceLoads = true});
            // SubmitFrame checked the unmodified recording. Settle it without treating the
            // scripted backend's readback contents as evidence of shader execution.
            backend.Complete(frame.publication.point);
            const auto poll = f.session->Poll();
            Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                        poll.geometryWork.size() == 1 &&
                        poll.geometryWork.front().publication.sequence ==
                            frame.publication.sequence,
                    "Controlled consumption recording did not settle");
            f.Close();

            CheckConsumptionMutations(std::move(frame));
        }

        void CheckConsumptionMapping(const SceneShaderArtifacts& shaders,
                                     const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory,
                      {WorkBudget{kFaces, kFaces, 1}.TracedBytes(), 1});
            // Fail each mapping after the compact metadata has already been read. No partial
            // inspection may escape, and the next submission must own fresh evidence.
            using Target = uint64_t WorkReadbackIds::*;
            for (auto member :
                 std::array<Target, 4>{&WorkReadbackIds::checks, &WorkReadbackIds::loads,
                                       &WorkReadbackIds::reservations, nullptr})
            {
                const auto receipt =
                    Take(f.Submit(0, true, {.record = true, .consume = true, .traceLoads = true}))
                        .publication;
                const auto& ids = f.ids.value();
                const CubeWorkScript<kFaces> script(receipt, f.instance, f.geometry, f.material,
                                                    true);
                backend.SetReadbackBytes(ids.list, core::Bytes(script.items));
                backend.SetReadbackBytes(ids.fixed, core::Bytes(script.items));
                std::array<SceneAbi::WorkCheck, kFaces + 1> checks{};
                std::ranges::copy(script.checks, checks.begin());
                checks.back().status = SceneTestAbi::kGuardSlot;
                backend.SetReadbackBytes(ids.checks, std::as_bytes(std::span{checks}));
                const auto failed = member ? ids.*member : 0;
                if (failed)
                {
                    backend.FailReadback(failed, rhi::RhiErrorKind::Backend);
                }
                backend.Complete(receipt.point);
                const auto result = f.session->Poll();
                const auto& group = FindGroup(result, receipt);
                Require(!result.settlement.diagnostic && result.geometryWork.size() == 1 &&
                            std::holds_alternative<GeometryWorkFailure>(group.value) ==
                                bool(failed) &&
                            f.inspection && f.inspection->IsReady() == !failed &&
                            f.session->Poll().geometryWork.empty(),
                        "A partial consumption group escaped mapping or was delivered twice");
                if (!failed)
                {
                    Require(
                        f.inspection->Reservations(backend.GetDevice().GetGraphicsQueue(), receipt)
                                    .size() == 1 &&
                            f.inspection->Details().checks.size() == checks.size() &&
                            f.inspection->Details().itemData.size() == kLoadBytes * kFaces,
                        "A failed map contaminated the next observation");
                }
            }
            f.Close();
        }

        void CheckStatisticsIsolation(const SceneShaderArtifacts& shaders,
                                      const std::filesystem::path& directory)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            Fixture f(backend, shaders, directory, {2 * kStatisticsBytes, 2}, true);
            const auto first = Take(f.Submit(0, true)).publication;
            backend.FailReadback(f.ids->bucket, rhi::RhiErrorKind::Backend);
            backend.Complete(first.point);
            const auto second =
                Take(f.session->SubmitView(
                         {.view = kView, .geometryWork = GeometryWorkRequest{.capacity = 0}}))
                    .publication;
            Require(std::holds_alternative<std::monostate>(second.graphDiagnostics) &&
                        backend.GetReadbackIds().size() == 6,
                    "Statistics forced a graph snapshot or copied extra data");
            const auto ids = backend.GetReadbackIds().last(3);
            backend.SetReadbackBytes(ids[0], core::Bytes(SceneAbi::WorkCounts{1, 1, kFaces, 0}));
            backend.SetReadbackBytes(ids[1],
                                     core::Bytes(SceneAbi::WorkBucket{kFaces, 0, kFaces, 1}));
            backend.SetReadbackBytes(ids[2], core::Bytes(SceneAbi::WorkDiagnostics{0, 0, 2, 0}));
            backend.Complete(second.point);
            const auto poll = f.session->Poll();
            Require(poll.geometryWork.size() == 2 && !poll.settlement.geometryWorkPending &&
                        !poll.settlement.diagnostic && backend.GetMapAttempts() == 6,
                    "A map failure prevented another group from settling");
            const auto& failure = std::get<GeometryWorkFailure>(FindGroup(poll, first).value).error;
            const auto& data = std::get<GeometryWorkStatistics>(FindGroup(poll, second).value);
            Require(std::get<rhi::RhiError>(failure.cause).kind == rhi::RhiErrorKind::Backend &&
                        data.observedSequence == second.sequence && data.droppedCount == kFaces &&
                        f.session->Poll().geometryWork.empty(),
                    "A failed bucket map damaged the other statistics group");
            f.Close();
            std::cout << "Statistics isolation settled the failed bucket and zero-capacity group\n";
        }

        void CheckStatisticsPrograms(const SceneShaderArtifacts& shaders)
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8});
            auto scene = Take(RenderScene::Create({2, 1, 1, 683}));
            for (unsigned mask = 0; mask < 8; ++mask)
            {
                auto programs = shaders;
                if (!(mask & 1))
                {
                    programs.work->clear = {};
                }
                if (!(mask & 2))
                {
                    programs.work->append = {};
                }
                if (!(mask & 4))
                {
                    programs.work->finalize = {};
                }
                if (!mask)
                {
                    programs.work.reset();
                }
                auto created = SceneSession::Create(backend.GetDevice(), scene, programs,
                                                    kStorageBytes, {kStatisticsBytes, 1});
                if (mask && mask != 7)
                {
                    Require(
                        std::get<SceneError>(std::get<SceneSessionError>(created).cause).field ==
                            "geometryWorkShaders",
                        "Incomplete pipeline set accepted");
                    continue;
                }
                auto session = Take(std::move(created));
                auto result = session->SubmitView({.view = kView,
                                                   .includeGraphDiagnostics = true,
                                                   .geometryWork = GeometryWorkRequest{}});
                if (!mask)
                {
                    Require(std::get<SceneError>(std::get<SceneSessionError>(result).cause).field ==
                                    "geometryWorkShaders" &&
                                !backend.GetBeginAttempts() && session->Close().canDestroy,
                            "Missing work programs accepted");
                    continue;
                }
                {
                    const auto frame = Take(std::move(result));
                    CheckStatisticsGraph(frame, 2, 683, 683);
                    Require(backend.GetReadbackIds().size() == 3,
                            "Statistics copied more than counters");
                    backend.SetReadbackBytes(backend.GetReadbackIds().back(),
                                             core::Bytes(SceneAbi::WorkDiagnostics{0, 0, 1, 0}));
                    backend.Complete(frame.publication.point);
                }
                const auto ready = session->Poll();
                Require(ready.geometryWork.size() == 1 &&
                            std::holds_alternative<GeometryWorkStatistics>(
                                ready.geometryWork.front().value) &&
                            backend.GetMapAttempts() == 3 && session->Close().canDestroy,
                        "Large list statistics delivery failed");
            }
            auto wrong = shaders;
            std::swap(wrong.work->append, wrong.work->clear);
            auto other = Take(RenderScene::Create({1, 1, 1, 1}));
            const auto rejected =
                SceneSession::Create(backend.GetDevice(), other, wrong, kStorageBytes);
            Require(std::get<SceneSessionError>(rejected).kind ==
                        SceneSessionErrorKind::InvalidWork,
                    "Wrong work program identity accepted");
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
        CheckStatisticsPrograms(shaders);
        CheckStatisticsBudget(shaders, testShaders);
        CheckStatisticsBarriers(shaders, testShaders);
        CheckConsumptionBarriers(shaders, testShaders);
        CheckConsumptionMapping(shaders, testShaders);
        CheckStatisticsIsolation(shaders, testShaders);
        CheckCullingObservations(shaders, testShaders);
        CheckStatisticsRouting(EvidenceCase::Complete, 0xffffffffull);
        for (auto trial : {EvidenceCase::Complete, EvidenceCase::Missing, EvidenceCase::WrongHandle,
                           EvidenceCase::SwappedRecords, EvidenceCase::ShortDeclaration,
                           EvidenceCase::ShortCopy})
        {
            CheckRouting(true, trial);
            CheckStatisticsRouting(trial, 0x100000000ull);
        }
        CheckRetainedList(shaders, testShaders);
        CheckGuardErrors(shaders, testShaders);
        CheckTruncatedObservations(shaders, testShaders);
        CheckObservationValidation(shaders, testShaders, false);
        CheckObservationValidation(shaders, testShaders, true);
        CheckFullProbeBudget(shaders, testShaders, true, true);
        CheckFullWorkDescriptors(shaders, testShaders, true, true);
        CheckDescriptors(shaders, testShaders, true, true);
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
                    if (compact)
                    {
                        CheckMapFailure(shaders, testShaders, failWork, kind, true, true);
                    }
                }
            }
            std::cout << "Settled work: compact=" << compact
                      << " descriptors=" << (compact ? 29 : 21)
                      << " plus probes; routing/budget/map faults passed\n";
        }
    }
}
