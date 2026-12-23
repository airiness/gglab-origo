#pragma once

#include <origo/capture/EvidenceIndex.h>
#include <origo/profiling/History.h>

namespace origo::app
{
    struct ProfileGap
    {
        profiling::Cursor after, through;
    };

    // One source cursor per live index. The host settles Work, GPU timing and
    // presentation directly, even when the corresponding profile slot is gone.
    class ProfileProjection
    {
    public:
        explicit ProfileProjection(capture::EvidenceIndex& index) noexcept : m_Index(index) {}
        [[nodiscard]] ProfileGap LastGap() const noexcept { return m_LastGap; }
        // Returns the number of rejected links. Read only at a host publication boundary.
        [[nodiscard]] size_t Sync(const profiling::History& history) noexcept;

    private:
        capture::EvidenceIndex& m_Index;
        profiling::Cursor m_Cursor{};
        ProfileGap m_LastGap{};
    };
}
