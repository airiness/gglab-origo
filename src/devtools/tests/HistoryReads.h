#pragma once

#include "../ProfilerHistory.h"

namespace origo::devtools::tests
{
    // Count actual borrows during one refresh. No counters or hooks in the panel.
    struct HistoryReads
    {
        const ProfileInspection& source;
        mutable size_t changes = 0;
        mutable size_t points = 0;

        const HistoryReads& Records() const { return *this; }
        auto Head() const { return source.Records().Head(); }
        auto SlotCount() const { return source.Records().SlotCount(); }
        auto Size() const { return source.Records().Size(); }
        auto At(size_t index) const { return source.Records().At(index); }
        auto Find(profiling::Handle handle) const { return source.Records().Find(handle); }
        auto Read(profiling::Cursor cursor, std::span<profiling::Change> buffer) const
        {
            auto page = source.Records().Read(cursor, buffer);
            changes += page.written;
            return page;
        }
        auto Preview(profiling::Handle handle) const
        {
            ++points;
            return source.Preview(handle);
        }
    };

    inline HistoryReads CountReads(detail::ProfilerHistory& history,
                                   const ProfileInspection& source)
    {
        HistoryReads reads{source};
        history.Refresh(reads);
        return reads;
    }
}
