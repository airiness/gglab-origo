#include "Storm.h"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

namespace origo::foundry
{
    namespace
    {
        constexpr auto kPanel = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNavFocus;
        constexpr float kRail = 218;
        constexpr ImVec4 kMint{0.3f, 0.94f, 0.8f, 1};
        constexpr ImVec4 kGold{1, 0.72f, 0.28f, 1};
        const glm::vec3 kEye{12, 14, 23};

        void Panel(const char* id, float left, float height)
        {
            ImGui::SetNextWindowPos({left, 16});
            ImGui::SetNextWindowSize({kRail, height});
            ImGui::SetNextWindowBgAlpha(0.94f);
            ImGui::Begin(id, nullptr, kPanel);
        }

        bool Button(const char* name)
        {
            return ImGui::Button(name, {-1, 28});
        }

        ImVec2 Screen(const glm::mat4& matrix, glm::vec3 p)
        {
            const auto clip = matrix * glm::vec4(p, 1);
            const auto size = ImGui::GetIO().DisplaySize;
            return {(1 + clip.x / clip.w) * size.x * 0.5f, (1 - clip.y / clip.w) * size.y * 0.5f};
        }

        void Grid(const glm::mat4& matrix)
        {
            auto& draw = *ImGui::GetBackgroundDrawList();
            for (int i = -14; i <= 14; ++i)
            {
                const auto color =
                    i % 5 == 0 ? IM_COL32(87, 140, 155, 96) : IM_COL32(77, 125, 149, 42);
                const float p = static_cast<float>(i);
                draw.AddLine(Screen(matrix, {p, 0, -14}), Screen(matrix, {p, 0, 14}), color);
                draw.AddLine(Screen(matrix, {-14, 0, p}), Screen(matrix, {14, 0, p}), color);
            }
        }
    }

    bool Storm::InViewport(glm::ivec2 point) const
    {
        return point.x > kRail + 16 && point.x < view.extent.width - kRail - 16 && point.y >= 0 &&
               static_cast<uint32_t>(point.y) < view.extent.height;
    }

    void Storm::SetView(rhi::Extent2D size)
    {
        if (pressure && replay)
            pressure->plan = end ? pressure->frames.back() : pressure->frames.at(sequence);
        view.worldToView = pressure ? glm::lookAtRH(glm::vec3{0.7f, 1.5f, 3.7f},
                                                    glm::vec3{0, .26f, 0}, glm::vec3{0, 1, 0})
                                    : glm::lookAtRH(kEye, {0, 0.5f, 0}, {0, 1, 0});
        view.extent = size;
        view.verticalFovRadians = glm::radians(47.f);
        view.clearColor = {0.006f, 0.012f, 0.024f, 1};
        view.directionalLight = render::SceneDirectionalLight{{-1, 2, 1}, 0.35f, 0.65f};
        if (options.mesh)
        {
            // Make the linear clear unambiguous before the sRGB composite, including zero capacity.
            view.clearColor = {2.f / 255, 3.f / 255, 6.f / 255, 1};
            view.directionalLight.reset();
        }
    }

