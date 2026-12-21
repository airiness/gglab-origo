#include "Composition.h"
#include <origo/rhi/test/TestWindow.h>
#include <format>
#include <iostream>

namespace origo::checks
{
    namespace
    {
        template <class T> T FromWindow(std::variant<T, platform::WindowError> result)
        {
            if (const auto* e = std::get_if<platform::WindowError>(&result))
            {
                throw std::runtime_error(
                    std::format("{}: Win32 error {}", e->operation, e->nativeCode));
            }
            return std::get<T>(std::move(result));
        }

        void Render(Composition& ui, rhi::Device& device, rhi::Swapchain& chain,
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
            auto image = Take(chain.Acquire(kWaitNs));
            auto recorded = rg::RecordWindowed(output, device, chain, std::move(image),
                                               frame.imports, frame.callbacks);
            if (!std::holds_alternative<rg::ExecutionBatch>(recorded))
            {
                auto cleanup = chain.CancelAcquired(std::move(image));
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&cleanup))
                {
                    static_cast<void>(Take(chain.Present(std::move(returned->image))));
                }
            }
            auto batch = Take(std::move(recorded));
            std::vector<rg::RecordedReadback> reads;
            std::vector<rg::CaptureReadback> captures;
            auto submitted = batch.SubmitWindow(reads, captures);
            if (!std::holds_alternative<rhi::SubmittedImage>(submitted) && batch.HasPendingList())
            {
                auto cleanup = batch.CancelWindow();
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&cleanup))
                {
                    static_cast<void>(Take(chain.Present(std::move(returned->image))));
                }
            }
            auto result = Take(std::move(submitted));
            const auto status = Take(chain.Present(std::move(result.image)));
            Wait(device, result.point);
            Require(status != rhi::PresentStatus::OutOfDate, "window presentation expired");
            ui.Retain(device, std::move(snap), batch, source, result.point,
                      overlay ? overlay->drawCount : 0);
            std::cout << std::format(
                             "Composed {}x{} generation={} inspector={} producer={} output={}",
                             size.width, size.height, info.generation, visible ? 1 : 0,
                             source.point.GetValue(), result.point.GetValue())
                      << std::endl;
        }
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
                bool dirty = true, paused = false, visible = false;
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
                        if (paused || chain.GetInfo().extent != client)
                        {
                            const auto generation = chain.GetInfo().generation;
                            Require(Take(chain.Rebuild(client)) == rhi::RebuildStatus::Rebuilt &&
                                        chain.GetInfo().extent == client &&
                                        chain.GetInfo().generation > generation,
                                    "resize or restore did not rebuild the chain");
                            bg.reset();
                            dirty = true;
                            paused = false;
                        }
                        if (dirty)
                        {
                            if (!bg)
                            {
                                bg.emplace(device, client, shader, chain.GetInfo().format);
                            }
                            Render(ui, device, chain, *bg, visible);
                            dirty = false;
                        }
                    }
                    Require(!window.WaitForEvents(250), "window wait failed");
                }
            });
    }
}
