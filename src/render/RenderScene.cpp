#include "RenderSceneImpl.h"

#include <atomic>
#include <limits>
#include <new>
#include <utility>

namespace origo::render
{
    namespace
    {
        std::atomic<uint64_t> g_NextSceneId{1};

        uint64_t AllocateSceneId()
        {
            auto id = g_NextSceneId.load(std::memory_order_relaxed);
            while (id < std::numeric_limits<uint64_t>::max())
            {
                if (g_NextSceneId.compare_exchange_weak(id, id + 1, std::memory_order_relaxed))
                {
                    return id;
                }
            }
            return 0;
        }
    }

    RenderScene::RenderScene(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    RenderScene::~RenderScene() = default;

    bool RenderScene::BeginWorkCounts() noexcept
    {
#if !defined(ORIGO_DISABLE_PROFILING)
        if (m_Impl && !m_Impl->workCounts && m_Impl->materialMaps.BeginCounts())
        {
            m_Impl->workCounts.emplace();
            return true;
        }
#endif
        return false;
    }

    std::optional<SceneWorkCounts> RenderScene::EndWorkCounts() noexcept
    {
#if !defined(ORIGO_DISABLE_PROFILING)
        if (m_Impl && m_Impl->workCounts)
        {
            auto& work = *m_Impl->workCounts;
            const auto maps = m_Impl->materialMaps.EndCounts();
            work.findVisits = maps->findVisits;
            work.mergeVisits = maps->mergeVisits;
            work.statsVisits = maps->statsVisits;
            work.allocations = maps->allocations;
            work.resizes = maps->resizes;
            work.releases = maps->releases;
            work.allocatedEntries = maps->allocatedEntries;
            work.retiredEntries = maps->retiredEntries;
            work.reclaimedEntries = maps->reclaimedEntries;
            work.releaseReferenceVisits = maps->releaseReferenceVisits;
            return std::exchange(m_Impl->workCounts, std::nullopt);
        }
#endif
        return std::nullopt;
    }

    RenderScene::RenderScene(RenderScene&&) noexcept = default;
    RenderScene& RenderScene::operator=(RenderScene&&) noexcept = default;

    std::variant<RenderScene, SceneError> RenderScene::Create(const SceneDesc& desc)
    {
        constexpr std::string_view operation = "Create";
        if (desc.instanceCapacity == 0)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "instanceCapacity"};
        }
        if (desc.geometryCapacity == 0)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "geometryCapacity"};
        }
        if (desc.materialCapacity == 0)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "materialCapacity"};
        }
        if (desc.materialMapCapacity == 0)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "materialMapCapacity"};
        }

        std::unique_ptr<Impl> impl;
        try
        {
            impl = std::make_unique<Impl>(desc);
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, {}};
        }
        if (desc.materialCapacity > impl->materials.max_size())
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "materialCapacity"};
        }
        if (desc.geometryCapacity > impl->geometries.max_size())
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "geometryCapacity"};
        }
        if (desc.instanceCapacity > impl->instances.max_size())
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "instanceCapacity"};
        }
        impl->id = AllocateSceneId();
        if (impl->id == 0)
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "sceneId"};
        }
        return RenderScene(std::move(impl));
    }

    std::variant<MaterialId, SceneError> RenderScene::CreateMaterial(const MaterialDesc& desc)
    {
        constexpr std::string_view operation = "CreateMaterial";
        if (!m_Impl)
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, {}};
        }
        if (!math::IsFinite(desc.linearRgba))
        {
            return SceneError{SceneErrorKind::NonFiniteColor, operation, "linearRgba"};
        }
        if (!m_Impl->materials.CanInsert(m_Impl->desc.materialCapacity))
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "materialCapacity"};
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return *error;
        }

        const auto revision = m_Impl->acceptedRevision + 1;
        uint32_t slot;
        try
        {
            slot = m_Impl->materials.Insert({desc.linearRgba}, revision);
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "materialCapacity"};
        }
        m_Impl->acceptedRevision = revision;
        return MaterialId(m_Impl->id, slot, m_Impl->materials[slot].generation);
    }

    std::optional<SceneError> RenderScene::SetMaterialColor(MaterialId id,
                                                            const glm::vec4& linearRgba)
    {
        constexpr std::string_view operation = "SetMaterialColor";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::materials, operation))
        {
            return error;
        }
        if (!math::IsFinite(linearRgba))
        {
            return SceneError{SceneErrorKind::NonFiniteColor, operation, "linearRgba", id};
        }
        auto& slot = m_Impl->materials[id.GetSlot()];
        if (slot.value->linearRgba == linearRgba)
        {
            return std::nullopt;
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return error;
        }
        slot.value->linearRgba = linearRgba;
        slot.dirtyRevision = ++m_Impl->acceptedRevision;
        return std::nullopt;
    }

    std::optional<SceneError> RenderScene::DestroyMaterial(MaterialId id)
    {
        constexpr std::string_view operation = "DestroyMaterial";
        if (auto error = Impl::ValidateId(m_Impl.get(), id, &Impl::materials, operation))
        {
            return error;
        }
        auto& slot = m_Impl->materials[id.GetSlot()];
        if (slot.value->references != 0)
        {
            return SceneError{SceneErrorKind::InUse, operation, "id", id};
        }
        if (auto error = m_Impl->CheckRevision(operation))
        {
            return error;
        }
        m_Impl->materials.Delete(id.GetSlot(), ++m_Impl->acceptedRevision);
        return std::nullopt;
    }
}
