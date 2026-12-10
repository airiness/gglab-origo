#pragma once

#include <origo/rhi/Swapchain.h>

namespace origo::sandbox
{
    using WindowFrameResult = std::variant<std::optional<rhi::PresentStatus>, rhi::RhiError>;

    // The host drives one settlement attempt at a time, including during shutdown.
    class WindowImageSettlement
    {
    public:
        [[nodiscard]] bool HasPending() const;
        void SetAcquiredForReturn(rhi::AcquiredImage image,
                                  std::optional<rhi::CommandList> list = {});
        void SetPresentable(rhi::PresentableImage image) noexcept;
        [[nodiscard]] WindowFrameResult Settle(rhi::Swapchain& swapchain);

    private:
        std::optional<rhi::AcquiredImage> m_Acquired;
        std::optional<rhi::CommandList> m_List;
        std::optional<rhi::PresentableImage> m_Presentable;
    };
}
