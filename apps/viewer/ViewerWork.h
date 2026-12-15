#pragma once

#include <origo/render/SceneSession.h>

#include <array>

namespace origo::viewer
{
    struct WorkOptions
    {
        std::optional<render::GeometryWorkRequest> request;
        std::optional<uint64_t> budgetBytes;
        std::optional<uint32_t> pollInterval;

        [[nodiscard]] std::optional<render::GeometryWorkInspection> Inspection() const;
        [[nodiscard]] render::GeometryWorkBudget Budget() const;
    };

    struct WorkOutput
    {
        uint64_t colorRevision;
        uint64_t scene;
        uint64_t sequence;
        std::optional<rhi::SyncPoint> point{};
    };

    struct DeliveredWork
    {
        render::GeometryWorkResult result;
        WorkOutput output;
    };

    // Only Submitted observations have a slot. Output can fail or be skipped independently.
    class WorkHistory
    {
    public:
        using Validate = void (*)(const render::GeometryWorkResult&);
        WorkHistory(const rhi::Queue& queue, bool diagnostics, Validate validate = nullptr)
            : m_Queue(queue), m_Diagnostics(diagnostics), m_Validate(validate)
        {
        }

        // Accept the publication before surfacing an independent batch diagnostic.
        WorkOutput* Track(const render::SceneViewReceipt& frame, const render::SceneViewDesc& view,
                          const std::optional<render::GeometryWorkRequest>& request);
        [[nodiscard]] render::ScenePollResult Poll(render::SceneSession& session);
        [[nodiscard]] size_t PendingCount() const;
        [[nodiscard]] bool IsPending(uint64_t sequence) const;
        [[nodiscard]] const auto& GetLatest() const { return m_Latest; }

    private:
        struct Pending
        {
            render::ScenePublishReceipt receipt;
            render::SceneViewDesc view;
            render::GeometryWorkRequest request;
            WorkOutput output;
        };

        const rhi::Queue& m_Queue;
        bool m_Diagnostics;
        Validate m_Validate;
        std::array<std::optional<Pending>, render::GeometryWorkBudget{}.maxOutstandingGroups>
            m_Pending;
        std::optional<DeliveredWork> m_Latest;
    };

    [[nodiscard]] const render::GeometryWorkDetails*
    GetWorkDetails(const render::GeometryWorkResult& result);
}
