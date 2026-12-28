#pragma once

#include "World.h"

#include <iosfwd>
#include <optional>

namespace origo::foundry
{
    // A complete prefix starts with empty storage, default emitters and zero counters.
    class Recording
    {
    public:
        Recording(Start start, Tick end);
        void Record(Event event);
        Start GetStart() const { return m_Start; }
        Tick GetEnd() const { return m_End; }
        std::span<const Event> GetEvents() const { return m_Events; }

    private:
        Start m_Start;
        Tick m_End;
        std::vector<Event> m_Events;
    };

    void Save(std::ostream& output, const Recording& recording);
    Recording Load(std::istream& input);

    class Replay
    {
    public:
        explicit Replay(Recording recording);
        const World& GetWorld() const { return m_World; }
        bool IsComplete() const { return m_World.tick == m_Input.GetEnd(); }
        void SetPaused(bool paused) { m_Paused = paused; }
        std::optional<Changes> Advance();
        Changes Step();

    private:
        Recording m_Input;
        World m_World;
        size_t m_Cursor = 0;
        bool m_Paused = false;
    };

    // Comparison material is never read by the simulation.
    void WriteCheckpoint(std::ostream& output, const World& world, const Changes& changes);
    void Compare(std::istream& reference, std::istream& actual);
    void CompareFiles(const char* referencePath, const char* actualPath);
}
