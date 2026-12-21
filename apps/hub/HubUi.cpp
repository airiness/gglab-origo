#include "HubUi.h"

#include "Console.h"

#include <algorithm>
#include <cmath>
#include <format>

#include <imgui.h>

namespace origo::hub
{
    namespace
    {
        constexpr ImVec2 kMinPanelSize{736, 564};
        constexpr ImVec2 kMaxPanelSize{960, 650};
        constexpr float kScrollbarSize = 10;
        constexpr float kFooterHeight = 53;
        constexpr float kPaneBottomInset = kFooterHeight + 19;
        constexpr float kActionHeight = 38;
        constexpr float kLabelWidth = 120;
        constexpr float kFieldGap = 6;
        constexpr float kRowGap = 7;

        float ItemBottom()
        {
            return ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y + ImGui::GetScrollY();
        }

        constexpr ImU32 kInk = IM_COL32(237, 241, 244, 255);
        constexpr ImU32 kMuted = IM_COL32(161, 173, 189, 255);
        constexpr ImU32 kGold = IM_COL32(253, 184, 104, 255);
        constexpr ImU32 kMint = IM_COL32(97, 218, 197, 255);

        bool OptionButton(const char* label, float width, bool active)
        {
            if (active)
            {
                ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(34, 79, 79, 255));
                ImGui::PushStyleColor(ImGuiCol_Text, kMint);
            }
            const bool pressed = ImGui::Button(label, {width, 30});
            if (active)
            {
                ImGui::PopStyleColor(2);
            }
            return pressed;
        }

        void DrawTerminal(ImDrawList& draw, float x, float y)
        {
            draw.AddRect({x - 38, y - 24}, {x + 38, y + 24}, kGold, 6, 0, 3);
            const ImVec2 prompt[] = {{x - 22, y - 9}, {x - 13, y}, {x - 22, y + 9}};
            draw.AddPolyline(prompt, 3, kGold, 0, 3);
            draw.AddLine({x - 6, y + 9}, {x + 14, y + 9}, kGold, 3);
        }

        void DrawCourtyard(ImDrawList& draw, float x, float y)
        {
            draw.AddEllipseFilled({x, y + 23}, {59, 6}, IM_COL32(14, 19, 25, 180));
            draw.AddRectFilled({x - 43, y + 12}, {x + 43, y + 23}, IM_COL32(139, 123, 108, 255));
            draw.AddQuadFilled({x - 43, y + 12}, {x - 28, y + 4}, {x + 56, y + 4}, {x + 43, y + 12},
                               IM_COL32(224, 204, 179, 255));
            draw.AddQuadFilled({x + 43, y + 12}, {x + 56, y + 4}, {x + 56, y + 15},
                               {x + 43, y + 23}, IM_COL32(91, 80, 76, 255));
            draw.AddCircle({x - 7, y - 12}, 17, IM_COL32(172, 95, 58, 255), 40, 9);
            draw.AddCircle({x - 11, y - 12}, 17, kGold, 40, 8);
            draw.AddCircleFilled({x + 22, y - 4}, 12, IM_COL32(196, 187, 172, 255));
            draw.AddCircleFilled({x + 19, y - 6}, 10, IM_COL32(248, 238, 216, 255));
        }

        void DrawLayers(ImDrawList& draw, float x, float y)
        {
            for (int layer = 2; layer >= 0; --layer)
            {
                const auto h = y + 10 * layer - 10;
                const ImU32 color = layer == 0   ? kMint
                                    : layer == 1 ? IM_COL32(45, 140, 143, 255)
                                                 : IM_COL32(42, 87, 108, 255);
                draw.AddQuadFilled({x, h - 18}, {x + 46, h}, {x, h + 18}, {x - 46, h}, color);
            }
        }

