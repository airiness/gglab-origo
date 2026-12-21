#include <origo/profiling/History.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace origo::profiling
{
    const char* GpuFailureName(GpuFailure failure) noexcept
    {
        using enum GpuFailure;
        switch (failure)
        {
        case None:
            return "none";
        case ReadBackend:
            return "read-backend";
        case ReadInvalidUsage:
            return "read-invalid-usage";
        case ReadDeviceLost:
            return "read-device-lost";
        case ReadExecutionUnknown:
            return "read-execution-unknown";
        case ReadOutOfDescriptors:
            return "read-out-of-descriptors";
        case DecodeInvalidClock:
            return "decode-invalid-clock";
        case DecodeMismatchedRecording:
            return "decode-mismatched-recording";
        case DecodeInvalidRange:
            return "decode-invalid-range";
        case DecodeAmbiguousWrap:
            return "decode-ambiguous-wrap";
        case DecodeNameTooLong:
            return "decode-name-too-long";
        }
        std::terminate();
    }

    bool Sample::Eligible() const noexcept
    {
        return valid && presentation != Presentation::Failed &&
               work.state != Availability::FailedValidation &&
               work.state != Availability::InvalidIdentity;
    }

    bool Sample::Pending() const noexcept
    {
        return sceneGraph.state == Availability::Pending ||
               outputGraph.state == Availability::Pending || work.state == Availability::Pending ||
               presentation == Presentation::Pending;
    }

    bool Sample::CopyCpu(const OperationBlock& block) noexcept
    {
        const auto& data = block.records;
        if (block.key != key || data.scopes.size() > scopes.size() ||
            data.counters.size() > counters.size())
        {
            return false;
        }
        sampling = data.sampling;
        ticksPerSecond = data.ticksPerSecond;
        diagnostics = data.diagnostics;
        scopeCount = data.scopes.size();
        counterCount = data.counters.size();
        std::ranges::copy(data.scopes, scopes.begin());
        std::ranges::copy(data.counters, counters.begin());
        return !diagnostics.invalidNesting && !diagnostics.invalidDefinitions &&
               !diagnostics.invalidTimes && !diagnostics.droppedScopes &&
               !diagnostics.droppedCounters;
    }

    size_t Sample::Records() const noexcept
    {
        // Reserve the selected pass counts up front, even before the ticks arrive.
        return 1 + scopeCount + counterCount + sceneGraph.count + outputGraph.count +
               (sceneGraph.state != Availability::NotSelected) +
               (outputGraph.state != Availability::NotSelected) +
               (work.state != Availability::NotSelected);
    }

    History::History(uint64_t run, uint64_t generation, HistoryBudget budget,
                     std::span<const Entry> dictionary)
        : m_Run(run), m_Generation(generation), m_Budget(budget),
          m_Retained(std::make_shared<std::atomic<size_t>>(0))
    {
        if (!run || !generation || !budget.history || !budget.changes || !budget.historyRecords)
        {
            throw std::invalid_argument("Empty history or invalid identity");
        }
        auto remaining = budget.storageBytes;
        const auto charge = [&](size_t count, size_t stride)
        {
            if (count > remaining / stride)
            {
                throw std::length_error("History exceeds storage budget");
            }
            remaining -= count * stride;
        };
        charge(1, sizeof(History));
        charge(dictionary.size(), sizeof(Entry));
        charge(budget.history, sizeof(Handle));
        charge(budget.pins, sizeof(Handle));
        charge(budget.changes, sizeof(Change));
        for (auto count : {budget.history, budget.pending, budget.pins})
        {
            charge(count, sizeof(Slot) + sizeof(size_t));
        }
        m_Dictionary.assign(dictionary.begin(), dictionary.end());
        m_Ring.resize(budget.history);
        m_Changes.resize(budget.changes);
        const auto slots = budget.history + budget.pending + budget.pins;
        m_Slots.resize(slots);
        m_Free.reserve(slots);
        for (size_t i = 0; i < slots; ++i)
        {
            m_Free.push_back(i);
        }
    }

    Handle History::At(size_t index) const
    {
        if (index >= m_Size)
        {
            throw std::out_of_range("Expired history position");
        }
        return m_Ring[(m_First + index) % m_Ring.size()];
    }

    const Sample* History::Find(Handle handle) const noexcept
    {
        if (handle.slot >= m_Slots.size() || !handle.key.operation)
        {
            return nullptr;
        }
        const auto& entry = m_Slots[handle.slot];
        return entry.sample.key == handle.key ? &entry.sample : nullptr;
    }

    void History::Notify(Handle handle, ChangeKind kind) noexcept
    {
        const auto i = m_Position % m_Changes.size();
        auto& change = m_Changes[i];
        change = {++m_Position, handle, kind};
        if (const auto* sample = Find(handle); sample && kind != ChangeKind::Missing)
        {
            const auto& graph = kind == ChangeKind::Output || kind == ChangeKind::Present
                                    ? sample->outputGraph
                                    : sample->sceneGraph;
            change.origin = graph.id;
            change.state = graph.state;
            change.presentation = sample->presentation;
            change.graphNs = graph.graph.nanoseconds;
            change.work = sample->work;
        }
    }

    void History::Retire(Handle handle) noexcept
    {
        auto& slot = m_Slots[handle.slot];
        if (!slot.visible && !slot.pins && !slot.sample.Pending())
        {
            slot.sample.key = {};
            m_Free.push_back(handle.slot);
        }
    }

    bool History::Reject() noexcept
    {
        if (m_Rejected != SIZE_MAX)
        {
            ++m_Rejected;
        }
        return false;
    }

    std::optional<Handle> History::Append(const Sample& sample) noexcept
    {
        if (sample.key.run != m_Run || sample.key.dictionary != m_Generation ||
            sample.key.operation <= m_LastOperation || sample.scopeCount > sample.scopes.size() ||
            sample.counterCount > sample.counters.size() ||
            sample.sceneGraph.count > kMaxTimedPasses ||
            sample.outputGraph.count > kMaxTimedPasses ||
            (!sample.sceneGraph.id.point && (sample.sceneGraph.state == Availability::Pending ||
                                             sample.work.state == Availability::Pending)) ||
            (!sample.outputGraph.id.point && (sample.outputGraph.state == Availability::Pending ||
                                              sample.presentation == Presentation::Pending)))
        {
            // Invalid input does not describe a lost operation in this run.
            Reject();
            return {};
        }
        if (sample.Records() > m_Budget.historyRecords ||
            (sample.Pending() && m_Pending >= m_Budget.pending))
        {
            Reject();
            ++m_Missing;
            Notify({sample.key}, ChangeKind::Missing);
            return {};
        }
        while (m_Size == m_Ring.size() || m_Records > m_Budget.historyRecords - sample.Records())
        {
            const auto old = m_Ring[m_First];
            auto& slot = m_Slots[old.slot];
            m_Records -= slot.sample.Records();
            slot.visible = false;
            m_First = (m_First + 1) % m_Ring.size();
            --m_Size;
            ++m_Evicted;
            Notify(old, ChangeKind::Evicted);
            Retire(old);
        }
        const Handle handle{sample.key, m_Free.back()};
        m_Free.pop_back();
        m_LastOperation = sample.key.operation;
        auto& slot = m_Slots[handle.slot];
        slot.visible = true;
        slot.sample = sample;
        m_Pending += sample.Pending();
        m_Records += sample.Records();
        m_Ring[(m_First + m_Size) % m_Ring.size()] = handle;
        ++m_Size;
        Notify(handle, ChangeKind::Published);
        return handle;
    }

    void History::Settle(Handle handle, ChangeKind kind) noexcept
    {
        if (!m_Slots[handle.slot].sample.Pending())
        {
            --m_Pending;
        }
        Notify(handle, kind);
        Retire(handle);
    }

    bool History::DeliverGpu(Handle handle, bool output, const GpuRecord& record) noexcept
    {
        if (!Find(handle) || record.state == Availability::Pending ||
            record.state == Availability::NotSelected)
        {
            return Reject();
        }
        auto& sample = m_Slots[handle.slot].sample;
        auto& target = output ? sample.outputGraph : sample.sceneGraph;
        if (target.state != Availability::Pending || !record.id.point || target.id != record.id ||
            target.count != record.count || record.page != target.page ||
            record.generation != target.generation || record.domain != target.domain ||
            record.requested != target.requested || record.actual != target.actual ||
            record.issue != target.issue || record.attempt != target.attempt ||
            record.target != target.target || record.targetOccurrence != target.targetOccurrence ||
            record.barriers != target.barriers)
        {
            return Reject();
        }
        if (record.state == Availability::Available)
        {
            const auto valid = [](const Interval& interval)
            { return std::isfinite(interval.nanoseconds) && interval.nanoseconds >= 0; };
            if (!valid(record.graph) || record.failure != GpuFailure::None ||
                !std::ranges::all_of(std::span(record.passes).first(record.count),
                                     [&](const PassTime& pass) { return valid(pass.body); }))
            {
                return Reject();
            }
        }
        target = record;
        Settle(handle, output ? ChangeKind::Output : ChangeKind::Scene);
        return true;
    }

    bool History::DeliverWork(Handle handle, Submission origin, const WorkRecord& work) noexcept
    {
        const auto* sample = Find(handle);
        if (!sample || !origin.point || sample->sceneGraph.id != origin ||
            sample->work.state != Availability::Pending || work.state == Availability::Pending ||
            work.state == Availability::NotSelected)
        {
            return Reject();
        }
        m_Slots[handle.slot].sample.work = work;
        Settle(handle, ChangeKind::Work);
        return true;
    }

    bool History::Present(Handle handle, Submission output, Presentation status) noexcept
    {
        const auto* sample = Find(handle);
        if (!sample || !output.point || sample->outputGraph.id != output ||
            sample->presentation != Presentation::Pending || status == Presentation::Pending ||
            status == Presentation::NoOutput || status == Presentation::Offscreen)
        {
            return Reject();
        }
        m_Slots[handle.slot].sample.presentation = status;
        Settle(handle, ChangeKind::Present);
        return true;
    }

    bool History::Hold(Handle handle) noexcept
    {
        if (!Find(handle) || !PinsAvailable())
        {
            return Reject();
        }
        ++m_Pins;
        ++m_Slots[handle.slot].pins;
        return true;
    }

    bool History::ReplaceHold(Handle held, Handle next) noexcept
    {
        if (!Find(held) || !m_Slots[held.slot].pins || !Find(next))
        {
            return Reject();
        }
        if (held != next)
        {
            ++m_Slots[next.slot].pins;
            --m_Slots[held.slot].pins;
            Retire(held);
        }
        return true;
    }

    void History::Release(Handle handle) noexcept
    {
        if (Find(handle) && m_Slots[handle.slot].pins)
        {
            --m_Pins;
            --m_Slots[handle.slot].pins;
            Retire(handle);
        }
    }

    Changes History::Read(Cursor after, std::span<Change> destination) const noexcept
    {
        const auto earliest = m_Position < m_Changes.size() ? 1 : m_Position - m_Changes.size() + 1;
        Changes page{Head(), after, earliest};
        if (after.run != m_Run || after.generation != m_Generation || after.position > m_Position)
        {
            page.stale = true;
            return page;
        }
        if (after.position < earliest - 1)
        {
            page.gap = true;
            return page;
        }
        while (page.next.position < page.cutoff.position && page.written < destination.size())
        {
            destination[page.written++] = m_Changes[page.next.position++ % m_Changes.size()];
        }
        return page;
    }

    std::shared_ptr<Snapshot> History::ReserveSnapshot(size_t count, Frozen& result) const
    {
        const auto required = SnapshotBytes(count);
        const auto available = SnapshotBytesAvailable();
        if (!required)
        {
            result = {{}, Refusal::TooLarge, SIZE_MAX, available};
            return {};
        }
        const auto bytes = *required;
        result = {{}, Refusal::None, bytes, available};
        if (bytes > available)
        {
            result.refusal = bytes > m_Budget.snapshotBytes ? Refusal::TooLarge : Refusal::Busy;
            return {};
        }
        try
        {
            // The last reader releases the charge, even after the original run is gone.
            std::unique_ptr<Snapshot> copy = std::make_unique<Snapshot>();
            copy->dictionary = m_Dictionary;
            copy->members.reserve(count);
            m_Retained->fetch_add(bytes);
            return std::shared_ptr<Snapshot>(copy.release(),
                                             [used = m_Retained, bytes](const Snapshot* data)
                                             {
                                                 delete data;
                                                 used->fetch_sub(bytes);
                                             });
        }
        catch (const std::bad_alloc&)
        {
            result.refusal = Refusal::AllocationFailed;
            return {};
        }
    }

    Frozen History::Freeze(std::span<const Handle> selection) const
    {
        Frozen result;
        if (std::ranges::any_of(selection, [this](Handle handle) { return !Find(handle); }))
        {
            result.refusal = Refusal::Invalid;
            return result;
        }
        if (auto copy = ReserveSnapshot(selection.size(), result))
        {
            copy->cutoff = Head();
            for (auto handle : selection)
            {
                copy->members.push_back(*Find(handle));
            }
            result.data = std::move(copy);
        }
        return result;
    }

    Frozen History::Rebuild() const
    {
        Frozen result;
        if (auto copy = ReserveSnapshot(m_Size, result))
        {
            copy->cutoff = Head();
            for (size_t i = 0; i < m_Size; ++i)
            {
                copy->members.push_back(*Find(At(i)));
            }
            result.data = std::move(copy);
        }
        return result;
    }
}
