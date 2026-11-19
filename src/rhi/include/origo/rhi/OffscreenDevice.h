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

    class OffscreenDevice
    {
    public:
        // The calling thread owns the device and its graphics queue.
        [[nodiscard]] static OffscreenDeviceResult
        Create(std::optional<AdapterUuid> requested = {});
        OffscreenDevice(OffscreenDevice&&) noexcept;
        ~OffscreenDevice();
        [[nodiscard]] const AdapterInfo& GetAdapterInfo() const;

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
