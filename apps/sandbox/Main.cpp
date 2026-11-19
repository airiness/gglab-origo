#include <origo/rhi/OffscreenDevice.h>

#include <charconv>
#include <format>
#include <iostream>
#include <string_view>

namespace
{
    std::string FormatVersion(origo::rhi::ApiVersion version)
    {
        return std::format("{}.{}.{}", version.major, version.minor, version.patch);
    }

    std::string FormatUuid(const origo::rhi::AdapterUuid& uuid)
    {
        std::string text;
        for (size_t index = 0; index < uuid.size(); ++index)
        {
            if (index == 4 || index == 6 || index == 8 || index == 10)
            {
                text += '-';
            }
            text += std::format("{:02x}", uuid[index]);
        }
        return text;
    }

    std::optional<origo::rhi::AdapterUuid> ParseUuid(std::string_view text)
    {
        if (text.size() != 36)
        {
            return {};
        }
        origo::rhi::AdapterUuid uuid{};
        size_t offset = 0;
        for (auto& byte : uuid)
        {
            if (offset == 8 || offset == 13 || offset == 18 || offset == 23)
            {
                if (text[offset++] != '-')
                {
                    return {};
                }
            }
            const char* start = text.data() + offset;
            const auto [end, error] = std::from_chars(start, start + 2, byte, 16);
            if (error != std::errc{} || end != start + 2)
            {
                return {};
            }
            offset += 2;
        }
        return uuid;
    }

    int PrintError(const origo::rhi::RhiError& error)
    {
        std::cerr << error.operation << ": " << error.message;
        if (error.backendCode)
        {
            std::cerr << " (VkResult " << *error.backendCode << ')';
        }
        std::cerr << '\n';
        return 1;
    }

    void PrintAdapter(const origo::rhi::AdapterInfo& adapter)
    {
        std::cout << "\nName: " << adapter.name
                  << "\nDevice UUID: " << FormatUuid(adapter.deviceUuid)
                  << "\nVulkan API: " << FormatVersion(adapter.apiVersion)
                  << "\nDriver version (raw): " << adapter.driverVersion
                  << "\nGraphics queue family: ";
        if (adapter.graphicsQueueFamilyIndex)
        {
            std::cout << *adapter.graphicsQueueFamilyIndex;
        }
        else
        {
            std::cout << "none";
        }
        std::cout << '\n';
    }

    int ListAdapters()
    {
        const auto result = origo::rhi::EnumerateAdapters();
        if (const auto* error = std::get_if<origo::rhi::RhiError>(&result))
        {
            return PrintError(*error);
        }
        const auto& list = std::get<origo::rhi::AdapterList>(result);
        std::cout << "Vulkan loader: " << FormatVersion(list.loaderVersion)
                  << "\nAdapters: " << list.adapters.size() << '\n';
        for (const auto& adapter : list.adapters)
        {
            PrintAdapter(adapter);
        }
        return 0;
    }

    int CheckRedFrame(origo::rhi::OffscreenDevice& device)
    {
        const auto result = device.ClearAndReadBack({1.0f, 0.0f, 0.0f, 1.0f});
        if (const auto* error = std::get_if<origo::rhi::RhiError>(&result))
        {
            return PrintError(*error);
        }
        const auto& frame = std::get<origo::rhi::OffscreenReadback>(result);
        constexpr origo::rhi::OffscreenReadback::Pixel kRed{255, 0, 0, 255};
        for (size_t index = 0; index < frame.pixels.size(); ++index)
        {
            const auto& pixel = frame.pixels[index];
            if (pixel != kRed)
            {
                std::cerr << std::format(
                    "Red readback mismatch at ({}, {}): expected [255, 0, 0, 255], "
                    "got [{}, {}, {}, {}] at graphics timeline {}\n",
                    index % frame.kWidth, index / frame.kWidth, pixel[0], pixel[1], pixel[2],
                    pixel[3], frame.graphicsTimelineValue);
                return 1;
            }
        }
        std::cout << std::format(
            "Red readback: {}/{} pixels match [255, 0, 0, 255] ({}x{}, graphics timeline {})\n",
            frame.pixels.size(), frame.pixels.size(), frame.kWidth, frame.kHeight,
            frame.graphicsTimelineValue);
        return 0;
    }

    int RunOffscreen(std::optional<origo::rhi::AdapterUuid> requested, bool clearRed)
    {
        auto result = origo::rhi::OffscreenDevice::Create(requested);
        std::cout << "Step 0 offscreen initialization\nRequested adapter: "
                  << (requested ? FormatUuid(*requested) : "auto") << '\n';
        for (const auto& candidate : result.candidates)
        {
            std::cout << "Candidate: " << FormatUuid(candidate.adapter.deviceUuid) << " ("
                      << candidate.adapter.name << ")\n";
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "  Rejected: " << reason << '\n';
            }
        }
        if (const auto* error = std::get_if<origo::rhi::RhiError>(&result.outcome))
        {
            return PrintError(*error);
        }
        auto& device = std::get<origo::rhi::OffscreenDevice>(result.outcome);
        std::cout << "Selected adapter:";
        PrintAdapter(device.GetAdapterInfo());
        std::cout << "Target format: RGBA8_UNORM\n"
                     "Readback buffer: compatible host-visible memory\n"
                     "Enabled features: timelineSemaphore, synchronization2, dynamicRendering\n"
                     "Graphics queue: acquired (index 0)\n"
                     "Renderer features (mesh/task, bindless, AS, RayQuery): not checked\n";
        return clearRed ? CheckRedFrame(device) : 0;
    }
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--list-adapters")
    {
        return ListAdapters();
    }
    std::optional<origo::rhi::AdapterUuid> requested;
    bool clearRed = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        if (arg == "--clear-red" && !clearRed)
        {
            clearRed = true;
        }
        else if (arg == "--adapter" && !requested && i + 1 < argc)
        {
            requested = ParseUuid(argv[++i]);
            if (!requested)
            {
                std::cerr << "Invalid adapter UUID (expected 8-4-4-4-12 hexadecimal digits).\n";
                return 2;
            }
        }
        else
        {
            std::cerr
                << "Usage: origo-sandbox --list-adapters | [--clear-red] [--adapter <uuid>]\n";
            return 2;
        }
    }
    return RunOffscreen(requested, clearRed);
}