        std::string FitStatus(const std::string& text, float width)
        {
            if (ImGui::CalcTextSize(text.c_str()).x <= width)
            {
                return text;
            }
            // Preserve the filename when a deployment path would hide the missing asset.
            std::string suffix = "...";
            const auto slash = text.find_last_of("/\\");
            if (slash != std::string::npos &&
                ImGui::CalcTextSize(text.c_str() + slash).x < width * 0.5f)
            {
                suffix += text.substr(slash);
            }
            const auto available = std::max(1.0f, width - ImGui::CalcTextSize(suffix.c_str()).x);
            const char* end = nullptr;
            ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), available, 0, text.c_str(),
                                            nullptr, &end);
            return std::string(text.c_str(), end) + suffix;
        }

        constexpr ImU32 kLine = IM_COL32(48, 58, 72, 255);

        ImVec2 At(float x, float y)
        {
            const auto origin = ImGui::GetWindowPos();
            return {origin.x + x - ImGui::GetScrollX(), origin.y + y - ImGui::GetScrollY()};
        }

        void Label(float x, float y, const char* text, ImU32 color = kMuted, float size = 13)
        {
            ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), size, At(x, y), color, text);
        }

        void Hint(const std::string& text)
        {
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && ImGui::BeginTooltip())
            {
                ImGui::PushTextWrapPos(440);
                ImGui::TextUnformatted(text.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }

        void Style()
        {
            auto& style = ImGui::GetStyle();
            style.WindowPadding = {10, 9};
            style.FramePadding = {10, 8};
            style.FrameRounding = 5;
            style.PopupRounding = 6;
            style.ScrollbarSize = kScrollbarSize;
            style.ItemSpacing = {8, 6};
            auto& colors = style.Colors;
            colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(kInk);
            colors[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(kMuted);
            colors[ImGuiCol_PopupBg] = {0.09f, 0.12f, 0.16f, 1};
            colors[ImGuiCol_FrameBg] = colors[ImGuiCol_Button] = {0.16f, 0.20f, 0.26f, 1};
            colors[ImGuiCol_Header] = {0.14f, 0.19f, 0.25f, 1};
            colors[ImGuiCol_FrameBgHovered] = colors[ImGuiCol_ButtonHovered] =
                colors[ImGuiCol_HeaderHovered] = {0.21f, 0.27f, 0.34f, 1};
            colors[ImGuiCol_ButtonActive] = colors[ImGuiCol_HeaderActive] =
                colors[ImGuiCol_FrameBgActive] = {0.16f, 0.35f, 0.38f, 1};
            colors[ImGuiCol_CheckMark] = colors[ImGuiCol_NavCursor] =
                ImGui::ColorConvertU32ToFloat4(kMint);
        }

        std::string ModeError(const Request& request)
        {
            if (!Available(request.backend))
            {
                return std::format("{} is not compiled into this build.",
                                   BackendName(request.backend));
            }
            return MakeCommand(request).Error();
        }
    }

    HubUi::HubUi(Preferences& preferences, bool background)
        : m_Preferences(preferences), m_Background(background),
          m_OtherAdapter(preferences.saved.otherAdapter)
    {
        m_Draft.backend = preferences.saved.last.backend;
        Select(preferences.saved.last);
    }

    void HubUi::RecordControl(const char* name)
    {
        if (m_Background && ImGui::IsItemVisible())
        {
            const auto min = ImGui::GetItemRectMin();
            const auto max = ImGui::GetItemRectMax();
            m_Controls.push_back({name, static_cast<int>(min.x), static_cast<int>(min.y),
                                  static_cast<int>(max.x), static_cast<int>(max.y)});
        }
    }

    void HubUi::ChangeBackend(rhi::BackendKind backend)
    {
        if (backend != m_Draft.backend)
        {
            m_Draft.backend = backend;
            std::swap(m_Draft.adapter, m_OtherAdapter);
            m_Adapters.reset();
        }
    }

    void HubUi::Select(const Request& request)
    {
        ChangeBackend(request.backend);
        m_Draft.choice = request.choice;
        m_Draft.adapter = request.adapter;
        if (IsShot(request.choice))
        {
            m_Shot = request.choice;
        }
        if (IsConsole(request.choice))
        {
            m_Console = request.choice;
        }
        if (IsViewer(request.choice))
        {
            m_Draft.diagnostics = request.diagnostics;
            m_Draft.work = request.work;
            m_Draft.workCapacity = request.workCapacity;
        }
        if (request.choice == Choice::Courtyard)
        {
            m_Paused = request.animationTime.has_value();
            if (m_Paused)
            {
                m_Seconds = *request.animationTime;
            }
        }
    }

    Request HubUi::Current() const
    {
        auto request = m_Draft;
        if (request.choice == Choice::Courtyard && m_Paused)
        {
            request.animationTime = m_Seconds;
        }
        if (!IsViewer(request.choice))
        {
            request.diagnostics = false;
            request.work = WorkMode::None;
        }
        if (request.work == WorkMode::None)
        {
            request.workCapacity.reset();
        }
        return request;
    }

    bool HubUi::Navigation(float width, float height)
    {
        bool launch = false;
        constexpr float kRowStride = 32;
        constexpr float kGroupGap = 13;
        constexpr float kLabelHeight = 24;
        float y = 78;
        const auto group = [&](const char* title, ImU32 color)
        {
            Label(26, y, title, color);
            y += kLabelHeight;
        };
        const auto item = [&](Choice choice, const char* name, const char* title)
        {
            ImGui::SetCursorPos({26, y});
            const auto reason = ModeError({choice, m_Draft.backend});
            const bool disabled = !reason.empty() && Available(m_Draft.backend);
            ImGui::BeginDisabled(disabled);
            if (ImGui::Selectable(title, m_Draft.choice == choice,
                                  ImGuiSelectableFlags_AllowDoubleClick, {width, 26}))
            {
                m_Draft.choice = choice;
                launch = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            }
            RecordControl(name);
            ImGui::EndDisabled();
            if (disabled)
            {
                Label(width - 3, y + 7, "n/a");
                Hint(reason);
            }
            y += kRowStride;
        };
        group("VIEWER", kGold);
        item(Choice::Courtyard, "courtyard", "Courtyard");
        item(m_Shot, "fixed-shot", "Fixed shot");
        item(Choice::Fixture, "fixture", "Raster Fixture");
        y += kGroupGap;
        group("SANDBOX", kMint);
        item(Choice::Clear, "clear", "Clear");
        item(Choice::Triangle, "triangle", "Triangle");
        item(Choice::Menu, "menu", "Interactive Menu");
        y += kGroupGap;
        group("CONSOLE", kGold);
        item(m_Console, "console", "GPU adapters");
        y += kGroupGap;
        group("FAVORITES", kMint);
        const float favoritesTop = y;
        ImGui::SetCursorPos({22, favoritesTop});
        if (ImGui::BeginChild("Favorites", {width + 8, height - kPaneBottomInset - favoritesTop}))
        {
            const auto& favorites = m_Preferences.saved.favorites;
            if (favorites.empty())
            {
                ImGui::TextDisabled("  Save a setup to reuse it.");
            }
            for (size_t i = 0; i < favorites.size(); ++i)
            {
                const auto& favorite = favorites[i];
                const auto reason = ModeError(favorite);
                ImGui::PushID(static_cast<int>(i));
                std::string mode = Title(favorite.choice);
                if (favorite.animationTime)
                {
                    mode += std::format(" {}s", *favorite.animationTime);
                }
                // Lead with the work setting so a narrow sidebar cannot clip the capacity.
                if (favorite.work != WorkMode::None)
                {
                    mode = std::format(
                        "{}:{} / {}", favorite.work == WorkMode::Detailed ? "Detailed" : "Stats",
                        favorite.workCapacity ? std::to_string(*favorite.workCapacity) : "auto",
                        mode);
                }
                const auto label = std::format("{}{} / {}", reason.empty() ? "" : "! ", mode,
                                               BackendName(favorite.backend));
                if (ImGui::Selectable(label.c_str(), favorite == Current(),
                                      ImGuiSelectableFlags_AllowDoubleClick, {0, 26}))
                {
                    Select(favorite);
                    launch = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                }
                if (m_Background)
                {
                    RecordControl(std::format("favorite.{}", i).c_str());
                }
                if (ImGui::IsItemHovered())
                {
                    Hint(reason.empty() ? MakeCommand(favorite).Preview() : reason);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        return launch;
    }

    float HubUi::DeviceFields(float x, float width)
    {
        Label(x, 169, "App backend");
        const float field = x + kLabelWidth;
        const float span = width - kLabelWidth;
        const float button = std::floor((span - kFieldGap) / 2);
        for (const auto backend : {rhi::BackendKind::Vulkan, rhi::BackendKind::D3D12})
        {
            ImGui::SetCursorPos(
                {field + (backend == rhi::BackendKind::Vulkan ? 0 : button + kFieldGap), 161});
            const bool selected = backend == m_Draft.backend;
            ImGui::BeginDisabled(!Available(backend));
            if (OptionButton(BackendName(backend), button, selected))
            {
                ChangeBackend(backend);
            }
            RecordControl(backend == rhi::BackendKind::Vulkan ? "vulkan" : "d3d12");
            ImGui::EndDisabled();
            if (!Available(backend))
            {
                Hint("This backend is not compiled into this build.");
            }
        }

        const bool console = IsConsole(m_Draft.choice);
        const float adapterTop = ItemBottom() + 2 * kFieldGap;
        Label(x, adapterTop + 8, console ? "Filter" : "Adapter");
        ImGui::BeginDisabled(!Available(m_Draft.backend));
        constexpr float kRefreshWidth = 78;
        ImGui::SetCursorPos({x + width - kRefreshWidth, adapterTop});
        if (ImGui::Button("Refresh", {kRefreshWidth, 29}) ||
            (Available(m_Draft.backend) && m_Draft.adapter && !m_Adapters))
        {
            m_Adapters = QueryAdapters(m_Draft.backend);
        }

        auto& id = m_Draft.adapter;
        const auto* match = id && m_Adapters ? m_Adapters->Match(*id) : nullptr;
        const char* fallback = console ? "All adapters" : "Auto";
        const auto preview = match ? match->name : id ? rhi::FormatAdapterRequest(*id) : fallback;
        const auto bottom = ItemBottom();
        ImGui::SetCursorPos({field, adapterTop});
        ImGui::SetNextItemWidth(span - kRefreshWidth - kFieldGap);
        if (ImGui::BeginCombo("##adapter", preview.c_str()))
        {
            if (!m_Adapters)
            {
                m_Adapters = QueryAdapters(m_Draft.backend);
            }
            if (ImGui::Selectable(fallback, !id))
            {
                id.reset();
            }
            int index = 0;
            for (const auto& item : m_Adapters->entries)
            {
                const auto identity = m_Adapters->Identity(item);
                ImGui::PushID(index++);
                ImGui::BeginDisabled(!identity);
                if (ImGui::Selectable(item.name.c_str(), id && match == &item))
                {
                    id = identity;
                }
                ImGui::EndDisabled();
                std::string detail =
                    identity ? rhi::FormatAdapterRequest(*identity) : "No unique UUID or LUID";
                if (!item.diagnostic.empty())
                {
                    detail += "\n" + item.diagnostic;
                }
                Hint(detail);
                ImGui::PopID();
            }
            if (!m_Adapters->error.empty())
            {
                ImGui::TextWrapped("%s", m_Adapters->error.c_str());
            }
            ImGui::EndCombo();
        }
        else if (id)
        {
            Hint(rhi::FormatAdapterRequest(*id));
        }
        ImGui::EndDisabled();
        return std::max(bottom, adapterTop + ImGui::GetFrameHeight());
    }

    float HubUi::ViewerFields(float x, float width, float top)
    {
        Label(x, top + 8, "Geometry work");
        const float button = std::floor((width - kLabelWidth - 2 * kFieldGap) / 3);
        float left = x + kLabelWidth;
        const auto option = [&](WorkMode mode, const char* title, const char* name)
        {
            ImGui::SetCursorPos({left, top});
            if (OptionButton(title, button, m_Draft.work == mode))
            {
                m_Draft.work = mode;
            }
            RecordControl(name);
            left += button + kFieldGap;
        };
        option(WorkMode::None, "None", "work-none");
        option(WorkMode::Statistics, "Statistics", "work-statistics");
        option(WorkMode::Detailed, "Detailed", "work-detailed");

        ImGui::SetCursorPos({x, ItemBottom() + kRowGap});
        ImGui::BeginDisabled(m_Background);
        bool diagnostics = m_Background || m_Draft.diagnostics;
        if (ImGui::Checkbox("Window diagnostics", &diagnostics))
        {
            m_Draft.diagnostics = diagnostics;
        }
        ImGui::EndDisabled();

        if (m_Draft.work == WorkMode::None)
        {
            return ItemBottom();
        }

        ImGui::SameLine(0, 2 * kFieldGap);
        bool automatic = !m_Draft.workCapacity;
        if (ImGui::Checkbox("Auto capacity", &automatic))
        {
            if (automatic)
            {
                m_Draft.workCapacity.reset();
            }
            else
            {
                m_Draft.workCapacity = 0;
            }
        }
        RecordControl("work-auto");
        if (m_Draft.workCapacity)
        {
            ImGui::SameLine(0, 2 * kFieldGap);
            ImGui::SetNextItemWidth(x + width - ImGui::GetCursorPosX());
            ImGui::InputScalar("##capacity", ImGuiDataType_U32, &*m_Draft.workCapacity);
            RecordControl("work-capacity");
        }
        return ItemBottom();
    }

    std::string HubUi::Validate(const Command& command)
    {
        if (!Available(m_Draft.backend))
        {
            return ModeError(m_Draft);
        }
        if (m_Draft.adapter && (!m_Adapters || !m_Adapters->Match(*m_Draft.adapter)))
        {
            if (m_Adapters && !m_Adapters->error.empty())
            {
                return m_Adapters->error;
            }
            return "Adapter missing or ambiguous. Refresh or select another adapter.";
        }
        return command.Error();
    }

    void HubUi::ShowStatus(const std::optional<LastRun>& last, float width)
    {
        std::string text = "Enter to run   /   Double-click a mode or favorite to launch";
        ImU32 color = kMuted;
        if (last)
        {
            const auto& result = last->result;
            const auto* mode = Title(last->request.choice);
            if (result.exitCode)
            {
                text = std::format("{} failed ({})  {}", mode, result.stage, result.error);
                color = kGold;
            }
            else if (IsConsole(last->request.choice))
            {
                text = std::format("Last run    {}   /   {}   /   {}", mode, result.backend,
                                   result.cancelled ? "Cancelled" : "Completed");
            }
            else
            {
                text = std::format("Last run    {}   /   {}   /   {}   /   Closed", mode,
                                   result.backend, result.adapter);
            }
        }
        const auto start = ImGui::GetCursorScreenPos();
        auto& draw = *ImGui::GetWindowDrawList();
        const auto badge =
            [&](const char* id, const char* label, ImU32 tint, const std::string& detail)
        {
            const float size = ImGui::CalcTextSize(label).x;
            width -= size;
            ImGui::SetCursorScreenPos({start.x + width, start.y});
            draw.AddText(ImGui::GetCursorScreenPos(), tint, label);
            ImGui::Dummy({size, ImGui::GetTextLineHeight()});
            RecordControl(id);
            Hint(detail);
            width -= 16;
        };
        if (!m_Preferences.warning.empty())
        {
            badge("settings-warning", "Session only", kGold, m_Preferences.warning);
        }
        if (m_Adapters && !m_Adapters->error.empty() && !m_Draft.adapter)
        {
            badge("adapter-warning", "Preview failed", kGold, m_Adapters->error);
        }
        if (ImGui::GetTime() < m_NoticeUntil)
        {
            badge("copy-notice", m_Notice.c_str(), kMint, m_Notice);
        }
        ImGui::SetCursorScreenPos(start);
        draw.AddText(start, color, FitStatus(text, width).c_str());
        ImGui::Dummy({width, ImGui::GetTextLineHeight()});
        RecordControl(last && last->result.exitCode ? "run-failure" : "status");
        Hint(text);
    }

    std::optional<Request> HubUi::Draw(const char* backend, const char* adapter,
                                       const std::optional<LastRun>& last)
    {
        m_Controls.clear();
        const auto screen = ImGui::GetIO().DisplaySize;
        const ImVec2 size{std::min(screen.x, kMaxPanelSize.x), std::min(screen.y, kMaxPanelSize.y)};
        constexpr float kScrollbarInset = kScrollbarSize + 2;
        const float width =
            std::max(kMinPanelSize.x, size.x - (size.y < kMinPanelSize.y ? kScrollbarInset : 0));
        const float height =
            std::max(kMinPanelSize.y, size.y - (size.x < kMinPanelSize.x ? kScrollbarInset : 0));
        ImGui::SetNextWindowPos(
            {std::floor((screen.x - size.x) / 2), std::floor((screen.y - size.y) / 2)});
        ImGui::SetNextWindowSize(size);
        ImGui::SetNextWindowContentSize({width, height});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        const bool visible = ImGui::Begin(
            "Origo Hub", nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PopStyleVar();
        if (!visible)
        {
            ImGui::End();
            return {};
        }
        if (ImGui::IsWindowAppearing())
        {
            Style();
            ImGui::SetNavCursorVisible(true);
        }
        auto& draw = *ImGui::GetWindowDrawList();
        Label(24, 17, "Origo Hub", kInk, 26);
        const auto host =
            FitStatus(std::format("Hub   /   {}   /   {}", backend, adapter), width - 220);
        const float hostX = width - 18 - ImGui::CalcTextSize(host.c_str()).x;
        draw.AddCircleFilled(At(hostX - 12, 30), 3, kMint);
        Label(hostX, 24, host.c_str());
        draw.AddLine(At(24, 59), At(width - 24, 59), kLine);
        draw.AddLine(At(24, height - kFooterHeight), At(width - 24, height - kFooterHeight), kLine);
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, {0.03f, 0.5f});
        // Mouse selection hides ImGui's keyboard cursor. Enter still runs the chosen
        // setup unless a control or an open popup owns this key press.
        bool launch = !ImGui::GetIO().NavVisible && !ImGui::IsAnyItemActive() &&
                      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
                      ImGui::IsKeyPressed(ImGuiKey_Enter, false);
        launch |= Navigation(184, height);
        ImGui::PopStyleVar();

        const float x = 256;
        const float span = width - x - 48;
        const float right = x + span;
        draw.AddRectFilled(At(x - 24, 76), At(right + 24, height - kPaneBottomInset),
                           IM_COL32(30, 36, 47, 255), 10);
        const bool viewer = IsViewer(m_Draft.choice);
        const bool console = IsConsole(m_Draft.choice);
        const auto art = At(right - 60, 118);
        if (viewer)
        {
            DrawCourtyard(draw, art.x, art.y);
        }
        else if (console)
        {
            DrawTerminal(draw, art.x, art.y);
        }
        else
        {
            DrawLayers(draw, art.x, art.y - 2);
        }
        Label(x, 94,
              console  ? "CONSOLE"
              : viewer ? "VIEWER"
                       : "SANDBOX",
              viewer || console ? kGold : kMint);
        Label(x, 113,
              console                  ? "GPU adapters"
              : IsShot(m_Draft.choice) ? "Fixed shot"
                                       : Title(m_Draft.choice),
              kInk, 25);

        const float optionsTop = DeviceFields(x, span) + 2 * kFieldGap;
        float nextRow = optionsTop;
        ImGui::SetCursorPos({x, optionsTop});
        if (m_Draft.choice == Choice::Courtyard)
        {
            ImGui::Checkbox("Pause at", &m_Paused);
            RecordControl("pause");
            ImGui::BeginDisabled(!m_Paused);
            ImGui::SetCursorPos({x + kLabelWidth, optionsTop});
            ImGui::SetNextItemWidth(span - kLabelWidth);
            ImGui::InputDouble("##seconds", &m_Seconds, 0.5, 5.0, "%.3f s");
            ImGui::EndDisabled();
            nextRow = ItemBottom() + kRowGap;
        }
        else if (IsShot(m_Draft.choice))
        {
            Label(x, optionsTop + 8, "Camera");
            ImGui::SetCursorPos({x + kLabelWidth, optionsTop});
            ImGui::SetNextItemWidth(span - kLabelWidth);
            nextRow = optionsTop + ImGui::GetFrameHeight() + kRowGap;
            if (ImGui::BeginCombo("##shot", Title(m_Shot)))
            {
                for (const auto shot : {Choice::Overview, Choice::Reverse, Choice::ReverseEdited})
                {
                    if (ImGui::Selectable(Title(shot), shot == m_Shot))
                    {
                        m_Shot = m_Draft.choice = shot;
                    }
                    RecordControl(shot == Choice::Overview  ? "overview"
                                  : shot == Choice::Reverse ? "reverse"
                                                            : "reverse-edited");
                }
                ImGui::EndCombo();
            }
            else
            {
                RecordControl("camera");
            }
        }
        float bottom = optionsTop + ImGui::GetFrameHeight();
        if (viewer)
        {
            bottom = ViewerFields(x, span, nextRow);
        }
        else if (console)
        {
            const float button = std::floor((span - 2 * kFieldGap) / 3);
            float left = x;
            for (const auto choice : {Choice::List, Choice::Interactive, Choice::Watch})
            {
                const bool active = m_Console == choice;
                ImGui::SetCursorPos({left, optionsTop});
                const char* label = choice == Choice::List    ? "List once"
                                    : choice == Choice::Watch ? "Watch"
                                                              : "Interactive";
                if (OptionButton(label, button, active))
                {
                    m_Console = m_Draft.choice = choice;
                }
                RecordControl(ConsoleMode(choice));
                left += button + kFieldGap;
            }
            static const auto watchHelp =
                std::format("Refresh every {} seconds. Press Ctrl+C in the console to cancel.",
                            kWatchInterval.count());
            const auto helpTop = ItemBottom() + 2 * kFieldGap;
            bottom = helpTop + ImGui::GetTextLineHeight();
            Label(x, helpTop,
                  m_Console == Choice::List ? "Print adapters to the console and return to Hub."
                  : m_Console == Choice::Watch
                      ? watchHelp.c_str()
                      : "In the console, type back or exit to return. Ctrl+C cancels.");
        }
        else
        {
            Label(x, optionsTop + 10,
                  m_Draft.choice == Choice::Clear ? "Red for one second, then cyan."
                  : m_Draft.choice == Choice::Triangle
                      ? "Draw the shader sample in its own window."
                      : "Choose a case and inspect the render graph in Sandbox.");
        }

        const auto request = Current();
        const auto command = MakeCommand(request, m_Background);
        const auto error = Validate(command);
        const auto preview = command.Preview();
        const float divider = bottom + 2 * kRowGap;
        const float heading = divider + kRowGap;
        const float previewTop = heading + ImGui::GetTextLineHeightWithSpacing();
        draw.AddLine(At(x, divider), At(right, divider), kLine);
        Label(x, heading, error.empty() ? "COMMAND" : "UNAVAILABLE",
              error.empty() ? kMuted : kGold);
        ImGui::SetCursorPos({x, previewTop});
        const auto& description = error.empty() ? preview : error;
        const float actionTop = height - kPaneBottomInset - 23 - kActionHeight;
        const float previewBottom = actionTop - kFieldGap;
        draw.PushClipRect(At(x, previewTop), At(right, previewBottom), true);
        draw.AddText(ImGui::GetFont(), 13, At(x, previewTop), error.empty() ? kInk : kGold,
                     description.c_str(), nullptr, span);
        draw.PopClipRect();
        ImGui::Dummy({span, std::max(1.0f, previewBottom - previewTop)});
        Hint(description);

        auto& favorites = m_Preferences.saved.favorites;
        const auto favorite = std::find(favorites.begin(), favorites.end(), request);
        const bool selected = favorite != favorites.end();
        ImGui::SetCursorPos({x, actionTop});
        ImGui::BeginDisabled(!error.empty());
        if (ImGui::Button("Copy Command", {122, kActionHeight}))
        {
            const auto line = command.CopyText(m_Preferences.directory);
            ImGui::SetClipboardText(line.c_str());
            const auto* copied = ImGui::GetClipboardText();
            m_Notice = copied && line == copied ? "Command copied" : "Clipboard unavailable";
            m_NoticeUntil = ImGui::GetTime() + 3;
        }
        RecordControl("copy");
        ImGui::EndDisabled();
        ImGui::SetCursorPos({x + 132, actionTop});
        ImGui::BeginDisabled(!selected && !error.empty());
        if (ImGui::Button(selected ? "Remove favorite" : "Add favorite", {132, kActionHeight}))
        {
            if (selected)
            {
                favorites.erase(favorite);
            }
            else
            {
                favorites.push_back(request);
            }
            m_Preferences.Save();
        }
        RecordControl("favorite");
        ImGui::EndDisabled();
        ImGui::SetCursorPos({right - 130, actionTop});
        ImGui::BeginDisabled(!error.empty());
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(12, 31, 34, 255));
        ImGui::PushStyleColor(ImGuiCol_Button, kMint);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(136, 234, 216, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(75, 193, 173, 255));
        launch |= ImGui::Button("Run    Enter", {130, kActionHeight});
        RecordControl("run");
        ImGui::SetItemDefaultFocus();
        ImGui::PopStyleColor(4);
        ImGui::EndDisabled();
        ImGui::SetCursorPos({24, height - kFooterHeight + 20});
        ShowStatus(last, width - 48);
        ImGui::End();

        if (launch && error.empty())
        {
            m_Preferences.saved.otherAdapter = m_OtherAdapter;
            return request;
        }
        return {};
    }
}
