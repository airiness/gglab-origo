#include <origo/app/FramePacer.h>
#include <origo/app/Window.h>
#include <origo/core/Require.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/Swapchain.h>

#if defined(ORIGO_CONSUMER_WINDOW_UI)
#include "WindowOverlay.h"
#elif defined(ORIGO_CONSUMER_WINDOW_GRAPH)
#include "WindowClear.h"
#endif

#include <array>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
    using namespace origo;
    using core::Require;
    using Clock = std::chrono::steady_clock;
    using Color = std::array<float, 4>;
    constexpr auto kTimeout = std::chrono::seconds(10);
    constexpr auto kWaitNs = std::chrono::duration_cast<std::chrono::nanoseconds>(kTimeout).count();
    constexpr uint32_t kRetryMs = 5;
    constexpr Color kBlue{0, 0, 1, 1};
    constexpr Color kRed{1, 0, 0, 1};

    template <typename T> T Take(std::variant<T, rhi::RhiError> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
        return std::get<T>(std::move(result));
    }

    template <typename Owner, typename Body> void WithShutdown(Owner& owner, Body body)
    {
        try
        {
            body();
        }
        catch (...)
        {
            if (auto error = std::move(owner).Shutdown())
            {
                std::cerr << "Shutdown failed: " << rhi::FormatError(*error) << '\n';
            }
            throw;
        }
        if (auto error = std::move(owner).Shutdown())
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
    }

    void ReportFailure(const char* operation, const std::exception_ptr& failure)
    {
        try
        {
            std::rethrow_exception(failure);
        }
        catch (const std::exception& error)
        {
            std::cerr << operation << " failed: " << error.what() << '\n';
        }
        catch (...)
        {
            std::cerr << operation << " failed with an unknown exception\n";
        }
    }

    // Do not unwind through a list or image whose return cannot be confirmed.
    [[noreturn]] void StopPending(const char* message, const std::exception_ptr& failure = {})
    {
        if (failure)
        {
            ReportFailure("Window output", failure);
            std::cerr << "Cleanup failed: ";
        }
        std::cerr << message << std::endl;
        std::_Exit(EXIT_FAILURE);
    }

    const char* ColorFormat(rhi::TextureFormat format)
    {
        using enum rhi::TextureFormat;
        switch (format)
        {
        case Rgba8Unorm:
            return "RGBA8_UNORM";
        case Bgra8Unorm:
            return "BGRA8_UNORM";
        case Rgba8Srgb:
            return "RGBA8_SRGB";
        case Bgra8Srgb:
            return "BGRA8_SRGB";
        default:
            throw std::runtime_error("Expected an eight-bit swapchain color format");
        }
    }

    void PrintGeneration(const rhi::SwapchainInfo& info)
    {
        Require(info.presentMode == rhi::PresentMode::Fifo && info.imageCount &&
                    info.extent.width && info.extent.height,
                "Invalid FIFO generation");
        std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width << 'x'
                  << info.extent.height << ", " << ColorFormat(info.format) << ", "
                  << info.imageCount << " images, FIFO" << std::endl;
    }

    bool Closing(const platform::WindowEvent& event)
    {
        return std::holds_alternative<platform::WindowCloseRequested>(event) ||
               std::holds_alternative<platform::WindowThreadQuit>(event);
    }

#if defined(ORIGO_CONSUMER_WINDOW_GRAPH)
    std::optional<rhi::PresentStatus> Settle(app::WindowSubmission& output,
                                             const std::exception_ptr& failure = {})
    {
        const auto deadline = Clock::now() + kTimeout;
        while (output.IsPending())
        {
            if (const auto status = output.Settle())
            {
                return status;
            }
            if (Clock::now() >= deadline && output.IsPending())
            {
                StopPending("Window transaction still pending", failure);
            }
            std::this_thread::yield();
        }
        return {};
    }

    // Keep the submitted image outstanding until the host receives a real close request.
    void AwaitClose(app::Window& window, rhi::Queue& queue, rhi::SyncPoint point)
    {
        const auto status = Take(queue.Query(point));
        std::cout << "Awaiting close point=" << point.GetValue()
                  << " gpuPending=" << (status == rhi::CompletionStatus::Pending) << std::endl;
        const auto deadline = Clock::now() + kTimeout;
        while (Clock::now() < deadline)
        {
            for (const auto& event : window.PumpEvents())
            {
                if (Closing(event))
                {
                    std::cout << "Close requested before Present" << std::endl;
                    return;
                }
            }
            window.WaitForEvents(kRetryMs);
        }
        throw std::runtime_error("Expected a close request");
    }
