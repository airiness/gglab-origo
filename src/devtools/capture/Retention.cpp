#include "RetentionStore.h"
#include <origo/capture/EvidenceIndex.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace origo::capture
{
    namespace detail
    {
        RetentionOwner Retention::Pin() noexcept
        {
            m_Owners.fetch_add(1, std::memory_order_relaxed);
            return RetentionOwner(this);
        }

        void ReleaseRetention::operator()(Retention* store) const noexcept
        {
            if (store->m_Owners.fetch_sub(1, std::memory_order_acq_rel) == 1)
            {
                delete store;
            }
        }

        Retention::Retention(uint64_t run, RetentionBudget budget, bool scenes)
            : m_Run(run), m_Budget(budget)
        {
            if (!budget.holds || !budget.versions || !budget.readers)
            {
                throw std::invalid_argument("Empty retention budget");
            }
            auto remaining = budget.bytes;
            const auto charge = [&](size_t count, size_t stride)
            {
                if (count > remaining / stride)
                {
                    throw std::length_error("Retention budget exceeded");
                }
                remaining -= count * stride;
            };
            charge(1, sizeof(Retention));
            charge(budget.holds, sizeof(Held));
            charge(budget.versions, sizeof(Version));
            charge(budget.itemsPerHold, budget.holds * sizeof(WorkItem));
            if (scenes)
            {
                charge(budget.holds, sizeof(SceneEvidence));
                charge(budget.versions, sizeof(SceneEvidence));
                m_Scenes = std::make_unique<SceneEvidence[]>(budget.holds + budget.versions);
            }
            m_Usage.reservedBytes = budget.bytes - remaining;
            m_Holds = std::make_unique<Held[]>(budget.holds);
            m_Versions = std::make_unique<Version[]>(budget.versions);
            if (budget.itemsPerHold)
            {
                m_Work = std::make_unique<WorkItem[]>(budget.holds * budget.itemsPerHold);
            }
        }

        RetentionUsage Retention::Usage() const noexcept
        {
            const std::lock_guard lock(m_Mutex);
            return m_Usage;
        }

        void Retention::Charge(size_t bytes) noexcept
        {
            m_Usage.activeBytes += bytes;
            m_Usage.peakBytes = std::max(m_Usage.peakBytes, m_Usage.activeBytes);
        }

        std::span<WorkItem> Retention::Items(const Held& held) noexcept
        {
            if (!held.selection.count)
            {
                return {};
            }
            const auto slot = static_cast<size_t>(&held - m_Holds.get());
            return {m_Work.get() + slot * m_Budget.itemsPerHold, held.selection.count};
        }

        HoldResult Retention::Hold(const EvidenceIndex& index, GraphId id, WorkRange range) noexcept
        {
            const std::lock_guard lock(m_Mutex);
            const auto reject = [&](RetentionFailure reason)
            {
                ++m_Usage.rejected;
                return HoldResult{{}, reason};
            };
            const auto* source = index.Find(id);
            if (!source || (!range.count && range.first))
            {
                return reject(RetentionFailure::Invalid);
            }
            if (range.count > m_Budget.itemsPerHold || range.count > UINT32_MAX - range.first)
            {
                return reject(RetentionFailure::TooLarge);
            }
            for (auto& slot : std::span{m_Holds.get(), m_Budget.holds})
            {
                if (slot.key.serial || slot.pins)
                {
                    continue;
                }
                if (m_Serial == UINT64_MAX)
                {
                    return reject(RetentionFailure::TooLarge);
                }
                slot = {{m_Run, ++m_Serial}, *source, range};
                if (m_Scenes)
                {
                    const auto* sample = index.Scene(id);
                    m_Scenes[&slot - m_Holds.get()] = sample ? *sample : SceneEvidence{};
                }
                if (source->profile)
                {
                    const auto& profile = *source->profile;
                    slot.profileCutoff = profile.generation == m_ProfileGeneration
                                             ? std::max(profile.position, m_ProfilePosition)
                                             : profile.position;
                }
                if (!range.count)
                {
                    slot.row.payload = PayloadState::Absent;
                }
                else if (source->payload == PayloadState::Available)
                {
                    // Intersect the requested range with the effective prefix,
                    // just as when the same Work arrives after acquisition.
                    const auto first = std::min(range.first, source->submission.counts->effective);
                    const auto count = index.ReadWork(id, first, Items(slot));
                    if (!count)
                    {
                        slot.key = {};
                        return reject(RetentionFailure::Invalid);
                    }
                    slot.count = *count;
                }
                ++m_Usage.holds;
                Charge(sizeof(Held) + SceneBytes() + Items(slot).size_bytes());
                return {slot.key, RetentionFailure::None};
            }
            return reject(RetentionFailure::Busy);
        }

        Retention::Held* Retention::Lookup(HoldKey key) noexcept
        {
            if (key.run != m_Run || !key.serial)
            {
                return nullptr;
            }
            for (auto& held : std::span{m_Holds.get(), m_Budget.holds})
            {
                if (held.key == key)
                {
                    return &held;
                }
            }
            return nullptr;
        }

        void Retention::Unpin(Held& held) noexcept
        {
            if (!held.pins && !held.key.serial)
            {
                m_Usage.activeBytes -= sizeof(Held) + SceneBytes() + Items(held).size_bytes();
            }
        }

        bool Retention::Release(HoldKey key) noexcept
        {
            const std::lock_guard lock(m_Mutex);
            auto* held = Lookup(key);
            if (!held)
            {
                return false;
            }
            held->key = {};
            --m_Usage.holds;
            Unpin(*held);
            return true;
        }

        const Submission* Retention::Find(GraphId id) const noexcept
        {
            for (const auto& held : std::span{m_Holds.get(), m_Budget.holds})
            {
                if (held.key.serial && held.row.submission.primary.id == id)
                {
                    return &held.row.submission;
                }
            }
            return nullptr;
        }

        const SceneEvidence* Retention::Scene(GraphId id) const noexcept
        {
            if (m_Scenes)
            {
                for (size_t i = 0; i < m_Budget.holds; ++i)
                {
                    if (m_Holds[i].key.serial && m_Scenes[i].primary == id)
                    {
                        return &m_Scenes[i];
                    }
                }
            }
            return nullptr;
        }

        void SettleScene(SceneEvidence& scene, const Submission& row,
                         const SceneResults* results) noexcept
        {
            if (scene.primary != row.primary.id || row.work == Delivery::Pending)
            {
                return;
            }
            if (results)
            {
                scene.results = *results;
            }
            if (scene.resource == Delivery::Pending)
            {
                const bool before = scene.target != ResourceTarget::BucketAfterFinalize;
                const bool after = scene.target != ResourceTarget::CountsBeforeFinalize;
                if (scene.results.before.has_value() == before &&
                    scene.results.after.has_value() == after)
                {
                    scene.resource = Delivery::Available;
                }
                else
                {
                    scene.results.before.reset();
                    scene.results.after.reset();
                    scene.resource = Delivery::Failed;
                }
            }
        }

        void Retention::Update(const Submission& row,
                               std::optional<std::span<const WorkItem>> prefix,
                               const SceneResults* results) noexcept
        {
            for (auto& held : std::span{m_Holds.get(), m_Budget.holds})
            {
                if (!held.key.serial || held.row.submission.primary.id != row.primary.id)
                {
                    continue;
                }
                if (m_Scenes)
                {
                    SettleScene(m_Scenes[&held - m_Holds.get()], row, results);
                }
                held.row.submission = row;
                if (!prefix || !held.selection.count)
                {
                    continue;
                }
                // Work can settle only once. A previous version either has no items
                // or shares a range that will never be written again.
                if (prefix->size() != row.counts->effective)
                {
                    held.row.payload = PayloadState::TooLarge;
                    continue;
                }
                const auto start = std::min<size_t>(held.selection.first, prefix->size());
                const auto remaining = prefix->subspan(start);
                const auto destination = Items(held);
                held.count = std::min(remaining.size(), destination.size());
                std::ranges::copy(remaining.first(held.count), destination.begin());
                held.row.payload = PayloadState::Available;
            }
        }

        bool Retention::Link(GraphId id, ProfileSummary profile) noexcept
        {
            bool added = false;
            for (auto& held : std::span{m_Holds.get(), m_Budget.holds})
            {
                if (held.key.serial && held.row.submission.primary.id == id && !held.row.profile)
                {
                    held.row.profile = profile;
                    held.profileCutoff = profile.position;
                    added = true;
                }
            }
            return added;
        }

        void Retention::ProfileThrough(uint64_t generation, uint64_t position) noexcept
        {
            m_ProfileGeneration = generation;
            m_ProfilePosition = position;
            for (auto& held : std::span{m_Holds.get(), m_Budget.holds})
            {
                if (held.key.serial && held.row.profile &&
                    held.row.profile->generation == generation)
                {
                    held.profileCutoff = std::max(held.profileCutoff, position);
                }
            }
        }

        SnapshotReader Retention::Freeze(HoldKey key, uint64_t cutoff) noexcept
        {
            const std::lock_guard lock(m_Mutex);
            auto* held = Lookup(key);
            if (!held)
            {
                ++m_Usage.rejected;
                return SnapshotReader(RetentionFailure::Invalid);
            }
            if (m_Usage.readers < m_Budget.readers)
            {
                for (size_t i = 0; i < m_Budget.versions; ++i)
                {
                    auto& version = m_Versions[i];
                    if (version.readers)
                    {
                        continue;
                    }
                    version.snapshot = {held->row, cutoff, held->profileCutoff, held->selection,
                                        Items(*held).first(held->count)};
                    if (m_Scenes)
                    {
                        const auto& sample = m_Scenes[held - m_Holds.get()];
                        if (sample.primary == held->row.submission.primary.id)
                        {
                            auto& frozen = m_Scenes[m_Budget.holds + i];
                            frozen = sample;
                            version.snapshot.scene = &frozen;
                        }
                    }
                    if (held->count)
                    {
                        ++held->pins;
                        version.payload = held;
                    }
                    ++version.readers;
                    ++m_Usage.readers;
                    ++m_Usage.versions;
                    Charge(sizeof(Version) + SceneBytes());
                    return SnapshotReader(Pin(), i);
                }
            }
            ++m_Usage.rejected;
            return SnapshotReader(RetentionFailure::Busy);
        }

        SnapshotReader Retention::Share(size_t version) noexcept
        {
            const std::lock_guard lock(m_Mutex);
            if (m_Usage.readers == m_Budget.readers)
            {
                ++m_Usage.rejected;
                return SnapshotReader(RetentionFailure::Busy);
            }
            ++m_Usage.readers;
            ++m_Versions[version].readers;
            return SnapshotReader(Pin(), version);
        }

        const ExecutionSnapshot* Retention::Read(size_t version) const noexcept
        {
            return &m_Versions[version].snapshot;
        }

        void Retention::Drop(size_t index) noexcept
        {
            const std::lock_guard lock(m_Mutex);
            --m_Usage.readers;
            auto& version = m_Versions[index];
            if (--version.readers)
            {
                return;
            }
            --m_Usage.versions;
            m_Usage.activeBytes -= sizeof(Version) + SceneBytes();
            if (version.payload)
            {
                --version.payload->pins;
                Unpin(*version.payload);
            }
            version = {};
        }
    }

    SnapshotReader::SnapshotReader(detail::RetentionOwner owner, size_t slot) noexcept
        : m_Owner(std::move(owner)), m_Slot(slot)
    {
    }

    SnapshotReader::SnapshotReader(SnapshotReader&&) noexcept = default;

    SnapshotReader& SnapshotReader::operator=(SnapshotReader&& other) noexcept
    {
        if (this != &other)
        {
            if (m_Owner)
            {
                m_Owner->Drop(m_Slot);
            }
            m_Owner = std::move(other.m_Owner);
            m_Slot = other.m_Slot;
            m_Failure = other.m_Failure;
        }
        return *this;
    }

    SnapshotReader::~SnapshotReader()
    {
        if (m_Owner)
        {
            m_Owner->Drop(m_Slot);
        }
    }

    RetentionFailure SnapshotReader::Failure() const noexcept
    {
        return m_Owner ? RetentionFailure::None : m_Failure;
    }

    const ExecutionSnapshot* SnapshotReader::operator->() const noexcept
    {
        return m_Owner ? m_Owner->Read(m_Slot) : nullptr;
    }

    SnapshotReader SnapshotReader::Share() const noexcept
    {
        return m_Owner ? m_Owner->Share(m_Slot) : SnapshotReader(m_Failure);
    }

    HoldResult EvidenceIndex::Hold(GraphId primary, WorkRange selection) noexcept
    {
        return m_Retention ? m_Retention->Hold(*this, primary, selection)
                           : HoldResult{{}, RetentionFailure::Disabled};
    }

    bool EvidenceIndex::Release(HoldKey key) noexcept
    {
        return m_Retention && m_Retention->Release(key);
    }

    SnapshotReader EvidenceIndex::Freeze(HoldKey key) const noexcept
    {
        return m_Retention ? m_Retention->Freeze(key, m_Position)
                           : SnapshotReader(RetentionFailure::Disabled);
    }

    RetentionUsage EvidenceIndex::Retained() const noexcept
    {
        return m_Retention ? m_Retention->Usage() : RetentionUsage{};
    }

    const Submission* EvidenceIndex::Tracked(GraphId primary) const noexcept
    {
        if (const auto* entry = Find(primary))
        {
            return &entry->submission;
        }
        return m_Retention ? m_Retention->Find(primary) : nullptr;
    }

    void EvidenceIndex::ProfileThrough(uint64_t generation, uint64_t position) noexcept
    {
        if (m_Retention)
        {
            m_Retention->ProfileThrough(generation, position);
        }
    }
}
