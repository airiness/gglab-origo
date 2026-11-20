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
    };

    struct SwapchainInfo
    {
        WindowExtent extent;
        uint32_t imageCount;
        std::string_view format;
    };

    struct WindowFrame
    {
        uint32_t imageIndex;
        uint64_t graphicsTimelineValue;
        bool suboptimal;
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
        // An error ends this fixed-size smoke test; recreation is not yet supported.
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
