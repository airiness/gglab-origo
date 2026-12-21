#include "SceneTestSupport.h"

#include <origo/core/Require.h>

#include <array>
#include <limits>

namespace origo::render::test
{
    namespace
    {
        using namespace detail;
        using Status = SceneSubmitStatus;

        constexpr uint64_t kGraphics = 1;
        constexpr uint64_t kCopy = 2;

        struct Completion
        {
            uint64_t graphics = 0;
            uint64_t copy = 0;

            SceneCompletionStatus operator()(SceneCompletionPoint point) const
            {
                const auto completed = point.queue == kGraphics ? graphics : copy;
                return completed >= point.value ? SceneCompletionStatus::Completed
                                                : SceneCompletionStatus::Pending;
            }
        };

        RenderScene MakeScene(uint32_t mapCapacity, uint32_t instances = 8)
        {
            return Take(RenderScene::Create({instances, 4, 4, mapCapacity}),
                        "Scene creation failed");
        }

        void Submit(RenderScene& scene, uint64_t value)
        {
            auto& state = RenderSceneTestAccess::Edit(scene);
            const auto candidate = Take(state.Freeze(), "Freeze failed before submission");
            core::Require(!state.Settle(candidate, {Status::Submitted, {kGraphics, value}}),
                          "Scene submission failed");
        }

        template <typename Result> bool HasError(const Result& result, SceneErrorKind kind)
        {
            const auto* error = std::get_if<SceneError>(&result);
            return error && error->kind == kind;
        }

        void CheckStats(const MaterialMapAllocator& allocator, uint32_t live, uint32_t retiring,
                        uint32_t free)
        {
            const auto stats = allocator.GetStats();
            core::Require(stats.live == live && stats.retiring == retiring && stats.free == free,
                          "Live, retiring and free ranges must partition the map once");
        }

