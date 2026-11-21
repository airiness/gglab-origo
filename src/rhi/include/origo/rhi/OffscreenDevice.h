#pragma once

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <memory>

namespace origo::rhi
{
    // CPU-owned pixels from the fixed-size RGBA8 target, in row-major order.
    struct OffscreenReadback
    {
        static constexpr uint32_t kWidth = 7;
        static constexpr uint32_t kHeight = 5;
        using Pixel = std::array<uint8_t, 4>;
        std::array<Pixel, kWidth * kHeight> pixels;
        uint64_t graphicsTimelineValue;
    };

    class OffscreenDevice
    {
    public:
        // Pass the id of a candidate that a colorReadback query on this instance left without
        // rejection reasons. The instance must outlive the device, and the calling thread owns
        // both.
        [[nodiscard]] static std::variant<OffscreenDevice, AdapterRejection, RhiError>
        Create(Instance& instance, const AdapterId& adapter);
        OffscreenDevice(OffscreenDevice&&) noexcept;
        ~OffscreenDevice();
        [[nodiscard]] const AdapterInfo& GetAdapterInfo() const;
        [[nodiscard]] std::variant<OffscreenReadback, RhiError>
        ClearAndReadBack(const std::array<float, 4>& clearColor);

    private:
        struct State;
        explicit OffscreenDevice(std::unique_ptr<State> state);
        std::unique_ptr<State> m_State;
    };
}