#else
    rhi::PresentStatus PresentImage(rhi::Swapchain& chain, rhi::PresentableImage image,
                                    const std::exception_ptr& clearFailure = {})
    {
        std::optional<rhi::PresentableImage> token{std::move(image)};
        const auto deadline = Clock::now() + kTimeout;
        for (;;)
        {
            auto result = chain.Present(std::move(*token));
            if (auto* rejected = std::get_if<rhi::PresentNotEnqueued>(&result))
            {
                if (Clock::now() >= deadline)
                {
                    if (clearFailure)
                    {
                        ReportFailure("Clear", clearFailure);
                    }
                    StopPending("Present still pending");
                }
                // Reuse the returned token without recording or submitting again.
                token.emplace(std::move(rejected->image));
                continue;
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
            return std::get<rhi::PresentStatus>(result);
        }
    }

    rhi::SubmittedImage Clear(rhi::Queue& queue, rhi::Swapchain& chain, rhi::AcquiredImage acquired,
                              Color color)
    {
        using enum rhi::ImageLayout;
        constexpr rhi::AccessScope kAcquire{rhi::PipelineStage::ColorAttachmentOutput,
                                            rhi::Access::None};
        constexpr rhi::AccessScope kWrite{rhi::PipelineStage::ColorAttachmentOutput,
                                          rhi::Access::ColorAttachmentWrite};
        std::optional<rhi::AcquiredImage> image{std::move(acquired)};
        std::optional<rhi::CommandList> commands;
        try
        {
            commands.emplace(Take(queue.Begin()));
            auto& list = *commands;
            const auto check = [](const std::optional<rhi::RhiError>& error)
            {
                if (error)
                {
                    throw std::runtime_error(rhi::FormatError(*error));
                }
            };
            check(list.Barrier(*image, {Undefined, ColorAttachment, kAcquire, kWrite}));
            check(list.BeginRendering(*image, color));
            check(list.EndRendering());
            check(list.Barrier(*image, {ColorAttachment, Present, kWrite, {}}));
            auto result = queue.Submit(std::move(list), std::move(*image));
            if (auto* rejected = std::get_if<rhi::ImageNotEnqueued>(&result))
            {
                commands.emplace(std::move(rejected->list));
                image.emplace(std::move(rejected->image));
                throw std::runtime_error(rhi::FormatError(rejected->error));
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                if (error->kind == rhi::RhiErrorKind::ExecutionUnknown ||
                    error->kind == rhi::RhiErrorKind::DeviceLost)
                {
                    StopPending(error->message.c_str());
                }
                throw std::runtime_error(rhi::FormatError(*error));
            }
            return std::get<rhi::SubmittedImage>(std::move(result));
        }
        catch (...)
        {
            // Successful cleanup rethrows the original error. Report it here only if cleanup fails.
            const auto failure = std::current_exception();
            try
            {
                const auto deadline = Clock::now() + kTimeout;
                for (;;)
                {
                    auto result =
                        commands ? chain.CancelAcquired(std::move(*image), std::move(*commands))
                                 : chain.CancelAcquired(std::move(*image));
                    if (auto* rejected = std::get_if<rhi::CancelNotEnqueued>(&result))
                    {
                        if (Clock::now() >= deadline)
                        {
                            ReportFailure("Clear", failure);
                            StopPending("Return still pending");
                        }
                        commands.emplace(std::move(rejected->list));
                        image.emplace(std::move(rejected->image));
                        continue;
                    }
                    if (const auto* error = std::get_if<rhi::RhiError>(&result))
                    {
                        ReportFailure("Clear", failure);
                        StopPending(error->message.c_str());
                    }
                    if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
                    {
                        PresentImage(chain, std::move(returned->image), failure);
                    }
                    break;
                }
            }
            catch (...)
            {
                ReportFailure("Clear", failure);
                throw;
            }
            throw;
        }
    }
#endif

    void Run(app::Window& window, rhi::Device& device, rhi::Swapchain& chain)
    {
        auto& queue = device.GetGraphicsQueue();
        app::FramePacer pacer({});
#if defined(ORIGO_CONSUMER_WINDOW_UI)
        auto session = consumer::StartOverlay(device);
        bool selected = false;
#endif
        bool dirty = true, rebuild = false, paused = false, red = false;
#if defined(ORIGO_CONSUMER_WINDOW_GRAPH)
        app::WindowSubmission output(device, chain, "External");
        bool cancelFirst = true, finish = false;
#else
        bool retriedSuboptimal = false;
#endif
        PrintGeneration(chain.GetInfo());
        window.Show();
        for (;;)
        {
            for (const auto& event : window.PumpEvents())
            {
#if defined(ORIGO_CONSUMER_WINDOW_UI)
                app::FeedImGuiInput(ImGui::GetIO(), event);
#endif
                if (Closing(event))
                {
                    return;
                }
                if (std::holds_alternative<platform::WindowMinimized>(event))
                {
                    rebuild = true;
                }
                if (const auto* key = std::get_if<platform::KeyChanged>(&event);
                    key && key->pressed)
                {
                    if (key->key == platform::Key::Enter)
                    {
                        red = !red;
                        dirty = true;
                    }
#if defined(ORIGO_CONSUMER_WINDOW_GRAPH)
                    if (key->key == platform::Key::Escape)
                    {
                        finish = true;
                        dirty = true;
                    }
#endif
                }
            }
            const auto client = window.GetClientExtent();
            if (!client.width || !client.height)
            {
                if (!paused)
                {
                    std::cout << "Paused" << std::endl;
                }
                paused = true;
                window.WaitForEvents();
                continue;
            }
            const auto info = chain.GetInfo();
            const bool resized =
                client.width != info.extent.width || client.height != info.extent.height;
            if (paused || rebuild || resized)
            {
                if (paused || resized)
                {
#if defined(ORIGO_CONSUMER_WINDOW_GRAPH)
                    output.RequestRebuild();
#else
                    retriedSuboptimal = false;
#endif
                }
                if (Take(chain.Rebuild({client.width, client.height})) ==
                    rhi::RebuildStatus::Deferred)
                {
                    window.WaitForEvents(kRetryMs);
                    continue;
                }
                PrintGeneration(chain.GetInfo());
#if defined(ORIGO_CONSUMER_WINDOW_GRAPH)
                output.OnRebuilt();
#endif
                paused = false;
                rebuild = false;
                dirty = true;
                pacer.Reset(Clock::now());
                continue;
            }
            const auto now = Clock::now();
            const auto plan = pacer.Plan(now, {.wantsFrame = dirty});
            if (!plan.frameDue)
            {
                window.WaitForEvents(app::EventWaitTimeoutMs(now, plan.wakeDeadline));
                continue;
            }
            pacer.OnFrameStarted(now);
            const auto color = red ? kRed : kBlue;
#if defined(ORIGO_CONSUMER_WINDOW_GRAPH)
#if defined(ORIGO_CONSUMER_WINDOW_UI)
            consumer::WindowOverlay overlay;
#else
            const auto clear = consumer::WindowClear(info, color);
#endif
            if (output.Acquire())
            {
                rebuild = output.NeedsRebuild();
                continue;
            }
            std::optional<rhi::SyncPoint> submitted;
            std::optional<rhi::PresentStatus> presented;
            try
            {
                if (cancelFirst)
                {
                    Require(!Settle(output), "Cancellation reported a frame");
                    cancelFirst = false;
                    rebuild = output.NeedsRebuild();
                    std::cout << "Cancelled first acquisition" << std::endl;
                    continue;
                }
#if defined(ORIGO_CONSUMER_WINDOW_UI)
                const auto frame = overlay.Prepare(*session, info, color, selected);
                submitted = output.Submit(frame, overlay.imports, overlay.callbacks);
                overlay.draw.reset();
#else
                submitted = output.Submit(clear.first, {}, {});
#endif
                if (finish)
                {
                    AwaitClose(window, queue, *submitted);
                }
                presented = Settle(output);
            }
            catch (...)
            {
                // A pending transaction may require immediate exit before the outer handler runs.
                const auto failure = std::current_exception();
                try
                {
                    Settle(output, failure);
                }
                catch (const std::exception& error)
                {
                    if (output.IsPending())
                    {
                        StopPending(error.what(), failure);
                    }
                    std::cerr << "Cleanup failed: " << error.what() << '\n';
                }
                catch (...)
                {
                    if (output.IsPending())
                    {
                        StopPending("unknown exception", failure);
                    }
                    std::cerr << "Cleanup failed with an unknown exception\n";
                }
                throw;
            }
            Require(presented.has_value(), "Missing output status");
            const auto status = *presented;
            const auto point = *submitted;
            rebuild = output.NeedsRebuild();
#else
            constexpr auto kAcquireNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                            std::chrono::milliseconds(kRetryMs))
                                            .count();
            auto acquired = chain.Acquire(kAcquireNs);
            if (const auto* skip = std::get_if<rhi::AcquireStatus>(&acquired))
            {
                rebuild = *skip == rhi::AcquireStatus::OutOfDate;
                continue;
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
            auto& image = std::get<rhi::AcquiredImage>(acquired);
            const bool suboptimal = image.IsSuboptimal();
            auto submitted = Clear(queue, chain, std::move(image), color);
            const auto point = submitted.point;
            const auto status = PresentImage(chain, std::move(submitted.image));
            rebuild = status == rhi::PresentStatus::OutOfDate;
            if (!rebuild && !retriedSuboptimal &&
                (suboptimal || status == rhi::PresentStatus::Suboptimal))
            {
                rebuild = true;
                retriedSuboptimal = true;
            }
#endif
            Require(queue.Owns(point) &&
                        Take(queue.Wait(point, kWaitNs)) == rhi::CompletionStatus::Completed &&
                        Take(queue.Query(point)) == rhi::CompletionStatus::Completed,
                    "Incomplete window clear");
            std::cout << "Completed generation=" << info.generation << " point=" << point.GetValue()
                      << " color=" << (red ? "red" : "blue") << " present="
                      << (status == rhi::PresentStatus::Presented    ? "presented"
                          : status == rhi::PresentStatus::Suboptimal ? "suboptimal"
                                                                     : "out-of-date")
                      << std::endl;
#if defined(ORIGO_CONSUMER_WINDOW_GRAPH)
            if (finish)
            {
                return;
            }
#endif
            dirty = false;
        }
    }
}

