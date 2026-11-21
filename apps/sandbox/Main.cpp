#include "ClearCapture.h"
#include "CommandLine.h"
#include "ExitCode.h"
#include "WindowHost.h"
#include "tests/WindowTests.h"

#include <origo/core/Platform.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <iostream>
#include <utility>

namespace
{
    namespace rhi = origo::rhi;
    using origo::sandbox::ExitCode;
    using origo::sandbox::FormatLuid;
    using origo::sandbox::FormatUuid;
    using origo::sandbox::FormatVersion;

    ExitCode PrintError(const rhi::RhiError& error)
    {
        std::cerr << error.operation << ": " << error.message;
        if (error.backendCode)
        {
            std::cerr << " (VkResult " << *error.backendCode << ')';
        }
        std::cerr << '\n';
        return ExitCode::Failure;
    }

    void PrintAdapter(const rhi::AdapterInfo& adapter)
    {
        std::cout << "\nName: " << adapter.name
                  << "\nDevice UUID: " << FormatUuid(adapter.deviceUuid);
        if (adapter.deviceLuid)
        {
            std::cout << "\nDevice LUID: " << FormatLuid(*adapter.deviceLuid);
        }
        std::cout << "\nVulkan API: " << FormatVersion(adapter.apiVersion);
        if (adapter.driver)
        {
            std::cout << "\nDriver: " << adapter.driver->name << " (" << adapter.driver->info
                      << ')';
        }
        for (const auto& detail : adapter.backendDetails)
        {
            std::cout << '\n' << detail.label << ": " << detail.value;
        }
        std::cout << '\n';
    }

    ExitCode ListAdapters()
    {
        auto created = rhi::Instance::Create();
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return PrintError(*error);
        }
        auto& instance = std::get<rhi::Instance>(created);
        const auto enumerated = instance.EnumerateAdapters();
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return PrintError(*error);
        }
        const auto& candidates = std::get<std::vector<rhi::AdapterCandidate>>(enumerated);
        std::cout << "Vulkan loader: " << FormatVersion(instance.GetLoaderVersion())
                  << "\nAdapters: " << candidates.size() << '\n';
        for (const auto& candidate : candidates)
        {
            PrintAdapter(candidate.adapter);
        }
        return ExitCode::Success;
    }

    ExitCode RunOffscreen(const origo::sandbox::OffscreenOptions& options)
    {
        const auto& requested = options.requestedAdapter;
        const auto* capture = std::get_if<origo::sandbox::ClearPair>(&options.action);
        const auto fail = [capture](const rhi::RhiError& error)
        {
            if (capture)
            {
                origo::sandbox::ReportCaptureError(error);
            }
            return PrintError(error);
        };
        std::cout << "Offscreen initialization\nRequested adapter: "
                  << (requested ? FormatUuid(*requested) : "auto") << '\n';
        // The instance is declared before the device, so it outlives the device.
        auto created = rhi::Instance::Create();
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return fail(*error);
        }
        auto& instance = std::get<rhi::Instance>(created);
        constexpr auto target = origo::sandbox::kCaptureTarget;
        auto enumerated = instance.EnumerateAdapters({.colorReadback = target});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return fail(*error);
        }
        auto selection = rhi::SelectAdapters(
            std::get<std::vector<rhi::AdapterCandidate>>(std::move(enumerated)), requested);
        auto outcome = rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "offscreen device", [&](const rhi::AdapterId& adapter)
            { return instance.CreateDevice(adapter, {.colorReadback = target}); });
        for (const auto& candidate : selection.candidates)
        {
            std::cout << "Candidate: " << FormatUuid(candidate.adapter.deviceUuid) << " ("
                      << candidate.adapter.name << ")\n";
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "  Rejected: " << reason << '\n';
            }
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&outcome))
        {
            return fail(*error);
        }
        auto& device = std::get<rhi::Device>(outcome);
        std::cout << "Selected adapter:";
        PrintAdapter(device.GetAdapterInfo());
        std::cout << "Target format: RGBA8_UNORM\n"
                     "Readback buffer: compatible host-visible memory\n"
                     "Enabled features: timelineSemaphore, synchronization2, dynamicRendering\n"
                     "Graphics queue: acquired (index 0)\n"
                     "Renderer features (mesh/task, bindless, AS, RayQuery): not checked\n";
        const auto exitCode =
            capture ? origo::sandbox::CaptureFrames(device, *capture, options.readbackRowAlignment)
                    : ExitCode::Success;
        if (auto error = std::move(device).Shutdown())
        {
            return exitCode == ExitCode::Success ? fail(*error) : PrintError(*error);
        }
        return exitCode;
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
