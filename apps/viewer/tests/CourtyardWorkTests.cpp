#include "BindingInputs.h"

#include <origo/viewer/OrbitCamera.h>
#include "../ViewerDiagnostics.h"
#include "../SceneShaders.h"
#include "../ViewerError.h"
#include <origo/viewer/ViewerScene.h>
#include "../ViewerWork.h"

#include <origo/core/Require.h>
#include <origo/render/SceneTable.h>
#include <origo/render/test/WorkBudget.h>
#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/FrustumReference.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <iostream>
#include <numbers>
#include <optional>
#include <string>

namespace
{
    using namespace origo;
    using core::Require;
    using render::GeometryWorkCheck;
    using render::test::FixedWorkMode;
    using render::test::ObservedWork;
    constexpr uint32_t kAmber = 4;
    constexpr uint32_t kEcho = 7;
    constexpr uint64_t kDirectoryBytes = 160;
    constexpr uint64_t kCourtyardStorageBytes = 74'664 + 96 + 24 + kDirectoryBytes;
    constexpr uint32_t kInstances = 9;
    constexpr uint32_t kMaps = 25;
    constexpr uint64_t kInstanceUploadBytes = 112;
    using render::test::WorkBudget;
    constexpr WorkBudget kFull{kMaps, kMaps};
    constexpr uint64_t kComparisonBytes = kFull.ComparisonBytes();
    constexpr uint64_t kConsumptionBytes = kFull.ConsumptionBytes();
    constexpr uint64_t kTracedBytes = kFull.TracedBytes();
    static_assert(kConsumptionBytes == 3248 && kTracedBytes == 3744);
    static_assert(WorkBudget{kMaps, 0}.ConsumptionBytes() == 448);

    const GeometryWorkCheck& FindSample(const ObservedWork& work, uint32_t slot, uint32_t section)
    {
        const auto prefix = std::span{work.checks}.first(work.compact->effectiveCount);
        const auto it = std::ranges::find_if(
            prefix, [&](const GeometryWorkCheck& sample)
            { return sample.instanceSlot == slot && sample.sectionIndex == section; });
        Require(it != prefix.end(), "Missing courtyard consumption key");
        return *it;
    }

    void LogSample(const GeometryWorkCheck& sample)
    {
        const auto& p = sample.localPosition;
        const auto& w = sample.worldPosition;
        std::cout << std::format(
            "  key={}:{} instanceGeneration={} map={} geometry={}:{} material={}:{} "
            "triangles={}/{} indices={},{},{} local=({},{},{},{}) world=({},{},{},{})\n",
            sample.instanceSlot, sample.sectionIndex, sample.instanceGeneration, sample.mapSlot,
            sample.geometrySlot, sample.geometryGeneration, sample.materialSlot,
            sample.materialGeneration, sample.firstTriangle, sample.triangleCount, sample.index0,
            sample.index1, sample.index2, p.x, p.y, p.z, p.w, w.x, w.y, w.z, w.w);
    }

    enum class CourtyardEdit
    {
        MoveAmber,
        RestoreEcho,
        Camera
    };

    void CheckEdit(const ObservedWork& before, const ObservedWork& after, CourtyardEdit edit)
    {
        // Collect already checked each position against this frame's frozen CPU inputs. Compare
        // across submissions by key: a different reservation order is not a scene edit.
        for (const auto& sample : after.checks)
        {
            const auto slot = sample.instanceSlot;
            const auto section = sample.sectionIndex;
            const auto& old = FindSample(before, slot, section);
            Require(sample.instanceGeneration == old.instanceGeneration &&
                        sample.mapSlot == old.mapSlot && sample.geometrySlot == old.geometrySlot &&
                        sample.geometryGeneration == old.geometryGeneration &&
                        sample.firstTriangle == old.firstTriangle &&
                        sample.triangleCount == old.triangleCount && sample.index0 == old.index0 &&
                        sample.index1 == old.index1 && sample.index2 == old.index2 &&
                        sample.localPosition == old.localPosition,
                    "Courtyard edit changed geometry or mapping identity");
            const bool restore =
                edit == CourtyardEdit::RestoreEcho && slot == kEcho && section == 4;
            const auto& material = restore ? FindSample(before, kAmber, 4) : old;
            Require(sample.materialSlot == material.materialSlot &&
                        sample.materialGeneration == material.materialGeneration,
                    "Courtyard edit changed the wrong material");
            const bool moved = edit == CourtyardEdit::MoveAmber && slot == kAmber;
            Require((sample.worldPosition.x != old.worldPosition.x) == moved &&
                        sample.worldPosition.y == old.worldPosition.y &&
                        sample.worldPosition.z == old.worldPosition.z &&
                        sample.worldPosition.w == old.worldPosition.w,
                    "Courtyard edit changed the wrong world point");
            if (restore || moved)
            {
                LogSample(sample);
            }
        }
    }

    void CheckConsumption(const render::test::FixedWorkFixture& work,
                          const render::SceneShaderArtifacts& programs)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard(0);
        work.Run(
            courtyard.GetScene(), programs, kCourtyardStorageBytes, {kConsumptionBytes, 1},
            [&](render::SceneSession& session)
            {
                render::SceneViewDesc view{.extent = {32, 24}};
                const auto observe =
                    [&](uint32_t capacity, std::array<uint64_t, 4> uploads, uint64_t tableBytes)
                {
                    const auto inputs = render::test::CaptureFrustumInputs(session);
                    const std::array frames{work.SubmitFrame(
                        session, view, kInstances, kMaps, kMaps, FixedWorkMode::CompareAll, {},
                        {.capacity = capacity, .consume = true})};
                    const auto& frame = frames.front();
                    const auto& raster = frame.raster;
                    const auto& receipt = frame.publication;
                    Require(receipt.uploadCounts == uploads && receipt.uploadBytes == tableBytes &&
                                raster.triangles == 4'250,
                            "Consumption changed direct rendering or scene uploads");
                    if (receipt.sequence == 1)
                    {
                        Require(raster.geometryUploads == 5 &&
                                    raster.geometryUploadBytes == 74'664 &&
                                    raster.geometrySectionBytes == 96 &&
                                    raster.geometryPaddingBytes == 24 &&
                                    raster.geometryDirectoryBytes == kDirectoryBytes &&
                                    raster.geometryClearBytes == kCourtyardStorageBytes &&
                                    raster.geometryClearDispatches == 1,
                                "Unexpected courtyard residency");
                    }
                    else
                    {
                        Require(!raster.geometryUploads && !raster.geometryUploadBytes &&
                                    !raster.geometrySectionBytes && !raster.geometryPaddingBytes &&
                                    !raster.geometryDirectoryBytes && !raster.geometryClearBytes &&
                                    !raster.geometryClearDispatches,
                                "Courtyard edit re-uploaded shared geometry");
                    }
                    auto results = work.Collect(session, frames);
                    const auto& result = results.front();
                    render::test::CheckAllResult(inputs, result);
                    const auto& compact = *result.compact;
                    Require(compact.requestedCount == kMaps && compact.effectiveCount == capacity &&
                                result.checks.size() == capacity && result.loads.empty() &&
                                result.reservations.empty(),
                            "Incomplete ordinary courtyard consumption");
                    std::cout << "Courtyard consumption sequence=" << receipt.sequence
                              << " revision=" << receipt.revision << " C=" << capacity
                              << " R/E/D=" << compact.requestedCount << '/'
                              << compact.effectiveCount << '/' << compact.droppedCount
                              << " triangles=" << raster.triangles
                              << " copies=" << (capacity ? 6 : 4) << " bytes="
                              << render::test::kStatisticsBytes +
                                     render::test::kItemBytes *
                                         (result.fixed.size() + compact.list.size()) +
                                     render::test::kCheckBytes * result.checks.size()
                              << '\n';
                    return std::move(results.front());
                };
                const auto initial = observe(kMaps, {9, 5, 8, 25}, 2'512);
                for (const auto& sample : initial.checks)
                {
                    LogSample(sample);
                }
                for (auto slot : {kAmber, kEcho})
                {
                    const auto& face = FindSample(initial, slot, 4);
                    Require(face.geometrySlot == 3 &&
                                face.mapSlot == (slot == kAmber ? 12u : 22u) &&
                                face.materialSlot == (slot == kAmber ? 3u : 5u) &&
                                face.firstTriangle == 8 && face.triangleCount == 2 &&
                                face.index0 == 16 && face.index1 == 17 && face.index2 == 18 &&
                                face.localPosition == glm::vec4(-0.7f, -0.7f, 0.7f, 1),
                            "Wrong shared cube face or instance override");
                }
                const auto instances = courtyard.GetInstances();
                auto position = instances[kAmber].GetTranslation();
                position.x += 2;
                Require(courtyard.Select(instances[kAmber].id) &&
                            !courtyard.SetSelectedTranslation(position),
                        "Could not translate Amber");
                const auto moved = observe(kMaps, {1, 0, 0, 0}, kInstanceUploadBytes);
                CheckEdit(initial, moved, CourtyardEdit::MoveAmber);
                Require(courtyard.Select(instances[kEcho].id) &&
                            !courtyard.SetSelectedMaterialOverride(4, {}),
                        "Could not clear Echo's override");
                const auto restored = observe(kMaps, {0, 0, 0, 1}, 32);
                CheckEdit(moved, restored, CourtyardEdit::RestoreEcho);
                view.worldToView[3].x = 2;
                CheckEdit(restored, observe(kMaps, {}, 0), CourtyardEdit::Camera);
                observe(8, {}, 0);
                observe(0, {}, 0);
            });
    }

