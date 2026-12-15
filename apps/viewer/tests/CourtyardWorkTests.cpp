#include "../SceneShaders.h"
#include "../ViewerError.h"
#include "../ViewerScene.h"

#include <origo/core/Require.h>
#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/FrustumReference.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <iostream>
#include <numbers>

namespace
{
    using namespace origo;
    using core::Require;
    using render::test::FixedWorkMode;
    constexpr uint64_t kCourtyardStorageBytes = 74'944;
    constexpr uint64_t kCourtyardWorkBytes = 400;
    constexpr uint64_t kComparisonBytes = 2 * kCourtyardWorkBytes + 48;

    void CheckCourtyard(rhi::Device& device, const std::filesystem::path& shaders,
                        const std::filesystem::path& testShaders)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard();
        const auto instances = courtyard.GetInstances();
        const auto programs = viewer::SceneShaders::Load(shaders, true, true);
        const render::test::FixedWorkFixture work(device, testShaders);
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
        const auto echo = instances[7].id;
        const std::array probes{render::SceneProbeRequest{instances[4].id, 4},
                                render::SceneProbeRequest{echo, 4}};
        work.Run(scene, programs.GetArtifacts(), kCourtyardStorageBytes,
                 {.maxOutstandingBytes = kComparisonBytes},
                 [&](render::SceneSession& session)
                 {
                     render::SceneViewDesc view{.extent = {32, 24}};
                     work.CheckFrame(session, {view, 9, 25, expected});
                     work.CheckFrame(session, {view, 9, 25, expected}, FixedWorkMode::CompareAll);
                     view.worldToView[3].x = 2.0f;
                     work.CheckFrame(session, {view, 9, 25, expected, probes});
                     core::Require(!scene.SetMaterialOverride(echo, 4, {}),
                                   "Could not restore Echo material");
                     work.CheckFrame(session, {view, 9, 25, expected, probes});
                     core::Require(!scene.SetRasterEnabled(echo, false), "Could not disable Echo");
                     std::fill(expected.begin() + 18, expected.begin() + 24,
                               render::GeometryWorkItem{});
                     work.CheckFrame(session, {view, 9, 19, expected, probes});
                     work.CheckFrame(session, {view, 9, 19, expected, probes},
                                     FixedWorkMode::CompareAll);
                 });
    }

    void CheckCapacities(rhi::Device& device, const std::filesystem::path& shaders,
                         const std::filesystem::path& testShaders)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard(0);
        auto& scene = courtyard.GetScene();
        const auto instances = courtyard.GetInstances();
        const auto programs = viewer::SceneShaders::Load(shaders, true, true);
        const render::test::FixedWorkFixture work(device, testShaders);
        constexpr render::SceneViewDesc view{.extent = {32, 24}};
        constexpr uint32_t kAmber = 4;
        constexpr uint32_t kEcho = 7;
        constexpr uint64_t kRecordedEmptyBytes = 592;
        constexpr uint64_t kEightItemBytes = 576;
        const auto retained = work.CreateList(25);
        work.Run(
            scene, programs.GetArtifacts(), kCourtyardStorageBytes,
            {kRecordedEmptyBytes + kEightItemBytes, 2},
            [&](render::SceneSession& session)
            {
                const auto observe = [&](uint32_t draws, render::test::CompactOptions options,
                                         std::span<const render::GeometryWorkItem> previous = {})
                {
                    const auto inputs = render::test::CaptureFrustumInputs(session);
                    const std::array frame{work.SubmitFrame(
                        session, view, 9, 25, draws, FixedWorkMode::CompareAll, {}, options)};
                    auto results = work.Collect(session, frame);
                    const auto& result = results.front();
                    render::test::CheckAllResult(inputs, result, previous);
                    Require(result.compact->requestedCount == draws &&
                                result.publication.sequence == session.GetState().sequence,
                            "Stale courtyard demand");
                    return std::move(*results.front().compact);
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
                                return draws == 25 || (draws == 7 && (slot == 0 || slot == kAmber));
                            });
                        auto compact = observe(draws,
                                               {.capacity = 25,
                                                .retained = preserve ? retained : nullptr,
                                                .preserve = !previous.empty()},
                                               previous);
                        Require(compact.observedSequence == first + (draws == 25  ? 1
                                                                     : draws == 7 ? 2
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
                }
                observe(0, {.capacity = 0});
                observe(0, {.capacity = 0, .record = true});
                enable([](uint32_t slot) { return slot == kAmber || slot == kEcho; });
                for (const auto c : {0u, 1u, 6u, 8u, 11u, 12u, 13u})
                {
                    for (bool record : {false, true})
                    {
                        const auto compact = observe(12, {.capacity = c, .record = record});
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
                    }
                }
                observe(12, {.capacity = 8, .guard = true});
                observe(12, {.capacity = 8, .record = true, .guard = true});

                // Fill both the byte and group limits with different layouts before one Poll.
                const auto frozen = render::test::CaptureFrustumInputs(session);
                const std::array queued{
                    work.SubmitFrame(session, view, 9, 25, 12, FixedWorkMode::CompareAll, {},
                                     {.capacity = 0, .record = true}),
                    work.SubmitFrame(session, view, 9, 25, 12, FixedWorkMode::CompareAll, {},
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
        const auto programs = viewer::SceneShaders::Load(shaders, true, true);
        const FixedWorkFixture work(device, testShaders);
        const auto a = CourtyardView(-0.5f, 0);
        const auto b = CourtyardView(3.5f, 0);
        const auto c = CourtyardView(-0.5f, -10);
        auto courtyard = viewer::ViewerScene::CreateCourtyard(0);
        work.Run(
            courtyard.GetScene(), programs.GetArtifacts(), kCourtyardStorageBytes, {96, 2},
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
                    Require(stats.testedInstances == 9 && stats.passedInstances == 3 &&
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
                                !frame.raster.geometryClearBytes && frame.raster.draws == 25,
                            "Statistics lost a group or changed direct rendering");
                    const auto stats =
                        CheckStatisticsResult(queue, frame, ready.geometryWork.front());
                    Require(stats.testedInstances == 9 && stats.passedInstances == passed &&
                                stats.requestedCount == requested,
                            "Unexpected courtyard statistics");
                };
                single(c, {.capacity = 0}, 0, 0);
                single(c, {}, 0, 0);
                single(a, {.frustumCulling = false}, 9, 25);
                single(a, {.frustumCulling = false, .capacity = 8}, 9, 25);
                single(a, {.frustumCulling = false, .capacity = 0}, 9, 25);
                single(a, {.capacity = 3}, 3, 5);
                single(b, {.capacity = 0}, 3, 5);
                Require(courtyard.Select(courtyard.GetInstances()[1].id) &&
                            !courtyard.SetSelectedTranslation({12, 0.65f, -0.65f}),
                        "Could not edit courtyard");
                single(a, {}, 2, 2, 112);
            });
    }

    void CheckCulledCourtyard(rhi::Device& device, const std::filesystem::path& shaders,
                              const std::filesystem::path& testShaders)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard(0);
        const auto programs = viewer::SceneShaders::Load(shaders, true, true);
        const render::test::FixedWorkFixture work(device, testShaders);
        const auto a = CourtyardView(-0.5f, 0);
        const auto b = CourtyardView(3.5f, 0);
        const auto c = CourtyardView(-0.5f, -10);
        work.Run(
            courtyard.GetScene(), programs.GetArtifacts(), kCourtyardStorageBytes,
            {2 * kComparisonBytes, 2},
            [&](render::SceneSession& session)
            {
                const auto inputs = render::test::CaptureFrustumInputs(session);
                Require(inputs.instances.size() == 9 && inputs.maps == 25, "Incomplete courtyard");
                uint64_t sequence = 0;
                auto revision = inputs.revision;
                auto previousRevision = revision;
                const auto submit = [&](const render::SceneViewDesc& view,
                                        FixedWorkMode mode = FixedWorkMode::CompareFrustum)
                {
                    const auto frame = work.SubmitFrame(session, view, 9, 25, 25, mode);
                    const auto& receipt = frame.publication;
                    const auto& raster = frame.raster;
                    ++sequence;
                    Require(receipt.sequence == sequence && receipt.revision == revision,
                            "Camera motion must advance only the submission sequence");
                    if (sequence == 1)
                    {
                        Require(receipt.uploadBytes == 2512 && raster.geometryUploads == 5 &&
                                    raster.geometryUploadBytes == 74664,
                                "Unexpected first residency");
                    }
                    else
                    {
                        const uint64_t edits = revision - previousRevision;
                        Require(receipt.uploadCounts == std::array<uint64_t, 4>{edits, 0, 0, 0} &&
                                    receipt.uploadBytes == edits * 112 && !raster.geometryUploads &&
                                    !raster.geometryUploadBytes && !raster.geometryDirectoryBytes &&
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
                    const std::array frames{submit(view, mode)};
                    auto results = work.Collect(session, frames);
                    return std::move(results.front());
                };
                const auto checkA = [&](const auto& result)
                { CheckMembers(inputs, result, {0, 1, 2}, {0, 1, 2, 3, 4}); };
                const auto checkB = [&](const auto& result)
                { CheckMembers(inputs, result, {0, 5, 6}, {0, 14, 15, 16, 17}); };
                checkA(single(a));
                checkB(single(b));
                CheckMembers(inputs, single(c), {}, {});
                checkA(single(a));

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
                    return work.Observe(session, view, 9, 25, 25, FixedWorkMode::CompareFrustum,
                                        {.capacity = capacity});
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
    core::Require(argc == 4, "Expected backend, scene shaders and test shaders");
    const std::wstring_view backend = argv[1];
    core::Require(backend == L"vulkan" || backend == L"d3d12", "Unknown backend");
    auto instance = rhi::tests::Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    const rhi::BindlessDesc bindless{256, 8};
    auto selection =
        rhi::SelectAdapters(rhi::tests::Take(instance.EnumerateAdapters({.bindless = bindless})));
    auto device = rhi::tests::Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "courtyard work", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    std::cout << device.GetAdapterInfo().name << '\n';
    CheckCourtyard(device, argv[2], argv[3]);
    CheckCulledCourtyard(device, argv[2], argv[3]);
    CheckCapacities(device, argv[2], argv[3]);
    CheckPublicStatistics(device, argv[2], argv[3]);
    rhi::tests::Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
