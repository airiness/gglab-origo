#include "GraphOverlayImpl.h"

#include "OffscreenBatch.h"
#include "SandboxShader.h"
#include "shaders/GraphCompositeAbi.h"

#include <SandboxOverlay/Composite.h>
#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/devtools/GraphInspector.h>
#include <origo/app/ImGuiInput.h>
#include <origo/rhi/RhiError.h>

#include <algorithm>
#include <iostream>
#include <utility>

namespace origo::sandbox
{
    namespace overlay
    {
        constexpr uint64_t kWaitNs = 5'000'000'000;

        void Check(const std::optional<rhi::RhiError>& error)
        {
            if (error)
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
        }

        void Wait(rhi::Device& device, rhi::SyncPoint point)
        {
            core::Require(Take(device.GetGraphicsQueue().Wait(point, kWaitNs)) ==
                              rhi::CompletionStatus::Completed,
                          "graph overlay frame did not complete");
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
          renderer(device, *Take(LoadShaderBytes("DevtoolsOverlay/ImGui.orsc"))),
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
            std::cout << "Triangle unavailable: " << rhi::FormatError(*error) << std::endl;
        }
        Composition frame;
        const auto staging = renderer.AddFontUpload(frame.ImGuiView(), *io.Fonts);
        auto batch = Take(rg::RecordOffscreen(Take(frame.graph.Compile()), device, frame.imports,
                                              frame.callbacks));
        static_cast<void>(Take(SubmitOffscreenBatch(batch)));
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
        ImVec2 size{static_cast<float>(kMenu.width), static_cast<float>(kMenu.height)};
#if ORIGO_SANDBOX_PROFILING
        if (profile && profile->Visible())
        {
            size.x =
                std::clamp(io.DisplaySize.x - profile->CompactWidth() - 2 * kMenu.x, 1.0f, size.x);
            size.y = std::clamp(io.DisplaySize.y - profile->BottomHeight() - kMenu.y, 1.0f, size.y);
        }
#endif
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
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
                        devtools::GraphSubmissionLabel{"Independent submission",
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
#if ORIGO_SANDBOX_PROFILING
        if (profile)
        {
            profile->Draw();
        }
#endif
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
             rg::GraphicsCallback{
                 [=, this](rg::GraphicsContext& commands)
                 {
                     const CompositePush push{};
                     const std::array views{rg::ViewBinding{sampled, Kind::SampledTexture,
                                                            offsetof(CompositePush, textureIndex)}};
                     static_cast<void>(
                         commands.Draw(color.token, compositePipeline.GetHandle(),
                                       Draw(3, extent, {0, 0, extent.width, extent.height}),
                                       {{}, core::Bytes(push), views, {}}, "Composite background"));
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
#if ORIGO_SANDBOX_PROFILING
        if (profile && profile->NeedsStartTime())
        {
            startNs = SandboxProfile::NowNs();
        }
#endif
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
        auto pending =
            std::make_shared<SubmittedOutput>(SubmittedOutput{CaseName(CaseOf(menu.active.value())),
                                                              sceneSubmission,
                                                              sceneSubmission,
                                                              rg::SnapshotGraph(plan, {}),
                                                              {}});
        const PresentedOutput presentation{info, *menu.active, output.drawCount, menu.showInspector,
                                           false};
        std::vector<rg::RecordedReadback> readbacks;
        std::vector<rg::CaptureReadback> captures;

        auto acquired = swapchain.Acquire(kAcquireNs);
        if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
        {
#if ORIGO_SANDBOX_PROFILING
            if (profile)
            {
                profile->Finish({}, *status);
            }
#endif
            return *status == rhi::AcquireStatus::OutOfDate
                       ? std::optional{rhi::PresentStatus::OutOfDate}
                       : std::nullopt;
        }
        auto image = Take(std::move(acquired));
        const bool suboptimal = image.IsSuboptimal();
        rg::RecordingOptions options;
#if ORIGO_SANDBOX_PROFILING
        if (profile)
        {
            options = profile->Options(true);
        }
#endif
        auto recorded = rg::RecordWindowed(plan, device, swapchain, std::move(image), frame.imports,
                                           frame.callbacks, options);
        if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            windowImage.SetAcquiredForReturn(std::move(image));
            Check(*error);
        }
        windowBatch.emplace(std::get<rg::ExecutionBatch>(std::move(recorded)));
        if (output.vertices)
        {
            windowVertices.emplace(std::move(*output.vertices));
        }
        Check(windowBatch->GetRecordingError());
        auto submission = windowBatch->SubmitWindow(readbacks, captures, options.observation);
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
        auto& submitted = std::get<rhi::SubmittedImage>(submission);
        windowImage.SetPresentable(std::move(submitted.image));
        lastWindowUse = submitted.point;
        pending->outputPoint = submitted.point;
        std::move(*windowBatch).TransferRecording(pending->run, &pending->graph.synchronization);
        windowBatch.reset();
        windowVertices.reset();
        lastSubmission = std::move(pending);
        presenting = presentation;
        presenting->suboptimal = suboptimal;
#if ORIGO_SANDBOX_PROFILING
        if (profile)
        {
            profile->EndCpu();
        }
#endif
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
#if ORIGO_SANDBOX_PROFILING
        if (profile && presenting)
        {
            // Finish consumes the open operation once, including on a Present retry.
            profile->Finish({{lastSubmission, &lastSubmission->graph},
                             {lastSubmission, &lastSubmission->run},
                             sizeof(SubmittedOutput)});
        }
#endif
        if (windowImage.HasPending())
        {
            return Take(std::move(result));
        }
        const auto frame = std::exchange(presenting, std::nullopt);
#if ORIGO_SANDBOX_PROFILING
        if (profile && frame)
        {
            const auto* status = std::get_if<std::optional<rhi::PresentStatus>>(&result);
            profile->SettlePresentation(lastSubmission->outputPoint,
                                        status ? *status : std::nullopt);
        }
#endif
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

    GraphOverlay::GraphOverlay(rhi::Device& device, [[maybe_unused]] bool profileDiagnostics)
        : m_Impl(std::make_unique<Impl>(device))
    {
#if ORIGO_SANDBOX_PROFILING
        m_Impl->diagnostics = profileDiagnostics;
#endif
    }
    GraphOverlay::~GraphOverlay() = default;

    bool GraphOverlay::ConsumesEscape() const
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        return ImGui::GetIO().WantTextInput ||
               ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    }

    void GraphOverlay::Input(const platform::WindowEvent& event)
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        auto& io = ImGui::GetIO();
#if ORIGO_SANDBOX_PROFILING
        if (const auto* button = std::get_if<platform::PointerButtonChanged>(&event))
        {
            const auto mask = 1u << static_cast<unsigned>(button->button);
            m_Impl->uiButtons =
                button->pressed ? m_Impl->uiButtons | mask : m_Impl->uiButtons & ~mask;
        }
        // Win32 also releases capture after a normal button-up. Preserve its pending click.
        const auto* focus = std::get_if<platform::FocusChanged>(&event);
        if ((focus && !focus->focused) ||
            std::holds_alternative<platform::WindowMinimized>(event) ||
            (m_Impl->uiButtons && std::holds_alternative<platform::PointerCaptureLost>(event)))
        {
            m_Impl->uiButtons = 0;
            if (m_Impl->profile)
            {
                m_Impl->profile->CancelInput();
            }
            io.ClearEventsQueue();
            io.ClearInputKeys();
            io.ClearInputMouse();
        }
#endif
        app::FeedImGuiInput(io, event);
    }

    bool GraphOverlay::SuspendProfile()
    {
#if ORIGO_SANDBOX_PROFILING
        if (m_Impl->profile)
        {
            m_Impl->profile->Boundary();
            return m_Impl->profile->Pending();
        }
#endif
        return false;
    }

    void GraphOverlay::CloseProfile()
    {
#if ORIGO_SANDBOX_PROFILING
        if (m_Impl->profile)
        {
            m_Impl->profile->Close();
        }
#endif
    }

    std::optional<rhi::PresentStatus> GraphOverlay::RenderWindow(rhi::Swapchain& swapchain)
    {
#if ORIGO_SANDBOX_PROFILING
        try
        {
            return m_Impl->RenderWindow(swapchain);
        }
        catch (...)
        {
            if (m_Impl->profile)
            {
                m_Impl->profile->FailAttempt();
            }
            throw;
        }
#else
        return m_Impl->RenderWindow(swapchain);
#endif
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
