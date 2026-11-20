#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <memory>
#include <string_view>

namespace origo::rhi
{
    struct Win32WindowHandle
    {
        void* hwnd;
        void* hinstance;
    };

    struct WindowExtent
    {
        uint32_t width;
        uint32_t height;
        bool operator==(const WindowExtent&) const = default;
    };

    struct SwapchainInfo
    {
        WindowExtent extent;
        uint32_t imageCount;
        std::string_view format;
        uint64_t generation;
        size_t retiredGenerationCount;
        std::string_view presentFenceExtension;
    };

    enum class WindowFrameStatus
    {
        Presented,
        Suboptimal,
        Retry,
        OutOfDate
    };

    struct WindowFrame
    {
        WindowFrameStatus status;
        uint32_t imageIndex = 0;
        uint64_t graphicsTimelineValue = 0; // Zero if acquire did not return an image.
    };

    enum class SwapchainRebuildStatus
    {
        Rebuilt,
        Deferred
    };

    struct WindowDeviceResult;

    class WindowDevice
    {
    public:
        // The calling thread owns the device. The native window must outlive it.
        [[nodiscard]] static WindowDeviceResult Create(Win32WindowHandle window,
                                                       WindowExtent clientExtent,
                                                       std::optional<AdapterUuid> requested = {});
        WindowDevice(WindowDevice&&) noexcept;
        ~WindowDevice();
        [[nodiscard]] const AdapterInfo& GetAdapterInfo() const;
        [[nodiscard]] SwapchainInfo GetSwapchainInfo() const;
        [[nodiscard]] std::variant<SwapchainRebuildStatus, RhiError>
        RebuildSwapchain(WindowExtent clientExtent);
        // A recoverable status leaves the device usable. RhiError ends the window run.
        [[nodiscard]] std::variant<WindowFrame, RhiError>
        ClearAndPresent(const std::array<float, 4>& color);

    private:
        struct State;
        explicit WindowDevice(std::unique_ptr<State> state);
        std::unique_ptr<State> m_State;
    };

    struct WindowDeviceResult
    {
        std::vector<AdapterCandidate> candidates;
        std::variant<WindowDevice, RhiError> outcome;
    };
}
