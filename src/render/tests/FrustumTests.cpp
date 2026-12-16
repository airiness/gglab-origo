#include "FrustumTests.h"
#include "CompactWorkTests.h"

#include "consumer/SceneTestSupport.h"

#include <origo/render/test/FrustumReference.h>
#include <origo/render/test/WorkBudget.h>

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <random>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        constexpr uint32_t kSections = 2;

        void CheckBlockOrdering()
        {
            constexpr GeometryWorkItem a0{0, 0, 3, 4};
            constexpr GeometryWorkItem a1{0, 1, 3, 4};
            constexpr GeometryWorkItem b{1, 0, 7, 2};
            constexpr GeometryWorkItem hole{};
            constexpr std::array expected{a0, a1, b};
            CheckCompactBlocks(expected, expected);
            CheckCompactBlocks(expected, std::array{b, a0, a1, hole});
            const auto reject = [&](std::string_view name, const auto& list)
            {
                try
                {
                    CheckCompactBlocks(expected, list);
                }
                catch (const std::runtime_error& error)
                {
                    std::cout << "Expected compact failure (" << name << "): " << error.what()
                              << '\n';
                    return;
                }
                Require(false, "An invalid compact block escaped verification");
            };
            reject("interleaved", std::array{a0, b, a1});
            reject("reversed", std::array{a1, a0, b});
            reject("duplicate", std::array{b, b, a0});
            reject("missing", std::array{a0, a1});
            reject("instance generation", std::array{a0, a1, GeometryWorkItem{1, 0, 8, 2}});
            reject("geometry generation", std::array{a0, GeometryWorkItem{0, 1, 3, 5}, b});
            reject("hole", std::array{a0, hole, b});
            reject("tail", std::array{a0, a1, b, a0});
        }

        glm::mat4 Translate(float x, float y, float z)
        {
            glm::mat4 matrix(1);
            matrix[3] = {x, y, z, 1};
            return matrix;
        }

        GeometryId AddBox(RenderScene& scene, MaterialId material, glm::vec3 low, glm::vec3 high)
        {
            const std::array sections{GeometrySection{0, 1, material},
                                      GeometrySection{1, 1, material}};
            const std::array vertices{low, glm::vec3{high.x, low.y, low.z}, high,
                                      glm::vec3{low.x, high.y, high.z}};
            const std::array indices{0u, 1u, 2u, 0u, 2u, 3u};
            return Take(scene.CreateGeometry({4, 2, low, high, sections}, {vertices, indices}),
                        "Could not create the frustum geometry");
        }

        void CheckPlanes(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
        {
            constexpr SceneViewDesc view{.nearPlaneMeters = 1, .extent = {32, 32}};
            constexpr uint32_t kCapacity = 24;
            constexpr uint32_t kMaps = kCapacity * kSections;
            auto scene = Take(RenderScene::Create({kCapacity, 2, 1, kMaps}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto box = AddBox(scene, material, glm::vec3(-1), glm::vec3(1));
            const auto plate = AddBox(scene, material, {-10, -1, 0}, {10, 1, 0});
            std::vector<GeometryWorkItem> expected;
            const auto add = [&](GeometryId geometry, const glm::mat4& matrix, bool keep)
            {
                const auto id = Take(scene.CreateInstance({geometry, matrix}), "Create instance");
                for (uint32_t i = 0; i < kSections; ++i)
                {
                    const GeometryWorkItem item{id.GetSlot(), i, id.GetGeneration(),
                                                geometry.GetGeneration()};
                    expected.push_back(keep ? item : GeometryWorkItem{});
                }
            };
            // With a unit box the side maxima are 4 + 1 + 1 - |offset|.
            // Near at depth one gives a maximum of -center.z.
            for (float delta : {0.0f, 0.5f, -0.5f})
            {
                const float offset = 6 + delta;
                add(box, Translate(-offset, 0, -4), delta <= 0);
                add(box, Translate(offset, 0, -4), delta <= 0);
                add(box, Translate(0, -offset, -4), delta <= 0);
                add(box, Translate(0, offset, -4), delta <= 0);
                add(box, Translate(0, 0, delta), delta <= 0);
            }
            for (float t : {4.25f, 4.5f, 5.0f})
            {
                auto strip = Translate(t, 0, -4);
                strip[0] = {1, 0, -1, 0};
                strip[2] = {0.25f, 0, 0.25f, 0};
                // D - x = 4 - t - 0.5 v, independent of the long axis.
                const float maximum = 4.5f - t;
                std::cout << "Strip t=" << t << " right maximum=" << maximum << '\n';
                add(box, strip, maximum >= 0);
            }
            add(box, Translate(0, 0, -0.5f), true); // Eye inside
            add(box, Translate(0, 0, 3), false);
            add(box, Translate(1.5f, 0, -0.5f), true); // Crosses the eye plane
            add(box, Translate(0, 0, -1e30f), true);
            add(plate, Translate(0, 0, -4), true); // No corner is in the frustum
            add(plate, Translate(16, 0, -4), false);
            Require(expected.size() == kMaps, "Missing frustum cases");
            work.Run(scene, shaders, 1024, {WorkBudget{kMaps, kMaps}.ComparisonBytes()},
                     [&](SceneSession& session)
                     {
                         work.CheckFrame(session, {view, kCapacity, kMaps, expected},
                                         FixedWorkMode::CompareFrustum);
                         const auto inputs = CaptureFrustumInputs(session);
                         CheckFallbacks(inputs, work.Observe(session, view, kCapacity, kMaps, kMaps,
                                                             FixedWorkMode::Fallbacks));
                     });
        }

        void CheckRandomBoxes(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
        {
            constexpr uint32_t kSeed = 0x41c011;
            constexpr uint32_t kCount = 257;
            constexpr uint32_t kCapacity = kCount + 1;
            constexpr uint32_t kMaps = kCapacity * kSections;
            auto scene = Take(RenderScene::Create({kCapacity, 2, 1, kMaps}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto box = AddBox(scene, material, {-1.25f, -2, -0.25f}, {1, 0.75f, 1.5f});
            std::mt19937 generator(kSeed);
            const auto sample = [&] { return static_cast<float>(generator() >> 8) * 0x1p-24f; };
            for (uint32_t i = 0; i < kCount - 1; ++i)
            {
                // A triangular linear part guarantees invertibility with either handedness.
                glm::mat4 matrix(1);
                matrix[0].x = (i % 2 ? -1 : 1) * (0.125f + 2 * sample());
                matrix[1] = {sample() - 0.5f, 0.25f + sample(), 0, 0};
                matrix[2] = {2 * sample() - 1, sample() - 0.5f, 0.5f + 3 * sample(), 0};
                matrix[3] = {40 * sample() - 20, 32 * sample() - 16, 30 * sample() - 24, 1};
                Take(scene.CreateInstance({box, matrix}), "Create random instance");
            }
            const auto unit = AddBox(scene, material, glm::vec3(-1), glm::vec3(1));
            Take(scene.CreateInstance({unit, Translate(6 + 0x1p-17f, 0, -4)}),
                 "Create boundary case");
            Take(scene.CreateInstance({unit, Translate(0, 0, -4), false}), "Create disabled hole");

            work.Run(
                scene, shaders, 1024, {WorkBudget{kMaps, kMaps}.ComparisonBytes()},
                [&](SceneSession& session)
                {
                    const auto inputs = CaptureFrustumInputs(session);
                    Require(inputs.instances.size() == kCount, "Unexpected enabled instances");
                    for (const auto extent : {rhi::Extent2D{32, 32}, {48, 24}, {24, 48}})
                    {
                        SceneViewDesc view{.extent = extent};
                        if (extent.width != extent.height)
                        {
                            view.verticalFovRadians = std::numbers::pi_v<float> / 3;
                            view.worldToView = Translate(-1, 2, -3);
                            view.worldToView[0] = {0.8f, 0, 0.6f, 0};
                            view.worldToView[2] = {-0.6f, 0, 0.8f, 0};
                        }
                        const auto observe = [&](FixedWorkMode mode)
                        {
                            return work.Observe(session, view, kCapacity, kMaps, kCount * kSections,
                                                mode);
                        };
                        const auto result = observe(FixedWorkMode::CompareFrustum);
                        if (extent.width == extent.height)
                        {
                            const auto empty =
                                work.Observe(session, view, kCapacity, kMaps, kCount * kSections,
                                             FixedWorkMode::CompareFrustum, {.capacity = 0});
                            CheckFrustumResult(inputs, empty, {}, kSeed);
                        }
                        const auto replay = observe(FixedWorkMode::Fallbacks);
                        Require(replay.worldToClip == result.worldToClip,
                                "Diagnostic projection changed");
                        CheckFallbacks(inputs, replay, {}, kSeed);
                        const auto report = CheckFrustumResult(inputs, result, {}, kSeed);
                        Require(
                            report.rejected && !report.retained.empty() &&
                                (extent.width != extent.height || report.uncertain),
                            "Random coverage must exercise both decisions and the boundary band");
                    }
                });
        }

        void CheckWorkGroups(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
        {
            constexpr uint32_t kCapacity = 131;
            constexpr uint32_t kMaps = kCapacity * kSections;
            constexpr SceneViewDesc view{.verticalFovRadians = std::numbers::pi_v<float> / 3,
                                         .extent = {32, 32}};
            auto scene = Take(RenderScene::Create({kCapacity, 1, 1, kMaps}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto box = AddBox(scene, material, {0, -1, 0}, {1, 0, 0});
            std::array<InstanceId, kCapacity> ids{};
            for (uint32_t i = 0; i < kCapacity; ++i)
            {
                ids[i] =
                    Take(scene.CreateInstance({box, glm::mat4(1), i % 11 != 0}), "Create instance");
            }
            Require(!scene.DestroyInstance(ids[0]), "Could not leave slot zero empty");
            work.Run(scene, shaders, 1024, {WorkBudget{kMaps, kMaps, kCapacity}.ComparisonBytes()},
                     [&](SceneSession& session)
                     {
                         for (uint32_t round = 0; round < 5; ++round)
                         {
                             const bool reverse = round % 2 != 0;
                             const bool rejectAll = round == 4;
                             std::vector<uint32_t> expected;
                             std::vector<uint32_t> fallbacks;
                             for (uint32_t i = 1; i < kCapacity; ++i)
                             {
                                 const uint32_t source = reverse ? kCapacity - i : i;
                                 const bool extreme = !rejectAll && source == 1;
                                 const bool visible = !rejectAll && source % 3 != 0;
                                 auto matrix = Translate(visible ? 0.0f : -10.0f, 1, -4);
                                 if (extreme)
                                 {
                                     matrix = Translate(-10, 1.1e38f, -4);
                                     matrix[1].y = 1.1e38f;
                                     fallbacks.push_back(i);
                                 }
                                 Require(!scene.SetTransform(ids[i], matrix),
                                         "Could not exchange instance layout");
                                 if (i % 11 && visible)
                                 {
                                     expected.push_back(i);
                                 }
                             }
                             const auto inputs = CaptureFrustumInputs(session);
                             const auto draws =
                                 static_cast<uint32_t>(inputs.instances.size()) * kSections;
                             const auto result = work.Observe(session, view, kCapacity, kMaps,
                                                              draws, FixedWorkMode::CompareFrustum);
                             const auto report = CheckFrustumResult(inputs, result, fallbacks);
                             if (!round)
                             {
                                 work.CheckStatistics(session, view, {.capacity = 7}, fallbacks);
                                 const auto compact =
                                     work.Observe(session, view, kCapacity, kMaps, draws,
                                                  FixedWorkMode::CompareFrustum, {.capacity = 7});
                                 CheckFrustumResult(inputs, compact, fallbacks);
                                 const auto recorded =
                                     work.Observe(session, view, kCapacity, kMaps, draws,
                                                  FixedWorkMode::CompareFrustum,
                                                  {.capacity = 7, .record = true});
                                 CheckFrustumResult(inputs, recorded, fallbacks);
                             }
                             Require(report.retained == expected && !report.uncertain,
                                     "Unexpected multi-group membership");
                             std::cout
                                 << "Multi-group round=" << round << " reversed=" << reverse
                                 << " fallbackSlot=" << (fallbacks.empty() ? 0 : fallbacks.front())
                                 << '\n';
                         }
                     });
        }

        struct Box
        {
            glm::vec3 low;
            glm::vec3 high;
            glm::mat4 transform;
        };

        std::array<FrustumPlanes, 2>
        CheckPair(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work,
                  const SceneViewDesc& view, const Box& first, const Box& second,
                  const std::vector<uint32_t>& retained, const std::vector<uint32_t>& fallbacks,
                  bool swapPlanes = false)
        {
            constexpr uint32_t kMaps = 2 * kSections;
            auto scene = Take(RenderScene::Create({2, 2, 1, kMaps}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto mesh = AddBox(scene, material, first.low, first.high);
            const auto control = first.low == second.low && first.high == second.high
                                     ? mesh
                                     : AddBox(scene, material, second.low, second.high);
            const auto subject =
                Take(scene.CreateInstance({mesh, first.transform}), "Create numeric case");
            const auto comparison =
                Take(scene.CreateInstance({control, second.transform}), "Create numeric control");
            std::array<FrustumPlanes, 2> planes{};
            work.Run(
                scene, shaders, 1024, {WorkBudget{kMaps, kMaps}.ConsumptionBytes()},
                [&](SceneSession& session)
                {
                    const auto inputs = CaptureFrustumInputs(session);
                    const auto observe = [&](FixedWorkMode mode)
                    { return work.Observe(session, view, 2, kMaps, kMaps, mode); };
                    const auto result = observe(FixedWorkMode::CompareFrustum);
                    const auto replay = observe(FixedWorkMode::Fallbacks);
                    Require(result.worldToClip == replay.worldToClip,
                            "Diagnostic projection changed");
                    const auto& items = result.fixed;
                    std::cout << "Numeric pair scene=" << inputs.sceneId
                              << " uninstrumented generations:";
                    for (const auto& item : items)
                    {
                        std::cout << ' ' << item.instanceGeneration;
                    }
                    std::cout << '\n';
                    CheckFallbacks(inputs, replay, fallbacks);
                    const auto report = CheckFrustumResult(inputs, result, fallbacks);
                    Require(report.retained == retained ||
                                (report.uncertain == 1 && retained == std::vector{0u, 1u} &&
                                 report.retained == std::vector{0u}),
                            "Unexpected numeric pair membership");
                    if (!fallbacks.empty())
                    {
                        for (auto c : {0u, 1u, kMaps})
                        {
                            const auto recorded = work.Observe(session, view, 2, kMaps, kMaps,
                                                               FixedWorkMode::CompareFrustum,
                                                               {.capacity = c, .record = true});
                            CheckFrustumResult(inputs, recorded, fallbacks);
                        }
                        std::vector<GeometryWorkItem> all;
                        for (const auto& instance : inputs.instances)
                        {
                            auto item = instance.first;
                            all.push_back(item);
                            ++item.sectionIndex;
                            all.push_back(item);
                        }
                        work.CheckFrame(session, {view, 2, kMaps, all}, FixedWorkMode::CompareAll);
                    }
                    if (swapPlanes)
                    {
                        const auto swapped = observe(FixedWorkMode::TopFirst);
                        Require(swapped.worldToClip == result.worldToClip &&
                                    CheckFrustumResult(inputs, swapped, fallbacks).retained ==
                                        retained,
                                "Reversing left and top changed the decision");
                    }
                    for (size_t i = 0; i < planes.size(); ++i)
                    {
                        planes[i] = EvaluateCorners(inputs.instances.at(i), result.worldToClip);
                    }
                    if (!fallbacks.empty())
                    {
                        // Isolate the ordinary control: the pair's aggregate cannot attribute
                        // the fallback when both instances pass.
                        Require(!scene.SetRasterEnabled(subject, false),
                                "Could not isolate control");
                        const auto ordinary = CaptureFrustumInputs(session);
                        const auto single = work.Observe(session, view, 2, kMaps, kSections,
                                                         FixedWorkMode::CompareFrustum);
                        CheckFrustumResult(ordinary, single);
                        work.CheckStatistics(session, view);
                        if (swapPlanes)
                        {
                            Require(!scene.SetRasterEnabled(comparison, false) &&
                                        !scene.SetRasterEnabled(subject, true),
                                    "Could not isolate extreme instance");
                            for (const auto capacity : {kMaps, 0u})
                            {
                                const auto stats = work.CheckStatistics(
                                    session, view, {.capacity = capacity}, fallbacks);
                                Require(
                                    stats.testedInstances == 1 && stats.passedInstances == 1 &&
                                        stats.numericFallbacks == 1 &&
                                        stats.requestedCount == kSections,
                                    "Scale overflow must count once, even when fully truncated");
                                const auto isolated = CaptureFrustumInputs(session);
                                const auto actual =
                                    work.Observe(session, view, 2, kMaps, kSections,
                                                 FixedWorkMode::CompareFrustum,
                                                 {.capacity = capacity, .consume = true});
                                CheckFrustumResult(isolated, actual, fallbacks);
                            }
                            work.CheckStatistics(session, view, {.frustumCulling = false});
                        }
                    }
                });
            return planes;
        }

        void CheckRightMargin(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
        {
            constexpr SceneViewDesc view{.extent = {32, 32}};
            constexpr float kDelta = 0x1p-14f;
            const auto box = [](float delta)
            { return Box{glm::vec3(-1), glm::vec3(1), Translate(6 + delta, 0, -4)}; };
            const auto pair = CheckPair(shaders, work, view, box(kDelta), box(0), {1}, {});
            const auto& outside = pair[0];
            Require(outside.maximum[1] == -kDelta &&
                        outside.margin[1] == 32 * 0x1p-24 * (12.0 + kDelta) &&
                        outside.maximum[1] < -2 * outside.margin[1] && pair[1].maximum[1] == 0,
                    "Expected an unambiguous right rejection next to a tangent box");
            std::cout << "Right edge: maximum=" << outside.maximum[1]
                      << " margin=" << outside.margin[1] << " tangent=" << pair[1].maximum[1]
                      << '\n';
        }

        void CheckLargeCoordinates(const SceneShaderArtifacts& shaders,
                                   const FixedWorkFixture& work)
        {
            constexpr float kCamera = 1'000'000;
            constexpr float kObject = kCamera + 5;
            constexpr float kDepth = 4.015625f;
            constexpr float kHalfWidth = 0.9921875f;
            // Specify every binary32 rounding explicitly, independently of GPU contraction.
            const auto round = [](double value) { return double(static_cast<float>(value)); };
            const double exact = kHalfWidth + (double(kCamera) - kObject + kDepth);
            const double plane =
                round(kHalfWidth + round(round(-double(kObject) + kDepth) + kCamera));
            const double vertex =
                round(kDepth - round(round(double(kObject) - kHalfWidth) - kCamera));
            Require(exact == 0.0078125 && plane == -0.0078125 && vertex == 0.015625,
                    "The large-world sign reversal was not reproduced");
            std::cout << "Million: exact=" << exact << " plane=" << plane << " vertex=" << vertex
                      << '\n';
            for (float camera : {kCamera, 0.0f})
            {
                const SceneViewDesc view{.worldToView = Translate(-camera, 0, 0),
                                         .extent = {32, 32}};
                const auto plate = [&](float offset)
                {
                    return Box{{-kHalfWidth, -1, 0},
                               {kHalfWidth, 1, 0},
                               Translate(camera + offset, 0, -kDepth)};
                };
                const auto retained = camera == 0 ? std::vector{0u} : std::vector{0u, 1u};
                const auto pair = CheckPair(shaders, work, view, plate(5), plate(6), retained, {});
                Require(pair[0].maximum[1] == exact && pair[1].maximum[1] == exact - 1 &&
                            (camera == 0 || plane > -pair[0].margin[1]),
                        "The encoded projection did not reproduce the plate example");
                std::cout << "Plate camera=" << camera << " right margin=" << pair[0].margin[1]
                          << '\n';
            }
        }

        void CheckScaleOverflow(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
        {
            constexpr SceneViewDesc view{.verticalFovRadians = std::numbers::pi_v<float> / 3,
                                         .extent = {32, 32}};
            const auto box = [](float s)
            {
                auto transform = Translate(-10, s, -4);
                transform[1].y = s;
                return Box{{0, -1, 0}, {1, 0, 0}, transform};
            };
            const auto pair = CheckPair(shaders, work, view, box(1.1e38f), box(1), {0}, {0}, true);
            const auto& large = pair[0];
            const double scale = large.margin[3] / (32 * 0x1p-24);
            Require(
                large.maximum[0] == pair[1].maximum[0] && large.maximum[0] < -2 * large.margin[0] &&
                    large.maximum[2] < std::numeric_limits<float>::max() &&
                    scale > std::numeric_limits<float>::max() && large.margin[2] == large.margin[3],
                "Expected a clear left rejection and an overflowing vertical scale");
            std::cout << "Overflow: left=" << large.maximum[0] << " vertical scale=" << scale
                      << " left/top and top/left retained only the extreme instance\n";

            // A zero support component masks an overflowing q.z in the scale alone.
            // Both boxes project identically, but the extreme shear cannot be trusted.
            auto shear = box(1);
            shear.transform[2].y = 2e38f;
            const auto flat = CheckPair(shaders, work, view, shear, box(1), {0}, {0});
            Require(flat[0].maximum == flat[1].maximum && flat[0].margin == flat[1].margin,
                    "The shear must affect only the zero-extent axis");
            std::cout << "Zero extent: finite scale, guarded pullback overflow\n";
        }

        void CheckIntermediateUnderflow(const SceneShaderArtifacts& shaders,
                                        const FixedWorkFixture& work)
        {
            constexpr SceneViewDesc view{.extent = {32, 32}};
            const auto box = [](float t)
            {
                auto transform = Translate(-2.25f, 0, -2);
                transform[0] = {1.5f * t, 0, t, 0};
                return Box{{0, -0.25f, 0}, {1 / t, 0.25f, 0}, transform};
            };
            const auto extreme = box(0x1p-126f);
            const auto pair = CheckPair(shaders, work, view, extreme, box(1), {0, 1}, {0});
            const double coefficient = double(extreme.transform[0].x) - extreme.transform[0].z;
            const double flushed = double(extreme.transform[3].x) - extreme.transform[3].z;
            const std::array expected{0.25, 4.25, 2.25, 2.25, 2.0 - view.nearPlaneMeters};
            Require(coefficient == 0x1p-127 && flushed == -0.25 &&
                        coefficient * extreme.high.x + flushed == expected[0] &&
                        pair[0].maximum == expected && pair[1].maximum == expected &&
                        pair[0].margin == pair[1].margin &&
                        pair[0].margin[0] == 6.75 * 32 * 0x1p-24,
                    "Equivalent boxes must have identical homogeneous maxima and margins");
            std::cout << "Underflow: q.x=2^-127 left=" << expected[0] << " flushed=" << flushed
                      << " margin=" << pair[0].margin[0]
                      << " input-range fallback only on the extreme instance\n";
        }
    }

    void CheckFrustum(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
    {
        CheckBlockOrdering();
        CheckCompactCapacity(shaders, work);
        CheckPlanes(shaders, work);
        CheckRandomBoxes(shaders, work);
        CheckRightMargin(shaders, work);
        CheckLargeCoordinates(shaders, work);
        CheckScaleOverflow(shaders, work);
        CheckIntermediateUnderflow(shaders, work);
        CheckWorkGroups(shaders, work);
    }
}