    void CheckCourtyard(rhi::Device& device, const std::filesystem::path& shaders,
                        const std::filesystem::path& testShaders)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard();
        const auto instances = courtyard.GetInstances();
        const auto programs =
            viewer::SceneShaders::Load(shaders, true, render::GeometryWorkInspection::Statistics);
        const render::test::FixedWorkFixture work(device, testShaders);
        CheckConsumption(work, programs.GetArtifacts());
        auto& scene = courtyard.GetScene();
        constexpr std::array counts{1u, 3u, 1u, 3u, 6u, 3u, 1u, 6u, 1u};
        std::vector<render::GeometryWorkItem> expected;
        core::Require(instances.size() == counts.size(), "Unexpected courtyard instance count");
        for (uint32_t slot = 0; slot < counts.size(); ++slot)
        {
            const auto& instance = instances[slot];
            for (uint32_t section = 0; section < counts[slot]; ++section)
            {
                expected.push_back({slot, section, instance.id.GetGeneration(),
                                    instance.geometry.GetGeneration()});
            }
        }
        const auto echo = instances[kEcho].id;
        const std::array probes{render::SceneProbeRequest{instances[kAmber].id, 4},
                                render::SceneProbeRequest{echo, 4}};
        work.Run(scene, programs.GetArtifacts(), kCourtyardStorageBytes,
                 {.maxOutstandingBytes = kComparisonBytes},
                 [&](render::SceneSession& session)
                 {
                     render::SceneViewDesc view{.extent = {32, 24}};
                     work.CheckFrame(session, {view, kInstances, kMaps, expected});
                     work.CheckFrame(session, {view, kInstances, kMaps, expected},
                                     FixedWorkMode::CompareAll);
                     view.worldToView[3].x = 2.0f;
                     work.CheckFrame(session, {view, kInstances, kMaps, expected, probes});
                     core::Require(!scene.SetMaterialOverride(echo, 4, {}),
                                   "Could not restore Echo material");
                     work.CheckFrame(session, {view, kInstances, kMaps, expected, probes});
                     core::Require(!scene.SetRasterEnabled(echo, false), "Could not disable Echo");
                     std::fill(expected.begin() + 18, expected.begin() + 24,
                               render::GeometryWorkItem{});
                     work.CheckFrame(session, {view, kInstances, 19, expected, probes});
                     work.CheckFrame(session, {view, kInstances, 19, expected, probes},
                                     FixedWorkMode::CompareAll);
                 });
    }

    void LogLoads(const ObservedWork& result)
    {
        std::cout << "Consumption trace sequence=" << result.publication.sequence
                  << " E=" << result.compact->effectiveCount << " loads:";
        for (auto count : result.loads)
        {
            std::cout << ' ' << count;
        }
        std::cout << '\n';
    }

    void CheckExtraLoad(const ObservedWork& result, const render::GeometryWorkItem& old)
    {
        const auto end = result.compact->effectiveCount;
        Require(old.instanceGeneration && old.geometryGeneration &&
                    result.compact->list.at(end) == old &&
                    result.checks.at(end).status == render::GeometryWorkStatus::Unwritten &&
                    result.loads.at(end) == 1,
                "Expected one extra read of an intact, previously valid item");
        for (size_t i = 0; i < result.loads.size(); ++i)
        {
            Require(result.loads[i] == (i <= end ? 1u : 0u), "Unexpected collateral read");
        }
        try
        {
            render::test::CheckLoadCounts(result);
        }
        catch (const std::runtime_error& error)
        {
            std::cout << "Expected retained-tail read failure: index=" << end
                      << " old=" << old.instanceSlot << ':' << old.sectionIndex
                      << " loads=" << result.loads[end]
                      << " status=" << static_cast<uint32_t>(result.checks[end].status)
                      << " guard intact: " << error.what() << '\n';
            return;
        }
        Require(false, "The load checker accepted a read beyond the effective prefix");
    }

    void CheckCapacities(rhi::Device& device, const std::filesystem::path& shaders,
                         const std::filesystem::path& testShaders, bool consume)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard(0);
        auto& scene = courtyard.GetScene();
        const auto instances = courtyard.GetInstances();
        const auto programs =
            viewer::SceneShaders::Load(shaders, true, render::GeometryWorkInspection::Statistics);
        const render::test::FixedWorkFixture work(device, testShaders);
        constexpr render::SceneViewDesc view{.extent = {32, 24}};
        constexpr uint64_t kRecordedEmptyBytes = WorkBudget{kMaps, 0, kInstances}.ComparisonBytes();
        constexpr uint64_t kEightItemBytes = WorkBudget{kMaps, 8}.ComparisonBytes();
        static_assert(kRecordedEmptyBytes == 592 && kEightItemBytes == 576);
        const auto retained = work.CreateList(kMaps);
        work.Run(
            scene, programs.GetArtifacts(), kCourtyardStorageBytes,
            {consume ? kTracedBytes : kRecordedEmptyBytes + kEightItemBytes, 2},
            [&](render::SceneSession& session)
            {
                const auto observe = [&](uint32_t draws, render::test::CompactOptions options,
                                         std::span<const render::GeometryWorkItem> previous = {})
                {
                    const auto inputs = render::test::CaptureFrustumInputs(session);
                    options.consume = consume;
                    const std::array frame{work.SubmitFrame(session, view, kInstances, kMaps, draws,
                                                            FixedWorkMode::CompareAll, {},
                                                            options)};
                    auto results = work.Collect(session, frame);
                    const auto& result = results.front();
                    render::test::CheckAllResult(inputs, result, previous);
                    Require(result.compact->requestedCount == draws &&
                                result.publication.sequence == session.GetState().sequence,
                            "Stale courtyard demand");
                    if (options.traceLoads)
                    {
                        Require(result.loads.size() == options.capacity.value(),
                                "Missing load evidence");
                        LogLoads(result);
                    }
                    return std::move(results.front());
                };
                const auto enable = [&](auto predicate)
                {
                    for (uint32_t slot = 0; slot < instances.size(); ++slot)
                    {
                        Require(!scene.SetRasterEnabled(instances[slot].id, predicate(slot)),
                                "Could not change the courtyard selection");
                    }
                };
                for (bool preserve : {false, true})
                {
                    std::vector<render::GeometryWorkItem> previous;
                    const auto first = session.GetState().sequence;
                    for (const auto draws : {25u, 7u, 0u})
                    {
                        enable(
                            [&](uint32_t slot)
                            {
                                return draws == kMaps ||
                                       (draws == 7 && (slot == 0 || slot == kAmber));
                            });
                        auto result = observe(draws,
                                              {.capacity = kMaps,
                                               .retained = preserve ? retained : nullptr,
                                               .preserve = !previous.empty(),
                                               .traceLoads = consume},
                                              previous);
                        auto& compact = *result.compact;
                        Require(compact.observedSequence == first + (draws == kMaps ? 1
                                                                     : draws == 7   ? 2
                                                                                    : 3),
                                "Tail experiment lost a submission");
                        std::cout << "Tail snapshot preserve=" << preserve << " E=" << draws
                                  << " list:";
                        for (const auto& item : compact.list)
                        {
                            std::cout << ' ' << item.instanceSlot << ':' << item.sectionIndex << ':'
                                      << item.instanceGeneration << ':' << item.geometryGeneration;
                        }
                        std::cout << '\n';
                        if (preserve)
                        {
                            previous = std::move(compact.list);
                        }
                    }
                    if (consume && preserve)
                    {
                        // The zero-demand frame kept the previous 25 physical entries intact.
                        enable([](uint32_t slot) { return slot == 0 || slot == kAmber; });
                        const auto bad =
                            observe(7,
                                    {.capacity = kMaps,
                                     .retained = retained,
                                     .preserve = true,
                                     .traceLoads = true,
                                     .fault = render::test::ConsumptionFault::ExtraLoad},
                                    previous);
                        Require(bad.compact->effectiveCount == 7,
                                "Expected seven retained sections");
                        CheckExtraLoad(bad, previous.at(7));
                        enable([](uint32_t) { return false; });
                    }
                }
                observe(0, {.capacity = 0});
                observe(0, {.capacity = 0, .record = true});
                enable([](uint32_t slot) { return slot == kAmber || slot == kEcho; });
                for (const auto c : {0u, 1u, 6u, 8u, 11u, 12u, 13u})
                {
                    for (bool record : {false, true})
                    {
                        const auto result =
                            observe(12, {.capacity = c,
                                         .record = record,
                                         .traceLoads = consume && record && c != 0});
                        const auto& compact = *result.compact;
                        // Either complete six-section block can come first.
                        std::vector<render::GeometryWorkItem> order;
                        const uint32_t first = c ? compact.list.front().instanceSlot : kAmber;
                        Require(first == kAmber || first == kEcho, "Expected Amber or Echo");
                        const auto second = first == kAmber ? kEcho : kAmber;
                        for (auto slot : {first, second})
                        {
                            const auto& instance = instances[slot];
                            for (uint32_t section = 0; section < 6; ++section)
                            {
                                order.push_back({slot, section, instance.id.GetGeneration(),
                                                 instance.geometry.GetGeneration()});
                            }
                        }
                        order.resize(c);
                        Require(compact.list == order, "Illegal two-cube prefix or tail");
                        if (consume)
                        {
                            std::cout << "Consumed cubes C=" << c << " E=" << compact.effectiveCount
                                      << " dropped=" << compact.droppedCount;
                            if (record)
                            {
                                for (const auto slot : {kAmber, kEcho})
                                {
                                    const auto& block = result.reservations.at(slot);
                                    std::cout << " slot:base/requested/written=" << slot << ':'
                                              << block.reservationBase << '/'
                                              << block.requestedSections << '/'
                                              << block.writtenSections;
                                }
                            }
                            std::cout << '\n';
                        }
                    }
                }
                observe(12, {.capacity = 8, .guard = true});
                observe(12, {.capacity = 8, .record = true, .guard = true});

                if (consume)
                {
                    return;
                }
                // Fill both the byte and group limits with different layouts before one Poll.
                const auto frozen = render::test::CaptureFrustumInputs(session);
                const std::array queued{work.SubmitFrame(session, view, kInstances, kMaps, 12,
                                                         FixedWorkMode::CompareAll, {},
                                                         {.capacity = 0, .record = true}),
                                        work.SubmitFrame(session, view, kInstances, kMaps, 12,
                                                         FixedWorkMode::CompareAll, {},
                                                         {.capacity = 8})};
                const auto delayed = work.Collect(session, queued);
                for (const auto& result : delayed)
                {
                    render::test::CheckAllResult(frozen, result);
                }
                Require(queued[0].publication.sequence + 1 == queued[1].publication.sequence &&
                            session.Poll().geometryWork.empty(),
                        "Delayed results were repeated or lost their submission");
                std::cout << "Delayed courtyard capacities 0 + 8, bytes 592 + 576\n";
            });
    }

    render::SceneViewDesc CourtyardView(float x, float z)
    {
        render::SceneViewDesc view{.verticalFovRadians = std::numbers::pi_v<float> / 3,
                                   .nearPlaneMeters = 0.1f,
                                   .extent = {32, 24}};
        view.worldToView[3] = {-x, -1.5f, -z, 1};
        return view;
    }

    void CheckMembers(const render::test::FrustumInputs& inputs,
                      const render::test::ObservedWork& result, const std::vector<uint32_t>& slots,
                      const std::vector<uint32_t>& positions)
    {
        std::vector<uint32_t> predicted;
        std::vector<uint32_t> maps;
        for (const auto& instance : inputs.instances)
        {
            const auto planes = render::test::EvaluateCorners(instance, result.worldToClip);
            if (std::ranges::min(planes.maximum) >= 0)
            {
                predicted.push_back(instance.first.instanceSlot);
                for (uint32_t i = 0; i < instance.sections; ++i)
                {
                    maps.push_back(instance.base + i);
                }
            }
        }
        Require(predicted == slots && maps == positions,
                "The eight-corner prediction changed for the courtyard camera");
        const auto report = render::test::CheckFrustumResult(inputs, result);
        Require(report.retained == predicted && !report.uncertain,
                "Courtyard is an exact membership test");
        std::cout << "Courtyard revision=" << result.publication.revision
                  << " sequence=" << result.publication.sequence << " valid=" << maps.size()
                  << " maps:";
        for (auto index : maps)
        {
            std::cout << ' ' << index;
        }
        std::cout << '\n';
    }

    void CheckPublicStatistics(rhi::Device& device, const std::filesystem::path& shaders,
                               const std::filesystem::path& testShaders)
    {
        using namespace render::test;
        const auto programs =
            viewer::SceneShaders::Load(shaders, true, render::GeometryWorkInspection::Statistics);
        const FixedWorkFixture work(device, testShaders);
        const auto a = CourtyardView(-0.5f, 0);
        const auto b = CourtyardView(3.5f, 0);
        const auto c = CourtyardView(-0.5f, -10);
        auto courtyard = viewer::ViewerScene::CreateCourtyard(0);
        work.Run(
            courtyard.GetScene(), programs.GetArtifacts(), kCourtyardStorageBytes,
            viewer::WorkOptions{render::GeometryWorkRequest{}}.Budget(),
            [&](render::SceneSession& session)
            {
                auto& queue = device.GetGraphicsQueue();
                const auto wait = [&](const StatisticsFrame& frame)
                {
                    Require(rhi::tests::Take(queue.Wait(frame.receipt.point, 5'000'000'000)) ==
                                rhi::CompletionStatus::Completed,
                            "Statistics timeout");
                };
                const std::array frames{SubmitStatistics(session, a), SubmitStatistics(session, b)};
                wait(frames.back());
                const auto full = SubmitStatistics(
                    session, c, {.capacity = 0}, render::GeometryWorkObservationStatus::BudgetFull);
                wait(full);
                Require(frames[0].receipt.revision == frames[1].receipt.revision &&
                            frames[0].receipt.sequence + 1 == frames[1].receipt.sequence &&
                            !frames[1].receipt.uploadBytes &&
                            !frames[1].raster.geometryUploadBytes && !full.receipt.uploadBytes &&
                            !full.raster.geometryUploadBytes,
                        "Camera or capacity change republished scene data");
                const auto poll = session.Poll();
                Require(poll.geometryWork.size() == 2 && !poll.settlement.geometryWorkPending &&
                            session.Poll().geometryWork.empty(),
                        "Missing or repeated delayed statistics");
                for (const auto& frame : frames)
                {
                    const auto it = std::ranges::find_if(
                        poll.geometryWork, [&](const auto& result)
                        { return result.publication.sequence == frame.receipt.sequence; });
                    Require(it != poll.geometryWork.end(), "Missing delayed camera");
                    const auto stats = CheckStatisticsResult(queue, frame, *it);
                    Require(stats.testedInstances == kInstances && stats.passedInstances == 3 &&
                                stats.requestedCount == 5,
                            "Expected equal counts for A and B");
                    auto wrong = *it;
                    wrong.view = frame.view.worldToView == a.worldToView ? b : a;
                    try
                    {
                        CheckStatisticsResult(queue, frame, wrong);
                    }
                    catch (const std::runtime_error& error)
                    {
                        std::cout << "Expected delayed camera failure: " << error.what() << '\n';
                        continue;
                    }
                    Require(false, "Late statistics attached to a different camera");
                }
                const auto single = [&](const render::SceneViewDesc& view,
                                        render::GeometryWorkRequest request, uint32_t passed,
                                        uint32_t requested, uint64_t upload = 0)
                {
                    const auto frame = SubmitStatistics(session, view, request);
                    wait(frame);
                    const auto ready = session.Poll();
                    Require(ready.geometryWork.size() == 1 &&
                                frame.receipt.sequence > full.receipt.sequence &&
                                frame.receipt.uploadBytes == upload &&
                                !frame.raster.geometryUploadBytes &&
                                !frame.raster.geometryClearBytes && frame.raster.draws == kMaps,
                            "Statistics lost a group or changed direct rendering");
                    const auto stats =
                        CheckStatisticsResult(queue, frame, ready.geometryWork.front());
                    Require(stats.testedInstances == kInstances &&
                                stats.passedInstances == passed &&
                                stats.requestedCount == requested,
                            "Unexpected courtyard statistics");
                };
                single(c, {.capacity = 0}, 0, 0);
                single(c, {}, 0, 0);
                single(a, {.frustumCulling = false}, kInstances, kMaps);
                single(a, {.frustumCulling = false, .capacity = 8}, kInstances, kMaps);
                single(a, {.frustumCulling = false, .capacity = 0}, kInstances, kMaps);
                single(a, {.capacity = 3}, 3, 5);
                single(b, {.capacity = 0}, 3, 5);
                Require(courtyard.Select(courtyard.GetInstances()[1].id) &&
                            !courtyard.SetSelectedTranslation({12, 0.65f, -0.65f}),
                        "Could not edit courtyard");
                single(a, {}, 2, 2, kInstanceUploadBytes);
            });
    }

    render::SceneViewDesc ShotView(viewer::CourtyardShot shot)
    {
        auto view =
            viewer::OrbitCamera::ForCourtyardShot(shot).GetView(viewer::kCourtyardShotExtent);
        view.directionalLight = viewer::kCourtyardLight;
        return view;
    }

    void CheckUndersizedCourtyard(rhi::Device& device, const render::SceneShaderArtifacts& shaders)
    {
        constexpr auto shot = viewer::CourtyardShot::Overview;
        constexpr uint64_t kUndersizedBytes = kCourtyardStorageBytes - 16;
        auto scene = viewer::ViewerScene::CreateCourtyardForShot(shot);
        render::test::RunWorkSession(
            device, scene.GetScene(), shaders, kUndersizedBytes, {},
            [&](render::SceneSession& session)
            {
                const auto before = session.GetState();
                const auto rejected = session.SubmitView({.view = ShotView(shot)});
                const auto* error = std::get_if<render::SceneSessionError>(&rejected);
                const auto* cause =
                    error ? std::get_if<render::SceneResidencyError>(&error->cause) : nullptr;
                const auto after = session.GetState();
                Require(cause && error->kind == render::SceneSessionErrorKind::InvalidWork &&
                            cause->reason == render::SceneResidencyFailure::InsufficientCapacity &&
                            cause->before.freeBytes == kUndersizedBytes - kDirectoryBytes &&
                            !cause->waitFor && !after.publishedRevision && after.sequence == 0 &&
                            before.acceptedRevision == after.acceptedRevision,
                        "An undersized courtyard must reject the entire candidate");
            });
    }

    struct DetailedFrame
    {
        render::ScenePublishReceipt receipt;
        render::SceneViewDesc view;
        render::GeometryWorkRequest request;
    };

    DetailedFrame SubmitDetailed(render::SceneSession& session, viewer::CourtyardShot shot,
                                 std::optional<uint32_t> capacity, bool observe = true)
    {
        using Status = render::GeometryWorkObservationStatus;
        const auto view = ShotView(shot);
        const render::GeometryWorkRequest request{
            .inspection = render::GeometryWorkInspection::Detailed, .capacity = capacity};
        auto frame = viewer::Take(session.SubmitView(
            {.view = view, .includeGraphDiagnostics = true, .geometryWork = request}));
        Require(frame.geometryWorkStatus == (observe ? Status::Submitted : Status::BudgetFull) &&
                    frame.raster.draws == kMaps && frame.raster.triangles == 4250,
                "Detailed work affected direct drawing or observation admission");
        render::test::CheckDetailedGraph(frame, kInstances, kMaps, capacity.value_or(kMaps));
        return {std::move(frame.publication), view, request};
    }

    void WaitForScene(rhi::Queue& queue, const render::ScenePublishReceipt& receipt)
    {
        Require(rhi::tests::Take(queue.Wait(receipt.point, 5'000'000'000)) ==
                    rhi::CompletionStatus::Completed,
                "Courtyard scene did not complete");
    }

    void CheckDeliveries(render::SceneSession& session, rhi::Queue& queue,
                         std::span<const DetailedFrame> frames,
                         const render::test::FrustumInputs& frozen,
                         const render::test::ConsumptionInputs& geometry)
    {
        auto polled = session.Poll();
        Require(!polled.settlement.diagnostic && !polled.settlement.geometryWorkPending &&
                    polled.geometryWork.size() == frames.size(),
                "Missing courtyard observations");
        for (size_t i = 0; i < frames.size(); ++i)
        {
            auto& result = polled.geometryWork[i];
            const auto& frame = frames[i];
            Require(viewer::MatchesWork(result, frame.receipt, frame.view, frame.request, queue),
                    "Courtyard work did not match its original camera and publication");
            const auto& stats = std::get<render::GeometryWorkDetails>(result.value).statistics;
            std::cout << std::format(
                "Public courtyard revision={} sequence={} point={} C={} requested={} effective={} "
                "dropped={}\n",
                frame.receipt.revision, frame.receipt.sequence, frame.receipt.point.GetValue(),
                result.capacity, stats.requestedCount, stats.effectiveCount, stats.droppedCount);
            render::test::CheckDetailedContents(frozen, geometry, std::move(result));
        }
    }

    void CheckDelayedCameras(viewer::ViewerScene& scene, render::SceneSession& session,
                             rhi::Queue& queue)
    {
        using Shot = viewer::CourtyardShot;
        const auto frozen = render::test::CaptureFrustumInputs(session);
        const auto geometry = render::test::CaptureDetailedInputs(session);
        const std::array pair{SubmitDetailed(session, Shot::Overview, {}),
                              SubmitDetailed(session, Shot::Reverse, {})};
        WaitForScene(queue, pair.back().receipt);
        Require(scene.Select(scene.GetInstances()[kAmber].id) &&
                    !scene.SetSelectedTranslation({-3.4f, 0.749f, 1.85f}),
                "Edit frozen Amber");
        const auto skipped = SubmitDetailed(session, Shot::ReverseEdited, {}, false);
        Require(pair.front().receipt.revision == pair.back().receipt.revision &&
                    pair.front().view.worldToView != pair.back().view.worldToView &&
                    skipped.receipt.revision > pair.back().receipt.revision &&
                    skipped.receipt.sequence == pair.back().receipt.sequence + 1,
                "A and B must share content, not cameras; C must publish the edit");
        CheckDeliveries(session, queue, pair, frozen, *geometry);
        const auto edited = render::test::CaptureFrustumInputs(session);
        const auto current = render::test::CaptureDetailedInputs(session);
        const std::array rerun{SubmitDetailed(session, Shot::ReverseEdited, {})};
        Require(rerun.front().receipt.sequence == skipped.receipt.sequence + 1 &&
                    rerun.front().receipt.revision == skipped.receipt.revision,
                "Re-request must not backfill the unobserved publication");
        WaitForScene(queue, rerun.front().receipt);
        CheckDeliveries(session, queue, rerun, edited, *current);
    }

    void CheckWorkResources(rhi::Device& device, render::SceneSession& session)
    {
        namespace rg = rendergraph;
        using Target = render::WorkCaptureTarget;
        using Inspection = render::GeometryWorkInspection;
        using Header = std::array<uint32_t, 4>;
        const auto view = ShotView(viewer::CourtyardShot::Overview);
        auto& queue = device.GetGraphicsQueue();
        rg::CapturePool pool(device, {1, sizeof(Header)});
        std::optional<rg::CaptureReadback> held;
        std::optional<Header> original;
        uint64_t previous = 0;
        const auto consume = [&](rg::CaptureReadback& ticket, Header expected)
        {
            const auto data = rhi::tests::Take(ticket.Read());
            Require(data.bytes.size() == sizeof(Header) &&
                        std::memcmp(data.bytes.data(), expected.data(), sizeof(Header)) == 0,
                    "Finalize bytes disagree with the original Work statistics");
        };
        enum class Case
        {
            Business,
            Bucket,
            Refused,
            Shared,
            Counts
        };
        for (auto mode : {Case::Business, Case::Bucket, Case::Refused, Case::Shared, Case::Counts})
        {
            const bool business = mode == Case::Business;
            const bool detailed = !business && mode != Case::Refused;
            const bool counts = mode == Case::Counts;
            const bool busy = mode == Case::Refused || mode == Case::Shared;
            std::optional<render::WorkCaptureRequest> copy;
            if (!business)
            {
                copy.emplace(counts ? Target::CountsBeforeFinalize : Target::BucketAfterFinalize,
                             pool, mode != Case::Shared);
            }
            render::GeometryWorkRequest request{.inspection = business ? Inspection::Statistics
                                                                       : Inspection::Detailed,
                                                .capacity = kMaps};
            auto frame = viewer::Take(session.SubmitView({.view = view,
                                                          .includeGraphDiagnostics = true,
                                                          .geometryWork = request,
                                                          .workCapture = copy}));
            const auto& receipt = frame.publication;
            const auto& graph = *std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                receipt.graphDiagnostics);
            const auto dispatches = std::ranges::count_if(
                graph.run.commands, [](const auto& command)
                { return std::holds_alternative<std::array<uint32_t, 3>>(command.arguments); });
            const auto usage = session.InspectGeometryWork(view, request);
            const auto copies = !business && !busy ? 1u : 0u;
            Require(
                graph.run.captures.size() == copies &&
                    (!previous || receipt.sequence == previous + 1) &&
                    frame.raster.draws == kMaps &&
                    frame.geometryWorkStatus == render::GeometryWorkObservationStatus::Submitted &&
                    dispatches == (detailed ? 7 : 3) && usage.outstandingGroups == 1 &&
                    usage.outstandingBytes == (detailed ? 3248 : 48),
                "conditional capture changed business work or committed a discarded reservation");
            previous = receipt.sequence;
            if (busy)
            {
                const auto& error = std::get<rg::CaptureDiagnostic>(frame.workCapture);
                Require(error.code == rg::CaptureErrorCode::BudgetExceeded && error.busy &&
                            error.pass && error.version,
                        "expected an occupied capture slot");
            }
            if (business || busy)
            {
                if (business)
                {
                    Require(std::holds_alternative<std::monostate>(frame.workCapture),
                            "unsolicited copy");
                }
                if (detailed)
                {
                    render::test::CheckDetailedGraph(frame, kInstances, kMaps, kMaps);
                }
                else
                {
                    render::test::CheckStatisticsGraph(frame, kInstances, kMaps, kMaps);
                }
            }
            WaitForScene(queue, receipt);
            const auto poll = session.Poll();
            request.inspection = detailed ? Inspection::Detailed : Inspection::Statistics;
            Require(
                poll.geometryWork.size() == 1 && !poll.settlement.diagnostic &&
                    viewer::MatchesWork(poll.geometryWork.front(), receipt, view, request, queue) &&
                    !session.InspectGeometryWork(view, request).outstandingGroups,
                "lost or repeated the original Work result");
            const auto& result = poll.geometryWork.front().value;
            const auto& stats = detailed ? std::get<render::GeometryWorkDetails>(result).statistics
                                         : std::get<render::GeometryWorkStatistics>(result);
            const Header bucket{stats.requestedCount, stats.effectiveCount, stats.droppedCount,
                                stats.overflow};
            Require(stats.observedSequence == receipt.sequence &&
                        stats.testedInstances == kInstances && stats.effectiveCount > 0 &&
                        (!original || bucket == *original),
                    "capture changed courtyard visibility");
            std::cout << std::format(
                "Work resource sequence={} dispatches={} workBytes={} effective={} busy={}\n",
                receipt.sequence, dispatches, usage.outstandingBytes, stats.effectiveCount, busy);
            if (business)
            {
                original = bucket;
            }
            else if (mode == Case::Shared)
            {
                consume(*held, *original);
                held.reset();
            }
            else if (!busy)
            {
                auto& ticket = std::get<rg::CaptureReadback>(frame.workCapture);
                const auto& item = ticket.GetCapture();
                const auto& pass = graph.graph.passes.at(item.pass);
                const auto& recorded = graph.run.captures.front().capture;
                Require(recorded.pass == item.pass && recorded.position == item.position &&
                            recorded.version == item.version && recorded.range == item.range &&
                            ticket.GetPoint() && queue.Owns(*ticket.GetPoint()) &&
                            ticket.GetPoint()->GetValue() == receipt.point.GetValue() &&
                            pass.name == "Finalize work" &&
                            graph.graph.resources.at(item.version.resource).name ==
                                (counts ? "Work counts" : "Work bucket") &&
                            item.position ==
                                (counts ? rg::PassBoundary::Before : rg::PassBoundary::After) &&
                            item.range == rg::ResourceRange{rhi::BufferRange{0, sizeof(Header)}} &&
                            std::ranges::any_of(pass.accesses,
                                                [&](const auto& access)
                                                {
                                                    return counts ? access.input == item.version &&
                                                                        !access.output
                                                                  : access.output == item.version;
                                                }),
                        "wrong pass, version, range or point for Work capture");
                if (counts)
                {
                    consume(ticket, {stats.testedInstances, stats.passedInstances,
                                     stats.requestedCount, stats.invalidInputs});
                }
                else
                {
                    held.emplace(std::move(ticket));
                }
            }
        }
    }

    DetailedFrame CaptureAppend(rhi::Device& device, render::SceneSession& session)
    {
        namespace rg = rendergraph;
        using Header = std::array<uint32_t, 4>;
        constexpr Header cleared{};
        constexpr Header appended{kInstances, kInstances, kMaps, 0};
        rg::CapturePool pool(device, {2, sizeof(Header) * 2});
        const auto view = ShotView(viewer::CourtyardShot::Overview);
        const render::GeometryWorkRequest request{
            .inspection = render::GeometryWorkInspection::Detailed, .capacity = kMaps};
        const render::WorkCaptureRequest capture{render::WorkCaptureTarget::CountsAroundAppend,
                                                 pool, true};
        auto frame = viewer::Take(session.SubmitView({.view = view,
                                                      .includeGraphDiagnostics = true,
                                                      .geometryWork = request,
                                                      .workCapture = capture}));
        auto& pair = std::get<render::WorkCapturePair>(frame.workCapture);
        const auto& receipt = frame.publication;
        const auto& snapshot = *std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
            receipt.graphDiagnostics);
        const auto& run = snapshot.run;
        const auto& graph = snapshot.graph;
        const auto& before = pair.before.GetCapture();
        const auto& after = pair.after.GetCapture();
        const auto& pass = graph.passes.at(before.pass);
        const auto command =
            std::ranges::find(run.commands, before.pass, &rg::RecordedCommand::pass);
        Require(frame.geometryWorkStatus == render::GeometryWorkObservationStatus::Submitted &&
                    run.captures.size() == 2 && graph.synchronization.observations.size() == 2 &&
                    pass.name == "Append work" && before.pass == after.pass &&
                    command != run.commands.end() && command->name == pass.name &&
                    std::ranges::count(run.commands, pass.name, &rg::RecordedCommand::name) == 1,
                "missing the in-place Append dispatch");
        const auto index = static_cast<size_t>(command - run.commands.begin());
        const auto inputs =
            std::ranges::find(run.shaderInputs, index, &rg::RecordedShaderInputs::commandIndex);
        Require(inputs != run.shaderInputs.end(), "missing recorded Append inputs");
        const auto counts =
            std::ranges::find(inputs->fields, "counts", &rg::RecordedPushField::name);
        Require(counts != inputs->fields.end(), "missing recorded counts binding");
        const auto& binding = std::get<rg::RecordedView>(counts->value);
        const auto& access = pass.accesses.at(binding.access);
        constexpr rhi::BufferRange range{0, sizeof(Header)};
        Require(std::ranges::find(command->accesses, binding.access) != command->accesses.end() &&
                    binding.kind == rhi::DescriptorKind::StructuredBufferUav &&
                    binding.bytes == range && binding.strideBytes == sizeof(Header) &&
                    access.mode == rg::AccessMode::ReadWrite &&
                    graph.resources.at(access.input.resource).name == "Work counts" &&
                    access.input == before.version && access.output == after.version &&
                    after.version ==
                        rg::VersionId{before.version.resource, before.version.version + 1},
                "capture did not follow the actual Append UAV");
        auto& queue = device.GetGraphicsQueue();
        WaitForScene(queue, receipt);
        const auto verify = [&](rg::CaptureReadback& ticket, size_t ordinal,
                                rg::PassBoundary position, std::string_view producer,
                                const Header& expected)
        {
            const auto& item = ticket.GetCapture();
            const auto& recorded = run.captures.at(ordinal);
            Require(ticket.GetPoint() && queue.Owns(*ticket.GetPoint()) &&
                        ticket.GetPoint()->GetValue() == receipt.point.GetValue() &&
                        item.position == position && item.range == rg::ResourceRange{range} &&
                        item.requests.size() == 1 && item.requests.front() == ordinal &&
                        item.contents.size() == 1 &&
                        item.contents.front().version == item.version.version &&
                        graph.passes.at(item.contents.front().producer.value()).name == producer &&
                        recorded.captureIndex == ordinal && recorded.capture.pass == item.pass &&
                        recorded.capture.position == position &&
                        recorded.capture.version == item.version &&
                        recorded.capture.range == item.range,
                    "incorrect Append capture source, boundary or submission");
            const auto data = rhi::tests::Take(ticket.Read());
            Require(data.bytes.size() == sizeof(Header) &&
                        std::memcmp(data.bytes.data(), expected.data(), sizeof(Header)) == 0,
                    "unexpected counts at the Append boundary");
        };
        // Reading in reverse order must still preserve the input version.
        verify(pair.after, 1, rg::PassBoundary::After, "Append work", appended);
        verify(pair.before, 0, rg::PassBoundary::Before, "Clear compact work", cleared);
        std::cout << std::format(
            "Append pair sequence={} point={} pass={} resource={} versions={}/{} bytes={}\n",
            receipt.sequence, receipt.point.GetValue(), before.pass, before.version.resource,
            before.version.version, after.version.version, 2 * sizeof(Header));
        return {receipt, view, request};
    }

    void CheckAppendControl(rhi::Device& device, render::SceneSession& session,
                            const render::test::FrustumInputs& frozen,
                            const render::test::ConsumptionInputs& geometry)
    {
        // Keep both normal Work deliveries pending after GPU completion. The next
        // submission still computes Detailed, without any observation or copy pass.
        auto& queue = device.GetGraphicsQueue();
        const std::array frames{SubmitDetailed(session, viewer::CourtyardShot::Overview, kMaps),
                                CaptureAppend(device, session)};
        const auto& captured = frames.back();
        auto control = viewer::Take(session.SubmitView({.view = captured.view,
                                                        .includeGraphDiagnostics = true,
                                                        .geometryWork = captured.request}));
        WaitForScene(queue, control.publication);
        const auto& snapshot = *std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
            control.publication.graphDiagnostics);
        Require(control.publication.revision == captured.receipt.revision &&
                    control.publication.sequence == captured.receipt.sequence + 1 &&
                    !control.publication.uploadBytes && !captured.receipt.uploadBytes &&
                    control.geometryWorkStatus ==
                        render::GeometryWorkObservationStatus::BudgetFull &&
                    std::holds_alternative<std::monostate>(control.workCapture) &&
                    std::ranges::none_of(snapshot.graph.passes, [](const auto& pass)
                                         { return pass.kind == rendergraph::PassKind::Copy; }),
                "the control must be a separate recording with no observation copies");
        std::cout << "Append control sequence=" << control.publication.sequence << " copies=0\n";
        render::test::CheckDetailedMutations(std::move(control), kInstances, kMaps, kMaps);
        CheckDeliveries(session, queue, frames, frozen, geometry);
    }

    // The depth attachment always has one layout barrier. Only the transient buffers
    // acquire additional dependencies when storage returns from an earlier submission.
    void TraceSceneBarriers(std::string& trace, uint64_t sequence,
                            const render::SceneGraphDiagnostics& data)
    {
        using rhi::Access;
        using rhi::PipelineStage;
        constexpr rhi::AccessScope write{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr rhi::AccessScope read{PipelineStage::ComputeShader, Access::ShaderRead};
        constexpr rhi::AccessScope copy{PipelineStage::Copy, Access::CopyRead};
        const auto& barriers = data.run.barriers;
        const auto observations =
            std::ranges::count_if(barriers, [](const auto& b) { return b.capture.has_value(); });
        std::array<bool, 2> beforeCopy{}, afterCopy{};
        trace += std::format("Scene barriers {} {} {}", sequence, barriers.size(), observations);
        for (const auto& allocation : data.run.allocations)
        {
            const auto* buffer = std::get_if<rhi::BufferDesc>(&allocation.spec);
            if (!buffer)
            {
                continue;
            }
            const auto resource = allocation.resource;
            const auto& lifetime = data.graph.lifetimes.at(resource);
            Require(lifetime && data.graph.resources.at(resource).name == allocation.name,
                    "invalid scene buffer allocation");
            const rhi::BufferRange range{0, buffer->sizeBytes};
            size_t count = 0;
            std::string sources;
            for (const auto& recorded : barriers)
            {
                const auto& barrier = recorded.barrier;
                if (barrier.resource != resource)
                {
                    continue;
                }
                ++count;
                Require(!barrier.texture &&
                            std::get<rhi::BufferRange>(barrier.physicalRange) == range,
                        "partial scene buffer barrier");
                if (recorded.capture)
                {
                    const auto& capture = data.run.captures.at(*recorded.capture).capture;
                    auto& seen =
                        (recorded.afterCopy ? afterCopy : beforeCopy).at(*recorded.capture);
                    Require(!seen && allocation.name == "Work counts" &&
                                capture.version.resource == resource &&
                                barrier.source == (recorded.afterCopy ? copy : write) &&
                                barrier.destination == (recorded.afterCopy ? write : copy),
                            "wrong observation barrier");
                    seen = true;
                }
                else if (barrier.beforePass == lifetime->first)
                {
                    // Each buffer starts with a full compute write. Any sources at this
                    // boundary must belong to the last use of this physical allocation.
                    Require(barrier.destination == write, "wrong scene reuse destination");
                    const auto source = barrier.source;
                    Require(source == write || source == read || source == copy,
                            "wrong scene reuse source");
                    sources += source == write ? 'W' : source == read ? 'R' : 'C';
                }
            }
            trace +=
                std::format("|{}:{}:{}:{}", allocation.name, allocation.allocation, count, sources);
        }
        for (size_t i = 0; i < data.run.captures.size(); ++i)
        {
            Require(beforeCopy.at(i) && afterCopy.at(i), "incomplete observation barrier pair");
        }
        trace += '\n';
    }

    // A unit is one scene publication, without a composite or presentation.
    // Keep Detailed, its six readbacks and the two in-flight slots in every mode.
    void MeasureScene(rhi::Device& device, render::SceneSession& session, std::wstring_view mode,
                      bool inspect)
    {
        using Clock = std::chrono::steady_clock;
        using Header = std::array<uint32_t, 4>;
        constexpr size_t kSlots = 2;
        constexpr uint32_t kWarmup = 120, kFrames = 900;
        const bool once = mode == L"once";
        const bool copy = mode == L"copy" || once;
        const bool graph = mode == L"graph" || copy;
        Require(graph || mode == L"base", "expected base, graph, copy or once");
        auto view = viewer::OrbitCamera::ForCourtyardShot(viewer::CourtyardShot::Overview)
                        .GetView({1920, 1080});
        view.directionalLight = viewer::kCourtyardLight;
        const render::GeometryWorkRequest request{.inspection =
                                                      render::GeometryWorkInspection::Detailed};
        rendergraph::CapturePool pool(device, {2 * kSlots, 2 * kSlots * sizeof(Header)});
        std::optional<render::WorkCaptureRequest> target;
        if (copy)
        {
            target.emplace(render::WorkCaptureTarget::CountsAroundAppend, pool, true);
        }
        auto& queue = device.GetGraphicsQueue();
        struct Pending
        {
            render::ScenePublishReceipt receipt;
            std::optional<render::WorkCapturePair> counts;
        };
        std::array<std::optional<Pending>, kSlots> slots;
        const auto read = [](rendergraph::CaptureReadback& ticket, Header expected)
        {
            const auto bytes = rhi::tests::Take(ticket.Read());
            Require(bytes.bytes.size() == sizeof(Header) &&
                        std::memcmp(bytes.bytes.data(), expected.data(), sizeof(Header)) == 0,
                    "wrong counts");
        };
        std::string barrierTrace;
        const auto run = [&](uint32_t offset, uint32_t count)
        {
            size_t delivered = 0, barriers = 0, observations = 0, resources = 0, copies = 0,
                   dispatches = 0;
            size_t reuseWaits = 0;
            int64_t submitted = 0, completed = 0;
            const auto poll = [&]
            {
                auto batch = session.Poll();
                Require(!batch.settlement.diagnostic, "scene collection failed");
                for (const auto& item : batch.geometryWork)
                {
                    auto& pending = slots.at((item.publication.sequence - 1) % kSlots);
                    Require(pending &&
                                viewer::MatchesWork(item, pending->receipt, view, request, queue),
                            "wrong delivery");
                    const auto& details = std::get<render::GeometryWorkDetails>(item.value);
                    Require(details.statistics.effectiveCount == kMaps &&
                                details.statistics.requestedCount == kMaps &&
                                !details.statistics.invalidWorkItems &&
                                details.checks.size() == kMaps,
                            "incomplete Detailed");
                    if (pending->counts)
                    {
                        read(pending->counts->before, {});
                        read(pending->counts->after, {kInstances, kInstances, kMaps, 0});
                        copies += 2;
                    }
                    pending.reset();
                    ++delivered;
                }
            };
            const auto start = Clock::now();
            const auto elapsed = [&]
            {
                return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start)
                    .count();
            };
            for (uint32_t i = 0; i < count; ++i)
            {
                auto& slot = slots[(offset + i) % kSlots];
                if (slot)
                {
                    ++reuseWaits;
                    WaitForScene(queue, slot->receipt);
                }
                poll();
                Require(!slot, "uncollected slot");
                // A single capture halfway through the measured batch lets
                // the same submission path exercise recovery on subsequent frames.
                const bool record = graph && (!once || (offset && i == count / 2));
                auto frame = viewer::Take(
                    session.SubmitView({.view = view,
                                        .includeGraphDiagnostics = record,
                                        .geometryWork = request,
                                        .workCapture = record ? target : std::nullopt}));
                auto& receipt = frame.publication;
                if (i + 1 == count)
                {
                    submitted = elapsed();
                    WaitForScene(queue, receipt);
                    completed = elapsed();
                }
                Require(receipt.sequence == offset + i + 1 && (!offset || !receipt.uploadBytes) &&
                            frame.raster.draws == kMaps && frame.raster.triangles == 4250 &&
                            frame.geometryWorkStatus ==
                                render::GeometryWorkObservationStatus::Submitted,
                        "scene coverage changed");
                Require(
                    std::holds_alternative<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                        receipt.graphDiagnostics) == record,
                    "unexpected graph coverage");
                // Traverse the recording only in the separate validation run.
                if (inspect && record)
                {
                    const auto& data =
                        *std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                            receipt.graphDiagnostics);
                    Require(data.run.captures.size() == (copy ? 2u : 0u),
                            "missing or unexpected capture");
                    resources += data.graph.resources.size();
                    const auto recorded = std::ranges::count_if(
                        data.run.commands, [](const auto& cmd)
                        { return std::holds_alternative<std::array<uint32_t, 3>>(cmd.arguments); });
                    // The first warmup scene clears geometry storage and clears
                    // and scatters each of the four nonempty courtyard tables once.
                    constexpr size_t kDetailedDispatches = 7;
                    constexpr size_t kInitialDispatches = 1 + 2 * render::kSceneTables.size();
                    const bool initial = receipt.sequence == 1;
                    const auto expected = kDetailedDispatches + (initial ? kInitialDispatches : 0);
                    Require(frame.raster.geometryClearDispatches == (initial ? 1u : 0u) &&
                                receipt.uploadBytes == (initial ? 2'512u : 0u) &&
                                static_cast<size_t>(recorded) == expected,
                            std::format("scene {} recorded {} dispatches, expected {}",
                                        receipt.sequence, recorded, expected));
                    dispatches += recorded;
                    if (!once)
                    {
                        TraceSceneBarriers(barrierTrace, receipt.sequence, data);
                    }
                    barriers += data.run.barriers.size();
                    observations += std::ranges::count_if(data.run.barriers, [](const auto& b)
                                                          { return b.capture.has_value(); });
                }
                receipt.graphDiagnostics = {};
                slot.emplace(std::move(receipt));
                if (record && copy)
                {
                    slot->counts = std::get<render::WorkCapturePair>(std::move(frame.workCapture));
                }
            }
            poll();
            const auto collected = elapsed();
            const auto selected = once ? (offset ? 1u : 0u) : count;
            Require(delivered == count &&
                        !session.InspectGeometryWork(view, request).outstandingGroups &&
                        copies == (copy ? 2u * selected : 0u),
                    "unsettled batch");
            if (offset)
            {
                std::cout << std::format("Scene cost {} {} {} {} {} {} {} {} {} {} {}\n", count,
                                         submitted, completed, collected, delivered, copies,
                                         dispatches, barriers, observations, resources, reuseWaits);
            }
        };
        run(0, kWarmup);
        run(kWarmup, kFrames);
        if (!barrierTrace.empty())
        {
            std::cout << barrierTrace;
        }
    }

    void CheckPublicDetailed(rhi::Device& device, const std::filesystem::path& shaders)
    {
        using Shot = viewer::CourtyardShot;
        const auto programs =
            viewer::SceneShaders::Load(shaders, true, render::GeometryWorkInspection::Detailed);
        CheckUndersizedCourtyard(device, programs.GetArtifacts());
        auto& queue = device.GetGraphicsQueue();
        for (auto shot : {Shot::Overview, Shot::Reverse, Shot::ReverseEdited})
        {
            auto scene = viewer::ViewerScene::CreateCourtyardForShot(shot);
            render::test::RunWorkSession(
                device, scene.GetScene(), programs.GetArtifacts(), kCourtyardStorageBytes,
                viewer::WorkOptions{render::GeometryWorkRequest{
                                        .inspection = render::GeometryWorkInspection::Detailed}}
                    .Budget(),
                [&](render::SceneSession& session)
                {
                    const auto frozen = render::test::CaptureFrustumInputs(session);
                    const auto geometry = render::test::CaptureDetailedInputs(session);
                    for (const auto capacity : {kMaps, 8u, 0u})
                    {
                        const std::array frames{SubmitDetailed(session, shot, capacity)};
                        WaitForScene(queue, frames.front().receipt);
                        std::cout << viewer::GetShotName(shot) << ' ';
                        CheckDeliveries(session, queue, frames, frozen, *geometry);
                    }
                    if (shot == Shot::Overview)
                    {
                        CheckWorkResources(device, session);
                        CheckAppendControl(device, session, frozen, *geometry);
                        const auto frame = viewer::Take(session.SubmitView(
                            {.view = CourtyardView(-0.5f, -10),
                             .includeGraphDiagnostics = true,
                             .geometryWork = render::GeometryWorkRequest{
                                 .inspection = render::GeometryWorkInspection::Detailed}}));
                        render::test::CheckDetailedGraph(frame, kInstances, kMaps, kMaps);
                        WaitForScene(queue, frame.publication);
                        const auto poll = session.Poll();
                        const auto& data =
                            std::get<render::GeometryWorkDetails>(poll.geometryWork.at(0).value);
                        Require(frame.raster.draws == kMaps &&
                                    data.statistics.testedInstances == kInstances &&
                                    !data.statistics.effectiveCount && data.list.size() == kMaps &&
                                    data.checks.size() == kMaps &&
                                    std::ranges::all_of(
                                        data.list, [](const auto& item)
                                        { return item == render::GeometryWorkItem{}; }) &&
                                    std::ranges::all_of(
                                        data.checks,
                                        [](const auto& check)
                                        {
                                            return check.status ==
                                                   render::GeometryWorkStatus::Unwritten;
                                        }),
                                "Public consumer modified the empty prefix tail");
                        std::cout << "Public courtyard all outside C=" << kMaps << " E=0\n";
                    }
                    if (shot == Shot::Reverse)
                    {
                        CheckDelayedCameras(scene, session, queue);
                    }
                });
        }
    }

    void CheckCulledCourtyard(rhi::Device& device, const std::filesystem::path& shaders,
                              const std::filesystem::path& testShaders)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard(0);
        const auto programs =
            viewer::SceneShaders::Load(shaders, true, render::GeometryWorkInspection::Statistics);
        const render::test::FixedWorkFixture work(device, testShaders);
        const auto a = CourtyardView(-0.5f, 0);
        const auto b = CourtyardView(3.5f, 0);
        const auto c = CourtyardView(-0.5f, -10);
        work.Run(
            courtyard.GetScene(), programs.GetArtifacts(), kCourtyardStorageBytes,
            {kTracedBytes, 2},
            [&](render::SceneSession& session)
            {
                const auto inputs = render::test::CaptureFrustumInputs(session);
                Require(inputs.instances.size() == kInstances && inputs.maps == kMaps,
                        "Incomplete courtyard");
                uint64_t sequence = 0;
                auto revision = inputs.revision;
                auto previousRevision = revision;
                const auto submit = [&](const render::SceneViewDesc& view,
                                        FixedWorkMode mode = FixedWorkMode::CompareFrustum,
                                        bool trace = false)
                {
                    const auto frame =
                        work.SubmitFrame(session, view, kInstances, kMaps, kMaps, mode, {},
                                         {.consume = trace, .traceLoads = trace});
                    const auto& receipt = frame.publication;
                    const auto& raster = frame.raster;
                    ++sequence;
                    Require(receipt.sequence == sequence && receipt.revision == revision &&
                                raster.triangles == 4'250,
                            "Camera motion must advance only the submission sequence");
                    if (sequence == 1)
                    {
                        Require(receipt.uploadBytes == 2'512 && raster.geometryUploads == 5 &&
                                    raster.geometryUploadBytes == 74664,
                                "Unexpected first residency");
                    }
                    else
                    {
                        const uint64_t edits = revision - previousRevision;
                        Require(receipt.uploadCounts == std::array<uint64_t, 4>{edits, 0, 0, 0} &&
                                    receipt.uploadBytes == edits * kInstanceUploadBytes &&
                                    !raster.geometryUploads && !raster.geometryUploadBytes &&
                                    !raster.geometryDirectoryBytes &&
                                    !raster.geometrySectionBytes && !raster.geometryPaddingBytes &&
                                    !raster.geometryClearBytes && !raster.geometryClearDispatches,
                                "Unexpected table or geometry upload");
                    }
                    previousRevision = revision;
                    return frame;
                };
                const auto single = [&](const render::SceneViewDesc& view,
                                        FixedWorkMode mode = FixedWorkMode::CompareFrustum)
                {
                    const bool trace = mode == FixedWorkMode::CompareFrustum;
                    const std::array frames{submit(view, mode, trace)};
                    auto results = work.Collect(session, frames);
                    if (trace)
                    {
                        Require(results.front().loads.size() == kMaps,
                                "Missing frustum load evidence");
                        LogLoads(results.front());
                    }
                    return std::move(results.front());
                };
                const auto checkA = [&](const auto& result)
                { CheckMembers(inputs, result, {0, 1, 2}, {0, 1, 2, 3, 4}); };
                const auto checkB = [&](const auto& result)
                { CheckMembers(inputs, result, {0, 5, 6}, {0, 14, 15, 16, 17}); };
                checkA(single(a));
                checkB(single(b));
                const auto outside = single(c);
                CheckMembers(inputs, outside, {}, {});
                Require(
                    outside.compact->testedInstances == kInstances &&
                        !outside.compact->effectiveCount &&
                        std::ranges::all_of(outside.loads, [](auto count) { return count == 0; }),
                    "GPU rejection must leave the entire list unread");
                checkA(single(a));

                // Keep all draws enabled so Consume really runs at E=0. Reuse a completely
                // populated list; even the first item is a plausible stale read.
                const auto retained = work.CreateList(kMaps);
                const auto trace = [&](bool initialize, render::test::ConsumptionFault fault)
                {
                    ++sequence;
                    return work.Observe(session, initialize ? a : c, kInstances, kMaps, kMaps,
                                        initialize ? FixedWorkMode::CompareAll
                                                   : FixedWorkMode::CompareFrustum,
                                        {.retained = retained,
                                         .preserve = !initialize,
                                         .consume = true,
                                         .traceLoads = true,
                                         .fault = fault});
                };
                using Fault = render::test::ConsumptionFault;
                const auto full = trace(true, Fault::None);
                render::test::CheckAllResult(inputs, full);
                for (const auto fault : {Fault::None, Fault::ExtraLoad})
                {
                    const auto empty = trace(false, fault);
                    Require(!empty.compact->effectiveCount &&
                                empty.compact->testedInstances == kInstances &&
                                empty.compact->list == full.compact->list &&
                                empty.loads.size() == kMaps,
                            "Empty frustum prefix lost its retained list");
                    if (fault == Fault::ExtraLoad)
                    {
                        CheckExtraLoad(empty, full.compact->list.front());
                    }
                    else
                    {
                        render::test::CheckLoadCounts(empty);
                    }
                }

                // No Poll or wait between the two submissions, and no retained color leases.
                const std::array frames{submit(a), submit(b)};
                Require(frames[0].publication.point.GetValue() <
                            frames[1].publication.point.GetValue(),
                        "Deferred camera submissions must have distinct points");
                auto pair = work.Collect(session, frames);
                checkA(pair[0]);
                checkB(pair[1]);
                Require(session.Poll().geometryWork.empty(), "Deferred result delivered twice");
                for (bool compact : {true, false})
                {
                    const auto swap = [&]
                    {
                        if (compact)
                        {
                            std::swap(pair[0].compact->list, pair[1].compact->list);
                        }
                        else
                        {
                            std::swap(pair[0].fixed, pair[1].fixed);
                        }
                    };
                    swap();
                    for (const auto& wrong : pair)
                    {
                        try
                        {
                            render::test::CheckFrustumResult(inputs, wrong);
                        }
                        catch (const std::runtime_error& error)
                        {
                            std::cout << "Expected swapped " << (compact ? "compact" : "fixed")
                                      << " failure: " << error.what() << '\n';
                            continue;
                        }
                        Require(false, "Swapped equal-length arrays escaped comparison");
                    }
                    swap();
                }
                for (const auto& view : {a, b, c})
                {
                    render::test::CheckFallbacks(inputs, single(view, FixedWorkMode::Fallbacks));
                }
                // Read the actual compact list in separate comparison submissions.
                const auto truncated = [&](const render::SceneViewDesc& view, uint32_t capacity)
                {
                    ++sequence;
                    return work.Observe(session, view, kInstances, kMaps, kMaps,
                                        FixedWorkMode::CompareFrustum,
                                        {.capacity = capacity, .consume = true});
                };
                checkA(truncated(a, 3));
                checkB(truncated(b, 0));
                CheckMembers(inputs, truncated(c, 0), {}, {});

                Require(courtyard.Select(courtyard.GetInstances()[1].id) &&
                            !courtyard.SetSelectedTranslation({12, 0.65f, -0.65f}),
                        "Could not move the ring plinth");
                ++revision;
                const auto edited = render::test::CaptureFrustumInputs(session);
                Require(edited.instances.size() == inputs.instances.size(),
                        "Changed instance count");
                for (size_t i = 0; i < inputs.instances.size(); ++i)
                {
                    const auto& old = inputs.instances[i];
                    const auto& now = edited.instances[i];
                    Require(old.first == now.first && old.base == now.base &&
                                old.sections == now.sections &&
                                (old.objectToWorld != now.objectToWorld) == (i == 1),
                            "Moving one instance changed an unrelated input");
                }
                CheckMembers(edited, single(a), {0, 2}, {0, 4});
                render::test::CheckFallbacks(edited, single(a, FixedWorkMode::Fallbacks));
            });
    }
}

