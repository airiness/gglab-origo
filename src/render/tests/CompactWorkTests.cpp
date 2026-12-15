#include "CompactWorkTests.h"

#include "consumer/SceneTestSupport.h"
#include "shaders/FixedWorkLayout.h"

#include <origo/render/test/FrustumReference.h>

#include <algorithm>
#include <array>
#include <bit>
#include <iostream>
#include <string>

namespace origo::render::test
{
    namespace
    {
        using core::Require;

        glm::mat4 Place(float x = 0)
        {
            glm::mat4 matrix(1);
            matrix[3] = {x, 0, -4, 1};
            return matrix;
        }

        GeometryId AddSections(RenderScene& scene, MaterialId material, uint32_t count)
        {
            const std::array positions{glm::vec3{-1, -1, 0}, glm::vec3{1, -1, 0},
                                       glm::vec3{0, 1, 0}};
            std::vector<uint32_t> indices;
            std::vector<GeometrySection> sections;
            for (uint32_t i = 0; i < count; ++i)
            {
                indices.insert(indices.end(), {0, 1, 2});
                sections.push_back({i, 1, material});
            }
            return Take(scene.CreateGeometry({3, count, {-1, -1, 0}, {1, 1, 0}, sections},
                                             {positions, indices}),
                        "Create sectioned triangle");
        }

