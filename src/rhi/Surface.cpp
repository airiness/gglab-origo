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

    std::variant<Surface, RhiError> Surface::Create(Instance& instance, Win32WindowHandle window)
    {
        auto& owner = *instance.m_Impl;
        owner.CheckThread();
        auto result = owner.backend->CreateSurface(window);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return Surface(std::make_unique<Impl>(
            owner, std::get<std::unique_ptr<detail::SurfaceBackend>>(std::move(result))));
    }
}
