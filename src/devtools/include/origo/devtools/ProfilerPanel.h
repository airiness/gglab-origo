#pragma once

#include <origo/devtools/ProfileInspection.h>

#include <functional>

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
            ResumeHold
        };
        Kind kind = Kind::None;
        profiling::Handle handle{};
        std::optional<profiling::Handle> preview;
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
        [[nodiscard]] bool Contains(float x, float y) const;
        void CancelInput();
        void Report(SelectionResult result);
        [[nodiscard]] ProfilerAction Draw(const ProfileInspection* reader,
                                          const std::function<void()>& drawRecording = {});

    private:
        struct State;
        std::unique_ptr<State> m_State;
    };
}
