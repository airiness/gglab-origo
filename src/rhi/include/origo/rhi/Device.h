#pragma once

#include <origo/rhi/AdapterInfo.h>
#include <origo/rhi/Queue.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

namespace origo::rhi
{
    struct DeviceDesc
    {
        // Probe a readback allocation after logical device creation for this target.
        std::optional<TextureDesc> colorReadback;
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

        struct State;
        explicit Device(std::unique_ptr<State> state);
        std::unique_ptr<State> m_State;
    };
}
