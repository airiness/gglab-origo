#include <origo/app/WindowSubmission.h>

#include <origo/core/Require.h>
#include <origo/rhi/RhiError.h>

#include <chrono>
#include <iostream>

namespace origo::app
{
    namespace rg = rendergraph;

    bool WindowSubmission::NeedsRebuild() const
    {
        return m_Rebuild == Rebuild::Required || m_Rebuild == Rebuild::Suboptimal;
    }

    void WindowSubmission::OnRebuilt()
    {
        // A surface can remain suboptimal indefinitely. Retry once until resize, restore
        // or OutOfDate requires a fresh swapchain regardless of the previous retry.
        m_Rebuild = m_Rebuild == Rebuild::Suboptimal ? Rebuild::Retried : Rebuild::None;
    }

    std::optional<rhi::AcquireStatus> WindowSubmission::Acquire()
    {
        constexpr std::chrono::nanoseconds kAcquireTimeout = std::chrono::milliseconds(5);
        core::Require(!IsPending(), "Output submission still holds a swapchain image");
        auto acquired = m_Swapchain.Acquire(kAcquireTimeout.count());
        if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
        {
            if (*status == rhi::AcquireStatus::OutOfDate)
            {
                RequestRebuild();
            }
            return *status;
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
        {
            throw std::runtime_error("acquire output submission: " + rhi::FormatError(*error));
        }
        m_CancelImage.emplace(std::get<rhi::AcquiredImage>(std::move(acquired)));
        if (m_CancelImage->IsSuboptimal() && m_Rebuild == Rebuild::None)
        {
            m_Rebuild = Rebuild::Suboptimal;
        }
        return {};
    }

    rhi::SyncPoint WindowSubmission::Submit(const rg::ExecutionPlan& plan,
                                            std::span<const rg::ImportBinding> imports,
                                            std::span<const rg::PassCallback> callbacks,
                                            rg::GraphRunRecord* run,
                                            rg::SynchronizationPlan* synchronization,
                                            rg::ExecutionObservation* execution,
                                            rg::TimingRequest* timing)
    {
        core::Require(m_CancelImage && !m_CancelList, "No available image for output submission");
        std::vector<rg::RecordedReadback> readbacks;
        std::vector<rg::CaptureReadback> captures;
        auto recorded = rg::RecordWindowed(
            plan, m_Device, m_Swapchain, std::move(*m_CancelImage), imports, callbacks,
            rg::RecordingOptions{.timing = timing, .observation = execution});
        if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            // The acquisition remains ours on preflight failure.
            throw std::runtime_error("record output submission: " + rhi::FormatError(*error));
        }

        m_CancelImage.reset();
        m_CancelBatch.emplace(std::get<rg::ExecutionBatch>(std::move(recorded)));
        if (const auto& error = m_CancelBatch->GetRecordingError())
        {
            throw std::runtime_error("record output submission: " + rhi::FormatError(*error));
        }
        auto submission = m_CancelBatch->SubmitWindow(readbacks, captures, execution);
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
            }
            throw std::runtime_error("submit output submission: " + rhi::FormatError(*error));
        }
        auto& submitted = std::get<rhi::SubmittedImage>(submission);
        m_Present.emplace(std::move(submitted.image));
        if (run)
        {
            std::move(*m_CancelBatch).TransferRecording(*run, synchronization);
        }
        m_CancelBatch.reset();
        return submitted.point;
    }

    bool WindowSubmission::IsPending() const
    {
        return m_CancelBatch || m_CancelImage || m_Present;
    }

    std::optional<rhi::PresentStatus> WindowSubmission::Present()
    {
        auto result = m_Swapchain.Present(std::move(*m_Present));
        if (auto* rejected = std::get_if<rhi::PresentNotEnqueued>(&result))
        {
            m_Present.emplace(std::move(rejected->image));
            return {};
        }
        m_Present.reset();
        // A consumed return token must not suppress the next frame, even on error.
        const bool returned = m_Returning;
        m_Returning = false;
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            throw std::runtime_error("present output submission: " + rhi::FormatError(*error));
        }
        const auto status = std::get<rhi::PresentStatus>(result);
        if (status == rhi::PresentStatus::OutOfDate)
        {
            RequestRebuild();
        }
        else if (status == rhi::PresentStatus::Suboptimal && m_Rebuild == Rebuild::None)
        {
            m_Rebuild = Rebuild::Suboptimal;
        }
        return returned ? std::nullopt : std::optional{status};
    }

    void WindowSubmission::SettleReturn(rhi::SyncPoint point, rhi::PresentableImage image)
    {
        m_Returning = true;
        m_Present.emplace(std::move(image));
        std::cerr << m_Owner << " returned an acquired image at graphics point " << point.GetValue()
                  << '\n';
        Present();
    }

    std::optional<rhi::PresentStatus> WindowSubmission::Settle()
    {
        if (m_Present)
        {
            return Present();
        }
        else if (m_CancelBatch)
        {
            auto result = m_CancelBatch->CancelWindow();
            if (std::holds_alternative<rg::ReturnNotEnqueued>(result))
            {
                return {};
            }
            if (m_CancelBatch->HasPendingList())
            {
                throw std::runtime_error(rhi::FormatError(std::get<rhi::RhiError>(result)));
            }
            m_CancelBatch.reset();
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
                return {};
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
                throw std::runtime_error(rhi::FormatError(*error));
            }
            m_CancelImage.reset();
            m_CancelList.reset();
            if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
            {
                SettleReturn(returned->point, std::move(returned->image));
            }
        }
        return {};
    }
}
