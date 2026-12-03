#pragma once

#include <cstdint>

namespace origo::render
{
    class RenderScene;

    namespace detail
    {
        struct GeometryTag;
        struct InstanceTag;
        struct MaterialTag;
    }

    template <typename Tag> class SceneObjectId
    {
    public:
        SceneObjectId() = default;
        bool operator==(const SceneObjectId&) const = default;

        [[nodiscard]] uint64_t GetSceneId() const { return m_SceneId; }
        [[nodiscard]] uint32_t GetSlot() const { return m_Slot; }
        [[nodiscard]] uint32_t GetGeneration() const { return m_Generation; }

    private:
        friend class RenderScene;

        SceneObjectId(uint64_t sceneId, uint32_t slot, uint32_t generation)
            : m_SceneId(sceneId), m_Slot(slot), m_Generation(generation)
        {
        }

        uint64_t m_SceneId = 0;
        uint32_t m_Slot = 0;
        uint32_t m_Generation = 0;
    };

    using GeometryId = SceneObjectId<detail::GeometryTag>;
    using InstanceId = SceneObjectId<detail::InstanceTag>;
    using MaterialId = SceneObjectId<detail::MaterialTag>;
}
