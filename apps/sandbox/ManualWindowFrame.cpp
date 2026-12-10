#include "ManualWindowFrame.h"

#include <iostream>
#include <utility>

namespace origo::sandbox
{
    namespace
    {
        constexpr ClearColor kRed{1, 0, 0, 1};
        constexpr ClearColor kCyan{0, 1, 1, 1};
        constexpr uint64_t kAcquireTimeoutNs = 50'000'000;
        constexpr uint64_t kFrameWaitNs = 5'000'000'000;
    }

    WindowFrameResult ManualWindowFrame::Render(rhi::Queue& queue, rhi::Swapchain& swapchain,
                                                bool cyan, const std::optional<ColorDraw>& draw)
    {
        if (HasPending())
        {
            return Settle(swapchain);
        }
        auto& slot = m_LastUse[m_FrameSlot];
        if (slot)
        {
            auto waited = queue.Wait(*slot, kFrameWaitNs);
            if (auto* error = std::get_if<rhi::RhiError>(&waited))
            {
                return std::move(*error);
            }
            if (std::get<rhi::CompletionStatus>(waited) != rhi::CompletionStatus::Completed)
            {
                return rhi::RhiError{
                    "frame slot", "the slot's previous frame did not complete", {}};
            }
        }

        auto acquired = swapchain.Acquire(kAcquireTimeoutNs);
        if (auto* error = std::get_if<rhi::RhiError>(&acquired))
        {
            return std::move(*error);
        }
        if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
        {
            if (*status == rhi::AcquireStatus::OutOfDate)
            {
                std::cout << "Acquire out of date: generation " << swapchain.GetInfo().generation
                          << std::endl;
                return rhi::PresentStatus::OutOfDate;
            }
            return std::nullopt;
        }
        auto& image = std::get<rhi::AcquiredImage>(acquired);
        std::cout << "Acquired window image: acquisition " << image.GetAcquisitionId()
                  << ", generation " << image.GetGeneration() << ", image " << image.GetImageIndex()
                  << std::endl;
        const bool suboptimal = image.IsSuboptimal();
        auto begun = queue.Begin();
        if (auto* error = std::get_if<rhi::RhiError>(&begun))
        {
            m_Image.SetAcquiredForReturn(std::move(image));
            return std::move(*error);
        }
        auto& list = std::get<rhi::CommandList>(begun);
        if (auto error =
                RecordWindowFrame(list, image, draw ? kBlack : (cyan ? kCyan : kRed), draw))
        {
            m_Image.SetAcquiredForReturn(std::move(image), std::move(list));
            return std::move(*error);
        }

        auto submitted = queue.Submit(std::move(list), std::move(image));
        if (auto* rejected = std::get_if<rhi::ImageNotEnqueued>(&submitted))
        {
            m_Image.SetAcquiredForReturn(std::move(rejected->image), std::move(rejected->list));
            return std::move(rejected->error);
        }
        if (auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            if (error->kind != rhi::RhiErrorKind::DeviceLost &&
                error->kind != rhi::RhiErrorKind::ExecutionUnknown)
            {
                m_Image.SetAcquiredForReturn(std::move(image), std::move(list));
            }
            return std::move(*error);
        }
        auto& [point, presentable] = std::get<rhi::SubmittedImage>(submitted);
        slot = point;
        m_FrameSlot = (m_FrameSlot + 1) % m_LastUse.size();
        m_Presenting.emplace(PresentedFrame{
            draw ? "triangle" : (cyan ? "cyan" : "red"), presentable.GetAcquisitionId(),
            presentable.GetGeneration(), presentable.GetImageIndex(), point, suboptimal});
        m_Image.SetPresentable(std::move(presentable));
        return Settle(swapchain);
    }

    WindowFrameResult ManualWindowFrame::Settle(rhi::Swapchain& swapchain)
    {
        auto result = m_Image.Settle(swapchain);
        if (!m_Presenting || HasPending())
        {
            return result;
        }
        const auto frame = *m_Presenting;
        m_Presenting.reset();
        auto* status = std::get_if<std::optional<rhi::PresentStatus>>(&result);
        if (!status || !*status)
        {
            return result;
        }
        if (**status == rhi::PresentStatus::OutOfDate)
        {
            std::cout << "Present out of date (" << frame.color << "): image " << frame.index;
        }
        else
        {
            std::cout << "Presented " << frame.color << ": image " << frame.index;
            if (frame.suboptimal)
            {
                *status = rhi::PresentStatus::Suboptimal;
            }
        }
        std::cout << ", graphics timeline " << frame.point.GetValue() << ", generation "
                  << frame.generation << ", acquisition " << frame.acquisition << std::endl;
        return result;
    }
}