        // Reserve the two blockers around the three possible mappings of one instance.
        struct RangeScene
        {
            RenderScene scene = MakeScene(8);
            MaterialId red = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Red creation failed");
            MaterialId blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}), "Blue creation failed");
            GeometryId single = MakeGeometry(scene, {red});
            GeometryId pair = MakeGeometry(scene, {blue, blue});
            GeometryId triple = MakeGeometry(scene, {red, red, red});
            InstanceId instance = MakeInstance(scene, single);

            RangeScene()
            {
                MakeInstance(scene, single);                 // Blocker [1, 2)
                const auto hole = MakeInstance(scene, pair); // Temporarily occupy [2, 4)
                MakeInstance(scene, single);                 // Blocker [4, 5)
                core::Require(!scene.DestroyInstance(hole),
                              "The unpublished range must be relinquished");
                Submit(scene, 1);
            }
        };
    }

    void CheckFrozenEdits()
    {
        // Change exactly one transform while varying the allocated slot range, then repeat.
        for (const auto slots : {1u, 7u})
        {
            auto scene = MakeScene(8);
            const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create material");
            const auto geometry = MakeGeometry(scene, {red});
            const auto first = MakeInstance(scene, geometry);
            for (uint32_t i = 1; i < slots; ++i)
            {
                MakeInstance(scene, geometry);
            }
            Submit(scene, 1);
            glm::mat4 transform{1.0f};
            transform[3][0] = 2.0f;
            core::Require(!scene.SetTransform(first, transform), "Change one transform");
            for (const auto sequence : {2u, 3u})
            {
                core::Require(scene.BeginWorkCounts() == bool(ORIGO_EXPECT_SCENE_COUNTS),
                              "Unexpected freeze instrumentation availability");
                Submit(scene, sequence);
                const auto work = scene.EndWorkCounts();
                if constexpr (ORIGO_EXPECT_SCENE_COUNTS)
                {
                    core::Require(
                        work && work->instanceSlots == slots && work->mapInstanceSlots == slots &&
                            work->mapSections == slots &&
                            work->dirtyInstances == (sequence == 2 ? 1u : 0u),
                        "Freeze visits scale with slots even when dirty work stays fixed");
                }
                else
                {
                    core::Require(!work, "Uninstrumented freeze returned counts");
                }
            }
        }

        for (const auto outcome : {Status::Submitted, Status::NotEnqueued, Status::Cancelled})
        {
            auto scene = MakeScene(2);
            auto& state = RenderSceneTestAccess::Edit(scene);
            const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Red creation failed");
            const auto blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}), "Blue creation failed");
            const auto geometry = MakeGeometry(scene, {red, red});
            const auto instance = MakeInstance(scene, geometry);
            core::Require(HasError(state.BorrowPublished(), SceneErrorKind::InvalidScene),
                          "There must be no readable publication before the first admission");
            glm::mat4 transform{1.0f};
            for (float x : {1.0f, 2.0f, 3.0f})
            {
                transform[3][0] = x;
                core::Require(!scene.SetTransform(instance, transform), "Pre-freeze edit failed");
            }
            core::Require(!scene.SetMaterialOverride(instance, 0, blue), "Blue override failed");
            const auto frozenRevision = state.acceptedRevision;
            const auto candidate = Take(state.Freeze(), "First freeze failed");
            const auto& update = candidate.Get();
            core::Require(
                update.revision == frozenRevision && update.instances.size() == 1 &&
                    update.instances[0].record.objectToWorld[3][0] == 3 &&
                    update.materialMaps.size() == 2 && update.materialMaps[0].slot == 0 &&
                    update.materialMaps[0].materialSlot == blue.GetSlot(),
                "Freeze must coalesce edits and record the latest value and physical target");
            core::Require(HasError(state.Freeze(), SceneErrorKind::InUse),
                          "A scene must have at most one pending candidate");

            transform[3][0] = 4;
            core::Require(!scene.SetTransform(instance, transform) &&
                              !scene.SetMaterialOverride(instance, 0, red),
                          "Post-freeze edit failed");
            const auto nextRevision = state.acceptedRevision;
            const auto& slot = state.instances[instance.GetSlot()];
            const auto newObjectStamp = slot.dirtyRevision;
            const auto newSectionStamp = slot.value->sections[0].dirtyRevision;
            core::Require(update.instances[0].record.objectToWorld[3][0] == 3 &&
                              update.materialMaps[0].materialSlot == blue.GetSlot(),
                          "Editing the accepted scene must not change the frozen payload");

            if (outcome == Status::NotEnqueued)
            {
                core::Require(!state.Settle(candidate, {outcome}) && !state.published &&
                                  state.sceneSubmissionSequence == 0 &&
                                  HasError(state.Freeze(), SceneErrorKind::InUse),
                              "A retry must retain the original unpublished candidate");
            }
            if (outcome == Status::Cancelled)
            {
                core::Require(
                    !state.Settle(candidate, {Status::CancelOnly}) &&
                        state.Settle(candidate, {Status::Submitted, {kGraphics, 1}}).has_value(),
                    "A close failure must allow cancellation only");
                core::Require(
                    !state.Settle(candidate, {Status::CancelPending, {kGraphics, 9}}) &&
                        HasError(state.Freeze(), SceneErrorKind::InUse),
                    "A cancellation signal awaiting confirmation must keep the candidate");
                core::Require(
                    !state.Settle(candidate, {outcome, {kGraphics, 9}}) && !state.published &&
                        state.sceneSubmissionSequence == 0,
                    "Cancellation must not publish the candidate or advance the sequence");
            }
            else
            {
                core::Require(
                    !state.Settle(candidate, {Status::Submitted, {kGraphics, 1}}) &&
                        state.published && state.published->revision == frozenRevision &&
                        state.sceneSubmissionSequence == 1 &&
                        slot.value->sections[1].dirtyRevision == 0,
                    "Admission must publish the frozen revision and clear matching stamps");
            }
            core::Require(
                slot.dirtyRevision == newObjectStamp &&
                    slot.value->sections[0].dirtyRevision == newSectionStamp,
                "New object and section stamps must survive settlement of the older candidate");

            const auto next = Take(state.Freeze(), "Freeze after settlement failed");
            core::Require(state.Settle(candidate, {Status::Cancelled}).has_value(),
                          "A retired candidate must not settle again or cancel a newer one");
            core::Require(next.Get().revision == nextRevision && next.Get().instances.size() == 1 &&
                              next.Get().instances[0].record.objectToWorld[3][0] == 4 &&
                              !next.Get().materialMaps.empty() &&
                              next.Get().materialMaps[0].materialSlot == red.GetSlot(),
                          "The next freeze must capture the post-freeze edits");
            core::Require(!state.Settle(next, {Status::Submitted, {kGraphics, 2}}),
                          "The newer candidate must publish");

            core::Require(!scene.SetMaterialOverride(instance, 0, std::nullopt),
                          "Clear override failed");
            const auto unchanged = Take(state.Freeze(), "Freeze with no new writes failed");
            const auto sequence = state.sceneSubmissionSequence;
            core::Require(
                unchanged.Get().revision == nextRevision + 1 && unchanged.Get().instances.empty() &&
                    unchanged.Get().materialMaps.empty() &&
                    !state.Settle(unchanged, {Status::Submitted, {kGraphics, 3}}) &&
                    state.sceneSubmissionSequence == sequence + 1,
                "Equivalent effective material must publish a new revision without writing a map");
            const auto empty = Take(state.Freeze(), "Freeze without edits failed");
            core::Require(empty.Get().revision == state.published->revision &&
                              !state.Settle(empty, {Status::Submitted, {kGraphics, 4}}) &&
                              state.sceneSubmissionSequence == sequence + 2,
                          "An empty Scene submission must advance just the submission sequence");
        }
    }

    void CheckRangeRetirement()
    {
#if ORIGO_EXPECT_SCENE_COUNTS
        {
            MaterialMapAllocator maps(8);
            const auto original = maps;
            core::Require(maps.BeginCounts(), "begin allocator batch");
            core::Require(maps == original, "Accounting changed allocator equality");
            for (uint32_t i = 0; i < 4; ++i)
            {
                const auto range = maps.Find(2);
                core::Require(range && range->base == 2 * i && maps.ReserveEdit(), "first fit");
                maps.Allocate(*range);
            }
            auto counts = maps.EndCounts().value();
            core::Require(counts.findVisits == 10 && counts.mergeVisits == 13 &&
                              counts.statsVisits == 13 && counts.allocatedEntries == 8,
                          "contiguous allocation visits changed");
            maps.Retain({2, 2});
            maps.Release({0, 2});
            maps.Release({4, 2});
            const auto beforeSearch = maps;
            maps.BeginCounts();
            core::Require(maps.Find(2)->base == 0 && !maps.Find(3), "two nonadjacent holes");
            core::Require(maps == beforeSearch, "A profiled search changed allocator equality");
            maps.Release({2, 2});
            counts = maps.EndCounts().value();
            core::Require(counts.findVisits == 5 && counts.mergeVisits == 4 &&
                              counts.statsVisits == 4 && counts.retiredEntries == 2 &&
                              !counts.reclaimedEntries,
                          "early hit, failed scan and retirement");
            maps.BeginCounts();
            maps.ReleaseReference({2, 2});
            counts = maps.EndCounts().value();
            core::Require(counts.mergeVisits == 4 && !counts.statsVisits &&
                              counts.releaseReferenceVisits == 1 && counts.reclaimedEntries == 2 &&
                              maps.Find(6)->base == 0,
                          "only last reference pays the merge");
        }
        {
            auto scene = MakeScene(3);
            const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "red");
            auto single = MakeGeometry(scene, {red});
            auto triple = MakeGeometry(scene, {red, red, red});
            core::Require(scene.BeginWorkCounts() && !scene.BeginWorkCounts(), "nested batch");
            const auto instance = MakeInstance(scene, single);
            core::Require(
                HasError(scene.CreateInstance({.geometry = triple}), SceneErrorKind::OutOfCapacity),
                "reject oversized mapping");
            const auto failed = scene.EndWorkCounts().value();
            core::Require(failed.allocations == 1 && failed.editAttempts == 2 &&
                              failed.failedEdits == 1 && failed.requestedEntries == 3 &&
                              failed.freeEntries == 2 && failed.largestFreeRange == 2 &&
                              failed.statsVisits == 4 && failed.findVisits == 3 &&
                              !scene.EndWorkCounts(),
                          "report failure without an extra stats scan");
            const std::array overrides{MaterialOverride{1, red}, MaterialOverride{0, red}};
            core::Require(scene.BeginWorkCounts() &&
                              scene.SetInstanceGeometry(instance, single, overrides).has_value(),
                          "invalid override");
            const auto partial = scene.EndWorkCounts().value();
            core::Require(partial.overrideChecks == 1 && partial.sectionVisits == 1 &&
                              !partial.statsVisits && !partial.freeEntries &&
                              partial.failedSection == 1,
                          "stop at the failed section and keep unavailable stats missing");
        }
