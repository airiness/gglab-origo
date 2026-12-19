#include "GraphOverlayImpl.h"
#include "OffscreenBatch.h"

#include "shaders/GraphCompositeAbi.h"

#include <origo/core/Bytes.h>
#include <origo/rhi/RhiError.h>

#include <SandboxOverlay/Composite.h>
#include <algorithm>
#include <iostream>

namespace origo::sandbox
{
    using namespace overlay;

    SandboxCase CaseOf(CaseColor color)
    {
        switch (color)
        {
        case CaseColor::Red:
        case CaseColor::Cyan:
            return SandboxCase::Clear;
        case CaseColor::Triangle:
            return SandboxCase::Triangle;
        default:
            return SandboxCase::Diagnostics;
        }
    }

    const char* CaseName(SandboxCase selection)
    {
        switch (selection)
        {
        case SandboxCase::Clear:
            return "Clear";
        case SandboxCase::Triangle:
            return "Triangle";
        case SandboxCase::Diagnostics:
            return "Graph diagnostics";
        }
        return "";
    }

    const char* ColorName(CaseColor color)
    {
        switch (color)
        {
        case CaseColor::Red:
            return "red";
        case CaseColor::Cyan:
            return "cyan";
        case CaseColor::Triangle:
            return "triangle";
        case CaseColor::Default:
            return "default";
        case CaseColor::Alternate:
            return "alternate";
        case CaseColor::Quadrants:
            return "quadrants";
        }
        return "";
    }

    CaseColor SandboxMenu::NextColor(Clock::time_point now) const
    {
        if (requested == SandboxCase::Clear)
        {
            return firstRed && now - *firstRed >= std::chrono::seconds(1) ? CaseColor::Cyan
                                                                          : CaseColor::Red;
        }
        if (requested == SandboxCase::Triangle)
        {
            return CaseColor::Triangle;
        }
        return quadrants   ? CaseColor::Quadrants
               : alternate ? CaseColor::Alternate
                           : CaseColor::Default;
    }

    void SandboxMenu::Submitted(CaseColor color)
    {
        active = color;
        if (CaseOf(color) != SandboxCase::Clear)
        {
            firstRed.reset();
        }
    }

    void SandboxMenu::Presented(CaseColor color, Clock::time_point now)
    {
        if (color == CaseColor::Red && !firstRed)
        {
            firstRed = now;
        }
    }

    void GraphOverlay::Impl::DrawMenuControls(rhi::SyncPoint sceneSubmission)
    {
        const auto* error = std::get_if<rhi::RhiError>(&triangleShader);
        if (trianglePipelineError)
        {
            error = &*trianglePipelineError;
        }
        for (const auto selection :
             {SandboxCase::Clear, SandboxCase::Triangle, SandboxCase::Diagnostics})
        {
            if (selection != SandboxCase::Clear)
            {
                ImGui::SameLine();
            }
            ImGui::BeginDisabled(selection == SandboxCase::Triangle && error);
            if (ImGui::RadioButton(CaseName(selection), selection == CaseOf(menu.active.value())))
            {
                menu.requested = selection;
            }
            ImGui::EndDisabled();
        }
#if ORIGO_SANDBOX_PROFILING
        if (ImGui::GetWindowWidth() >= 400)
        {
            ImGui::SameLine();
        }
        if (ImGui::Button("Profiler"))
        {
            if (!profile)
            {
                profile = std::make_unique<SandboxProfile>(device, diagnostics);
            }
            else
            {
                profile->Toggle();
            }
        }
#endif
        ImGui::Checkbox("Inspector", &menu.showInspector);
        if (CaseOf(menu.active.value()) == SandboxCase::Diagnostics)
        {
            ImGui::SameLine();
            if (ImGui::Checkbox("Alternate", &menu.alternate))
            {
                std::cout << "Graph overlay background change queued after scene submission "
                          << sceneSubmission.GetValue() << std::endl;
            }
            ImGui::SameLine();
            ImGui::Checkbox("Quadrants", &menu.quadrants);
        }
        ImGui::Text("%s | %s",
                    device.GetBindlessInfo()->strategy == rhi::BindlessStrategy::VulkanMutableV1
                        ? "Vulkan"
                        : "D3D12",
                    device.GetAdapterInfo().name.c_str());
        if (error)
        {
            ImGui::TextWrapped("Triangle unavailable: %s", rhi::FormatError(*error).c_str());
        }
    }

