#include "Storm.h"

#include <algorithm>
#include <cmath>
#include <imgui.h>

namespace origo::foundry
{
    namespace
    {
        constexpr auto kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoSavedSettings;
        constexpr ImVec4 kMint{.34f, .94f, .8f, 1}, kAmber{1, .74f, .37f, 1};
        constexpr std::array kFacesNames{"Left", "Right", "Bottom", "Top", "Near"};
        constexpr std::array kLabels{"A", "X", "Y"};

        void Panel(const char* title, float x, float y, float width, float height)
        {
            ImGui::SetNextWindowPos({x, y});
            ImGui::SetNextWindowSize({width, height});
            ImGui::Begin(title, nullptr, kFlags);
            ImGui::TextColored(kMint, "%s", title);
            ImGui::Separator();
        }

        void Inspect(Frustum& lab)
        {
            if (!lab.sample)
            {
                ImGui::TextDisabled("Awaiting first publication");
                return;
            }
            const auto& sample = *lab.sample;
            ImGui::Text("#%llu   revision %llu   point %llu", sample.sequence, sample.revision,
                        sample.point);
            for (uint32_t i = 0; i < lab.bodies.size(); ++i)
            {
                if (lab.bodies[i].enabled)
                {
                    if (ImGui::RadioButton(kLabels[i], lab.focus == i))
                    {
                        lab.focus = i;
                    }
                    ImGui::SameLine();
                }
            }
            ImGui::TextDisabled("inspect body");
            const auto& body = lab.bodies.at(lab.focus);
            if (!sample.stats || !lab.actualClip)
            {
                ImGui::TextWrapped(
                    "%s", !sample.error.empty() ? sample.error.c_str()
                          : sample.status == render::GeometryWorkObservationStatus::None
                              ? "Work off. No encoded view or GPU evidence."
                          : sample.status == render::GeometryWorkObservationStatus::BudgetFull
                              ? "Readback budget full."
                              : "Awaiting delivery.");
                return;
            }
            const auto& stats = *sample.stats;
            ImGui::Text("Test %u   Pass %u   Fallback %u", stats.testedInstances,
                        stats.passedInstances, stats.numericFallbacks);
            ImGui::Text("R %u    E %u    D %u", stats.requestedCount, stats.effectiveCount,
                        stats.droppedCount);
            const auto ideal = Measure(body, lab.idealClip, true);
            const auto actual = Measure(body, *lab.actualClip, false);
            ImGui::Separator();
            ImGui::TextDisabled("Face    ideal    encoded    margin");
            bool reject = false;
            for (size_t i = 0; i < 5; ++i)
            {
                const auto maximum = actual.maxima[i];
                const bool outside = maximum < -2 * actual.margin[i];
                reject |= outside;
                ImGui::TextColored(maximum < 0 ? kAmber : kMint, "%-6s %8.3g %9.4g %8.2g",
                                   kFacesNames[i], ideal.maxima[i], maximum, actual.margin[i]);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Ideal %.12g\nEncoded %.12g\nReject below %.12g",
                                      ideal.maxima[i], maximum, -2 * actual.margin[i]);
                }
            }
            ImGui::Text("Inside corner: %s", actual.containsCorner ? "yes" : "none");
            if (lab.plan.recipe == Experiment::Precision)
            {
                const double x = body.matrix[3].x - kOrigins.at(lab.plan.origin);
                ImGui::Text("Local X  %.8g -> %.8g", body.ideal[3].x, x);
                ImGui::Text("Encoding delta   %+.6g m", x - body.ideal[3].x);
            }
            ImGui::TextColored(kAmber, "%s",
                               !lab.plan.cull           ? "Culling disabled"
                               : stats.numericFallbacks ? "Fallback / aggregate only"
                               : reject                 ? "Must reject"
                               : std::ranges::min(actual.maxima) >= 0
                                   ? "Must retain"
                                   : "Outer band / either outcome");
            ImGui::Separator();
            if (!sample.details)
            {
                ImGui::TextDisabled("Statistics / positions unknown");
                return;
            }
            const auto& d = *sample.details;
            ImGui::TextDisabled("Fixed / compact by section");
            uint32_t start = 0;
            for (uint32_t i = 0; i < lab.focus; ++i)
            {
                start += kLengths[i];
            }
            const auto end = d.list.begin() + stats.effectiveCount;
            const bool seen = std::any_of(d.list.begin(), end, [&](const auto& other)
                                          { return other.instanceSlot == lab.focus; });
            const bool required = !lab.plan.cull || std::ranges::min(actual.maxima) >= 0;
            for (uint32_t j = 0; j < kLengths[lab.focus]; ++j)
            {
                const render::GeometryWorkItem item{lab.focus, j, 1, 1};
                const bool fixed = d.fixed.at(start + j) == item;
                const auto entry = std::find(d.list.begin(), end, item);
                std::string text = "unknown";
                if (entry != end)
                {
                    text = std::to_string(entry - d.list.begin());
                }
                else if (!stats.droppedCount)
                {
                    text = "absent";
                }
                else if (seen || stats.passedInstances == stats.testedInstances)
                {
                    text = "cut (inferred)";
                }
                else if (required)
                {
                    text = "cut expected";
                }
                else if (reject && !stats.numericFallbacks)
                {
                    text = "reject expected";
                }
                ImGui::Text("%s%u   [%2u] %-4s    %s", kLabels[lab.focus], j, start + j,
                            fixed ? "kept" : "out", text.c_str());
            }
            ImGui::Separator();
            ImGui::TextDisabled("Original order / read at index");
            ImGui::TextDisabled("Slots 0 A   1 X   2 Y");
            for (uint32_t i = 0; i < stats.effectiveCount; ++i)
            {
                const auto& item = d.list.at(i);
                const auto& c = d.checks.at(i);
                ImGui::Text("[%2u] %u.%u  ->  %u.%u  map %u", i, item.instanceSlot,
                            item.sectionIndex, c.instanceSlot, c.sectionIndex, c.mapSlot);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Mesh %u:%u   Material %u:%u\nIndices %u %u %u   Status "
                                      "%u\nWorld %.8g %.8g %.8g",
                                      c.geometrySlot, c.geometryGeneration, c.materialSlot,
                                      c.materialGeneration, c.index0, c.index1, c.index2,
                                      static_cast<unsigned>(c.status), c.worldPosition.x,
                                      c.worldPosition.y, c.worldPosition.z);
                }
            }
        }

        void Observer(Frustum& lab, ImVec2 size)
        {
            Panel("FROZEN VIEW   /   INSPECT ONLY", 264, 16, std::max(220.f, size.x - 584),
                  size.y - 32);
            ImGui::TextDisabled("Orbit a copy   /   no scene submission");
            ImGui::SliderFloat("Yaw", &lab.azimuth, -180, 180, "%.0f deg");
            ImGui::SliderFloat("Tilt", &lab.tilt, -90, 90, "%.0f deg");
            ImGui::SliderFloat("Zoom", &lab.zoom, .25f, 4.f, "%.2fx");
            if (ImGui::Button("Top"))
            {
                lab.azimuth = 0;
                lab.tilt = 90;
            }
            ImGui::SameLine();
            if (ImGui::Button("Side"))
            {
                lab.azimuth = 90;
                lab.tilt = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button("Oblique"))
            {
                lab.azimuth = 32;
                lab.tilt = 25;
            }
            if (lab.actualClip)
            {
                ImGui::TextColored(kMint, "Encoded lens / accepted boxes");
                ImGui::TextDisabled("Gold: focus. Rays continue to infinity.");
                auto& draw = *ImGui::GetWindowDrawList();
                const auto tl = ImGui::GetCursorScreenPos(), span = ImGui::GetContentRegionAvail();
                const ImVec2 center{tl.x + span.x * .5f, tl.y + span.y * .5f};
                const auto yaw = glm::radians(lab.azimuth), tilt = glm::radians(lab.tilt);
                const glm::dvec3 right{std::cos(yaw), 0, -std::sin(yaw)};
                const glm::dvec3 up{-std::sin(yaw) * std::sin(tilt), std::cos(tilt),
                                    -std::cos(yaw) * std::sin(tilt)};
                const auto lens = glm::inverse(glm::dmat4(*lab.actualClip));
                const auto eye = glm::dvec3(lens * glm::dvec4(0, 0, (*lab.actualClip)[3][2], 0));
                const auto distance =
                    glm::length(glm::dvec3(lab.bodies.at(lab.focus).matrix[3]) - eye);
                const auto spanMeters = std::max(18., distance * 2.4);
                const auto project = [&](glm::dvec3 point)
                {
                    const auto delta = point - eye + glm::dvec3{0, 0, std::max(4., distance * .5)};
                    const auto scale =
                        std::min(span.x, span.y) * lab.zoom / static_cast<float>(spanMeters);
                    return ImVec2{center.x + scale * static_cast<float>(glm::dot(right, delta)),
                                  center.y - scale * static_cast<float>(glm::dot(up, delta))};
                };
                draw.PushClipRect(tl, {tl.x + span.x, tl.y + span.y}, true);
                const auto line = [&](glm::dvec3 a, glm::dvec3 b, ImU32 color)
                { draw.AddLine(project(a), project(b), color, 1.7f); };
                constexpr auto cyan = IM_COL32(74, 185, 243, 180);
                for (int x : {-1, 1})
                {
                    for (int y : {-1, 1})
                    {
                        const auto ray = [&](int i, int j, double distance)
                        {
                            return glm::dvec3(lens * glm::dvec4(i * distance, j * distance,
                                                                (*lab.actualClip)[3][2], distance));
                        };
                        const double nearPlane = (*lab.actualClip)[3][2];
                        const auto point = ray(x, y, nearPlane);
                        line(eye, point, IM_COL32(75, 100, 160, 130));
                        line(point, ray(x, y, spanMeters), cyan);
                        if (x < 0)
                        {
                            line(point, ray(1, y, nearPlane), cyan);
                        }
                        if (y < 0)
                        {
                            line(point, ray(x, 1, nearPlane), cyan);
                        }
                    }
                }
                draw.AddCircleFilled(project(eye), 4, cyan);
                for (uint32_t k = 0; k < lab.bodies.size(); ++k)
                {
                    const auto& body = lab.bodies[k];
                    if (!body.enabled)
                    {
                        continue;
                    }
                    const auto color =
                        k == lab.focus ? IM_COL32(255, 190, 80, 255) : IM_COL32(85, 226, 192, 255);
                    const auto corner = [&](int mask)
                    {
                        glm::dvec4 p{0, 0, 0, 1};
                        for (int i = 0; i < 3; ++i)
                        {
                            p[i] = (mask & (1 << i)) ? body.high[i] : body.low[i];
                        }
                        return glm::dvec3(glm::dmat4(body.matrix) * p);
                    };
                    for (int mask = 0; mask < 8; ++mask)
                    {
                        for (int bit : {1, 2, 4})
                        {
                            if (!(mask & bit))
                            {
                                line(corner(mask), corner(mask | bit), color);
                            }
                        }
                    }
                    draw.AddText(project(corner(7)), color, kLabels[k]);
                    draw.AddCircleFilled(project(glm::dvec3(body.matrix[3])), 2.5f, color);
                }
                draw.PopClipRect();
            }
            else
            {
                ImGui::TextWrapped("No delivered lens. Select Detailed and sample a new view.");
            }
            ImGui::End();
        }
    }

    void Frustum::Sweep()
    {
        // Ordered pairs differ only in culling. The final group varies capacity independently.
        const auto pair = [&](SpatialPlan p)
        {
            p.cull = false;
            scan.push_back(p);
            p.cull = true;
            scan.push_back(p);
        };
        for (int face : {1, 0, 2, 3, 4})
        {
            for (double x : {3., 4.5, 5.5, 6., 6.00001, 6.5})
            {
                pair({.plane = face, .position = x});
            }
        }
        for (int shape = 0; shape <= 8; ++shape)
        {
            pair({.recipe = Experiment::Slab, .shape = shape, .position = 0});
        }
        for (int origin = 0; origin < 4; ++origin)
        {
            SpatialPlan p{.recipe = Experiment::Precision, .origin = origin};
            for (int distance : {-10000, 0, 10, 10000, 500000})
            {
                p.microns = distance;
                pair(p);
            }
            p.microns = 10000;
            p.aspectPercent = 150;
            pair(p);
            p.aspectPercent = 100;
            p.scalePercent = 50;
            pair(p);
            p.scalePercent = 100;
            p.degrees = 60;
            pair(p);
            p.degrees = 90;
            p.nearPercent = 25;
            pair(p);
        }
        for (int c : {14, 6, 0})
        {
            pair({.recipe = Experiment::Cut, .capacity = c});
        }
    }

    void Frustum::Controls(Storm& storm)
    {
        const auto size = ImGui::GetIO().DisplaySize;
        const bool readOnly = storm.replay.has_value();
        if (readOnly && !storm.end)
        {
            plan = frames.at(storm.sequence);
        }
        const auto original = plan;
        Panel("BEYOND THE FRUSTUM", 12, 16, 242, size.y - 32);
        ImGui::Text("%s   /   #%llu",
                    storm.end  ? "Complete"
                    : readOnly ? "Replay"
                    : moving   ? "Moving"
                               : "Paused",
                    storm.sequence);
        ImGui::TextDisabled("Locked eye    M %u   /   3 slots", kSpatialMaps);
        ImGui::BeginDisabled(readOnly);
        if (ImGui::Button(moving ? "Pause" : "Play", {63, 25}))
        {
            moving = !moving;
        }
        ImGui::SameLine();
        bool step = ImGui::Button("Step", {58, 25});
        ImGui::SameLine();
        if (ImGui::Button("Sweep", {70, 25}))
        {
            scan.clear();
            Sweep();
            moving = true;
        }
        if (step)
        {
            moving = false;
        }
        if (!scan.empty())
        {
            ImGui::Text("%zu views left", scan.size());
            ImGui::SameLine();
            if (ImGui::SmallButton("Stop"))
            {
                scan.clear();
                moving = false;
            }
        }
        ImGui::BeginDisabled(!scan.empty());
        int recipe = static_cast<int>(plan.recipe);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo(
                "##recipe", &recipe,
                "Crossing the Boundary\0No Corner Inside\0The Last Bit\0Boundary + pressure\0"))
        {
            plan = SpatialPlan{.recipe = static_cast<Experiment>(recipe),
                               .position = recipe == 1 ? 0. : 3.};
            moving = false;
        }
        if (plan.recipe == Experiment::Crossing || plan.recipe == Experiment::Slab)
        {
            ImGui::SetNextItemWidth(-1);
            if (plan.recipe == Experiment::Crossing)
            {
                ImGui::Combo("##plane", &plan.plane, "Left\0Right\0Bottom\0Top\0Near\0");
            }
            else
            {
                ImGui::Combo("##shape", &plan.shape,
                             "Long thin board\0Eye inside\0Across eye\0Flat "
                             "asymmetric\0Far\0Rotation\0Non-uniform\0Mirror\0Shear\0");
            }
            float position = static_cast<float>(plan.position);
            if (ImGui::SliderFloat("Track", &position, -8, 8, "%.3f m",
                                   ImGuiSliderFlags_AlwaysClamp))
            {
                plan.position = position;
            }
        }
        else
        {
            if (plan.recipe == Experiment::Precision)
            {
                ImGui::Combo("Eye", &plan.origin,
                             "0 m\0"
                             "1,000 m\0"
                             "100,000 m\0"
                             "1,000,000 m\0");
                ImGui::SliderInt("Aspect", &plan.aspectPercent, 50, 200, "%d%%",
                                 ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderInt("Scale", &plan.scalePercent, 25, 200, "%d%%",
                                 ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderInt("FOV", &plan.degrees, 45, 110, "%d deg",
                                 ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderInt("Near", &plan.nearPercent, 10, 200, "%d cm",
                                 ImGuiSliderFlags_AlwaysClamp);
            }
            ImGui::SliderInt("Gap", &plan.microns, -1000000, 1000000, "%d um",
                             ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::SmallButton("10 um"))
            {
                plan.microns = 10;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("10 mm"))
            {
                plan.microns = 10000;
            }
        }
        ImGui::Checkbox("Five-plane culling", &plan.cull);
        ImGui::SliderInt("C", &plan.capacity, 0, kSpatialMaps, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine();
        if (ImGui::SmallButton("Full"))
        {
            plan.capacity = kSpatialMaps;
        }
        int mode = static_cast<int>(plan.mode);
        ImGui::BeginDisabled(!storm.options.observe);
        if (ImGui::Combo("Work", &mode, "Off\0Statistics\0Detailed\0"))
        {
            plan.mode = static_cast<Inspection>(mode);
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        if (!storm.options.observe)
        {
            ImGui::TextDisabled("--no-work override");
        }
        ImGui::Separator();
        if (ImGui::Button("Save plan", {-1, 25}))
        {
            storm.save = true;
            moving = false;
        }
        if (ImGui::Button("Save + replay", {-1, 25}))
        {
            moving = false;
            storm.save = true;
            storm.next =
                Launch{.output = storm.options.output.empty() ? fs::path{}
                                                              : storm.options.output / "repeat",
                       .diagnostics = storm.options.diagnostics,
                       .observe = storm.options.observe};
        }
        ImGui::EndDisabled();
        ImGui::TextWrapped("%s", storm.notice.c_str());
        ImGui::TextDisabled("Run %llu", storm.run);
        ImGui::TextWrapped(
            "Pause to orbit the measured frustum. Sweep pairs culling off/on before varying C.");
        ImGui::TextDisabled("Direct draws %llu", storm.drawn);
        ImGui::End();

        publish = !storm.end && (readOnly || !sample || plan != original || step || moving);
        if (!readOnly && (moving || step))
        {
            if (!scan.empty())
            {
                plan = scan.front();
                scan.pop_front();
                moving = !scan.empty();
            }
            else if (plan.recipe == Experiment::Precision || plan.recipe == Experiment::Cut)
            {
                plan.microns = plan.microns >= 990000 ? -1000000 : plan.microns + 10000;
            }
            else
            {
                plan.position = plan.position >= 7.95 ? -8. : std::min(8., plan.position + .05);
            }
        }
        Panel("PLANE MAXIMA   /   GPU WORK", size.x - 310, 16, 298, size.y - 32);
        if (!publish)
        {
            Inspect(*this);
        }
        else
        {
            ImGui::TextDisabled("Direct view / sampling #%llu", storm.sequence + 1);
            ImGui::TextDisabled("Pause for measured results");
        }
        ImGui::End();
        if (!publish)
        {
            Observer(*this, size);
        }
    }
}
