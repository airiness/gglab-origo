#pragma once

#include "Offscreen.h"
#include "World.h"

namespace origo::foundry
{
    template <typename Tag> Json Identity(render::SceneObjectId<Tag> id)
    {
        return {id.GetSceneId(), id.GetSlot(), id.GetGeneration()};
    }

    template <typename T> auto Bits(const T& value)
    {
        return std::bit_cast<std::array<uint32_t, sizeof(T) / sizeof(float)>>(value);
    }

    struct Appearance
    {
        size_t mesh = 0;
        std::optional<size_t> faceMaterial{};
    };

    struct Desired
    {
        glm::mat4 transform;
        render::GeometryId geometry;
        std::optional<render::MaterialId> faceMaterial;
    };

    using Target = std::map<ObjectId, Desired>;

    class SceneAdapter
    {
    public:
        SceneAdapter(render::RenderScene& scene, Json& history, const Plan& plan);
        Target Warmup() const;
        Target Sample(const World& world, Appearance appearance = {}) const;
        std::optional<render::SceneError> Apply(const Target& target,
                                                render::SceneSession& session);
        void Commit(const render::ScenePublishReceipt& receipt, render::SceneSessionState state);
        size_t Size() const { return m_Accepted.size(); }
        std::optional<render::SceneSection> Selection() const;
        const auto& LastEdit() const { return m_LastEdit; }

    private:
        struct Binding
        {
            render::InstanceId instance;
            Desired value;
        };

        render::RenderScene& m_Scene;
        Json& m_History;
        const Plan& m_Plan;
        std::array<render::MaterialId, 2> m_Materials;
        std::array<render::GeometryId, 2> m_Geometries;
        std::map<ObjectId, Binding> m_Accepted;
        std::optional<render::SceneOverrideEdit> m_LastEdit;
        uint64_t m_PublishedSequence = 0;
    };
}
