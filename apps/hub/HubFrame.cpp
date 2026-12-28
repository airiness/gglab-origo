#include "HubFrame.h"

#include <origo/core/Require.h>

#include <cmath>
#include <format>
#include <stdexcept>

namespace origo::hub
{
    void HubOutput::ReleaseSettledVertices() noexcept
    {
        if (!m_Submission.HasPendingBatch())
        {
            m_Vertices.reset();
        }
    }

    rhi::SyncPoint HubOutput::Submit(HubFrame& frame)
    {
        core::Require(!m_Submission.HasPendingBatch(),
                      "Previous Hub batch still needs cancellation");
        if (frame.overlay)
        {
            m_Vertices.emplace(std::move(frame.overlay->vertices));
        }
        try
        {
            const auto point = m_Submission.Submit(frame.plan, frame.imports, frame.callbacks);
            m_Vertices.reset();
            return point;
        }
        catch (...)
        {
            ReleaseSettledVertices();
            throw;
        }
    }

    std::optional<rhi::PresentStatus> HubOutput::Settle()
    {
        try
        {
            const auto status = m_Submission.Settle();
            ReleaseSettledVertices();
            return status;
        }
        catch (...)
        {
            ReleaseSettledVertices();
            throw;
        }
    }

    HubFrame BuildFrame(const rhi::SwapchainInfo& target, devtools::ImGuiRenderer& renderer,
                        const ImDrawData& draws)
    {
        namespace rg = rendergraph;
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
        const auto image =
            graph.ImportAcquiredTexture("Swapchain",
                                        {target.extent.width, target.extent.height, target.format,
                                         rhi::TextureUsage::ColorAttachment},
                                        {});
        const auto clear = graph.AddPass("Hub background", rg::PassKind::Graphics);
        // Match ImGui's sRGB palette on both sRGB and plain UNORM swapchain targets.
        const bool srgb = target.format == rhi::TextureFormat::Rgba8Srgb ||
                          target.format == rhi::TextureFormat::Bgra8Srgb;
        const auto channel = [srgb](float byte)
        {
            const float encoded = byte / 255.0f;
            if (!srgb)
            {
                return encoded;
            }
            return encoded <= 0.04045f ? encoded / 12.92f
                                       : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
        };
        const auto background = graph.UseAttachment(
            clear, image, {}, {.clearColor = {channel(18), channel(24), channel(33), 1.0f}});
        auto ui = renderer.AddDrawPass({graph, imports, callbacks}, background.version,
                                       target.format, target.extent, draws, "Hub controls");
        graph.Export(ui ? ui->output.version : background.version, {rg::Usage::Present},
                     rg::TextureRange{});
        auto plan = graph.Compile({.attachmentLoadStore = true});
        if (const auto* error = std::get_if<rg::GraphDiagnostic>(&plan))
        {
            throw std::runtime_error(std::format("Hub graph diagnostic {} (layer {})",
                                                 static_cast<int>(error->code),
                                                 static_cast<int>(error->layer)));
        }
        return {std::get<rg::ExecutionPlan>(std::move(plan)), std::move(imports),
                std::move(callbacks), std::move(ui)};
    }
}