int wmain(int argc, wchar_t** argv)
try
{
    using namespace origo;
    std::optional<rhi::AdapterRequest> requested;
    if (argc >= 6 && std::wstring_view(argv[argc - 2]) == L"--adapter")
    {
        std::string id;
        for (const auto ch : std::wstring_view(argv[argc - 1]))
        {
            core::Require(ch <= 0x7f, "expected an ASCII adapter ID");
            id.push_back(static_cast<char>(ch));
        }
        requested = rhi::ParseAdapterRequest(id);
        core::Require(requested.has_value(), "expected a UUID or luid:<16 hex digits>");
        argc -= 2;
    }
    core::Require((argc == 4 || argc == 5) && std::wstring_view(argv[argc - 1]) != L"--adapter",
                  "expected backend and shader paths, optionally followed by --adapter <id>");
    const std::wstring_view task = argv[3];
    const bool cost = task == L"--cost" || task == L"--check-cost";
    core::Require(argc == 4 || task == L"--bindings" || cost,
                  "Expected backend, scene shaders and test shaders, --bindings or --cost <mode>");
    const std::wstring_view backend = argv[1];
    core::Require(backend == L"vulkan" || backend == L"d3d12", "Unknown backend");
    auto instance = rhi::tests::Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    const rhi::BindlessDesc bindless{256, 8};
    auto selection = rhi::SelectAdapters(
        rhi::tests::Take(instance.EnumerateAdapters({.bindless = bindless})), requested);
    // The normal preference order can try several devices with a common UUID.
    // A measurement must identify exactly one physical adapter, even before filtering.
    if (requested && std::holds_alternative<rhi::AdapterUuid>(*requested))
    {
        const auto& uuid = std::get<rhi::AdapterUuid>(*requested);
        core::Require(std::ranges::count_if(selection.candidates, [&](const auto& candidate)
                                            { return candidate.adapter.deviceUuid == uuid; }) == 1,
                      "expected a unique adapter UUID");
    }
    auto device = rhi::tests::Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "courtyard work", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    if (requested)
    {
        viewer::Emit({{"event", "device"},
                      {"backend", backend == L"vulkan" ? "vulkan" : "d3d12"},
                      {"adapter", viewer::DescribeAdapter(device.GetAdapterInfo())}});
    }
    else
    {
        std::cout << device.GetAdapterInfo().name << '\n';
    }
    if (cost)
    {
        core::Require(argc == 5, "expected scene cost mode");
        const auto programs =
            viewer::SceneShaders::Load(argv[2], true, render::GeometryWorkInspection::Detailed);
        auto scene = viewer::ViewerScene::CreateCourtyardForShot(viewer::CourtyardShot::Overview);
        const render::GeometryWorkRequest detailed{.inspection =
                                                       render::GeometryWorkInspection::Detailed};
        render::test::RunWorkSession(
            device, scene.GetScene(), programs.GetArtifacts(), kCourtyardStorageBytes,
            viewer::WorkOptions{detailed}.Budget(), [&](render::SceneSession& session)
            { MeasureScene(device, session, argv[4], task == L"--check-cost"); });
        rhi::tests::Check(std::move(device).Shutdown());
        return 0;
    }
    if (std::wstring_view(argv[3]) == L"--bindings")
    {
        const auto programs =
            viewer::SceneShaders::Load(argv[2], true, render::GeometryWorkInspection::Detailed);
        viewer::test::CheckBindingInputs(device, programs.GetArtifacts(),
                                         argc == 5 ? argv[4] : L"");
        rhi::tests::Check(std::move(device).Shutdown());
        return 0;
    }
    CheckCourtyard(device, argv[2], argv[3]);
    CheckCulledCourtyard(device, argv[2], argv[3]);
    for (bool consume : {false, true})
    {
        CheckCapacities(device, argv[2], argv[3], consume);
    }
    CheckPublicStatistics(device, argv[2], argv[3]);
    CheckPublicDetailed(device, argv[2]);
    rhi::tests::Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
