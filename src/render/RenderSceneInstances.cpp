#include "RenderSceneImpl.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <new>
#include <utility>

namespace origo::render
{
#if !defined(ORIGO_DISABLE_PROFILING)
    namespace
    {
        void RecordEdit(SceneWorkCounts& counts, const SceneError* error) noexcept
        {
            ++counts.editAttempts;
            if (error)
            {
                ++counts.failedEdits;
                counts.lastFailure = error->kind;
                counts.failedSection = error->sectionIndex;
                if (!error->materialMap)
                {
                    counts.freeEntries.reset();
                    counts.largestFreeRange.reset();
                    counts.requestedEntries.reset();
                }
            }
        }
    }
#endif

    std::variant<InstanceId, SceneError> RenderScene::CreateInstance(const InstanceDesc& desc)
    {
        auto result = InsertInstance(desc);
#if !defined(ORIGO_DISABLE_PROFILING)
        if (m_Impl && m_Impl->workCounts)
        {
            RecordEdit(*m_Impl->workCounts, std::get_if<SceneError>(&result));
        }
#endif
        return result;
    }

    std::optional<SceneError> RenderScene::DestroyInstance(InstanceId id)
    {
        auto error = RemoveInstance(id);
#if !defined(ORIGO_DISABLE_PROFILING)
        if (m_Impl && m_Impl->workCounts)
        {
            RecordEdit(*m_Impl->workCounts, error ? &*error : nullptr);
        }
#endif
        return error;
    }

    std::optional<SceneError>
    RenderScene::SetInstanceGeometry(InstanceId id, GeometryId geometry,
                                     std::span<const MaterialOverride> overrides)
    {
        auto error = ReplaceGeometry(id, geometry, overrides);
#if !defined(ORIGO_DISABLE_PROFILING)
        if (m_Impl && m_Impl->workCounts)
        {
            RecordEdit(*m_Impl->workCounts, error ? &*error : nullptr);
        }
#endif
        return error;
    }

    std::optional<SceneError> RenderScene::Impl::BuildSections(
        const Geometry& geometry, std::span<const MaterialOverride> overrides,
        std::string_view operation, decltype(SceneError::object) object,
        std::vector<InstanceSection>& result) const
    {
        if (geometry.sections.size() > result.max_size())
        {
            return MapCapacityError(operation, static_cast<uint32_t>(geometry.sections.size()),
                                    object);
        }
        result.reserve(geometry.sections.size());
        for (const auto& section : geometry.sections)
        {
            result.push_back({section.defaultMaterial});
        }
        auto* counts = GetWorkCounts();
        if (counts)
        {
            counts->sectionVisits += geometry.sections.size();
        }
        for (const auto& override : overrides)
        {
            if (counts)
            {
                ++counts->overrideChecks;
            }
            const auto index = override.sectionIndex;
            if (index >= result.size())
            {
                return SceneError{SceneErrorKind::InvalidSection, operation, "materialOverrides",
                                  object, index};
            }
            auto& section = result[index];
            if (section.overrideMaterial)
            {
                return SceneError{SceneErrorKind::DuplicateOverride, operation, "materialOverrides",
                                  object, index};
            }
            if (auto error = ValidateId(this, override.material, &Impl::materials, operation,
                                        "materialOverrides"))
            {
                error->sectionIndex = index;
                return error;
            }
            section.overrideMaterial = override.material;
            section.material = override.material;
        }
        return std::nullopt;
    }

