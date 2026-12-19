#pragma once

#include <origo/platform/WindowEvent.h>

struct ImGuiIO;

namespace origo::app
{
    void FeedImGuiInput(ImGuiIO& io, const platform::WindowEvent& event);
}
