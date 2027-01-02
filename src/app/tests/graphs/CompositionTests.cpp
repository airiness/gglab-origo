#include "Composition.h"
#include <origo/devtools/GraphInspector.h>
#include <origo/rhi/test/TestDevice.h>
#include <algorithm>
#include <iostream>

namespace origo::checks
{
    using Fixture = rhi::test::TestDevice;
    Composition::Composition(rhi::Device& device, std::span<const std::byte> shader,
                             Fixture* fixture)
        : renderer(device, shader)
    {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
        Frame frame;
        const auto staging =
            renderer.AddFontUpload({frame.graph, frame.imports, frame.callbacks}, *io.Fonts);
        const auto plan = frame.Compile();
        auto batch = frame.Record(device, plan);
        const auto uploaded = Submit(batch);
        if (fixture)
        {
            fixture->Complete(uploaded.point);
        }
        else
        {
            Wait(device, uploaded.point);
        }
        io.Fonts->ClearTexData();
    }
    std::optional<devtools::ImGuiDrawPass> Composition::Panel(Frame& frame, Color base,
                                                              rhi::TextureFormat format,
                                                              rhi::Extent2D size, bool visible)
    {
        auto& io = ImGui::GetIO();
        io.DisplaySize = {static_cast<float>(size.width), static_cast<float>(size.height)};
        ImGui::NewFrame();
        if (visible)
        {
            Require(previous.has_value(), "panel requires the previous completed graph");
            ImGui::SetNextWindowPos({32, 32});
            ImGui::SetNextWindowSize({360, 212});
            ImGui::SetNextWindowBgAlpha(1);
            if (ImGui::Begin("Inspector", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoMove))
            {
                const std::array labels{
                    devtools::GraphSubmissionLabel{"Independent", previous->input.point.GetValue()},
                    devtools::GraphSubmissionLabel{"Output", previous->run.point->GetValue()}};
                devtools::DrawGraphInspector(devtools::GraphInspection{
                    "Case", "Quadrants", labels, previous->graph, &previous->run, nullptr, true});
            }
            ImGui::End();
        }
        ImGui::Render();
        auto pass =
            renderer.AddDrawPass({frame.graph, frame.imports, frame.callbacks}, base.version,
                                 format, size, *ImGui::GetDrawData(), "Inspector");
        Require(pass.has_value() == visible && (!pass || pass->drawCount >= 2),
                "unexpected Inspector draw stream");
        return pass;
    }

    namespace
    {
        void CheckOverlay(const Snapshot& snap)
        {
            const auto& base = snap.graph.passes.front();
            const auto& overlay = snap.graph.passes.back();
            const auto color = std::ranges::find_if(base.accesses, [](const auto& access)
                                                    { return access.attachment.has_value(); });
            Require(color != base.accesses.end() && color->output && overlay.name == "Inspector" &&
                        std::ranges::any_of(overlay.accesses,
                                            [&](const auto& access)
                                            {
                                                return access.input == *color->output &&
                                                       access.attachment &&
                                                       access.attachment->load ==
                                                           rhi::AttachmentLoadOp::Load;
                                            }),
                    "Inspector must load the composite");

            const auto inspector = snap.graph.passes.size() - 1;
            Require(std::ranges::any_of(
                        snap.run.barriers,
                        [&](const auto& recorded)
                        {
                            const auto& b = recorded.barrier;
                            return b.resource == color->output->resource &&
                                   b.beforePass == inspector &&
                                   b.source.access == rhi::Access::ColorAttachmentWrite &&
                                   b.destination.access == rhi::Access::ColorAttachmentReadWrite &&
                                   b.texture && b.texture->before == b.texture->after;
                        }),
                    "missing same-layout color synchronization");
        }
    }

