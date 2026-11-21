#pragma once

#include <origo/rhi/Instance.h>

#include <memory>
#include <variant>

namespace origo::rhi
{
    struct Win32WindowHandle
    {
        void* hwnd;
        void* hinstance;
    };

    // The presentation target of one native window. The window must outlive the surface, and the
    // surface must outlive every device and swapchain that presents to it.
    class Surface
    {
    public:
        [[nodiscard]] static std::variant<Surface, RhiError> Create(Instance& instance,
                                                                    Win32WindowHandle window);
        Surface(Surface&&) noexcept;
        // Development builds check that no swapchain still presents to the surface.
        ~Surface();

    private:
        friend class Instance;
        friend class Swapchain;

        struct State;
        explicit Surface(std::unique_ptr<State> state);
        std::unique_ptr<State> m_State;
    };
}
