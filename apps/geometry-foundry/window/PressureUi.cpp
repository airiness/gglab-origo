#include "Storm.h"

#include <algorithm>
#include <imgui.h>

namespace origo::foundry
{
    namespace
    {
        constexpr ImVec4 kMint{.32f, .92f, .8f, 1};
        constexpr ImVec4 kGold{1, .72f, .28f, 1};
        constexpr ImVec4 kQuiet{.15f, .2f, .27f, 1};
        constexpr ImVec4 kKept{.06f, .46f, .42f, 1};
        constexpr std::array kSweep{0u, 1u, 5u, 6u, 7u, 8u, 11u, 12u};
        constexpr auto kPanel = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNavFocus;

        void Panel(const char* name, float x, float y, float width, float height)
        {
            ImGui::SetNextWindowPos({x, y});
            ImGui::SetNextWindowSize({width, height});
            ImGui::Begin(name, nullptr, kPanel);
            ImGui::TextColored(kMint, "%s", name);
            ImGui::Separator();
        }

        char Letter(uint32_t slot)
        {
            return slot == 0 ? 'A' : slot == 1 ? 'B' : '?';
        }

        bool Kept(const WorkSample& sample, const render::GeometryWorkItem& item)
        {
            const auto& rows = sample.details->list;
            const auto end = rows.begin() + sample.stats->effectiveCount;
            return std::find(rows.begin(), end, item) != end;
        }

