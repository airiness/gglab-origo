#include "WindowOutput.h"

#include "ViewerError.h"

#include <origo/core/Require.h>
#include <origo/rhi/RhiError.h>

#include <iostream>

namespace origo::viewer
{
    namespace rg = rendergraph;

    namespace
    {
        constexpr uint64_t kAcquireTimeoutNs = 5'000'000;
        constexpr rg::ExecutionCapabilities kAttachments{.attachmentLoadStore = true};
    }

    void WindowOutput::Render(render::SceneSession& session, render::SceneViewReceipt view,
                              bool inspect, devtools::ImGuiRenderer* renderer,
                              const ImDrawData* draws)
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
        auto color = Take(session.AddCompositePass(
            graph, imports, callbacks, view.color,
            {target, info.extent, info.format, render::SceneOutputEncoding::Srgb}));
        const auto source = imports.front();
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
        auto pending = std::make_unique<OutputSubmission>(
            OutputSubmission{publication.sceneId,
                             publication.sequence,
                             *producer,
                             *ranges.front().contentRevision,
                             publication.point,
                             info,
                             {},
                             overlay ? overlay->drawCount : 0,
                             inspect ? std::optional{rg::SnapshotGraph(plan, {})} : std::nullopt,
                             {}});
        std::vector<rg::RecordedReadback> readbacks;
        std::vector<rg::CaptureReadback> captures;

        auto acquired = m_Swapchain.Acquire(kAcquireTimeoutNs);
        if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
        {
            m_AcquireStatus = *status;
            m_Rebuild = *status == rhi::AcquireStatus::OutOfDate;
            return;
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
        {
            throw std::runtime_error("acquire output submission: " + rhi::FormatError(*error));
        }
        m_CancelImage.emplace(std::get<rhi::AcquiredImage>(std::move(acquired)));
        m_Color.emplace(std::move(view.color));
        const bool suboptimal = m_CancelImage->IsSuboptimal();
        auto recorded = rg::RecordWindowed(plan, m_Device, m_Swapchain, std::move(*m_CancelImage),
                                           imports, callbacks);
        if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            // The acquisition remains ours on preflight failure.
            throw std::runtime_error("record output submission: " + rhi::FormatError(*error));
        }

        m_CancelImage.reset();
        m_CancelBatch.emplace(std::get<rg::ExecutionBatch>(std::move(recorded)));
        if (overlay)
        {
            m_Vertices.emplace(std::move(overlay->vertices));
        }
        if (const auto& error = m_CancelBatch->GetRecordingError())
        {
            throw std::runtime_error("record output submission: " + rhi::FormatError(*error));
        }
        auto submission = m_CancelBatch->SubmitWindow(readbacks, captures);
        if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submission))
        {
            // Return the image through the original batch before recording another frame.
            throw std::runtime_error("submit output submission: " +
                                     rhi::FormatError(rejected->error));
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&submission))
        {
            if (!m_CancelBatch->HasPendingList())
            {
                m_CancelBatch.reset();
                m_Vertices.reset();
                m_Color.reset();
            }
            throw std::runtime_error("submit output submission: " + rhi::FormatError(*error));
        }
        auto& submitted = std::get<rhi::SubmittedImage>(submission);
        m_Present.emplace(std::move(submitted.image));
        pending->point = submitted.point;
        std::move(*m_CancelBatch)
            .TransferRecording(pending->run,
                               pending->graph ? &pending->graph->synchronization : nullptr);
        m_CancelBatch.reset();
        m_Vertices.reset();
        // SubmitWindow records the real GPU read point before the CPU lease is released.
        m_Color.reset();
        m_Last = std::move(pending);
        m_SceneSequenceWithoutOutput.reset();
        m_Rebuild = suboptimal;
        Present();
    }

    bool WindowOutput::IsPending() const
    {
        return m_CancelBatch || m_CancelImage || m_Present;
    }

    void WindowOutput::Present()
    {
        auto result = m_Swapchain.Present(std::move(*m_Present));
        if (auto* rejected = std::get_if<rhi::PresentNotEnqueued>(&result))
        {
            m_Present.emplace(std::move(rejected->image));
            return;
        }
        m_Present.reset();
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            throw std::runtime_error("present output submission: " + rhi::FormatError(*error));
        }
        const auto status = std::get<rhi::PresentStatus>(result);
        m_Rebuild |= status != rhi::PresentStatus::Presented;
        if (!m_Returning)
        {
            m_Last->presentation = status;
        }
        m_Returning = false;
    }

    void WindowOutput::SettleReturn(rhi::SyncPoint point, rhi::PresentableImage image)
    {
        m_Returning = true;
        m_Present.emplace(std::move(image));
        std::cerr << "Viewer returned an acquired image at graphics point " << point.GetValue()
                  << '\n';
        Present();
    }

    void WindowOutput::Settle()
    {
        if (m_Present)
        {
            Present();
        }
        else if (m_CancelBatch)
        {
            auto result = m_CancelBatch->CancelWindow();
            if (std::holds_alternative<rg::ReturnNotEnqueued>(result))
            {
                return;
            }
            if (m_CancelBatch->HasPendingList())
            {
                throw std::runtime_error(rhi::FormatError(std::get<rhi::RhiError>(result)));
            }
            m_CancelBatch.reset();
            m_Vertices.reset();
            m_Color.reset();
            if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
            {
                SettleReturn(returned->point, std::move(returned->image));
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
        }
        else if (m_CancelImage)
        {
            auto result = m_CancelList ? m_Swapchain.CancelAcquired(std::move(*m_CancelImage),
                                                                    std::move(*m_CancelList))
                                       : m_Swapchain.CancelAcquired(std::move(*m_CancelImage));
            if (auto* rejected = std::get_if<rhi::CancelNotEnqueued>(&result))
            {
                m_CancelImage.emplace(std::move(rejected->image));
                m_CancelList.emplace(std::move(rejected->list));
                return;
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                if (error->kind != rhi::RhiErrorKind::DeviceLost &&
                    error->kind != rhi::RhiErrorKind::ExecutionUnknown)
                {
                    throw std::runtime_error(rhi::FormatError(*error));
                }
                m_CancelImage.reset();
                m_CancelList.reset();
                m_Color.reset();
                throw std::runtime_error(rhi::FormatError(*error));
            }
            m_CancelImage.reset();
            m_CancelList.reset();
            m_Color.reset();
            if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
            {
                SettleReturn(returned->point, std::move(returned->image));
            }
        }
    }
}
