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
}
