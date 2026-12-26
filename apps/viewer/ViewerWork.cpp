#include "ViewerWork.h"

#include "DetailedExport.h"
#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#if ORIGO_VIEWER_CAPTURE
#include "WindowCapture.h"
#endif

#include <origo/core/Require.h>

#include <algorithm>

namespace origo::viewer
{
    std::optional<render::GeometryWorkInspection> WorkOptions::Inspection() const
    {
        return request ? std::optional{request->inspection} : std::nullopt;
    }

    render::GeometryWorkBudget WorkOptions::Budget() const
    {
        if (!request)
        {
            return {};
        }
        // Allow two outstanding courtyard views. The renderer determines actual copy sizes.
        constexpr uint64_t kDetailedAllowance = 4 * 1024;
        constexpr uint64_t kStatisticsAllowance = 48;
        const auto perView = request->inspection == render::GeometryWorkInspection::Detailed
                                 ? kDetailedAllowance
                                 : kStatisticsAllowance;
        return {budgetBytes.value_or(perView * kViewerWorkGroups), kViewerWorkGroups};
    }

    const render::GeometryWorkDetails* GetWorkDetails(const render::GeometryWorkResult& result)
    {
        if (const auto* failure = std::get_if<render::GeometryWorkFailure>(&result.value))
        {
            return failure->evidence ? &*failure->evidence : nullptr;
        }
        return std::get_if<render::GeometryWorkDetails>(&result.value);
    }

    std::optional<size_t> FollowedItem::Find(uint64_t sceneId,
                                             const render::GeometryWorkDetails& data) const
    {
        if (sceneId == scene)
        {
            const auto prefix = std::span{data.list}.first(data.statistics.effectiveCount);
            const auto match =
                std::ranges::find_if(prefix,
                                     [&](const auto& item)
                                     {
                                         return item.instanceSlot == key.instanceSlot &&
                                                item.instanceGeneration == key.instanceGeneration &&
                                                item.sectionIndex == key.sectionIndex;
                                     });
            if (match != prefix.end())
            {
                return static_cast<size_t>(match - prefix.begin());
            }
        }
        return {};
    }

    WorkOutput* WorkHistory::Track(const render::SceneViewReceipt& frame,
                                   const render::SceneViewDesc& view,
                                   const std::optional<render::GeometryWorkRequest>& request)
    {
        using Status = render::GeometryWorkObservationStatus;
        core::Require(request.has_value() == (frame.geometryWorkStatus != Status::None),
                      "Unexpected geometry work observation status");
        WorkOutput* output = nullptr;
        if (frame.geometryWorkStatus == Status::Submitted)
        {
            const auto slot =
                std::ranges::find_if(m_Pending, [](const auto& entry) { return !entry; });
            core::Require(slot != m_Pending.end(), "Unexpected work observation count");
            output =
                &slot->emplace(frame.publication, view, *request,
                               WorkOutput{frame.color.GetContentRevision(),
                                          frame.publication.sceneId, frame.publication.sequence})
                     .output;
        }
        CheckObservations(frame.publication);
        return output;
    }

    size_t WorkHistory::PendingCount() const
    {
        return static_cast<size_t>(
            std::ranges::count_if(m_Pending, [](const auto& entry) { return entry.has_value(); }));
    }

    bool WorkHistory::IsPending(uint64_t sequence) const
    {
        return std::ranges::any_of(m_Pending, [sequence](const auto& entry)
                                   { return entry && entry->receipt.sequence == sequence; });
    }

    void WorkHistory::Deliver(render::GeometryWorkResult& work)
    {
        const auto slot = std::ranges::find_if(
            m_Pending, [&](const auto& pending)
            { return pending && SameSubmission(work.publication, pending->receipt, m_Queue); });
        if (slot == m_Pending.end())
        {
            throw std::runtime_error(
                std::format("Unmatched geometry work observation #{}", work.publication.sequence));
        }
        // A known submission cannot be redelivered, even when its contents are rejected.
        const auto pending = std::move(**slot);
        slot->reset();
        if (!MatchesWork(work, pending.receipt, pending.view, pending.request, m_Queue))
        {
            throw std::runtime_error(
                std::format("Mismatched geometry work contents #{}", work.publication.sequence));
        }
        const auto& output = pending.output;
#if ORIGO_VIEWER_CAPTURE
        if (m_Capture)
        {
            m_Capture->Work(work);
        }
#endif
        if (m_Diagnostics || m_Detailed)
        {
            auto record = DescribeWork(work);
            record["colorRevision"] = output.colorRevision;
            record["outputSubmissionPoint"] =
                output.point ? nlohmann::json(output.point->GetValue()) : nlohmann::json(nullptr);
            if (m_Diagnostics)
            {
                Emit(record);
            }
            // Keep the matched delivery before validation can throw or a later result replaces it.
            if (m_Detailed && GetWorkDetails(work))
            {
                m_Detailed->Keep(pending.receipt, pending.view, pending.request, output,
                                 std::move(record));
            }
        }
        if (m_Validate)
        {
            m_Validate(work);
        }
        else if (const auto* failure = std::get_if<render::GeometryWorkFailure>(&work.value))
        {
            std::cerr << "Geometry work #" << work.publication.sequence << ": "
                      << FormatError(failure->error) << '\n';
        }
        m_Latest.emplace(std::move(work), output);
    }

    std::exception_ptr WorkHistory::Settle(std::span<render::GeometryWorkResult> results,
                                           const render::SceneSettlement& settlement)
    {
        std::exception_ptr rejected;
        for (auto& work : results)
        {
            try
            {
                Deliver(work);
            }
            catch (...)
            {
                if (!rejected)
                {
                    rejected = std::current_exception();
                }
            }
        }
#if ORIGO_VIEWER_CAPTURE
        // A terminal batch can still deliver a valid prefix. Settle the rest before
        // propagating any observer or validation error from this batch.
        if (m_Capture)
        {
            m_Capture->Settled(settlement);
        }
#endif
        if (settlement.diagnostic &&
            settlement.diagnostic->kind == render::SceneSessionErrorKind::Terminal)
        {
            // Terminal settlement abandons undeliverable groups, not successful publications.
            for (auto& slot : m_Pending)
            {
                if (slot)
                {
                    if (m_Diagnostics)
                    {
                        Emit({{"event", "work-aborted"},
                              {"scene", slot->receipt.sceneId},
                              {"revision", slot->receipt.revision},
                              {"sequence", slot->receipt.sequence},
                              {"point", slot->receipt.point.GetValue()},
                              {"error", FormatError(*settlement.diagnostic)}});
                    }
                    slot.reset();
                }
            }
        }
        return rejected;
    }
}
