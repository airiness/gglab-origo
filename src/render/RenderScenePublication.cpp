#include "RenderSceneImpl.h"

#include <algorithm>
#include <iterator>
#include <new>

namespace origo::render
{
    namespace
    {
        using namespace detail;

        template <typename Slots, typename Record, typename Encode>
        void CaptureObjects(const Slots& slots, SceneObjectKind kind,
                            std::vector<SceneObjectWrite<Record>>& writes,
                            SceneReferences& references, std::vector<SceneObjectSlot>& tombstones,
                            Encode encode)
        {
            for (uint32_t index = 0; index < slots.size(); ++index)
            {
                const auto& slot = slots[index];
                if (slot.value)
                {
                    references.objects.push_back({kind, index});
                }
                if (slot.dirtyRevision == 0)
                {
                    continue;
                }
                if (slot.value)
                {
                    writes.push_back(
                        {index, slot.dirtyRevision, encode(*slot.value, slot.generation)});
                }
                else
                {
                    writes.push_back({index, slot.dirtyRevision, {}});
                    tombstones.push_back({kind, index});
                }
            }
        }

        template <typename Slots, typename Record>
        void ClearObjectWrites(Slots& slots, const std::vector<SceneObjectWrite<Record>>& writes)
        {
            for (const auto& write : writes)
            {
                auto& slot = slots[write.slot];
                if (slot.dirtyRevision == write.revision)
                {
                    slot.dirtyRevision = 0;
                }
            }
        }
    }