        void CheckOutputCapacity(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work,
                                 uint32_t instances, uint32_t sections, std::string& failures)
        {
            constexpr SceneViewDesc view{.extent = {32, 32}};
            const uint32_t maps = instances * sections;
            auto scene = Take(RenderScene::Create({instances, 1, 1, maps}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto mesh = AddSections(scene, material, sections);
            std::vector<GeometryWorkItem> expected;
            for (uint32_t i = 0; i < instances; ++i)
            {
                const auto id =
                    Take(scene.CreateInstance({mesh, Place()}), "Create visible instance");
                for (uint32_t s = 0; s < sections; ++s)
                {
                    expected.push_back({id.GetSlot(), s, id.GetGeneration(), mesh.GetGeneration()});
                }
            }
            work.Run(
                scene, shaders, 2048, {maps * 32ull + 48 + 16ull * instances},
                [&](SceneSession& session)
                {
                    for (const auto mode :
                         {FixedWorkMode::CompareAll, FixedWorkMode::CompareFrustum})
                    {
                        const auto result =
                            work.Observe(session, view, instances, maps, maps, mode);
                        const auto& compact = result.compact.value();
                        const auto& list = compact.list;
                        const auto& last = list.at(maps - 1);
                        std::cout << "Output " << instances << 'x' << sections
                                  << " cull=" << (mode == FixedWorkMode::CompareFrustum)
                                  << " R/E/D/overflow=" << compact.requestedCount << '/'
                                  << compact.effectiveCount << '/' << compact.droppedCount << '/'
                                  << compact.overflow << " valid="
                                  << std::ranges::count_if(list, [](auto item)
                                                           { return item.instanceGeneration != 0; })
                                  << " last=" << last.instanceSlot << ':' << last.sectionIndex
                                  << ':' << last.instanceGeneration << ':'
                                  << last.geometryGeneration << '\n';
                        Require(result.fixed == expected,
                                "Wrong fixed output for visible instances");
                        try
                        {
                            CheckCompactWork(result, expected, instances, 0, true);
                        }
                        catch (const std::runtime_error& error)
                        {
                            // Keep the first difference from each independent full-capacity case.
                            failures += std::string(error.what()) + '\n';
                            continue;
                        }
                        Require(last.sectionIndex == sections - 1 &&
                                    list[maps - 2].instanceSlot == last.instanceSlot,
                                "Last section must finish the final block");
                    }
                    if (instances == 65 && failures.empty())
                    {
                        const auto inputs = CaptureFrustumInputs(session);
                        for (const auto c : {0u, 1u, 63u, 64u, 65u, 127u, 128u, 129u, 130u})
                        {
                            for (const bool record : {false, true})
                            {
                                const auto result =
                                    work.Observe(session, view, instances, maps, maps,
                                                 FixedWorkMode::CompareFrustum,
                                                 {.capacity = c, .record = record});
                                CheckFrustumResult(inputs, result);
                                const auto& compact = *result.compact;
                                Require(compact.requestedCount == maps &&
                                            compact.effectiveCount == c &&
                                            (!c || compact.list.back().sectionIndex == (c - 1) % 2),
                                        "Unexpected last block across a group boundary");
                            }
                        }
                    }
                });
        }

        using Items = std::vector<GeometryWorkItem>;

        template <typename Check> void ExpectFailure(std::string_view name, Check check)
        {
            try
            {
                check();
            }
            catch (const std::runtime_error& error)
            {
                std::cout << "Expected " << name << " failure: " << error.what() << '\n';
                return;
            }
            Require(false, "Corrupt work accepted");
        }

        void CheckTwoBlocks()
        {
            Items blocks;
            for (auto slot : {4u, 7u})
            {
                for (uint32_t s = 0; s < 6; ++s)
                {
                    blocks.push_back({slot, s, 1, 1});
                }
            }
            unsigned subsets = 0;
            unsigned accepted = 0;
            for (unsigned mask = 0; mask < 4096; ++mask)
            {
                if (std::popcount(mask) != 8)
                {
                    continue;
                }
                ++subsets;
                Items subset;
                for (unsigned i = 0; i < 12; ++i)
                {
                    if (mask & (1u << i))
                    {
                        subset.push_back(blocks[i]);
                    }
                }
                // Test both block orders for this subset.
                bool legal = false;
                for (int i = 0; i < 2; ++i)
                {
                    try
                    {
                        CheckCompactPrefix(blocks, subset);
                        legal = true;
                    }
                    catch (const std::runtime_error&)
                    {
                    }
                    std::ranges::stable_partition(subset,
                                                  [](auto item) { return item.instanceSlot == 7; });
                }
                accepted += legal;
            }
            Require(subsets == 495 && accepted == 2, "Wrong legal eight-item subsets");
            std::cout << "Two blocks: subsets=" << subsets << " legal=" << accepted << '\n';
            const auto reject = [&](std::string_view name, Items prefix)
            { ExpectFailure(name, [&] { CheckCompactPrefix(blocks, prefix); }); };
            Items prefix(blocks.begin(), blocks.begin() + 8);
            auto bad = prefix;
            std::copy_n(blocks.begin() + 6, 4, bad.begin() + 4);
            reject("four from each", bad);
            bad = prefix;
            std::swap(bad[6], bad[7]);
            reject("reversed suffix", bad);
            bad[6] = bad[7];
            reject("duplicate section", bad);
            bad[7] = {};
            reject("prefix hole", bad);
            bad = prefix;
            ++bad[7].geometryGeneration;
            reject("stale geometry", bad);
        }

        void CheckPermutations(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
        {
            constexpr SceneViewDesc view{.extent = {32, 32}};
            auto scene = Take(RenderScene::Create({3, 3, 1, 6}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            std::array<Items, 3> blocks;
            Items expected;
            for (uint32_t i = 0; i < 3; ++i)
            {
                const auto mesh = AddSections(scene, material, i + 1);
                const auto id = Take(scene.CreateInstance({mesh, Place()}), "Create instance");
                for (uint32_t s = 0; s <= i; ++s)
                {
                    blocks[i].push_back(
                        {id.GetSlot(), s, id.GetGeneration(), mesh.GetGeneration()});
                    expected.push_back(blocks[i].back());
                }
            }

            // Concatenate complete blocks before slicing. No reservation arithmetic is shared.
            std::array<std::vector<Items>, 7> legal;
            std::array order{0u, 1u, 2u};
            do
            {
                Items full;
                for (auto slot : order)
                {
                    full.insert(full.end(), blocks[slot].begin(), blocks[slot].end());
                }
                for (size_t c = 0; c <= full.size(); ++c)
                {
                    Items prefix(full.begin(), full.begin() + c);
                    if (std::ranges::find(legal[c], prefix) == legal[c].end())
                    {
                        legal[c].push_back(prefix);
                    }
                }
            } while (std::next_permutation(order.begin(), order.end()));

            constexpr std::array counts{1u, 3u, 4u, 5u, 6u, 6u, 6u};
            auto alphabet = expected;
            alphabet.push_back({});
            size_t strings = 1;
            for (size_t c = 0; c < counts.size(); ++c)
            {
                Require(legal[c].size() == counts[c], "Unexpected number of legal prefixes");
                Items candidate(c);
                for (size_t n = 0; n < strings; ++n)
                {
                    auto code = n;
                    for (auto& item : candidate)
                    {
                        item = alphabet[code % alphabet.size()];
                        code /= alphabet.size();
                    }
                    bool accepted = true;
                    try
                    {
                        CheckCompactPrefix(expected, candidate);
                    }
                    catch (const std::runtime_error&)
                    {
                        accepted = false;
                    }
                    Require(accepted == (std::ranges::find(legal[c], candidate) != legal[c].end()),
                            "Prefix checker disagrees with exhaustive block permutations");
                }
                std::cout << "Exhaustive C=" << c << " strings=" << strings
                          << " legal=" << counts[c] << '\n';
                strings *= alphabet.size();
            }
            work.Run(scene, shaders, 1024, {288},
                     [&](SceneSession& session)
                     {
                         const auto inputs = CaptureFrustumInputs(session);
                         for (uint32_t c = 0; c <= 6; ++c)
                         {
                             for (bool record : {false, true})
                             {
                                 const auto result =
                                     work.Observe(session, view, 3, 6, 6, FixedWorkMode::CompareAll,
                                                  {.capacity = c, .record = record});
                                 CheckAllResult(inputs, result);
                                 Require(std::ranges::find(legal[c], result.compact->list) !=
                                             legal[c].end(),
                                         "GPU prefix is absent from the enumeration");
                             }
                         }
                         const auto invalid =
                             work.Observe(session, view, 3, 6, 6, FixedWorkMode::CompareAll,
                                          {.capacity = 2, .record = true, .invalidSlot = 1});
                         CheckAllResult(inputs, invalid, {}, 1);
                         ExpectFailure("unexpected invalid input",
                                       [&] { CheckAllResult(inputs, invalid); });
                     });
        }

        void CheckMixedTruncation(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
        {
            constexpr SceneViewDesc view{.extent = {32, 32}};
            constexpr uint32_t kInstances = 3;
            constexpr uint32_t kMaps = 6;
            constexpr uint32_t kDemand = 4;
            constexpr uint64_t kGuardedRecordBytes = 304;
            auto scene = Take(RenderScene::Create({kInstances, 1, 1, kMaps}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto mesh = AddSections(scene, material, 2);
            std::array<InstanceId, kInstances> original;
            for (auto& id : original)
            {
                id = Take(scene.CreateInstance({mesh, Place()}), "Occupy instance slot");
            }
            work.Run(
                scene, shaders, 2048, {kGuardedRecordBytes},
                [&](SceneSession& session)
                {
                    const auto publish = [&](uint32_t draws)
                    {
                        const auto frozen = CaptureFrustumInputs(session);
                        const auto result = work.Observe(session, view, kInstances, kMaps, draws,
                                                         FixedWorkMode::CompareAll);
                        CheckAllResult(frozen, result);
                    };
                    publish(kMaps);
                    for (const auto id : original)
                    {
                        Require(!scene.DestroyInstance(id), "Destroy instance before reuse");
                    }
                    publish(0);
                    for (float x : {-1.0f, 1.0f, 16.0f})
                    {
                        const auto id =
                            Take(scene.CreateInstance({mesh, Place(x)}), "Recycle instance");
                        Require(id.GetGeneration() == 2 && mesh.GetGeneration() == 1,
                                "The two generation fields must be distinguishable");
                    }
                    const auto frozen = CaptureFrustumInputs(session);
                    work.CheckStatistics(session, view, {.capacity = 3});
                    for (uint32_t c = 0; c <= kMaps; ++c)
                    {
                        for (bool record : {false, true})
                        {
                            std::cout << "Mixed truncation C=" << c << " record=" << record << '\n';
                            const auto result =
                                work.Observe(session, view, kInstances, kMaps, kMaps,
                                             FixedWorkMode::CompareFrustum,
                                             {.capacity = c, .record = record, .guard = true});
                            const auto& compact = result.compact.value();
                            const auto kept = std::min(c, kDemand);
                            Require(compact.testedInstances == 3 && compact.passedInstances == 2 &&
                                        compact.requestedCount == kDemand &&
                                        compact.effectiveCount == kept &&
                                        compact.droppedCount == kDemand - kept &&
                                        compact.overflow == (c < kDemand),
                                    "Mixed truncation expected 3 tested, 2 passed, 4 requested");
                            const auto report = CheckFrustumResult(frozen, result);
                            Require(report.retained == std::vector{0u, 1u} && !report.uncertain,
                                    "Expected two visible instances and one clear rejection");
                            for (uint32_t i = 0; i < kept; ++i)
                            {
                                const auto& item = compact.list[i];
                                Require(item.instanceSlot < 2 && item.sectionIndex == i % 2 &&
                                            item.instanceGeneration == 2 &&
                                            item.geometryGeneration == 1,
                                        "Wrong slot, section or generation in a truncated block");
                            }
                        }
                    }
                });
        }

        void CheckHiddenReservation(const SceneShaderArtifacts& shaders,
                                    const FixedWorkFixture& work)
        {
            constexpr SceneViewDesc view{.extent = {32, 32}};
            auto scene = Take(RenderScene::Create({3, 1, 1, 18}), "Create scene");
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto mesh = AddSections(scene, material, 6);
            for (float x : {-1.0f, 1.0f, 16.0f})
            {
                Take(scene.CreateInstance({mesh, Place(x)}), "Create six-section instance");
            }
            work.Run(scene, shaders, 1024, {672},
                     [&](SceneSession& session)
                     {
                         const auto inputs = CaptureFrustumInputs(session);
                         const auto result =
                             work.Observe(session, view, 3, 18, 18, FixedWorkMode::CompareFrustum,
                                          {.capacity = 6, .record = true});
                         Require(CheckFrustumResult(inputs, result).retained == std::vector{0u, 1u},
                                 "Expected A and B only");

                         // Hold the visible evidence constant while changing only the hidden block.
                         auto sample = result;
                         auto& compact = sample.compact.value();
                         const auto& fixed = sample.fixed;
                         std::copy_n(fixed.begin(), 6, compact.list.begin());
                         auto& records = sample.reservations;
                         records = {{SceneTestAbi::kWorkPassed, 0, 6, 6},
                                    {SceneTestAbi::kWorkPassed, 6, 6, 0},
                                    {SceneTestAbi::kWorkCulled, 0, 0, 0}};
                         const auto ordinary = [&]
                         {
                             auto copy = sample;
                             copy.reservations.clear();
                             CheckFrustumResult(inputs, copy);
                         };
                         ordinary();
                         const auto check = [&] { CheckFrustumResult(inputs, sample); };
                         check();
                         std::swap(records[1], records[2]);
                         ordinary();
                         ExpectFailure("B/D substitution", check);
                         std::swap(records[1], records[2]);
                         records[1].decision = SceneTestAbi::kWorkUnwritten;
                         ExpectFailure("unwritten decision", check);
                         records[1].decision = SceneTestAbi::kWorkPassed;
                         records[1].reservationBase = 5;
                         ExpectFailure("overlapping reservation", check);
                         records[1].reservationBase = 6;
                         records[1].writtenSections = 1;
                         ExpectFailure("wrong total writes", check);
                         records[0].writtenSections = 5;
                         ExpectFailure("wrong intersection", check);
                     });
        }
    }

    void CheckCompactCapacity(const SceneShaderArtifacts& shaders, const FixedWorkFixture& work)
    {
        std::string failures;
        CheckOutputCapacity(shaders, work, 65, 2, failures);
        CheckOutputCapacity(shaders, work, 1, 65, failures);
        if (!failures.empty())
        {
            throw std::runtime_error(failures);
        }
        CheckTwoBlocks();
        CheckPermutations(shaders, work);
        CheckHiddenReservation(shaders, work);
        CheckMixedTruncation(shaders, work);
    }
}
