#include "OffscreenCheck.h"
#include "SceneShaders.h"
#include "ViewerError.h"
#include "win32/ExecutableDirectory.h"

#include <origo/rhi/Instance.h>

#include <iostream>
#include <string_view>

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    namespace
    {
        using Json = nlohmann::json;
        constexpr rhi::BindlessDesc kSceneBindings{256, 8};
        constexpr int kNoAdapter = 77;

        enum class Action
        {
            Offscreen,
            ListAdapters,
            Help
        };

        struct Options
        {
            rhi::BackendKind backend =
                ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
            std::optional<Action> action;
            std::optional<rhi::AdapterRequest> adapter;
        };

        Options Parse(int argc, char** argv)
        {
            Options options;
            for (int i = 1; i < argc; ++i)
            {
                const std::string_view arg = argv[i];
                if (arg == "--backend")
                {
                    Require(++i < argc, "expected --backend vulkan|d3d12");
                    const std::string_view name = argv[i];
                    Require(name == "vulkan" || name == "d3d12", "unknown backend");
                    options.backend =
                        name == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
                }
                else if (arg == "--adapter")
                {
                    Require(++i < argc, "expected an adapter UUID or luid:<hex>");
                    options.adapter = rhi::ParseAdapterRequest(argv[i]);
                    Require(options.adapter.has_value(), "invalid adapter UUID or LUID");
                }
                else if (arg == "--offscreen-check" || arg == "--list-adapters" || arg == "--help")
                {
                    Require(!options.action, "select only one Viewer action");
                    options.action = arg == "--offscreen-check" ? Action::Offscreen
                                     : arg == "--list-adapters" ? Action::ListAdapters
                                                                : Action::Help;
                }
                else
                {
                    throw std::runtime_error(std::format("unknown option {}", arg));
                }
            }
            Require(!options.adapter || options.action == Action::Offscreen,
                    "--adapter requires --offscreen-check");
            return options;
        }

        Json DescribeAdapter(const rhi::AdapterInfo& adapter)
        {
            Json result{{"name", adapter.name}};
            if (adapter.deviceUuid)
            {
                result["uuid"] = rhi::FormatAdapterUuid(*adapter.deviceUuid);
            }
            if (adapter.deviceLuid)
            {
                result["luid"] = "luid:" + rhi::FormatAdapterLuid(*adapter.deviceLuid);
            }
            if (adapter.driver)
            {
                result["driver"] = {{"name", adapter.driver->name}, {"info", adapter.driver->info}};
            }
            for (const auto& detail : adapter.backendDetails)
            {
                result["details"][detail.key] = detail.value;
            }
            return result;
        }

        int Run(const Options& options)
        {
            if (options.action == Action::Help)
            {
                std::cout << "Usage: origo-viewer --offscreen-check [--backend vulkan|d3d12] "
                             "[--adapter <uuid|luid:hex>]\n"
                             "       origo-viewer --list-adapters [--backend vulkan|d3d12]\n";
                return 0;
            }
            Require(options.action.has_value(),
                    "the windowed Viewer is not implemented; use --offscreen-check or --help");
            auto instance = Take(rhi::Instance::Create({options.backend}));
            auto candidates = Take(instance.EnumerateAdapters({.bindless = kSceneBindings}));
            if (options.action == Action::ListAdapters)
            {
                Json results = Json::array();
                for (const auto& candidate : candidates)
                {
                    auto record = DescribeAdapter(candidate.adapter);
                    record["rejectionReasons"] = candidate.rejectionReasons;
                    results.push_back(std::move(record));
                }
                std::cout << results.dump(2) << '\n';
                return 0;
            }
            auto selection = rhi::SelectAdapters(std::move(candidates), options.adapter);
            if (selection.attempts.empty() && !options.adapter)
            {
                std::cerr << Describe(rhi::DescribeSelectionFailure(selection, "Viewer device"))
                          << '\n';
                return kNoAdapter;
            }
            auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
                selection, "Viewer device", [&](const rhi::AdapterId& id)
                { return instance.CreateDevice(id, {.bindless = kSceneBindings}); }));
            const bool vulkan = options.backend == rhi::BackendKind::Vulkan;
            const Json boot{{"event", "device"},
                            {"backend", vulkan ? "vulkan" : "d3d12"},
                            {"profile", vulkan ? "spirv_1_6" : "sm_6_6"},
                            {"binding", vulkan ? "VulkanMutableV1" : "D3d12DirectV1"},
                            {"configuration", ORIGO_VIEWER_BUILD_CONFIGURATION},
                            {"adapter", DescribeAdapter(device.GetAdapterInfo())}};
            std::cout << "ORIGO_VIEWER " << boot.dump() << std::endl;
            try
            {
                const auto shaderDirectory = GetExecutableDirectory() / "shaders" / "SceneShaders";
                const auto shaders = SceneShaders::Load(shaderDirectory);
                RunOffscreenCheck(device, shaders.GetArtifacts());
            }
            catch (...)
            {
                if (const auto error = std::move(device).Shutdown())
                {
                    std::cerr << "Viewer cleanup: " << Describe(*error) << '\n';
                }
                throw;
            }
            if (const auto error = std::move(device).Shutdown())
            {
                throw std::runtime_error(Describe(*error));
            }
            std::cout << "ORIGO_VIEWER {\"event\":\"complete\",\"status\":\"passed\"}\n";
            return 0;
        }
    }
}

int main(int argc, char** argv)
try
{
    return origo::viewer::Run(origo::viewer::Parse(argc, argv));
}
catch (const std::exception& error)
{
    std::cerr << "Origo Viewer: " << error.what() << '\n';
    return 1;
}