    void Composition::Retain(rhi::Device& device, Snapshot snap, rg::ExecutionBatch& batch,
                             Source source, rhi::SyncPoint point, size_t draws)
    {
        std::move(batch).TransferRecording(snap.run, &snap.graph.synchronization);
        VerifyOutput(device, snap, source, point);
        if (previous)
        {
            Require(previous->run.point->GetValue() < source.point.GetValue(),
                    "previous output reused");
        }
        Require(snap.graph.passes.size() == (draws ? 2u : 1u) &&
                    snap.run.commands.size() == draws + 1,
                "wrong pass or command count");
        if (draws)
        {
            CheckOverlay(snap);
        }
        previous.emplace(std::move(snap));
    }
    namespace
    {
        constexpr rhi::Extent2D kSize{480, 320};
        rg::TextureVersion Target(Frame& frame)
        {
            return frame.graph.CreateTexture(
                "Output", {kSize.width, kSize.height, kFormat,
                           rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySource});
        }
        void Contracts(std::span<const std::byte> shader, std::span<const std::byte> imgui)
        {
            Fixture fixture(kBindings, false, 1024 * 1024);
            auto& device = fixture.GetDevice();
            Composition ui(device, imgui, &fixture);
            Background bg(device, kSize, shader);
            Frame producer;
            bg.Produce(producer, true);
            const auto plan = producer.Compile();
            auto first = producer.Record(device, plan);
            fixture.Complete(Submit(first).point);
            const auto source = bg.Published();

            ImGui::GetIO().DisplaySize = {240, 80};
            ImGui::NewFrame();
            auto* list = ImGui::GetForegroundDrawList();
            auto add = [&](ImVec2 min, ImVec2 max)
            {
                list->PushClipRect(min, max);
                list->AddRectFilled({8, 19}, {240, 110}, IM_COL32_WHITE);
                list->PopClipRect();
            };
            add({20, 25}, {20, 30});
            add({-25, -20}, {0, 10});
            add({8, 19}, {18, 26});
            add({235, 88}, {270, 120});
            ImGui::Render();
            auto* data = ImGui::GetDrawData();
            data->DisplayPos = {10, 20};
            data->FramebufferScale = {2, 4};
            Frame frame;
            const auto base = bg.Composite(frame, Target(frame));
            const auto buffers = fixture.GetObservationCounts().liveBuffers;
            auto overlay =
                ui.renderer.AddDrawPass({frame.graph, frame.imports, frame.callbacks}, base.version,
                                        kFormat, kSize, *data, "Inspector");
            Require(overlay && overlay->drawCount == 2, "empty or offscreen clips survived");
            ImGui::NewFrame();
            ImGui::GetForegroundDrawList()->AddText({1, 1}, IM_COL32_WHITE, "Replacement");
            ImGui::Render();

            const auto output = frame.Compile();
            Snapshot snap{rg::SnapshotGraph(output, {}), {}, bg.Imported(frame, output)};
            rg::TransientPool pool(device);
            const auto before = fixture.GetRecordedDraws().size();
            auto batch = frame.Record(device, output, {.transients = &pool});
            if (const auto& error = batch.GetRecordingError())
            {
                CancelOffscreen(batch, *error);
            }
            fixture.RejectNextSubmit();
            const auto attempt = batch.Submit();
            if (const auto* error = std::get_if<rhi::RhiError>(&attempt))
            {
                CancelOffscreen(batch, *error);
            }
            Require(std::holds_alternative<rg::SubmitNotEnqueued>(attempt),
                    "expected the first submission to be rejected");
            // Observe the lease while pending, but only throw after settling the batch.
            const bool held = batch.HasPendingList() && !batch.GetRunRecord().point &&
                              fixture.GetObservationCounts().liveBuffers > buffers;
            const auto submitted = Submit(batch);
            Require(held, "vertex lease lost before settlement");
            const auto& draws = fixture.GetRecordedDraws();
            Require(draws.size() == before + 3, "replacement draw stream leaked into recording");
            // Subtract (10,20), scale by (2,4), then intersect [0,480) x [0,320).
            const auto& a = draws[before + 1].scissor;
            const auto& b = draws[before + 2].scissor;
            Require(a.x == 0 && a.y == 0 && a.width == 16 && a.height == 24 && b.x == 450 &&
                        b.y == 272 && b.width == 30 && b.height == 48,
                    "incorrect framebuffer scissors");
            ui.Retain(device, std::move(snap), batch, source, submitted.point, overlay->drawCount);
            overlay.reset();
            Require(fixture.GetObservationCounts().liveBuffers > buffers,
                    "released in-flight vertices");
            fixture.Complete(submitted.point);
            Require(!fixture.HasBackendViolations(), "invalid ImGui resource lifetime");

            // Corrupt the settled evidence, never the commands sent to the device.
            auto& snapshot = *ui.previous;
            const auto verify = [&] { CheckOverlay(snapshot); };
            auto& accesses = snapshot.graph.passes.back().accesses;
            const auto target = std::ranges::find_if(accesses, [](const auto& access)
                                                     { return access.attachment.has_value(); });
            target->attachment->load = rhi::AttachmentLoadOp::Clear;
            MustReject("Inspector must load the composite", verify);
            target->attachment->load = rhi::AttachmentLoadOp::Load;

            const auto background = snapshot.graph.passes.front().accesses.front().input.resource;
            for (auto& recorded : snapshot.run.barriers)
            {
                if (recorded.barrier.destination.access == rhi::Access::ColorAttachmentReadWrite)
                {
                    recorded.barrier.resource = background;
                }
            }
            MustReject("missing same-layout color synchronization", verify);
            snapshot.run.barriers.clear();
            MustReject("missing same-layout color synchronization", verify);
        }

