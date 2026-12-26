#include "ReadbackDiagnostics.h"

#include <origo/core/Require.h>
#include <origo/rhi/test/ExecutionReceipt.h>

#include <bit>
#include <charconv>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace origo::rhi::tests
{
    namespace
    {
        const char* BackendName(const Instance& instance)
        {
            return instance.GetBackendKind() == BackendKind::Vulkan ? "vulkan" : "d3d12";
        }

        template <typename T> T ParseNumber(std::string_view text)
        {
            T value{};
            const auto end = text.data() + text.size();
            const auto [next, error] = std::from_chars(text.data(), end, value);
            if (error != std::errc{} || next != end)
            {
                throw std::invalid_argument("Invalid number: " + std::string(text));
            }
            return value;
        }
    }

    ReadbackOptions ParseReadbackOptions(int argc, char** argv)
    {
        using Scenario = ReadbackScenario;
        ReadbackOptions options;
        bool backendSet = false;
        bool alignmentSet = false;
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg = argv[i];
            const auto next = [&]() -> std::string_view
            {
                if (++i == argc)
                {
                    throw std::invalid_argument("Missing value for " + std::string(arg));
                }
                return argv[i];
            };
            if (!backendSet && (arg == "--backend" || arg == "--d3d12"))
            {
                const auto name = arg == "--d3d12" ? "d3d12" : next();
                if (name != "vulkan" && name != "d3d12")
                {
                    throw std::invalid_argument("Expected --backend vulkan or d3d12");
                }
                options.backend = name == "vulkan" ? BackendKind::Vulkan : BackendKind::D3D12;
                backendSet = true;
            }
            else if (arg == "--adapter" && !options.adapter)
            {
                options.adapter = ParseAdapterRequest(next());
                if (!options.adapter)
                {
                    throw std::invalid_argument("Expected an adapter UUID or luid:<16 hex digits>");
                }
            }
            else if (arg == "--readback-row-alignment" && !alignmentSet)
            {
                options.rowAlignment = ParseNumber<uint32_t>(next());
                if (!std::has_single_bit(options.rowAlignment))
                {
                    throw std::invalid_argument("Row alignment must be a power of two");
                }
                alignmentSet = true;
            }
            else if (options.scenario != Scenario::Readback)
            {
                throw std::invalid_argument("Unexpected argument: " + std::string(arg));
            }
            else if (arg == "--list-adapters")
            {
                options.scenario = Scenario::ListAdapters;
            }
            else if (arg == "--capture-clears")
            {
                options.scenario = Scenario::CaptureClears;
                for (auto& color : options.colors)
                {
                    for (auto& channel : color)
                    {
                        channel = ParseNumber<float>(next());
                        if (!(channel >= 0 && channel <= 1))
                        {
                            throw std::invalid_argument("Expected RGBA channels in [0, 1]");
                        }
                    }
                }
            }
            else if (arg == "--linear")
            {
                options.scenario = Scenario::Linear;
            }
            else if (arg == "--texture-transfer")
            {
                options.scenario = Scenario::TextureTransfer;
            }
            else if (arg == "--shader-barriers")
            {
                options.scenario = Scenario::ShaderBarriers;
            }
            else
            {
                throw std::invalid_argument("Unexpected argument: " + std::string(arg));
            }
        }
        if ((alignmentSet && options.scenario != Scenario::CaptureClears) ||
            (options.adapter && options.scenario == Scenario::ListAdapters))
        {
            throw std::invalid_argument("Incompatible readback options");
        }
        return options;
    }

    void PrintAdapters(const Instance& instance, const AdapterSelection& selection)
    {
        std::cout << "Backend: " << BackendName(instance) << '\n';
        for (const auto& detail : instance.GetBackendDetails())
        {
            std::cout << detail.label << ": " << detail.value << '\n';
        }
        std::cout << "Adapters: " << selection.candidates.size() << '\n';
        for (const auto& candidate : selection.candidates)
        {
            const auto& info = candidate.adapter;
            std::cout << "\nName: " << info.name << '\n';
            if (info.deviceUuid)
            {
                std::cout << "Device UUID: " << FormatAdapterUuid(*info.deviceUuid) << '\n';
            }
            if (info.deviceLuid)
            {
                std::cout << "Device LUID: " << FormatAdapterLuid(*info.deviceLuid) << '\n';
            }
            if (info.driver)
            {
                std::cout << "Driver: " << info.driver->name << " (" << info.driver->info << ")\n";
            }
            for (const auto& detail : info.backendDetails)
            {
                std::cout << detail.label << ": " << detail.value << '\n';
            }
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "Rejected: " << reason << '\n';
            }
        }
    }

    // Keep the machine-readable records separate from loader and validation messages.
    void ReportDevice(const Instance& instance, const AdapterInfo& adapter)
    {
        std::cout << "ORIGO_READBACK device " << BackendName(instance) << ' '
                  << ORIGO_BUILD_CONFIGURATION << ' '
                  << (adapter.deviceUuid ? FormatAdapterUuid(*adapter.deviceUuid) : "-") << ' '
                  << (adapter.deviceLuid ? FormatAdapterLuid(*adapter.deviceLuid) : "-") << ' '
                  << adapter.name << '\n';
        for (const auto& detail : instance.GetBackendDetails())
        {
            std::cout << "ORIGO_READBACK runtime " << detail.key << ' ' << detail.value << '\n';
        }
        for (const auto& detail : adapter.backendDetails)
        {
            std::cout << "ORIGO_READBACK detail " << detail.key << ' ' << detail.value << '\n';
        }
        if (adapter.driver)
        {
            std::cout << "ORIGO_READBACK driver name " << adapter.driver->name << '\n'
                      << "ORIGO_READBACK driver info " << adapter.driver->info << '\n';
        }
        std::cout.flush();
    }

    void ReportRun(uint64_t run)
    {
        std::cout << "ORIGO_REPLAY run " << run << ' ' << ORIGO_BUILD_CONFIGURATION << std::endl;
    }

    void ReportExecutionDevice(const Instance& instance, const Device& device)
    {
        ReportDevice(instance, device.GetAdapterInfo());
        const auto bindless = device.GetBindlessInfo();
        const char* binding = "none";
        if (bindless)
        {
            switch (bindless->strategy)
            {
            case BindlessStrategy::VulkanMutableV1:
                binding = "VulkanMutableV1";
                break;
            case BindlessStrategy::D3d12DirectV1:
                binding = "D3d12DirectV1";
                break;
            }
        }
        std::cout << "ORIGO_REPLAY binding " << binding << std::endl;
    }

    void ReportFrame(size_t index, SyncPoint point, const ReadbackBufferMapping& mapping)
    {
        const auto desc = mapping.GetTextureDesc();
        const auto layout = mapping.GetLayout();
        const auto data = mapping.GetBytes();
        const auto rowBytes = static_cast<size_t>(GetRgba8RowBytes(desc.width));
        core::Require(desc.format == TextureFormat::Rgba8Unorm && desc.height != 0 &&
                          layout.rowPitchBytes >= rowBytes &&
                          mapping.GetOffsetBytes() == layout.offsetBytes &&
                          (desc.height - 1) * size_t{layout.rowPitchBytes} + rowBytes <=
                              data.size(),
                      "Invalid mapped RGBA8 texture layout");
        // The mapping starts at the copy offset. Preserve the footprint, but never read padding.
        constexpr std::string_view digits = "0123456789abcdef";
        std::string hex((static_cast<size_t>(layout.offsetBytes) + data.size()) * 2, '0');
        for (size_t row = 0; row < desc.height; ++row)
        {
            const size_t start = row * layout.rowPitchBytes;
            size_t cursor = (static_cast<size_t>(layout.offsetBytes) + start) * 2;
            for (const auto byte : data.subspan(start, rowBytes))
            {
                const auto value = std::to_integer<unsigned>(byte);
                hex[cursor++] = digits[value >> 4];
                hex[cursor++] = digits[value & 15];
            }
        }
        std::cout << "ORIGO_READBACK frame " << index << ' ' << point.GetValue() << ' '
                  << desc.width << ' ' << desc.height << " RGBA8_UNORM " << layout.offsetBytes
                  << ' ' << layout.rowPitchBytes << ' ' << hex << std::endl;
    }
}