    void Storm::Frame(app::ImGuiSession& ui, rhi::Extent2D size)
    {
        SetView(size);
        const auto& world = State();
        if (options.hideControls)
            return;
        const auto projection =
            math::PerspectiveReverseZInfinite(view.verticalFovRadians,
                                              static_cast<float>(size.width) / size.height,
                                              view.nearPlaneMeters) *
            view.worldToView;
        ui.BeginFrame(size);
        auto& io = ImGui::GetIO();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {15, 15});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4{0.06f, 0.095f, 0.15f, 1});
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4{0.12f, 0.27f, 0.33f, 1});
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4{0.16f, 0.41f, 0.47f, 1});
        if (frustum || pressure || study)
        {
            if (study)
                study->Controls(*this);
            else if (frustum)
            {
                frustum->Controls(*this);
            }
            else
            {
                pressure->Controls(*this);
            }
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(3);
            ImGui::Render();
            return;
        }
        Grid(projection);
        Panel("Emitter", 16, 608);
        ImGui::TextColored(kMint, "ORIGO   /   FOUNDRY");
        ImGui::Separator();
        ImGui::Text("Geometry Storm");
        ImGui::TextDisabled("60 Hz host  /  %u Hz world", world.start.tickRate);
        ImGui::Spacing();
        ImGui::BeginDisabled(!live);
        if (Button(paused ? "Resume" : "Pause") ||
            (live && !io.WantCaptureKeyboard && ImGui::IsKeyPressed(ImGuiKey_Space, false)))
        {
            paused = !paused;
            resetClock = true;
        }
        if (Button("Step one tick"))
        {
            paused = true;
            step = true;
        }
        if (Button(inspect ? "Inspect  /  click to emit" : "Emit  /  click to inspect"))
        {
            inspect = !inspect;
            if (inspect)
                paused = true;
        }
        ImGui::Spacing();
        ImGui::TextColored(kGold, "EMITTER   01");
        ImGui::SetNextItemWidth(-1);
        ImGui::Combo("##shape", &shape, "Plane\0Cube\0Sphere\0Cylinder\0Torus\0Mixed\0");
        ImGui::SliderInt("Burst", &burst, 1, 512);
        ImGui::SliderInt("Rate", &rate, 1, 1000);
        ImGui::SliderFloat("Lift", &speed, 0, 16, "%.1f");
        ImGui::SliderFloat("Spread", &spread, 0, 4, "%.1f");
        const auto configure = [&]()
        {
            Payload params;
            params.shape = static_cast<Shape>(shape);
            params.origin = origin;
            params.velocity = {0, speed, 0};
            params.spread = spread;
            params.speedSpread = spread * 1.5;
            params.randomMaterial = true;
            params.spin = 4;
            params.origin.y += spread;
            Queue({1, params});
        };
        if (Button("Single cube preset"))
        {
            burst = 1;
            spread = 0;
            shape = static_cast<int>(Shape::Cube);
        }
        if (Button("Launch burst"))
        {
            configure();
            Queue({1, Burst{static_cast<uint32_t>(burst)}});
        }
        if (Button("Start / update rain"))
        {
            configure();
            Queue({1, Rate{static_cast<uint32_t>(rate)}});
        }
        if (Button("Stop rain"))
            Queue({1, Rate{0}});
        if (Button("Clear survivors"))
            Queue({1, Clear{}});
        ImGui::BeginDisabled(pending || !world.tick);
        if (Button("Save replay"))
        {
            save = true;
            paused = true;
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        if (live && !pending && Button("Work Under Pressure"))
        {
            next =
                Launch{.output = options.output.empty() ? fs::path{} : options.output / "pressure",
                       .diagnostics = options.diagnostics,
                       .observe = options.observe,
                       .pressure = true};
        }
        if (live && !pending && Button("Beyond the Frustum"))
        {
            next =
                Launch{.output = options.output.empty() ? fs::path{} : options.output / "frustum",
                       .diagnostics = options.diagnostics,
                       .observe = options.observe,
                       .frustum = true};
        }
        ImGui::TextWrapped("%s", pending ? "Queued for next tick" : notice.c_str());
        ImGui::End();

        Panel("Investigation", io.DisplaySize.x - kRail - 16, 535);
        ImGui::TextColored(kMint, replay ? "REPLAY" : paused ? "PAUSED" : "LIVE");
        ImGui::Separator();
        if (live && !pending && Button("Constant Effective Work"))
            next = Launch{
                .diagnostics = options.diagnostics, .observe = options.observe, .study = true};
        ImGui::Text("Tick        %llu", world.tick);
        ImGui::Text("Living      %zu", world.active.size());
        ImGui::Text("Peak        %llu", peak);
        ImGui::Text("Rejected    %llu", world.rejected);
        ImGui::Text("Published   %llu", sequence);
        ImGui::Text("Draws       %llu", drawn);
        ImGui::Text("Uploaded    %llu B", uploaded);
        if (absentWork)
            ImGui::TextColored(kGold, "Work gaps: %llu", absentWork);
        else if (workSequence)
            ImGui::Text("Read #%llu   %llu items", workSequence, consumed);
        else
            ImGui::TextDisabled("No Work result");
        ImGui::Spacing();
        ImGui::TextColored(kGold, "RECOVERY");
        if (lastEmission)
            ImGui::Text("Last batch  T%llu", *lastEmission);
        if (drained)
            ImGui::Text("Baseline    T%llu", *drained);
        if (recovery)
            ImGui::Text("First view  #%llu", *recovery);
        else
            ImGui::TextDisabled("Awaiting drain");
        ImGui::Separator();
        ImGui::TextColored(kMint, "CPU PICK  /  %s", inspect ? "Inspect" : "Emit");
        if (stage->selected)
        {
            const auto& pick = *stage->selected;
            const auto id = pick.binding.instance;
            ImGui::Text("Object %llu  at T%llu", pick.id, pick.picked);
            ImGui::Text("Born T%llu  slot %u:%u", pick.birth, id.GetSlot(), id.GetGeneration());
            ImGui::Text("Mesh %u:%u / face %u", pick.binding.geometry.GetSlot(),
                        pick.binding.geometry.GetGeneration(), pick.section);
            if (stage->inputs)
                ImGui::Text("Map %u / material %u", stage->inputs->mapSlot,
                            stage->inputs->binding.effectiveMaterial.GetSlot());
            if (pick.death)
                ImGui::TextColored(kGold, "Died T%llu", *pick.death);
            if (stage->stale)
                ImGui::TextColored(kGold, "Expired binding");
            if (Button("Bookmark"))
                stage->bookmark = pick;
            ImGui::Text("Key %u / %llu / %u", pick.candidate.emitter, pick.candidate.emission,
                        pick.candidate.ordinal);
            if (const auto* object = world.Find(pick.id))
            {
                ImGui::GetForegroundDrawList()->AddCircle(
                    Screen(projection, glm::vec3(object->current.position)), 16,
                    IM_COL32(255, 211, 84, 255), 32, 2);
            }
        }
        if (stage->bookmark && Button("Recall bookmark"))
        {
            stage->selected = stage->bookmark;
            stage->inputs.reset();
        }
        ImGui::End();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);

        if (press && (io.WantCaptureMouse || !InViewport(*press)))
            press.reset();
        for (const auto& [mouse, release] : clicks)
        {
            if (!live || io.WantCaptureMouse || !InViewport(mouse) || !InViewport(release))
                continue;
            const auto p =
                glm::inverse(projection) * glm::vec4(2 * mouse.x / io.DisplaySize.x - 1,
                                                     1 - 2 * mouse.y / io.DisplaySize.y, 0.5f, 1);
            const auto ray = glm::normalize(glm::vec3(p) / p.w - kEye);
            if (inspect)
            {
                stage->Pick(world, kEye, ray);
            }
            else if (ray.y < 0)
            {
                origin = kEye + ray * ((0.5f - kEye.y) / ray.y);
                configure();
                Queue({1, Burst{static_cast<uint32_t>(burst)}});
            }
        }
        clicks.clear();
        ImGui::Render();
    }
}
