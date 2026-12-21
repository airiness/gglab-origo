#include "Composition.h"
#include <origo/rhi/test/TestDevice.h>
#include <origo/rhi/test/TestWindow.h>
#include <format>
#include <iostream>

namespace origo::checks
{
    namespace
    {
        using rhi::tests::CheckError;
        constexpr uint32_t kRetryMs = static_cast<uint32_t>(kRetryDelay.count());
        constexpr uint32_t kIdleWaitMs = 250;
        constexpr uint64_t kAcquireTimeoutNs = 50'000'000;

        template <typename T> T FromWindow(std::variant<T, platform::WindowError> result)
        {
            if (const auto* e = std::get_if<platform::WindowError>(&result))
            {
                throw std::runtime_error(
                    std::format("{}: Win32 error {}", e->operation, e->nativeCode));
            }
            return std::get<T>(std::move(result));
        }

        rhi::PresentStatus Present(rhi::Swapchain& chain, rhi::PresentableImage image,
                                   const SettlementDeadline& deadline)
        {
            std::optional<rhi::PresentableImage> pending{std::move(image)};
            for (;;)
            {
                auto result = chain.Present(std::move(*pending));
                auto* retry = std::get_if<rhi::PresentNotEnqueued>(&result);
                if (!retry)
                {
                    return Take(std::move(result));
                }
                pending.emplace(std::move(retry->image));
                deadline.Retry("presenting window image", retry->error);
            }
        }

        // A preflight failure leaves the acquisition with the caller. A rejected return
        // hands back the command list too, even if the first attempt had no list.
        void ReturnAcquired(rhi::Swapchain& chain, rhi::AcquiredImage& image,
                            const rhi::RhiError& cause)
        {
            const SettlementDeadline deadline{&cause};
            std::optional<rhi::CancelNotEnqueued> pending;
            for (;;)
            {
                auto result = pending ? chain.CancelAcquired(std::move(pending->image),
                                                             std::move(pending->list))
                                      : chain.CancelAcquired(std::move(image));
                if (auto* retry = std::get_if<rhi::CancelNotEnqueued>(&result))
                {
                    pending.emplace(std::move(*retry));
                    deadline.Retry("returning acquired image", pending->error);
                    continue;
                }
                if (const auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    if (error->kind == rhi::RhiErrorKind::DeviceLost ||
                        error->kind == rhi::RhiErrorKind::ExecutionUnknown)
                    {
                        CheckError(*error);
                    }
                    deadline.Retry("returning acquired image", *error);
                    continue;
                }
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
                {
                    Present(chain, std::move(returned->image), deadline);
                }
                return;
            }
        }

        [[noreturn]] void CancelOutput(rhi::Swapchain& chain, rg::ExecutionBatch& batch,
                                       const rhi::RhiError& cause)
        {
            const SettlementDeadline deadline{&cause};
            while (batch.HasPendingList())
            {
                auto result = batch.CancelWindow();
                if (batch.HasPendingList())
                {
                    const auto* retry = std::get_if<rg::ReturnNotEnqueued>(&result);
                    deadline.Retry("cancelling window graph",
                                   retry ? retry->error : std::get<rhi::RhiError>(result));
                    continue;
                }
                if (const auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    CheckError(*error);
                }
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
                {
                    Present(chain, std::move(returned->image), deadline);
                }
            }
            CheckError(cause);
        }

        rhi::SubmittedImage SubmitOutput(rhi::Swapchain& chain, rg::ExecutionBatch& batch)
        {
            if (const auto& error = batch.GetRecordingError())
            {
                CancelOutput(chain, batch, *error);
            }
            std::vector<rg::RecordedReadback> reads;
            std::vector<rg::CaptureReadback> captures;
            auto result = batch.SubmitWindow(reads, captures);
            if (auto* submitted = std::get_if<rhi::SubmittedImage>(&result))
            {
                return std::move(*submitted);
            }
            const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&result);
            CancelOutput(chain, batch,
                         rejected ? rejected->error : std::get<rhi::RhiError>(result));
        }

        enum class FrameResult
        {
            Composed,
            Retry,
            Rebuild
        };

