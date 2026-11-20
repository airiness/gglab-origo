#include "ClearCapture.h"
#include "CommandLine.h"
#include "ExitCode.h"
#include "WindowHost.h"
#include "tests/WindowTests.h"

#include <origo/core/Platform.h>

#include <iostream>

namespace
{
    using origo::sandbox::ExitCode;
    using origo::sandbox::FormatUuid;
    using origo::sandbox::FormatVersion;

    ExitCode PrintError(const origo::rhi::RhiError& error)
    {
        std::cerr << error.operation << ": " << error.message;
        if (error.backendCode)
        {
            std::cerr << " (VkResult " << *error.backendCode << ')';
        }
        std::cerr << '\n';
        return ExitCode::Failure;
    }

    void PrintAdapter(const origo::rhi::AdapterInfo& adapter)
    {
        std::cout << "\nName: " << adapter.name
                  << "\nDevice UUID: " << FormatUuid(adapter.deviceUuid)
                  << "\nVulkan API: " << FormatVersion(adapter.apiVersion)
                  << "\nDriver version (raw): " << adapter.driverVersion;
        if (adapter.driver)
        {
            std::cout << "\nDriver: " << adapter.driver->name << " (" << adapter.driver->info
                      << ')';
        }
        std::cout << "\nGraphics queue family: ";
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

    ExitCode ListAdapters()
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
        return ExitCode::Success;
    }

    ExitCode RunOffscreen(const origo::sandbox::OffscreenOptions& options)
    {
        const auto& requested = options.requestedAdapter;
        const auto* capture = std::get_if<origo::sandbox::ClearPair>(&options.action);
        auto result = origo::rhi::OffscreenDevice::Create(requested);
        std::cout << "Offscreen initialization\nRequested adapter: "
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
            if (capture)
            {
                origo::sandbox::ReportCaptureError(*error);
            }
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
        if (capture)
        {
            return origo::sandbox::CaptureFrames(device, *capture);
        }
        return ExitCode::Success;
    }

    ExitCode Run(int argc, char** argv)
    {
        const auto parsed = origo::sandbox::ParseCommandLine(argc, argv);
        if (const auto* error = std::get_if<origo::sandbox::CommandLineError>(&parsed))
        {
            std::cerr << error->message << '\n';
            return ExitCode::InvalidArguments;
        }
        if (std::holds_alternative<origo::sandbox::ListAdaptersCommand>(parsed))
        {
            return ListAdapters();
        }
        if (const auto* window = std::get_if<origo::sandbox::WindowOptions>(&parsed))
        {
#if ORIGO_PLATFORM(WINDOWS)
            // The host runs whatever script it is given; the command line picks the test here.
            return origo::sandbox::RunWindow(*window,
                                             origo::sandbox::tests::SelectWindowTest(*window));
#else
            static_cast<void>(window);
            std::cerr << "Window mode is only available on Windows.\n";
            return ExitCode::Failure;
#endif
        }
        return RunOffscreen(std::get<origo::sandbox::OffscreenOptions>(parsed));
    }
}

int main(int argc, char** argv)
{
    return static_cast<int>(Run(argc, argv));
}
