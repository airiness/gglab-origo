#include "WindowHost.h"

#include "ClearCapture.h"
#include "CommandLine.h"

#include <origo/rhi/WindowDevice.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>

namespace origo::sandbox
{
    namespace
    {
        constexpr wchar_t kWindowClass[] = L"OrigoSandboxWindow";
        constexpr wchar_t kWindowTitle[] = L"Origo Step 0 - Window Clear";
        constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;
        constexpr DWORD kRedHoldMs = 1000;
        constexpr DWORD kRetryMs = 16;
        constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
        constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};

        struct WindowEvents
        {
            // Remember a minimize even if restore arrives in the same message pump.
            bool restoreNeedsRebuild = false;
            uint64_t sizeVersion = 0;
        };

        LRESULT CALLBACK HandleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
        {
            if (message == WM_NCCREATE)
            {
                const auto* created = reinterpret_cast<const CREATESTRUCTW*>(lparam);
                SetWindowLongPtrW(window, GWLP_USERDATA,
                                  reinterpret_cast<LONG_PTR>(created->lpCreateParams));
            }
            if (message == WM_SIZE)
            {
                auto* events =
                    reinterpret_cast<WindowEvents*>(GetWindowLongPtrW(window, GWLP_USERDATA));
                if (events)
                {
                    ++events->sizeVersion;
                    events->restoreNeedsRebuild |= wparam == SIZE_MINIMIZED;
                }
            }
            if (message == WM_CLOSE || (message == WM_KEYDOWN && wparam == VK_ESCAPE))
            {
                // Keep the HWND alive until the host has torn down its swapchain and surface.
                if (message == WM_CLOSE)
                {
                    std::cout << "Window close requested: WM_CLOSE" << std::endl;
                }
                PostQuitMessage(0);
                return 0;
            }
            return DefWindowProcW(window, message, wparam, lparam);
        }

        struct WindowOwner
        {
            HWND handle;

            ~WindowOwner() { DestroyWindow(handle); }
        };

