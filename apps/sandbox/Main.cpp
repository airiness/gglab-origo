#include <origo/rhi/AdapterInfo.h>

#include <format>
#include <iostream>
#include <string_view>

namespace
{
    std::string FormatVersion(origo::rhi::ApiVersion version)
    {
        return std::format("{}.{}.{}", version.major, version.minor, version.patch);
    }

    std::string FormatUuid(const std::array<uint8_t, 16>& uuid)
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
}

int main(int argc, char** argv)
{
    if (argc != 2 || std::string_view(argv[1]) != "--list-adapters")
    {
        std::cerr << "Usage: origo-sandbox --list-adapters\n";
        return 2;
    }

    const auto result = origo::rhi::EnumerateAdapters();
    if (const auto* error = std::get_if<origo::rhi::AdapterEnumerationError>(&result))
    {
        std::cerr << error->operation << ": " << error->message;
        if (error->backendCode)
        {
            std::cerr << " (VkResult " << *error->backendCode << ')';
        }
        std::cerr << '\n';
        return 1;
    }

    const auto& list = std::get<origo::rhi::AdapterList>(result);
    std::cout << "Vulkan loader: " << FormatVersion(list.loaderVersion)
              << "\nAdapters: " << list.adapters.size() << '\n';
    for (const auto& adapter : list.adapters)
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
    return 0;
}
