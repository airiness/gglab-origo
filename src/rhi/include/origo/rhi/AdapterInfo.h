#pragma once

#include <origo/rhi/RhiError.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace origo::rhi
{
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

    // A backend-specific fact for reports, such as the Vulkan API version of an adapter or the
    // loader version of an instance.
    struct BackendDetail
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
        // Vulkan reports a UUID. D3D12 has none and identifies adapters by LUID only.
        std::optional<AdapterUuid> deviceUuid;
        std::optional<AdapterLuid> deviceLuid;
        std::optional<DriverInfo> driver;
        std::vector<BackendDetail> backendDetails;
    };

    // Lowercase hexadecimal in byte order, grouped 8-4-4-4-12.
    [[nodiscard]] std::string FormatAdapterUuid(const AdapterUuid& uuid);
    // Sixteen lowercase hexadecimal digits in the Windows byte layout: the four little-endian
    // bytes of LowPart, then the four of HighPart. Vulkan and DXGI report the same text.
    [[nodiscard]] std::string FormatAdapterLuid(const AdapterLuid& luid);

    class Instance;

    // Names one candidate of one Instance::EnumerateAdapters call, so that a device is created on
    // exactly the adapter that was checked. Only that instance resolves it, and only until it
    // enumerates again. A UUID or LUID need not be unique within an instance, so they only match
    // requests and appear in reports.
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

    // Per workgroup, for mesh shaders without an amplification or task stage.
    struct MeshShaderLimits
    {
        std::array<uint32_t, 3> localSize;
        uint32_t invocations;
        uint32_t outputVertices;
        uint32_t outputPrimitives;
        uint32_t outputMemoryBytes;
        uint32_t sharedMemoryBytes;
        // Dispatch limits for a single indirect record, independent of local size.
        std::array<uint32_t, 3> groupCount{};
        uint32_t totalGroupCount = 0;
    };

    struct AdapterCandidate
    {
        AdapterId id;
        AdapterInfo adapter;
        std::vector<std::string> rejectionReasons;
        // Reported only when the query requested mesh shaders and the adapter supports them.
        std::optional<MeshShaderLimits> meshShader = {};
    };

}
