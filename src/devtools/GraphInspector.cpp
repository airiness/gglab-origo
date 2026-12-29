#include <origo/devtools/GraphInspector.h>

#include <imgui.h>
#include <origo/rendergraph/Execution.h>

#include <algorithm>
#include <format>

namespace origo::devtools
{
    namespace
    {
        namespace rg = rendergraph;
        using Pass = std::optional<rg::PassIndex>;
        using Barrier = rg::PlannedBarrier;
        enum View
        {
            Plan,
            Recorded,
            Compare
        };

        const char* HazardName(rg::HazardKind kind)
        {
            using enum rg::HazardKind;
            switch (kind)
            {
            case ReadAfterWrite:
                return "read after write";
            case WriteAfterRead:
                return "write after read";
            case WriteAfterWrite:
                return "write after write";
            case LayoutTransition:
                return "layout transition";
            case Visibility:
                return "visibility";
            }
            return "unknown";
        }

        const char* Resource(const rg::GraphSnapshot& graph, size_t id)
        {
            return id < graph.resources.size() ? graph.resources[id].name.c_str()
                                               : "Unknown resource";
        }

        std::string Range(const rg::ResourceRange& range)
        {
            if (const auto* b = std::get_if<rhi::BufferRange>(&range))
            {
                return std::format("bytes {}+{}", b->offsetBytes, b->sizeBytes);
            }
            const auto& t = std::get<rg::TextureRange>(range);
            return std::format("{} mip {}+{} layer {}+{}",
                               t.aspect == rg::TextureAspect::Color ? "color" : "depth", t.firstMip,
                               t.mipCount, t.firstLayer, t.layerCount);
        }

        std::string Transition(const Barrier& b)
        {
            auto text = std::format(
                "stage/access {:x}/{:x} -> {:x}/{:x}", static_cast<unsigned>(b.source.stage),
                static_cast<unsigned>(b.source.access), static_cast<unsigned>(b.destination.stage),
                static_cast<unsigned>(b.destination.access));
            if (b.texture)
            {
                text += std::format(" layout {} -> {}", static_cast<unsigned>(b.texture->before),
                                    static_cast<unsigned>(b.texture->after));
            }
            return text;
        }

        void ShowBarrier(const rg::GraphSnapshot& graph, const Barrier& barrier)
        {
            std::string reasons;
            for (const auto index : barrier.hazards)
            {
                if (!reasons.empty())
                {
                    reasons += ", ";
                }
                reasons += index < graph.synchronization.hazards.size()
                               ? HazardName(graph.synchronization.hazards[index].kind)
                               : "unknown hazard";
            }
            ImGui::BulletText("%s - %s", Resource(graph, barrier.resource),
                              reasons.empty() ? "barrier" : reasons.c_str());
            ImGui::TextDisabled("  %s   %s", Range(barrier.physicalRange).c_str(),
                                Transition(barrier).c_str());
        }

        // Compare a multiset within one pass/export or capture boundary. Prefer exact
        // matches before pairing changed transitions on the same physical range.
        void CompareBarriers(const rg::GraphSnapshot& graph, const char* label,
                             std::span<const Barrier> expected, std::vector<const Barrier*> actual,
                             Pass pass, bool capture = false)
        {
            std::vector<const Barrier*> unmatched;
            const auto sameRange = [](const Barrier& a, const Barrier& b)
            {
                return a.resource == b.resource && a.beforePass == b.beforePass &&
                       a.physicalRange == b.physicalRange;
            };
            for (const auto& a : expected)
            {
                if (!capture && a.beforePass != pass)
                {
                    continue;
                }
                const auto found = std::ranges::find_if(
                    actual,
                    [&](const Barrier* b)
                    {
                        return sameRange(a, *b) && a.source == b->source &&
                               a.destination == b->destination &&
                               a.texture.has_value() == b->texture.has_value() &&
                               (!a.texture || (a.texture->before == b->texture->before &&
                                               a.texture->after == b->texture->after));
                    });
                if (found == actual.end())
                {
                    unmatched.push_back(&a);
                }
                else
                {
                    actual.erase(found);
                }
            }
            if (unmatched.empty() && actual.empty())
            {
                ImGui::TextDisabled("%s: match", label);
                return;
            }
            const auto print = [&](const char* change, const Barrier& b)
            {
                ImGui::Text("%s: %s %s   %s", label, change, Resource(graph, b.resource),
                            Range(b.physicalRange).c_str());
                ImGui::TextDisabled("%s", Transition(b).c_str());
            };
            for (const auto* a : unmatched)
            {
                const auto found = std::ranges::find_if(actual, [&](const Barrier* b)
                                                        { return sameRange(*a, *b); });
                if (found == actual.end())
                {
                    print("missing", *a);
                }
                else
                {
                    print("changed", *a);
                    ImGui::TextDisabled("now %s", Transition(**found).c_str());
                    actual.erase(found);
                }
            }
            for (const auto* b : actual)
            {
                print("added", *b);
            }
        }

