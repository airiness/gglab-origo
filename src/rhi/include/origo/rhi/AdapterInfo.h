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

    using AdapterUuid = std::array<uint8_t, 16>;

    enum class AdapterKind
    {
        Discrete,
        Integrated,
        Other
    };

    struct AdapterInfo
    {
        std::string name;
        AdapterUuid deviceUuid;
        ApiVersion apiVersion;
        uint32_t driverVersion;
        std::optional<uint32_t> graphicsQueueFamilyIndex;
        AdapterKind kind = AdapterKind::Other;
    };

    struct AdapterList
    {
        ApiVersion loaderVersion;
        std::vector<AdapterInfo> adapters;
    };

    struct RhiError
    {
        std::string operation;
        std::string message;
        std::optional<int32_t> backendCode;
    };

    using AdapterEnumerationError = RhiError;

    [[nodiscard]] std::variant<AdapterList, RhiError> EnumerateAdapters();
}
