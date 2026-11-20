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

    enum class WindowAcquireStatus
    {
        Retry,
        OutOfDate
    };

    struct AcquiredWindowImage
    {
        uint64_t acquisitionId;
        uint64_t generation;
        uint32_t imageIndex;
        bool operator==(const AcquiredWindowImage&) const = default;
    };

    enum class WindowFrameStatus
    {
        Presented,
        Suboptimal,
        OutOfDate
    };

    struct WindowFrame
    {
        WindowFrameStatus status;
        uint64_t graphicsTimelineValue;
    };

    enum class SwapchainRebuildStatus
    {
        Rebuilt,
        Deferred
    };

    // Sandbox-only fault cases. Injection never calls Vulkan for the simulated attempt.
    enum class WindowFaultTest
    {
        None,
        SubmitNotEnqueued,
        CleanupNotEnqueued,
        CleanupExhausted,
        PresentNotEnqueued,
        WaitTimeout,
        WaitExhausted,
        DeviceLost,
        ShutdownWaitTimeout,
        ShutdownDeviceLost
    };

    struct WindowDeviceResult;

    class WindowDevice
    {
    public:
        // The calling thread owns the device. The native window must outlive it.
        [[nodiscard]] static WindowDeviceResult
        Create(Win32WindowHandle window, WindowExtent clientExtent,
               std::optional<AdapterUuid> requested = {},
               WindowFaultTest faultTest = WindowFaultTest::None);
        WindowDevice(WindowDevice&&) noexcept;
        ~WindowDevice();
        // Consume the device after returning the last image. Success includes the final WSI drain.
        [[nodiscard]] std::optional<RhiError> Shutdown() &&;
        [[nodiscard]] const AdapterInfo& GetAdapterInfo() const;
        [[nodiscard]] SwapchainInfo GetSwapchainInfo() const;
        [[nodiscard]] std::variant<SwapchainRebuildStatus, RhiError>
        RebuildSwapchain(WindowExtent clientExtent);
        // At most one image may be outstanding. Consume it before acquiring again, rebuilding,
        // or shutting down normally. An acquire status (rather than an image) needs no return.
        [[nodiscard]] std::variant<AcquiredWindowImage, WindowAcquireStatus, RhiError>
        AcquireImage();
        // Reserves a value for the batch; it is not a completion point until it is submitted.
        [[nodiscard]] std::variant<uint64_t, RhiError>
        RecordClear(AcquiredWindowImage image, const std::array<float, 4>& color);
        [[nodiscard]] std::variant<WindowFrame, RhiError>
        SubmitAndPresent(AcquiredWindowImage image);
        // Discards the normal batch, then returns the image with a cleanup submit and present.
        [[nodiscard]] std::variant<WindowFrame, RhiError> CancelAcquired(AcquiredWindowImage image);
        // Rejects unsubmitted reservations without calling the backend wait.
        [[nodiscard]] std::optional<RhiError> WaitForSubmittedGraphics(uint64_t value);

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
