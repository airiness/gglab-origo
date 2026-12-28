#pragma once

#include <origo/rhi/Instance.h>

#include <memory>
#include <variant>

namespace origo::rhi
{
#if ORIGO_RHI_HAS_WIN32_SURFACE
    struct Win32WindowHandle
    {
        void* hwnd;
        void* hinstance;
    };
#endif

    // The presentation target of one native window. The window must outlive the surface, and the
    // surface must outlive every swapchain created for it.
    class Surface
    {
    public:
#if ORIGO_RHI_HAS_WIN32_SURFACE
        [[nodiscard]] static std::variant<Surface, RhiError> Create(Instance& instance,
                                                                    Win32WindowHandle window);
#endif
        Surface(Surface&&) noexcept;
        // Development builds check that no swapchain still presents to the surface.
        ~Surface();

    private:
        friend struct InstanceAssembly;
        friend class Instance;
        friend class Swapchain;

        struct Impl;
        explicit Surface(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_Impl;
    };
}
