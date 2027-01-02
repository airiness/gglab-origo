#include "Storm.h"

#include <imgui.h>
#include <algorithm>

namespace origo::foundry
{
    namespace
    {
        const ImVec4 kAccent{.35f, .86f, .76f, 1};
        const ImVec4 kWarning{1, .73f, .4f, 1};
        uint64_t Value(const Json& row, const char* name)
        {
            return row.at(name).get<uint64_t>();
        }

        void Population(const WorkSample& sample, const Json& row)
        {
            ImGui::TableNextColumn();
            ImGui::Text("%llu", Value(row, "live"));
            ImGui::TableNextColumn();
            if (!sample.stats)
            {
                ImGui::TextDisabled(
                    "%s", sample.delivered ? "Failed"
                          : sample.status == render::GeometryWorkObservationStatus::BudgetFull
                              ? "Budget full"
                          : sample.status == render::GeometryWorkObservationStatus::None
                              ? "Off"
                              : "Pending");
                return;
            }
            const auto& s = *sample.stats;
            ImGui::Text("%u", s.testedInstances);
            ImGui::TableNextColumn();
            ImGui::Text("%u", s.passedInstances);
            ImGui::TableNextColumn();
            ImGui::Text("%u", s.requestedCount);
            ImGui::TableNextColumn();
            ImGui::TextColored(kAccent, "%u", s.effectiveCount);
            ImGui::TableNextColumn();
            ImGui::Text("%u", s.droppedCount);
            ImGui::TableNextColumn();
            ImGui::Text("%u",
                        static_cast<unsigned>(std::count_if(
                            sample.details->checks.begin(),
                            sample.details->checks.begin() + s.effectiveCount, [](const auto& c)
                            { return c.status == render::GeometryWorkStatus::Success; })));
        }
    }

