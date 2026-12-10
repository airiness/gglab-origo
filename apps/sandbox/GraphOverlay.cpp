#include "GraphOverlayImpl.h"

#include "SandboxShader.h"
#include "shaders/GraphCompositeAbi.h"

#include <SandboxOverlay/Composite.h>
#include <origo/devtools/GraphInspector.h>

#include <iostream>
#include <utility>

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
        if (HasPendingWindowWork())
        {
            return SettleWindow(swapchain);
        }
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
        auto output = BuildOutput(frame, target, &menuDraws, info.extent);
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
            windowImage.SetAcquiredForReturn(std::move(image));
            Check(*error);
        }
        windowBatch.emplace(Take(std::move(recorded)));
        if (output.vertices)
        {
            windowVertices.emplace(std::move(*output.vertices));
        }
        Check(windowBatch->GetRecordingError());
        auto submission = windowBatch->SubmitWindow();
        if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submission))
        {
            Check(rejected->error);
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&submission))
        {
            if (!windowBatch->HasPendingList())
            {
                windowBatch.reset();
                windowVertices.reset();
            }
            Check(*error);
        }
        auto submitted = Take(std::move(submission));
        const auto outputSubmission = submitted.graph.point;
        lastWindowUse = outputSubmission;
        auto recording = std::move(*windowBatch).TakeRecording();
        windowBatch.reset();
        windowVertices.reset();
        planned.synchronization = std::move(recording.synchronization);
        lastSubmission =
            SubmittedOutput{CaseName(CaseOf(menu.active.value())), sceneSubmission,
                            outputSubmission, std::move(planned), std::move(recording.run)};
        presenting.emplace(
            PresentedOutput{info, *menu.active, output.drawCount, menu.showInspector, suboptimal});
        windowImage.SetPresentable(std::move(submitted.image));
        return SettleWindow(swapchain);
    }

    bool GraphOverlay::Impl::HasPendingWindowWork() const
    {
        return windowBatch || windowImage.HasPending();
    }

    std::optional<rhi::PresentStatus> GraphOverlay::Impl::SettleWindow(rhi::Swapchain& swapchain)
    {
        if (windowBatch)
        {
            auto result = windowBatch->CancelWindow();
            if (!windowBatch->HasPendingList())
            {
                windowBatch.reset();
                windowVertices.reset();
            }
            if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
            {
                lastWindowUse = returned->point;
                windowImage.SetPresentable(std::move(returned->image));
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                Check(*error);
            }
            return std::nullopt;
        }

        auto result = windowImage.Settle(swapchain);
        if (windowImage.HasPending())
        {
            return Take(std::move(result));
        }
        const auto frame = std::exchange(presenting, std::nullopt);
        auto status = Take(std::move(result));
        if (!frame || !status || *status == rhi::PresentStatus::OutOfDate)
        {
            return status;
        }
        const auto presentedAt = SandboxMenu::Clock::now();
        menu.Presented(frame->color, presentedAt);
        const auto& info = frame->target;
        if (reportedColor != frame->color || reportedGeneration != info.generation ||
            reportedInspector != frame->inspector)
        {
            const bool srgb = info.format == Format::Rgba8Srgb || info.format == Format::Bgra8Srgb;
            std::cout << "Graph overlay presented output submission "
                      << lastSubmission->outputPoint.GetValue() << " after scene submission "
                      << lastSubmission->scenePoint.GetValue() << " with " << frame->drawCount
                      << " draws and " << lastSubmission->run.barriers.size()
                      << " barriers; case=" << lastSubmission->caseName
                      << " color=" << ColorName(frame->color) << " extent=" << info.extent.width
                      << 'x' << info.extent.height << " generation=" << info.generation
                      << " encoding=" << (srgb ? "sRGB" : "UNORM")
                      << " inspector=" << frame->inspector << " timeMs="
                      << std::chrono::duration_cast<std::chrono::milliseconds>(
                             presentedAt.time_since_epoch())
                             .count()
                      << std::endl;
            reportedColor = frame->color;
            reportedGeneration = info.generation;
            reportedInspector = frame->inspector;
        }
        return frame->suboptimal ? rhi::PresentStatus::Suboptimal : *status;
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

    bool GraphOverlay::HasPendingWindowWork() const
    {
        return m_Impl->HasPendingWindowWork();
    }

    std::optional<rhi::PresentStatus> GraphOverlay::SettleWindow(rhi::Swapchain& swapchain)
    {
        return m_Impl->SettleWindow(swapchain);
    }
}
