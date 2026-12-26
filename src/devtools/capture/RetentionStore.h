#pragma once

#include <origo/capture/Retention.h>

#include <atomic>
#include <mutex>

namespace origo::capture
{
    class EvidenceIndex;

    namespace detail
    {
        void SettleScene(SceneEvidence& scene, const Submission& row,
                         const SceneResults* results) noexcept;

        // Only the host writes live holds. Independent readers share immutable versions.
        class Retention
        {
        public:
            Retention(uint64_t run, RetentionBudget budget, bool scenes);
            [[nodiscard]] RetentionUsage Usage() const noexcept;
            [[nodiscard]] HoldResult Hold(const EvidenceIndex& index, GraphId id,
                                          WorkRange range) noexcept;
            [[nodiscard]] bool Release(HoldKey key) noexcept;
            [[nodiscard]] SnapshotReader Freeze(HoldKey key, uint64_t cutoff) noexcept;
            [[nodiscard]] SnapshotReader Share(size_t version) noexcept;
            void Drop(size_t version) noexcept;
            [[nodiscard]] const ExecutionSnapshot* Read(size_t version) const noexcept;
            [[nodiscard]] const Submission* Find(GraphId id) const noexcept;
            [[nodiscard]] const SceneEvidence* Scene(GraphId id) const noexcept;
            void Update(const Submission& row, std::optional<std::span<const WorkItem>> prefix,
                        const SceneResults* results) noexcept;
            bool Link(GraphId id, ProfileSummary profile) noexcept;
            void ProfileThrough(uint64_t generation, uint64_t position) noexcept;

        private:
            friend struct ReleaseRetention;
            [[nodiscard]] RetentionOwner Pin() noexcept;
            std::atomic<size_t> m_Owners{1};
            struct Held
            {
                HoldKey key{};
                IndexedEvidence row{};
                WorkRange selection{};
                size_t count = 0, pins = 0;
                uint64_t profileCutoff = 0;
            };
            struct Version
            {
                ExecutionSnapshot snapshot{};
                size_t readers = 0;
                Held* payload = nullptr;
            };

            [[nodiscard]] Held* Lookup(HoldKey key) noexcept;
            [[nodiscard]] std::span<WorkItem> Items(const Held& held) noexcept;
            void Charge(size_t bytes) noexcept;
            void Unpin(Held& held) noexcept;
            uint64_t m_Run, m_Serial = 0, m_ProfileGeneration = 0, m_ProfilePosition = 0;
            RetentionBudget m_Budget;
            mutable std::mutex m_Mutex;
            RetentionUsage m_Usage;
            std::unique_ptr<Held[]> m_Holds;
            std::unique_ptr<Version[]> m_Versions;
            std::unique_ptr<WorkItem[]> m_Work;
            std::unique_ptr<SceneEvidence[]> m_Scenes;
            [[nodiscard]] size_t SceneBytes() const noexcept
            {
                return m_Scenes ? sizeof(SceneEvidence) : 0;
            }
        };
    }
}
