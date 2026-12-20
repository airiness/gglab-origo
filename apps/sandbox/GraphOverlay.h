#pragma once

#include <origo/rhi/Bindless.h>
#include <origo/platform/WindowEvent.h>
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
        explicit GraphOverlay(rhi::Device& device, bool profileDiagnostics = false);
        ~GraphOverlay();

        [[nodiscard]] bool ConsumesEscape() const;
        void Input(const platform::WindowEvent& event);
        [[nodiscard]] bool SuspendProfile();
        void CloseProfile();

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
