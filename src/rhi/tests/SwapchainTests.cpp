#include "SwapchainCancelTests.h"
#include "SwapchainTestSupport.h"
#include "WindowLifecycle.h"

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/win32/Surface.h>
#include <origo/rhi/Swapchain.h>

#if ORIGO_RHI_HAS_D3D12
#include "D3D12PresentProbe.h"
#endif
#if ORIGO_RHI_HAS_VULKAN
#include "VulkanPresentProbe.h"
#include "VulkanWaitFaults.h"
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <iostream>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace
{
    namespace rhi = origo::rhi;
    using namespace rhi::tests;

    // Objects from another instance or an earlier enumeration are rejected before the frames.
    struct ForeignObjectTest
    {
    };

#if ORIGO_RHI_HAS_VULKAN
    using Scenario =
        std::variant<WindowCancelTest, rhi::PresentMode, ForeignObjectTest, VulkanWaitFault>;
#else
    using Scenario = std::variant<WindowCancelTest, rhi::PresentMode, ForeignObjectTest>;
#endif

    // Generations 1 and 2 each queue one present before rebuilding to generation 3.
    bool RunRebuildChainTest(WindowContext& window, HWND handle, rhi::PresentMode mode)
    {
        const bool dxgi = window.backend == rhi::BackendKind::D3D12;
        const bool resize = dxgi || mode == rhi::PresentMode::Immediate;
        // Both resizes must request distinct, nonzero client extents.
        constexpr rhi::Extent2D kResizeStep{32, 16};
        for (uint32_t generation = 1; generation <= 2; ++generation)
        {
            if (!PresentClear(window, false, true, dxgi ? generation : 0))
            {
                return false;
            }
            auto extent = kClientExtent;
            if (resize)
            {
                extent.width += kResizeStep.width * generation;
                extent.height += kResizeStep.height * generation;
                // Keep the hidden client area and the requested back buffers in sync.
                if (!SetWindowPos(handle, nullptr, 0, 0, static_cast<int>(extent.width),
                                  static_cast<int>(extent.height),
                                  SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
                {
                    std::cerr << "SetWindowPos: Win32 error " << GetLastError() << '\n';
                    return false;
                }
            }
            const auto result = window.swapchain.Rebuild(extent);
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                PrintWindowError(*error);
                return false;
            }
            if (std::get<rhi::RebuildStatus>(result) != rhi::RebuildStatus::Rebuilt)
            {
                std::cerr << "Rebuild chain test could not rebuild the swapchain.\n";
                return false;
            }
            const auto info = window.swapchain.GetInfo();
            if (info.presentMode != mode || info.generation != generation + 1 ||
                (resize && info.extent != extent))
            {
                std::cerr << "Rebuild did not publish the requested mode, generation and extent.\n";
                return false;
            }
            PrintSwapchain(info);
        }
        std::cout << "Rebuild chain test: generations 1 and 2 presented once before "
                     "rebuilding to generation 3"
                  << std::endl;
        return RunClearSequence(window, dxgi ? 3 : 0);
    }

#if ORIGO_RHI_HAS_VULKAN
    // Generation 1 queues one present before the rebuild to generation 2.
    ExitCode RunRebuildCollectionFaultTest(WindowContext& window)
    {
        if (!PresentClear(window, false, true))
        {
            return ExitCode::Failure;
        }
        ArmVulkanWaitFault(VulkanWaitFault::RetiredPresentFence);
        const auto rebuilt = window.swapchain.Rebuild(kClientExtent);
        const auto* error = std::get_if<rhi::RhiError>(&rebuilt);
        if (!error)
        {
            std::cerr << "The rebuild did not report its failed collection.\n";
            return ExitCode::Failure;
        }
        PrintWindowError(*error);
        if (error->kind != rhi::RhiErrorKind::Backend || window.swapchain.GetInfo().generation != 2)
        {
            std::cerr << "The failed collection did not keep the new generation current.\n";
            return ExitCode::Failure;
        }
        PrintSwapchain(window.swapchain.GetInfo());
        if (!RunClearSequence(window))
        {
            return ExitCode::Failure;
        }
        std::cout << "Rebuild collection test: generation 2 stayed usable after the failed "
                     "collection"
                  << std::endl;
        return ExitCode::Success;
    }

    ExitCode RunShutdownFrames(WindowContext& window)
    {
        // Leave the final submission unconfirmed so shutdown must establish its completion.
        return PresentClear(window, false, true) && PresentClear(window, true, false)
                   ? ExitCode::Success
                   : ExitCode::Failure;
    }
#endif

    struct ScenarioRunner
    {
        WindowContext& window;
        HWND handle;

        ExitCode operator()(const WindowCancelTest& cancel) const
        {
            return RunWindowCancelTest(window, cancel);
        }

        ExitCode operator()(rhi::PresentMode mode) const
        {
            return RunRebuildChainTest(window, handle, mode) ? ExitCode::Success
                                                             : ExitCode::Failure;
        }

        ExitCode operator()(ForeignObjectTest) const
        {
            return RunClearSequence(window) ? ExitCode::Success : ExitCode::Failure;
        }

#if ORIGO_RHI_HAS_VULKAN
        ExitCode operator()(VulkanWaitFault fault) const
        {
            return fault == VulkanWaitFault::RetiredPresentFence
                       ? RunRebuildCollectionFaultTest(window)
                       : RunShutdownFrames(window);
        }
#endif
    };

    struct NamedScenario
    {
        std::string_view name;
        Scenario scenario;
    };

    // The runner reads this list through --list-cases, so a configuration only offers the
    // cases it can run.
    constexpr NamedScenario kScenarios[] = {
        {"cancel-acquire-continue",
         WindowCancelTest{WindowCancelPoint::Acquired, WindowAfterCancel::Continue}},
        {"cancel-acquire-rebuild",
         WindowCancelTest{WindowCancelPoint::Acquired, WindowAfterCancel::Rebuild}},
        {"cancel-acquire-close",
         WindowCancelTest{WindowCancelPoint::Acquired, WindowAfterCancel::Close}},
        {"cancel-record-continue",
         WindowCancelTest{WindowCancelPoint::Recorded, WindowAfterCancel::Continue}},
        {"cancel-record-rebuild",
         WindowCancelTest{WindowCancelPoint::Recorded, WindowAfterCancel::Rebuild}},
        {"cancel-record-close",
         WindowCancelTest{WindowCancelPoint::Recorded, WindowAfterCancel::Close}},
        {"rebuild-chain-fifo", rhi::PresentMode::Fifo},
        {"rebuild-chain-mailbox", rhi::PresentMode::Mailbox},
        {"rebuild-chain-immediate", rhi::PresentMode::Immediate},
        {"foreign-objects", ForeignObjectTest{}},
#if ORIGO_RHI_HAS_VULKAN
        {"native-rebuild-collect-error", VulkanWaitFault::RetiredPresentFence},
        {"native-shutdown-device-lost", VulkanWaitFault::ShutdownDeviceIdle},
#endif
    };

    std::optional<Scenario> ParseScenario(std::string_view name)
    {
        const auto found = std::ranges::find(kScenarios, name, &NamedScenario::name);
        if (found == std::ranges::end(kScenarios))
        {
            return {};
        }
        return found->scenario;
    }

    // A second instance's surface and adapter, and an adapter from an earlier enumeration of
    // this instance, are all usage errors.
    bool CheckForeignObjects(rhi::Instance& instance, rhi::Surface& surface, rhi::Device& device,
                             const rhi::AdapterId& adapter, rhi::Win32WindowHandle window)
    {
        auto createdInstance =
            rhi::Instance::Create({.backend = instance.GetBackendKind(), .presentation = true});
        if (const auto* error = std::get_if<rhi::RhiError>(&createdInstance))
        {
            PrintWindowError(*error);
            return false;
        }
        auto& other = std::get<rhi::Instance>(createdInstance);
        auto createdSurface = rhi::win32::CreateSurface(other, window);
        if (const auto* error = std::get_if<rhi::RhiError>(&createdSurface))
        {
            PrintWindowError(*error);
            return false;
        }
        auto& foreign = std::get<rhi::Surface>(createdSurface);
        const auto enumerated = other.EnumerateAdapters({.surface = &foreign});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            PrintWindowError(*error);
            return false;
        }
        const auto& candidates = std::get<std::vector<rhi::AdapterCandidate>>(enumerated);
        if (candidates.empty())
        {
            std::cerr << "The second instance enumerated no adapter.\n";
            return false;
        }

        const auto rejected = [](const char* check, const auto& result)
        {
            if (IsUsageError(std::get_if<rhi::RhiError>(&result)))
            {
                return true;
            }
            std::cerr << "Foreign object test: " << check << " was not a usage error.\n";
            return false;
        };
        auto& queue = device.GetGraphicsQueue();
        if (!rejected("enumeration with a foreign surface",
                      instance.EnumerateAdapters({.surface = &foreign})) ||
            !rejected("a device on a foreign surface",
                      instance.CreateDevice(adapter, {.presentation = &foreign})) ||
            !rejected("a swapchain on a foreign surface",
                      rhi::Swapchain::Create(device, queue, foreign,
                                             {kClientExtent, rhi::PresentMode::Fifo})) ||
            !rejected("an adapter from another instance",
                      instance.CreateDevice(candidates.front().id, {.presentation = &surface})))
        {
            return false;
        }
        // A new enumeration makes the device's adapter identifier stale.
        const auto again = instance.EnumerateAdapters({.surface = &surface});
        if (const auto* error = std::get_if<rhi::RhiError>(&again))
        {
            PrintWindowError(*error);
            return false;
        }
        if (!rejected("an adapter from an earlier enumeration",
                      instance.CreateDevice(adapter, {.presentation = &surface})))
        {
            return false;
        }
        std::cout << "Foreign object test: foreign surface, foreign adapter and stale adapter "
                     "rejected"
                  << std::endl;
        return true;
    }

    ExitCode RunSwapchain(rhi::Device& device, rhi::Surface& surface, const Scenario& scenario,
                          rhi::BackendKind backend, HWND handle)
    {
#if ORIGO_RHI_HAS_VULKAN
        const auto* nativeFault = std::get_if<VulkanWaitFault>(&scenario);
        if (nativeFault && *nativeFault == VulkanWaitFault::RetiredPresentFence)
        {
            const auto& details = device.GetAdapterInfo().backendDetails;
            const auto retirement =
                std::ranges::find(details, "swapchainRetirement", &rhi::BackendDetail::key);
            if (retirement == details.end() || !retirement->value.ends_with(" present fences"))
            {
                std::cout << "Native rebuild collection requires present fences.\n";
                return ExitCode::NoAdapter;
            }
        }
#endif
        auto& queue = device.GetGraphicsQueue();
        const auto* mode = std::get_if<rhi::PresentMode>(&scenario);
#if ORIGO_RHI_HAS_D3D12
        if (backend == rhi::BackendKind::D3D12 && mode)
        {
            ObserveDxgiPresentation(device);
        }
#endif
#if ORIGO_RHI_HAS_VULKAN
        if (backend == rhi::BackendKind::Vulkan && mode && *mode == rhi::PresentMode::Immediate)
        {
            ObserveVulkanPresentation();
        }
#endif
        auto created = rhi::Swapchain::Create(
            device, queue, surface, {kClientExtent, mode ? *mode : rhi::PresentMode::Fifo});
        if (backend == rhi::BackendKind::D3D12 && mode && *mode == rhi::PresentMode::Mailbox)
        {
            if (!IsUsageError(std::get_if<rhi::RhiError>(&created)))
            {
                std::cerr << "DXGI did not reject MAILBOX as unsupported.\n";
                return ExitCode::Failure;
            }
            std::cout << "DXGI rejected MAILBOX\n";
            return ExitCode::Success;
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            PrintWindowError(*error);
            // The reader must also verify the exact reason against the observed capabilities.
            if (mode && *mode == rhi::PresentMode::Immediate &&
                error->kind == rhi::RhiErrorKind::Backend && !error->backendCode &&
                error->operation == "create swapchain")
            {
                return ExitCode::PresentModeRejected;
            }
            return ExitCode::Failure;
        }
        auto& swapchain = std::get<rhi::Swapchain>(created);
        const auto info = swapchain.GetInfo();
        PrintSwapchain(info);
        WindowContext context{queue, swapchain, backend};
        const auto status = mode && info.presentMode != *mode
                                ? ExitCode::Failure
                                : std::visit(ScenarioRunner{context, handle}, scenario);
#if ORIGO_RHI_HAS_VULKAN
        if (status == ExitCode::Success && nativeFault &&
            *nativeFault == VulkanWaitFault::ShutdownDeviceIdle)
        {
            ArmVulkanWaitFault(*nativeFault);
        }
#endif
        if (const auto error = std::move(swapchain).Shutdown())
        {
            return PrintWindowError(*error);
        }
        return status;
    }

    struct HiddenWindow
    {
        HWND handle;
        ~HiddenWindow() { DestroyWindow(handle); }
    };

    ExitCode Run(const Scenario& scenario, const std::optional<rhi::AdapterRequest>& requested,
                 rhi::BackendKind backend)
    {
        const HINSTANCE module = GetModuleHandleW(nullptr);
        const auto handle = CreateWindowExW(0, L"STATIC", L"Origo RHI swapchain test", WS_POPUP, 0,
                                            0, kClientExtent.width, kClientExtent.height, nullptr,
                                            nullptr, module, nullptr);
        if (!handle)
        {
            std::cerr << "CreateWindowExW: Win32 error " << GetLastError() << '\n';
            return ExitCode::Failure;
        }
        const HiddenWindow window{handle};
        auto created = rhi::Instance::Create({.backend = backend, .presentation = true});
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return PrintWindowError(*error);
        }
        auto& instance = std::get<rhi::Instance>(created);
        auto target = rhi::win32::CreateSurface(instance, {window.handle, module});
        if (const auto* error = std::get_if<rhi::RhiError>(&target))
        {
            return PrintWindowError(*error);
        }
        auto& surface = std::get<rhi::Surface>(target);
        auto enumerated = instance.EnumerateAdapters({.surface = &surface});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return PrintWindowError(*error);
        }
        auto selection = rhi::SelectAdapters(
            std::get<std::vector<rhi::AdapterCandidate>>(std::move(enumerated)), requested);
        if (selection.attempts.empty() && !requested)
        {
            std::cerr << "No eligible presentation adapter.\n";
            return ExitCode::NoAdapter;
        }
        rhi::AdapterId adapter;
        auto result = rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "window test device",
            [&](const rhi::AdapterId& id)
            {
                adapter = id;
                return instance.CreateDevice(id, {.presentation = &surface});
            });
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            return PrintWindowError(*error);
        }
        auto& device = std::get<rhi::Device>(result);
        PrintAdapter(instance, device.GetAdapterInfo());
        const bool foreignRejected =
            !std::holds_alternative<ForeignObjectTest>(scenario) ||
            CheckForeignObjects(instance, surface, device, adapter, {window.handle, module});
        const auto status = foreignRejected
                                ? RunSwapchain(device, surface, scenario, backend, handle)
                                : ExitCode::Failure;
        if (const auto error = std::move(device).Shutdown())
        {
            return PrintWindowError(*error);
        }
        return status;
    }
}

