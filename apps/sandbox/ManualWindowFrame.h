#pragma once

#include "ClearCapture.h"
#include "WindowImageSettlement.h"

namespace origo::sandbox
{
    class ManualWindowFrame
    {
    public:
        [[nodiscard]] bool HasPending() const { return m_Image.HasPending(); }
        [[nodiscard]] WindowFrameResult Settle(rhi::Swapchain& swapchain);
        [[nodiscard]] WindowFrameResult Render(rhi::Queue& queue, rhi::Swapchain& swapchain,
                                               bool cyan, const std::optional<ColorDraw>& draw);

    private:
        struct PresentedFrame
        {
            const char* color;
            uint64_t acquisition;
            uint64_t generation;
            uint32_t index;
            rhi::SyncPoint point;
            bool suboptimal;
        };

        WindowImageSettlement m_Image;
        std::optional<PresentedFrame> m_Presenting;
        std::array<std::optional<rhi::SyncPoint>, 2> m_LastUse;
        size_t m_FrameSlot = 0;
    };
}
