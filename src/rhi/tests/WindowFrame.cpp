#include "WindowFrame.h"

#include "SwapchainTestSupport.h"

#include <origo/rhi/test/ResultTestSupport.h>

#include <iostream>

namespace origo::rhi::tests
{
    namespace
    {
        constexpr uint64_t kAcquireTimeoutNs = 50'000'000;
        constexpr ClearColor kCyan{0, 1, 1, 1};
        constexpr ClearColor kBlack{0, 0, 0, 1};

        bool Terminal(const RhiError& error)
        {
            return error.kind == RhiErrorKind::DeviceLost ||
                   error.kind == RhiErrorKind::ExecutionUnknown;
        }
    }

    std::optional<PresentStatus> WindowFrame::Render(bool cyan,
                                                     const GraphicsPipelineHandle* triangle)
    {
        if (Pending())
        {
            return Settle();
        }
        auto& slot = m_LastUse[m_Slot];
        if (slot)
        {
            Check(WaitForPoint(m_Queue, *slot));
        }
        auto result = m_Swapchain.Acquire(kAcquireTimeoutNs);
        if (const auto* status = std::get_if<AcquireStatus>(&result))
        {
            if (*status == AcquireStatus::OutOfDate)
            {
                std::cout << "Acquire out of date: generation " << m_Swapchain.GetInfo().generation
                          << std::endl;
                return PresentStatus::OutOfDate;
            }
            std::cout << "Acquire deferred: generation " << m_Swapchain.GetInfo().generation
                      << std::endl;
            return {};
        }
        auto& image = m_Acquired.emplace(Take(std::move(result)));
        PrintAcquired(image);
        m_Suboptimal = image.IsSuboptimal();
        auto& list = m_List.emplace(Take(m_Queue.Begin()));
        Check(BeginColorTarget(list, image));
        Check(FinishClear(list, image, triangle ? kBlack : (cyan ? kCyan : kRed), triangle,
                          m_Swapchain.GetInfo().extent));
        auto submitted = m_Queue.Submit(std::move(list), std::move(image));
        if (auto* rejected = std::get_if<ImageNotEnqueued>(&submitted))
        {
            m_Acquired.emplace(std::move(rejected->image));
            m_List.emplace(std::move(rejected->list));
            CheckError(rejected->error);
        }
        if (const auto* error = std::get_if<RhiError>(&submitted))
        {
            if (Terminal(*error))
            {
                m_List.reset();
                m_Acquired.reset();
            }
            CheckError(*error);
        }
        auto& [point, presentable] = std::get<SubmittedImage>(submitted);
        m_List.reset();
        m_Acquired.reset();
        m_Present.emplace(std::move(presentable));
        m_Batch = triangle ? "triangle" : (cyan ? "cyan" : "red");
        m_Value = point.GetValue();
        slot = point;
        m_Slot = (m_Slot + 1) % m_LastUse.size();
        return Settle();
    }

    std::optional<PresentStatus> WindowFrame::Settle()
    {
        if (m_Acquired)
        {
            auto result =
                m_List ? m_Swapchain.CancelAcquired(std::move(*m_Acquired), std::move(*m_List))
                       : m_Swapchain.CancelAcquired(std::move(*m_Acquired));
            if (auto* rejected = std::get_if<CancelNotEnqueued>(&result))
            {
                m_Acquired.emplace(std::move(rejected->image));
                m_List.emplace(std::move(rejected->list));
                return {};
            }
            if (const auto* error = std::get_if<RhiError>(&result))
            {
                if (Terminal(*error))
                {
                    m_List.reset();
                    m_Acquired.reset();
                }
                CheckError(*error);
            }
            m_List.reset();
            m_Acquired.reset();
            if (auto* returned = std::get_if<ReturnedImage>(&result))
            {
                m_Present.emplace(std::move(returned->image));
                m_Batch = nullptr;
                m_Value = returned->point.GetValue();
            }
            return {};
        }
        if (!m_Present)
        {
            return {};
        }
        const auto acquisition = m_Present->GetAcquisitionId();
        const auto generation = m_Present->GetGeneration();
        const auto index = m_Present->GetImageIndex();
        auto result = m_Swapchain.Present(std::move(*m_Present));
        if (auto* rejected = std::get_if<PresentNotEnqueued>(&result))
        {
            m_Present.emplace(std::move(rejected->image));
            return {};
        }
        m_Present.reset();
        const auto status = Take(std::move(result));
        if (!m_Batch)
        {
            std::cout << "cleanup: acquisition " << acquisition << ", generation " << generation
                      << ", image " << index << ", graphics timeline " << m_Value << ", present "
                      << (status == PresentStatus::OutOfDate    ? "out of date"
                          : status == PresentStatus::Suboptimal ? "suboptimal"
                                                                : "accepted")
                      << std::endl;
            return {};
        }
        if (status == PresentStatus::OutOfDate)
        {
            std::cout << "Present out of date (" << m_Batch << ')';
        }
        else
        {
            std::cout << "Presented " << m_Batch;
        }
        std::cout << ": image " << index << ", graphics timeline " << m_Value << ", generation "
                  << generation << ", acquisition " << acquisition << std::endl;
        return m_Suboptimal && status == PresentStatus::Presented ? PresentStatus::Suboptimal
                                                                  : status;
    }
}
