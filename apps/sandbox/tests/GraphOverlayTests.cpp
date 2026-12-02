#include "ExitCode.h"
#include "GraphOverlayImpl.h"

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <algorithm>
#include <iostream>
#include <string_view>

namespace origo::sandbox::tests
{
    using namespace overlay;

    constexpr int kNoAdapter = 77;

    struct GraphOverlayTestAccess
    {
        static std::vector<std::byte> ReadOutput(GraphOverlay::Impl& overlay,
                                                 rg::TransientPool& pool, rhi::Extent2D extent,
                                                 bool showMenu)
        {
            constexpr auto format = rhi::TextureFormat::Rgba8Unorm;
            overlay.SetFormat(format);
            const auto v1 = overlay.RenderBackground();
            const auto stream = showMenu ? overlay.BuildMenu(extent, v1) : DrawStream{};
            Composition frame;
            std::optional<ExternalBuffer> vertices;
            const auto target =
                frame.graph.CreateTexture("Offscreen output", {extent.width, extent.height, format,
                                                               rhi::TextureUsage::ColorAttachment});
            const auto output = overlay.BuildOutput(frame, target, stream, vertices, extent);
            const auto plan = Take(frame.graph.Compile(kAttachments));
            auto planned = Take(rg::SnapshotGraph(plan));
            const auto footprint =
                Take(overlay.device.GetCopyFootprint({extent.width, extent.height}));
            rg::CapturePool captures(overlay.device, {1, footprint.sizeBytes});
            const std::array requests{
                rg::CaptureRequest{output.token, rg::PassBoundary::After, rg::TextureRange{}}};
            auto batch = Take(rg::RecordOffscreen(plan, overlay.device, frame.imports,
                                                  frame.callbacks, &pool, captures, requests));
            auto submitted = Submit(batch);
            Require(submitted.point.GetValue() == v1.GetValue() + 1,
                    "the captured output must use the next graphics submission after V1");
            if (showMenu)
            {
                using Access = rhi::Access;
                const auto& barriers = batch.GetRunRecord().barriers;
                Require(
                    stream.draws.size() >= 2 && stream.draws.back().vertexBase != 0 &&
                        planned.passes.size() == 2 && planned.passes[0].name == "Composite" &&
                        planned.passes[1].name == "Debug overlay" &&
                        std::ranges::any_of(barriers,
                                            [](const rg::RecordedBarrier& recorded)
                                            {
                                                const auto& barrier = recorded.barrier;
                                                return barrier.source.access ==
                                                           Access::ColorAttachmentWrite &&
                                                       barrier.destination.access ==
                                                           Access::ColorAttachmentReadWrite &&
                                                       barrier.texture &&
                                                       barrier.texture->before ==
                                                           barrier.texture->after;
                                            }),
                    "the overlay must use distinct draw offsets and a same-layout color barrier");
            }
            overlay.lastSubmission =
                SubmittedOutput{"Offscreen overlay", v1, submitted.point, std::move(planned)};
            Wait(overlay.device, submitted.point);
            Require(submitted.captures.size() == 1, "the output color capture was not submitted");
            return Take(submitted.captures.front().Read()).bytes;
        }