        void CheckPanel(std::span<const std::byte> base, std::span<const std::byte> visible)
        {
            Require(base.size() == visible.size(), "different image sizes");
            size_t ink = 0;
            for (uint32_t y = 0; y < kSize.height; ++y)
            {
                for (uint32_t x = 0; x < kSize.width; ++x)
                {
                    const size_t pos = 4 * (y * kSize.width + x);
                    if (x < 32 || x >= 392 || y < 32 || y >= 244)
                    {
                        Require(std::ranges::equal(base.subspan(pos, 4), visible.subspan(pos, 4)),
                                "overlay damaged pixels outside the panel");
                    }
                    // Only the Inspector's first text line can draw white inside this box.
                    if (x >= 40 && x < 166 && y >= 40 && y < 54 &&
                        std::ranges::all_of(
                            visible.subspan(pos, 3),
                            [](auto channel) { return std::to_integer<int>(channel) > 200; }))
                    {
                        ++ink;
                    }
                }
            }
            Require(ink >= 75 && ink < 700, "missing or solid Inspector text");
        }
        void Hardware(rhi::Device& device, std::span<const std::byte> shader,
                      std::span<const std::byte> imgui)
        {
            Composition ui(device, imgui);
            Background bg(device, kSize, shader);
            rg::TransientPool pool(device);
            rg::CapturePool captures(device, {1, Take(device.GetCopyFootprint(bg.desc)).sizeBytes});
            auto render = [&](bool visible)
            {
                Frame producer;
                bg.Produce(producer, true);
                const auto plan = producer.Compile();
                auto first = producer.Record(device, plan);
                const auto submitted = Submit(first);
                const auto source = bg.Published();
                Require(source.point.GetValue() == submitted.point.GetValue(),
                        "background was not published");
                Frame frame;
                auto base = bg.Composite(frame, Target(frame));
                auto overlay = ui.Panel(frame, base, kFormat, kSize, visible);
                const auto output = frame.Compile();
                Snapshot snap{rg::SnapshotGraph(output, {}), {}, bg.Imported(frame, output)};
                const std::array reads{rg::CaptureRequest{(overlay ? overlay->output : base).token,
                                                          rg::PassBoundary::After,
                                                          rg::TextureRange{}}};
                auto batch = frame.Record(
                    device, output,
                    {.transients = &pool, .capturePool = &captures, .captures = reads});
                auto result = Submit(batch);
                ui.Retain(device, std::move(snap), batch, source, result.point,
                          overlay ? overlay->drawCount : 0);
                return ReadPixels(device, result, kSize);
            };
            const auto base = render(false);
            CheckPixels(base, kSize, true);
            CheckPanel(base, render(true));
            Require(render(false) == base, "hidden Inspector left stale pixels");
        }
    }
}
int main(int argc, char** argv)
{
    using namespace origo;
    using namespace origo::checks;
    try
    {
        Require(argc >= 4, "expected two shaders and test mode");
        const auto shader = ReadShader(argv[1]);
        const auto imgui = ReadShader(argv[2]);
        if (argc == 4 && std::string_view(argv[3]) == "--contracts")
        {
            Contracts(shader, imgui);
#if ORIGO_RHI_HAS_WIN32_SURFACE
            CheckWindowSettlement(shader, imgui);
#endif
            return 0;
        }
        const auto options = Parse(std::span(argv + 3, static_cast<size_t>(argc - 3)));
#if ORIGO_RHI_HAS_WIN32_SURFACE
        if (options.window)
        {
            return RunWindow(options, shader, imgui);
        }
#endif
        Require(!options.window, "window tests require Win32");
        auto instance = Take(rhi::Instance::Create({options.backend}));
        auto device = OpenDevice(instance, options);
        if (!device)
        {
            return kNoAdapter;
        }
        Hardware(*device, shader, imgui);
        Check(std::move(*device).Shutdown());
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
