#pragma once

#include <origo/devtools/ProfileInspection.h>

#include <functional>
#include <string_view>

namespace origo::devtools
{
    enum class ProfilerDisplay
    {
        Hidden,
        Compact,
        Expanded
    };

    struct ProfilerAction
    {
        enum class Kind
        {
            None,
            Live,
            Hold,
            Freeze,
            ResumeHold,
            RecordGraph,
            CancelGraph,
            TimePass
        };
        Kind kind = Kind::None;
        profiling::Handle handle{};
        std::optional<profiling::Handle> preview;
        GraphRole role{};
        std::string passName;
        size_t occurrence = 0;
        bool revealHistory = false;

        // Called by the host after Draw releases its views. TimePass changes the host's
        // next recording configuration and does not change the inspection.
        [[nodiscard]] SelectionResult ApplySelection(ProfileInspection& inspection,
                                                     bool recording) const;
    };

    // One panel per host. Draw borrows the current read boundary, then the host applies
    // the returned intent after all consumers have finished reading.
    class ProfilerPanel
    {
    public:
        ProfilerPanel();
        ~ProfilerPanel();
        void Show(ProfilerDisplay display);
        [[nodiscard]] ProfilerDisplay Display() const;
        [[nodiscard]] float BottomHeight() const;
        // Height the expanded panel would occupy at its current split, even while hidden.
        [[nodiscard]] float ExpandedHeight() const;
        [[nodiscard]] float CompactWidth() const;
        [[nodiscard]] std::string_view TrackedPass() const;
        [[nodiscard]] std::optional<size_t> SelectedPass(ProfileGraphKey graph) const;
        [[nodiscard]] bool Contains(float x, float y) const;
        void CancelInput();
        void Report(SelectionResult result);
        [[nodiscard]] ProfilerAction Draw(const ProfileInspection* reader,
                                          const std::function<void()>& drawRecording = {},
                                          bool recording = false,
                                          const std::function<void()>& drawMeasurement = {},
                                          std::string_view pacing = {});

    private:
        struct State;
        std::unique_ptr<State> m_State;
    };
}
