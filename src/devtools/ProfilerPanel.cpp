#include <origo/devtools/ProfilerPanel.h>

#include "ProfilerHistory.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace origo::devtools
{
    namespace
    {
        namespace p = profiling;
        using namespace detail;
        using Kind = ProfilerAction::Kind;
        constexpr const char* kNames[] = {"Host interval", "CPU",       "Wait",      "Scene GPU",
                                          "Output GPU",    "Requested", "Effective", "Dropped"};
        constexpr ImU32 kColors[] = {IM_COL32(181, 200, 222, 255), IM_COL32(100, 194, 255, 255),
                                     IM_COL32(255, 191, 98, 255),  IM_COL32(97, 230, 184, 255),
                                     IM_COL32(171, 153, 255, 255), IM_COL32(161, 203, 230, 255),
                                     IM_COL32(120, 219, 178, 255), IM_COL32(248, 147, 123, 255)};
        constexpr float kMargin = 12, kSummaryWidth = 294, kSplitter = 6;
        constexpr ImU32 kMuted = IM_COL32(158, 174, 194, 255);
        constexpr ImU32 kAlert = IM_COL32(252, 176, 109, 255);
        constexpr ImU32 kActive = IM_COL32(104, 216, 177, 255);

        const char* Name(p::Availability state)
        {
            using enum p::Availability;
            switch (state)
            {
            case NotSelected:
                return "NotSelected";
            case NotBuilt:
                return "NotBuilt";
            case Unsupported:
                return "Unsupported";
            case Rejected:
                return "Rejected";
            case BudgetFull:
                return "BudgetFull";
            case Pending:
                return "Pending";
            case Available:
                return "Available";
            case ReadFailed:
                return "ReadFailed";
            case InvalidIdentity:
                return "InvalidIdentity";
            case FailedValidation:
                return "FailedValidation";
            case TimedOut:
                return "TimedOut";
            case Cancelled:
                return "Cancelled";
            }
            return "Unknown";
        }

        std::string Value(const ProfilePoint& point, size_t t)
        {
            if (point.states[t] != p::Availability::Available)
            {
                return Name(point.states[t]);
            }
            return t < Requested ? std::format("{:.3f} ms", point.values[t])
                                 : std::format("{:.0f}", point.values[t]);
        }

        void Describe(const ProfileInspection& reader, const ProfilePoint& point)
        {
            const auto view = reader.Preview(point.handle);
            if (!view.sample)
            {
                return;
            }
            const auto& sample = *view.sample;
            ImGui::BeginTooltip();
            ImGui::Text("Operation #%llu   step %llu   config %llu", sample.key.operation,
                        sample.step, sample.configuration);
            ImGui::Text("Scene submit %llu   Output submit %llu", sample.sceneGraph.id.submission,
                        sample.outputGraph.id.submission);
            ImGui::Separator();
            for (size_t t = 0; t < TrackCount; ++t)
            {
                ImGui::Text("%-14s %s", kNames[t], Value(point, t).c_str());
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
        std::vector<ProfileBucket> pixels;
        bool time = false, focused = false, panning = false, resizing = false;
        size_t enlarged = kAbsent;
        std::optional<p::Handle> scrub, pressedRow;
        double span = 0, left = 0;
        bool follow = true;
        uint64_t run = 0, generation = 0;

        void ResetView()
        {
            span = 0;
            follow = true;
            scrub.reset();
            panning = false;
        }

        void Summary(const ProfileInspection& reader, ProfilerAction& action, float width,
                     float height)
        {
            const auto& current = history.At(history.End() - 1);
            auto* draw = ImGui::GetWindowDrawList();
            const auto start = ImGui::GetCursorScreenPos();
            for (size_t t = 0; t < TrackCount; ++t)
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
                if (ImGui::IsItemActivated())
                {
                    pressedRow = row.handle;
                }
                if (clicked && pressedRow)
                {
                    display = ProfilerDisplay::Expanded;
                    action = {Kind::Hold, *pressedRow};
                    ResetView();
                }
                if (ImGui::IsItemHovered())
                {
                    draw->AddRectFilled({start.x, y}, {start.x + width, y + height},
                                        IM_COL32(60, 76, 91, 180));
                    action.preview = row.handle;
                    Describe(reader, row);
                }
                ImGui::PopID();
                const float baseline = y + (height - ImGui::GetFontSize()) * 0.5f;
                const auto value = Value(row, t);
                const auto source = std::format("#{}  {}", row.handle.key.operation, age);
                draw->AddText({start.x + 2, baseline}, kColors[t], kNames[t]);
                draw->AddText({start.x + 102, baseline}, IM_COL32_WHITE, value.c_str());
                draw->AddText(
                    {start.x + width - ImGui::CalcTextSize(source.c_str()).x - 3, baseline},
                    old ? kAlert : kMuted, source.c_str());
            }
            ImGui::SetCursorScreenPos({start.x, start.y + TrackCount * height + 2});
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
                ImGui::TextWrapped("Selection refused (%d). Need %zu, available %zu.",
                                   static_cast<int>(result.refusal), result.required,
                                   result.available);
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
            if (ImGui::IsMouseClicked(0))
            {
                focused = hover;
            }
            const float x = std::clamp(io.MousePos.x - pos.x, 0.0f, extent.x - 1);
            const double anchor = x / extent.x;
            time &= history.HasHostTime();
            const double pad = time ? 1.0 : 0.5;
            const double first = history.Coordinate(history.First(), time) - pad;
            const double end = history.Coordinate(history.End() - 1, time) + pad;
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
            constexpr float kCoverageHeight = 9;
            const float unit =
                (extent.y - kCoverageHeight) / (TrackCount + (enlarged == kAbsent ? 0.0f : 2.0f));
            float top = pos.y;
            const auto expandedTrack = enlarged;
            draw->PushClipRect(pos, {pos.x + extent.x, pos.y + extent.y}, true);
            for (size_t t = 0; t < TrackCount; ++t)
            {
                const float height = t == expandedTrack ? unit * 3 : unit;
                const float floor = top + height - 4;
                const float range = height - 8;
                const auto peak = all.tracks[t].high;
                const double scale =
                    peak == kAbsent ? 1.0 : std::max(0.000001, history.At(peak).values[t]);
                const auto y = [&](size_t index)
                { return floor - range * static_cast<float>(history.At(index).values[t] / scale); };
                draw->AddRectFilled({pos.x, top}, {pos.x + extent.x, top + height - 1},
                                    t % 2 ? IM_COL32(25, 33, 44, 255) : IM_COL32(29, 39, 51, 255));
                if (io.MousePos.y >= top && io.MousePos.y < top + height)
                {
                    if (const auto point =
                            history.Hit(hit, t, scale * (floor - io.MousePos.y) / range);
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
                        draw->AddLine(*last, low, kColors[t]);
                    }
                    if (!bounds.gap)
                    {
                        draw->AddLine(low, high, kColors[t]);
                        last = ImVec2{px, y(bounds.latest)};
                    }
                    draw->AddRectFilled({px - 1, low.y - 1}, {px + 1, low.y + 1}, kColors[t]);
                    if (bounds.low != bounds.high)
                    {
                        draw->AddRectFilled({px - 1, high.y - 1}, {px + 1, high.y + 1}, kColors[t]);
                    }
                }
                if (enlarged != kAbsent)
                {
                    draw->AddText({pos.x + 3, top}, kColors[t], kNames[t]);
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
                        draw->AddRectFilled({px, top + 7}, {px + 1, top + 9}, kColors[Output]);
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
                    Describe(reader, history.At(cursor));
                }
            }
            draw->PopClipRect();
            if (scrub && ImGui::IsMouseReleased(0))
            {
                action = {Kind::Hold, *scrub};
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
    float ProfilerPanel::BottomHeight() const
    {
        return m_State->bottom;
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

    void ProfilerPanel::Report(SelectionResult result)
    {
        m_State->result = result;
    }

    ProfilerAction ProfilerPanel::Draw(const ProfileInspection* reader,
                                       const std::function<void()>& drawRecording)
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
                s.result = {};
                CancelInput();
            }
            s.history.Refresh(*reader);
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
            // Leave enough space for the second toolbar row and the coverage strip.
            const float minimum = screen.x < 750 ? 266.0f : 242.0f;
            s.bottom =
                std::floor(std::max(std::min(minimum, screen.y * 0.75f), screen.y * s.fraction));
            s.origin = {0, screen.y - s.bottom};
            s.size = {screen.x, s.bottom};
        }
        else
        {
            const float width = std::min(kSummaryWidth, screen.x - 2 * kMargin);
            s.origin = {screen.x - width - kMargin, kMargin};
            s.size = {width, std::min(screen.y - 2 * kMargin,
                                      reader && !s.history.Empty() ? 280.0f : 114.0f)};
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
            if (!reader || s.history.Empty())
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
                    ImGui::Text("Live #%llu   #%llu - #%llu   %.2f s   %zu ops   %llu evicted   "
                                "%llu missing",
                                last.handle.key.operation, first.handle.key.operation,
                                last.handle.key.operation, seconds,
                                s.history.End() - s.history.First(), reader->Records().Evicted(),
                                reader->Records().Missing());
                    ImGui::SetItemTooltip(
                        "Hover to preview, drag to hold, arrows to step. Wheel zooms, middle drag "
                        "pans. Double-click a track to resize it.\nCoverage: green ready, grey not "
                        "selected, blue pending, amber unavailable. Scene and output marks below.");
                }
                else
                {
                    ImGui::TextDisabled("Latest #%llu   source / age (ops)",
                                        last.handle.key.operation);
                }
                const auto start = ImGui::GetCursorScreenPos();
                const auto avail = ImGui::GetContentRegionAvail();
                const bool side = expanded && avail.x >= 500;
                const float width = side ? kSummaryWidth - 16 : avail.x;
                const float row = side ? std::max(19.0f, (avail.y - 34) / TrackCount) : 20.0f;
                s.Summary(*reader, action, width, row);
                if (expanded)
                {
                    if (side)
                    {
                        ImGui::SetCursorScreenPos({start.x + width + 10, start.y});
                    }
                    s.Timeline(*reader, selected, action,
                               {std::max(1.0f, side ? avail.x - width - 10 : avail.x),
                                row * TrackCount + 9});
                }
                const auto state = last.states[Requested];
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(
                                       state == p::Availability::BudgetFull ? kAlert : kMuted),
                                   "Work #%llu: %s", last.handle.key.operation, Name(state));
                if (expanded && side)
                {
                    ImGui::SameLine();
                    ImGui::TextDisabled(" | Scene: %s   Output: %s   | Live View",
                                        Name(last.states[Scene]), Name(last.states[Output]));
                }
                else if (last.states[Scene] != p::Availability::Available ||
                         last.states[Output] != p::Availability::Available)
                {
                    ImGui::TextDisabled("Scene %s  Output %s", Name(last.states[Scene]),
                                        Name(last.states[Output]));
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
