#pragma once

#include <chrono>
#include <optional>

namespace origo::sandbox
{
    enum class SandboxCase
    {
        Clear,
        Triangle,
        Diagnostics
    };
    enum class CaseColor
    {
        Red,
        Cyan,
        Triangle,
        Default,
        Alternate,
        Quadrants
    };
    SandboxCase CaseOf(CaseColor color);
    const char* CaseName(SandboxCase selection);
    const char* ColorName(CaseColor color);

    struct SandboxMenu
    {
        using Clock = std::chrono::steady_clock;
        SandboxCase requested = SandboxCase::Diagnostics;
        bool alternate = false;
        bool quadrants = false;
        bool showInspector = true;
        std::optional<CaseColor> active;
        std::optional<Clock::time_point> firstRed;

        CaseColor NextColor(Clock::time_point now) const;
        void Submitted(CaseColor color);
        void Presented(CaseColor color, Clock::time_point now);
    };
}