int main(int argc, char** argv)
{
#if ORIGO_RHI_HAS_D3D12
    if (argc == 2 && std::string_view(argv[1]) == "--check-dxgi-presentation")
    {
        return static_cast<int>(CheckDxgiPresentation() ? ExitCode::Success : ExitCode::Failure);
    }
#endif
    if (argc == 2 && std::string_view(argv[1]) == "--list-cases")
    {
        for (const auto& [name, scenario] : kScenarios)
        {
            std::cout << name << '\n';
        }
        return static_cast<int>(ExitCode::Success);
    }
    if (argc < 2 || argc % 2)
    {
        std::cerr
            << "Usage: origo-rhi-swapchain-tests <case>|--window [--adapter <uuid>|luid:<hex>] "
               "[--backend vulkan|d3d12]\n"
               "       origo-rhi-swapchain-tests --list-cases\n";
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    const auto scenario = ParseScenario(argv[1]);
    if (!scenario && std::string_view(argv[1]) != "--window")
    {
        std::cerr << "Unknown swapchain test case: " << argv[1] << '\n';
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    std::optional<rhi::AdapterRequest> adapter;
    auto backend = ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
    bool backendSet = false;
    std::string_view desktop;
    for (int i = 2; i < argc; i += 2)
    {
        const std::string_view argument = argv[i];
        const std::string_view value = argv[i + 1];
        if (!scenario && argument == "--desktop" && desktop.empty() && !value.empty())
        {
            desktop = value;
            continue;
        }
        if (argument == "--adapter" && !adapter && (adapter = rhi::ParseAdapterRequest(value)))
        {
            continue;
        }
        if (argument == "--backend" && !backendSet && (value == "vulkan" || value == "d3d12"))
        {
            backend = value == "d3d12" ? rhi::BackendKind::D3D12 : rhi::BackendKind::Vulkan;
            backendSet = true;
            continue;
        }
        std::cerr << "Invalid option or value: " << argument << ' ' << value << '\n';
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    if (!scenario)
    {
        return RunWindow(backend, adapter, desktop);
    }
#if ORIGO_RHI_HAS_VULKAN
    if (backend == rhi::BackendKind::D3D12 && std::holds_alternative<VulkanWaitFault>(*scenario))
    {
        std::cerr << "The scenario requires Vulkan.\n";
        return static_cast<int>(ExitCode::InvalidArguments);
    }
#endif
    return static_cast<int>(Run(*scenario, adapter, backend));
}