    std::variant<InstanceId, SceneError> RenderScene::InsertInstance(const InstanceDesc& desc)
    {
        constexpr std::string_view operation = "CreateInstance";
        if (auto error = Impl::ValidateId(m_Impl.get(), desc.geometry, &Impl::geometries, operation,
                                          "geometry"))
        {
            return *error;
        }
        if (!math::IsInvertibleAffine(desc.objectToWorld))
        {
            return SceneError{SceneErrorKind::InvalidTransform, operation, "objectToWorld"};
        }
        if (!m_Impl->instances.CanInsert(m_Impl->desc.instanceCapacity))
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "instanceCapacity"};
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return *error;
        }

        auto& geometry = *m_Impl->geometries[desc.geometry.GetSlot()].value;
        const auto length = static_cast<uint32_t>(geometry.sections.size());
        const auto range = m_Impl->materialMaps.Find(length);
        if (!range)
        {
            return m_Impl->MapCapacityError(operation, length, desc.geometry);
        }
        const auto revision = m_Impl->acceptedRevision + 1;
        Impl::Instance instance{desc.geometry, desc.objectToWorld, desc.rasterEnabled,
                                *range,        revision,           {}};
        uint32_t slot;
        try
        {
            if (auto error = m_Impl->BuildSections(geometry, desc.materialOverrides, operation,
                                                   desc.geometry, instance.sections))
            {
                return *error;
            }
            for (auto& section : instance.sections)
            {
                section.dirtyRevision = revision;
            }
            if (!m_Impl->materialMaps.ReserveEdit())
            {
                return m_Impl->MapCapacityError(operation, length, desc.geometry);
            }
            slot = m_Impl->instances.Insert(std::move(instance), revision);
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "instance"};
        }
        m_Impl->materialMaps.Allocate(*range);
        ++geometry.references;
        const auto& entry = m_Impl->instances[slot];
        for (const auto& section : entry.value->sections)
        {
            ++m_Impl->materials[section.material.GetSlot()].value->references;
        }
        m_Impl->acceptedRevision = revision;
        return InstanceId(m_Impl->id, slot, entry.generation);
    }

    std::optional<SceneError> RenderScene::RemoveInstance(InstanceId id)
    {
        constexpr std::string_view operation = "DestroyInstance";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::instances, operation))
        {
            return error;
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return error;
        }
        auto& entry = m_Impl->instances[id.GetSlot()];
        const auto& instance = *entry.value;
        --m_Impl->geometries[instance.geometry.GetSlot()].value->references;
        for (const auto& section : instance.sections)
        {
            --m_Impl->materials[section.material.GetSlot()].value->references;
        }
        m_Impl->materialMaps.Release(instance.materialMap);
        m_Impl->instances.Delete(id.GetSlot(), ++m_Impl->acceptedRevision);
        return std::nullopt;
    }

    std::optional<SceneError> RenderScene::SetTransform(InstanceId id,
                                                        const glm::mat4& objectToWorld)
    {
        constexpr std::string_view operation = "SetTransform";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::instances, operation))
        {
            return error;
        }
        if (!math::IsInvertibleAffine(objectToWorld))
        {
            return SceneError{SceneErrorKind::InvalidTransform, operation, "objectToWorld", id};
        }
        auto& entry = m_Impl->instances[id.GetSlot()];
        if (entry.value->objectToWorld == objectToWorld)
        {
            return std::nullopt;
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return error;
        }
        entry.value->objectToWorld = objectToWorld;
        entry.dirtyRevision = ++m_Impl->acceptedRevision;
        return std::nullopt;
    }

    std::optional<SceneError> RenderScene::SetRasterEnabled(InstanceId id, bool enabled)
    {
        constexpr std::string_view operation = "SetRasterEnabled";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::instances, operation))
        {
            return error;
        }
        auto& entry = m_Impl->instances[id.GetSlot()];
        if (entry.value->rasterEnabled == enabled)
        {
            return std::nullopt;
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return error;
        }
        entry.value->rasterEnabled = enabled;
        entry.dirtyRevision = ++m_Impl->acceptedRevision;
        return std::nullopt;
    }

    std::optional<SceneError>
    RenderScene::SetMaterialOverride(InstanceId id, uint32_t sectionIndex,
                                     std::optional<MaterialId> material,
                                     std::optional<SceneOverrideEdit>* acceptedEdit)
    {
        if (acceptedEdit)
        {
            acceptedEdit->reset();
        }
        constexpr std::string_view operation = "SetMaterialOverride";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::instances, operation))
        {
            return error;
        }
        auto& instance = *m_Impl->instances[id.GetSlot()].value;
        if (sectionIndex >= instance.sections.size())
        {
            return SceneError{SceneErrorKind::InvalidSection, operation, "sectionIndex", id,
                              sectionIndex};
        }
        if (material)
        {
            if (auto error = Impl::ValidateId(m_Impl.get(), *material, &Impl::materials, operation,
                                              "material"))
            {
                error->sectionIndex = sectionIndex;
                return error;
            }
        }
        auto& section = instance.sections[sectionIndex];
        if (section.overrideMaterial == material)
        {
            return std::nullopt;
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return error;
        }

        const auto& geometry = *m_Impl->geometries[instance.geometry.GetSlot()].value;
        const auto effective = material.value_or(geometry.sections[sectionIndex].defaultMaterial);
        const auto previous = std::exchange(section.overrideMaterial, material);
        const auto revision = ++m_Impl->acceptedRevision;
        if (section.material != effective)
        {
            --m_Impl->materials[section.material.GetSlot()].value->references;
            ++m_Impl->materials[effective.GetSlot()].value->references;
            section.material = effective;
            section.dirtyRevision = revision;
        }
        if (acceptedEdit)
        {
            acceptedEdit->emplace(revision, previous, m_Impl->GetBinding({id, sectionIndex}));
        }
        return std::nullopt;
    }

    std::optional<SceneError>
    RenderScene::ReplaceGeometry(InstanceId id, GeometryId geometry,
                                 std::span<const MaterialOverride> overrides)
    {
        constexpr std::string_view operation = "SetInstanceGeometry";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::instances, operation))
        {
            return error;
        }
        if (auto error =
                Impl::ValidateId(m_Impl.get(), geometry, &Impl::geometries, operation, "geometry"))
        {
            return error;
        }

        auto& entry = m_Impl->instances[id.GetSlot()];
        auto& instance = *entry.value;
        auto& target = *m_Impl->geometries[geometry.GetSlot()].value;
        const auto length = static_cast<uint32_t>(target.sections.size());
        const auto range = m_Impl->materialMaps.FindResize(instance.materialMap, length);
        if (!range)
        {
            return m_Impl->MapCapacityError(operation, length, id);
        }
        const bool relocated = range->base != instance.materialMap.base;
        const bool resized = *range != instance.materialMap;
        std::vector<Impl::InstanceSection> sections;
        std::map<uint32_t, int64_t> referenceChanges;
        try
        {
            if (auto error = m_Impl->BuildSections(target, overrides, operation, id, sections))
            {
                return error;
            }
            if (instance.geometry == geometry &&
                std::ranges::equal(sections, instance.sections, {},
                                   &Impl::InstanceSection::overrideMaterial,
                                   &Impl::InstanceSection::overrideMaterial))
            {
                return std::nullopt;
            }
            if (auto error = m_Impl->CheckRevision(operation))
            {
                return error;
            }
            for (const auto& section : instance.sections)
            {
                --referenceChanges[section.material.GetSlot()];
            }
            for (const auto& section : sections)
            {
                ++referenceChanges[section.material.GetSlot()];
            }
            if (resized && !m_Impl->materialMaps.ReserveEdit())
            {
                return SceneError{SceneErrorKind::OutOfCapacity, operation, "materialMap", id};
            }
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "materialMap", id};
        }

        const auto revision = m_Impl->acceptedRevision + 1;
        for (std::size_t index = 0; index < sections.size(); ++index)
        {
            auto& section = sections[index];
            if (!relocated && index < instance.sections.size() &&
                section.material == instance.sections[index].material)
            {
                section.dirtyRevision = instance.sections[index].dirtyRevision;
            }
            else
            {
                section.dirtyRevision = revision;
            }
        }
        for (const auto& [materialSlot, change] : referenceChanges)
        {
            auto& references = m_Impl->materials[materialSlot].value->references;
            if (change < 0)
            {
                references -= static_cast<uint64_t>(-change);
            }
            else
            {
                references += static_cast<uint64_t>(change);
            }
        }
        if (resized)
        {
            m_Impl->materialMaps.Resize(instance.materialMap, *range);
        }
        if (relocated)
        {
            instance.materialMapId = revision;
        }
        if (instance.geometry != geometry || relocated)
        {
            --m_Impl->geometries[instance.geometry.GetSlot()].value->references;
            ++target.references;
            entry.dirtyRevision = revision;
        }
        instance.geometry = geometry;
        instance.materialMap = *range;
        instance.sections = std::move(sections);
        m_Impl->acceptedRevision = revision;
        return std::nullopt;
    }
}
