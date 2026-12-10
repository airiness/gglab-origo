#pragma once

#include <origo/render/SceneSession.h>

#include <array>
#include <string_view>

namespace origo::viewer
{
    namespace tests
    {
        struct ViewerSceneTestAccess;
    }

    enum class InstanceKey
    {
        Left,
        Right
    };

    struct SceneInstance
    {
        InstanceKey key;
        std::string_view name;
        render::InstanceId id;
        glm::vec3 translation;
        bool rasterEnabled = true;
        std::array<std::optional<render::MaterialId>, 2> overrides{};
    };

    // Application state shared by the fixed check and the property panel.
    class ViewerScene
    {
    public:
        static ViewerScene Create();
        static ViewerScene CreateRasterFixture();

        [[nodiscard]] render::RenderScene& GetScene() { return m_Scene; }
        [[nodiscard]] const std::array<SceneInstance, 2>& GetInstances() const
        {
            return m_Instances;
        }
        [[nodiscard]] const SceneInstance& GetSelected() const;
        [[nodiscard]] const SceneInstance& GetInstance(InstanceKey key) const;
        [[nodiscard]] const SceneInstance* FindInstance(render::InstanceId id) const;
        [[nodiscard]] std::string_view GetInstanceName(render::InstanceId id) const;
        [[nodiscard]] std::array<render::SceneProbeRequest, 4> GetProbeRequests() const;
        [[nodiscard]] render::GeometryId GetGeometry() const { return m_Geometry; }
        [[nodiscard]] const std::array<render::MaterialId, 2>& GetMaterials() const
        {
            return m_Materials;
        }

        void Select(InstanceKey key) { m_Selected = key; }
        [[nodiscard]] std::optional<render::SceneError>
        SetSelectedTranslation(glm::vec3 translation);
        [[nodiscard]] std::optional<render::SceneError> SetSelectedRasterEnabled(bool enabled);
        [[nodiscard]] std::optional<render::SceneError>
        SetSelectedMaterialOverride(uint32_t section, std::optional<render::MaterialId> material);

    private:
        static ViewerScene Create(bool withGeometry);
        friend struct tests::ViewerSceneTestAccess;
        ViewerScene(render::RenderScene scene, std::array<SceneInstance, 2> instances,
                    render::GeometryId geometry, std::array<render::MaterialId, 2> materials);
        [[nodiscard]] size_t FindInstanceIndex(InstanceKey key) const;

        render::RenderScene m_Scene;
        std::array<SceneInstance, 2> m_Instances;
        render::GeometryId m_Geometry;
        std::array<render::MaterialId, 2> m_Materials;
        InstanceKey m_Selected = InstanceKey::Left;
    };
}