        void Synchronization(const GraphInspection& item, int mode, Pass pass)
        {
            const auto& graph = item.graph;
            const auto& sync = graph.synchronization;
            std::vector<const Barrier*> resolved, actual;
            if (mode != Recorded)
            {
                for (const auto& b : sync.barriers)
                {
                    if (b.beforePass == pass)
                    {
                        if (mode == Plan)
                        {
                            ShowBarrier(graph, b);
                        }
                        else
                        {
                            resolved.push_back(&b);
                        }
                    }
                }
            }
            if (mode == Plan || !item.run)
            {
                return;
            }
            for (const auto& b : item.run->barriers)
            {
                if (!b.capture && b.barrier.beforePass == pass)
                {
                    if (mode == Recorded)
                    {
                        ShowBarrier(graph, b.barrier);
                    }
                    else
                    {
                        actual.push_back(&b.barrier);
                    }
                }
            }
            if (mode == Compare)
            {
                if (item.baseBarriers)
                {
                    CompareBarriers(graph, "Base / resolved", *item.baseBarriers,
                                    std::move(resolved), pass);
                }
                CompareBarriers(graph, "Resolved / recorded", sync.barriers, std::move(actual),
                                pass);
            }
            for (const auto& entry : item.run->captures)
            {
                const auto& c = entry.capture;
                if (c.pass != pass)
                {
                    continue;
                }
                ImGui::Text("Capture %zu %s pass: %s v%zu   %s", entry.captureIndex,
                            c.position == rg::PassBoundary::Before ? "before" : "after",
                            Resource(graph, c.version.resource), c.version.version,
                            Range(c.range).c_str());
                ImGui::TextDisabled("Readback barrier: access %x -> %x",
                                    static_cast<unsigned>(entry.readbackSource.access),
                                    static_cast<unsigned>(entry.readbackDestination.access));
                for (bool after : {false, true})
                {
                    const auto* boundary = after ? "After copy" : "Before copy";
                    std::vector<const Barrier*> copies;
                    for (const auto& b : item.run->barriers)
                    {
                        if (b.capture == entry.captureIndex && b.afterCopy == after)
                        {
                            if (mode == Recorded)
                            {
                                ImGui::TextDisabled("%s", boundary);
                                ShowBarrier(graph, b.barrier);
                            }
                            else
                            {
                                copies.push_back(&b.barrier);
                            }
                        }
                    }
                    if (mode == Compare && entry.captureIndex < sync.observations.size())
                    {
                        const auto& obs = sync.observations[entry.captureIndex];
                        CompareBarriers(graph, boundary, after ? obs.afterCopy : obs.beforeCopy,
                                        std::move(copies), pass, true);
                    }
                    else if (mode == Compare)
                    {
                        ImGui::TextDisabled("%s: resolved details unavailable", boundary);
                    }
                }
            }
        }