int main(int argc, char** argv)
try
{
    Require(argc == 2, "Expected adapter UUID or luid:<hex>");
    const auto request = rhi::ParseAdapterRequest(argv[1]);
    Require(request.has_value(), "Invalid adapter");
#if ORIGO_RHI_HAS_D3D12
    constexpr auto kBackend = rhi::BackendKind::D3D12;
#else
    constexpr auto kBackend = rhi::BackendKind::Vulkan;
#endif
    app::Window window({L"OrigoExternalWindow", L"Window clear", {640, 360}, true});
    auto instance = Take(rhi::Instance::Create({kBackend, true}));
    auto surface = Take(window.CreateSurface(instance));
    std::optional<rhi::BindlessDesc> bindings;
#if defined(ORIGO_CONSUMER_WINDOW_UI)
    bindings = consumer::kUiBindings;
#endif
    auto selection =
        rhi::SelectAdapters(Take(instance.EnumerateAdapters({&surface, bindings})), request);
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "window clear", [&](const rhi::AdapterId& id)
        { return instance.CreateDevice(id, {.presentation = &surface, .bindless = bindings}); }));
    WithShutdown(
        device,
        [&]
        {
            const auto& adapter = device.GetAdapterInfo();
            std::cout << "Selected adapter: " << adapter.name << " ("
                      << (adapter.deviceUuid
                              ? rhi::FormatAdapterUuid(*adapter.deviceUuid)
                              : rhi::FormatAdapterRequest(adapter.deviceLuid.value()))
                      << ")\nBuild configuration: " << ORIGO_CONSUMER_CONFIGURATION << '\n';
            if (adapter.deviceLuid)
            {
                std::cout << "Device LUID: " << rhi::FormatAdapterLuid(*adapter.deviceLuid) << '\n';
            }
            if (adapter.driver)
            {
                std::cout << "Driver: " << adapter.driver->name << " (" << adapter.driver->info
                          << ")\n";
            }
            for (const auto& detail : adapter.backendDetails)
            {
                std::cout << detail.label << ": " << detail.value << '\n';
            }
            for (const auto& detail : instance.GetBackendDetails())
            {
                std::cout << detail.label << ": " << detail.value << '\n';
            }
            const auto size = window.GetClientExtent();
            auto chain =
                Take(rhi::Swapchain::Create(device, device.GetGraphicsQueue(), surface,
                                            {{size.width, size.height}, rhi::PresentMode::Fifo}));
            WithShutdown(chain, [&] { Run(window, device, chain); });
        });
    std::cout << "Shutdown complete" << std::endl;
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
