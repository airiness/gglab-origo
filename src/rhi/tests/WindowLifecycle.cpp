#include "WindowLifecycle.h"
#include <origo/rhi/test/TestWindow.h>

#include "ReadbackDiagnostics.h"
#include "SwapchainTestSupport.h"
#include "WindowFrame.h"

#include <origo/core/Require.h>
#include <origo/platform/Win32Window.h>
#include <origo/rhi/win32/Surface.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <thread>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::rhi::tests
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        constexpr auto kRetry = std::chrono::milliseconds(5);
        constexpr auto kSettlementBudget = std::chrono::seconds(5);

        // Only the test thread joins the runner's desktop. Never switch the input desktop
        // or fall back to creating a visible window when attachment fails.
        class TestDesktop
        {
        public:
            explicit TestDesktop(std::string_view name)
            {
                if (name.empty())
                {
                    return;
                }
                core::Require(name.starts_with("OrigoRhiTest-"), "Invalid test desktop name");
                const std::wstring wide(name.begin(), name.end());
                m_Original = GetThreadDesktop(GetCurrentThreadId());
                core::Require(m_Original != nullptr, "GetThreadDesktop failed");
                m_Desktop = OpenDesktopW(wide.c_str(), 0, FALSE,
                                         DESKTOP_READOBJECTS | DESKTOP_CREATEWINDOW |
                                             DESKTOP_CREATEMENU | DESKTOP_WRITEOBJECTS);
                if (!m_Desktop || !SetThreadDesktop(m_Desktop))
                {
                    const auto error = GetLastError();
                    if (m_Desktop)
                    {
                        CloseDesktop(m_Desktop);
                    }
                    throw std::runtime_error(
                        std::format("Attach test desktop: Win32 error {}", error));
                }
            }

            TestDesktop(const TestDesktop&) = delete;
            TestDesktop& operator=(const TestDesktop&) = delete;
            ~TestDesktop()
            {
                if (m_Desktop)
                {
                    SetThreadDesktop(m_Original);
                    CloseDesktop(m_Desktop);
                }
            }

        private:
            HDESK m_Original = nullptr;
            HDESK m_Desktop = nullptr;
        };

        void CheckWindow(const std::optional<platform::WindowError>& error)
        {
            if (error)
            {
                throw std::runtime_error(
                    std::format("{}: Win32 error {}", error->operation, error->nativeCode));
            }
        }

        template <typename T> T TakeWindow(std::variant<T, platform::WindowError> result)
        {
            if (const auto* error = std::get_if<platform::WindowError>(&result))
            {
                CheckWindow(*error);
            }
            return std::get<T>(std::move(result));
        }

        std::optional<PresentStatus> Drain(WindowFrame& frame)
        {
            std::optional<PresentStatus> status;
            const auto deadline = Clock::now() + kSettlementBudget;
            while (frame.Pending())
            {
                try
                {
                    status = frame.Settle();
                }
                catch (const std::exception& error)
                {
                    if (!frame.Pending())
                    {
                        throw;
                    }
                    std::cerr << "Window return: " << error.what() << '\n';
                }
                if (frame.Pending())
                {
                    if (Clock::now() >= deadline)
                    {
                        // Unwinding would destroy a still acquired image or command list.
                        std::cerr << "Timeout settling the window image" << std::endl;
                        std::_Exit(EXIT_FAILURE);
                    }
                    std::this_thread::sleep_for(kRetry);
                }
            }
            return status;
        }

        void Drive(platform::Win32Window& window, Device& device, Swapchain& swapchain,
                   WindowPipeline triangle)
        {
            WindowFrame frame(device.GetGraphicsQueue(), swapchain);
            std::optional<OwnedGraphicsPipeline> pipeline;
            std::optional<TextureFormat> format;
            unsigned creations = 0;
            uint64_t generation = 0;
            bool paused = false;
            bool restored = false;
            bool rebuild = false;
            bool retriedSuboptimal = false;
            auto extent = kClientExtent;
            CheckWindow(window.Show());
            try
            {
                for (;;)
                {
                    bool close = false;
                    for (const auto& event : TakeWindow(window.PumpEvents()))
                    {
                        const auto* key = std::get_if<platform::KeyChanged>(&event);
                        const bool escape =
                            key && key->pressed && key->key == platform::Key::Escape;
                        if (std::holds_alternative<platform::WindowThreadQuit>(event))
                        {
                            throw std::runtime_error("Unexpected WM_QUIT during window test");
                        }
                        if (escape || std::holds_alternative<platform::WindowCloseRequested>(event))
                        {
                            std::cout
                                << "Window close requested: " << (escape ? "Escape" : "WM_CLOSE")
                                << std::endl;
                            close = true;
                            break;
                        }
                        if (std::holds_alternative<platform::WindowMinimized>(event))
                        {
                            rebuild = true;
                            retriedSuboptimal = false;
                        }
                    }
                    if (close)
                    {
                        break;
                    }
                    const auto size = TakeWindow(window.GetClientExtent());
                    const Extent2D client{size.width, size.height};
                    if (!client.width || !client.height)
                    {
                        if (!paused)
                        {
                            std::cout << "Window paused: no drawable area" << std::endl;
                            paused = true;
                        }
                        CheckWindow(window.WaitForEvents());
                        continue;
                    }
                    if (paused || client != extent)
                    {
                        rebuild = true;
                        retriedSuboptimal = false;
                    }
                    if (paused)
                    {
                        paused = false;
                        restored = true;
                        std::cout << "Window resumed" << std::endl;
                    }
                    if (rebuild)
                    {
                        if (Take(swapchain.Rebuild(client)) == RebuildStatus::Deferred)
                        {
                            CheckWindow(
                                window.WaitForEvents(static_cast<uint32_t>(kRetry.count())));
                            continue;
                        }
                        extent = client;
                        rebuild = false;
                    }
                    const auto info = swapchain.GetInfo();
                    if (generation != info.generation)
                    {
                        generation = info.generation;
                        PrintSwapchain(info);
                        if (triangle)
                        {
                            if (format != info.format)
                            {
                                pipeline.emplace(triangle(device, info.format));
                                format = info.format;
                                ++creations;
                            }
                            std::cout << "DrawTriangle pipeline " << creations << " for generation "
                                      << generation << ", " << GetFormatName(info.format) << ", "
                                      << info.extent.width << 'x' << info.extent.height
                                      << std::endl;
                        }
                    }
                    std::optional<GraphicsPipelineHandle> draw;
                    if (pipeline)
                    {
                        draw = pipeline->GetHandle();
                    }
                    auto status = frame.Render(restored, draw ? &*draw : nullptr);
                    if (frame.Pending())
                    {
                        status = Drain(frame);
                    }
                    if (status == PresentStatus::OutOfDate)
                    {
                        rebuild = true;
                        retriedSuboptimal = false;
                    }
                    else if (status == PresentStatus::Suboptimal && !retriedSuboptimal)
                    {
                        rebuild = true;
                        retriedSuboptimal = true;
                    }
                }
            }
            catch (...)
            {
                Drain(frame);
                throw;
            }
            Drain(frame);
        }
    }

    int RunWindow(BackendKind backend, const std::optional<AdapterRequest>& request,
                  std::string_view desktop, std::optional<BindlessDesc> bindings,
                  WindowPipeline triangle)
    {
        return WithTestWindow(
            backend, request, desktop, bindings,
            [triangle](platform::Win32Window& window, Device& device, Swapchain& swapchain)
            { Drive(window, device, swapchain, triangle); });
    }
    int WithTestWindow(BackendKind backend, const std::optional<AdapterRequest>& request,
                       std::string_view desktop, std::optional<BindlessDesc> bindings,
                       const TestWindowBody& body)
    try
    {
        const TestDesktop target(desktop);
        auto window =
            TakeWindow(platform::Win32Window::Create({L"OrigoRhiTestWindow",
                                                      L"Origo RHI window test",
                                                      {kClientExtent.width, kClientExtent.height},
                                                      true}));
        const auto handle = window->GetNativeHandle();
        auto instance = Take(Instance::Create({backend, true}));
        auto surface = Take(win32::CreateSurface(instance, {handle.hwnd, handle.hinstance}));
        auto selection =
            SelectAdapters(Take(instance.EnumerateAdapters({&surface, bindings})), request);
        core::Require(!HasAmbiguousUuid(selection), "Requested adapter UUID is ambiguous");
        if (selection.attempts.empty() && !request)
        {
            PrintAdapters(instance, selection);
            std::cerr << "No eligible presentation adapter.\n";
            return static_cast<int>(ExitCode::NoAdapter);
        }
        auto created = CreateOnSelectedAdapter<Device>(
            selection, "window test device",
            [&](const AdapterId& id)
            {
                return instance.CreateDevice(id, {.presentation = &surface, .bindless = bindings});
            });
        if (std::holds_alternative<RhiError>(created))
        {
            PrintAdapters(instance, selection);
        }
        auto device = Take(std::move(created));
        PrintAdapter(instance, device.GetAdapterInfo());
        auto swapchain =
            Take(Swapchain::Create(device, device.GetGraphicsQueue(), surface, {kClientExtent}));
        body(*window, device, swapchain);
        Check(std::move(swapchain).Shutdown());
        Check(std::move(device).Shutdown());
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return static_cast<int>(ExitCode::Failure);
    }
}
