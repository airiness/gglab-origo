#pragma once

#include "MaterialMapAllocator.h"
#include "SceneObjectSlots.h"
#include "ScenePublication.h"

#include <origo/render/RenderScene.h>

#include <functional>
#include <limits>
#include <list>
#include <utility>
#include <vector>

namespace origo::render
{
    struct RenderScene::Impl
    {
        struct Material
        {
            glm::vec4 linearRgba;
            uint64_t references = 0;

            bool operator==(const Material&) const = default;
        };

        struct Geometry
        {
            uint32_t vertexCount;
            uint32_t triangleCount;
            glm::vec3 boundsMin;
            glm::vec3 boundsMax;
            std::vector<GeometrySection> sections;
            std::shared_ptr<const detail::GeometryData> data{};
            uint64_t references = 0;

            [[nodiscard]] detail::SceneGeometryRecord GetRecord(uint32_t generation) const
            {
                return {
                    generation, vertexCount, triangleCount, static_cast<uint32_t>(sections.size()),
                    boundsMin,  boundsMax,   data};
            }

            bool operator==(const Geometry&) const = default;
        };

        struct InstanceSection
        {
            MaterialId material;
            std::optional<MaterialId> overrideMaterial{};
            uint64_t dirtyRevision = 0;

            bool operator==(const InstanceSection&) const = default;
        };

        struct Instance
        {
            GeometryId geometry;
            glm::mat4 objectToWorld;
            bool rasterEnabled;
            detail::MaterialMapRange materialMap;
            // Each edit acquires at most one range, so its revision identifies the allocation.
            // Pending writes use that identity and the index in sections.
            uint64_t materialMapId;
            std::vector<InstanceSection> sections;

            bool operator==(const Instance&) const = default;
        };

        explicit Impl(const SceneDesc& value) : desc(value), materialMaps(value.materialMapCapacity)
        {
        }

        [[nodiscard]] GeometryId GetGeometryId(uint32_t slot) const
        {
            return GeometryId(id, slot, geometries[slot].generation);
        }

        [[nodiscard]] InstanceId GetInstanceId(uint32_t slot) const
        {
            return InstanceId(id, slot, instances[slot].generation);
        }

        [[nodiscard]] SceneSectionBinding GetBinding(SceneSection target) const
        {
            const auto& instance = *instances[target.instance.GetSlot()].value;
            const auto& geometry = *geometries[instance.geometry.GetSlot()].value;
            const auto& section = instance.sections[target.sectionIndex];
            return {target, instance.geometry,
                    geometry.sections[target.sectionIndex].defaultMaterial,
                    section.overrideMaterial, section.material};
        }

        class SceneCandidate
        {
        public:
            SceneCandidate(SceneCandidate&&) noexcept = default;
            SceneCandidate& operator=(SceneCandidate&&) noexcept = default;

            [[nodiscard]] const detail::FrozenSceneUpdate& Get() const { return *m_Update; }

        private:
            friend struct Impl;
            explicit SceneCandidate(std::shared_ptr<const detail::FrozenSceneUpdate> update)
                : m_Update(std::move(update))
            {
            }

            std::shared_ptr<const detail::FrozenSceneUpdate> m_Update;
        };