    rhi::SyncPoint GraphOverlay::Impl::RenderCase(rhi::Extent2D extent)
    {
        constexpr auto colorFormat = rhi::TextureFormat::Rgba8Unorm;
        if (!background || background->desc.width != extent.width ||
            background->desc.height != extent.height)
        {
            background.emplace(device, rhi::TextureDesc{extent.width, extent.height, colorFormat,
                                                        rhi::TextureUsage::ColorAttachment |
                                                            rhi::TextureUsage::Sampled,
                                                        "Case color"});
        }

        auto color = menu.NextColor(SandboxMenu::Clock::now());
        if (color == CaseColor::Triangle && !trianglePipeline)
        {
            auto created =
                std::get<GraphicsShader>(triangleShader).Create(device, background->desc.format);
            if (const auto* error = std::get_if<rhi::RhiError>(&created))
            {
                if (error->kind == rhi::RhiErrorKind::DeviceLost ||
                    error->kind == rhi::RhiErrorKind::ExecutionUnknown)
                {
                    Check(*error);
                }
                trianglePipelineError = *error;
                std::cout << "Triangle pipeline unavailable: " << rhi::FormatError(*error)
                          << std::endl;
                menu.requested = CaseOf(menu.active.value());
                color = menu.NextColor(SandboxMenu::Clock::now());
            }
            else
            {
                trianglePipeline = std::get<rhi::OwnedGraphicsPipeline>(std::move(created));
            }
        }

        rg::RecordingOptions options;
#if ORIGO_SANDBOX_PROFILING
        if (profile)
        {
            profile->Begin(color, extent, menu.showInspector, startNs);
            options = profile->Options(false);
        }
#endif
        Composition frame;
        const auto target = frame.Import(*background);
        const auto pass = frame.graph.AddPass(CaseName(CaseOf(color)), rg::PassKind::Graphics);
        rg::AttachmentOps ops;
        switch (color)
        {
        case CaseColor::Red:
            ops.clearColor = {1, 0, 0, 1};
            break;
        case CaseColor::Cyan:
            ops.clearColor = {0, 1, 1, 1};
            break;
        case CaseColor::Default:
        case CaseColor::Alternate:
        {
            constexpr std::array<uint8_t, 4> alternate{96, 32, 64, 255};
            std::ranges::transform(color == CaseColor::Alternate ? alternate : kBackground,
                                   ops.clearColor.begin(),
                                   [](uint8_t value) { return value / 255.0f; });
            break;
        }
        default:
            break;
        }
        const auto output = frame.graph.UseAttachment(pass, target, {}, ops);
        if (color == CaseColor::Triangle || color == CaseColor::Quadrants)
        {
            namespace ids = shader::ids::SandboxOverlay::Composite;
            if (color == CaseColor::Quadrants && !quadrantPipeline)
            {
                const auto shader =
                    Take(LoadGraphicsShader({"SandboxOverlay/Composite.orsc",
                                             {ids::kProgramId, ids::kLayoutSignature},
                                             ids::kQuadrantsVariantId,
                                             0,
                                             ids::kQuadrantsVertexPushSizeBytes,
                                             0,
                                             ids::kQuadrantsFragmentPushSizeBytes},
                                            device.GetBindlessInfo()->strategy));
                quadrantPipeline = Take(shader.Create(device, colorFormat));
            }
            frame.callbacks.push_back(
                {pass, rg::GraphicsCallback{
                           [=, this](rg::GraphicsContext& commands)
                           {
                               const rhi::DrawArguments draw{
                                   .vertexCount = 3,
                                   .viewport = {0, 0, static_cast<float>(extent.width),
                                                static_cast<float>(extent.height)},
                                   .scissor = {0, 0, extent.width, extent.height}};
                               if (color == CaseColor::Triangle)
                               {
                                   static_cast<void>(commands.Draw(
                                       output.token, trianglePipeline->GetHandle(), draw));
                               }
                               else
                               {
                                   const SandboxOverlayAbi::CompositePush push{
                                       0, extent.width / 2, extent.height / 2, 0};
                                   static_cast<void>(commands.Draw(
                                       output.token, quadrantPipeline->GetHandle(), draw,
                                       {{}, core::Bytes(push)}, "Orientation quadrants"));
                               }
                           }}});
        }
        frame.graph.Export(output.version, {rg::Usage::Sampled, rhi::PipelineStage::FragmentShader},
                           rg::TextureRange{});
        const auto plan = Take(frame.graph.Compile());
#if ORIGO_SANDBOX_PROFILING
        if (profile)
        {
            profile->PrepareGraph(plan);
        }
#endif
        auto batch =
            Take(rg::RecordOffscreen(plan, device, frame.imports, frame.callbacks, options));
        const auto submitted = Take(SubmitOffscreenBatch(batch, options.observation));
#if ORIGO_SANDBOX_PROFILING
        if (profile)
        {
            profile->Independent(batch, submitted, background->state.GetSnapshot());
        }
#endif
        if (menu.active != color)
        {
            std::cout << "Graph overlay background " << ColorName(color) << " at scene submission "
                      << submitted.GetValue() << std::endl;
        }
        menu.Submitted(color);
        return submitted;
    }
}