        bool PumpMessages()
        {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                if (message.message == WM_QUIT)
                {
                    return false;
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            return true;
        }

        bool WaitForMessages(DWORD timeoutMs)
        {
            return MsgWaitForMultipleObjectsEx(0, nullptr, timeoutMs, QS_ALLINPUT,
                                               MWMO_INPUTAVAILABLE) != WAIT_FAILED;
        }

        int PrintWin32Error(std::string_view operation)
        {
            const DWORD error = GetLastError();
            std::cerr << operation << ": Win32 error " << error << '\n';
            return 1;
        }

        int PrintWindowError(const rhi::RhiError& error)
        {
            std::cerr << error.operation << ": " << error.message;
            if (error.backendCode)
            {
                std::cerr << " (VkResult " << *error.backendCode << ')';
            }
            std::cerr << '\n';
            return 1;
        }

        void PrintSwapchain(rhi::SwapchainInfo info)
        {
            std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width
                      << 'x' << info.extent.height << ", " << info.format << ", " << info.imageCount
                      << " images, FIFO; " << info.retiredGenerationCount
                      << " old generations pending" << std::endl;
        }

        void PrintAcquired(rhi::AcquiredWindowImage image)
        {
            std::cout << "Acquired window image: acquisition " << image.acquisitionId
                      << ", generation " << image.generation << ", image " << image.imageIndex
                      << std::endl;
        }

        std::variant<rhi::WindowFrame, rhi::RhiError>
        CancelAndReport(rhi::WindowDevice& device, rhi::AcquiredWindowImage image)
        {
            auto result = device.CancelAcquired(image);
            if (const auto* frame = std::get_if<rhi::WindowFrame>(&result))
            {
                const auto* present = "accepted";
                if (frame->status == rhi::WindowFrameStatus::OutOfDate)
                {
                    present = "out of date";
                }
                else if (frame->status == rhi::WindowFrameStatus::Suboptimal)
                {
                    present = "suboptimal";
                }
                std::cout << "cleanup: acquisition " << image.acquisitionId << ", generation "
                          << image.generation << ", image " << image.imageIndex
                          << ", graphics timeline " << frame->graphicsTimelineValue << ", present "
                          << present << std::endl;
            }
            return result;
        }

        std::variant<uint64_t, rhi::RhiError> RecordOrCancel(rhi::WindowDevice& device,
                                                             rhi::AcquiredWindowImage image,
                                                             const ClearColor& color)
        {
            auto recorded = device.RecordClear(image, color);
            if (std::holds_alternative<rhi::RhiError>(recorded))
            {
                const auto cancelled = CancelAndReport(device, image);
                if (const auto* cleanupError = std::get_if<rhi::RhiError>(&cancelled))
                {
                    PrintWindowError(*cleanupError);
                }
            }
            return recorded;
        }

        enum class WindowFrameAction
        {
            Present,
            Rebuild,
            Close
        };

        WindowFrameAction CheckFrameEvents(const WindowEvents& events, uint64_t sizeVersion)
        {
            if (!PumpMessages())
            {
                return WindowFrameAction::Close;
            }
            return events.sizeVersion == sizeVersion ? WindowFrameAction::Present
                                                     : WindowFrameAction::Rebuild;
        }

        struct WindowFrameAttempt
        {
            WindowFrameAction action;
            rhi::WindowFrame frame;
        };

        std::variant<WindowFrameAttempt, rhi::RhiError>
        FinishWindowFrame(rhi::WindowDevice& device, rhi::AcquiredWindowImage image,
                          const ClearColor& color, const WindowEvents& events, uint64_t sizeVersion)
        {
            auto action = CheckFrameEvents(events, sizeVersion);
            if (action == WindowFrameAction::Present)
            {
                auto recorded = RecordOrCancel(device, image, color);
                if (auto* error = std::get_if<rhi::RhiError>(&recorded))
                {
                    return std::move(*error);
                }
                action = CheckFrameEvents(events, sizeVersion);
            }
            auto result = action == WindowFrameAction::Present ? device.SubmitAndPresent(image)
                                                               : CancelAndReport(device, image);
            if (auto* error = std::get_if<rhi::RhiError>(&result))
            {
                return std::move(*error);
            }
            return WindowFrameAttempt{action, std::get<rhi::WindowFrame>(result)};
        }

        int RunWindowCancelTest(rhi::WindowDevice& device, rhi::WindowExtent clientExtent,
                                WindowCancelTest test)
        {
            // Run past the image and frame-slot counts so command pools and fences are reused.
            const auto count = test.after == WindowAfterCancel::Continue
                                   ? 2 * device.GetSwapchainInfo().imageCount + 2
                                   : 1u;
            unsigned retries = 0;
            for (uint32_t iteration = 0; iteration < count;)
            {
                if (!PumpMessages())
                {
                    std::cerr << "Window cancellation test interrupted.\n";
                    return 1;
                }
                const auto acquired = device.AcquireImage();
                if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return PrintWindowError(*error);
                }
                if (const auto* status = std::get_if<rhi::WindowAcquireStatus>(&acquired))
                {
                    if (*status == rhi::WindowAcquireStatus::Retry && ++retries < 20)
                    {
                        continue;
                    }
                    std::cerr << "Window cancellation test could not acquire an image.\n";
                    return 1;
                }
                retries = 0;
                const auto image = std::get<rhi::AcquiredWindowImage>(acquired);
                PrintAcquired(image);
                if (!std::holds_alternative<rhi::RhiError>(device.AcquireImage()) ||
                    !std::holds_alternative<rhi::RhiError>(device.RebuildSwapchain(clientExtent)))
                {
                    std::cerr << "Outstanding image did not block acquire and rebuild.\n";
                    return 1;
                }

                // The CPU fixture depends on the reserved value, not on which batch signals it.
                // The backend tracks the command pool's GPU lifetime separately.
                struct TestRetirement
                {
                    uint64_t value;
                    std::unique_ptr<ClearColor> clearInput;
                };
                std::optional<TestRetirement> retirement;
                if (test.point == WindowCancelPoint::Recorded)
                {
                    auto clearInput = std::make_unique<ClearColor>(kRed);
                    const auto recorded = RecordOrCancel(device, image, *clearInput);
                    if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
                    {
                        return PrintWindowError(*error);
                    }
                    retirement.emplace(
                        TestRetirement{std::get<uint64_t>(recorded), std::move(clearInput)});
                    if (const auto wait = device.WaitForSubmittedGraphics(retirement->value);
                        !wait || wait->backendCode)
                    {
                        std::cerr << "Unsubmitted reservation was treated as a completion point.\n";
                        return 1;
                    }
                    std::cout << "Cancel test after record: retirement fixture queued for reserved "
                                 "timeline "
                              << retirement->value << std::endl;
                }
                else
                {
                    if (!std::holds_alternative<rhi::RhiError>(device.SubmitAndPresent(image)))
                    {
                        std::cerr << "The device allowed a clear submit without a recording.\n";
                        return 1;
                    }
                    std::cout << "Cancel test after acquire: no clear batch recorded" << std::endl;
                }

                const auto cancelled = CancelAndReport(device, image);
                if (const auto* error = std::get_if<rhi::RhiError>(&cancelled))
                {
                    return PrintWindowError(*error);
                }
                const auto& frame = std::get<rhi::WindowFrame>(cancelled);
                if ((retirement && frame.graphicsTimelineValue != retirement->value) ||
                    !std::holds_alternative<rhi::RhiError>(device.CancelAcquired(image)))
                {
                    std::cerr << "Cleanup changed the reservation or allowed a second return.\n";
                    return 1;
                }
                if (const auto error = device.WaitForSubmittedGraphics(frame.graphicsTimelineValue))
                {
                    return PrintWindowError(*error);
                }
                if (retirement)
                {
                    retirement.reset();
                    std::cout << "Retirement fixture released at graphics timeline "
                              << frame.graphicsTimelineValue << std::endl;
                }
                ++iteration;
            }

            if (test.after == WindowAfterCancel::Rebuild)
            {
                const auto rebuilt = device.RebuildSwapchain(clientExtent);
                if (const auto* error = std::get_if<rhi::RhiError>(&rebuilt))
                {
                    return PrintWindowError(*error);
                }
                if (std::get<rhi::SwapchainRebuildStatus>(rebuilt) !=
                    rhi::SwapchainRebuildStatus::Rebuilt)
                {
                    std::cerr << "Window cancellation test could not rebuild the swapchain.\n";
                    return 1;
                }
                PrintSwapchain(device.GetSwapchainInfo());
            }
            std::cout << "Window cancellation test passed: " << count << " cleanup submissions"
                      << std::endl;
            return 0;
        }

