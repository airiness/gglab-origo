#include <origo/render/RenderScene.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <new>
#include <utility>
#include <vector>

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

        bool IsFinite(const std::array<float, 4>& color)
        {
            return std::ranges::all_of(color, [](float value) { return std::isfinite(value); });
        }
    }

    struct RenderScene::Impl
    {
        struct MaterialSlot
        {
            uint32_t generation = 1;
            std::optional<MaterialDesc> material;
        };

        explicit Impl(const SceneDesc& value) : desc(value) {}

        SceneDesc desc;
        uint64_t id = 0;
        std::vector<MaterialSlot> materials;
    };

    RenderScene::RenderScene(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    RenderScene::~RenderScene() = default;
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
        if (!IsFinite(desc.linearRgba))
        {
            return SceneError{SceneErrorKind::NonFiniteColor, operation, "linearRgba"};
        }
        if (m_Impl->materials.size() == m_Impl->desc.materialCapacity)
        {
            return SceneError{SceneErrorKind::OutOfCapacity, operation, "materialCapacity"};
        }

        const auto slot = static_cast<uint32_t>(m_Impl->materials.size());
        try
        {
            m_Impl->materials.push_back(Impl::MaterialSlot{.material = desc});
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, operation, "materialCapacity"};
        }
        return MaterialId(m_Impl->id, slot, m_Impl->materials.back().generation);
    }

    std::optional<SceneError> RenderScene::ValidateMaterialId(MaterialId id,
                                                              std::string_view operation) const
    {
        if (!m_Impl)
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "id", id};
        }
        if (id.GetGeneration() == 0)
        {
            return SceneError{SceneErrorKind::InvalidId, operation, "id", id};
        }
        if (id.GetSceneId() != m_Impl->id)
        {
            return SceneError{SceneErrorKind::ForeignScene, operation, "id", id};
        }
        if (id.GetSlot() >= m_Impl->materials.size())
        {
            return SceneError{SceneErrorKind::InvalidId, operation, "id", id};
        }
        const auto& entry = m_Impl->materials[id.GetSlot()];
        if (!entry.material || entry.generation != id.GetGeneration())
        {
            return SceneError{SceneErrorKind::StaleId, operation, "id", id};
        }
        return std::nullopt;
    }

    std::optional<SceneError> RenderScene::SetMaterialColor(MaterialId id,
                                                            const std::array<float, 4>& linearRgba)
    {
        constexpr std::string_view operation = "SetMaterialColor";
        if (auto error = ValidateMaterialId(id, operation))
        {
            return error;
        }
        if (!IsFinite(linearRgba))
        {
            return SceneError{SceneErrorKind::NonFiniteColor, operation, "linearRgba", id};
        }
        m_Impl->materials[id.GetSlot()].material->linearRgba = linearRgba;
        return std::nullopt;
    }

    std::optional<SceneError> RenderScene::DestroyMaterial(MaterialId id)
    {
        if (auto error = ValidateMaterialId(id, "DestroyMaterial"))
        {
            return error;
        }
        // Preserve the slot and its generation after discarding the material.
        m_Impl->materials[id.GetSlot()].material.reset();
        return std::nullopt;
    }
}
