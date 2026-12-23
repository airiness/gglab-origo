#pragma once

#include <origo/render/SceneSession.h>

#include <array>
#include <exception>
#include <stdexcept>
#include <utility>

namespace origo::viewer
{
    class DetailedExport;
    class WindowCapture;

    inline constexpr size_t kFrameSlots = 2;
    inline constexpr size_t kViewerWorkGroups = 2;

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

    struct FollowedItem
    {
        uint64_t scene;
        render::GeometryWorkItem key;

        [[nodiscard]] std::optional<size_t> Find(uint64_t sceneId,
                                                 const render::GeometryWorkDetails& data) const;
    };

    // Only Submitted observations have a slot. Output can fail or be skipped independently.
    class WorkHistory
    {
    public:
        using Validate = void (*)(const render::GeometryWorkResult&);
        WorkHistory(const rhi::Queue& queue, bool diagnostics, Validate validate = nullptr,
                    DetailedExport* detailed = nullptr)
            : m_Queue(queue), m_Diagnostics(diagnostics), m_Validate(validate), m_Detailed(detailed)
        {
        }

        // Accept the publication before surfacing an independent batch diagnostic.
        WorkOutput* Track(const render::SceneViewReceipt& frame, const render::SceneViewDesc& view,
                          const std::optional<render::GeometryWorkRequest>& request);
        [[nodiscard]] std::exception_ptr Settle(std::span<render::GeometryWorkResult> results,
                                                const render::SceneSettlement& settlement);
        [[nodiscard]] size_t PendingCount() const;
        [[nodiscard]] bool IsPending(uint64_t sequence) const;
        [[nodiscard]] const auto& GetLatest() const { return m_Latest; }
#if ORIGO_VIEWER_CAPTURE
        void SetCapture(WindowCapture* capture) { m_Capture = capture; }
#endif

    private:
        struct Pending
        {
            render::ScenePublishReceipt receipt;
            render::SceneViewDesc view;
            render::GeometryWorkRequest request;
            WorkOutput output;
        };

        void Deliver(render::GeometryWorkResult& work);

        const rhi::Queue& m_Queue;
        bool m_Diagnostics;
        Validate m_Validate;
        DetailedExport* m_Detailed;
#if ORIGO_VIEWER_CAPTURE
        WindowCapture* m_Capture = nullptr;
#endif
        std::array<std::optional<Pending>, kViewerWorkGroups> m_Pending;
        std::optional<DeliveredWork> m_Latest;
    };

    // Poll transfers both channels exactly once. Finish every delivery before reporting errors.
    template <typename ReceiveProbe>
    render::SceneSettlement DispatchObservations(render::ScenePollResult&& batch, WorkHistory* work,
                                                 ReceiveProbe&& receive,
                                                 std::exception_ptr rejected = {})
    {
        for (auto& probe : batch.probes)
        {
            try
            {
                receive(std::move(probe));
            }
            catch (...)
            {
                if (!rejected)
                {
                    rejected = std::current_exception();
                }
            }
        }
        if (work)
        {
            auto error = work->Settle(batch.geometryWork, batch.settlement);
            if (!rejected)
            {
                rejected = error;
            }
        }
        else if (!batch.geometryWork.empty() && !rejected)
        {
            throw std::runtime_error("Unrequested geometry work");
        }
        if (rejected)
        {
            std::rethrow_exception(rejected);
        }
        return std::move(batch.settlement);
    }

    // Continuous hosts reserve the batch before submission, including when recording is off.
    // An observer can inspect it before delivery but cannot consume it or change its retry policy.
    template <typename ReceiveProbe, typename Observe>
    render::SceneSettlement PollObservations(render::SceneSession& session,
                                             render::ScenePollResult& buffer, WorkHistory* work,
                                             ReceiveProbe&& receive, Observe&& observe)
    {
        session.PollInto(buffer);
        std::exception_ptr rejected;
        try
        {
            observe(std::as_const(buffer));
        }
        catch (...)
        {
            rejected = std::current_exception();
        }
        return DispatchObservations(std::move(buffer), work, std::forward<ReceiveProbe>(receive),
                                    std::move(rejected));
    }

    [[nodiscard]] const render::GeometryWorkDetails*
    GetWorkDetails(const render::GeometryWorkResult& result);
}
