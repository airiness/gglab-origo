#include "RhiImpl.h"

namespace origo::rhi
{
    Surface::Impl::~Impl()
    {
        instance->CheckThread();
        ORIGO_DEV_ASSERT(borrowers.live == 0);
    }

    Surface::Surface(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    Surface::Surface(Surface&&) noexcept = default;
    Surface::~Surface() = default;

    Surface InstanceAssembly::AssembleSurface(Instance& instance,
                                              std::unique_ptr<detail::SurfaceBackend> backend)
    {
        return Surface(std::make_unique<Surface::Impl>(*instance.m_Impl, std::move(backend)));
    }

#if ORIGO_RHI_HAS_WIN32_SURFACE
    std::variant<Surface, RhiError> Surface::Create(Instance& instance, Win32WindowHandle window)
    {
        auto result = InstanceAssembly::GetBackend(instance).CreateSurface(window);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return InstanceAssembly::AssembleSurface(
            instance, std::get<std::unique_ptr<detail::SurfaceBackend>>(std::move(result)));
    }
#endif
}