    void Study::Controls(Storm& storm)
    {
        auto& options = storm.options;
        auto size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({10, 10});
        ImGui::SetNextWindowSize({size.x - 20, sealed ? size.y - 20 : 82});
        ImGui::Begin("Constant Effective Work", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::TextColored(kAccent, "CONSTANT EFFECTIVE WORK   /   %s   /   %s", backend.c_str(),
                           sealed ? "SETTLED" : "COLLECTING");
        ImGui::Text("Run %llu    M %u   C %u    %llu B    %s", storm.run, m_Maps, options.capacity,
                    options.budget, m_Observe ? "Detailed" : "Work off");
        if (!sealed)
        {
            if (storm.paused)
                ImGui::Text("T%llu   /   Enter to advance", storm.targets.at(storm.sequence));
            ImGui::End();
            return;
        }
        ImGui::Separator();
        if (ImGui::BeginTable("Views", 8,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            for (const auto* name : {"View / tick", "Live", "Tested", "Passed", "Request",
                                     "Effective", "Drop", "Consumed"})
                ImGui::TableSetupColumn(name);
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < m_History.size(); ++i)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const auto label =
                    std::to_string(i + 1) + "   /   " + std::to_string(storm.targets[i]);
                if (ImGui::Selectable(label.c_str(), m_Cursor == i,
                                      ImGuiSelectableFlags_SpanAllColumns))
                    m_Cursor = i;
                Population(m_History[i], m_Rows[i]);
            }
            ImGui::EndTable();
        }
        if (m_Observe)
        {
            const auto top = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x - 16;
            auto* draw = ImGui::GetWindowDrawList();
            for (size_t i = 1; i < m_History.size(); ++i)
            {
                const auto& a = m_History[i - 1].stats;
                const auto& b = m_History[i].stats;
                if (!a || !b)
                    continue;
                const float dx = width / static_cast<float>(m_History.size() - 1);
                const auto line = [&](uint32_t p, uint32_t q, ImU32 color)
                {
                    draw->AddLine(
                        {top.x + 8 + dx * (i - 1),
                         top.y + 38 - 34 * p / static_cast<float>(m_Maps)},
                        {top.x + 8 + dx * i, top.y + 38 - 34 * q / static_cast<float>(m_Maps)},
                        color, 2);
                };
                line(a->requestedCount, b->requestedCount, IM_COL32(246, 181, 104, 255));
                line(a->effectiveCount, b->effectiveCount, IM_COL32(80, 214, 188, 255));
            }
            ImGui::Dummy({width, 43});
            ImGui::TextColored(kWarning, "Demand");
            ImGui::SameLine();
            ImGui::TextColored(kAccent, "Effective   /   gaps left open");
            ImGui::SameLine();
            ImGui::Text("  group %llu B, already held %llu B", m_History[m_Cursor].required,
                        m_History[m_Cursor].outstanding);
        }
        if (ImGui::Button("Bookmark: B at crossing"))
            m_Cursor = 1;
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Successor);
        if (ImGui::Button("New owner"))
            m_Cursor = *m_Successor;
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Removal"))
            m_Cursor = 2;
#if ORIGO_FOUNDRY_CAPTURE
        if (m_Archive)
        {
            ImGui::SameLine();
            if (ImGui::Button(m_Pipe ? "Revoke" : "Share bookmark"))
            {
                if (m_Pipe)
                {
                    m_Pipe->Revoke();
                    m_Pipe.reset();
                    std::cout << "Bookmark revoked" << std::endl;
                }
                else
                    Share(storm);
            }
            ImGui::SameLine();
            if (ImGui::Button("Open report"))
                OpenReport(storm);
            if (!m_First.is_null() && !options.restricted)
            {
                ImGui::SameLine();
                if (ImGui::Button("Share T1"))
                    Share(storm, true);
                ImGui::SameLine();
                if (ImGui::Button(options.previous.contains("first") ? "Open pair" : "Open T1"))
                    OpenReport(storm, true);
            }
            if (m_Pipe)
            {
                ImGui::TextWrapped("%s", m_Pipe->Endpoint().c_str());
                ImGui::TextDisabled("%s", options.restricted ? "Restricted"
                                          : m_SharingFirst
                                              ? "Shared: T1 only. Current selection is private."
                                              : "Shared: #2 only. Current selection is private.");
            }
        }
#endif
        ImGui::Separator();
        const auto& row = m_Rows[m_Cursor];
        const auto& sample = m_History[m_Cursor];
        if (row.at("slotOwner").is_null())
            ImGui::TextColored(kWarning, "Slot %u vacant. Showing the resident for context.",
                               m_Original->GetSlot());
        ImGui::Text("Object %llu   /   publication %llu  rev %llu   /   point %llu",
                    sample.plan.object, sample.sequence, sample.revision, sample.point);
        if (sample.inputs)
        {
            const auto& input = *sample.inputs;
            const auto& id = input.binding.target.instance;
            ImGui::Text("Instance %u:%u   section %u   map %u   material %u:%u", id.GetSlot(),
                        id.GetGeneration(), sample.plan.section, input.mapSlot,
                        input.binding.effectiveMaterial.GetSlot(),
                        input.binding.effectiveMaterial.GetGeneration());
            ImGui::Text(
                "Operation %llu   scene submission %llu   output %llu   delivered after #%llu",
                Value(row.at("primary"), "operation"), Value(row.at("primary"), "submission"),
                Value(row.at("output"), "submission"), sample.delivered);
        }
        if (sample.details)
        {
            const auto count = sample.stats->effectiveCount;
            if (sample.selected)
            {
                ImGui::TextColored(kAccent, "Selected section at list[%u]", *sample.selected);
                ImGui::SameLine();
                if (ImGui::SmallButton("Follow"))
                    m_Position = static_cast<int>(*sample.selected);
            }
            else if (sample.stats->droppedCount)
                ImGui::TextColored(kWarning, "Absent from prefix. Reservation offset unknown.");
            else
                ImGui::TextColored(kWarning, "Not in complete list. No consumer for this section.");
            if (count)
            {
                m_Position = std::clamp(m_Position, 0, static_cast<int>(count - 1));
                ImGui::SliderInt("Raw position", &m_Position, 0, static_cast<int>(count - 1));
                const auto& item = sample.details->list[m_Position];
                const auto& check = sample.details->checks[m_Position];
                ImGui::Text("List[%d] %u:%u / %u  ->  %u:%u / %u   material %u:%u   map %u",
                            m_Position, item.instanceSlot, item.instanceGeneration,
                            item.sectionIndex, check.instanceSlot, check.instanceGeneration,
                            check.sectionIndex, check.materialSlot, check.materialGeneration,
                            check.mapSlot);
                ImGui::Text("Geometry %u:%u   triangles [%u,%u)   status %s", check.geometrySlot,
                            check.geometryGeneration, check.firstTriangle,
                            check.firstTriangle + check.triangleCount,
                            check.status == render::GeometryWorkStatus::Success ? "success"
                                                                                : "failed");
            }
        }
        else
            ImGui::TextDisabled("Consumption unknown. No delivered detail at this cutoff.");
        ImGui::Separator();
        ImGui::TextWrapped("Saved %s", options.output.string().c_str());
        const auto repeat = [&](uint32_t capacity, bool rain, bool gap)
        {
            Launch next;
            next.study = true;
            next.capacity = capacity;
            next.rain = rain;
            next.budget = gap ? kPairBudget : kFullBudget;
            next.allowGap = gap;
            next.afterRemoval = options.afterRemoval;
            next.diagnostics = options.diagnostics;
            next.observe = options.observe;
            next.restricted = options.restricted;
            if (rain == options.rain)
            {
                next.replay = options.output / "recording.txt";
                if (m_Observe)
                {
                    next.previous = {{"run", storm.run},
                                     {"capacity", options.capacity},
                                     {"path", options.output.string()}};
#if ORIGO_FOUNDRY_CAPTURE
                    if (!m_OpenedFirst.is_null() && options.capacity != capacity)
                    {
                        next.previous["first"] = m_First;
                        next.previous["report"] = m_OpenedFirst;
                    }
#endif
                    for (size_t i = 0; i < m_History.size(); ++i)
                    {
                        const auto& old = m_History[i];
                        next.previous["views"].push_back(
                            {{"submission", m_Rows[i].at("primary").at("submission")},
                             {"point", old.point},
                             {"effective",
                              old.stats ? Json(old.stats->effectiveCount) : Json(nullptr)}});
                    }
                }
            }
            storm.next = next;
        };
        if (ImGui::Button("Replay C=6"))
            repeat(6, options.rain, false);
        ImGui::SameLine();
        if (ImGui::Button("Replay C=12"))
            repeat(12, options.rain, false);
        ImGui::SameLine();
        if (ImGui::Button("Budget gap"))
            repeat(12, false, true);
        ImGui::SameLine();
        if (ImGui::Button(options.rain ? "Two cubes" : "Crossing rain"))
            repeat(6, !options.rain, false);
        ImGui::Separator();
        if (m_Observe && !options.rain)
        {
            if (ImGui::SmallButton(options.afterRemoval ? "Collect after crossing"
                                                        : "Collect after removal"))
            {
                repeat(options.capacity, false, false);
                storm.next->afterRemoval = !options.afterRemoval;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("Fresh Run only. Earlier gaps stay open.");
        }
        ImGui::TextColored(kAccent, "SLOT HISTORY   /   scene %llu   slot %u   /   B at T25",
                           m_Original->GetSceneId(), m_Original->GetSlot());
        for (size_t i = 0; i < m_Rows.size(); ++i)
        {
            const auto& owner = m_Rows[i].at("slotOwner");
            if (owner.is_null())
                ImGui::Text("#%zu   T%llu   vacant", i + 1, storm.targets[i]);
            else
            {
                const auto& id = owner.at("instance");
                ImGui::Text("#%zu   T%llu   object %llu   slot %u:%u    %s", i + 1,
                            storm.targets[i], Value(owner, "object"), id.at(0).get<uint32_t>(),
                            id.at(1).get<uint32_t>(),
                            i == 1             ? "B bookmark"
                            : m_Successor == i ? "New owner"
                                               : "");
            }
        }
        if (!options.previous.is_null())
        {
            const auto& prior = options.previous;
            ImGui::TextColored(kAccent, "COMPARE   /   Run %llu  C=%llu", Value(prior, "run"),
                               Value(prior, "capacity"));
            bool different = false;
            for (size_t i = 0; i < m_History.size(); ++i)
            {
                const auto& before = prior.at("views").at(i);
                const auto& after = m_History[i];
                const auto effective =
                    after.stats ? Json(after.stats->effectiveCount) : Json(nullptr);
                if (before.at("effective") != effective)
                {
                    different = true;
                    ImGui::Text("First E or coverage difference at T%llu: %s -> %s",
                                storm.targets[i], before.at("effective").dump().c_str(),
                                effective.dump().c_str());
                    ImGui::Text("Submissions %llu -> %llu   /   points %llu -> %llu",
                                Value(before, "submission"),
                                Value(m_Rows[i].at("primary"), "submission"),
                                Value(before, "point"), after.point);
                    if (ImGui::SmallButton("Go to difference"))
                        m_Cursor = i;
                    break;
                }
            }
            if (!different)
                ImGui::TextDisabled("No effective-count or coverage difference");
            ImGui::TextWrapped("Prior evidence: %s", prior.at("path").get<std::string>().c_str());
        }
        if (!storm.notice.empty())
            ImGui::TextWrapped("%s", storm.notice.c_str());
        ImGui::End();
    }
}
