#include "GraphOverlayImpl.h"

#include "SandboxShader.h"
#include "shaders/GraphCompositeAbi.h"

#include <SandboxOverlay/Composite.h>
#include <origo/devtools/GraphInspector.h>

#include <iostream>

namespace origo::sandbox
{
    namespace overlay
    {
        constexpr uint64_t kWaitNs = 5'000'000'000;

        void Require(bool success, const char* message)
        {
            if (!success)
            {
                throw std::runtime_error(message);
            }
        }

        void Check(const std::optional<rhi::RhiError>& error)
        {
            if (error)
            {
                throw std::runtime_error(error->operation + ": " + error->message);
            }
        }

        void Wait(rhi::Device& device, rhi::SyncPoint point)
        {
            Require(Take(device.GetGraphicsQueue().Wait(point, kWaitNs)) ==
                        rhi::CompletionStatus::Completed,
                    "graph overlay frame did not complete");
        }

        rg::SubmittedGraph Submit(rg::ExecutionBatch& batch)
        {
            if (auto error = batch.GetRecordingError())
            {
                Check(batch.Cancel());
                Check(error);
            }
            auto submitted = batch.Submit();
            if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submitted))
            {
                Check(batch.Cancel());
                Check(rejected->error);
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&submitted);
                error && error->kind != rhi::RhiErrorKind::DeviceLost &&
                error->kind != rhi::RhiErrorKind::ExecutionUnknown)
            {
                Check(batch.Cancel());
            }
            return Take(std::move(submitted));
        }

    }

    using namespace overlay;
    using Format = rhi::TextureFormat;

    namespace
    {
        using Stage = rhi::PipelineStage;
        using Kind = rhi::DescriptorKind;
        using SandboxOverlayAbi::CompositePush;
        constexpr uint64_t kAcquireNs = 50'000'000;

        rhi::PresentStatus Present(rhi::Swapchain& swapchain, rhi::PresentableImage image)
        {
            std::optional pending(std::move(image));
            for (;;)
            {
                auto result = swapchain.Present(std::move(*pending));
                if (auto* retry = std::get_if<rhi::PresentNotEnqueued>(&result))
                {
                    pending.emplace(std::move(retry->image));
                    continue;
                }
                return Take(std::move(result));
            }
        }

        void CancelWindow(rhi::Swapchain& swapchain, rg::ExecutionBatch& batch)
        {
            for (;;)
            {
                auto result = batch.CancelWindow();
                if (std::holds_alternative<rg::ReturnNotEnqueued>(result))
                {
                    continue;
                }
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
                {
                    static_cast<void>(Present(swapchain, std::move(returned->image)));
                }
                else if (const auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    Check(*error);
                }
                return;
            }
        }

        void ReturnAcquisition(rhi::Swapchain& swapchain, rhi::AcquiredImage image)
        {
            std::optional pending(std::move(image));
            std::optional<rhi::CommandList> list;
            for (;;)
            {
                auto result = list ? swapchain.CancelAcquired(std::move(*pending), std::move(*list))
                                   : swapchain.CancelAcquired(std::move(*pending));
                if (auto* retry = std::get_if<rhi::CancelNotEnqueued>(&result))
                {
                    pending.emplace(std::move(retry->image));
                    list.emplace(std::move(retry->list));
                    continue;
                }
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
                {
                    static_cast<void>(Present(swapchain, std::move(returned->image)));
                }
                else if (const auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    Check(*error);
                }
                return;
            }
        }

        rhi::DrawArguments Draw(uint32_t count, rhi::Extent2D extent, rhi::Scissor scissor)
        {
            return {.vertexCount = count,
                    .viewport = {0, 0, static_cast<float>(extent.width),
                                 static_cast<float>(extent.height)},
                    .scissor = scissor};
        }

    }

    GraphOverlay::Impl::Impl(rhi::Device& device)
        : device(device), context(ImGui::CreateContext(), ImGui::DestroyContext),
          renderer(device,
                   std::as_bytes(std::span(*Take(LoadShaderBytes("DevtoolsOverlay/ImGui.orsc"))))),
          triangleShader(LoadDrawTriangle(device, kGraphOverlayBindings))
    {
        ImGui::SetCurrentContext(context.get());
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendRendererName = "Origo RHI";
        io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
        ImGui::StyleColorsDark();
        if (const auto* error = std::get_if<rhi::RhiError>(&triangleShader))
        {
            std::cout << "Triangle unavailable: " << error->operation << ": " << error->message
                      << std::endl;
        }
        Composition frame;
        const auto staging = renderer.AddFontUpload(frame.ImGuiView(), *io.Fonts);
        auto batch = Take(rg::RecordOffscreen(Take(frame.graph.Compile()), device, frame.imports,
                                              frame.callbacks));
        static_cast<void>(Submit(batch));
        io.Fonts->ClearTexData();
    }

    void GraphOverlay::Impl::SetFormat(Format next)
    {
        if (format == next)
        {
            return;
        }
        namespace scene = shader::ids::SandboxOverlay::Composite;
        const auto binding = device.GetBindlessInfo()->strategy;
        const auto composite =
            Take(LoadGraphicsShader({"SandboxOverlay/Composite.orsc",
                                     {scene::kProgramId, scene::kLayoutSignature},
                                     scene::kDefaultVariantId,
                                     0,
                                     scene::kDefaultVertexPushSizeBytes,
                                     0,
                                     scene::kDefaultFragmentPushSizeBytes},
                                    binding));
        compositePipeline = Take(composite.Create(device, next));
        format = next;
    }

    const ImDrawData& GraphOverlay::Impl::BuildMenu(rhi::Extent2D extent,
                                                    rhi::SyncPoint sceneSubmission)
    {
        ImGui::SetCurrentContext(context.get());
        auto& io = ImGui::GetIO();
        io.DisplaySize = {static_cast<float>(extent.width), static_cast<float>(extent.height)};
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({static_cast<float>(kMenu.x), static_cast<float>(kMenu.y)},
                                ImGuiCond_Always);
        ImGui::SetNextWindowSize(
            {static_cast<float>(kMenu.width), static_cast<float>(kMenu.height)}, ImGuiCond_Always);
        if (ImGui::Begin("Sandbox", nullptr,
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoCollapse))
        {
            DrawMenuControls(sceneSubmission);
            if (menu.showInspector)
            {
                ImGui::Separator();
                if (lastSubmission)
                {
                    const auto& record = *lastSubmission;
                    const std::array labels{
                        devtools::GraphSubmissionLabel{"Scene Submission",
                                                       record.scenePoint.GetValue()},
                        devtools::GraphSubmissionLabel{"Output Submission",
                                                       record.outputPoint.GetValue()}};
                    devtools::DrawGraphInspector(devtools::GraphInspection{
                        "Case", record.caseName, labels, record.graph, &record.run});
                }
                else
                {
                    devtools::DrawGraphInspector(std::nullopt);
                }
            }
        }
        ImGui::End();
        ImGui::Render();
        return *ImGui::GetDrawData();
    }

    rg::WriteResult<rg::TextureRange> GraphOverlay::Impl::AddComposite(Composition& frame,
                                                                       rg::TextureVersion out,
                                                                       rhi::Extent2D extent)
    {
        const auto input = frame.Import(*background);
        const auto pass = frame.graph.AddPass("Composite", rg::PassKind::Graphics);
        const auto sampled = frame.graph.Read(
            pass, input, {rg::Usage::Sampled, Stage::FragmentShader}, rg::TextureRange{});
        const auto color = frame.graph.UseAttachment(pass, out, {}, {});
        frame.callbacks.push_back(
            {pass,
             rg::GraphicsCallback{[=, this](rg::GraphicsContext& commands)
                                  {
                                      const CompositePush push{};
                                      const std::array views{
                                          rg::ViewBinding{sampled, Kind::SampledTexture,
                                                          offsetof(CompositePush, textureIndex)}};
                                      static_cast<void>(commands.Draw(
                                          color.token, compositePipeline.GetHandle(),
                                          Draw(3, extent, {0, 0, extent.width, extent.height}),
                                          {{}, Bytes(push), views, {}}, "Composite background"));
                                  }}});
        return color;
    }

    ComposedOutput GraphOverlay::Impl::BuildOutput(Composition& frame, rg::TextureVersion target,
                                                   const ImDrawData* menuDraws,
                                                   rhi::Extent2D extent)
    {
        const auto composited = AddComposite(frame, target, extent);
        if (menuDraws)
        {
            auto overlay = renderer.AddDrawPass(frame.ImGuiView(), composited.version, *format,
                                                extent, *menuDraws, "Debug overlay");
            if (overlay)
            {
                return {overlay->output, overlay->drawCount, std::move(overlay->vertices)};
            }
        }
        return {composited};
    }

    std::optional<rhi::PresentStatus> GraphOverlay::Impl::RenderWindow(rhi::Swapchain& swapchain)
    {
        if (lastWindowUse)
        {
            Wait(device, *lastWindowUse);
        }
        const auto info = swapchain.GetInfo();
        SetFormat(info.format);
        const auto sceneSubmission = RenderCase(info.extent);
        lastWindowUse = sceneSubmission;
        const auto& menuDraws = BuildMenu(info.extent, sceneSubmission);
        Composition frame;
        const auto target =
            frame.graph.ImportAcquiredTexture("Swapchain",
                                              {info.extent.width, info.extent.height, info.format,
                                               rhi::TextureUsage::ColorAttachment},
                                              {});
        const auto output = BuildOutput(frame, target, &menuDraws, info.extent);
        frame.graph.Export(output.color.version, {rg::Usage::Present}, rg::TextureRange{});
        const auto plan = Take(frame.graph.Compile(kAttachments));
        // Copy logical metadata before acquiring an image; attach the resolved recording on submit.
        auto planned = rg::SnapshotGraph(plan, {});

        auto acquired = swapchain.Acquire(kAcquireNs);
        if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
        {
            return *status == rhi::AcquireStatus::OutOfDate
                       ? std::optional{rhi::PresentStatus::OutOfDate}
                       : std::nullopt;
        }
        auto image = Take(std::move(acquired));
        const bool suboptimal = image.IsSuboptimal();
        auto recorded = rg::RecordWindowed(plan, device, swapchain, std::move(image), frame.imports,
                                           frame.callbacks);
        if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            ReturnAcquisition(swapchain, std::move(image));
            Check(*error);
        }
        auto batch = Take(std::move(recorded));
        if (auto error = batch.GetRecordingError())
        {
            CancelWindow(swapchain, batch);
            Check(error);
        }
        auto submission = batch.SubmitWindow();
        if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submission))
        {
            CancelWindow(swapchain, batch);
            Check(rejected->error);
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&submission);
            error && error->kind != rhi::RhiErrorKind::DeviceLost &&
            error->kind != rhi::RhiErrorKind::ExecutionUnknown)
        {
            CancelWindow(swapchain, batch);
        }
        auto submitted = Take(std::move(submission));
        const auto outputSubmission = submitted.graph.point;
        lastWindowUse = outputSubmission;
        auto recording = std::move(batch).TakeRecording();
        planned.synchronization = std::move(recording.synchronization);
        lastSubmission =
            SubmittedOutput{CaseName(CaseOf(menu.active.value())), sceneSubmission,
                            outputSubmission, std::move(planned), std::move(recording.run)};
        const auto result = Present(swapchain, std::move(submitted.image));
        const auto presentedAt = SandboxMenu::Clock::now();
        if (result == rhi::PresentStatus::OutOfDate)
        {
            return result;
        }
        menu.Presented(menu.active.value(), presentedAt);
        if (reportedColor != menu.active || reportedGeneration != info.generation ||
            reportedInspector != menu.showInspector)
        {
            const bool srgb = info.format == Format::Rgba8Srgb || info.format == Format::Bgra8Srgb;
            std::cout << "Graph overlay presented output submission " << outputSubmission.GetValue()
                      << " after scene submission " << sceneSubmission.GetValue() << " with "
                      << output.drawCount << " draws and " << lastSubmission->run.barriers.size()
                      << " barriers; case=" << lastSubmission->caseName
                      << " color=" << ColorName(*menu.active) << " extent=" << info.extent.width
                      << 'x' << info.extent.height << " generation=" << info.generation
                      << " encoding=" << (srgb ? "sRGB" : "UNORM")
                      << " inspector=" << menu.showInspector << " timeMs="
                      << std::chrono::duration_cast<std::chrono::milliseconds>(
                             presentedAt.time_since_epoch())
                             .count()
                      << std::endl;
            reportedColor = menu.active;
            reportedGeneration = info.generation;
            reportedInspector = menu.showInspector;
        }
        return suboptimal && result == rhi::PresentStatus::Presented
                   ? rhi::PresentStatus::Suboptimal
                   : result;
    }

    GraphOverlay::GraphOverlay(rhi::Device& device) : m_Impl(std::make_unique<Impl>(device))
    {
    }
    GraphOverlay::~GraphOverlay() = default;

    void GraphOverlay::MousePosition(float x, float y)
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        ImGui::GetIO().AddMousePosEvent(x, y);
    }

    void GraphOverlay::MouseButton(bool down)
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        ImGui::GetIO().AddMouseButtonEvent(0, down);
    }

    void GraphOverlay::Focus(bool focused)
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        ImGui::GetIO().AddFocusEvent(focused);
    }

    std::optional<rhi::PresentStatus> GraphOverlay::RenderWindow(rhi::Swapchain& swapchain)
    {
        return m_Impl->RenderWindow(swapchain);
    }
}