    std::optional<SceneError>
    RenderScene::Impl::BuildSceneUpdate(FrozenSceneUpdate& update, SceneReferences& references,
                                        std::vector<SceneObjectSlot>& tombstones) const
    {
        constexpr std::string_view operation = "Freeze";
        update.revision = acceptedRevision;
        CaptureObjects(
            instances, SceneObjectKind::Instance, update.instances, references, tombstones,
            [](const Instance& value, uint32_t generation)
            {
                return SceneInstanceRecord{
                    generation,          value.geometry.GetSlot(), value.geometry.GetGeneration(),
                    value.rasterEnabled, value.objectToWorld,      value.materialMap.base};
            });
        CaptureObjects(geometries, SceneObjectKind::Geometry, update.geometries, references,
                       tombstones, [](const Geometry& value, uint32_t generation)
                       { return value.GetRecord(generation); });
        CaptureObjects(materials, SceneObjectKind::Material, update.materials, references,
                       tombstones, [](const Material& value, uint32_t generation)
                       { return SceneMaterialRecord{generation, value.linearRgba}; });

        auto* counts = materialMaps.Counts();
        if (counts)
        {
            counts->instanceSlots += instances.size();
            counts->dirtyInstances += update.instances.size();
        }
        for (uint32_t index = 0; index < instances.size(); ++index)
        {
            if (counts)
            {
                ++counts->mapInstanceSlots;
            }
            const auto& slot = instances[index];
            if (!slot.value)
            {
                continue;
            }
            const auto& instance = *slot.value;
            const auto range = instance.materialMap;
            if (instance.materialMapId == 0 || range.length == 0 ||
                range.length != instance.sections.size() || range.End() > desc.materialMapCapacity)
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, "materialMap"};
            }
            // Even an unchanged map can be read by the new publication.
            references.materialMaps.push_back(range);
            if (counts)
            {
                counts->mapSections += range.length;
            }
            for (uint32_t sectionIndex = 0; sectionIndex < range.length; ++sectionIndex)
            {
                const auto& section = instance.sections[sectionIndex];
                if (section.dirtyRevision != 0)
                {
                    update.materialMaps.push_back(
                        {range.base + sectionIndex, index, instance.materialMapId, sectionIndex,
                         section.dirtyRevision, section.material.GetSlot(),
                         section.material.GetGeneration()});
                }
            }
        }
        std::ranges::sort(references.materialMaps, {}, &MaterialMapRange::base);
        if (std::ranges::adjacent_find(
                references.materialMaps, [](MaterialMapRange left, MaterialMapRange right)
                { return left.End() > right.base; }) != references.materialMaps.end())
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "materialMapOverlap"};
        }
        std::ranges::sort(update.materialMaps, {}, &SceneMaterialMapWrite::slot);
        return std::nullopt;
    }

    std::variant<RenderScene::Impl::SceneCandidate, SceneError> RenderScene::Impl::Freeze()
    {
        constexpr std::string_view operation = "Freeze";
        if (executionUnknown)
        {
            return SceneError{SceneErrorKind::ExecutionUnknown, operation, "publication"};
        }
        if (frozen)
        {
            return SceneError{SceneErrorKind::InUse, operation, "candidate"};
        }
        if (sceneSubmissionSequence == std::numeric_limits<uint64_t>::max() ||
            nextUseId == std::numeric_limits<uint64_t>::max())
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "publication"};
        }

        try
        {
            auto update = std::make_shared<FrozenSceneUpdate>();
            auto references = std::make_shared<SceneReferences>();
            SceneUse use{nextUseId, references, {}, true};
            if (auto error = BuildSceneUpdate(*update, *references, use.tombstones))
            {
                return *error;
            }

            // Reserve the use record before any successful submission can be reported.
            pendingUses.push_back(std::move(use));
            candidateUse = std::prev(pendingUses.end());
            ++nextUseId;
            RetainReferences(*references);
            frozen = update;
            return SceneCandidate(std::move(update));
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "candidate"};
        }
    }

    std::optional<SceneError> RenderScene::Impl::Settle(const SceneCandidate& candidate,
                                                        SceneSubmitResult result)
    {
        if (!frozen || candidate.m_Update != frozen)
        {
            return SceneError{SceneErrorKind::InvalidId, "Settle", "candidate"};
        }
        return SettleUse(candidateUse, result);
    }

    std::variant<SceneReadToken, SceneError> RenderScene::Impl::BorrowPublished()
    {
        constexpr std::string_view operation = "BorrowPublished";
        if (executionUnknown)
        {
            return SceneError{SceneErrorKind::ExecutionUnknown, operation, "publication"};
        }
        if (!published)
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "published"};
        }
        if (frozen && candidateUse->phase != SceneUse::Phase::Prepared)
        {
            return SceneError{SceneErrorKind::InUse, operation, "candidate"};
        }
        if (nextUseId == std::numeric_limits<uint64_t>::max())
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "useId"};
        }
        try
        {
            pendingUses.push_back({nextUseId, published->references, {}});
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "publication"};
        }
        RetainReferences(*published->references);
        return SceneReadToken{id, nextUseId++};
    }

    std::optional<SceneError> RenderScene::Impl::SettleRead(SceneReadToken read,
                                                            SceneSubmitResult result)
    {
        constexpr std::string_view operation = "SettleRead";
        if (read.sceneId != id)
        {
            return SceneError{SceneErrorKind::ForeignScene, operation, "read"};
        }
        const auto use = std::ranges::find(pendingUses, read.useId, &SceneUse::id);
        if (use == pendingUses.end() || use->publishesScene || use->point)
        {
            return SceneError{SceneErrorKind::InvalidId, operation, "read"};
        }
        return SettleUse(use, result);
    }

    std::variant<RenderScene::Impl::SubmitPermit, SceneError>
    RenderScene::Impl::Admit(const SceneCandidate& candidate) const
    {
        if (!frozen || candidate.m_Update != frozen)
        {
            return SceneError{SceneErrorKind::InvalidId, "admit scene", "candidate"};
        }
        if (auto error = CheckSubmission(*candidateUse))
        {
            return *error;
        }
        return SubmitPermit(*candidateUse);
    }

    std::variant<RenderScene::Impl::SubmitPermit, SceneError>
    RenderScene::Impl::Admit(SceneReadToken read)
    {
        if (read.sceneId != id)
        {
            return SceneError{SceneErrorKind::ForeignScene, "admit scene read", "read"};
        }
        const auto use = std::ranges::find(pendingUses, read.useId, &SceneUse::id);
        if (use == pendingUses.end() || use->publishesScene || use->point)
        {
            return SceneError{SceneErrorKind::InvalidId, "admit scene read", "read"};
        }
        if (auto error = CheckSubmission(*use))
        {
            return *error;
        }
        return SubmitPermit(*use);
    }

    std::optional<SceneError> RenderScene::Impl::CheckSubmission(const SceneUse& use) const
    {
        constexpr auto operation = "admit scene submission";
        if (executionUnknown)
        {
            return SceneError{SceneErrorKind::ExecutionUnknown, operation, "publication"};
        }
        if (use.phase == SceneUse::Phase::CancelOnly)
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "cancelOnly"};
        }
        if (use.publishesScene &&
            std::ranges::any_of(pendingUses, [](const SceneUse& read)
                                { return !read.publishesScene && !read.point; }))
        {
            return SceneError{SceneErrorKind::InUse, operation, "publishedRead"};
        }
        return {};
    }

    void RenderScene::Impl::CommitSubmitted(SubmitPermit permit,
                                            SceneCompletionPoint point) noexcept
    {
        ORIGO_DEV_ASSERT(permit.m_Use);
        auto& use = *permit.m_Use;
        ORIGO_DEV_ASSERT(!use.point && point.queue && point.value);
        use.point = point;
        if (use.publishesScene)
        {
            Publish(use, *frozen);
            frozen.reset();
        }
    }

    void RenderScene::Impl::ClosePublication() noexcept
    {
        if (published)
        {
            ReleaseReferences(*published->references);
            published.reset();
        }
    }

    std::optional<SceneError> RenderScene::Impl::SettleUse(SceneUses::iterator use,
                                                           SceneSubmitResult result)
    {
        const std::string_view operation = use->publishesScene ? "Settle" : "SettleRead";
        if (executionUnknown)
        {
            return SceneError{SceneErrorKind::ExecutionUnknown, operation, "publication"};
        }
        switch (result.status)
        {
        case SceneSubmitStatus::ExecutionUnknown:
            executionUnknown = true;
            return SceneError{SceneErrorKind::ExecutionUnknown, operation, "publication"};
        case SceneSubmitStatus::CancelOnly:
        case SceneSubmitStatus::CancelPending:
            use->phase = SceneUse::Phase::CancelOnly;
            return std::nullopt;
        case SceneSubmitStatus::Cancelled:
            ReleaseReferences(*use->references);
            if (use->publishesScene)
            {
                frozen.reset();
            }
            pendingUses.erase(use);
            return std::nullopt;
        case SceneSubmitStatus::NotEnqueued:
            if (use->phase == SceneUse::Phase::CancelOnly)
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, "cancelOnly"};
            }
            use->phase = SceneUse::Phase::Retry;
            return std::nullopt;
        case SceneSubmitStatus::Submitted:
            if (auto error = CheckSubmission(*use))
            {
                return error;
            }
            if (result.point.queue == 0 || result.point.value == 0)
            {
                return SceneError{SceneErrorKind::InvalidId, operation, "completionPoint"};
            }
            CommitSubmitted(SubmitPermit(*use), result.point);
            return std::nullopt;
        }
        return SceneError{SceneErrorKind::InvalidScene, operation, "submissionResult"};
    }

    void RenderScene::Impl::Publish(SceneUse& use, const FrozenSceneUpdate& update) noexcept
    {
        for (const auto object : use.tombstones)
        {
            VisitSlot(object, [](auto& slots, uint32_t index) { slots.SubmitTombstone(index); });
        }
        RetainReferences(*use.references);
        if (published)
        {
            ReleaseReferences(*published->references);
        }
        published = PublishedScene{update.revision, *use.point, use.references};
        ++sceneSubmissionSequence;

        ClearObjectWrites(instances, update.instances);
        ClearObjectWrites(geometries, update.geometries);
        ClearObjectWrites(materials, update.materials);
        for (const auto& write : update.materialMaps)
        {
            auto& instance = instances[write.instanceSlot].value;
            if (instance && instance->materialMapId == write.allocation &&
                write.section < instance->sections.size() &&
                instance->sections[write.section].dirtyRevision == write.revision)
            {
                instance->sections[write.section].dirtyRevision = 0;
            }
        }
    }

    void RenderScene::Impl::RetainReferences(const SceneReferences& references) noexcept
    {
        for (const auto object : references.objects)
        {
            VisitSlot(object, [](auto& slots, uint32_t index) { slots.Retain(index); });
        }
        for (const auto range : references.materialMaps)
        {
            materialMaps.Retain(range);
        }
    }

    void RenderScene::Impl::ReleaseReferences(const SceneReferences& references) noexcept
    {
        for (const auto object : references.objects)
        {
            VisitSlot(object, [](auto& slots, uint32_t index) { slots.Release(index); });
        }
        for (const auto range : references.materialMaps)
        {
            materialMaps.ReleaseReference(range);
        }
    }

    std::optional<SceneError> RenderScene::Impl::CollectCompleted(
        const std::function<SceneCompletionStatus(SceneCompletionPoint)>& query)
    {
        constexpr std::string_view operation = "CollectCompleted";
        if (executionUnknown)
        {
            return SceneError{SceneErrorKind::ExecutionUnknown, operation, "publication"};
        }
        auto use = pendingUses.begin();
        while (use != pendingUses.end())
        {
            const auto status = use->point ? query(*use->point) : SceneCompletionStatus::Pending;
            if (status == SceneCompletionStatus::ExecutionUnknown)
            {
                executionUnknown = true;
                return SceneError{SceneErrorKind::ExecutionUnknown, operation, "completionPoint"};
            }
            if (status == SceneCompletionStatus::Completed)
            {
                ReleaseReferences(*use->references);
                for (const auto object : use->tombstones)
                {
                    VisitSlot(object, [](auto& slots, uint32_t index) { slots.Release(index); });
                }
                use = pendingUses.erase(use);
            }
            else
            {
                ++use;
            }
        }
        return std::nullopt;
    }
}
