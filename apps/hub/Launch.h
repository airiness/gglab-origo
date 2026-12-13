#pragma once

#include <origo/app/Run.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace origo::hub
{
    enum class Choice
    {
        Courtyard,
        Overview,
        Reverse,
        ReverseEdited,
        Fixture,
        Clear,
        Triangle,
        Menu,
        List,
        Interactive,
        Watch
    };

    struct Request
    {
        Choice choice = Choice::Courtyard;
        rhi::BackendKind backend =
            ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
        std::optional<rhi::AdapterRequest> adapter;
        std::optional<double> animationTime;
        bool diagnostics = false;

        bool operator==(const Request&) const = default;
    };

    [[nodiscard]] bool IsConsole(Choice choice);
    [[nodiscard]] const char* ApplicationName(Choice choice);
    [[nodiscard]] bool IsViewer(Choice choice);
    [[nodiscard]] bool IsShot(Choice choice);
    [[nodiscard]] const char* Title(Choice choice);
    [[nodiscard]] const char* BackendName(rhi::BackendKind backend);
    [[nodiscard]] bool Available(rhi::BackendKind backend);

    // Window entry points consume the exported arguments. Console tasks use the typed
    // request directly and export an equivalent standalone Hub invocation.
    struct Command
    {
        Request request;
        std::vector<std::string> arguments;

        [[nodiscard]] std::string Error() const;
        [[nodiscard]] app::RunResult Run() const;
        [[nodiscard]] std::string PowerShell(const std::filesystem::path& directory) const;
        [[nodiscard]] std::string Preview() const;
    };
    [[nodiscard]] Command MakeCommand(const Request& request, bool background = false);

    // No AdapterId survives the temporary enumeration instance.
    struct AdapterPreview
    {
        std::string name;
        std::optional<rhi::AdapterUuid> uuid;
        std::optional<rhi::AdapterLuid> luid;
        std::string diagnostic;
    };
    struct Adapters
    {
        std::vector<AdapterPreview> entries;
        std::string error;

        [[nodiscard]] const AdapterPreview* Match(const rhi::AdapterRequest& id) const;
        [[nodiscard]] std::optional<rhi::AdapterRequest> Identity(const AdapterPreview& item) const;
    };
    [[nodiscard]] Adapters QueryAdapters(rhi::BackendKind backend);
}
