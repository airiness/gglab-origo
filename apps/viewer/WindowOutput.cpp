#include "WindowOutput.h"

#include "ViewerError.h"
#include "ViewerWork.h"

#include <origo/core/Require.h>
#include <origo/rhi/RhiError.h>

namespace origo::viewer
{
    namespace rg = rendergraph;

    namespace
    {
        constexpr rg::ExecutionCapabilities kAttachments{.attachmentLoadStore = true};
    }

    void WindowOutput::Render(render::SceneSession& session, render::SceneViewReceipt view,
                              bool inspect, devtools::ImGuiRenderer* renderer,
                              const ImDrawData* draws, WorkOutput* work,
                              rg::ExecutionObservation* execution, rg::TimingRequest* timing)
    {
        core::Require(!IsPending(), "Output submission still holds a swapchain image");
        const auto& publication = view.publication;
        m_SceneSequenceWithoutOutput = publication.sequence;
        m_AcquireStatus.reset();
        const auto info = m_Swapchain.GetInfo();
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
        const auto target =
            graph.ImportAcquiredTexture("Swapchain",
                                        {info.extent.width, info.extent.height, info.format,
                                         rhi::TextureUsage::ColorAttachment},
                                        {});
        auto [color, source] = Take(session.AddCompositePass(
            graph, imports, callbacks, view.color,
            {target, info.extent, info.format, render::SceneOutputEncoding::Srgb}));
        const auto producer = source.state.get().GetLastUse();
        core::Require(producer && producer->GetValue() == publication.point.GetValue(),
                      "Output source point does not match its scene submission");
        std::optional<devtools::ImGuiDrawPass> overlay;
        if (renderer && draws)
        {
            auto pass = renderer->AddDrawPass({graph, imports, callbacks}, color.version,
                                              info.format, info.extent, *draws, "Viewer overlay");
            if (pass)
            {
                color = pass->output;
                overlay.emplace(std::move(*pass));
            }
        }
        graph.Export(color.version, {rg::Usage::Present}, rg::TextureRange{});
        const auto plan = Take(graph.Compile(kAttachments));
        const auto& ranges = plan.GetResources()[source.resource].initial.ranges;
        core::Require(ranges.size() == 1 && ranges.front().contentRevision &&
                          *ranges.front().contentRevision == view.color.GetContentRevision(),
                      "Output did not import the submitted Scene Color revision");
        core::Require(!work ||
                          (work->scene == publication.sceneId &&
                           work->sequence == publication.sequence &&
                           work->colorRevision == view.color.GetContentRevision() && !work->point),
                      "Work observation names a different Scene Color");
        auto pending = std::make_unique<OutputSubmission>(
            OutputSubmission{publication.sceneId,
                             publication.revision,
                             publication.sequence,
                             *producer,
                             *ranges.front().contentRevision,
                             publication.point,
                             info,
                             {},
                             overlay ? overlay->drawCount : 0,
                             inspect ? std::optional{rg::SnapshotGraph(plan, {})} : std::nullopt,
                             {}});

        m_AcquireStatus = m_Submission.Acquire();
        if (m_AcquireStatus)
        {
            return;
        }
        try
        {
            pending->point = m_Submission.Submit(
                plan, imports, callbacks, std::move(overlay), &pending->run,
                pending->graph ? &pending->graph->synchronization : nullptr, execution, timing);
        }
        catch (...)
        {
            // Recording can still borrow the scene until cancellation completes.
            if (IsPending())
            {
                m_Color.emplace(std::move(view.color));
            }
            throw;
        }
        m_Last = std::move(pending);
        if (work)
        {
            work->point = m_Last->point;
        }
        m_SceneSequenceWithoutOutput.reset();
        Settle();
    }

    void WindowOutput::Settle()
    {
        try
        {
            if (const auto status = m_Submission.Settle())
            {
                m_Last->presentation = status;
                // A retry may succeed during shutdown, after the final window tick.
                if (m_Report)
                {
                    m_Report(*m_Last);
                }
            }
        }
        catch (...)
        {
            if (!IsPending())
            {
                m_Color.reset();
            }
            throw;
        }
        if (!IsPending())
        {
            m_Color.reset();
        }
    }
}
