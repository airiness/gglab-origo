#include "DetailedWorkTests.h"

#include "ConsumptionReference.h"
#include "WorkGraphChecks.h"
#include "consumer/GeometryFixture.h"
#include "consumer/SceneTestSupport.h"

#include <origo/render/test/WorkBudget.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <format>
#include <iostream>
#include <utility>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        constexpr SceneDesc kScene{4, 2, 3, 25};
        constexpr uint32_t kMaps = kScene.materialMapCapacity;
        constexpr auto kTimeoutNs = std::chrono::nanoseconds(std::chrono::seconds(5)).count();

        struct Frame
        {
            SceneViewDesc view;
            GeometryWorkRequest request;
            ScenePublishReceipt receipt;
        };

        Frame
        Submit(SceneSession& session, float cameraX, bool cull,
               std::optional<uint32_t> capacity = {},
               GeometryWorkObservationStatus expected = GeometryWorkObservationStatus::Submitted)
        {
            SceneViewDesc view{.extent = {32, 32}};
            view.worldToView[3].x = -cameraX;
            const GeometryWorkRequest request{.inspection = GeometryWorkInspection::Detailed,
                                              .frustumCulling = cull,
                                              .capacity = capacity};
            auto submitted = session.SubmitView(
                {.view = view, .includeGraphDiagnostics = true, .geometryWork = request});
            auto& frame = std::get<SceneViewReceipt>(submitted);
            Require(frame.geometryWorkStatus == expected &&
                        !frame.publication.observationDiagnostic &&
                        frame.raster.draws == kScene.instanceCapacity * kCubeFaces,
                    "Detailed work changed the direct draws or missed the observation");
            CheckDetailedGraph(frame, kScene.instanceCapacity, kMaps, capacity.value_or(kMaps));
            if (expected == GeometryWorkObservationStatus::BudgetFull)
            {
                Require(!frame.publication.uploadBytes && !frame.raster.geometryUploadBytes,
                        "BudgetFull comparison must reuse resident inputs");
            }
            return {view, request, std::move(frame.publication)};
        }

        bool Unwritten(const GeometryWorkCheck& check)
        {
            using Bits = std::array<uint32_t, 4>;
            return check.status == GeometryWorkStatus::Unwritten && !check.instanceSlot &&
                   !check.instanceGeneration && !check.sectionIndex && !check.mapSlot &&
                   !check.geometrySlot && !check.geometryGeneration && !check.materialSlot &&
                   !check.materialGeneration && !check.firstTriangle && !check.triangleCount &&
                   !check.index0 && !check.index1 && !check.index2 &&
                   std::bit_cast<Bits>(check.localPosition) == Bits{} &&
                   std::bit_cast<Bits>(check.worldPosition) == Bits{};
        }

        void CheckIdentity(const rhi::Queue& queue, const Frame& frame,
                           const GeometryWorkResult& result)
        {
            const auto& receipt = frame.receipt;
            const auto& view = frame.view;
            const auto capacity = frame.request.capacity.value_or(kMaps);
            const auto projection = math::PerspectiveReverseZInfinite(view.verticalFovRadians, 1.0f,
                                                                      view.nearPlaneMeters);
            Require(receipt.sceneId == result.publication.sceneId &&
                        receipt.revision == result.publication.revision &&
                        receipt.sequence == result.publication.sequence &&
                        queue.Owns(receipt.point) && queue.Owns(result.publication.point) &&
                        receipt.point.GetValue() == result.publication.point.GetValue() &&
                        result.request.inspection == GeometryWorkInspection::Detailed &&
                        result.request.capacity == frame.request.capacity &&
                        result.request.frustumCulling == frame.request.frustumCulling &&
                        result.materialMapCapacity == kMaps && result.capacity == capacity &&
                        result.view.extent == view.extent &&
                        result.view.worldToView == view.worldToView &&
                        result.view.verticalFovRadians == view.verticalFovRadians &&
                        result.view.nearPlaneMeters == view.nearPlaneMeters &&
                        result.worldToClip == projection * view.worldToView,
                    "Detailed delivery lost the submitted identity, request or camera");
        }

        ObservedWork CheckResult(const rhi::Queue& queue, const Frame& frame,
                                 const FrustumInputs& frozen, const ConsumptionInputs& geometry,
                                 GeometryWorkResult& result)
        {
            CheckIdentity(queue, frame, result);
            const auto capacity = result.capacity;
            auto* data = std::get_if<GeometryWorkDetails>(&result.value);
            Require(data && data->fixed.size() == kMaps && data->list.size() == capacity &&
                        data->checks.size() == capacity,
                    "Incomplete Detailed observation");
            ObservedWork work{std::move(result.publication), result.view, result.worldToClip,
                              std::move(data->fixed),
                              ObservedWork::Compact{data->statistics, std::move(data->list)}};
            if (frame.request.frustumCulling)
            {
                const auto report = CheckFrustumResult(frozen, work);
                Require(!report.uncertain && report.retained.size() == 2,
                        "Expected exactly two cubes per camera");
            }
            else
            {
                CheckAllResult(frozen, work);
            }

            work.checks = std::move(data->checks);
            CheckConsumption(geometry, work);
            const auto tail = std::span{work.checks}.subspan(work.compact->effectiveCount);
            Require(std::ranges::all_of(tail, Unwritten), "Nonzero Detailed consumption tail");
            std::cout << std::format(
                "Detailed sequence={} cameraX={} cull={} M/C={}/{} checks={} bytes={}\n",
                frame.receipt.sequence, -frame.view.worldToView[3].x, frame.request.frustumCulling,
                kMaps, capacity, work.checks.size(),
                WorkBudget{kMaps, capacity}.ConsumptionBytes());
            return work;
        }

        std::array<ObservedWork, 2> Collect(SceneSession& session, rhi::Queue& queue,
                                            const std::array<Frame, 2>& frames,
                                            const FrustumInputs& frozen,
                                            const ConsumptionInputs& geometry,
                                            const ScenePublishReceipt* through = nullptr)
        {
            const auto& first = frames[0].receipt;
            const auto& last = frames[1].receipt;
            Require(first.revision == last.revision && first.sequence < last.sequence &&
                        first.point.GetValue() < last.point.GetValue(),
                    "Expected two distinct publications of one revision");
            const auto& point = through ? through->point : last.point;
            Require(std::get<rhi::CompletionStatus>(queue.Wait(point, kTimeoutNs)) ==
                        rhi::CompletionStatus::Completed,
                    "Timed out waiting for Detailed work");
            auto poll = session.Poll();
            Require(poll.geometryWork.size() == frames.size() && poll.probes.empty() &&
                        !poll.settlement.diagnostic && !poll.settlement.geometryWorkPending,
                    "Expected both Detailed observations in one Poll");
            return {CheckResult(queue, frames[0], frozen, geometry, poll.geometryWork[0]),
                    CheckResult(queue, frames[1], frozen, geometry, poll.geometryWork[1])};
        }

        void CheckReadbackControl(SceneSession& session, rhi::Device& device,
                                  const std::filesystem::path& testShaders,
                                  const FrustumInputs& frozen, const ConsumptionInputs& geometry)
        {
            // Both groups remain charged after GPU completion until the first Poll. Submit
            // the same truncated view again with neither an upload nor an observation slot.
            constexpr uint32_t kCapacity = 7;
            const std::array limited{Submit(session, 12, false, 0),
                                     Submit(session, -12, false, kCapacity)};
            const auto& on = limited.back();
            auto& queue = device.GetGraphicsQueue();
            Require(std::get<rhi::CompletionStatus>(queue.Wait(on.receipt.point, kTimeoutNs)) ==
                        rhi::CompletionStatus::Completed,
                    "Timed out waiting for readback control");
            const auto off =
                Submit(session, -12, false, kCapacity, GeometryWorkObservationStatus::BudgetFull);
            const auto sameInput = [&](const ScenePublishReceipt& next)
            {
                return next.sceneId == on.receipt.sceneId && next.revision == on.receipt.revision &&
                       !next.uploadBytes && next.point.GetValue() > on.receipt.point.GetValue();
            };
            Require(!on.receipt.uploadBytes && sameInput(off.receipt) &&
                        off.receipt.sequence == on.receipt.sequence + 1 &&
                        off.view.worldToView == on.view.worldToView,
                    "Readback comparison changed the submitted scene or view");
            CheckResidentRecording(on.receipt, kMaps, kCapacity,
                                   GeometryWorkObservationStatus::Submitted);
            CheckResidentRecording(off.receipt, kMaps, kCapacity,
                                   GeometryWorkObservationStatus::BudgetFull);
            const auto observed = Collect(session, queue, limited, frozen, geometry, &off.receipt);
            Require(session.Poll().geometryWork.empty(), "BudgetFull produced a late observation");

            // Only this third recording uses test programs, reservations and a load trace.
            // Scheduling can choose a different prefix; check it against the CPU, not the
            // previous dispatch's append order.
            const FixedWorkFixture work(device, testShaders);
            const auto traced = work.SubmitFrame(
                session, on.view, kScene.instanceCapacity, kMaps,
                kScene.instanceCapacity * kCubeFaces, FixedWorkMode::CompareAll, {},
                {.capacity = kCapacity, .record = true, .consume = true, .traceLoads = true});
            Require(sameInput(traced.publication) && !traced.raster.geometryUploadBytes &&
                        traced.publication.sequence == off.receipt.sequence + 1,
                    "Traced comparison changed the submitted scene");
            CheckResidentRecording(traced.publication, kMaps, kCapacity,
                                   GeometryWorkObservationStatus::Submitted,
                                   kScene.instanceCapacity);
            const auto results = work.Collect(session, std::span{&traced, 1});
            const auto& result = results.front();
            CheckAllResult(frozen, result);
            Require(result.fixed == observed.back().fixed &&
                        result.reservations.size() == kScene.instanceCapacity &&
                        result.loads.size() == kCapacity &&
                        result.compact->effectiveCount == kCapacity &&
                        result.compact->droppedCount ==
                            kScene.instanceCapacity * kCubeFaces - kCapacity,
                    "Incomplete truncated comparison or missing test-only evidence");
        }

        void CheckMixedDiagnostics(SceneSession& session, rhi::Queue& queue,
                                   const RenderScene& scene, bool invalidConsumer)
        {
            const auto frozen = CaptureFrustumInputs(session);
            const auto geometry =
                CaptureConsumptionInputs(detail::RenderSceneTestAccess::Read(scene), true);
            constexpr std::array kFallbacks{0u};
            auto key = geometry->instances.at(1).frustum.first;
            key.sectionIndex = 4;
            const auto frame = Submit(session, -12, true, kMaps);
            const auto& receipt = frame.receipt;
            Require(std::get<rhi::CompletionStatus>(queue.Wait(receipt.point, kTimeoutNs)) ==
                        rhi::CompletionStatus::Completed,
                    "Timed out waiting for mixed diagnostics");
            const auto poll = session.Poll();
            Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                        poll.geometryWork.size() == 1 && session.Poll().geometryWork.empty(),
                    "Expected exactly one mixed observation");
            const auto& result = poll.geometryWork.front();
            CheckIdentity(queue, frame, result);
            const auto* failure = std::get_if<GeometryWorkFailure>(&result.value);
            Require(bool(failure) == invalidConsumer && (!failure || failure->evidence),
                    "Consumer error changed the publication or lost rejection evidence");
            const auto& data =
                failure ? *failure->evidence : std::get<GeometryWorkDetails>(result.value);
            const auto& stats = data.statistics;
            Require(data.fixed.size() == kMaps && data.list.size() == kMaps &&
                        data.checks.size() == kMaps,
                    "Incomplete mixed observation");
            ObservedWork work{result.publication, result.view, result.worldToClip, data.fixed,
                              ObservedWork::Compact{stats, data.list}};
            work.checks = data.checks;
            const auto report = CheckFrustumResult(frozen, work, kFallbacks, 0, invalidConsumer);
            Require(!report.uncertain && report.retained.size() == 2, "Unexpected mixed selection");
            CheckConsumption(
                *geometry, work,
                invalidConsumer ? ConsumptionFault::SectionRange : ConsumptionFault::None, key);
            Require(std::ranges::all_of(std::span{data.checks}.subspan(stats.effectiveCount),
                                        Unwritten),
                    "Nonzero mixed consumption tail");
            const auto index =
                static_cast<uint32_t>(std::ranges::find(data.list, key) - data.list.begin());
            const auto& target = data.checks.at(index);
            if (failure)
            {
                const auto& error = std::get<GeometryWorkError>(failure->error.cause);
                Require(failure->error.kind == SceneSessionErrorKind::InvalidWork &&
                            error.resource == "checks" && error.field == "status" &&
                            error.itemIndex == index &&
                            error.actual == uint32_t(GeometryWorkStatus::SectionRange) &&
                            error.expected == uint32_t(GeometryWorkStatus::Success) &&
                            target.status == GeometryWorkStatus::SectionRange &&
                            !target.materialGeneration && !target.triangleCount,
                        "Section failure did not stop before dependent reads");
            }
            std::cout << std::format(
                "Mixed Detailed sequence={} observed={} fallback={} invalid={} "
                "check[{}] key=1:4 status={} bytes={}\n",
                receipt.sequence, stats.observedSequence, stats.numericFallbacks,
                stats.invalidWorkItems, index, uint32_t(target.status),
                WorkBudget{kMaps, kMaps}.ConsumptionBytes());
        }

        void CheckSwappedLists(std::array<ObservedWork, 2>& results, const FrustumInputs& frozen,
                               const ConsumptionInputs& geometry)
        {
            auto& left = *results[0].compact;
            auto& right = *results[1].compact;
            Require(left.effectiveCount == 12 && right.effectiveCount == left.effectiveCount &&
                        left.list.size() == right.list.size() &&
                        left.list.front().instanceSlot != right.list.front().instanceSlot,
                    "Expected equal-length lists with distinct visible instances");
            // Only the lists cross submissions. The GPU sequence, fixed array and checks stay put.
            std::swap(left.list, right.list);
            for (const auto& result : results)
            {
                Require(result.compact->observedSequence == result.publication.sequence,
                        "Swapped-list challenge must preserve the correct GPU sequence");
                ExpectConsumptionDifference(geometry, result, "instanceSlot");
                try
                {
                    CheckFrustumResult(frozen, result);
                }
                catch (const std::runtime_error& error)
                {
                    std::cout << "Expected swapped-list membership failure: " << error.what()
                              << '\n';
                    continue;
                }
                Require(false, "Frustum reference accepted the other camera's members");
            }
        }
    }

    void CheckDetailedWork(rhi::Device& device, const SceneShaderArtifacts& shaders,
                           bool invalidConsumer, const std::filesystem::path& testShaders)
    {
        auto& queue = device.GetGraphicsQueue();
        auto scene = Take(RenderScene::Create(kScene), "Create Detailed scene");
        const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create red material");
        const auto blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}), "Create blue material");
        const auto accent = Take(scene.CreateMaterial({{0, 1, 0, 1}}), "Create override material");
        const auto cube = Cube();
        const auto mesh = [&](MaterialId material)
        {
            const auto faces = Faces(material);
            return Take(scene.CreateGeometry(
                            {kCubeVertices, kCubeTriangles, glm::vec3(-1), glm::vec3(1), faces},
                            {cube.positions, cube.triangleIndices, cube.normals}),
                        "Create Detailed cube");
        };
        const auto lower = mesh(red);
        const auto upper = mesh(blue);
        const auto pair = [&](float x)
        {
            glm::mat4 transform(1);
            transform[3] = {x, -1.5f, -6, 1};
            const auto id = Take(scene.CreateInstance({lower, transform}), "Create lower cube");
            Require(!scene.SetMaterialOverride(id, 2, accent), "Override cube face");
            transform[3].y = 1.5f;
            Take(scene.CreateInstance({upper, transform}), "Create upper cube");
            return id;
        };
        const auto left = pair(-12);
        pair(12);
        RunWorkSession(
            device, scene, shaders, 4096, {2 * WorkBudget{kMaps, kMaps}.ConsumptionBytes()},
            [&](SceneSession& session)
            {
                // Slot zero alone falls below the conservative plane test's trusted range.
                // Slot one's section four is the isolated consumer's only bad query.
                glm::mat4 extreme(1);
                extreme[3] = {-12, -1.5f, -6, 1};
                extreme[0].y = 0x1p-100f;
                Require(!scene.SetTransform(left, extreme), "Set fallback transform");
                CheckMixedDiagnostics(session, queue, scene, invalidConsumer);
                if (invalidConsumer)
                {
                    return;
                }
                extreme[0].y = 0;
                Require(!scene.SetTransform(left, extreme), "Restore ordinary transform");
                const auto frozen = CaptureFrustumInputs(session);
                const auto geometry =
                    CaptureConsumptionInputs(detail::RenderSceneTestAccess::Read(scene), true);
                const std::array frames{Submit(session, -12, true),
                                        Submit(session, 12, true, kMaps)};
                // The host can already have edited the current scene when the two views arrive.
                Require(!scene.SetMaterialOverride(left, 2, blue), "Change cube face before Poll");
                Require(!scene.SetTransform(left, glm::mat4(1)), "Move cube before Poll");
                auto results = Collect(session, queue, frames, frozen, *geometry);
                CheckSwappedLists(results, frozen, *geometry);

                const auto edited = CaptureFrustumInputs(session);
                const auto all =
                    CaptureConsumptionInputs(detail::RenderSceneTestAccess::Read(scene), false);
                // Seven entries cut the second six-section block, regardless of append order.
                CheckReadbackControl(session, device, testShaders, edited, *all);
            });
    }
}
