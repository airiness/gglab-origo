#include "ClearCapture.h"
#include "CommandLine.h"
#include "ExitCode.h"
#include "WindowHost.h"

#include <origo/core/Platform.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <iostream>
#include <utility>

namespace
{
    namespace rhi = origo::rhi;
    using origo::sandbox::ExitCode;
    using origo::sandbox::FormatAdapterIdentity;

    ExitCode PrintError(const rhi::RhiError& error)
    {
        std::cerr << error.operation << ": " << error.message;
        if (error.backendCode)
        {
            std::cerr << " (" << error.backendCode->text << ')';
        }
        std::cerr << '\n';
        return ExitCode::Failure;
    }

    void PrintAdapter(const rhi::AdapterInfo& adapter)
    {
        std::cout << "\nName: " << adapter.name;
        if (adapter.deviceUuid)
        {
            std::cout << "\nDevice UUID: " << rhi::FormatAdapterUuid(*adapter.deviceUuid);
        }
        if (adapter.deviceLuid)
        {
            std::cout << "\nDevice LUID: " << rhi::FormatAdapterLuid(*adapter.deviceLuid);
        }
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

    ExitCode ListAdapters(rhi::BackendKind backend)
    {
        auto created = rhi::Instance::Create({.backend = backend});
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
        std::cout << "Backend: " << origo::sandbox::FormatBackend(backend) << '\n';
        for (const auto& detail : instance.GetBackendDetails())
        {
            std::cout << detail.label << ": " << detail.value << '\n';
        }
        std::cout << "Adapters: " << candidates.size() << '\n';
        for (const auto& candidate : candidates)
        {
            PrintAdapter(candidate.adapter);
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "Rejected: " << reason << '\n';
            }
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
                  << (requested ? rhi::FormatAdapterRequest(*requested) : "auto") << '\n';
        // The instance is declared before the device, so it outlives the device.
        auto created = rhi::Instance::Create({.backend = options.backend});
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
            std::cout << "Candidate: " << FormatAdapterIdentity(candidate.adapter) << " ("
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
        std::cout << "Target format: RGBA8_UNORM\n";
        if (instance.GetBackendKind() == rhi::BackendKind::D3D12)
        {
            std::cout << "Readback buffer: D3D12 READBACK heap\n"
                         "Enabled features: Enhanced Barriers\n"
                         "Graphics queue: direct (index 0)\n";
            for (const auto& detail : instance.GetBackendDetails())
            {
                std::cout << detail.label << ": " << detail.value << '\n';
            }
        }
        else
        {
            std::cout << "Readback buffer: compatible host-visible memory\n"
                         "Enabled features: timelineSemaphore, synchronization2, dynamicRendering\n"
                         "Graphics queue: acquired (index 0)\n";
        }
        std::cout << "Renderer features (mesh/task, bindless, AS, RayQuery): not checked\n";
        const auto exitCode = capture ? origo::sandbox::CaptureFrames(instance, device, *capture,
                                                                      options.readbackRowAlignment)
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
        if (std::holds_alternative<origo::sandbox::HelpCommand>(parsed))
        {
            origo::sandbox::PrintCommandLineHelp(std::cout);
            return ExitCode::Success;
        }
        if (const auto* error = std::get_if<origo::sandbox::CommandLineError>(&parsed))
        {
            std::cerr << error->message << "\nRun origo-sandbox --help for options.\n";
            return ExitCode::InvalidArguments;
        }
        if (const auto* list = std::get_if<origo::sandbox::ListAdaptersCommand>(&parsed))
        {
            return ListAdapters(list->backend);
        }
        if (const auto* window = std::get_if<origo::sandbox::WindowOptions>(&parsed))
        {
#if ORIGO_PLATFORM(WINDOWS)
            return origo::sandbox::RunWindow(*window);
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
