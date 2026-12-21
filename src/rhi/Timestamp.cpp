#include "RhiImpl.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace origo::rhi
{
    TimestampSupport TimestampCapabilities::Support() const noexcept
    {
        if (!validBits)
        {
            return TimestampSupport::NoValidBits;
        }
        const bool valid = stage == TimestampStage::AllCommands
                               ? nanosecondsPerTick > 0 && std::isfinite(nanosecondsPerTick)
                               : stage == TimestampStage::EndOfPipe && ticksPerSecond != 0;
        return valid && validBits <= 64 ? TimestampSupport::Supported
                                        : TimestampSupport::InvalidClock;
    }

    std::variant<TimestampDelta, TimestampError>
    MeasureTimestamps(const TimestampCapabilities& clock, TimestampSample first,
                      TimestampSample last, std::optional<uint64_t> upperBoundNs) noexcept
    {
        if (clock.Support() != TimestampSupport::Supported)
        {
            return TimestampError::InvalidClock;
        }
        const auto& recording = first.recording;
        if (!clock.domain || recording.domain != clock.domain || !recording.page ||
            !recording.generation || recording != last.recording)
        {
            return TimestampError::MismatchedRecording;
        }
        if (first.index >= last.index || last.index >= recording.count)
        {
            return TimestampError::InvalidRange;
        }
        const double period = clock.stage == TimestampStage::AllCommands
                                  ? clock.nanosecondsPerTick
                                  : 1e9 / static_cast<double>(clock.ticksPerSecond);
        // Even an interval shorter than one wrap can straddle a full counter's
        // worth of tick boundaries. Apply the same quantization bound to both tests.
        if (!upperBoundNs || static_cast<double>(*upperBoundNs) + period >=
                                 std::ldexp(period, static_cast<int>(clock.validBits)))
        {
            return TimestampError::AmbiguousWrap;
        }
        uint64_t ticks = last.ticks - first.ticks;
        if (clock.validBits < 64)
        {
            ticks &= (uint64_t{1} << clock.validBits) - 1;
        }
        const double ns = static_cast<double>(ticks) * period;
        if (!std::isfinite(ns))
        {
            return TimestampError::InvalidClock;
        }
        // Account for one tick of quantization at the interval boundaries.
        if (ns > static_cast<double>(*upperBoundNs) + period)
        {
            return TimestampError::InvalidRange;
        }
        return TimestampDelta{ticks, ns};
    }

    std::variant<TimestampCapabilities, RhiError> Queue::GetTimestampCapabilities()
    {
        auto& impl = *m_Impl;
        impl.owner.CheckThread();
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        if (!impl.m_TimestampClock)
        {
            auto probe = impl.m_Backend.TimestampClock();
            if (auto* error = std::get_if<RhiError>(&probe))
            {
                return impl.owner.RememberFault(std::move(*error));
            }
            auto clock = std::get<TimestampCapabilities>(probe);
            clock.domain = impl.GetId();
            // A page has bounded host storage and at most 512 KiB of 64-bit results.
            clock.maxCount = 0;
            constexpr uint64_t maxQueries = 65536;
            if (clock.Support() == TimestampSupport::Supported)
            {
                clock.maxCount = static_cast<uint32_t>(
                    std::min(maxQueries, impl.owner.backend->MaxBufferSize() / sizeof(uint64_t)));
            }
            impl.m_TimestampClock = clock;
        }
        return *impl.m_TimestampClock;
    }

    std::variant<TimestampPage, RhiError> Device::CreateTimestampPage(Queue& queue,
                                                                      uint32_t capacity)
    {
        m_Impl->CheckThread();
        constexpr auto operation = "create timestamp page";
        if (m_Impl->fault)
        {
            return *m_Impl->fault;
        }
        if (&queue != &m_Impl->graphics)
        {
            return detail::UsageError(operation, "foreign queue");
        }
        auto probe = queue.GetTimestampCapabilities();
        if (auto* error = std::get_if<RhiError>(&probe))
        {
            return std::move(*error);
        }
        const auto& clock = std::get<TimestampCapabilities>(probe);
        if (clock.Support() != TimestampSupport::Supported)
        {
            return RhiError{operation, "timestamps unavailable on the selected queue"};
        }
        if (!capacity || capacity > clock.maxCount)
        {
            return detail::UsageError(operation, "invalid page capacity");
        }
        auto& impl = *queue.m_Impl;
        auto page = std::make_unique<detail::TimestampSlot>();
        page->recording = {clock.domain, detail::TakeObjectId(), 0, 0};
        page->scratch.resize(capacity);
        auto native = impl.m_Backend.CreateTimestampPage(capacity);
        if (auto* error = std::get_if<RhiError>(&native))
        {
            return m_Impl->RememberFault(std::move(*error));
        }
        page->backend = std::get<std::unique_ptr<detail::TimestampBackend>>(std::move(native));
        auto& slot = impl.m_TimestampPages.emplace_back(std::move(page));
        return TimestampPage(queue, *slot);
    }

    TimestampPage::TimestampPage(Queue& queue, detail::TimestampSlot& slot) noexcept
        : m_Queue(&queue), m_Slot(&slot)
    {
        ++queue.m_Impl->owner.liveChildren;
    }

    TimestampPage::TimestampPage(TimestampPage&& other) noexcept
        : m_Queue(std::exchange(other.m_Queue, nullptr)),
          m_Slot(std::exchange(other.m_Slot, nullptr))
    {
    }

    uint32_t TimestampPage::Capacity() const noexcept
    {
        return m_Slot ? static_cast<uint32_t>(m_Slot->scratch.size()) : 0;
    }

    TimestampPage::~TimestampPage()
    {
        if (!m_Queue)
        {
            return;
        }
        auto& impl = *m_Queue->m_Impl;
        impl.owner.CheckThread();
        --impl.owner.liveChildren;
        m_Slot->released = true;
        ++impl.m_ReleasedPages;
        impl.CollectTimestampPages();
    }

    void Queue::Impl::CollectTimestampPages() noexcept
    {
        if (!m_ReleasedPages)
        {
            return;
        }
        const auto* pending = m_Batch ? m_Batch->timestamps : nullptr;
        m_ReleasedPages -= std::erase_if(
            m_TimestampPages, [&](const auto& slot)
            { return slot->released && slot.get() != pending && slot->submitted <= m_Completed; });
    }

    void Queue::Impl::DiscardTimestamps() noexcept
    {
        if (auto* page = std::exchange(m_Batch->timestamps, nullptr))
        {
            page->state = detail::TimestampState::Idle;
            CollectTimestampPages();
        }
    }

    std::variant<TimestampRecording, RhiError> CommandList::BeginTimestamps(TimestampPage& page,
                                                                            uint32_t count)
    {
        constexpr auto operation = "begin timestamps";
        if (auto error = CheckRecording(operation, false))
        {
            return std::move(*error);
        }
        auto& queue = *m_Queue->m_Impl;
        auto& batch = *queue.m_Batch;
        if (batch.timestamps || page.m_Queue != m_Queue || !count || count > page.Capacity())
        {
            return detail::UsageError(operation, "invalid page, queue or count");
        }
        auto& slot = *page.m_Slot;
        if (slot.state != detail::TimestampState::Idle || slot.recording.generation == UINT64_MAX)
        {
            return detail::UsageError(operation, "page is busy or generation exhausted");
        }
        batch.timestamps = &slot;
        slot.state = detail::TimestampState::Failed;
        ++slot.recording.generation;
        slot.recording.count = count;
        slot.submitted = 0;
        slot.written = 0;
        if (auto error = slot.backend->Reset(queue.Commands(), count))
        {
            return queue.owner.RememberFault(std::move(*error));
        }
        slot.state = detail::TimestampState::Recording;
        return slot.recording;
    }

    std::optional<RhiError> CommandList::WriteTimestamp(TimestampRecording recording,
                                                        uint32_t index)
    {
        constexpr auto operation = "write timestamp";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* page = queue.m_Batch->timestamps;
        if (!page || page->recording != recording ||
            page->state != detail::TimestampState::Recording || page->written != index ||
            index >= recording.count)
        {
            return detail::UsageError(operation, "expected the next slot of the active recording");
        }
        page->state = detail::TimestampState::Failed;
        if (auto error = page->backend->Write(queue.Commands(), index))
        {
            return queue.owner.RememberFault(std::move(*error));
        }
        ++page->written;
        page->state = detail::TimestampState::Recording;
        return {};
    }

    std::optional<RhiError> CommandList::EndTimestamps(TimestampRecording recording)
    {
        constexpr auto operation = "end timestamps";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto* page = m_Queue->m_Impl->m_Batch->timestamps;
        if (!page || page->recording != recording ||
            page->state != detail::TimestampState::Recording || page->written != recording.count)
        {
            return detail::UsageError(operation, "expected a complete active recording");
        }
        page->state = detail::TimestampState::Sealed;
        return {};
    }

    std::variant<CompletionStatus, RhiError> Queue::TryReadTimestamps(const TimestampPage& page,
                                                                      TimestampRecording recording,
                                                                      SyncPoint point,
                                                                      std::span<uint64_t> ticks)
    {
        if (auto error = CheckPoint(point))
        {
            return std::move(*error);
        }
        if (page.m_Queue != this || page.m_Slot->recording != recording ||
            page.m_Slot->state != detail::TimestampState::Submitted ||
            page.m_Slot->submitted != point.GetValue() || ticks.size() != recording.count)
        {
            return detail::UsageError("read timestamps",
                                      "wrong page, recording, point or result count");
        }
        auto status = Query(point);
        if (auto* ready = std::get_if<CompletionStatus>(&status);
            !ready || *ready != CompletionStatus::Completed)
        {
            return status;
        }
        auto& slot = *page.m_Slot;
        auto scratch = std::span(slot.scratch).first(recording.count);
        auto failureKind = RhiErrorKind::ExecutionUnknown;
        slot.state = detail::TimestampState::Failed;
        try
        {
            if (auto error = slot.backend->Read(scratch, failureKind))
            {
                m_Impl->owner.LatchFault(*error);
                if (!m_Impl->owner.fault)
                {
                    slot.state = detail::TimestampState::Idle;
                }
                return std::move(*error);
            }
        }
        catch (const std::bad_alloc&)
        {
            m_Impl->owner.LatchFaultKind(failureKind);
            if (!m_Impl->owner.fault)
            {
                slot.state = detail::TimestampState::Idle;
            }
            return RhiError{"read timestamps", "read failed", {}, failureKind};
        }
        slot.state = detail::TimestampState::Idle;
        std::ranges::copy(scratch, ticks.begin());
        return CompletionStatus::Completed;
    }
}
