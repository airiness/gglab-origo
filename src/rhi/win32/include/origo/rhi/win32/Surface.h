#pragma once

#include <origo/rhi/Surface.h>

#include <variant>

namespace origo::rhi
{
    struct Win32WindowHandle
    {
        void* hwnd;
        void* hinstance;
    };

    namespace win32
    {
        // The host keeps the instance and the window alive until the surface is destroyed.
        [[nodiscard]] std::variant<Surface, RhiError> CreateSurface(Instance& instance,
                                                                    Win32WindowHandle window);
    }
}
