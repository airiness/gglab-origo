#include "HubUi.h"

#include <algorithm>
#include <cmath>

#include <imgui.h>

namespace origo::hub
{
    namespace
    {
        constexpr ImU32 kInk = IM_COL32(237, 241, 244, 255);
        constexpr ImU32 kMuted = IM_COL32(161, 173, 189, 255);
        constexpr ImU32 kGold = IM_COL32(253, 184, 104, 255);
        constexpr ImU32 kMint = IM_COL32(97, 218, 197, 255);

        void DrawCourtyard(ImDrawList& draw, float x, float y)
        {
            draw.AddEllipseFilled({x, y + 30}, {81, 8}, IM_COL32(14, 19, 25, 180));
            draw.AddRectFilled({x - 59, y + 14}, {x + 59, y + 29}, IM_COL32(139, 123, 108, 255));
            draw.AddQuadFilled({x - 59, y + 14}, {x - 38, y + 4}, {x + 77, y + 4}, {x + 59, y + 14},
                               IM_COL32(224, 204, 179, 255));
            draw.AddQuadFilled({x + 59, y + 14}, {x + 77, y + 4}, {x + 77, y + 19},
                               {x + 59, y + 29}, IM_COL32(91, 80, 76, 255));
            draw.AddCircle({x - 10, y - 18}, 23, IM_COL32(172, 95, 58, 255), 48, 12);
            draw.AddCircle({x - 15, y - 18}, 23, kGold, 48, 11);
            draw.AddCircleFilled({x + 30, y - 5}, 16, IM_COL32(196, 187, 172, 255));
            draw.AddCircleFilled({x + 27, y - 8}, 13, IM_COL32(248, 238, 216, 255));
        }

        void DrawLayers(ImDrawList& draw, float x, float y)
        {
            for (int layer = 2; layer >= 0; --layer)
            {
                const auto h = y + 15 * layer - 19;
                const ImU32 color = layer == 0   ? kMint
                                    : layer == 1 ? IM_COL32(45, 140, 143, 255)
                                                 : IM_COL32(42, 87, 108, 255);
                draw.AddQuadFilled({x, h - 26}, {x + 64, h}, {x, h + 26}, {x - 64, h}, color);
            }
        }

        bool ChoiceButton(Choice choice, bool selected, float width, bool compact = false)
        {
            const bool courtyard = choice == Choice::Courtyard;
            const auto accent = courtyard ? kGold : kMint;
            const auto p = ImGui::GetCursorScreenPos();
            const float height = compact ? 34.0f : 204.0f;
            const bool pressed = ImGui::InvisibleButton(
                courtyard ? "Courtyard" : "Clear", {width, height}, ImGuiButtonFlags_EnableNav);
            const bool focused = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            auto& draw = *ImGui::GetWindowDrawList();
            const ImVec2 end{p.x + width, p.y + height};
            draw.AddRectFilled(p, end,
                               focused ? IM_COL32(40, 48, 60, 255) : IM_COL32(30, 36, 47, 255), 9);
            draw.AddRect(p, end,
                         selected  ? accent
                         : focused ? kMuted
                                   : IM_COL32(52, 61, 75, 255),
                         9, 0, selected ? 2.0f : 1.0f);
            if (compact)
            {
                draw.AddText({p.x + 12, p.y + 10}, selected ? accent : kInk,
                             courtyard ? "Viewer / Courtyard" : "Sandbox / Clear");
                return pressed;
            }
            if (selected)
            {
                draw.AddCircleFilled({end.x - 21, p.y + 21}, 4, accent);
            }
            const auto center = std::floor(p.x + width / 2);
            if (courtyard)
            {
                DrawCourtyard(draw, center, p.y + 74);
            }
            else
            {
                DrawLayers(draw, center, p.y + 74);
            }
            draw.AddText({p.x + 20, p.y + 134}, accent, courtyard ? "VIEWER" : "SANDBOX");
            draw.AddText(ImGui::GetFont(), 26, {p.x + 19, p.y + 154}, kInk,
                         courtyard ? "Courtyard" : "Clear");
            return pressed;
        }
    }

    void DrawHub(const char* backend, const char* adapter, Choice& selected)
    {
        const auto size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        if (ImGui::Begin("Origo Hub", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoScrollWithMouse))
        {
            if (size.x < 416 || size.y < 340)
            {
                const auto width = std::max(1.0f, size.x - 24);
                const auto top = std::max(6.0f, (size.y - 122) / 2);
                ImGui::SetCursorPos({12, top});
                ImGui::BeginGroup();
                if (size.y >= 140)
                {
                    ImGui::Text("Origo Hub   /   %s", backend);
                    ImGui::Spacing();
                }
                if (ChoiceButton(Choice::Courtyard, selected == Choice::Courtyard, width, true))
                {
                    selected = Choice::Courtyard;
                }
                if (ChoiceButton(Choice::Clear, selected == Choice::Clear, width, true))
                {
                    selected = Choice::Clear;
                }
                ImGui::EndGroup();
                ImGui::End();
                ImGui::PopStyleVar();
                return;
            }
            const auto width = std::min(size.x - 56, 660.0f);
            const auto left = std::floor(std::max(12.0f, (size.x - width) / 2));
            const auto top = std::floor(std::max(12.0f, (size.y - 310) / 2));
            auto& draw = *ImGui::GetWindowDrawList();
            draw.AddText(ImGui::GetFont(), 26, {left, top}, kInk, "Origo Hub");
            const auto labelX = left + width - ImGui::CalcTextSize(backend).x;
            draw.AddCircleFilled({labelX - 12, top + 13}, 3, kMint);
            draw.AddText({labelX, top + 7}, kMuted, backend);
            draw.AddText({left, top + 32}, kMuted, adapter);
            const auto cardWidth = std::floor((width - 16) / 2);
            ImGui::SetCursorScreenPos({left, top + 68});
            if (ChoiceButton(Choice::Courtyard, selected == Choice::Courtyard, cardWidth))
            {
                selected = Choice::Courtyard;
            }
            ImGui::SameLine(0, 16);
            if (ChoiceButton(Choice::Clear, selected == Choice::Clear, cardWidth))
            {
                selected = Choice::Clear;
            }
            draw.AddText({left, top + 297}, kMuted,
                         selected == Choice::Courtyard ? "Selected   Viewer / Courtyard"
                                                       : "Selected   Sandbox / Clear");
            constexpr const char* hint = "Tab + Enter";
            draw.AddText({left + width - ImGui::CalcTextSize(hint).x, top + 297}, kMuted, hint);
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
}