#else
        {
            auto scene = MakeScene(3);
            core::Require(!scene.BeginWorkCounts(), "Compiled-out scene accepted a count request");
            const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "red");
            const auto id = MakeInstance(scene, MakeGeometry(scene, {red}));
            core::Require(!scene.DestroyInstance(id) && !scene.EndWorkCounts(),
                          "Uninstrumented edits must not return a partial summary");
        }
#endif
        for (const auto outcome : {Status::Submitted, Status::NotEnqueued, Status::Cancelled})
        {
            RangeScene setup;
            auto& scene = setup.scene;
            auto& state = RenderSceneTestAccess::Edit(scene);
            const auto a = MaterialMapRange{0, 1};
            const auto b = MaterialMapRange{2, 2};
            const auto c = MaterialMapRange{5, 3};
            const auto initialRevision = state.published->revision;
            Completion completed{.graphics = 1};
            core::Require(!state.CollectCompleted(completed), "Initial completion failed");
            core::Require(!scene.SetInstanceGeometry(setup.instance, setup.pair),
                          "Migration to B failed");
            const auto candidate = Take(state.Freeze(), "Freeze B failed");
            core::Require(candidate.Get().materialMaps.size() == 2 &&
                              candidate.Get().materialMaps.front().slot == b.base,
                          "B must freeze the range [2, 4)");
            const auto oldRead = Take(state.BorrowPublished(), "Published A must be readable");
            const auto blocked = state.Admit(candidate);
            core::Require(HasError(blocked, SceneErrorKind::InUse) &&
                              state.published->revision == initialRevision,
                          "An unsettled old reader must prevent submitting the replacement");
            core::Require(!state.SettleRead(oldRead, {Status::Submitted, {kCopy, 2}}),
                          "Reader of A must submit before B");
            core::Require(!scene.SetInstanceGeometry(setup.instance, setup.triple),
                          "Migration to C failed");
            const auto& instance = *state.instances[setup.instance.GetSlot()].value;
            core::Require(instance.materialMap == c && instance.sections[0].dirtyRevision != 0,
                          "C must remain accepted and dirty");
            CheckStats(state.materialMaps, 5, 3, 0);

            if (outcome == Status::NotEnqueued)
            {
                core::Require(!state.Settle(candidate, {outcome}) &&
                                  state.published->revision == initialRevision &&
                                  state.published->references->materialMaps.front() == a &&
                                  HasError(state.BorrowPublished(), SceneErrorKind::InUse),
                              "Retry must protect A and B and keep the original publication");
                CheckStats(state.materialMaps, 5, 3, 0);
            }
            if (outcome == Status::Cancelled)
            {
                completed.copy = 2;
                core::Require(!state.CollectCompleted(completed),
                              "Completion of A's reader failed");
                CheckStats(state.materialMaps, 5, 3, 0);
                core::Require(!state.Settle(candidate, {outcome, {kGraphics, 20}}) &&
                                  state.published->revision == initialRevision &&
                                  state.published->references->materialMaps.front() == a,
                              "Cancelling B must leave A published despite its reader completion");
                CheckStats(state.materialMaps, 5, 1, 2);
                core::Require(state.materialMaps.Find(2) == b,
                              "B must become free as soon as cancelled");
                Submit(scene, 2);
                CheckStats(state.materialMaps, 5, 0, 3);
            }
            else
            {
                core::Require(!state.Settle(candidate, {Status::Submitted, {kGraphics, 2}}) &&
                                  state.published->references->materialMaps.front().base == 1 &&
                                  state.published->references->materialMaps[1] == b &&
                                  instance.sections[0].dirtyRevision != 0,
                              "Submitting B must preserve C's pending writes");
                CheckStats(state.materialMaps, 5, 3, 0);
                if (outcome == Status::NotEnqueued)
                {
                    completed.graphics = 2;
                    core::Require(!state.CollectCompleted(completed), "Graphics completion failed");
                    CheckStats(state.materialMaps, 5, 3, 0);
                }
                completed.copy = 2;
                core::Require(
                    !state.CollectCompleted(completed) && state.materialMaps.Find(1) == a,
                    "A must be returned only after the old reader on the other queue completes");
                CheckStats(state.materialMaps, 5, 2, 1);
                Submit(scene, 3);
                if (outcome == Status::Submitted)
                {
                    CheckStats(state.materialMaps, 5, 2, 1);
                    completed.graphics = 2;
                    core::Require(scene.BeginWorkCounts() == bool(ORIGO_EXPECT_SCENE_COUNTS),
                                  "Unexpected collection instrumentation availability");
                    core::Require(!state.CollectCompleted(completed),
                                  "B's graphics completion failed");
                    const auto collected = scene.EndWorkCounts();
                    if constexpr (ORIGO_EXPECT_SCENE_COUNTS)
                    {
                        core::Require(collected && collected->reclaimedEntries == b.length &&
                                          collected->releaseReferenceVisits &&
                                          collected->mergeVisits && !collected->editAttempts &&
                                          !collected->statsVisits,
                                      "Only the last reader's collection may reclaim B");
                    }
                    else
                    {
                        core::Require(!collected, "Uninstrumented collection returned counts");
                    }
                }
                CheckStats(state.materialMaps, 5, 0, 3);
                core::Require(state.materialMaps.Find(2) == b,
                              "B must be returned after publishing C");
            }
            core::Require(!state.CollectCompleted(completed),
                          "Repeated completion must be harmless");
            CheckStats(state.materialMaps, 5, 0, 3);
        }

        RangeScene unpublished;
        auto& scene = unpublished.scene;
        auto& state = RenderSceneTestAccess::Edit(scene);
        core::Require(!scene.SetInstanceGeometry(unpublished.instance, unpublished.pair) &&
                          !scene.SetInstanceGeometry(unpublished.instance, unpublished.triple),
                      "Migrations through an unpublished range failed");
        const auto newOccupant =
            MakeInstance(scene, MakeGeometry(scene, {unpublished.red, unpublished.red}));
        core::Require(state.instances[newOccupant.GetSlot()].value->materialMap ==
                          MaterialMapRange{2, 2},
                      "An unborrowed and unpublished range must be immediately reusable");
        const auto next = Take(state.Freeze(), "Freeze after same-address reuse failed");
        core::Require(next.Get().materialMaps.size() == 5 && next.Get().materialMaps[0].slot == 2 &&
                          next.Get().materialMaps[1].slot == 3 &&
                          next.Get().materialMaps[0].instanceSlot == newOccupant.GetSlot() &&
                          next.Get().materialMaps[1].instanceSlot == newOccupant.GetSlot() &&
                          next.Get().materialMaps[0].materialSlot == unpublished.red.GetSlot() &&
                          next.Get().materialMaps[1].materialSlot == unpublished.red.GetSlot(),
                      "Only the new owner must supply dirty writes after same-address reuse");
        core::Require(!state.Settle(next, {Status::Cancelled}),
                      "Cancel after same-address test failed");

        auto shrinking = MakeScene(3);
        auto& shrinkState = RenderSceneTestAccess::Edit(shrinking);
        const auto material = Take(shrinking.CreateMaterial({}), "Material creation failed");
        const auto one = MakeGeometry(shrinking, {material});
        const auto two = MakeGeometry(shrinking, {material, material});
        const auto three = MakeGeometry(shrinking, {material, material, material});
        const auto instance = MakeInstance(shrinking, two);
        Submit(shrinking, 1);
        core::Require(!shrinking.SetInstanceGeometry(instance, three) &&
                          !shrinking.SetInstanceGeometry(instance, one),
                      "Growing and shortening a published prefix must succeed");
        CheckStats(shrinkState.materialMaps, 1, 1, 1);
        core::Require(shrinkState.materialMaps.Find(1) == MaterialMapRange{2, 1},
                      "An unpublished suffix can return even while the published suffix is held");
        Submit(shrinking, 2);
        core::Require(!shrinkState.CollectCompleted(Completion{.graphics = 1}),
                      "Old prefix completion failed");
        CheckStats(shrinkState.materialMaps, 1, 0, 2);
        core::Require(shrinkState.materialMaps.Find(2) == MaterialMapRange{1, 2},
                      "The returned published suffix must merge with adjacent free storage");

        auto fragmented = MakeScene(12);
        auto& fragmentedState = RenderSceneTestAccess::Edit(fragmented);
        const auto color = Take(fragmented.CreateMaterial({}), "Material creation failed");
        const auto pair = MakeGeometry(fragmented, {color, color});
        const auto four = MakeGeometry(fragmented, {color, color, color, color});
        const auto five = MakeGeometry(fragmented, {color, color, color, color, color});
        MakeInstance(fragmented, pair);
        const auto gap = MakeInstance(fragmented, pair);
        const auto middle = MakeInstance(fragmented, four);
        const auto last = MakeInstance(fragmented, four);
        core::Require(fragmentedState.instances[gap.GetSlot()].value->materialMap.base == 2 &&
                          fragmentedState.instances[middle.GetSlot()].value->materialMap.base ==
                              4 &&
                          fragmentedState.instances[last.GetSlot()].value->materialMap.base == 8,
                      "The fixture must place consecutive allocations at 0, 2, 4 and 8");
        Submit(fragmented, 1);
        core::Require(!fragmented.DestroyInstance(gap) && !fragmented.DestroyInstance(last),
                      "Deleting the fragmented ranges failed");
        Submit(fragmented, 2);
        core::Require(!fragmentedState.CollectCompleted(Completion{.graphics = 2}),
                      "Fragment retirement failed");
        CheckStats(fragmentedState.materialMaps, 6, 0, 6);
        const auto before = fragmentedState.materialMaps;
        core::Require(before.GetStats().largestFreeRange == 4 &&
                          before.GetStats().highWater == 12 &&
                          HasError(fragmented.CreateInstance({.geometry = five}),
                                   SceneErrorKind::OutOfCapacity) &&
                          fragmentedState.materialMaps == before,
                      "Six fragmented entries must not satisfy a contiguous five-entry request");
        core::Require(!fragmented.DestroyInstance(middle), "Deleting the middle range failed");
        Submit(fragmented, 3);
        core::Require(!fragmentedState.CollectCompleted(Completion{.graphics = 3}) &&
                          fragmentedState.materialMaps.Find(10) == MaterialMapRange{2, 10},
                      "The middle range must coalesce with both free neighbors on retirement");
    }

    void CheckSlotRetirement()
    {
        auto scene = MakeScene(2, 2);
        auto& state = RenderSceneTestAccess::Edit(scene);
        const auto material = Take(scene.CreateMaterial({}), "Material creation failed");
        const auto geometry = MakeGeometry(scene, {material});
        const auto first = MakeInstance(scene, geometry);
        const auto second = MakeInstance(scene, geometry);
        Submit(scene, 1);
        core::Require(!scene.DestroyInstance(second), "Second instance deletion failed");
        core::Require(
            HasError(scene.CreateInstance({.geometry = geometry}), SceneErrorKind::OutOfCapacity),
            "An accepted but unpublished tombstone must not free a slot");
        const auto deletion = Take(state.Freeze(), "Freeze deletion failed");
        core::Require(deletion.Get().instances.size() == 1 &&
                          deletion.Get().instances[0].slot == second.GetSlot() &&
                          deletion.Get().instances[0].record == SceneInstanceRecord{},
                      "Deletion must generate exactly one all-zero logical tombstone for the slot");
        core::Require(!state.Settle(deletion, {Status::Cancelled, {kGraphics, 2}}) &&
                          !state.CollectCompleted(Completion{.graphics = 1}) &&
                          HasError(scene.CreateInstance({.geometry = geometry}),
                                   SceneErrorKind::OutOfCapacity),
                      "Cancelling a deletion must leave its slot pending publication");
        Submit(scene, 2);
        core::Require(!scene.DestroyInstance(first), "First instance deletion failed");
        Submit(scene, 3);
        core::Require(
            HasError(scene.CreateInstance({.geometry = geometry}), SceneErrorKind::OutOfCapacity),
            "Admission alone must not make tombstoned slots reusable");
        const auto stale = scene.DestroyInstance(first);
        core::Require(stale && stale->kind == SceneErrorKind::StaleId,
                      "Deleted IDs must be immediately stale");
        core::Require(!state.CollectCompleted(Completion{.graphics = 2}),
                      "First retirement failed");
        core::Require(!state.CollectCompleted(Completion{.graphics = 3}),
                      "Second retirement failed");
        const auto recycledFirst = MakeInstance(scene, geometry);
        const auto recycledSecond = MakeInstance(scene, geometry);
        core::Require(
            recycledFirst.GetSlot() == second.GetSlot() &&
                recycledSecond.GetSlot() == first.GetSlot() &&
                recycledFirst.GetGeneration() == second.GetGeneration() + 1 &&
                recycledSecond.GetGeneration() == first.GetGeneration() + 1,
            "Only completed slots must be reused, in retirement order and with incremented "
            "generations");
        const auto oldId = scene.SetRasterEnabled(second, false);
        core::Require(oldId && oldId->kind == SceneErrorKind::StaleId,
                      "Reuse must never restore the old ID");

        auto held = Take(RenderScene::Create({1, 1, 1, 1}), "Scene creation failed");
        auto& heldState = RenderSceneTestAccess::Edit(held);
        const auto heldMaterial = Take(held.CreateMaterial({}), "Material creation failed");
        const auto heldGeometry = MakeGeometry(held, {heldMaterial});
        const auto heldInstance = MakeInstance(held, heldGeometry);
        Submit(held, 1);
        const auto reader = Take(heldState.BorrowPublished(), "Read lease could not be acquired");
        core::Require(!heldState.SettleRead(reader, {Status::Submitted, {kCopy, 4}}),
                      "Old identities must be visible to the reader");
        core::Require(
            !held.DestroyInstance(heldInstance) && !held.DestroyGeometry(heldGeometry) &&
                !held.DestroyMaterial(heldMaterial),
            "All three object types must accept deletion after logical references are removed");
        Submit(held, 2);
        core::Require(
            !heldState.CollectCompleted(Completion{.graphics = 2}) &&
                !heldState.instances.CanInsert(1) && !heldState.geometries.CanInsert(1) &&
                !heldState.materials.CanInsert(1),
            "Completed tombstone writes must not release slots still visible on another queue");
        core::Require(!heldState.CollectCompleted(Completion{.graphics = 2, .copy = 4}),
                      "The reader's completion must release its slot protections");
        const auto newMaterial = Take(held.CreateMaterial({}), "Material slot did not retire");
        const auto newGeometry = MakeGeometry(held, {newMaterial});
        const auto newInstance = MakeInstance(held, newGeometry);
        core::Require(
            newMaterial.GetSlot() == heldMaterial.GetSlot() &&
                newGeometry.GetSlot() == heldGeometry.GetSlot() &&
                newInstance.GetSlot() == heldInstance.GetSlot() &&
                newMaterial.GetGeneration() == heldMaterial.GetGeneration() + 1 &&
                newGeometry.GetGeneration() == heldGeometry.GetGeneration() + 1 &&
                newInstance.GetGeneration() == heldInstance.GetGeneration() + 1,
            "Each object table must recycle its slot with a new generation after retirement");

        auto exhausted = MakeScene(1, 1);
        auto& exhaustedState = RenderSceneTestAccess::Edit(exhausted);
        const auto color = Take(exhausted.CreateMaterial({}), "Material creation failed");
        const auto mesh = MakeGeometry(exhausted, {color});
        const auto original = MakeInstance(exhausted, mesh);
        core::Require(!exhausted.DestroyInstance(original),
                      "Deletion before initial publication failed");
        Submit(exhausted, 1);
        core::Require(!exhaustedState.CollectCompleted(Completion{.graphics = 1}),
                      "Initial retirement failed");
        constexpr auto lastGeneration = std::numeric_limits<uint32_t>::max();
        exhaustedState.instances[original.GetSlot()].generation = lastGeneration - 1;
        const auto last = MakeInstance(exhausted, mesh);
        core::Require(last.GetGeneration() == lastGeneration && !exhausted.DestroyInstance(last),
                      "The last representable generation must be usable");
        Submit(exhausted, 2);
        core::Require(!exhaustedState.CollectCompleted(Completion{.graphics = 2}) &&
                          HasError(exhausted.CreateInstance({.geometry = mesh}),
                                   SceneErrorKind::OutOfCapacity),
                      "A slot at the last generation must be permanently exhausted");

        auto unknown = MakeScene(1, 1);
        auto& unknownState = RenderSceneTestAccess::Edit(unknown);
        const auto unknownMaterial = Take(unknown.CreateMaterial({}), "Material creation failed");
        const auto unknownGeometry = MakeGeometry(unknown, {unknownMaterial});
        const auto unknownInstance = MakeInstance(unknown, unknownGeometry);
        Submit(unknown, 1);
        core::Require(!unknown.DestroyInstance(unknownInstance),
                      "Deletion before execution loss failed");
        const auto lost = Take(unknownState.Freeze(), "Freeze before execution loss failed");
        const auto error = unknownState.Settle(lost, {Status::ExecutionUnknown});
        core::Require(
            error && error->kind == SceneErrorKind::ExecutionUnknown &&
                unknownState.published->revision < unknownState.acceptedRevision &&
                HasError(unknownState.Freeze(), SceneErrorKind::ExecutionUnknown) &&
                HasError(unknownState.BorrowPublished(), SceneErrorKind::ExecutionUnknown) &&
                unknownState.CollectCompleted(Completion{.graphics = 10}).has_value(),
            "Unknown execution must isolate retained state and prevent further retirement");
        CheckStats(unknownState.materialMaps, 0, 1, 0);
    }
}
