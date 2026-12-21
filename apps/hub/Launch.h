#pragma once

#include <origo/app/Run.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <cstdint>
#include <filesystem>
#include <functional>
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

    enum class WorkMode
    {
        None,
        Statistics,
        Detailed
    };

    using QuitQuery = std::function<bool()>;

    struct Request
    {
        Choice choice = Choice::Courtyard;
        rhi::BackendKind backend =
            ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
        std::optional<rhi::AdapterRequest> adapter;
        std::optional<double> animationTime;
        bool diagnostics = false;
        WorkMode work = WorkMode::None;
        std::optional<uint32_t> workCapacity;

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
        [[nodiscard]] static const char* ExecutableName(Choice choice);
        Request request;
        std::vector<std::string> arguments;

        [[nodiscard]] std::string Error() const;
        [[nodiscard]] app::RunResult Run(const QuitQuery& consumeQuit) const;
        [[nodiscard]] std::string CopyText(const std::filesystem::path& directory) const;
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
    [[nodiscard]] std::string ValidateLaunch(const Command& command,
                                             const std::optional<Adapters>& adapters);
}