        int ReportFaultTestStop(rhi::WindowDevice& device, rhi::AcquiredWindowImage image,
                                const rhi::RhiError& error, std::string_view expectedOperation)
        {
            PrintWindowError(error);
            const auto stopped = [](const auto& result)
            {
                const auto* error = std::get_if<rhi::RhiError>(&result);
                return error && !error->backendCode &&
                       error->message == "the window presentation path has stopped";
            };
            if (error.backendCode && error.operation == expectedOperation &&
                stopped(device.AcquireImage()) && stopped(device.SubmitAndPresent(image)) &&
                stopped(device.CancelAcquired(image)))
            {
                std::cout
                    << "Fault test stopped as expected; further acquire, submit and cleanup blocked"
                    << std::endl;
            }
            return 1;
        }

        int RunWindowFaultTest(rhi::WindowDevice& device, rhi::WindowFaultTest test)
        {
            using Test = rhi::WindowFaultTest;
            for (uint64_t value = 1; value <= 2; ++value)
            {
                if (!PumpMessages())
                {
                    std::cerr << "Window fault test interrupted.\n";
                    return 1;
                }
                const auto acquired = device.AcquireImage();
                if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return PrintWindowError(*error);
                }
                const auto* image = std::get_if<rhi::AcquiredWindowImage>(&acquired);
                if (!image)
                {
                    std::cerr << "Window fault test could not acquire an image.\n";
                    return 1;
                }
                PrintAcquired(*image);
                const auto recorded = RecordOrCancel(device, *image, value == 1 ? kRed : kCyan);
                if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
                {
                    return PrintWindowError(*error);
                }
                const bool target = value == 2;
                const bool cleanup =
                    target && (test == Test::CleanupNotEnqueued || test == Test::CleanupExhausted);
                const bool expectSubmitStop =
                    target && (test == Test::DeviceLost || test == Test::CleanupExhausted);
                const bool expectWaitStop = target && test == Test::WaitExhausted;
                const auto submitted =
                    cleanup ? CancelAndReport(device, *image) : device.SubmitAndPresent(*image);
                if (const auto* error = std::get_if<rhi::RhiError>(&submitted))
                {
                    return expectSubmitStop
                               ? ReportFaultTestStop(device, *image, *error, "vkQueueSubmit2")
                               : PrintWindowError(*error);
                }
                const auto& frame = std::get<rhi::WindowFrame>(submitted);
                if (frame.status == rhi::WindowFrameStatus::OutOfDate || expectSubmitStop ||
                    frame.graphicsTimelineValue != std::get<uint64_t>(recorded) ||
                    frame.graphicsTimelineValue != value)
                {
                    std::cerr << "Unexpected submit or present outcome during window fault test.\n";
                    return 1;
                }
                std::cout << "Fault test: submitted timeline " << value << "; present accepted"
                          << std::endl;
                if (auto error = device.WaitForSubmittedGraphics(value))
                {
                    return expectWaitStop
                               ? ReportFaultTestStop(device, *image, *error, "vkWaitSemaphores")
                               : PrintWindowError(*error);
                }
                if (expectWaitStop)
                {
                    std::cerr
                        << "Window fault test did not stop after the wait budget was exhausted.\n";
                    return 1;
                }
                std::cout << "Fault test: confirmed timeline " << value << std::endl;
            }
            std::cout << "Window fault test recovered" << std::endl;
            return 0;
        }

        int RunWindowLoop(HWND window, WindowEvents& events, rhi::WindowDevice& device,
                          rhi::WindowExtent lastClientExtent, bool exitAfterCyan)
        {
            bool paused = false;
            bool rebuild = false;
            bool triedSuboptimalRebuild = false;
            bool redraw = true;
            bool cyan = false;
            ULONGLONG cyanAt = 0;
            while (PumpMessages())
            {
                RECT client{};
                if (!GetClientRect(window, &client))
                {
                    return PrintWin32Error("GetClientRect");
                }
                if (IsIconic(window) || client.right <= 0 || client.bottom <= 0)
                {
                    if (!paused)
                    {
                        std::cout << "Window paused: no drawable area" << std::endl;
                        paused = true;
                    }
                    if (!WaitForMessages(INFINITE))
                    {
                        return PrintWin32Error("MsgWaitForMultipleObjectsEx");
                    }
                    continue;
                }

                const rhi::WindowExtent clientExtent{static_cast<uint32_t>(client.right),
                                                     static_cast<uint32_t>(client.bottom)};
                if (paused || events.restoreNeedsRebuild || clientExtent != lastClientExtent)
                {
                    rebuild = true;
                    triedSuboptimalRebuild = false;
                    events.restoreNeedsRebuild = false;
                }
                if (paused)
                {
                    std::cout << "Window resumed" << std::endl;
                    paused = false;
                }
                if (rebuild)
                {
                    const auto result = device.RebuildSwapchain(clientExtent);
                    if (const auto* error = std::get_if<rhi::RhiError>(&result))
                    {
                        return PrintWindowError(*error);
                    }
                    if (std::get<rhi::SwapchainRebuildStatus>(result) ==
                        rhi::SwapchainRebuildStatus::Deferred)
                    {
                        if (!WaitForMessages(kRetryMs))
                        {
                            return PrintWin32Error("MsgWaitForMultipleObjectsEx");
                        }
                        continue;
                    }
                    PrintSwapchain(device.GetSwapchainInfo());
                    lastClientExtent = clientExtent;
                    redraw = true;
                    rebuild = false;
                }

                if (!cyan && cyanAt && GetTickCount64() >= cyanAt)
                {
                    cyan = true;
                    redraw = true;
                }
                const auto before = device.GetSwapchainInfo();
                if (redraw || before.retiredGenerationCount != 0)
                {
                    const auto sizeVersion = events.sizeVersion;
                    const auto acquired = device.AcquireImage();
                    if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
                    {
                        return PrintWindowError(*error);
                    }
                    if (const auto* status = std::get_if<rhi::WindowAcquireStatus>(&acquired))
                    {
                        redraw = true;
                        if (*status == rhi::WindowAcquireStatus::OutOfDate)
                        {
                            std::cout << "Acquire out of date: generation " << before.generation
                                      << std::endl;
                            rebuild = true;
                        }
                    }
                    else
                    {
                        const auto image = std::get<rhi::AcquiredWindowImage>(acquired);
                        PrintAcquired(image);
                        const auto finished = FinishWindowFrame(device, image, cyan ? kCyan : kRed,
                                                                events, sizeVersion);
                        if (const auto* error = std::get_if<rhi::RhiError>(&finished))
                        {
                            return PrintWindowError(*error);
                        }
                        const auto& [action, frame] = std::get<WindowFrameAttempt>(finished);
                        if (action == WindowFrameAction::Close)
                        {
                            return 0;
                        }
                        if (action == WindowFrameAction::Rebuild)
                        {
                            rebuild = true;
                            triedSuboptimalRebuild = false;
                        }
                        else if (frame.status == rhi::WindowFrameStatus::OutOfDate)
                        {
                            std::cout << "Present out of date: generation " << image.generation
                                      << ", image " << image.imageIndex
                                      << ", submitted graphics timeline "
                                      << frame.graphicsTimelineValue << ", acquisition "
                                      << image.acquisitionId << std::endl;
                            rebuild = true;
                        }
                        else
                        {
                            std::cout << "Presented " << (cyan ? "cyan" : "red") << ": image "
                                      << image.imageIndex << ", graphics timeline "
                                      << frame.graphicsTimelineValue << ", generation "
                                      << image.generation << ", acquisition " << image.acquisitionId
                                      << std::endl;
                            if (!cyanAt)
                            {
                                cyanAt = GetTickCount64() + kRedHoldMs;
                            }
                            redraw = false;
                            if (frame.status == rhi::WindowFrameStatus::Suboptimal &&
                                !triedSuboptimalRebuild)
                            {
                                // Some surfaces remain suboptimal at the same size. Retry once per size.
                                std::cout << "Suboptimal swapchain; scheduling rebuild"
                                          << std::endl;
                                rebuild = true;
                                triedSuboptimalRebuild = true;
                            }
                        }
                    }
                }

                const auto pending = device.GetSwapchainInfo().retiredGenerationCount;
                if (pending < before.retiredGenerationCount)
                {
                    std::cout << "Released " << before.retiredGenerationCount - pending
                              << " old swapchain generations; " << pending << " pending"
                              << std::endl;
                }
                if (exitAfterCyan && cyan && !redraw && !rebuild && pending == 0)
                {
                    return 0;
                }
                DWORD wait = rebuild || redraw || pending ? kRetryMs : INFINITE;
                if (!cyan && cyanAt)
                {
                    const auto now = GetTickCount64();
                    const auto remaining = now < cyanAt ? static_cast<DWORD>(cyanAt - now) : 0;
                    wait = std::min(wait, remaining);
                }
                if (!WaitForMessages(wait))
                {
                    return PrintWin32Error("MsgWaitForMultipleObjectsEx");
                }
            }
            return 0;
        }
    }

    int RunWindow(const WindowOptions& options)
    {
        const auto& requestedAdapter = options.requestedAdapter;
        const bool showWithoutActivation = options.background || options.cancelTest ||
                                           options.faultTest != rhi::WindowFaultTest::None;
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = HandleMessage;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        windowClass.lpszClassName = kWindowClass;
        if (!RegisterClassW(&windowClass))
        {
            return PrintWin32Error("RegisterClassW");
        }
        RECT bounds{0, 0, 640, 360};
        if (!AdjustWindowRectEx(&bounds, kWindowStyle, FALSE, 0))
        {
            return PrintWin32Error("AdjustWindowRectEx");
        }
        WindowEvents events;
        const HWND handle = CreateWindowExW(
            showWithoutActivation ? WS_EX_NOACTIVATE : 0, kWindowClass, kWindowTitle, kWindowStyle,
            CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, instance, &events);
        if (!handle)
        {
            return PrintWin32Error("CreateWindowExW");
        }
        const WindowOwner window{handle};
        RECT client{};
        if (!GetClientRect(window.handle, &client))
        {
            return PrintWin32Error("GetClientRect");
        }
        const rhi::WindowExtent clientExtent{static_cast<uint32_t>(client.right),
                                             static_cast<uint32_t>(client.bottom)};
        auto result = rhi::WindowDevice::Create({window.handle, instance}, clientExtent,
                                                requestedAdapter, options.faultTest);
        std::cout << "Step 0 window initialization\nRequested adapter: "
                  << (requestedAdapter ? FormatUuid(*requestedAdapter) : "auto") << '\n';
        for (const auto& candidate : result.candidates)
        {
            std::cout << "Candidate: " << FormatUuid(candidate.adapter.deviceUuid) << " ("
                      << candidate.adapter.name << ")\n";
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "  Rejected: " << reason << '\n';
            }
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&result.outcome))
        {
            return PrintWindowError(*error);
        }
        auto& device = std::get<rhi::WindowDevice>(result.outcome);
        const auto& adapter = device.GetAdapterInfo();
        const auto swapchain = device.GetSwapchainInfo();
        std::cout << "Selected adapter: " << adapter.name << " (" << FormatUuid(adapter.deviceUuid)
                  << ")\nBuild configuration: " << ORIGO_BUILD_CONFIGURATION
                  << "\nVulkan API: " << FormatVersion(adapter.apiVersion)
                  << "\nDriver version (raw): " << adapter.driverVersion;
        if (adapter.driver)
        {
            std::cout << "\nDriver: " << adapter.driver->name << " (" << adapter.driver->info
                      << ')';
        }
        std::cout << "\nGraphics/present queue family: " << *adapter.graphicsQueueFamilyIndex
                  << "\nSwapchain retirement: ";
        if (swapchain.presentFenceExtension.empty())
        {
            std::cout << "base WSI (reacquire fence; device idle at shutdown)\n";
        }
        else
        {
            std::cout << swapchain.presentFenceExtension << " present fences\n";
        }
        PrintSwapchain(swapchain);
        if (showWithoutActivation)
        {
            // Keep the window drawable for Win32 WSI without activating it.
            if (!SetWindowPos(window.handle, HWND_BOTTOM, 0, 0, 0, 0,
                              SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE))
            {
                return PrintWin32Error("SetWindowPos (background window)");
            }
        }
        else
        {
            ShowWindow(window.handle, SW_SHOWNORMAL);
        }
        using Test = rhi::WindowFaultTest;
        const bool testShutdown = options.faultTest == Test::ShutdownWaitTimeout ||
                                  options.faultTest == Test::ShutdownDeviceLost;
        int status = 0;
        if (options.faultTest != Test::None && !testShutdown)
        {
            status = RunWindowFaultTest(device, options.faultTest);
        }
        else
        {
            if (options.cancelTest)
            {
                status = RunWindowCancelTest(device, clientExtent, *options.cancelTest);
            }
            if (!status &&
                (!options.cancelTest || options.cancelTest->after != WindowAfterCancel::Close))
            {
                status = RunWindowLoop(window.handle, events, device, clientExtent,
                                       testShutdown || options.cancelTest.has_value());
            }
        }
        if (!status)
        {
            if (auto error = std::move(device).Shutdown())
            {
                return PrintWindowError(*error);
            }
        }
        return status;
    }
}
