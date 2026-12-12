#pragma once

namespace origo::hub
{
    enum class Choice
    {
        Courtyard,
        Clear
    };

    // Buttons only change the selection. Application dispatch belongs outside the UI frame.
    void DrawHub(const char* backend, const char* adapter, Choice& selected);
}
