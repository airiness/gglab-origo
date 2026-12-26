#include <origo/rendergraph/Execution.h>

#include <origo/rhi/Device.h>

#include <cstring>

namespace origo::rendergraph
{
    namespace detail
    {
        struct CaptureSlot
        {
            rhi::OwnedBuffer buffer;
            uint64_t bytes;
            std::optional<rhi::SyncPoint> lastUse;
            std::optional<rhi::RhiErrorKind> fault;
        };
    }

    CapturePool::CapturePool(rhi::Device& device, CaptureBudget budget)
        : m_Device(&device), m_Budget(budget)
    {
    }

    std::variant<CapturePool::Slot, CaptureErrorCode, rhi::RhiError>
    CapturePool::Acquire(uint64_t bytes, uint64_t remainingBytes)
    try
    {
        if (!m_Budget.slots || bytes > m_Budget.bytes)
        {
            return CaptureErrorCode::BudgetExceeded;
        }
        std::vector<size_t> idle;
        uint64_t idleBytes = 0;
        std::optional<size_t> bestFit;
        for (size_t index = 0; index < m_Slots.size(); ++index)
        {
            const auto& slot = m_Slots[index];
            if (slot->fault)
            {
                return rhi::RhiError{
                    "reserve capture", "a capture submission faulted", {}, *slot->fault};
            }
            // The pool must be the sole owner before the slot can be reused.
            if (slot.use_count() != 1)
            {
                continue;
            }
            if (slot->lastUse)
            {
                auto completion = m_Device->GetGraphicsQueue().Query(*slot->lastUse);
                if (auto* error = std::get_if<rhi::RhiError>(&completion))
                {
                    return std::move(*error);
                }
                if (std::get<rhi::CompletionStatus>(completion) != rhi::CompletionStatus::Completed)
                {
                    continue;
                }
                slot->lastUse.reset();
            }
            if (slot->bytes == bytes)
            {
                return slot;
            }
            if (slot->bytes > bytes && (!bestFit || slot->bytes < m_Slots[*bestFit]->bytes))
            {
                bestFit = index;
            }
            idle.push_back(index);
            idleBytes += slot->bytes;
        }

        // Idle slots can be evicted. Leave room for the minimum storage of the remaining copies.
        const auto availableBytes = m_Budget.bytes - (m_Bytes - idleBytes);
        if (bestFit && remainingBytes <= availableBytes &&
            m_Slots[*bestFit]->bytes <= availableBytes - remainingBytes)
        {
            return m_Slots[*bestFit];
        }

        while (!idle.empty() &&
               (m_Slots.size() == m_Budget.slots || bytes > m_Budget.bytes - m_Bytes))
        {
            const auto index = idle.back();
            idle.pop_back();
            m_Bytes -= m_Slots[index]->bytes;
            m_Slots.erase(m_Slots.begin() + static_cast<ptrdiff_t>(index));
        }
        if (m_Slots.size() == m_Budget.slots || bytes > m_Budget.bytes - m_Bytes)
        {
            return CaptureErrorCode::BudgetExceeded;
        }

        auto buffer = m_Device->CreateReadbackBuffer(bytes);
        if (auto* error = std::get_if<rhi::RhiError>(&buffer))
        {
            if (error->kind == rhi::RhiErrorKind::Backend)
            {
                return CaptureErrorCode::AllocationFailed;
            }
            return std::move(*error);
        }
        auto slot = std::make_shared<detail::CaptureSlot>(
            detail::CaptureSlot{std::get<rhi::OwnedBuffer>(std::move(buffer)), bytes, {}, {}});
        m_Slots.push_back(slot);
        m_Bytes += bytes;
        return slot;
    }
    catch (const std::bad_alloc&)
    {
        return CaptureErrorCode::AllocationFailed;
    }

    CaptureReadback::CaptureReadback(rhi::Device& device, PlannedCapture capture,
                                     std::shared_ptr<detail::CaptureSlot> slot,
                                     rhi::BufferImageLayout layout)
        : m_Device(&device), m_Capture(std::make_unique<PlannedCapture>(std::move(capture))),
          m_Slot(std::move(slot)), m_Layout(layout)
    {
    }

    rhi::BufferHandle CaptureReadback::Buffer() const
    {
        return m_Slot->buffer.GetHandle();
    }

    void CaptureReadback::SetSubmitted(rhi::SyncPoint point) noexcept
    {
        m_Point = point;
        m_Slot->lastUse = point;
    }

    void CaptureReadback::Quarantine(rhi::RhiErrorKind kind) noexcept
    {
        m_Slot->fault = kind;
    }

    std::variant<CaptureData, rhi::RhiError> CaptureReadback::Read()
    {
        if (!m_Slot || !m_Point || !m_Record)
        {
            return rhi::RhiError{"read capture",
                                 "capture has no available readback",
                                 {},
                                 rhi::RhiErrorKind::InvalidUsage};
        }
        auto mapped = m_Device->MapReadback(Buffer(), *m_Record);
        if (auto* error = std::get_if<rhi::RhiError>(&mapped))
        {
            return std::move(*error);
        }
        CaptureData result{GetCapture(), *m_Point, {}, {}};
        {
            const auto mapping = std::get<rhi::ReadbackBufferMapping>(std::move(mapped));
            const auto bytes = mapping.GetBytes();
            if (const auto texture = mapping.GetTextureCopy())
            {
                result.extent = texture->extent;
                const auto rowBytes =
                    static_cast<size_t>(rhi::GetRgba8RowBytes(texture->extent.width));
                result.bytes.resize(rowBytes * texture->extent.height);
                for (uint32_t row = 0; row < texture->extent.height; ++row)
                {
                    std::memcpy(result.bytes.data() + row * rowBytes,
                                bytes.data() + size_t{row} * texture->layout.rowPitchBytes,
                                rowBytes);
                }
            }
            else
            {
                result.bytes.assign(bytes.begin(), bytes.end());
            }
        }
        m_Slot.reset();
        return result;
    }
}