        void Accesses(const rg::GraphSnapshot& graph, std::span<const rg::PlannedAccess> accesses)
        {
            size_t index = 0;
            for (const auto& a : accesses)
            {
                const auto* mode = a.mode == rg::AccessMode::Read    ? "read"
                                   : a.mode == rg::AccessMode::Write ? "write"
                                                                     : "read/write";
                ImGui::Text("#%zu %s %s v%zu%s", index++, mode, Resource(graph, a.input.resource),
                            a.input.version,
                            a.output ? std::format(" -> v{}", a.output->version).c_str() : "");
                for (const auto& range : a.ranges)
                {
                    ImGui::TextDisabled("  %s", Range(range).c_str());
                }
                for (const auto& source : a.sources)
                {
                    if (source.producer)
                    {
                        ImGui::TextDisabled("  from pass %zu v%zu", *source.producer,
                                            source.version);
                    }
                    else if (source.importedRevision)
                    {
                        ImGui::TextDisabled("  import revision %llu", *source.importedRevision);
                    }
                }
            }
        }

        void Commands(const rg::GraphRunRecord& run, size_t pass)
        {
            if (run.inputStatus == rg::ShaderInputStatus::InvalidLayout)
            {
                ImGui::TextDisabled("Shader inputs unavailable: invalid field layout");
            }
            if (run.inputStatus == rg::ShaderInputStatus::OutOfMemory)
            {
                ImGui::TextDisabled("Shader inputs unavailable: out of memory");
            }
            auto inputs = run.shaderInputs.begin();
            for (size_t i = 0; i < run.commands.size(); ++i)
            {
                const auto& cmd = run.commands[i];
                if (cmd.pass != pass)
                {
                    continue;
                }
                if (const auto* draw = std::get_if<rhi::DrawArguments>(&cmd.arguments))
                {
                    ImGui::Text("Draw %s   vertices %u+%u   instances %u+%u", cmd.name.c_str(),
                                draw->firstVertex, draw->vertexCount, draw->firstInstance,
                                draw->instanceCount);
                }
                else if (const auto* mesh = std::get_if<rg::RecordedMeshDraw>(&cmd.arguments))
                {
                    ImGui::Text("DrawMeshIndirect %s   arguments #%zu   %s", cmd.name.c_str(),
                                mesh->argumentAccess, Range(mesh->bytes).c_str());
                }
                else
                {
                    const auto& groups = std::get<std::array<uint32_t, 3>>(cmd.arguments);
                    ImGui::Text("Dispatch %s   %u x %u x %u", cmd.name.c_str(), groups[0],
                                groups[1], groups[2]);
                }
                std::string bindings;
                for (const auto index : cmd.accesses)
                {
                    bindings += std::format(" #{}", index);
                }
                if (!bindings.empty())
                {
                    ImGui::TextDisabled("Accesses:%s", bindings.c_str());
                }
                while (inputs != run.shaderInputs.end() && inputs->commandIndex < i)
                {
                    ++inputs;
                }
                if (inputs != run.shaderInputs.end() && inputs->commandIndex == i)
                {
                    ImGui::TextDisabled("Command %zu   program %llu   variant %llu", i,
                                        inputs->programId, inputs->variantId);
                    for (const auto& field : inputs->fields)
                    {
                        if (const auto* value = std::get_if<uint32_t>(&field.value))
                        {
                            ImGui::Text("%s = %u", field.name.c_str(), *value);
                        }
                        else
                        {
                            const auto& view = std::get<rg::RecordedView>(field.value);
                            ImGui::Text("%s = access #%zu   bytes %llu+%llu", field.name.c_str(),
                                        view.access, view.bytes.offsetBytes, view.bytes.sizeBytes);
                        }
                    }
                }
            }
        }
    }

