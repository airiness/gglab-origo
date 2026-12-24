#include <origo/capture/EvidenceIndex.h>
#include "RetentionStore.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace origo::capture
{
    namespace
    {
        bool Valid(const GraphId& id) noexcept
        {
            return id.run && id.operation && id.graph && id.submission && id.point;
        }

        bool Consistent(const SubmittedGraph& graph) noexcept
        {
            return (graph.timing == Delivery::Available) == graph.nanoseconds.has_value() &&
                   (graph.timing != Delivery::Pending || graph.source.markers);
        }

        bool Consistent(const Submission& row) noexcept
        {
            if (!Valid(row.primary.id) || !Consistent(row.primary) ||
                (row.work != Delivery::NotSelected && !row.publication) ||
                (row.work == Delivery::Available) != row.counts.has_value() ||
                (row.counts && row.counts->effective > row.counts->requested))
            {
                return false;
            }
            if (!row.output)
            {
                return row.presentation == Presentation::None;
            }
            Submission check{row.primary, row.colorRevision};
            return row.skipped == AcquireSkip::None && row.presentation != Presentation::None &&
                   Consistent(*row.output) &&
                   check.BindOutput(*row.output, row.primary.id.point, row.colorRevision, false);
        }

        bool Advances(const SubmittedGraph& from, const SubmittedGraph& to) noexcept
        {
            return from == to ||
                   (from.id == to.id && from.source == to.source &&
                    from.timing == Delivery::Pending &&
                    (to.timing == Delivery::Available || to.timing == Delivery::Failed));
        }

        bool Advances(const Submission& from, const Submission& to) noexcept
        {
            if (from == to || from.colorRevision != to.colorRevision ||
                from.publication != to.publication || !Advances(from.primary, to.primary) ||
                (from.skipped != AcquireSkip::None && from.skipped != to.skipped))
            {
                return false;
            }
            if ((from.work != to.work || from.counts != to.counts) &&
                !(from.work == Delivery::Pending &&
                  (to.work == Delivery::Available || to.work == Delivery::Failed)))
            {
                return false;
            }
            if (!from.output)
            {
                return true;
            }
            return to.output && Advances(*from.output, *to.output) &&
                   (from.presentation == to.presentation ||
                    (from.presentation == Presentation::Pending &&
                     to.presentation != Presentation::Offscreen));
        }

        bool Matches(OperationRange range, uint64_t operation) noexcept
        {
            return operation >= range.first && operation <= range.last;
        }
    }

    EvidenceIndex::EvidenceIndex(uint64_t run, IndexBudget budget, RetentionBudget retention)
        : m_Run(run), m_RecordCapacity(budget.records), m_ChangeCapacity(budget.changes),
          m_PayloadSlots(budget.payloadSlots), m_ItemsPerSlot(budget.itemsPerSlot)
    {
        if (!run || !budget.records || !budget.changes ||
            (budget.payloadSlots == 0) != (budget.itemsPerSlot == 0))
        {
            throw std::invalid_argument("Invalid evidence index budget or run");
        }
        auto remaining = budget.summaryBytes;
        const auto charge = [&](size_t count, size_t stride)
        {
            if (count > remaining / stride)
            {
                throw std::length_error("Evidence summary budget exceeded");
            }
            remaining -= count * stride;
        };
        charge(1, sizeof(EvidenceIndex));
        charge(budget.records, sizeof(Entry));
        charge(budget.changes, sizeof(IndexChange));
        charge(budget.payloadSlots, sizeof(Entry*));
        if (budget.payloadSlots &&
            m_ItemsPerSlot > budget.payloadBytes / sizeof(WorkItem) / budget.payloadSlots)
        {
            throw std::length_error("Evidence payload budget exceeded");
        }
        if (budget.sceneBytes)
        {
            if (budget.records > budget.sceneBytes / sizeof(SceneEvidence))
            {
                throw std::length_error("Scene evidence budget exceeded");
            }
            m_Usage.reservedSceneBytes = budget.records * sizeof(SceneEvidence);
            m_Scenes = std::make_unique<SceneEvidence[]>(budget.records);
        }
        m_Usage.reservedSummaryBytes = budget.summaryBytes - remaining;
        m_Usage.reservedPayloadBytes = budget.payloadSlots * m_ItemsPerSlot * sizeof(WorkItem);
        // Fixed arrays avoid container growth and alignment padding charged by
        // some vector implementations for larger allocations.
        if (retention.holds || retention.versions || retention.readers || retention.itemsPerHold ||
            retention.bytes)
        {
            m_Retention.reset(new detail::Retention(m_Run, retention, bool(m_Scenes)));
        }
        m_Entries = std::make_unique<Entry[]>(m_RecordCapacity);
        m_Changes = std::make_unique<IndexChange[]>(m_ChangeCapacity);
        if (m_PayloadSlots)
        {
            m_Owners = std::make_unique<Entry*[]>(m_PayloadSlots);
            m_Work = std::make_unique<WorkItem[]>(m_PayloadSlots * m_ItemsPerSlot);
        }
    }

    const EvidenceIndex::Entry& EvidenceIndex::At(size_t ordinal) const noexcept
    {
        return m_Entries[(m_First + ordinal) % m_RecordCapacity];
    }

    const EvidenceIndex::Entry* EvidenceIndex::Locate(GraphId id) const noexcept
    {
        size_t first = 0, last = m_Usage.records;
        while (first < last)
        {
            const size_t mid = first + (last - first) / 2;
            const auto& entry = At(mid);
            const auto& key = entry.evidence.submission.primary.id;
            if (key.operation == id.operation)
            {
                return key == id ? &entry : nullptr;
            }
            if (key.operation < id.operation)
            {
                first = mid + 1;
            }
            else
            {
                last = mid;
            }
        }
        return nullptr;
    }

    EvidenceIndex::Entry* EvidenceIndex::Locate(GraphId id) noexcept
    {
        return const_cast<Entry*>(std::as_const(*this).Locate(id));
    }

    const IndexedEvidence* EvidenceIndex::Find(GraphId primary) const noexcept
    {
        const auto* entry = Locate(primary);
        return entry ? &entry->evidence : nullptr;
    }

    bool EvidenceIndex::Reject() noexcept
    {
        ++m_Usage.rejected;
        return false;
    }

    void EvidenceIndex::Notify(uint64_t operation, ChangeKind kind) noexcept
    {
        auto& change = m_Changes[m_Position % m_ChangeCapacity];
        change = {++m_Position, operation, kind};
    }

    void EvidenceIndex::ReleasePayload(Entry& entry) noexcept
    {
        if (entry.slot != SIZE_MAX)
        {
            m_Usage.payloadBytes -= entry.evidence.submission.counts->effective * sizeof(WorkItem);
            m_Owners[entry.slot] = nullptr;
            entry.slot = SIZE_MAX;
            entry.evidence.payload = PayloadState::Expired;
            ++m_Usage.payloadEvicted;
        }
    }

    const SceneEvidence* EvidenceIndex::Scene(GraphId id) const noexcept
    {
        if (!m_Scenes)
        {
            return nullptr;
        }
        if (const auto* entry = Locate(id))
        {
            const auto& sample = m_Scenes[entry - m_Entries.get()];
            return sample.primary == id ? &sample : nullptr;
        }
        return m_Retention ? m_Retention->Scene(id) : nullptr;
    }

    bool EvidenceIndex::Append(const Submission& row, const SceneEvidence* scene) noexcept
    {
        const auto& id = row.primary.id;
        if (id.run != m_Run || !Consistent(row) ||
            (scene && (!m_Scenes || scene->primary != id || scene->publication != row.publication ||
                       (scene->resource == Delivery::Pending && row.work != Delivery::Pending) ||
                       scene->results.check || scene->results.before || scene->results.after ||
                       scene->results.counts)) ||
            (m_Usage.records &&
             At(m_Usage.records - 1).evidence.submission.primary.id.operation >= id.operation))
        {
            return Reject();
        }
        if (m_Usage.records == m_RecordCapacity)
        {
            auto& expired = m_Entries[m_First];
            m_Usage.evictedThrough = expired.evidence.submission.primary.id.operation;
            Notify(m_Usage.evictedThrough, ChangeKind::Evicted);
            ReleasePayload(expired);
            m_First = (m_First + 1) % m_RecordCapacity;
            --m_Usage.records;
            ++m_Usage.evicted;
        }
        auto& entry = m_Entries[(m_First + m_Usage.records) % m_RecordCapacity];
        entry = {IndexedEvidence{row}};
        if (m_Scenes)
        {
            auto& target = m_Scenes[&entry - m_Entries.get()];
            if (scene)
            {
                target = *scene;
            }
            else
            {
                target.primary = {};
            }
        }
        ++m_Usage.records;
        m_Usage.peakRecords = std::max(m_Usage.peakRecords, m_Usage.records);
        Notify(id.operation, ChangeKind::Published);
        return true;
    }

    void EvidenceIndex::Store(Entry& entry, std::span<const WorkItem> items) noexcept
    {
        auto& row = entry.evidence;
        if (row.submission.counts->effective > m_ItemsPerSlot)
        {
            row.payload = PayloadState::TooLarge;
            ++m_Usage.payloadRejected;
            return;
        }
        row.payload = PayloadState::Available;
        if (items.empty())
        {
            return;
        }
        // A delivery may be older than every retained prefix. Never displace a newer
        // execution just because an earlier copy completed late.
        const std::span owners{m_Owners.get(), m_PayloadSlots};
        auto slot = std::ranges::find(owners, nullptr);
        if (slot == owners.end())
        {
            const auto operation = [](const Entry* owner)
            { return owner->evidence.submission.primary.id.operation; };
            slot = std::ranges::min_element(owners, {}, operation);
            if (operation(*slot) > operation(&entry))
            {
                row.payload = PayloadState::Expired;
                ++m_Usage.payloadEvicted;
                return;
            }
            const auto old = operation(*slot);
            ReleasePayload(**slot);
            Notify(old, ChangeKind::Updated);
        }
        entry.slot = static_cast<size_t>(slot - owners.begin());
        *slot = &entry;
        std::ranges::copy(items, m_Work.get() + entry.slot * m_ItemsPerSlot);
        m_Usage.payloadBytes += items.size_bytes();
        m_Usage.peakPayloadBytes = std::max(m_Usage.peakPayloadBytes, m_Usage.payloadBytes);
    }

    bool EvidenceIndex::Update(const Submission& row,
                               std::optional<std::span<const WorkItem>> prefix,
                               const SceneResults* results) noexcept
    {
        auto* entry = Locate(row.primary.id);
        const auto* original = entry         ? &entry->evidence.submission
                               : m_Retention ? m_Retention->Find(row.primary.id)
                                             : nullptr;
        if (!original || !Consistent(row) || !Advances(*original, row) ||
            (results && (original->work != Delivery::Pending || row.work == Delivery::Pending ||
                         !Scene(row.primary.id))) ||
            (prefix && (!row.counts || original->work != Delivery::Pending ||
                        (row.counts->effective <= m_ItemsPerSlot &&
                         row.counts->effective != prefix->size()))))
        {
            return Reject();
        }
        if (m_Retention)
        {
            m_Retention->Update(row, prefix, results);
        }
        if (!entry)
        {
            Notify(row.primary.id.operation, ChangeKind::HeldUpdate);
            return true;
        }
        if (m_Scenes)
        {
            detail::SettleScene(m_Scenes[entry - m_Entries.get()], row, results);
        }
        entry->evidence.submission = row;
        if (prefix)
        {
            Store(*entry, *prefix);
        }
        Notify(row.primary.id.operation, ChangeKind::Updated);
        return true;
    }

    bool EvidenceIndex::SetProfile(GraphId primary, std::optional<ProfileSummary> summary) noexcept
    {
        auto* entry = Locate(primary);
        if (summary && (!summary->generation || !summary->position))
        {
            return Reject();
        }
        if (!entry)
        {
            if (!summary || !m_Retention || !m_Retention->Find(primary))
            {
                return Reject();
            }
            // A source can publish the immutable summary after live eviction.
            // Never replace the original projection kept by an older Hold.
            if (m_Retention->Link(primary, *summary))
            {
                Notify(primary.operation, ChangeKind::HeldUpdate);
            }
            return true;
        }
        auto& link = entry->evidence.profile;
        if (link == summary)
        {
            return true;
        }
        if (link && summary &&
            (link->generation != summary->generation || link->position >= summary->position))
        {
            return Reject();
        }
        link = summary;
        if (m_Retention && summary)
        {
            m_Retention->Link(primary, *summary);
        }
        Notify(primary.operation, ChangeKind::Updated);
        return true;
    }

    void EvidenceIndex::ProfileGap() noexcept
    {
        for (auto& entry : std::span{m_Entries.get(), m_RecordCapacity})
        {
            entry.evidence.profile.reset();
        }
        ++m_Usage.profileGaps;
        Notify(0, ChangeKind::ProfileGap);
    }

    BrowsePage EvidenceIndex::Browse(BrowseCursor cursor,
                                     std::span<IndexedEvidence> rows) const noexcept
    {
        const auto cutoff = cursor.cutoff;
        BrowsePage page{{}, cursor, m_Usage.evictedThrough};
        if (cutoff != Head(cutoff.range) || cutoff.range.first > cutoff.range.last)
        {
            page.status = PageStatus::Stale;
            return page;
        }
        for (size_t i = 0; i < m_Usage.records; ++i)
        {
            const auto& row = At(i).evidence;
            const auto op = row.submission.primary.id.operation;
            if (op > cursor.afterOperation && Matches(cutoff.range, op))
            {
                if (page.written == rows.size())
                {
                    page.more = true;
                    break;
                }
                rows[page.written++] = row;
                page.next.afterOperation = op;
            }
        }
        return page;
    }

    ChangePage EvidenceIndex::Changes(IndexCursor after, std::span<IndexChange> changes,
                                      std::optional<IndexCursor> cutoff) const noexcept
    {
        const auto end = cutoff.value_or(Head(after.range));
        const uint64_t earliest =
            m_Position < m_ChangeCapacity ? 1 : m_Position - m_ChangeCapacity + 1;
        ChangePage page{{}, after, end, earliest};
        if (after.run != m_Run || end.run != m_Run || after.range != end.range ||
            after.range.first > after.range.last || after.position > end.position ||
            end.position > m_Position)
        {
            page.status = PageStatus::Stale;
        }
        else if (after.position < earliest - 1)
        {
            page.status = PageStatus::Gap;
        }
        else
        {
            while (page.next.position < end.position)
            {
                const auto& change = m_Changes[page.next.position % m_ChangeCapacity];
                if (change.kind == ChangeKind::ProfileGap || Matches(after.range, change.operation))
                {
                    if (page.written == changes.size())
                    {
                        page.more = true;
                        break;
                    }
                    changes[page.written++] = change;
                }
                ++page.next.position;
            }
        }
        return page;
    }

    std::optional<size_t> EvidenceIndex::ReadWork(GraphId primary, size_t first,
                                                  std::span<WorkItem> items) const noexcept
    {
        const auto* entry = Locate(primary);
        if (!entry || entry->evidence.payload != PayloadState::Available)
        {
            return {};
        }
        const size_t count = entry->evidence.submission.counts->effective;
        if (first > count)
        {
            return {};
        }
        const size_t n = std::min(items.size(), count - first);
        if (n)
        {
            std::copy_n(m_Work.get() + entry->slot * m_ItemsPerSlot + first, n, items.data());
        }
        return n;
    }
}
