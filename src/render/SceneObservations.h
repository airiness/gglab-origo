#pragma once

#include "CompactWorkInspection.h"
#include "SceneReadback.h"

#include <origo/render/GeometryWorkResult.h>

#include <list>

namespace origo::render::detail
{
    // One graphics queue, in submission order. Completion alone never frees an observation.
    class GeometryWorkObservations
    {
        struct Group
        {
            SceneViewDesc view;
            GeometryWorkPlan plan;
            std::optional<ScenePublishReceipt> publication;
            glm::mat4 worldToClip{1};
            GeometryWorkReadbacks reads;
        };

    public:
        class Reservation
        {
        public:
            [[nodiscard]] bool IsGranted() const { return !m_Group.empty(); }
            void Release() noexcept { m_Group.clear(); }

        private:
            friend class GeometryWorkObservations;
            std::list<Group> m_Group;
        };

        explicit GeometryWorkObservations(GeometryWorkBudget budget) : m_Budget(budget) {}

        [[nodiscard]] GeometryWorkAvailability
        Inspect(const GeometryWorkPlan* plan,
                WorkAdmission unavailable = WorkAdmission::Unsupported) const;

        // The caller serializes submissions. Prepare the list node before recording and
        // splice it only after enqueue. A rejected attempt leaves the ledger untouched.
        [[nodiscard]] std::optional<GeometryWorkBudgetError>
        Reserve(Reservation& reservation, const SceneViewDesc& view,
                const GeometryWorkPlan& plan) const;
        void Commit(Reservation& reservation, const ScenePublishReceipt& publication,
                    const glm::mat4& worldToClip, GeometryWorkReadbacks reads) noexcept;

        [[nodiscard]] bool HasPending() const { return !m_Groups.empty(); }
        [[nodiscard]] size_t Capacity() const { return m_Budget.maxOutstandingGroups; }
        void PrepareResults(uint64_t completed, std::vector<GeometryWorkResult>& results,
                            bool reliable = false);
        // Only device faults stop the batch. Individual failures travel with their publication.
        [[nodiscard]] std::optional<SceneSessionError>
        Deliver(rhi::Device& device, std::vector<GeometryWorkResult>& results);
        void Abandon() noexcept;

    private:
        [[nodiscard]] static std::optional<SceneSessionError>
        Read(rhi::Device& device, Group& group, GeometryWorkResult& result);

        const GeometryWorkBudget m_Budget;
        uint64_t m_OutstandingBytes = 0;
        std::list<Group> m_Groups;
    };
}