    Pass DrawGraphInspector(const std::optional<GraphInspection>& submission, Pass selected,
                            bool reveal)
    {
        if (!submission)
        {
            ImGui::TextUnformatted("No submitted output yet.");
            return {};
        }
        const auto& item = *submission;
        const auto& graph = item.graph;
        const auto* run = item.run;
        ImGui::Text("%s: %s", item.nameLabel, item.name);
        for (const auto& field : item.submissions)
        {
            if (&field != item.submissions.data())
            {
                ImGui::SameLine(0, 16);
            }
            ImGui::Text("%s: %llu", field.label, field.value);
        }
        const auto id = ImGui::GetID("Graph view");
        auto* storage = ImGui::GetStateStorage();
        int mode = run ? storage->GetInt(id, Recorded) : Plan;
        ImGui::RadioButton("Plan", &mode, Plan);
        ImGui::BeginDisabled(!run);
        ImGui::SameLine();
        ImGui::RadioButton("Recorded", &mode, Recorded);
        ImGui::SameLine();
        ImGui::RadioButton("Compare", &mode, Compare);
        ImGui::EndDisabled();
        if (run)
        {
            storage->SetInt(id, mode);
            ImGui::TextDisabled("%s | resolved synchronization", !run->point      ? "Recorded only"
                                                                 : item.completed ? "Completed"
                                                                                  : "Submitted");
        }
        else
        {
            ImGui::TextDisabled("Base synchronization | no recording");
        }
        if (mode == Compare)
        {
            const auto captureCount = std::ranges::count_if(run->barriers, [](const auto& b)
                                                            { return b.capture.has_value(); });
            ImGui::Text(
                "Barriers: base %s   resolved %zu   recorded %zu",
                item.baseBarriers ? std::to_string(item.baseBarriers->size()).c_str() : "n/a",
                graph.synchronization.barriers.size(), run->barriers.size() + run->captures.size());
            ImGui::TextDisabled(
                "Recorded includes %zu capture transitions and %zu readback barriers",
                static_cast<size_t>(captureCount), run->captures.size());
            if (!item.baseBarriers)
            {
                ImGui::TextDisabled("Base details unavailable");
            }
        }
        if (mode == Plan && ImGui::TreeNode("Resources and lifetimes"))
        {
            for (size_t i = 0; i < graph.resources.size(); ++i)
            {
                ImGui::Text("[%zu] %s", i, Resource(graph, i));
                if (i < graph.lifetimes.size() && graph.lifetimes[i])
                {
                    ImGui::SameLine();
                    ImGui::TextDisabled("pass %zu .. %zu", graph.lifetimes[i]->first,
                                        graph.lifetimes[i]->last);
                }
            }
            ImGui::TreePop();
        }
        if (mode == Recorded && !run->allocations.empty() &&
            ImGui::TreeNode("Transient allocations"))
        {
            for (const auto& a : run->allocations)
            {
                ImGui::Text("[%zu] %s   allocation %llu", a.resource, a.name.c_str(), a.allocation);
            }
            ImGui::TreePop();
        }
        Pass clicked;
        for (size_t pass = 0; pass < graph.passes.size(); ++pass)
        {
            const auto& p = graph.passes[pass];
            ImGui::PushID(static_cast<int>(pass));
            const bool active = selected == pass;
            if (active && reveal)
            {
                ImGui::SetNextItemOpen(true);
            }
            const auto flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow |
                               (active ? ImGuiTreeNodeFlags_Selected : 0) |
                               (!selected ? ImGuiTreeNodeFlags_DefaultOpen : 0);
            const bool open = ImGui::TreeNodeEx("pass", flags, "[%zu] %s", pass, p.name.c_str());
            if (active && reveal)
            {
                ImGui::SetScrollHereY(0.05f);
            }
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
            {
                clicked = pass;
            }
            if (open)
            {
                if (mode == Recorded)
                {
                    const auto it = std::ranges::find(run->passes, pass);
                    if (it == run->passes.end())
                    {
                        ImGui::TextDisabled("Not in recorded pass order");
                    }
                    else
                    {
                        ImGui::TextDisabled("Recorded order %zu",
                                            static_cast<size_t>(it - run->passes.begin()));
                    }
                    Commands(*run, pass);
                }
                Synchronization(item, mode, pass);
                if (mode != Compare && !p.accesses.empty())
                {
                    if (active && reveal)
                    {
                        ImGui::SetNextItemOpen(true);
                    }
                    if (ImGui::TreeNode("Accesses"))
                    {
                        Accesses(graph, p.accesses);
                        ImGui::TreePop();
                    }
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (ImGui::TreeNodeEx("Final target state", ImGuiTreeNodeFlags_DefaultOpen))
        {
            Synchronization(item, mode, {});
            if (mode != Compare)
            {
                Accesses(graph, graph.exports);
            }
            ImGui::TreePop();
        }
        return clicked;
    }
}
