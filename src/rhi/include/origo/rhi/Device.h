#pragma once

#include <origo/rhi/AdapterInfo.h>
#include <origo/rhi/Queue.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

namespace origo::rhi
{
    class Surface;

    // Development-build fault cases that the sandbox window checks select. A simulated call
    // skips the Vulkan call.
    enum class WindowFaultTest
    {
        None,
        SubmitNotEnqueued,
        CleanupNotEnqueued,
        CleanupExhausted,
        PresentNotEnqueued,
        CleanupPresentNotEnqueued,
        WaitTimeout,
        WaitExhausted,
        DeviceLost,
        ShutdownWaitTimeout,
        ShutdownDeviceLost
    };

    struct DeviceDesc
    {
        // Probe a readback allocation after logical device creation for this target.
        std::optional<TextureDesc> colorReadback;
        // Use a graphics queue that also presents to this surface, and enable swapchains. The
        // surface must come from the instance that creates the device.
        const Surface* presentation = nullptr;
        WindowFaultTest faultTest = WindowFaultTest::None;
    };

    struct CopyFootprint
    {
        uint32_t rowPitchBytes;
        uint32_t rowPitchAlignment;
        uint32_t offsetAlignment;
        uint64_t sizeBytes;
    };

    class Device
    {
    public:
        Device(Device&&) noexcept;
        ~Device();
        // Settle the last submitted point and close. An outstanding public child or command
        // list is a usage error and leaves the device available for correct shutdown.
        [[nodiscard]] std::optional<RhiError> Shutdown() &&;

        [[nodiscard]] const AdapterInfo& GetAdapterInfo() const;
        [[nodiscard]] Queue& GetGraphicsQueue();
        [[nodiscard]] std::variant<Texture, RhiError> CreateTexture(const TextureDesc& desc);
        [[nodiscard]] std::variant<Buffer, RhiError> CreateReadbackBuffer(uint64_t sizeBytes);
        [[nodiscard]] std::variant<CopyFootprint, RhiError>
        GetCopyFootprint(const TextureDesc& desc, uint32_t rowPitchAlignment = 1) const;

    private:
        friend class Instance;
        friend class Queue;
        friend class Texture;
        friend class Buffer;
        friend class Swapchain;

        struct State;
        explicit Device(std::unique_ptr<State> state);
        std::unique_ptr<State> m_State;
    };
}
