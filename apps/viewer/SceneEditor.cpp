#include "SceneEditor.h"
#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#include "WindowDiagnostics.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <format>
#include <imgui.h>

namespace origo::viewer
{
    bool SceneEditor::Apply(std::optional<uint32_t>& probeSection,
                            std::optional<render::SceneOverrideEdit>* accepted)
    {
        const auto [id, edit] = *m_Edit;
        m_Edit.reset();
        core::Require(m_Scene.Select(id), "Cannot edit an unknown Viewer instance");
        std::optional<render::SceneError> error;
        std::optional<uint32_t> section;
        if (const auto* translation = std::get_if<glm::vec3>(&edit))
        {
            error = m_Scene.SetSelectedTranslation(*translation);
        }
        else if (const auto* enabled = std::get_if<bool>(&edit))
        {
            error = m_Scene.SetSelectedRasterEnabled(*enabled);
        }
        else
        {
            const auto& change = std::get<SectionMaterial>(edit);
            section = change.section;
            error = m_Scene.SetSelectedMaterialOverride(change.section, change.material, accepted);
        }
        if (error)
        {
            m_Error = FormatError(*error);
            return false;
        }
        m_Error.reset();
        probeSection = section;
        if (const auto* p = std::get_if<glm::vec3>(&edit); m_Diagnostics && p)
        {
            const auto& selected = m_Scene.GetSelected();
            Emit({{"event", "edit"},
                  {"key", selected.name},
                  {"instance", ObjectId(selected.id)},
                  {"translation", {p->x, p->y, p->z}}});
        }
        return true;
    }

    bool SceneEditor::Draw()
    {
        bool requestProbe = false;
        const auto choice = [&](const SceneInstance& instance, ImVec2 size)
        {
            if (ImGui::Selectable(instance.label, m_Scene.GetSelected().id == instance.id,
                                  ImGuiSelectableFlags_None, size))
            {
                core::Require(m_Scene.Select(instance.id),
                              "Cannot select an unknown Viewer instance");
                m_Draft = instance.GetTranslation();
                m_Error.reset();
                requestProbe = !m_Scene.IsFixture();
            }
            ReportControl(m_Diagnostics, instance.label);
        };
        if (m_Scene.IsFixture())
        {
            for (const auto& instance : m_Scene.GetInstances())
            {
                choice(instance, {100, 0});
                ImGui::SameLine();
            }
            ImGui::NewLine();
        }
        else if (ImGui::BeginListBox("##instances",
                                     {-FLT_MIN, 5.5f * ImGui::GetTextLineHeightWithSpacing()}))
        {
            for (const auto& instance : m_Scene.GetInstances())
            {
                choice(instance, {});
            }
            ImGui::EndListBox();
        }
        const auto& selected = m_Scene.GetSelected();
        ImGui::Text("Slot %u | Generation %u", selected.id.GetSlot(), selected.id.GetGeneration());
        const auto translation = selected.GetTranslation();
        ImGui::Text("Accepted translation  (%.3f, %.3f, %.3f)", translation.x, translation.y,
                    translation.z);
        constexpr std::array kAxes{"X", "Y", "Z"};
        for (int axis = 0; axis < m_Draft.length(); ++axis)
        {
            ImGui::SetNextItemWidth(65);
            ImGui::InputFloat(kAxes[axis], &m_Draft[axis], 0, 0, "%.3f",
                              ImGuiInputTextFlags_AutoSelectAll);
            ReportControl(m_Diagnostics, kAxes[axis]);
            ImGui::SameLine();
        }
        if (ImGui::Button("Apply"))
        {
            m_Edit.emplace(selected.id, m_Draft);
        }
        ReportControl(m_Diagnostics, "Apply");
        auto enabled = selected.rasterEnabled;
        if (ImGui::Checkbox("Raster enabled", &enabled))
        {
            m_Edit.emplace(selected.id, enabled);
        }
        ReportControl(m_Diagnostics, "Raster enabled");
        for (uint32_t section = 0; section < selected.overrides.size(); ++section)
        {
            DrawMaterial(selected, section);
        }
        if (m_Error)
        {
            ImGui::TextWrapped("%s", m_Error->c_str());
        }
        return requestProbe;
    }

    void SceneEditor::DrawMaterial(const SceneInstance& selected, uint32_t section)
    {
        const auto materials = m_Scene.GetMaterials();
        const auto current = selected.overrides[section];
        if (!m_Scene.IsFixture())
        {
            const auto material = std::ranges::find(
                materials, current.value_or(render::MaterialId{}), &SceneMaterial::id);
            const auto label = std::format("Section {}", section);
            ImGui::SetNextItemWidth(130);
            if (ImGui::BeginCombo(label.c_str(),
                                  material == materials.end() ? "Default" : material->label))
            {
                if (ImGui::Selectable("Default", !current))
                {
                    m_Edit.emplace(selected.id, SectionMaterial{section, std::nullopt});
                }
                for (const auto& choice : materials)
                {
                    if (ImGui::Selectable(choice.label, current == choice.id))
                    {
                        m_Edit.emplace(selected.id, SectionMaterial{section, choice.id});
                    }
                }
                ImGui::EndCombo();
            }
            return;
        }
        ImGui::PushID(static_cast<int>(section));
        ImGui::Text("Section %u", section);
        constexpr std::array kLabels{"Default", "Red", "Green"};
        const std::array<std::optional<render::MaterialId>, kLabels.size()> choices{
            std::nullopt, materials[0].id, materials[1].id};
        for (size_t i = 0; i < choices.size(); ++i)
        {
            ImGui::SameLine();
            if (ImGui::RadioButton(kLabels[i], current == choices[i]))
            {
                m_Edit.emplace(selected.id, SectionMaterial{section, choices[i]});
            }
            if (m_Diagnostics)
            {
                ReportControl(m_Diagnostics,
                              std::format("Section {} {}", section, kLabels[i]).c_str());
            }
        }
        ImGui::PopID();
    }
}
