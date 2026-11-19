#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <memory>

namespace origo::rhi
{
    struct OffscreenCandidate
    {
        AdapterInfo adapter;
        std::vector<std::string> rejectionReasons;
    };

    struct OffscreenDeviceResult;

    // CPU-owned pixels from the fixed Step 0 RGBA8 target, in row-major order.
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
        // The calling thread owns the device and its graphics queue.
        [[nodiscard]] static OffscreenDeviceResult
        Create(std::optional<AdapterUuid> requested = {});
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

    struct OffscreenDeviceResult
    {
        std::vector<OffscreenCandidate> candidates;
        std::variant<OffscreenDevice, RhiError> outcome;
    };
}