        FrameResult Render(Composition& ui, rhi::Device& device, rhi::Swapchain& chain,
                           Background& background, bool visible)
        {
            Frame producer;
            background.Produce(producer, true);
            const auto plan = producer.Compile();
            auto first = producer.Record(device, plan);
            const auto written = Submit(first);
            const auto source = background.Published();
            Require(source.point.GetValue() == written.point.GetValue(),
                    "unpublished window background");

            const auto info = chain.GetInfo();
            const auto size = info.extent;
            Frame frame;
            auto target = frame.graph.ImportAcquiredTexture(
                "Window",
                {size.width, size.height, info.format, rhi::TextureUsage::ColorAttachment}, {});
            auto base = background.Composite(frame, target);
            auto overlay = ui.Panel(frame, base, info.format, size, visible);
            frame.graph.Export((overlay ? overlay->output : base).version, {rg::Usage::Present},
                               rg::TextureRange{});
            const auto output = frame.Compile();
            Snapshot snap{rg::SnapshotGraph(output, {}), {}, background.Imported(frame, output)};
            auto acquired = chain.Acquire(kAcquireTimeoutNs);
            if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
            {
                // The producer submitted even though this attempt has no output.
                Wait(device, written.point);
                return *status == rhi::AcquireStatus::OutOfDate ? FrameResult::Rebuild
                                                                : FrameResult::Retry;
            }
            auto image = Take(std::move(acquired));
            auto recorded = rg::RecordWindowed(output, device, chain, std::move(image),
                                               frame.imports, frame.callbacks);
            if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
            {
                ReturnAcquired(chain, image, *error);
                CheckError(*error);
            }
            auto& batch = std::get<rg::ExecutionBatch>(recorded);
            auto result = SubmitOutput(chain, batch);
            const auto status = Present(chain, std::move(result.image), {});
            Wait(device, result.point);
            ui.Retain(device, std::move(snap), batch, source, result.point,
                      overlay ? overlay->drawCount : 0);
            if (status == rhi::PresentStatus::OutOfDate)
            {
                return FrameResult::Rebuild;
            }
            std::cout << std::format(
                             "Composed {}x{} generation={} inspector={} producer={} output={}",
                             size.width, size.height, info.generation, visible ? 1 : 0,
                             source.point.GetValue(), result.point.GetValue())
                      << std::endl;
            return FrameResult::Composed;
        }

        void LogGeneration(const rhi::SwapchainInfo& info)
        {
            std::cout << "Composition swapchain generation " << info.generation << std::endl;
        }

