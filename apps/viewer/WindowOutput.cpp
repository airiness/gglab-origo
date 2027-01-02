#include "WindowOutput.h"
#if ORIGO_VIEWER_CAPTURE
#include "WindowCapture.h"
#endif
#if ORIGO_VIEWER_PROFILING
#include "ViewerProfile.h"
#endif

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
                              rg::ExecutionObservation* execution, rg::TimingRequest* timing,
                              std::optional<rhi::Extent2D> fitSource)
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
            {target, info.extent, info.format, render::SceneOutputEncoding::Srgb, fitSource}));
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
        const auto sceneExtent = fitSource.value_or(info.extent);
        const auto& resources = plan.GetResources();
        const auto& input = std::get<rhi::TextureDesc>(resources[source.resource].spec);
        const auto& attachment =
            std::get<rhi::TextureDesc>(resources[target.GetResourceIndex()].spec);
        core::Require(rhi::GetMipExtent(input, 0) == sceneExtent &&
                          rhi::GetMipExtent(attachment, 0) == info.extent &&
                          attachment.format == info.format,
                      "Output plan differs from the frozen scene or surface");
        const auto& ranges = resources[source.resource].initial.ranges;
        core::Require(ranges.size() == 1 && ranges.front().contentRevision &&
                          *ranges.front().contentRevision == view.color.GetContentRevision(),
                      "Output did not import the submitted Scene Color revision");
        core::Require(!work ||
                          (work->scene == publication.sceneId &&
                           work->sequence == publication.sequence &&
                           work->colorRevision == view.color.GetContentRevision() && !work->point),
                      "Work observation names a different Scene Color");
        // Prepare shared ownership before enqueue. Readers alias only the immutable graph
        // and run, even if presentation is retried or the next output replaces m_Last.
        auto pending = std::make_shared<OutputSubmission>(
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

        pending->sceneExtent = sceneExtent;
        m_AcquireStatus = m_Submission.Acquire();
        if (m_AcquireStatus)
        {
#if ORIGO_VIEWER_CAPTURE
            if (m_Capture)
            {
                m_Capture->Skipped(publication, *m_AcquireStatus);
            }
#endif
            return;
        }
        // The batch can outlive this call if recording or submission fails.
        m_Color.emplace(std::move(view.color));
        if (overlay)
        {
            m_Vertices.emplace(std::move(overlay->vertices));
        }
        try
        {
            pending->point = m_Submission.Submit(
                plan, imports, callbacks, &pending->run,
                pending->graph ? &pending->graph->synchronization : nullptr, execution, timing);
        }
        catch (...)
        {
            ReleaseSettledInputs();
            throw;
        }
        m_Last = std::move(pending);
        ReleaseSettledInputs();
        if (work)
        {
            work->point = m_Last->point;
        }
        m_SceneSequenceWithoutOutput.reset();
#if ORIGO_VIEWER_CAPTURE
        if (m_Capture && execution)
        {
            m_Capture->Output(*m_Last, *execution, timing);
        }
#endif
        Settle();
    }

#if ORIGO_VIEWER_PROFILING
    void OutputSubmission::ReportPresentation(ViewerProfile& profile) const
    {
        // A first-call failure bypasses FinishOutput. On a retry the attempt is
        // already closed, so Imported is inert and only the pending row is settled.
        if (presentationFailed)
        {
            profile.Imported(scenePoint, colorRevision);
        }
        profile.SettlePresentation(scene, sceneSequence, point, presentation);
    }

    void WindowOutput::PublishGraphs(devtools::ProfileInspection& inspection,
                                     profiling::Handle handle,
                                     const render::ScenePublishReceipt& scene,
                                     const rhi::Queue& queue) const noexcept
    {
        const auto view = inspection.Preview(handle);
        if (!view.sample || view.sample->scene != scene.sceneId ||
            view.sample->sequence != scene.sequence || !queue.Owns(scene.point) ||
            view.scene.key.submission.point != scene.point.GetValue())
        {
            return;
        }
        const auto publish = [&](devtools::ProfileGraphKey key, devtools::GraphSource source)
        {
            if (source.recorded &&
                (!source.recorded->point || !queue.Owns(*source.recorded->point) ||
                 source.recorded->point->GetValue() != key.submission.point))
            {
                source = {};
            }
            static_cast<void>(inspection.Publish(handle, key, std::move(source)));
        };
        if (!std::holds_alternative<std::monostate>(scene.graphDiagnostics))
        {
            const auto* graph = std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                &scene.graphDiagnostics);
            if (graph && *graph)
            {
                const auto& base = (*graph)->baseBarriers;
                publish(view.scene.key, {{*graph, &(*graph)->graph},
                                         {*graph, &(*graph)->run},
                                         sizeof(render::SceneGraphDiagnostics),
                                         {*graph, base ? &*base : nullptr}});
            }
            else
            {
                publish(view.scene.key, {});
            }
        }
        if (view.output.key.submission.point && m_Last && m_Last->graph &&
            m_Last->scene == scene.sceneId && m_Last->sceneSequence == scene.sequence &&
            queue.Owns(m_Last->point) && queue.Owns(m_Last->scenePoint) &&
            m_Last->point.GetValue() == view.output.key.submission.point &&
            m_Last->scenePoint.GetValue() == view.sample->producerPoint &&
            m_Last->colorRevision == view.sample->producerColor)
        {
            // WindowSubmission uses only imports, with no transient pool or captures.
            publish(view.output.key, {{m_Last, &*m_Last->graph},
                                      {m_Last, &m_Last->run},
                                      sizeof(OutputSubmission),
                                      {m_Last, &m_Last->graph->synchronization.barriers}});
        }
    }
#endif

    void WindowOutput::ReleaseSettledInputs() noexcept
    {
        if (!m_Submission.HasPendingBatch())
        {
            m_Color.reset();
            m_Vertices.reset();
        }
    }

    void WindowOutput::Settle()
    {
        std::optional<rhi::PresentStatus> status;
        try
        {
            status = m_Submission.Settle();
        }
        catch (...)
        {
            ReleaseSettledInputs();
            if (!IsPending())
            {
                // Failure while returning a cancelled image does not belong to m_Last.
                if (m_Last && !m_SceneSequenceWithoutOutput)
                {
                    m_Last->presentationFailed = true;
#if ORIGO_VIEWER_CAPTURE
                    if (m_Capture)
                    {
                        m_Capture->Presented(*m_Last);
                    }
#endif
                    if (m_Report)
                    {
                        m_Report(*m_Last);
                    }
                }
            }
            throw;
        }
        ReleaseSettledInputs();
        if (status)
        {
            m_Last->presentation = status;
#if ORIGO_VIEWER_CAPTURE
            if (m_Capture)
            {
                m_Capture->Presented(*m_Last);
            }
#endif
            // A retry may succeed during shutdown, after the final window tick.
            if (m_Report)
            {
                m_Report(*m_Last);
            }
        }
    }
}
