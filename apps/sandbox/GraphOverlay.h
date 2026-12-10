#pragma once

#include <origo/rhi/Bindless.h>
#include <origo/rhi/Swapchain.h>

#include <memory>

namespace origo::sandbox
{
    namespace tests
    {
        struct GraphOverlayTestAccess;
    }

    inline constexpr rhi::BindlessDesc kGraphOverlayBindings{128, 4};

    class GraphOverlay
    {
    public:
        explicit GraphOverlay(rhi::Device& device);
        ~GraphOverlay();

        void MousePosition(float x, float y);
        void MouseWheel(float deltaX, float deltaY);
        void MouseButton(bool down);
        void Focus(bool focused);

        [[nodiscard]] bool HasPendingWindowWork() const;
        std::optional<rhi::PresentStatus> SettleWindow(rhi::Swapchain& swapchain);
        // An empty status means there was no completed presentation this frame.
        std::optional<rhi::PresentStatus> RenderWindow(rhi::Swapchain& swapchain);

    private:
        friend struct tests::GraphOverlayTestAccess;
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