        bool Rebuild(rhi::Swapchain& chain, rhi::Extent2D client)
        {
            const auto generation = chain.GetInfo().generation;
            if (Take(chain.Rebuild(client)) == rhi::RebuildStatus::Deferred)
            {
                return false;
            }
            const auto info = chain.GetInfo();
            Require(info.generation > generation, "swapchain generation did not advance");
            LogGeneration(info);
            return info.extent == client;
        }
    }
    void CheckWindowSettlement(std::span<const std::byte> shader, std::span<const std::byte> imgui)
    {
        constexpr rhi::Extent2D kExtent{640, 360};
        rhi::test::TestDevice fixture(kBindings, true, 1024 * 1024);
        auto& device = fixture.GetDevice();
        auto chain = fixture.MakeSwapchain(kExtent);
        Composition ui(device, imgui, &fixture);
        Background bg(device, kExtent, shader, chain.GetInfo().format);
        const auto render = [&] { return Render(ui, device, chain, bg, false); };

        for (auto skip : {rhi::AcquireStatus::Timeout, rhi::AcquireStatus::NotReady,
                          rhi::AcquireStatus::OutOfDate})
        {
            fixture.SkipNextAcquire(skip);
            const auto before = fixture.GetLastSubmittedValue();
            const auto expected =
                skip == rhi::AcquireStatus::OutOfDate ? FrameResult::Rebuild : FrameResult::Retry;
            Require(render() == expected && fixture.GetLastSubmittedValue() == before + 1 &&
                        !ui.previous && !fixture.GetPresentAttempts(),
                    "skipped acquisition published an output");
        }
        const auto generation = chain.GetInfo().generation;
        Require(!Rebuild(chain, {}) && chain.GetInfo().generation == generation &&
                    Rebuild(chain, kExtent),
                "deferred rebuild lost the pending resize");

        const auto attempts = fixture.GetSubmitAttempts();
        fixture.RejectNextPresent();
        Require(render() == FrameResult::Composed && fixture.GetPresentAttempts() == 2 &&
                    fixture.GetSubmitAttempts() == attempts + 2,
                "present retry resubmitted the graph");
        fixture.InvalidateNextPresent();
        Require(render() == FrameResult::Rebuild && ui.previous &&
                    ui.previous->run.point->GetValue() == fixture.GetLastSubmittedValue() &&
                    Rebuild(chain, kExtent),
                "expired presentation lost the submitted graph");
        const auto previous = ui.previous->run.point->GetValue();

        // Fail Begin after the producer, then refuse both the return and its first present.
        fixture.FailNextBegin(1);
        fixture.RejectSubmitAfter(1);
        fixture.RejectNextPresent();
        const auto presents = fixture.GetPresentAttempts();
        MustReject("fake begin: recording could not be started", render);
        Require(fixture.GetPresentAttempts() == presents + 2 &&
                    fixture.GetLastSubmittedValue() == previous + 2,
                "preflight cleanup must return the original acquisition once");

        Frame frame;
        auto target = frame.graph.ImportAcquiredTexture("Window",
                                                        {kExtent.width, kExtent.height,
                                                         chain.GetInfo().format,
                                                         rhi::TextureUsage::ColorAttachment},
                                                        {});
        auto base = bg.Composite(frame, target);
        frame.graph.Export(base.version, {rg::Usage::Present}, rg::TextureRange{});
        frame.callbacks.front().record = rg::GraphicsCallback{
            [](rg::GraphicsContext&) { throw std::runtime_error("injected callback failure"); }};
        auto batch = Take(rg::RecordWindowed(frame.Compile(), device, chain, Take(chain.Acquire(0)),
                                             frame.imports, frame.callbacks));
        fixture.FailNextReset();
        fixture.RejectNextSubmit();
        fixture.RejectNextPresent();
        MustReject("record graph: graph recording threw: injected callback failure",
                   [&] { SubmitOutput(chain, batch); });
        Require(!batch.HasPendingList() && !batch.GetRunRecord().point &&
                    fixture.GetPresentAttempts() == presents + 4 &&
                    fixture.GetLastSubmittedValue() == previous + 3,
                "recording failure lost its return or published an output");

        fixture.RejectSubmitAfter(1);
        fixture.RejectSubmitAfter(2);
        MustReject("fake submit: not enqueued", render);
        Require(ui.previous->run.point->GetValue() == previous &&
                    fixture.GetLastSubmittedValue() == previous + 5 &&
                    render() == FrameResult::Composed,
                "cleanup replaced the last output or blocked the next frame");
        Check(std::move(chain).Shutdown());
        Require(!fixture.HasBackendViolations(), "invalid window resource lifetime");
    }

    int RunWindow(const Options& options, std::span<const std::byte> shader,
                  std::span<const std::byte> imgui)
    {
        return rhi::tests::WithTestWindow(
            options.backend, options.adapter, options.desktop, kBindings,
            [&](platform::Win32Window& window, rhi::Device& device, rhi::Swapchain& chain)
            {
                Composition ui(device, imgui);
                Require(!window.Show(), "cannot show test window");
                std::optional<Background> bg;
                LogGeneration(chain.GetInfo());
                bool dirty = true, paused = false, visible = false, rebuild = false;
                for (;;)
                {
                    for (const auto& event : FromWindow(window.PumpEvents()))
                    {
                        if (std::holds_alternative<platform::WindowCloseRequested>(event))
                        {
                            return;
                        }
                        Require(!std::holds_alternative<platform::WindowThreadQuit>(event),
                                "unexpected WM_QUIT");
                        if (std::holds_alternative<platform::WindowMinimized>(event))
                        {
                            rebuild = true;
                        }
                        if (const auto* key = std::get_if<platform::KeyChanged>(&event);
                            key && key->pressed && key->key == platform::Key::Enter)
                        {
                            visible = !visible;
                            dirty = true;
                        }
                    }
                    const auto size = FromWindow(window.GetClientExtent());
                    const rhi::Extent2D client{size.width, size.height};
                    if (!size.width || !size.height)
                    {
                        if (!paused)
                        {
                            std::cout << "Composition paused" << std::endl;
                        }
                        paused = true;
                    }
                    else
                    {
                        if (paused || rebuild || chain.GetInfo().extent != client)
                        {
                            if (!Rebuild(chain, client))
                            {
                                rebuild = true;
                                Require(!window.WaitForEvents(kRetryMs), "window wait failed");
                                continue;
                            }
                            bg.reset();
                            dirty = true;
                            paused = false;
                            rebuild = false;
                        }
                        if (dirty)
                        {
                            if (!bg)
                            {
                                bg.emplace(device, client, shader, chain.GetInfo().format);
                            }
                            const auto result = Render(ui, device, chain, *bg, visible);
                            dirty = result != FrameResult::Composed;
                            rebuild = result == FrameResult::Rebuild;
                            if (rebuild)
                            {
                                std::cout << "Composition expired generation "
                                          << chain.GetInfo().generation << std::endl;
                            }
                        }
                    }
                    const auto delay = dirty && !paused ? kRetryMs : kIdleWaitMs;
                    Require(!window.WaitForEvents(delay), "window wait failed");
                }
            });
    }
}
