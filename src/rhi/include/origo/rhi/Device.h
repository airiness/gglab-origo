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

    struct DeviceDesc
    {
        // Probe a readback allocation after logical device creation for this target.
        std::optional<TextureDesc> colorReadback;
        // Use a graphics queue that also presents to this surface, and enable swapchains. The
        // surface must come from the instance that creates the device.
        const Surface* presentation = nullptr;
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
        [[nodiscard]] std::variant<OwnedTexture, RhiError> CreateTexture(const TextureDesc& desc);
        [[nodiscard]] std::variant<OwnedBuffer, RhiError> CreateBuffer(const BufferDesc& desc);
        [[nodiscard]] std::variant<OwnedBuffer, RhiError> CreateReadbackBuffer(uint64_t sizeBytes);
        [[nodiscard]] std::variant<BufferDesc, RhiError> GetBufferDesc(BufferHandle buffer) const;
        [[nodiscard]] std::variant<TextureDesc, RhiError>
        GetTextureDesc(TextureHandle texture) const;
        // Writes synchronously. The whole buffer must be free of pending and in-flight use.
        [[nodiscard]] std::optional<RhiError> WriteBuffer(BufferHandle buffer, uint64_t offsetBytes,
                                                          std::span<const std::byte> bytes);
        // The latest copy must have a submitted host-read barrier and completed GPU use.
        // An existing mapping keeps its bytes valid until it goes out of scope.
        [[nodiscard]] std::variant<ReadbackBufferMapping, RhiError>
        MapReadback(BufferHandle buffer, const ReadbackRecord& record);
        [[nodiscard]] std::variant<CopyFootprint, RhiError>
        GetCopyFootprint(const TextureDesc& desc, uint32_t rowPitchAlignment = 1) const;

    private:
        friend class Instance;
        friend class Queue;
        friend class Swapchain;
        friend struct DeviceAccess;
        friend struct detail::DeviceResources;

        struct Impl;
        explicit Device(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_Impl;
    };
}
