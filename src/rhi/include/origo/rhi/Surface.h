#pragma once

#include <origo/rhi/Instance.h>

#include <memory>

namespace origo::rhi
{
    // The presentation target of one native window. The window must outlive the surface, and the
    // surface must outlive every swapchain created for it.
    class Surface
    {
    public:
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
