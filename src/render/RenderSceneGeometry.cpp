#include "RenderSceneImpl.h"

#include <glm/vector_relational.hpp>

#include <new>
#include <utility>

namespace origo::render
{
    std::variant<GeometryId, SceneError> RenderScene::CreateGeometry(const GeometryDesc& desc)
    {
        constexpr std::string_view operation = "CreateGeometry";
        if (!m_Impl)
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, {}};
        }
        if (desc.vertexCount == 0)
        {
            return SceneError{SceneErrorKind::InvalidGeometry, operation, "vertexCount"};
        }
        if (desc.triangleCount == 0)
        {
            return SceneError{SceneErrorKind::InvalidGeometry, operation, "triangleCount"};
        }
        if (!math::IsFinite(desc.boundsMin) || !math::IsFinite(desc.boundsMax) ||
            glm::any(glm::greaterThan(desc.boundsMin, desc.boundsMax)))
        {
            return SceneError{SceneErrorKind::InvalidGeometry, operation, "bounds"};
        }
        if (desc.sections.empty() || desc.sections.size() > desc.triangleCount)
        {
            return SceneError{SceneErrorKind::InvalidGeometry, operation, "sections"};
        }

        uint64_t end = 0;
        for (uint32_t index = 0; index < desc.sections.size(); ++index)
        {
            const auto& section = desc.sections[index];
            if (section.firstTriangle != end || section.triangleCount == 0 ||
                end + section.triangleCount > desc.triangleCount)
            {
                return SceneError{
                    SceneErrorKind::InvalidGeometry, operation, "sections", {}, index};
            }
            if (auto error = Impl::ValidateId(m_Impl.get(), section.defaultMaterial,
                                              &Impl::materials, operation, "defaultMaterial"))
            {
                error->sectionIndex = index;
                return *error;
            }
            end += section.triangleCount;
        }
        if (end != desc.triangleCount)
        {
            return SceneError{SceneErrorKind::InvalidGeometry, operation, "sections"};
        }
        if (m_Impl->geometries.size() == m_Impl->desc.geometryCapacity)
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "geometryCapacity"};
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return *error;
        }

        Impl::Geometry geometry{
            desc.vertexCount, desc.triangleCount, desc.boundsMin, desc.boundsMax, {}};
        if (desc.sections.size() > geometry.sections.max_size())
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "sections"};
        }
        const auto slot = static_cast<uint32_t>(m_Impl->geometries.size());
        const auto revision = m_Impl->acceptedRevision + 1;
        try
        {
            geometry.sections.assign(desc.sections.begin(), desc.sections.end());
            m_Impl->geometries.push_back({std::move(geometry), revision});
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "geometry"};
        }
        const auto& entry = m_Impl->geometries.back();
        for (const auto& section : entry.value->sections)
        {
            ++m_Impl->materials[section.defaultMaterial.GetSlot()].value->references;
        }
        m_Impl->acceptedRevision = revision;
        return GeometryId(m_Impl->id, slot, entry.generation);
    }

    std::optional<SceneError> RenderScene::DestroyGeometry(GeometryId id)
    {
        constexpr std::string_view operation = "DestroyGeometry";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::geometries, operation))
        {
            return error;
        }
        auto& entry = m_Impl->geometries[id.GetSlot()];
        if (entry.value->references != 0)
        {
            return SceneError{SceneErrorKind::InUse, operation, "id", id};
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return error;
        }
        for (const auto& section : entry.value->sections)
        {
            --m_Impl->materials[section.defaultMaterial.GetSlot()].value->references;
        }
        entry.value.reset();
        entry.dirtyRevision = ++m_Impl->acceptedRevision;
        return std::nullopt;
    }
}
