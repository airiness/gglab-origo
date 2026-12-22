#include <origo/devtools/ProfilerPanel.h>

#include "ProfilerDetails.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace origo::devtools
{
    namespace
    {
        namespace p = profiling;
        using namespace detail;
        using Kind = ProfilerAction::Kind;
        constexpr const char* kNames[] = {"Host Interval", "CPU",       "Event Wait", "Scene GPU",
                                          "Output GPU",    "Requested", "Effective",  "Dropped"};
        constexpr ImU32 kColors[] = {IM_COL32(181, 200, 222, 255), IM_COL32(100, 194, 255, 255),
                                     IM_COL32(255, 191, 98, 255),  IM_COL32(97, 230, 184, 255),
                                     IM_COL32(171, 153, 255, 255), IM_COL32(161, 203, 230, 255),
                                     IM_COL32(120, 219, 178, 255), IM_COL32(248, 147, 123, 255)};
        constexpr float kMargin = 12, kSummaryWidth = 294, kSplitter = 6;
        constexpr float kSummaryContentWidth = kSummaryWidth - 16;
        constexpr float kPinnedLabelExtra = 98;
        constexpr float kCoverageHeight = 9;
        constexpr ImU32 kMuted = IM_COL32(158, 174, 194, 255);
        constexpr ImU32 kAlert = IM_COL32(252, 176, 109, 255);
        constexpr ImU32 kActive = IM_COL32(104, 216, 177, 255);

        std::string TrackName(const ProfileInspection& reader, const ProfilerHistory& history,
                              size_t t)
        {
            if (t < kTrackCount)
            {
                if (t == Scene && reader.Selected().scene.key.role == GraphRole::Independent)
                {
                    return "Graph GPU";
                }
                return kNames[t];
            }
            if (t == history.PassTrack())
            {
                const auto& target = *history.Target();
                return std::format("{} {} [{}]",
                                   target.role == GraphRole::Output  ? "Out"
                                   : target.role == GraphRole::Scene ? "Scene"
                                                                     : "GPU",
                                   target.name, target.occurrence);
            }
            const auto definitions = reader.Records().Definitions();
            const auto id = history.Pins()[t - kTrackCount];
            return id < definitions.size() ? std::string(definitions[id].metadata.key)
                                           : "Unknown counter";
        }

        ImU32 Color(size_t t)
        {
            return t < kTrackCount ? kColors[t] : IM_COL32(246, 205, 119, 255);
        }

        std::string Value(const ProfileInspection& reader, const ProfilerHistory& history,
                          const ProfilePoint& point, size_t t)
        {
            if (t == history.PassTrack())
            {
                return point.match.state == MatchState::Measured
                           ? std::format("{:.3f} us", point.match.nanoseconds / 1000)
                           : DescribeMatch(point.match.state);
            }
            if (t >= kTrackCount)
            {
                const auto definition = history.Pins()[t - kTrackCount];
                if (definition >= reader.Records().Definitions().size())
                {
                    return "n/a";
                }
                const auto* row = reader.Records().Find(point.handle);
                return std::format(
                    "{} {}", FormatCounter(row ? OperationCounter(*row, definition) : nullptr),
                    reader.Records().Definitions()[definition].metadata.unit);
            }
            if (point.states[t] != p::Availability::Available)
            {
                return Name(point.states[t]);
            }
            return t < Requested ? std::format("{:.3f} ms", point.values[t])
                                 : std::format("{:.0f}", point.values[t]);
        }

        void Describe(const ProfileInspection& reader, const ProfilerHistory& history,
                      const ProfilePoint& point, size_t peak = kAbsent)
        {
            const auto view = reader.Preview(point.handle);
            if (!view.sample)
            {
                return;
            }
            const auto& sample = *view.sample;
            ImGui::BeginTooltip();
            if (peak != kAbsent)
            {
                ImGui::TextDisabled("Right-click to hold peak #%llu",
                                    history.At(peak).handle.key.operation);
            }
            ImGui::Text("Operation #%llu   step %llu   config %llu", sample.key.operation,
                        sample.step, sample.configuration);
            if (sample.workload.front())
            {
                ImGui::Text("Case %.*s", static_cast<int>(sample.workload.size()),
                            sample.workload.data());
            }
            ImGui::Text("%s submit %llu   Output submit %llu", sample.scene ? "Scene" : "Graph",
                        sample.sceneGraph.id.submission, sample.outputGraph.id.submission);
            ImGui::Separator();
            for (size_t t = 0; t < history.Tracks(); ++t)
            {
                ImGui::Text("%-14s %s", TrackName(reader, history, t).c_str(),
                            Value(reader, history, point, t).c_str());
                if (t == Scene || t == Output || t == Requested)
                {
                    const auto& gpu = t == Scene ? sample.sceneGraph : sample.outputGraph;
                    const auto at = t == Requested ? sample.work.collected : gpu.collected;
                    const auto ns = t == Requested ? sample.work.collectedNs : gpu.collectedNs;
                    if (at >= sample.step && ns)
                    {
                        ImGui::SameLine();
                        ImGui::TextDisabled("collected +%llu ops @ %llu ns", at - sample.step, ns);
                    }
                }
            }
            ImGui::EndTooltip();
        }

        ImU32 CoverageColor(uint32_t coverage)
        {
            using enum p::Availability;
            const auto flag = [](p::Availability state)
            { return 1u << static_cast<unsigned>(state); };
            if (coverage & ~(flag(Available) | flag(Pending) | flag(NotSelected)))
            {
                return kAlert;
            }
            if (coverage & flag(Pending))
            {
                return IM_COL32(119, 187, 255, 255);
            }
            return coverage & flag(NotSelected) ? kMuted : kActive;
        }
    }

    struct ProfilerPanel::State
    {
        ProfilerDisplay display = ProfilerDisplay::Hidden;
        ImVec2 origin{}, size{};
        float fraction = 0.45f, bottom = 0;
        SelectionResult result;
        ProfilerHistory history;
        ProfilerDetails details;
        bool focusDetails = false;
        std::vector<ProfileBucket> pixels;
        bool time = false, focused = false, panning = false, resizing = false;
        size_t enlarged = kAbsent;
        size_t scrubTrack = kAbsent;
        size_t requestedTrack = kAbsent;
        p::Handle requestedHandle{};
        std::optional<p::Handle> scrub, pressedRow;
        double span = 0, left = 0;
        bool follow = true;
        bool revealHistory = false;
        uint64_t run = 0, generation = 0;

        void ResetView()
        {
            span = 0;
            follow = true;
            scrub.reset();
            panning = false;
        }

        void LocateTrack(const ProfileView& view)
        {
            // Hold is applied by the host after Draw. Resolve against the accepted
            // selection on the next frame, while the old details are no longer in use.
            const auto track = requestedTrack;
            requestedTrack = kAbsent;
            if (!view.sample || view.handle != requestedHandle || track == kAbsent)
            {
                return;
            }
            if (track != Scene && track != Output && track != history.PassTrack())
            {
                return;
            }
            const bool tracked = history.Target() && track == history.PassTrack();
            const bool output =
                tracked ? history.Target()->role == GraphRole::Output : track == Output;
            const auto& graph = output ? view.output : view.scene;
            if (graph.key.submission.graph)
            {
                const auto pass = tracked ? ResolvePass(view, *history.Target()).index : kAbsent;
                details.Locate(graph.key, pass == kAbsent ? std::nullopt : std::optional{pass});
            }
        }

        void Summary(const ProfileInspection& reader, ProfilerAction& action, float width,
                     float height)
        {
            const auto& current = history.At(history.End() - 1);
            auto* draw = ImGui::GetWindowDrawList();
            const auto start = ImGui::GetCursorScreenPos();
            const auto count =
                display == ProfilerDisplay::Expanded ? history.Tracks() : kTrackCount;
            for (size_t t = 0; t < count; ++t)
            {
                const auto index = history.Summary().tracks[t].latest;
                const auto& row = index == kAbsent ? current : history.At(index);
                const auto age = current.step - row.step;
                const auto state = current.states[t];
                const bool old = index != kAbsent && state != p::Availability::Available;
                const auto y = start.y + static_cast<float>(t) * height;
                ImGui::SetCursorScreenPos({start.x, y});
                ImGui::PushID(static_cast<int>(t));
                const bool clicked = ImGui::InvisibleButton("summary", {width, height});
                const auto peak = history.Summary().tracks[t].high;
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && peak != kAbsent)
                {
                    const auto& high = history.At(peak);
                    display = ProfilerDisplay::Expanded;
                    action = {Kind::Hold, high.handle};
                    requestedHandle = high.handle;
                    requestedTrack = t;
                    ResetView();
                }
                if (ImGui::IsItemActivated())
                {
                    pressedRow = row.handle;
                }
                if (clicked && pressedRow)
                {
                    display = ProfilerDisplay::Expanded;
                    action = {Kind::Hold, *pressedRow};
                    requestedHandle = *pressedRow;
                    requestedTrack = t;
                    ResetView();
                }
                if (ImGui::IsItemHovered())
                {
                    draw->AddRectFilled({start.x, y}, {start.x + width, y + height},
                                        IM_COL32(60, 76, 91, 180));
                    action.preview = row.handle;
                    Describe(reader, history, row, peak);
                }
                ImGui::PopID();
                const float baseline = y + (height - ImGui::GetFontSize()) * 0.5f;
                const auto value = Value(reader, history, row, t);
                const auto source = std::format("#{}  {}", row.handle.key.operation, age);
                const float valueX = start.x + 102 + std::max(0.0f, width - kSummaryContentWidth);
                draw->PushClipRect({start.x, y}, {valueX - 4, y + height}, true);
                draw->AddText({start.x + 2, baseline}, Color(t),
                              TrackName(reader, history, t).c_str());
                draw->PopClipRect();
                const float sourceX = start.x + width - ImGui::CalcTextSize(source.c_str()).x - 3;
                draw->PushClipRect({start.x, y}, {std::max(start.x, sourceX - 3), y + height},
                                   true);
                draw->AddText({valueX, baseline}, IM_COL32_WHITE, value.c_str());
                draw->PopClipRect();
                draw->AddText(
                    {start.x + width - ImGui::CalcTextSize(source.c_str()).x - 3, baseline},
                    old ? kAlert : kMuted, source.c_str());
            }
            ImGui::SetCursorScreenPos({start.x, start.y + static_cast<float>(count) * height + 2});
        }

        void Toolbar(const ProfileView& selection, ProfilerAction& action,
                     const std::function<void()>& recording)
        {
            const bool expanded = display == ProfilerDisplay::Expanded;
            const auto mode = selection.mode;
            const auto label = mode == ProfileMode::Freeze ? "Freeze"
                               : mode == ProfileMode::Hold ? "Hold"
                                                           : "Live";
            if (expanded)
            {
                if (ImGui::Button("Live"))
                {
                    action.kind = Kind::Live;
                    ResetView();
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(!selection.sample);
                if (ImGui::Button("Hold"))
                {
                    action = {mode == ProfileMode::Freeze ? Kind::ResumeHold : Kind::Hold,
                              selection.handle};
                }
                ImGui::SameLine();
                if (ImGui::Button("Freeze"))
                {
                    action.kind = Kind::Freeze;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
            }
            else
            {
                ImGui::TextUnformatted("Profiler");
                ImGui::SameLine();
            }
            ImGui::TextColored(
                ImGui::ColorConvertU32ToFloat4(mode == ProfileMode::Live ? kActive : kAlert),
                "%s #%llu", label, selection.handle.key.operation);
            if (expanded)
            {
                if (ImGui::GetContentRegionAvail().x > 365)
                {
                    ImGui::SameLine();
                }
                ImGui::BeginDisabled(!history.HasHostTime());
                if (ImGui::Button(time ? "Host Time" : "Submission"))
                {
                    time = !time;
                    ResetView();
                }
                ImGui::SetItemTooltip("Switch between operation order and host start time");
                ImGui::EndDisabled();
            }
            if (ImGui::GetContentRegionAvail().x > (expanded ? 475 : 238))
            {
                ImGui::SameLine();
            }
            if (ImGui::Button(expanded ? "Compact" : "Expand"))
            {
                display = expanded ? ProfilerDisplay::Compact : ProfilerDisplay::Expanded;
            }
            ImGui::SameLine();
            if (ImGui::Button("Hide"))
            {
                display = ProfilerDisplay::Hidden;
            }
            if (recording)
            {
                if (expanded && ImGui::GetContentRegionAvail().x > 720)
                {
                    ImGui::SameLine();
                }
                recording();
            }
            if (!result.Accepted())
            {
                const auto reason = result.refusal == p::Refusal::Invalid    ? "expired selection"
                                    : result.refusal == p::Refusal::Busy     ? "budget in use"
                                    : result.refusal == p::Refusal::TooLarge ? "over budget"
                                                                             : "allocation failed";
                ImGui::TextWrapped("Selection refused (%s). Need %zu, available %zu.", reason,
                                   result.required, result.available);
            }
            else if (mode == ProfileMode::Freeze && result.required)
            {
                ImGui::TextDisabled("Snapshot %zu bytes of %zu available at capture",
                                    result.required, result.available);
            }
        }

        void Timeline(const ProfileInspection& reader, const ProfileView& selection,
                      ProfilerAction& action, ImVec2 extent)
        {
            const auto pos = ImGui::GetCursorScreenPos();
            const auto& io = ImGui::GetIO();
            auto* draw = ImGui::GetWindowDrawList();
            ImGui::InvisibleButton("History", extent,
                                   ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonMiddle);
            const bool hover = ImGui::IsItemHovered();
            if (hover)
            {
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            }
            const bool press = hover && ImGui::IsMouseClicked(0);
            if (press)
            {
                scrubTrack = kAbsent;
            }
            if (ImGui::IsMouseClicked(0))
            {
                focused = hover;
            }
            const float x = std::clamp(io.MousePos.x - pos.x, 0.0f, extent.x - 1);
            const double anchor = x / extent.x;
            time &= history.HasHostTime();
            const double lastCoord = history.Coordinate(history.End() - 1, time);
            const double pad =
                time ? std::max(1.0, std::abs(lastCoord) * std::numeric_limits<double>::epsilon())
                     : 0.5;
            const double first = history.Coordinate(history.First(), time) - pad;
            const double end = lastCoord + pad;
            const double full = end - first;
            if (!span || span > full)
            {
                left = first;
            }
            double width = span ? std::min(span, full) : full;
            if (follow)
            {
                left = end - width;
            }
            if (hover && io.MouseWheel != 0)
            {
                const auto minimum = std::min(full, time ? 1000.0 : 1.0);
                const double zoom = std::clamp(width * std::pow(0.7, io.MouseWheel), minimum, full);
                left += (width - zoom) * anchor;
                follow = zoom == full;
                span = follow ? 0 : zoom;
                width = zoom;
            }
            if (hover && ImGui::IsMouseClicked(2))
            {
                panning = true;
                span = width;
                follow = false;
            }
            if (panning)
            {
                left -= io.MouseDelta.x * width / extent.x;
                panning = ImGui::IsMouseDown(2);
            }
            const auto selected = history.Find(selection.handle);
            if (revealHistory)
            {
                if (selected != kAbsent)
                {
                    const double at = history.Coordinate(selected, time);
                    if (at < left || at >= left + width)
                    {
                        follow = false;
                        left = at - width / 2;
                    }
                }
                revealHistory = false;
            }
            if (focused && ImGui::IsWindowFocused() && !io.WantTextInput &&
                !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
            {
                const bool prev = ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
                const bool next = ImGui::IsKeyPressed(ImGuiKey_RightArrow);
                if (prev || next)
                {
                    auto index = selected == kAbsent ? history.First() : selected;
                    if (prev && index > history.First())
                    {
                        --index;
                    }
                    else if (next && index + 1 < history.End())
                    {
                        ++index;
                    }
                    action = {Kind::Hold, history.At(index).handle};
                    const double at = history.Coordinate(index, time);
                    if (at < left || at >= left + width)
                    {
                        follow = false;
                        left = at - width / 2;
                    }
                }
            }
            left = std::clamp(left, first, std::max(first, end - width));
            pixels.resize(static_cast<size_t>(extent.x));
            history.Plot(time, left, left + width, pixels);
            const auto& hit = pixels[static_cast<size_t>(x)];
            size_t cursor = history.Nearest(left + anchor * width, time);
            const auto& all = history.Summary();
            const float unit =
                (extent.y - kCoverageHeight) /
                (static_cast<float>(history.Tracks()) + (enlarged == kAbsent ? 0.0f : 2.0f));
            float top = pos.y;
            const auto expandedTrack = enlarged;
            draw->PushClipRect(pos, {pos.x + extent.x, pos.y + extent.y}, true);
            for (size_t t = 0; t < history.Tracks(); ++t)
            {
                const float height = t == expandedTrack ? unit * 3 : unit;
                const float floor = top + height - 4;
                const float range = height - 8;
                const auto peak = all.tracks[t].high;
                const double minimum =
                    peak == kAbsent ? 0.0 : std::min(0.0, history.At(all.tracks[t].low).values[t]);
                const double scale =
                    peak == kAbsent
                        ? 1.0
                        : std::max(0.000001, std::max(0.0, history.At(peak).values[t]) - minimum);
                const auto y = [&](size_t index)
                {
                    return floor - range * static_cast<float>(
                                               (history.At(index).values[t] - minimum) / scale);
                };
                draw->AddRectFilled({pos.x, top}, {pos.x + extent.x, top + height - 1},
                                    t % 2 ? IM_COL32(25, 33, 44, 255) : IM_COL32(29, 39, 51, 255));
                if (io.MousePos.y >= top && io.MousePos.y < top + height)
                {
                    if (press)
                    {
                        scrubTrack = t;
                    }
                    if (const auto point =
                            history.Hit(hit, t, minimum + scale * (floor - io.MousePos.y) / range);
                        point != kAbsent)
                    {
                        cursor = point;
                    }
                    if (press && ImGui::IsMouseDoubleClicked(0))
                    {
                        enlarged = enlarged == t ? kAbsent : t;
                        scrub.reset();
                    }
                }
                std::optional<ImVec2> last;
                for (size_t i = 0; i < pixels.size(); ++i)
                {
                    const auto& pixel = pixels[i];
                    if (!pixel.coverage)
                    {
                        continue;
                    }
                    const auto& bounds = pixel.tracks[t];
                    if (bounds.gap)
                    {
                        last.reset();
                    }
                    if (bounds.high == kAbsent)
                    {
                        continue;
                    }
                    const auto px = pos.x + static_cast<float>(i) + 0.5f;
                    const ImVec2 low{px, y(bounds.low)}, high{px, y(bounds.high)};
                    if (last)
                    {
                        draw->AddLine(*last, low, Color(t));
                    }
                    if (!bounds.gap)
                    {
                        draw->AddLine(low, high, Color(t));
                    }
                    // A step break suppresses the incoming edge only. Resume from a
                    // valid tail even when this pixel also contains a missing point.
                    if (pixel.EndsWithValue(t))
                    {
                        last = ImVec2{px, y(bounds.latest)};
                    }
                    draw->AddRectFilled({px - 1, low.y - 1}, {px + 1, low.y + 1}, Color(t));
                    if (bounds.low != bounds.high)
                    {
                        draw->AddRectFilled({px - 1, high.y - 1}, {px + 1, high.y + 1}, Color(t));
                    }
                }
                if (enlarged != kAbsent)
                {
                    draw->AddText({pos.x + 3, top}, Color(t),
                                  TrackName(reader, history, t).c_str());
                }
                top += height;
            }
            for (size_t i = 0; i < pixels.size(); ++i)
            {
                const auto& pixel = pixels[i];
                if (pixel.coverage)
                {
                    const float px = pos.x + static_cast<float>(i);
                    draw->AddRectFilled({px, top}, {px + 1, top + 3},
                                        CoverageColor(pixel.coverage));
                    if (pixel.sceneSubmitted)
                    {
                        draw->AddRectFilled({px, top + 4}, {px + 1, top + 6}, kColors[Scene]);
                    }
                    if (pixel.outputSubmitted)
                    {
                        draw->AddRectFilled({px, top + 7}, {px + 1, top + kCoverageHeight},
                                            kColors[Output]);
                    }
                }
            }
            const auto marker = [&](size_t index, ImU32 color)
            {
                if (index != kAbsent)
                {
                    const auto px =
                        pos.x + extent.x * static_cast<float>(
                                               (history.Coordinate(index, time) - left) / width);
                    draw->AddLine({px, pos.y}, {px, pos.y + extent.y}, color);
                }
            };
            marker(selected, kAlert);
            if ((press && !ImGui::IsMouseDoubleClicked(0)) ||
                (scrub && ImGui::IsMousePosValid() && ImGui::IsMouseDragging(0)))
            {
                scrub = history.At(cursor).handle;
            }
            if ((hover || scrub) && !panning)
            {
                cursor = scrub ? history.Find(*scrub) : cursor;
                if (cursor != kAbsent)
                {
                    marker(cursor, IM_COL32_WHITE);
                    action.preview = history.At(cursor).handle;
                    Describe(reader, history, history.At(cursor));
                }
            }
            draw->PopClipRect();
            if (scrub && ImGui::IsMouseReleased(0))
            {
                action = {Kind::Hold, *scrub};
                requestedHandle = *scrub;
                requestedTrack = scrubTrack;
                scrub.reset();
            }
        }
    };

    ProfilerPanel::ProfilerPanel() : m_State(std::make_unique<State>())
    {
    }
    ProfilerPanel::~ProfilerPanel() = default;

    void ProfilerPanel::Show(ProfilerDisplay display)
    {
        CancelInput();
        m_State->display = display;
        m_State->size = {};
        m_State->bottom = 0;
    }

    ProfilerDisplay ProfilerPanel::Display() const
    {
        return m_State->display;
    }
    float ProfilerPanel::ExpandedHeight() const
    {
        // Leave enough space for the second toolbar row and the coverage strip.
        const auto screen = ImGui::GetIO().DisplaySize;
        const float minimum = screen.x < 750 ? 266.0f : 242.0f;
        return std::floor(
            std::max(std::min(minimum, screen.y * 0.75f), screen.y * m_State->fraction));
    }

    float ProfilerPanel::BottomHeight() const
    {
        return m_State->bottom;
    }

    std::optional<size_t> ProfilerPanel::SelectedPass(ProfileGraphKey graph) const
    {
        return m_State->details.Selected(graph);
    }

    float ProfilerPanel::CompactWidth() const
    {
        return m_State->display == ProfilerDisplay::Compact ? kSummaryWidth + kMargin : 0.0f;
    }

    std::string_view ProfilerPanel::TrackedPass() const
    {
        const auto& target = m_State->history.Target();
        return target ? std::string_view(target->name) : std::string_view{};
    }

    bool ProfilerPanel::Contains(float x, float y) const
    {
        const auto& s = *m_State;
        return s.display != ProfilerDisplay::Hidden && x >= s.origin.x && y >= s.origin.y &&
               x < s.origin.x + s.size.x && y < s.origin.y + s.size.y;
    }

    void ProfilerPanel::CancelInput()
    {
        m_State->focused = m_State->panning = m_State->resizing = false;
        m_State->scrub.reset();
        m_State->pressedRow.reset();
    }

    SelectionResult ProfilerAction::ApplySelection(ProfileInspection& inspection,
                                                   bool recording) const
    {
        switch (kind)
        {
        case Kind::Live:
            inspection.Live();
            break;
        case Kind::Hold:
            return inspection.Hold(handle);
        case Kind::ResumeHold:
            return inspection.ResumeHold();
        case Kind::Freeze:
            return inspection.Freeze();
        case Kind::RecordGraph:
            if (recording)
            {
                if (inspection.Selected().mode == ProfileMode::Live)
                {
                    const auto result = inspection.Hold(handle);
                    if (!result.Accepted())
                    {
                        return result;
                    }
                }
                inspection.RequestGraph(role);
            }
            break;
        case Kind::CancelGraph:
            inspection.CancelGraph();
            break;
        case Kind::TimePass:
        case Kind::None:
            break;
        }
        return {};
    }

    void ProfilerPanel::Report(SelectionResult result)
    {
        m_State->result = result;
    }

    ProfilerAction ProfilerPanel::Draw(const ProfileInspection* reader,
                                       const std::function<void()>& drawRecording, bool recording,
                                       const std::function<void()>& drawMeasurement,
                                       std::string_view pacing)
    {
        auto& s = *m_State;
        ProfilerAction action;
        s.bottom = 0;
        if (s.display == ProfilerDisplay::Hidden)
        {
            return action;
        }
        ProfileView selected;
        if (reader)
        {
            selected = reader->Selected();
            const auto head = reader->Records().Head();
            if (head.run != s.run || head.generation != s.generation)
            {
                s.run = head.run;
                s.generation = head.generation;
                s.ResetView();
                s.enlarged = kAbsent;
                s.details = {};
                s.result = {};
                CancelInput();
            }
            s.history.Refresh(*reader);
            s.LocateTrack(selected);
        }
        const auto screen = ImGui::GetIO().DisplaySize;
        const bool expanded = s.display == ProfilerDisplay::Expanded;
        if (expanded)
        {
            // A pointer leave can clear the coordinates while the window still owns a drag.
            if (s.resizing && ImGui::IsMousePosValid() &&
                (ImGui::IsMouseDown(0) || ImGui::IsMouseReleased(0)))
            {
                s.fraction = std::clamp(1 - ImGui::GetIO().MousePos.y / std::max(1.0f, screen.y),
                                        0.28f, 0.82f);
            }
            s.bottom = ExpandedHeight();
            s.origin = {0, screen.y - s.bottom};
            s.size = {screen.x, s.bottom};
        }
        else
        {
            const float width = std::max(1.0f, std::min(kSummaryWidth, screen.x - 2 * kMargin));
            s.origin = {screen.x - width - kMargin, kMargin};
            s.size = {width,
                      std::max(1.0f, std::min(screen.y - 2 * kMargin,
                                              reader && !s.history.Empty() ? 280.0f : 114.0f))};
        }
        ImGui::SetNextWindowPos(s.origin);
        ImGui::SetNextWindowSize(s.size);
        if (ImGui::Begin("Profiler", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNavInputs))
        {
            s.origin = ImGui::GetWindowPos();
            s.size = ImGui::GetWindowSize();
            if (expanded)
            {
                ImGui::SetCursorPos({0, 0});
                ImGui::InvisibleButton("Resize", {s.size.x, kSplitter});
                s.resizing = ImGui::IsItemActive();
                const bool hot = ImGui::IsItemHovered() || s.resizing;
                if (hot)
                {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                }
                ImGui::GetWindowDrawList()->AddRectFilled(
                    s.origin, {s.origin.x + s.size.x, s.origin.y + kSplitter},
                    hot ? kActive : IM_COL32(63, 80, 99, 255));
                ImGui::SetCursorPos({8, kSplitter + 4});
            }
            s.Toolbar(selected, action, drawRecording);
            if (expanded && drawMeasurement)
            {
                ImGui::Separator();
                drawMeasurement();
            }
            else if (!reader || s.history.Empty())
            {
                ImGui::TextDisabled("No history. Use Recording to start.");
            }
            else
            {
                const auto& first = s.history.At(s.history.First());
                const auto& last = s.history.At(s.history.End() - 1);
                const auto seconds =
                    s.history.HasHostTime()
                        ? static_cast<double>(*last.startNs - *first.startNs) * 1e-9
                        : 0;
                ImGui::Separator();
                if (expanded)
                {
                    if (ImGui::SmallButton(s.focusDetails ? "Show history" : "Focus details"))
                    {
                        s.focusDetails = !s.focusDetails;
                        CancelInput();
                    }
                    ImGui::SameLine();
                    ImGui::Text("Live #%llu   #%llu - #%llu   %.2f s   %zu ops   %llu evicted   "
                                "%llu missing",
                                last.handle.key.operation, first.handle.key.operation,
                                last.handle.key.operation, seconds,
                                s.history.End() - s.history.First(), reader->Records().Evicted(),
                                reader->Records().Missing());
                    ImGui::SetItemTooltip(
                        "Hover to preview, drag to hold, arrows to step. Wheel zooms, middle drag "
                        "pans. Double-click a track to resize it.\nCoverage: green ready, grey not "
                        "selected, blue pending, amber unavailable. Primary and output marks "
                        "below.");
                }
                else
                {
                    ImGui::TextDisabled("Latest #%llu   source / age (ops)",
                                        last.handle.key.operation);
                }
                const auto tracks = s.history.Tracks();
                const bool narrow = ImGui::GetContentRegionAvail().x < 500 || s.bottom < 310;
                if (!expanded || !s.focusDetails)
                {
                    const auto start = ImGui::GetCursorScreenPos();
                    const auto avail = ImGui::GetContentRegionAvail();
                    const bool side = expanded && avail.x >= 500;
                    const auto extra = tracks == kTrackCount ? 0.0f : kPinnedLabelExtra;
                    const float width = side ? kSummaryContentWidth + extra : avail.x;
                    const float row = side ? std::clamp((avail.y - (narrow ? 34 : 165)) /
                                                            static_cast<float>(tracks),
                                                        14.0f, 22.0f)
                                           : 20.0f;
                    s.Summary(*reader, action, width, row);
                    if (expanded)
                    {
                        if (side)
                        {
                            ImGui::SetCursorScreenPos({start.x + width + 10, start.y});
                        }
                        s.Timeline(*reader, selected, action,
                                   {std::max(1.0f, side ? avail.x - width - 10 : avail.x),
                                    row * static_cast<float>(tracks) + kCoverageHeight});
                    }
                    if (selected.scene.key.role == GraphRole::Independent && selected.sample)
                    {
                        ImGui::Text(
                            "%.*s  #%llu", static_cast<int>(selected.sample->workload.size()),
                            selected.sample->workload.data(), selected.handle.key.operation);
                        ImGui::TextDisabled("Graph %s  Output %s",
                                            Name(selected.sample->sceneGraph.state),
                                            Name(selected.sample->outputGraph.state));
                    }
                    else
                    {
                        const auto state = last.states[Requested];
                        ImGui::TextColored(
                            ImGui::ColorConvertU32ToFloat4(
                                state == p::Availability::BudgetFull ? kAlert : kMuted),
                            "Work #%llu: %s", last.handle.key.operation, Name(state));
                        if (expanded && side)
                        {
                            ImGui::SameLine();
                            ImGui::TextDisabled(" | Scene: %s   Output: %s   | Live View",
                                                Name(last.states[Scene]),
                                                Name(last.states[Output]));
                        }
                        else if (last.states[Scene] != p::Availability::Available ||
                                 last.states[Output] != p::Availability::Available)
                        {
                            ImGui::TextDisabled("Scene %s  Output %s", Name(last.states[Scene]),
                                                Name(last.states[Output]));
                        }
                    }
                }
                if (expanded && (!narrow || s.focusDetails))
                {
                    s.details.Draw(selected, s.history, action, reader->Request(), recording,
                                   pacing);
                    s.revealHistory |= action.revealHistory;
                    if (s.history.Tracks() != tracks)
                    {
                        s.enlarged = kAbsent;
                    }
                }
            }
        }
        ImGui::End();
        if (ImGui::IsMouseReleased(0))
        {
            s.pressedRow.reset();
        }
        if (s.display == ProfilerDisplay::Hidden ||
            (expanded && s.display != ProfilerDisplay::Expanded))
        {
            CancelInput();
        }
        return action;
    }
}
