#include "ProfilerDetails.h"

#include <origo/rendergraph/GpuTimings.h>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace origo::devtools::detail
{
    namespace
    {
        namespace p = profiling;
        constexpr ImU32 kCpu = IM_COL32(96, 183, 239, 255);
        constexpr ImU32 kBody = IM_COL32(98, 218, 182, 255);
        constexpr ImU32 kSelected = IM_COL32(251, 184, 103, 255);

        const char* Name(p::Attempt state)
        {
            using enum p::Attempt;
            switch (state)
            {
            case Started:
                return "Started";
            case Recorded:
                return "Recorded";
            case Rejected:
                return "Rejected";
            case Cancelled:
                return "Cancelled";
            case Submitted:
                return "Submitted";
            case Unknown:
                return "Unknown";
            }
            return "Unknown";
        }

        const char* Name(p::TimingDetail mode)
        {
            using enum p::TimingDetail;
            switch (mode)
            {
            case Off:
                return "Off";
            case Graph:
                return "Graph";
            case Selected:
                return "Selected";
            case All:
                return "All";
            }
            return "Unknown";
        }

        const char* Presentation(const p::Sample& sample)
        {
            using enum p::Presentation;
            switch (sample.presentation)
            {
            case NoOutput:
                switch (sample.acquireSkip)
                {
                case p::AcquireSkip::NotReady:
                    return "Acquire NotReady";
                case p::AcquireSkip::Timeout:
                    return "Acquire Timeout";
                case p::AcquireSkip::OutOfDate:
                    return "Acquire OutOfDate";
                default:
                    return "No output";
                }
            case Offscreen:
                return "Offscreen";
            case Pending:
                return "Present pending";
            case Presented:
                return "Presented";
            case Suboptimal:
                return "Suboptimal";
            case OutOfDate:
                return "OutOfDate";
            case Failed:
                return "Failed";
            }
            return "Unknown";
        }

        std::string Identity(const p::Sample& s)
        {
            auto label = std::format("#{}  {}", s.key.operation, Name(s.attempt));
            if (s.scene)
            {
                label += std::format("   /   Scene {}:{} r{}", s.scene, s.sequence, s.revision);
                if (s.color)
                {
                    label += std::format("   /   Color {} @ {}", s.color, s.sceneGraph.id.point);
                }
            }
            else if (s.sceneGraph.id.graph)
            {
                label += std::format("   /   {} Graph {}", s.Workload(), s.sceneGraph.id.graph);
            }
            if (s.outputGraph.id.point)
            {
                label += std::format("   /   Output {} @ {}", s.outputGraph.id.submission,
                                     s.outputGraph.id.point);
                if (!MatchedColor(s))
                {
                    label += " (unverified color)";
                }
            }
            else if (s.outputGraph.id.graph)
            {
                label += std::format("   /   Output {}", Name(s.outputGraph.attempt));
            }
            if (s.scene || s.presentation != p::Presentation::NoOutput)
            {
                label += std::format("   /   {}", Presentation(s));
            }
            return label;
        }

    }

    static const char* TimingIssue(uint32_t issue)
    {
        using enum rendergraph::TimingIssue;
        switch (static_cast<rendergraph::TimingIssue>(issue))
        {
        case None:
            return "none";
        case Unsupported:
            return "unsupported clock";
        case MissingPass:
            return "missing pass";
        case LimitExceeded:
            return "marker limit exceeded";
        case Busy:
            return "budget full";
        case AllocationFailed:
            return "allocation failed";
        case Backend:
            return "backend error";
        case Stopped:
            return "collection stopped";
        }
        return "unknown";
    }

    void DrawTimingIssues(const p::GpuRecord& graph)
    {
        if (graph.issue)
        {
            ImGui::Text("Admission: %s (%u)", TimingIssue(graph.issue), graph.issue);
        }
        if (graph.failure != p::GpuFailure::None)
        {
            ImGui::Text("Timing failure: %s", p::GpuFailureName(graph.failure));
        }
    }

    namespace
    {
        void DescribeGraph(const char* label, const p::GpuRecord& gpu)
        {
            const auto& id = gpu.id;
            ImGui::Text("%s   graph %llu   %s", label, id.graph, Name(gpu.attempt));
            if (id.point)
            {
                ImGui::Text("Device generation %llu   queue %u   submission %llu   point %llu",
                            id.device, id.queue, id.submission, id.point);
            }
            ImGui::Text("Requested %s   actual %s   %s", Name(gpu.requested), Name(gpu.actual),
                        detail::Name(gpu.state));
            if (gpu.target.front())
            {
                ImGui::SameLine();
                ImGui::Text("target %.*s", static_cast<int>(gpu.target.size()), gpu.target.data());
                if (gpu.targetOccurrence)
                {
                    ImGui::SameLine();
                    ImGui::Text("occurrence %zu", *gpu.targetOccurrence);
                }
            }
            DrawTimingIssues(gpu);
            if (gpu.collectedNs)
            {
                ImGui::Text("Collected at step %llu, %llu ns", gpu.collected, gpu.collectedNs);
            }
        }

    }

    void DrawIdentity(const p::Sample& s, p::Cursor cutoff)
    {
        ImGui::Text("Run %llu   dictionary %llu   cutoff %llu   step %llu   configuration %llu",
                    s.key.run, s.key.dictionary, cutoff.position, s.step, s.configuration);
        ImGui::TextUnformatted(Presentation(s));
        ImGui::Text("Scopes %s   counters %s   statistics %s", s.sampling.scopes ? "on" : "off",
                    s.sampling.counters ? "on" : "off", s.Eligible() ? "eligible" : "excluded");
        if (s.sceneGraph.id.graph || s.sceneGraph.id.point)
        {
            DescribeGraph(s.scene ? "Scene" : "Independent", s.sceneGraph);
        }
        if (s.outputGraph.id.graph || s.outputGraph.id.point)
        {
            DescribeGraph("Output", s.outputGraph);
            if (!s.outputGraph.id.point)
            {
                ImGui::TextDisabled("No output submission");
            }
            else if (MatchedColor(s))
            {
                if (s.scene)
                {
                    ImGui::Text("Imports color %llu from scene %llu:%llu at point %llu",
                                s.producerColor, s.scene, s.sequence, s.producerPoint);
                }
                else
                {
                    ImGui::Text("Imports background %llu from independent graph at point %llu",
                                s.producerColor, s.producerPoint);
                }
            }
            else
            {
                ImGui::Text("Producer not verified: color %llu at point %llu", s.producerColor,
                            s.producerPoint);
            }
        }
        if (s.workload.front())
        {
            ImGui::Text("Workload %.*s    %u x %u", static_cast<int>(s.workload.size()),
                        s.workload.data(), s.width, s.height);
        }
        if (s.scene && s.width && s.height)
        {
            ImGui::Text("View %u x %u   vertical FOV %.9g rad   near %.9g m", s.width, s.height,
                        s.verticalFovRadians, s.nearPlaneMeters);
            ImGui::TextDisabled("World to view (rows)");
            for (size_t i = 0; i < 4; ++i)
            {
                ImGui::Text("%15.9g %15.9g %15.9g %15.9g", s.worldToView[i], s.worldToView[i + 4],
                            s.worldToView[i + 8], s.worldToView[i + 12]);
            }
        }
    }

    namespace
    {
        void Bar(uint64_t offset, uint64_t ticks, uint64_t total, ImU32 color)
        {
            const auto pos = ImGui::GetCursorScreenPos();
            const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            const float height = ImGui::GetTextLineHeight();
            auto* draw = ImGui::GetWindowDrawList();
            const auto x = [&](uint64_t value)
            {
                return pos.x + width * static_cast<float>(
                                           static_cast<double>(value) /
                                           static_cast<double>(std::max<uint64_t>(1, total)));
            };
            draw->AddRectFilled({pos.x, pos.y + 2}, {pos.x + width, pos.y + height - 2},
                                IM_COL32(53, 65, 78, 255));
            const float start = std::min(pos.x + width - 1, x(offset));
            draw->AddRectFilled({start, pos.y + 2},
                                {std::max(start + 1, x(offset + ticks)), pos.y + height - 2},
                                color);
            ImGui::Dummy({width, height});
        }

        std::string Duration(std::optional<uint64_t> ticks, uint64_t hz)
        {
            if (!ticks || !hz)
            {
                return "n/a";
            }
            return std::format("{:.3f} us",
                               static_cast<double>(*ticks) * 1e6 / static_cast<double>(hz));
        }

        void DrawCpu(const ProfileView& view)
        {
            const auto& s = *view.sample;
            if (s.reuseWaitPoint)
            {
                ImGui::Text("Explicit wait: frame slot reuse at graphics point %llu",
                            s.reuseWaitPoint);
            }
            if (!s.scopeCount || s.scopeCount > s.scopes.size())
            {
                ImGui::TextDisabled("CPU scopes: %s",
                                    s.sampling.scopes ? "no usable records" : "not selected");
                return;
            }
            const auto tree = AnalyzeCpu(s);
            if (!tree.validTree || s.diagnostics.droppedScopes)
            {
                ImGui::Text("Incomplete decomposition   dropped %llu   invalid tree %s",
                            s.diagnostics.droppedScopes, tree.validTree ? "no" : "yes");
            }
            if (ImGui::BeginTable("Scopes", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
            {
                ImGui::TableSetupColumn("Scope");
                ImGui::TableSetupColumn("Elapsed", ImGuiTableColumnFlags_WidthFixed, 100);
                ImGui::TableSetupColumn("Self", ImGuiTableColumnFlags_WidthFixed, 100);
                ImGui::TableSetupColumn("Operation clock");
                ImGui::TableHeadersRow();
                const auto draw = [&](auto&& self, size_t i) -> void
                {
                    const auto& scope = s.scopes[i];
                    const auto& row = tree.rows[i];
                    const auto* meta = scope.definition < view.definitions.size()
                                           ? &view.definitions[scope.definition].metadata
                                           : nullptr;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    const bool branch = tree.validTree && row.hasChildren;
                    const auto flags =
                        ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth |
                        (branch ? 0
                                : ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
                    const auto name = meta ? std::format("{}.{}", meta->producer, meta->key)
                                           : std::format("Scope {}", scope.definition);
                    ImGui::PushID(static_cast<int>(i));
                    const bool open = ImGui::TreeNodeEx("ScopeRow", flags, "%s", name.c_str());
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::BeginTooltip();
                        ImGui::Text("[%llu, %llu) ticks   %llu Hz", scope.begin, scope.end,
                                    s.ticksPerSecond);
                        if (row.elapsed)
                        {
                            ImGui::Text("Elapsed %llu ticks   Self %s", *row.elapsed,
                                        row.self ? std::format("{} ticks", *row.self).c_str()
                                                 : "Incomplete");
                        }
                        if (meta)
                        {
                            ImGui::TextUnformatted(meta->meaning.data(),
                                                   meta->meaning.data() + meta->meaning.size());
                        }
                        ImGui::EndTooltip();
                    }
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(Duration(row.elapsed, s.ticksPerSecond).c_str());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextUnformatted(row.self ? Duration(row.self, s.ticksPerSecond).c_str()
                                                    : "Incomplete");
                    ImGui::TableSetColumnIndex(3);
                    if (row.elapsed)
                    {
                        Bar(scope.begin - tree.begin, *row.elapsed, tree.end - tree.begin, kCpu);
                    }
                    if (branch && open)
                    {
                        for (size_t j = i + 1; j < s.scopeCount; ++j)
                        {
                            if (s.scopes[j].parent == i)
                            {
                                self(self, j);
                            }
                        }
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                };
                for (size_t i = 0; i < s.scopeCount; ++i)
                {
                    if (!tree.validTree || s.scopes[i].parent == p::kNoScope)
                    {
                        draw(draw, i);
                    }
                }
                ImGui::EndTable();
            }
            if (s.host)
            {
                ImGui::TextDisabled("Before operation: Event Wait %.3f us (%llu calls, no queue "
                                    "target). See Observation.",
                                    static_cast<double>(s.host->eventWait.nanoseconds) / 1000,
                                    s.host->eventWait.calls);
            }
        }

        void DrawObservation(const p::Sample& s, std::string_view pacing)
        {
            if (s.host)
            {
                const auto& host = *s.host;
                if (pacing.empty())
                {
                    pacing = "unknown";
                }
                ImGui::Text("Frame pacing   %.*s", static_cast<int>(pacing.size()), pacing.data());
                ImGui::Text("Host Interval  %s",
                            host.intervalNs
                                ? std::format("{:.3f} ms  ({} ns)",
                                              static_cast<double>(*host.intervalNs) * 1e-6,
                                              *host.intervalNs)
                                      .c_str()
                                : "unavailable");
                ImGui::Text("Host start     %llu ns", host.startNs);
                const auto span = [](const char* label, const p::HostSpan& part)
                {
                    ImGui::Text("%-32s %4llu calls   %llu ns", label, part.calls, part.nanoseconds);
                };
                span("Poll", host.poll);
                span("  of which: decode + delivery", host.profileDelivery);
                span("Present retry", host.presentRetry);
                span("Frame slot check (nonblocking)", host.frameCheck);
                span("Event Wait (no queue target)", host.eventWait);
                ImGui::Text("Slot not ready %llu", host.frameNotReady);
            }
            const auto& d = s.diagnostics;
            ImGui::Text("Clock reads %llu   dropped scopes %llu   dropped counters %llu",
                        d.clockReads, d.droppedScopes, d.droppedCounters);
            ImGui::Text("Invalid times %llu   definitions %llu   nesting %s", d.invalidTimes,
                        d.invalidDefinitions, d.invalidNesting ? "invalid" : "ok");
        }

        void DrawWork(const p::Sample& s)
        {
            const auto& work = s.work;
            const bool requested = work.state != p::Availability::NotSelected;
            const bool measured = work.state == p::Availability::Available;
            const bool eligible = s.Eligible() && measured;
            const bool joint = eligible && s.sceneGraph.state == p::Availability::Available;
            const auto capacity = !requested       ? "n/a"
                                  : s.workCapacity ? std::to_string(*s.workCapacity)
                                                   : "auto";
            ImGui::Text("Work %s   |   capacity %s   |   %s   |   frustum culling %s",
                        detail::Name(work.state), capacity.c_str(),
                        !requested   ? "not requested"
                        : s.detailed ? "detailed"
                                     : "statistics",
                        !requested         ? "n/a"
                        : s.frustumCulling ? "on"
                                           : "off");
            if (measured || (work.state == p::Availability::FailedValidation && work.evidence))
            {
                ImGui::Text("Requested %u   effective %u   dropped %u   tested %u   passed %u",
                            work.requested, work.effective, work.dropped, work.tested, work.passed);
                ImGui::Text("Invalid %u   invalid inputs %u   numeric fallbacks %u   overflow %u",
                            work.invalid, work.invalidInputs, work.numericFallbacks, work.overflow);
                if (!measured)
                {
                    ImGui::TextUnformatted("Validation failed. Diagnostic values only.");
                }
            }
            else
            {
                ImGui::TextDisabled("Requested, effective and dropped counts unknown");
            }
            ImGui::Text(
                "Work statistics %s   scene time intersection %s   scene time / effective item %s",
                eligible ? "eligible" : "excluded", joint ? "yes" : "no",
                joint && work.effective
                    ? std::format("{:.3f} ns", s.sceneGraph.graph.nanoseconds / work.effective)
                          .c_str()
                    : "n/a");
            ImGui::SetItemTooltip("Whole scene GPU time including fixed costs, divided by the "
                                  "effective count of this submission. Requires a nonzero count.");
            if (work.collectedNs)
            {
                ImGui::Text("Collected at step %llu, %llu ns   failure evidence %s", work.collected,
                            work.collectedNs, work.evidence ? "yes" : "no");
            }
        }

        void DrawCounters(const ProfileView& view, ProfilerHistory& history)
        {
            const auto& s = *view.sample;
            if (!s.counterCount)
            {
                ImGui::TextDisabled("Counters: %s",
                                    s.sampling.counters ? "no usable records" : "not selected");
            }
            if (!history.Pins().empty())
            {
                ImGui::Text("Pinned %zu/%zu", history.Pins().size(), kMaxPins);
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear pins"))
                {
                    while (!history.Pins().empty())
                    {
                        history.ToggleCounter(history.Pins().back());
                    }
                }
            }
            struct Group
            {
                std::string_view source;
                const char* label;
            };
            constexpr Group kGroups[]{
                {"work", "RenderScene"},
                {"publication", "GPU Scene"},
                {"raster", "Geometry"},
                {"graph", "RenderGraph / Scene totals"},
                {"output", "RenderGraph / Output totals"},
                {"recorded commands", "Recorded commands"},
            };
            // Classify each record once; the end index holds unfamiliar producer sources.
            std::array<size_t, p::kMaxCounters> groups{};
            for (size_t i = 0; i < s.counterCount; ++i)
            {
                const auto id = s.counters[i].definition;
                if (id >= view.definitions.size())
                {
                    ImGui::TextDisabled("Unknown counter %u", id);
                    groups[i] = kAbsent;
                    continue;
                }
                const auto source = view.definitions[id].metadata.source;
                groups[i] = std::ranges::find(kGroups, source, &Group::source) - kGroups;
            }
            for (size_t g = 0; g <= std::size(kGroups); ++g)
            {
                bool shown = false;
                for (size_t i = 0; i < s.counterCount; ++i)
                {
                    if (groups[i] != g)
                    {
                        continue;
                    }
                    const auto& row = s.counters[i];
                    const auto id = row.definition;
                    const auto& meta = view.definitions[id].metadata;
                    if (!shown)
                    {
                        const char* label = g == std::size(kGroups) ? "Other" : kGroups[g].label;
                        if (!ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen))
                        {
                            break;
                        }
                        shown = true;
                    }
                    ImGui::PushID(static_cast<int>(i));
                    const bool pinned =
                        std::ranges::find(history.Pins(), id) != history.Pins().end();
                    const bool pinnable = OperationCounter(s, id) != nullptr;
                    ImGui::BeginDisabled(!pinned &&
                                         (!pinnable || history.Pins().size() >= kMaxPins));
                    if (ImGui::SmallButton(pinned ? "Unpin" : "Pin"))
                    {
                        history.ToggleCounter(id);
                    }
                    ImGui::EndDisabled();
                    if (!pinnable)
                    {
                        ImGui::SetItemTooltip("Only unique operation counters can be pinned");
                    }
                    ImGui::SameLine();
                    const auto scope = row.scope == p::kNoScope
                                           ? std::string(meta.domain)
                                           : std::format("scope {}", row.scope);
                    const auto text = std::format("{}   {} {}   |   {} v{}   {}", meta.key,
                                                  FormatCounter(&row.value), meta.unit, scope,
                                                  meta.version, meta.source);
                    ImGui::TextUnformatted(text.c_str());
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip(
                            "%s", std::format("{} / {}   v{}\n{}\nSource: {}   scope: {}\n{}",
                                              meta.producer, meta.key, meta.version, meta.meaning,
                                              meta.source, scope, meta.availability)
                                      .c_str());
                    }
                    ImGui::PopID();
                }
            }
        }
    }

    void ProfilerDetails::DrawQueue(const ProfileView& view, bool output, ProfilerAction& action)
    {
        const auto& s = *view.sample;
        const auto& graph = output ? view.output : view.scene;
        const auto& gpu = output ? s.outputGraph : s.sceneGraph;
        const char* role = output ? "Output" : s.scene ? "Scene" : "Independent";
        if (const auto index = Selected(graph.key))
        {
            const auto target = IdentifyPass(view, graph.key.role, *index);
            const auto match = target ? ResolvePass(view, *target) : PassMatch{};
            if (match.state != MatchState::Measured)
            {
                ImGui::Text("[%zu] %s   %s", *index, target ? target->name.c_str() : "Unknown",
                            DescribeMatch(match.state));
            }
        }
        if (!gpu.id.point || gpu.state != p::Availability::Available)
        {
            DescribeGraph(role, gpu);
            if (!gpu.id.point)
            {
                ImGui::TextUnformatted("No submission");
            }
            return;
        }
        if (ImGui::SmallButton(m_Timeline ? "List" : "Timeline"))
        {
            m_Timeline = !m_Timeline;
        }
        if (!m_Timeline)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton(m_ByDuration ? "Recorded order" : "Sort by time"))
            {
                m_ByDuration = !m_ByDuration;
                m_RevealTime = Selected(graph.key).has_value();
            }
        }
        ImGui::SameLine();
        const auto timing = AnalyzeQueue(gpu, m_ByDuration && !m_Timeline);
        if (!timing)
        {
            ImGui::TextDisabled(
                "Invalid queue clock, ambiguous wrap or inconsistent pass intervals");
            return;
        }
        ImGui::Text("%s %.3f us %llu ticks  uncovered %llu ticks", Name(gpu.actual),
                    gpu.graph.nanoseconds / 1000, timing->ticks, timing->uncovered);
        ImGui::SetItemTooltip(
            "Uncovered is the part outside measured pass bodies, including unselected work.");
        if (ImGui::TreeNode("Clock and submission"))
        {
            DescribeGraph(role, gpu);
            ImGui::Text("Graph [%llu, %llu)   domain %llu   %u valid bits", gpu.graph.begin,
                        gpu.graph.end, gpu.domain, gpu.validBits);
            if (gpu.stage == p::TimestampStage::EndOfPipe)
            {
                ImGui::Text("End of pipe   frequency %llu Hz", gpu.ticksPerSecond);
            }
            else
            {
                ImGui::Text("All commands   period %.17g ns/tick", gpu.nanosecondsPerTick);
            }
            ImGui::Text("Page %llu generation %llu   upper bound %llu ns", gpu.page, gpu.generation,
                        gpu.upperBoundNs);
            ImGui::TreePop();
        }
        if (!gpu.count)
        {
            ImGui::TextDisabled("Graph total only. No measured pass bodies.");
        }
        for (const auto& body : std::span(timing->bodies).first(gpu.count))
        {
            const auto& pass = gpu.passes[body.ordinal];
            const std::string_view name(pass.name.data(),
                                        std::find(pass.name.begin(), pass.name.end(), '\0') -
                                            pass.name.begin());
            const bool selected = Selected(graph.key) == pass.index;
            ImGui::PushID(static_cast<int>(pass.index));
            const auto label = std::format("[{}] {}   {:.3f} us   {} ticks", pass.index, name,
                                           pass.body.nanoseconds / 1000, body.ticks);
            const auto width = ImGui::GetContentRegionAvail().x;
            const auto pos = ImGui::GetCursorScreenPos();
            ImGui::Selectable("##body", selected, 0, {width, ImGui::GetTextLineHeight()});
            if (selected && m_RevealTime)
            {
                ImGui::SetScrollHereY(0.25f);
                m_RevealTime = false;
            }
            // A new Live operation can occupy the same row before mouse-up.
            if (ImGui::IsItemActivated())
            {
                m_Selected[output] = Selection{graph.key, pass.index};
                m_RevealGraph = true;
                if (view.mode == ProfileMode::Live)
                {
                    action = {ProfilerAction::Kind::Hold, view.handle};
                }
            }
            ImGui::SetItemTooltip(
                "%s",
                std::format("{}   occurrence {}   kind {}\nBody [{}, {})   {} ticks   {:.6f} ns",
                            name, pass.occurrence, pass.kind, pass.body.begin, pass.body.end,
                            body.ticks, pass.body.nanoseconds)
                    .c_str());
            const float textWidth = m_Timeline ? width * 0.46f : width;
            auto* draw = ImGui::GetWindowDrawList();
            draw->PushClipRect(pos, {pos.x + textWidth, pos.y + ImGui::GetTextLineHeight()}, true);
            draw->AddText(pos, selected ? kSelected : IM_COL32_WHITE, label.c_str());
            draw->PopClipRect();
            if (m_Timeline)
            {
                ImGui::SameLine(0, 0);
                ImGui::SetCursorScreenPos({pos.x + textWidth, pos.y});
                Bar(body.offset, body.ticks, timing->ticks, selected ? kSelected : kBody);
            }
            if (selected)
            {
                ImGui::Text("Body [%llu, %llu)  #%zu  kind %u", pass.body.begin, pass.body.end,
                            pass.occurrence, pass.kind);
                if (graph.recorded)
                {
                    const auto commands = std::ranges::count(graph.recorded->commands, pass.index,
                                                             &rendergraph::RecordedCommand::pass);
                    ImGui::Text("Pass commands %zu   whole graph commands %zu",
                                static_cast<size_t>(commands), graph.recorded->commands.size());
                }
                else
                {
                    ImGui::TextDisabled("Pass commands unavailable. Counters show graph totals.");
                }
            }
            ImGui::PopID();
        }
    }

    void ProfilerDetails::Draw(const ProfileView& view, ProfilerHistory& history,
                               ProfilerAction& action, const GraphRequest& request, bool recording,
                               std::string_view pacing)
    {
        if (!view.sample)
        {
            return;
        }
        const auto& s = *view.sample;
        if (m_Navigate && *m_Navigate != view.scene.key && *m_Navigate != view.output.key)
        {
            m_Navigate.reset();
        }
        for (auto& selected : m_Selected)
        {
            if (selected && selected->graph != view.scene.key && selected->graph != view.output.key)
            {
                selected.reset();
            }
        }
        ImGui::Separator();
        const auto label = Identity(s);
        ImGui::TextColored({0.96f, 0.81f, 0.55f, 1}, "%s", label.c_str());
        ImGui::SetItemTooltip("%s", label.c_str());
        if (ImGui::BeginTabBar("Execution"))
        {
            const auto tab =
                [&](const char* title, auto draw, const ProfileGraphView* graph = nullptr)
            {
                const bool navigate = graph && m_Navigate == graph->key;
                if (ImGui::BeginTabItem(title, nullptr,
                                        navigate ? ImGuiTabItemFlags_SetSelected : 0))
                {
                    if (navigate)
                    {
                        m_Navigate.reset();
                    }
                    const auto available = ImGui::GetContentRegionAvail();
                    constexpr float kMinimumPaneWidth = 375;
                    const bool split = graph && available.x >= 2 * kMinimumPaneWidth;
                    if (graph && !split &&
                        ImGui::SmallButton(m_NarrowGraph ? "GPU times" : "Inspect graph"))
                    {
                        m_NarrowGraph = !m_NarrowGraph;
                    }
                    if (!graph || split || !m_NarrowGraph)
                    {
                        const float width =
                            split ? std::floor((available.x - ImGui::GetStyle().ItemSpacing.x) / 2)
                                  : 0;
                        if (ImGui::BeginChild("Rows", {width, 0}, 0,
                                              ImGuiWindowFlags_HorizontalScrollbar))
                        {
                            draw();
                        }
                        ImGui::EndChild();
                    }
                    if (graph && (split || m_NarrowGraph))
                    {
                        if (split)
                        {
                            ImGui::SameLine();
                        }
                        if (ImGui::BeginChild("Graph", {0, 0}, 0,
                                              ImGuiWindowFlags_HorizontalScrollbar))
                        {
                            DrawGraph(view, graph == &view.output, history, action, request,
                                      recording);
                        }
                        ImGui::EndChild();
                    }
                    ImGui::EndTabItem();
                }
            };
            tab("CPU", [&] { DrawCpu(view); });
            if (s.scene || s.sceneGraph.id.graph || s.sceneGraph.id.point)
            {
                tab(
                    s.scene ? "Scene GPU" : "Independent GPU",
                    [&] { DrawQueue(view, false, action); }, &view.scene);
            }
            if (s.outputGraph.id.graph || s.outputGraph.id.point)
            {
                tab("Output GPU", [&] { DrawQueue(view, true, action); }, &view.output);
            }
            tab("Counters", [&] { DrawCounters(view, history); });
            if (s.scene || s.workCapacity || s.work.state != p::Availability::NotSelected)
            {
                tab("Work", [&] { DrawWork(s); });
            }
            tab("Observation", [&] { DrawObservation(s, pacing); });
            tab("Identity", [&] { DrawIdentity(*view.sample, view.cutoff); });
            ImGui::EndTabBar();
        }
    }
}
