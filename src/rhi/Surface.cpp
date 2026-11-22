#include "RhiState.h"

namespace origo::rhi
{
    Surface::State::~State()
    {
        instance->CheckThread();
        ORIGO_DEV_ASSERT(borrowers.live == 0);
    }

    Surface::Surface(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    Surface::Surface(Surface&&) noexcept = default;
    Surface::~Surface() = default;

    std::variant<Surface, RhiError> Surface::Create(Instance& instance, Win32WindowHandle window)
    {
        auto& owner = *instance.m_State;
        owner.CheckThread();
        auto result = owner.backend->CreateSurface(window);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        return Surface(std::make_unique<State>(
            owner, std::get<std::unique_ptr<detail::SurfaceBackend>>(std::move(result))));
    }
}
