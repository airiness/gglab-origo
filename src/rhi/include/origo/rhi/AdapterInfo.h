#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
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
    // The operating system assigns a new LUID to each adapter at every boot.
    using AdapterLuid = std::array<uint8_t, 8>;

    enum class AdapterKind
    {
        Discrete,
        Integrated,
        Other
    };

    struct DriverInfo
    {
        std::string name;
        std::string info;
    };

    // A backend-specific fact for reports, such as the raw Vulkan driver version.
    struct AdapterDetail
    {
        // Stable manifest key, such as "driverVersionRaw".
        std::string key;
        // Console label, such as "Driver version (raw)".
        std::string label;
        std::string value;
    };

    struct AdapterInfo
    {
        std::string name;
        AdapterKind kind = AdapterKind::Other;
        AdapterUuid deviceUuid{};
        std::optional<AdapterLuid> deviceLuid;
        ApiVersion apiVersion{};
        std::optional<DriverInfo> driver;
        std::vector<AdapterDetail> backendDetails;
    };

    class Instance;

    // Names one candidate of one Instance::EnumerateAdapters call, so that a device is created on
    // exactly the adapter that was checked. Only that instance resolves it, and only until it
    // enumerates again. A UUID need not be unique within an instance, so the UUID only matches
    // requests and appears in reports.
    class AdapterId
    {
    public:
        AdapterId() = default;

    private:
        friend class Instance;
        AdapterId(uint64_t enumeration, uint32_t index) : m_Enumeration(enumeration), m_Index(index)
        {
        }

        // Zero names no enumeration.
        uint64_t m_Enumeration = 0;
        uint32_t m_Index = 0;
    };

    struct AdapterCandidate
    {
        AdapterId id;
        AdapterInfo adapter;
        std::vector<std::string> rejectionReasons;
    };

    struct RhiError
    {
        std::string operation;
        std::string message;
        std::optional<int32_t> backendCode;
    };
}
