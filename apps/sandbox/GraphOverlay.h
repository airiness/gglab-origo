#pragma once

#include "ExitCode.h"

#include <origo/rhi/Bindless.h>
#include <origo/rhi/Swapchain.h>

#include <memory>

namespace origo::sandbox
{
    struct OverlayCheckOptions;
    inline constexpr rhi::BindlessDesc kGraphOverlayBindings{128, 4};

    class GraphOverlay
    {
    public:
        explicit GraphOverlay(rhi::Device& device);
        ~GraphOverlay();

        void MousePosition(float x, float y);
        void MouseButton(bool down);
        void Focus(bool focused);

        // An empty status means the swapchain did not supply an image this frame.
        std::optional<rhi::PresentStatus> RenderWindow(rhi::Swapchain& swapchain);

    private:
        friend ExitCode RunGraphOverlayCheck(const OverlayCheckOptions& options);
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

    ExitCode RunGraphOverlayCheck(const OverlayCheckOptions& options);
}
