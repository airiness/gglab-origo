#include "RenderSceneImpl.h"

#include <glm/vector_relational.hpp>

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace origo::render
{
    namespace
    {
        std::optional<SceneError> ValidateGeometryData(const GeometryDesc& desc,
                                                       GeometryDataView data,
                                                       std::string_view operation)
        {
            const uint64_t indexCount = uint64_t{desc.triangleCount} * 3;
            if (indexCount > std::numeric_limits<uint32_t>::max())
            {
                return SceneError{SceneErrorKind::InvalidGeometry, operation, "triangleCount"};
            }
            // A raw shader view addresses bytes with uint32 offsets. The end is exclusive.
            constexpr uint64_t kAddressableBytes = uint64_t{1} << 32;
            constexpr uint64_t kVectorStrideBytes = 3 * sizeof(float);
            const uint64_t vectorCount =
                uint64_t{desc.vertexCount} + (data.normals.empty() ? 0 : desc.vertexCount);
            if (vectorCount * kVectorStrideBytes + indexCount * sizeof(uint32_t) >
                kAddressableBytes)
            {
                return SceneError{SceneErrorKind::InvalidGeometry, operation, "geometryBytes"};
            }
            if (data.positions.size() != desc.vertexCount ||
                std::ranges::any_of(data.positions, [](const glm::vec3& position)
                                    { return !math::IsFinite(position); }))
            {
                return SceneError{SceneErrorKind::InvalidGeometry, operation, "positions"};
            }
            if (std::ranges::any_of(data.positions,
                                    [&](const glm::vec3& position)
                                    {
                                        return glm::any(glm::lessThan(position, desc.boundsMin)) ||
                                               glm::any(glm::greaterThan(position, desc.boundsMax));
                                    }))
            {
                return SceneError{SceneErrorKind::InvalidGeometry, operation, "bounds"};
            }
            if (data.triangleIndices.size() != indexCount ||
                std::ranges::any_of(data.triangleIndices,
                                    [&](uint32_t index) { return index >= desc.vertexCount; }))
            {
                return SceneError{SceneErrorKind::InvalidGeometry, operation, "triangleIndices"};
            }
            // Testing components avoids overflow and underflow when squaring FP32 normals.
            if ((!data.normals.empty() && data.normals.size() != desc.vertexCount) ||
                std::ranges::any_of(data.normals, [](const glm::vec3& normal)
                                    { return !math::IsFinite(normal) || normal == glm::vec3(0); }))
            {
                return SceneError{SceneErrorKind::InvalidGeometry, operation, "normals"};
            }
            return std::nullopt;
        }
    }

    std::variant<GeometryId, SceneError> RenderScene::CreateGeometry(const GeometryDesc& desc)
    {
        return CreateGeometryInternal(desc, nullptr);
    }

    std::variant<GeometryId, SceneError> RenderScene::CreateGeometry(const GeometryDesc& desc,
                                                                     GeometryDataView data)
    {
        return CreateGeometryInternal(desc, &data);
    }

    std::variant<GeometryId, SceneError>
    RenderScene::CreateGeometryInternal(const GeometryDesc& desc, const GeometryDataView* data)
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
        if (data)
        {
            if (auto error = ValidateGeometryData(desc, *data, operation))
            {
                return *error;
            }
        }
        if (!m_Impl->geometries.CanInsert(m_Impl->desc.geometryCapacity))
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
        const auto revision = m_Impl->acceptedRevision + 1;
        uint32_t slot;
        try
        {
            geometry.sections.assign(desc.sections.begin(), desc.sections.end());
            if (data)
            {
                auto owned = std::make_shared<detail::GeometryData>();
                if (data->positions.size() > owned->positions.max_size() ||
                    data->triangleIndices.size() > owned->triangleIndices.max_size() ||
                    data->normals.size() > owned->normals.max_size())
                {
                    return SceneError{SceneErrorKind::OutOfCapacity, operation, "geometryData"};
                }
                owned->positions.assign(data->positions.begin(), data->positions.end());
                owned->triangleIndices.assign(data->triangleIndices.begin(),
                                              data->triangleIndices.end());
                owned->normals.assign(data->normals.begin(), data->normals.end());
                geometry.data = std::move(owned);
            }
            slot = m_Impl->geometries.Insert(std::move(geometry), revision);
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "geometry"};
        }
        const auto& entry = m_Impl->geometries[slot];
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
        m_Impl->geometries.Delete(id.GetSlot(), ++m_Impl->acceptedRevision);
        return std::nullopt;
    }
}
