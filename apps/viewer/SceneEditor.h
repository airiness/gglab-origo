#pragma once

#include <origo/viewer/ViewerScene.h>

#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace origo::viewer
{
    // Draw edits a draft. The host applies the pending change before the next submission.
    class SceneEditor
    {
    public:
        SceneEditor(ViewerScene& scene, bool diagnostics)
            : m_Scene(scene), m_Diagnostics(diagnostics),
              m_Draft(scene.GetSelected().GetTranslation())
        {
        }

        // A selection change can require a new probe even without an edit.
        [[nodiscard]] bool Draw();
        [[nodiscard]] bool HasEdit() const { return m_Edit.has_value(); }
        [[nodiscard]] bool Apply(std::optional<uint32_t>& probeSection,
                                 std::optional<render::SceneOverrideEdit>* accepted = nullptr);

    private:
        struct SectionMaterial
        {
            uint32_t section;
            std::optional<render::MaterialId> material;
        };
        using Edit = std::variant<glm::vec3, bool, SectionMaterial>;

        void DrawMaterial(const SceneInstance& selected, uint32_t section);

        ViewerScene& m_Scene;
        bool m_Diagnostics;
        glm::vec3 m_Draft;
        std::optional<std::pair<render::InstanceId, Edit>> m_Edit;
        std::optional<std::string> m_Error;
    };
}
