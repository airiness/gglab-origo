#pragma once

#include <origo/render/SceneSession.h>

#include <string_view>
#include <vector>

namespace origo::viewer
{
    // Budget for the bundled scenes, with room for edits while old blocks retire.
    inline constexpr uint64_t kViewerGeometryStorageBytes = 128 * 1024;
    inline constexpr uint32_t kFixtureMapCapacity = 4;
    inline constexpr uint32_t kCourtyardMapCapacity = 25;
    inline constexpr uint32_t kCourtyardInstances = 9;

    class OrbitCamera;
    enum class CourtyardShot;

    namespace tests
    {
        struct ViewerSceneTestAccess;
    }

    struct SceneMaterial
    {
        render::MaterialId id;
        const char* label;
    };

    struct SceneInstance
    {
        render::InstanceId id;
        render::GeometryId geometry;
        std::string_view name;
        const char* label;
        glm::mat4 transform{1.0f};
        bool rasterEnabled = true;
        std::vector<std::optional<render::MaterialId>> overrides;

        [[nodiscard]] glm::vec3 GetTranslation() const { return glm::vec3(transform[3]); }
    };

    struct FixtureInstances
    {
        render::InstanceId left;
        render::InstanceId right;
    };

    // The Viewer tracks its selection by scene identity, not by position in the UI list.
    class ViewerScene
    {
    public:
        static ViewerScene CreateProbeFixture();
        static ViewerScene CreateRasterFixture();
        static ViewerScene CreateCourtyard(double animationTime = 0);
        static ViewerScene CreateCourtyardForShot(CourtyardShot shot);

        // Snapshot the current view without advancing input, animation or scene state.
        // The host can attach observations and owns submission and output settlement.
        [[nodiscard]] render::SceneViewRequest MakeViewRequest(const OrbitCamera& camera,
                                                               rhi::Extent2D extent,
                                                               bool directionalLight = true) const;

        [[nodiscard]] const char* GetName() const { return m_Name; }
        [[nodiscard]] bool IsFixture() const { return m_Fixture.has_value(); }
        [[nodiscard]] const FixtureInstances& GetFixture() const { return m_Fixture.value(); }
        [[nodiscard]] render::RenderScene& GetScene() { return m_Scene; }
        [[nodiscard]] std::span<const SceneInstance> GetInstances() const { return m_Instances; }
        [[nodiscard]] std::span<const SceneMaterial> GetMaterials() const { return m_Materials; }
        [[nodiscard]] const SceneInstance& GetSelected() const;
        [[nodiscard]] const SceneInstance* FindInstance(render::InstanceId id) const;
        [[nodiscard]] std::string_view GetInstanceName(render::InstanceId id) const;
        [[nodiscard]] std::vector<render::SceneProbeRequest>
        GetProbeRequests(std::optional<uint32_t> selectedSection = {}) const;

        [[nodiscard]] std::optional<double> GetAnimationPhaseSeconds() const;
        [[nodiscard]] bool IsAnimationSelectionPaused() const;
        // Sample a deterministic pose, independent of selection or a wall clock.
        [[nodiscard]] std::optional<render::SceneError> SetAnimationTime(double seconds);
        [[nodiscard]] std::optional<render::SceneError> AdvanceAnimation(double elapsedSeconds);

        bool Select(render::InstanceId id);
        [[nodiscard]] std::optional<render::SceneError>
        SetSelectedTranslation(glm::vec3 translation);
        [[nodiscard]] std::optional<render::SceneError> SetSelectedRasterEnabled(bool enabled);
        [[nodiscard]] std::optional<render::SceneError>
        SetSelectedMaterialOverride(uint32_t section, std::optional<render::MaterialId> material,
                                    std::optional<render::SceneOverrideEdit>* accepted = nullptr);

    private:
        static ViewerScene CreateFixture(bool withGeometry);
        friend struct tests::ViewerSceneTestAccess;
        ViewerScene(const char* name, render::RenderScene scene,
                    std::vector<SceneInstance> instances, std::vector<SceneMaterial> materials,
                    render::InstanceId selected, std::optional<FixtureInstances> fixture = {});
        [[nodiscard]] SceneInstance& EditInstance(render::InstanceId id);

        struct SculptureSpin
        {
            render::InstanceId instance;
            glm::mat4 restTransform;
            double phaseSeconds = 0;
        };

        const char* m_Name;
        render::RenderScene m_Scene;
        std::vector<SceneInstance> m_Instances;
        std::vector<SceneMaterial> m_Materials;
        render::InstanceId m_Selected;
        std::optional<FixtureInstances> m_Fixture;
        std::optional<SculptureSpin> m_Spin;
    };
}
