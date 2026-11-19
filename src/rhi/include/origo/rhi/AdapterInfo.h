#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace origo::rhi
{
    struct ApiVersion
    {
        uint32_t major;
        uint32_t minor;
        uint32_t patch;
    };

    struct AdapterInfo
    {
        std::string name;
        std::array<uint8_t, 16> deviceUuid;
        ApiVersion apiVersion;
        uint32_t driverVersion;
        std::optional<uint32_t> graphicsQueueFamilyIndex;
    };

    struct AdapterList
    {
        ApiVersion loaderVersion;
        std::vector<AdapterInfo> adapters;
    };

    struct AdapterEnumerationError
    {
        std::string operation;
        std::string message;
        std::optional<int32_t> backendCode;
    };

    [[nodiscard]] std::variant<AdapterList, AdapterEnumerationError> EnumerateAdapters();
}
