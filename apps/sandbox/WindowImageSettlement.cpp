#include "WindowImageSettlement.h"

#include <origo/core/DevAssert.h>

#include <utility>

namespace origo::sandbox
{
    bool WindowImageSettlement::HasPending() const
    {
        return m_Acquired || m_Presentable;
    }

    void WindowImageSettlement::SetAcquiredForReturn(rhi::AcquiredImage image,
                                                     std::optional<rhi::CommandList> list)
    {
        ORIGO_DEV_ASSERT(!HasPending());
        m_Acquired.emplace(std::move(image));
        if (list)
        {
            m_List.emplace(std::move(*list));
        }
    }

    void WindowImageSettlement::SetPresentable(rhi::PresentableImage image) noexcept
    {
        ORIGO_DEV_ASSERT(!HasPending());
        m_Presentable.emplace(std::move(image));
    }

    WindowFrameResult WindowImageSettlement::Settle(rhi::Swapchain& swapchain)
    {
        if (m_Presentable)
        {
            auto result = swapchain.Present(std::move(*m_Presentable));
            if (auto* rejected = std::get_if<rhi::PresentNotEnqueued>(&result))
            {
                m_Presentable.emplace(std::move(rejected->image));
                return std::nullopt;
            }
            m_Presentable.reset();
            if (auto* error = std::get_if<rhi::RhiError>(&result))
            {
                return std::move(*error);
            }
            return std::get<rhi::PresentStatus>(result);
        }
        if (!m_Acquired)
        {
            return std::nullopt;
        }

        auto result = m_List ? swapchain.CancelAcquired(std::move(*m_Acquired), std::move(*m_List))
                             : swapchain.CancelAcquired(std::move(*m_Acquired));
        if (auto* rejected = std::get_if<rhi::CancelNotEnqueued>(&result))
        {
            m_Acquired.emplace(std::move(rejected->image));
            m_List.emplace(std::move(rejected->list));
            return std::nullopt;
        }
        if (auto* error = std::get_if<rhi::RhiError>(&result))
        {
            // Backend errors during preparation leave the acquisition with the caller.
            if (error->kind == rhi::RhiErrorKind::Backend)
            {
                return std::nullopt;
            }
            if (error->kind == rhi::RhiErrorKind::DeviceLost ||
                error->kind == rhi::RhiErrorKind::ExecutionUnknown)
            {
                m_List.reset();
                m_Acquired.reset();
            }
            return std::move(*error);
        }
        m_List.reset();
        m_Acquired.reset();
        if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
        {
            SetPresentable(std::move(returned->image));
        }
        return std::nullopt;
    }
}
