#include <origo/sandbox/Run.h>

#include "AdapterDiagnostics.h"
#include "ClearCapture.h"
#include "CommandLine.h"
#include "DrawTriangle.h"
#include "ExitCode.h"
#include "WindowHost.h"

#include <origo/core/Platform.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>

#include <iostream>
#include <utility>

namespace
{
    namespace rhi = origo::rhi;
    using origo::sandbox::ExitCode;

    ExitCode PrintError(const rhi::RhiError& error)
    {
        std::cerr << rhi::FormatError(error) << '\n';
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

    ExitCode RunCapture(const origo::sandbox::CaptureOptions& options)
    {
        const auto& requested = options.requestedAdapter;
        const auto fail = [](const rhi::RhiError& error)
        {
            origo::sandbox::ReportCaptureError(error);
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
        const auto bindless = options.drawTriangle
                                  ? std::optional{origo::sandbox::kDrawTriangleBindings}
                                  : std::nullopt;
        auto enumerated = instance.EnumerateAdapters({.bindless = bindless});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return fail(*error);
        }
        auto selection = rhi::SelectAdapters(
            std::get<std::vector<rhi::AdapterCandidate>>(std::move(enumerated)), requested);
        auto outcome = rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "offscreen device", [&](const rhi::AdapterId& adapter)
            { return instance.CreateDevice(adapter, {.bindless = bindless}); });
        origo::sandbox::PrintAdapterCandidates(selection.candidates);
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
            std::cout << "Enabled features: Enhanced Barriers\n"
                         "Graphics queue: direct (index 0)\n";
            for (const auto& detail : instance.GetBackendDetails())
            {
                std::cout << detail.label << ": " << detail.value << '\n';
            }
        }
        else
        {
            std::cout << "Enabled features: timelineSemaphore, synchronization2, dynamicRendering\n"
                         "Graphics queue: acquired (index 0)\n";
        }
        if (options.drawTriangle)
        {
            std::cout << "DrawTriangle: bindless enabled\n";
        }
        const auto exitCode = [&]
        {
            using namespace origo::sandbox;
            if (!options.drawTriangle)
            {
                return CaptureFrames(instance, device, options.colors,
                                     options.readbackRowAlignment);
            }
            auto pipeline = CreateDrawTrianglePipeline(device, kCaptureFormat);
            if (const auto* error = std::get_if<rhi::RhiError>(&pipeline))
            {
                return fail(*error);
            }
            return CaptureFrames(instance, device, std::span(&kBlack, 1),
                                 options.readbackRowAlignment,
                                 std::get<rhi::OwnedGraphicsPipeline>(pipeline).GetHandle(),
                                 options.execution, options.timing);
        }();
        if (auto error = std::move(device).Shutdown())
        {
            return exitCode == ExitCode::Success ? fail(*error) : PrintError(*error);
        }
        return exitCode;
    }

    ExitCode Execute(int argc, const char* const* argv, origo::app::RunMode mode,
                     origo::app::RunResult& run)
    {
        const auto parsed = origo::sandbox::ParseCommandLine(argc, argv);
        if (const auto* error = std::get_if<origo::sandbox::CommandLineError>(&parsed))
        {
            run.error = error->message;
            std::cerr << error->message << "\nRun origo-sandbox --help for options.\n";
            return ExitCode::InvalidArguments;
        }
        if (mode == origo::app::RunMode::WindowOnly &&
            !std::holds_alternative<origo::sandbox::WindowOptions>(parsed))
        {
            run.error = "expected a Sandbox window action";
            std::cerr << run.error << '\n';
            return ExitCode::InvalidArguments;
        }
        if (std::holds_alternative<origo::sandbox::HelpCommand>(parsed))
        {
            origo::sandbox::PrintCommandLineHelp(std::cout);
            return ExitCode::Success;
        }
        if (const auto* list = std::get_if<origo::sandbox::ListAdaptersCommand>(&parsed))
        {
            return ListAdapters(list->backend);
        }
        if (const auto* window = std::get_if<origo::sandbox::WindowOptions>(&parsed))
        {
#if ORIGO_PLATFORM(WINDOWS)
            return origo::sandbox::RunWindow(*window, run);
#else
            static_cast<void>(window);
            std::cerr << "Window mode is only available on Windows.\n";
            return ExitCode::Failure;
#endif
        }
        return RunCapture(std::get<origo::sandbox::CaptureOptions>(parsed));
    }
}

namespace origo::sandbox
{
    std::string ValidateWindow(int argc, const char* const* argv)
    {
        const auto parsed = ParseCommandLine(argc, argv);
        if (const auto* error = std::get_if<CommandLineError>(&parsed))
        {
            for (int i = 1; i < argc; ++i)
            {
                const std::string_view arg = argv[i];
                if (arg == "--graph-overlay" && !ORIGO_SANDBOX_HAS_OVERLAY)
                {
                    return "Interactive Menu requires ORIGO_BUILD_SANDBOX_OVERLAY.";
                }
                if (arg == "--draw-triangle" && !kHasDrawTriangleShaders)
                {
                    return "Triangle requires the shader sample in this build.";
                }
            }
            return std::string(error->message);
        }
        return std::holds_alternative<WindowOptions>(parsed) ? ""
                                                             : "expected a Sandbox window action";
    }

    app::RunResult Run(int argc, const char* const* argv, app::RunMode mode)
    {
        app::RunResult result;
        result.exitCode = static_cast<int>(Execute(argc, argv, mode, result));
        return result;
    }
}
