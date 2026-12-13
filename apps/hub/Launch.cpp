#include "Launch.h"

#include "Console.h"

#include <origo/rhi/RhiError.h>
#include <origo/sandbox/Run.h>
#include <origo/viewer/Run.h>

#include <format>
#include <stdexcept>

namespace origo::hub
{
    namespace
    {
        std::vector<const char*> Pointers(const std::vector<std::string>& args)
        {
            std::vector<const char*> pointers;
            for (const auto& arg : args)
            {
                pointers.push_back(arg.c_str());
            }
            return pointers;
        }

        std::string Quote(const std::string& text)
        {
            std::string result = "'";
            for (const char ch : text)
            {
                result += ch;
                if (ch == '\'')
                {
                    result += ch;
                }
            }
            return result + "'";
        }
    }

    bool IsConsole(Choice choice)
    {
        return choice == Choice::List || choice == Choice::Interactive || choice == Choice::Watch;
    }

    const char* ApplicationName(Choice choice)
    {
        return IsConsole(choice) ? "Console" : IsViewer(choice) ? "Viewer" : "Sandbox";
    }

    bool IsShot(Choice choice)
    {
        return choice == Choice::Overview || choice == Choice::Reverse ||
               choice == Choice::ReverseEdited;
    }

    bool IsViewer(Choice choice)
    {
        return choice == Choice::Courtyard || choice == Choice::Fixture || IsShot(choice);
    }

    const char* Title(Choice choice)
    {
        switch (choice)
        {
        case Choice::Courtyard:
            return "Courtyard";
        case Choice::Overview:
            return "Overview";
        case Choice::Reverse:
            return "Reverse";
        case Choice::ReverseEdited:
            return "Reverse Edited";
        case Choice::Fixture:
            return "Raster Fixture";
        case Choice::Clear:
            return "Clear";
        case Choice::Triangle:
            return "Triangle";
        case Choice::Menu:
            return "Interactive Menu";
        case Choice::List:
            return "List adapters";
        case Choice::Interactive:
            return "Interactive";
        case Choice::Watch:
            return "Watch adapters";
        }
        throw std::logic_error("Unknown Hub choice");
    }

    const char* BackendName(rhi::BackendKind backend)
    {
        return backend == rhi::BackendKind::Vulkan ? "Vulkan" : "D3D12";
    }

    bool Available(rhi::BackendKind backend)
    {
        return backend == rhi::BackendKind::Vulkan ? ORIGO_RHI_HAS_VULKAN : ORIGO_RHI_HAS_D3D12;
    }

    Command MakeCommand(const Request& request, bool background)
    {
        const bool viewer = IsViewer(request.choice);
        Command command{request,
                        {IsConsole(request.choice) ? "origo-hub.exe"
                         : viewer                  ? "origo-viewer.exe"
                                                   : "origo-sandbox.exe",
                         "--backend",
                         request.backend == rhi::BackendKind::Vulkan ? "vulkan" : "d3d12"}};
        auto& args = command.arguments;
        if (request.adapter)
        {
            args.insert(args.end(), {"--adapter", rhi::FormatAdapterRequest(*request.adapter)});
        }
        switch (request.choice)
        {
        case Choice::Courtyard:
            args.emplace_back("--courtyard");
            if (request.animationTime)
            {
                args.insert(args.end(),
                            {"--animation-time", std::format("{}", *request.animationTime)});
            }
            break;
        case Choice::Overview:
        case Choice::Reverse:
        case Choice::ReverseEdited:
            args.insert(args.end(), {"--courtyard-shot",
                                     request.choice == Choice::Overview  ? "overview"
                                     : request.choice == Choice::Reverse ? "reverse"
                                                                         : "reverse-edited"});
            break;
        case Choice::Fixture:
            args.emplace_back("--raster-fixture");
            break;
        case Choice::List:
        case Choice::Interactive:
        case Choice::Watch:
            args.insert(args.end(), {"--console", ConsoleMode(request.choice)});
            return command;
        case Choice::Clear:
            break;
        case Choice::Triangle:
            args.emplace_back("--draw-triangle");
            break;
        case Choice::Menu:
            args.emplace_back("--graph-overlay");
            break;
        }
        if (viewer && (request.diagnostics || background))
        {
            args.emplace_back("--window-diagnostics");
        }
        if (!viewer && background)
        {
            args.emplace_back("--background");
        }
        return command;
    }

    std::string Command::Error() const
    {
        if (IsConsole(request.choice))
        {
            return Available(request.backend) ? "" : "Console backend unavailable";
        }
        const auto argv = Pointers(arguments);
        const int argc = static_cast<int>(argv.size());
        return IsViewer(request.choice) ? viewer::ValidateWindow(argc, argv.data())
                                        : sandbox::ValidateWindow(argc, argv.data());
    }

    app::RunResult Command::Run() const
    {
        if (IsConsole(request.choice))
        {
            return RunConsole(request);
        }
        const auto argv = Pointers(arguments);
        const int argc = static_cast<int>(argv.size());
        return IsViewer(request.choice) ? viewer::Run(argc, argv.data(), app::RunMode::WindowOnly)
                                        : sandbox::Run(argc, argv.data(), app::RunMode::WindowOnly);
    }

    std::string Command::Preview() const
    {
        std::string result;
        for (const auto& arg : arguments)
        {
            if (!result.empty())
            {
                result += ' ';
            }
            result += arg;
        }
        return result;
    }

    std::string Command::PowerShell(const std::filesystem::path& directory) const
    {
        const auto path = (directory / arguments.front()).generic_u8string();
        std::string result = "& " + Quote(std::string(path.begin(), path.end()));
        for (size_t i = 1; i < arguments.size(); ++i)
        {
            result += " " + Quote(arguments[i]);
        }
        return result;
    }

    const AdapterPreview* Adapters::Match(const rhi::AdapterRequest& id) const
    {
        const AdapterPreview* found = nullptr;
        for (const auto& item : entries)
        {
            if ((item.uuid && id == rhi::AdapterRequest(*item.uuid)) ||
                (item.luid && id == rhi::AdapterRequest(*item.luid)))
            {
                if (found)
                {
                    return nullptr;
                }
                found = &item;
            }
        }
        return found;
    }

    std::optional<rhi::AdapterRequest> Adapters::Identity(const AdapterPreview& item) const
    {
        // Prefer a unique UUID across reboots. Windows assigns fresh LUIDs at boot.
        if (item.uuid && Match(*item.uuid))
        {
            return *item.uuid;
        }
        if (item.luid && Match(*item.luid))
        {
            return *item.luid;
        }
        return {};
    }

    Adapters QueryAdapters(rhi::BackendKind backend)
    {
        Adapters result;
        auto created = rhi::Instance::Create({backend});
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            result.error = rhi::FormatError(*error);
            return result;
        }
        auto candidates = std::get<rhi::Instance>(created).EnumerateAdapters();
        if (const auto* error = std::get_if<rhi::RhiError>(&candidates))
        {
            result.error = rhi::FormatError(*error);
            return result;
        }
        for (const auto& candidate : std::get<std::vector<rhi::AdapterCandidate>>(candidates))
        {
            const auto& info = candidate.adapter;
            result.entries.push_back(
                {info.name, info.deviceUuid, info.deviceLuid,
                 candidate.rejectionReasons.empty() ? "" : candidate.rejectionReasons.front()});
        }
        return result;
    }
}