        template <typename Id, typename Record>
        [[nodiscard]] static std::optional<SceneError>
        ValidateId(const Impl* scene, Id id, detail::SceneObjectSlots<Record> Impl::* slots,
                   std::string_view operation, std::string_view field = "id")
        {
            if (!scene)
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, field, id};
            }
            if (id.GetGeneration() == 0)
            {
                return SceneError{SceneErrorKind::InvalidId, operation, field, id};
            }
            if (id.GetSceneId() != scene->id)
            {
                return SceneError{SceneErrorKind::ForeignScene, operation, field, id};
            }
            const auto& objects = scene->*slots;
            if (id.GetSlot() >= objects.size())
            {
                return SceneError{SceneErrorKind::InvalidId, operation, field, id};
            }
            const auto& entry = objects[id.GetSlot()];
            if (!entry.value || entry.generation != id.GetGeneration())
            {
                return SceneError{SceneErrorKind::StaleId, operation, field, id};
            }
            return std::nullopt;
        }

        [[nodiscard]] std::optional<SceneError> CheckRevision(std::string_view operation) const
        {
            if (executionUnknown)
            {
                return SceneError{SceneErrorKind::ExecutionUnknown, operation, "publication"};
            }
            if (acceptedRevision == std::numeric_limits<uint64_t>::max())
            {
                return SceneError{SceneErrorKind::OutOfCapacity, operation, "acceptedRevision"};
            }
            return std::nullopt;
        }

        [[nodiscard]] SceneError MapCapacityError(std::string_view operation, uint32_t length,
                                                  decltype(SceneError::object) object) const
        {
            const auto stats = materialMaps.GetStats();
            if (auto* counts = GetWorkCounts())
            {
                counts->requestedEntries = length;
                counts->freeEntries = stats.free;
                counts->largestFreeRange = stats.largestFreeRange;
            }
            return {
                SceneErrorKind::OutOfCapacity,
                operation,
                "materialMapCapacity",
                object,
                {},
                MaterialMapCapacityError{length, desc.materialMapCapacity, stats.largestFreeRange}};
        }

        [[nodiscard]] std::optional<SceneError>
        BuildSections(const Geometry& geometry, std::span<const MaterialOverride> overrides,
                      std::string_view operation, decltype(SceneError::object) object,
                      std::vector<InstanceSection>& result) const;

        [[nodiscard]] std::variant<SceneCandidate, SceneError> Freeze();
        class SubmitPermit
        {
        public:
            SubmitPermit(SubmitPermit&& other) noexcept : m_Use(std::exchange(other.m_Use, nullptr))
            {
            }
            SubmitPermit(const SubmitPermit&) = delete;
            SubmitPermit& operator=(const SubmitPermit&) = delete;

        private:
            friend struct Impl;
            explicit SubmitPermit(detail::SceneUse& use) : m_Use(&use) {}
            detail::SceneUse* m_Use;
        };

        [[nodiscard]] std::variant<SubmitPermit, SceneError>
        Admit(const SceneCandidate& candidate) const;
        [[nodiscard]] std::variant<SubmitPermit, SceneError> Admit(detail::SceneReadToken read);
        void CommitSubmitted(SubmitPermit permit, detail::SceneCompletionPoint point) noexcept;
        void ClosePublication() noexcept;
        void QuarantinePublication() noexcept { executionUnknown = true; }
        [[nodiscard]] bool IsPublicationUnknown() const { return executionUnknown; }
        [[nodiscard]] std::optional<SceneError> Settle(const SceneCandidate& candidate,
                                                       detail::SceneSubmitResult result);
        [[nodiscard]] std::variant<detail::SceneReadToken, SceneError> BorrowPublished();
        [[nodiscard]] std::optional<SceneError> SettleRead(detail::SceneReadToken read,
                                                           detail::SceneSubmitResult result);
        [[nodiscard]] std::optional<SceneError> CollectCompleted(
            const std::function<detail::SceneCompletionStatus(detail::SceneCompletionPoint)>&
                query);

        [[nodiscard]] SceneWorkCounts* GetWorkCounts() const noexcept
        {
#if defined(ORIGO_DISABLE_PROFILING)
            return nullptr;
#else
            return workCounts ? &*workCounts : nullptr;
#endif
        }

        SceneDesc desc;
        uint64_t id = 0;
        uint64_t acceptedRevision = 0;
        detail::SceneObjectSlots<Material> materials;
        detail::SceneObjectSlots<Geometry> geometries;
        detail::SceneObjectSlots<Instance> instances;
        detail::MaterialMapAllocator materialMaps;
#if !defined(ORIGO_DISABLE_PROFILING)
        mutable std::optional<SceneWorkCounts> workCounts;
#endif
        uint64_t sceneSubmissionSequence = 0;
        std::optional<detail::PublishedScene> published;
        bool gpuAttached = false;

    private:
        using SceneUses = std::list<detail::SceneUse>;

        [[nodiscard]] std::optional<SceneError>
        BuildSceneUpdate(detail::FrozenSceneUpdate& update, detail::SceneReferences& references,
                         std::vector<detail::SceneObjectSlot>& tombstones) const;
        void Publish(detail::SceneUse& use, const detail::FrozenSceneUpdate& update) noexcept;
        [[nodiscard]] std::optional<SceneError> CheckSubmission(const detail::SceneUse& use) const;
        [[nodiscard]] std::optional<SceneError> SettleUse(SceneUses::iterator use,
                                                          detail::SceneSubmitResult result);
        void RetainReferences(const detail::SceneReferences& references) noexcept;
        void ReleaseReferences(const detail::SceneReferences& references) noexcept;

        template <typename Operation>
        void VisitSlot(detail::SceneObjectSlot object, Operation apply)
        {
            switch (object.kind)
            {
            case detail::SceneObjectKind::Instance:
                apply(instances, object.slot);
                break;
            case detail::SceneObjectKind::Geometry:
                apply(geometries, object.slot);
                break;
            case detail::SceneObjectKind::Material:
                apply(materials, object.slot);
                break;
            }
        }

        SceneUses pendingUses;
        SceneUses::iterator candidateUse;
        std::shared_ptr<const detail::FrozenSceneUpdate> frozen;
        uint64_t nextUseId = 1;
        bool executionUnknown = false;
    };
}