        void Inspect(const WorkSample& sample)
        {
            ImGui::Text("#%llu  rev %llu  point %llu", sample.sequence, sample.revision,
                        sample.point);
            ImGui::Text("C %u    read %llu B    held %llu B", sample.plan.capacity, sample.required,
                        sample.outstanding);
            const auto& input = sample.inputs;
            ImGui::TextColored(kGold, "Follow %c%u  since #%llu",
                               Letter(static_cast<uint32_t>(sample.plan.object - 1)),
                               sample.plan.section, sample.plan.follow);
            if (input)
            {
                const auto geometry = input->binding.geometry;
                const auto instance = input->binding.target.instance;
                ImGui::Text("Instance %u:%u   Mesh %u:%u", instance.GetSlot(),
                            instance.GetGeneration(), geometry.GetSlot(), geometry.GetGeneration());
                ImGui::Text("Fixed %u   Material %u:%u", input->mapSlot,
                            input->binding.effectiveMaterial.GetSlot(),
                            input->binding.effectiveMaterial.GetGeneration());
            }
            else
            {
                ImGui::TextColored(kGold, "Binding changed. Select again.");
            }
            ImGui::Separator();
            if (sample.status == render::GeometryWorkObservationStatus::None)
            {
                ImGui::TextDisabled("Unobserved / Work off");
            }
            else if (sample.status == render::GeometryWorkObservationStatus::BudgetFull)
            {
                ImGui::TextColored(kGold, "Budget full / no readback");
            }
            else if (!sample.error.empty())
            {
                ImGui::TextColored(kGold, "%s", sample.error.c_str());
            }
            else if (!sample.stats)
            {
                ImGui::TextDisabled("Submitted / awaiting Poll");
            }
            else
            {
                const auto& s = *sample.stats;
                ImGui::Text("Test %u   Pass %u   after #%llu", s.testedInstances, s.passedInstances,
                            sample.delivered);
                ImGui::Text("Request %u   Kept %u   Lost %u", s.requestedCount, s.effectiveCount,
                            s.droppedCount);
                if (s.overflow)
                {
                    ImGui::TextColored(kGold, "R > C   /   truncated");
                }
                else
                {
                    ImGui::TextColored(kMint, "All requests fit");
                }
                if (!sample.details)
                {
                    ImGui::TextDisabled("Statistics / no positions");
                    return;
                }
                const auto& data = *sample.details;
                ImGui::Separator();
                ImGui::TextDisabled(" #   list  fix   read  mesh  mat");
                const render::GeometryWorkCheck* selected = nullptr;
                uint32_t where = 0;
                for (uint32_t i = 0; i < s.effectiveCount; ++i)
                {
                    const auto& item = data.list.at(i);
                    const auto& c = data.checks.at(i);
                    const bool hit = sample.selected == i;
                    const bool match =
                        c.status == render::GeometryWorkStatus::Success &&
                        c.mapSlot < data.fixed.size() && data.fixed[c.mapSlot] == item &&
                        item == render::GeometryWorkItem{c.instanceSlot, c.sectionIndex,
                                                         c.instanceGeneration,
                                                         c.geometryGeneration};
                    if (hit)
                    {
                        selected = &c;
                        where = i;
                    }
                    ImGui::TextColored(!match ? ImVec4(1, .32f, .32f, 1)
                                       : hit  ? kGold
                                              : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                                       "%2u   %c%u    %2u    %c%u    %u:%u   %u:%u", i,
                                       Letter(item.instanceSlot), item.sectionIndex, c.mapSlot,
                                       Letter(c.instanceSlot), c.sectionIndex, c.geometrySlot,
                                       c.geometryGeneration, c.materialSlot, c.materialGeneration);
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip(
                            "Consumer status %u / instance %u:%u\nTriangle %u + %u / indices %u %u "
                            "%u\nLocal %.4f %.4f %.4f\nWorld %.4f %.4f %.4f",
                            static_cast<unsigned>(c.status), c.instanceSlot, c.instanceGeneration,
                            c.firstTriangle, c.triangleCount, c.index0, c.index1, c.index2,
                            c.localPosition.x, c.localPosition.y, c.localPosition.z,
                            c.worldPosition.x, c.worldPosition.y, c.worldPosition.z);
                    }
                }
                ImGui::Separator();
                if (selected)
                {
                    const auto& c = *selected;
                    ImGui::TextColored(kGold, "[%u]  tri %u + %u  status %u", where,
                                       c.firstTriangle, c.triangleCount,
                                       static_cast<unsigned>(c.status));
                    const auto& b = input->binding;
                    const glm::vec4 local{input->position, 1};
                    const glm::vec4 world = input->objectToWorld * local;
                    const bool correct =
                        c.status == render::GeometryWorkStatus::Success &&
                        c.geometrySlot == b.geometry.GetSlot() &&
                        c.geometryGeneration == b.geometry.GetGeneration() &&
                        c.materialSlot == b.effectiveMaterial.GetSlot() &&
                        c.materialGeneration == b.effectiveMaterial.GetGeneration() &&
                        c.instanceSlot == b.target.instance.GetSlot() &&
                        c.instanceGeneration == b.target.instance.GetGeneration() &&
                        c.sectionIndex == b.target.sectionIndex && c.mapSlot == input->mapSlot &&
                        c.firstTriangle == input->firstTriangle &&
                        c.triangleCount == input->triangleCount &&
                        std::array{c.index0, c.index1, c.index2} == input->indices &&
                        c.localPosition == local &&
                        glm::all(glm::lessThanEqual(glm::abs(c.worldPosition - world),
                                                    glm::vec4(1e-5f)));
                    ImGui::TextColored(correct ? kMint : kGold, "%s",
                                       correct ? "Matches publication" : "Consumer mismatch");
                    ImGui::Text("Indices  %u  %u  %u", c.index0, c.index1, c.index2);
                    ImGui::Text("XYZ %.3f %.3f %.3f", c.worldPosition.x, c.worldPosition.y,
                                c.worldPosition.z);
                }
                else if (input)
                {
                    ImGui::TextDisabled("Outside retained prefix");
                }
            }
        }
    }

    void Pressure::Controls(Storm& storm)
    {
        const auto size = ImGui::GetIO().DisplaySize;
        if (storm.replay)
        {
            draft = static_cast<int>(plan.capacity);
        }
        else
        {
            plan.defer = false;
            plan.rejected.reset();
        }
        Panel("WORK UNDER PRESSURE", 16, 16, 238, size.y - 32);
        ImGui::Text("Two Cubes   /   %s", storm.live ? "LIVE" : storm.end ? "COMPLETE" : "REPLAY");
        ImGui::Text("Objects 2    Map M %u", kMaps);
        if (storm.options.mesh)
            ImGui::Text("Unlit Mesh / indirect draws %u", storm.indirectDraws);
        else
            ImGui::Text("Direct draws %llu", storm.drawn);
        ImGui::Separator();
        const bool locked = storm.replay || scan || pairLeft;
        ImGui::BeginDisabled(locked);
        ImGui::TextColored(kGold, "Work capacity C  /  %u", plan.capacity);
        ImGui::SetNextItemWidth(130);
        const bool apply =
            ImGui::InputInt("##C", &draft, 1, 1, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Apply", {-1, 0}) || apply)
        {
            if (draft < 0 || draft > static_cast<int>(kMaps))
            {
                plan.rejected = draft;
            }
            else
            {
                plan.capacity = static_cast<uint32_t>(draft);
            }
        }
        for (auto c : {0u, 6u, 8u, kMaps})
        {
            if (c)
            {
                ImGui::SameLine();
            }
            if (ImGui::Button(std::to_string(c).c_str(), {45, 24}))
            {
                plan.capacity = c;
                draft = static_cast<int>(c);
            }
        }
        if (ImGui::Button("Scan  0 1 5 6 7 8 11 12", {-1, 26}))
        {
            scan = 1;
        }
        if (draft < 0 || draft > static_cast<int>(kMaps))
        {
            ImGui::TextColored(kGold, "Outside M / C unchanged");
        }
        ImGui::Checkbox("B: merge last faces", &plan.uneven);
        ImGui::Separator();
        ImGui::TextColored(kGold, "Observation");
        ImGui::BeginDisabled(!storm.options.observe);
        int mode = static_cast<int>(plan.mode);
        for (const auto& [name, index] : {std::pair{"Detailed", 2}, {"Statistics", 1}, {"Off", 0}})
        {
            if (ImGui::RadioButton(name, &mode, index))
            {
                plan.mode = static_cast<Inspection>(index);
            }
        }
        const auto bytes = 48 + 16 * kMaps + 112 * plan.capacity;
        ImGui::Text("2 groups  /  %llu B", budget);
        ImGui::BeginDisabled(plan.mode != Inspection::Detailed);
        ImGui::TextColored(2 * bytes > budget ? kGold : kMint, "Pair %u B  /  %s", 2 * bytes,
                           2 * bytes > budget ? "one gap" : "fits");
        if (ImGui::Button("Pair, drain, repeat", {-1, 26}))
        {
            pairLeft = 3;
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::Separator();
        if (ImGui::Button("Save plan", {-1, 26}))
        {
            storm.save = true;
        }
        if (ImGui::Button("Save + replay", {-1, 26}))
        {
            storm.save = true;
            storm.next =
                Launch{.output = storm.options.output.empty() ? fs::path{}
                                                              : storm.options.output / "repeat",
                       .diagnostics = storm.options.diagnostics,
                       .observe = storm.options.observe,
                       .mesh = storm.options.mesh};
        }
        ImGui::EndDisabled();
        if (!storm.options.observe)
        {
            ImGui::TextDisabled("--no-work override");
        }
        if (lastPair)
        {
            ImGui::TextDisabled("Last pair #%llu + #%llu", lastPair, lastPair + 1);
        }
        if (lastGap)
        {
            ImGui::TextColored(kGold, "Budget gap #%llu", lastGap);
        }
        ImGui::TextDisabled("Run %llu", storm.run);
        ImGui::TextWrapped("%s", storm.notice.c_str());
        ImGui::End();
        if (scan)
        {
            plan.capacity = kSweep.at(scan - 1);
            draft = static_cast<int>(plan.capacity);
            scan = scan == kSweep.size() ? 0 : scan + 1;
        }
        if (pairLeft)
        {
            plan.defer = pairLeft-- == 3;
        }

        Panel("GPU WORK   /   ORIGINAL ORDER", size.x - 296, 16, 280, size.y - 32);
        if (!history.empty())
        {
            ImGui::BeginDisabled(storm.end);
            if (ImGui::BeginCombo("##history", pinned ? "Pinned" : "Latest view"))
            {
                if (ImGui::Selectable("Latest view", !pinned))
                {
                    pinned.reset();
                }
                for (auto i = history.rbegin(); i != history.rend(); ++i)
                {
                    if (!i->delivered &&
                        i->status == render::GeometryWorkObservationStatus::Submitted)
                    {
                        continue;
                    }
                    const auto label =
                        "#" + std::to_string(i->sequence) + "  C " +
                        std::to_string(i->plan.capacity) +
                        (i->status == render::GeometryWorkObservationStatus::BudgetFull ? "  gap"
                                                                                        : "");
                    if (ImGui::Selectable(label.c_str(), pinned && pinned->sequence == i->sequence))
                    {
                        pinned = *i;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Live"))
            {
                pinned.reset();
            }
            ImGui::EndDisabled();
            Inspect(pinned ? *pinned : history.back());
        }
        ImGui::End();

        const float width = std::max(240.f, size.x - 582.f);
        Panel("WORK PROJECTION   /   FIXED MAP", 268, size.y - 175, width, 159);
        const WorkSample* sample = pinned ? &*pinned : history.empty() ? nullptr : &history.back();
        const bool known = sample && sample->details.has_value();
        ImGui::TextDisabled(known ? "Teal: retained    Grey: outside prefix"
                                  : "No Detailed list / coverage unknown");
        ImGui::BeginDisabled(locked || pinned.has_value() || !sample ||
                             sample->plan.uneven != plan.uneven);
        for (uint32_t slot = 0; slot < 2; ++slot)
        {
            const bool shortBlock = slot && (sample ? sample->plan.uneven : plan.uneven);
            for (uint32_t face = 0; face < kFaces - static_cast<uint32_t>(shortBlock); ++face)
            {
                if (face)
                {
                    ImGui::SameLine();
                }
                const auto index = slot * kFaces + face;
                const auto item = known ? sample->details->fixed.at(index)
                                        : render::GeometryWorkItem{slot, face, 1, 1};
                const bool hit = sample && sample->inputs && sample->inputs->mapSlot == index;
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      known && Kept(*sample, item) ? kKept : kQuiet);
                ImGui::PushStyleColor(ImGuiCol_Text, hit ? kGold : ImVec4(1, 1, 1, 1));
                const auto label = std::to_string(index) + " " + Letter(item.instanceSlot) +
                                   std::to_string(item.sectionIndex);
                if (ImGui::Button(label.c_str(), {(width - 72) / 6, 24}))
                {
                    plan.object = slot + 1;
                    plan.section = face;
                    plan.follow = storm.sequence + 1;
                }
                ImGui::PopStyleColor(2);
            }
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("Select a tile to follow its current binding");
        ImGui::End();
    }
}
