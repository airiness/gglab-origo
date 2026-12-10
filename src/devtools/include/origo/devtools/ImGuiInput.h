#pragma once

#include <imgui.h>

namespace origo::devtools
{
    inline void AddImGuiMouseWheelEvent(ImGuiIO& io, float deltaX, float deltaY)
    {
        // ImGui's horizontal wheel axis is positive to the left.
        io.AddMouseWheelEvent(-deltaX, deltaY);
    }
}