        static int Run(rhi::BackendKind backend, const std::optional<rhi::AdapterRequest>& adapter)
        {
            auto instance = Take(rhi::Instance::Create({.backend = backend}));
            const auto candidates =
                Take(instance.EnumerateAdapters({.bindless = kGraphOverlayBindings}));
            auto selection = rhi::SelectAdapters(candidates, adapter);
            if (selection.attempts.empty() && !adapter)
            {
                std::cout << "No adapter meets the graph overlay requirements.\n";
                return kNoAdapter;
            }
            auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
                selection, "graph overlay device", [&](const rhi::AdapterId& selected)
                { return instance.CreateDevice(selected, {.bindless = kGraphOverlayBindings}); }));
            std::cout << "Graph overlay adapter: " << device.GetAdapterInfo().name << '\n';
            {
                GraphOverlay overlay(device);
                rg::TransientPool pool(device);
                constexpr rhi::Extent2D extent{480, 320};
                ImDrawData drawData;
                drawData.DisplayPos = {10, 20};
                drawData.FramebufferScale = {2, 2};
                const auto clipped = ClipScissor({8, 19, 18, 26}, drawData, extent);
                Require(
                    !ClipScissor({20, 25, 20, 30}, drawData, extent) &&
                        !ClipScissor({-25, -20, 0, 10}, drawData, extent) && clipped &&
                        clipped->x == 0 && clipped->y == 0 && clipped->width == 16 &&
                        clipped->height == 12,
                    "empty and offscreen clip rectangles must be skipped and partial ones clamped");
                const auto without = ReadOutput(*overlay.m_Impl, pool, extent, false);
                overlay.m_Impl->showInspector = false;
                const auto hidden = ReadOutput(*overlay.m_Impl, pool, extent, true);
                overlay.m_Impl->showInspector = true;
                const auto with = ReadOutput(*overlay.m_Impl, pool, extent, true);
                const auto expected = Bytes(kBackground);
                Require(without.size() == size_t{extent.width} * extent.height * expected.size() &&
                            hidden.size() == without.size() && with.size() == without.size(),
                        "overlay fixtures must produce tightly packed RGBA8 targets");
                size_t changed = 0;
                size_t titleText = 0;
                size_t graphText = 0;
                size_t hiddenGraphText = 0;
                for (uint32_t y = 0; y < extent.height; ++y)
                {
                    for (uint32_t x = 0; x < extent.width; ++x)
                    {
                        const auto offset = (size_t{y} * extent.width + x) * expected.size();
                        const auto baseline = std::span(without).subspan(offset, expected.size());
                        const auto actual = std::span(with).subspan(offset, expected.size());
                        Require(std::ranges::equal(baseline, expected),
                                "compositing without the overlay must preserve the clear color");
                        if (!std::ranges::equal(actual, baseline))
                        {
                            Require(x >= kMenu.x && x < kMenu.x + kMenu.width && y >= kMenu.y &&
                                        y < kMenu.y + kMenu.height,
                                    "the overlay changed a pixel outside its menu");
                            ++changed;
                        }
                        if (x >= kMenu.x + 5 && x < kMenu.x + 96 && y >= kMenu.y &&
                            y < kMenu.y + 19 && std::to_integer<uint8_t>(actual[0]) > 180)
                        {
                            ++titleText;
                        }
                        if (x >= kMenu.x + 32 && x < kMenu.x + kMenu.width && y >= kMenu.y + 100 &&
                            y < kMenu.y + kMenu.height)
                        {
                            graphText += std::to_integer<uint8_t>(actual[0]) > 180;
                            hiddenGraphText += std::to_integer<uint8_t>(hidden[offset]) > 180;
                        }
                    }
                }
                Require(changed > 0 && titleText > 0 && graphText > 0 && hiddenGraphText == 0,
                        "the menu must draw inspector text only when the panel is visible");
                std::cout << "Graph overlay RGBA8 " << extent.width << 'x' << extent.height << ": "
                          << changed
                          << " menu pixels changed, all pixels outside the menu preserved\n";
            }
            Check(std::move(device).Shutdown());
            return static_cast<int>(ExitCode::Success);
        }
    };
}

int main(int argc, char** argv)
try
{
    using namespace origo;
    const std::string_view backend = argc >= 3 ? argv[2] : "";
    if ((argc != 3 && argc != 5) || std::string_view(argv[1]) != "--backend" ||
        (backend != "vulkan" && backend != "d3d12"))
    {
        std::cerr << "Usage: origo-sandbox-overlay-tests --backend vulkan|d3d12 [--adapter <id>]\n";
        return static_cast<int>(sandbox::ExitCode::InvalidArguments);
    }
    std::optional<rhi::AdapterRequest> adapter;
    if (argc == 5)
    {
        if (std::string_view(argv[3]) != "--adapter" ||
            !(adapter = rhi::ParseAdapterRequest(argv[4])))
        {
            std::cerr << "Expected --adapter followed by a valid adapter ID.\n";
            return static_cast<int>(sandbox::ExitCode::InvalidArguments);
        }
    }
    return sandbox::tests::GraphOverlayTestAccess::Run(
        backend == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12, adapter);
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return static_cast<int>(origo::sandbox::ExitCode::Failure);
}
