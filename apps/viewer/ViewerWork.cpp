#include "ViewerWork.h"

#include "ViewerDiagnostics.h"
#include "ViewerError.h"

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
        // Two full courtyard observations fit; the renderer computes and enforces actual charges.
        constexpr uint64_t kDetailedBytes = 8 * 1024;
        constexpr uint64_t kStatisticsBytes = 96;
        return {budgetBytes.value_or(request->inspection == render::GeometryWorkInspection::Detailed
                                         ? kDetailedBytes
                                         : kStatisticsBytes)};
    }

    const render::GeometryWorkDetails* GetWorkDetails(const render::GeometryWorkResult& result)
    {
        if (const auto* failure = std::get_if<render::GeometryWorkFailure>(&result.value))
        {
            return failure->evidence ? &*failure->evidence : nullptr;
        }
        return std::get_if<render::GeometryWorkDetails>(&result.value);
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

    render::ScenePollResult WorkHistory::Poll(render::SceneSession& session)
    {
        auto batch = session.Poll();
        std::exception_ptr rejected;
        for (auto& work : batch.geometryWork)
        {
            const auto slot = std::ranges::find_if(
                m_Pending,
                [&](const auto& pending)
                {
                    return pending && MatchesWork(work, pending->receipt, pending->view,
                                                  pending->request, m_Queue);
                });
            if (slot == m_Pending.end())
            {
                if (!rejected)
                {
                    rejected = std::make_exception_ptr(std::runtime_error(std::format(
                        "Unmatched geometry work observation #{}", work.publication.sequence)));
                }
                continue;
            }
            const auto output = (*slot)->output;
            slot->reset();
            if (m_Diagnostics)
            {
                auto record = DescribeWork(work);
                record["colorRevision"] = output.colorRevision;
                record["outputSubmissionPoint"] = output.point
                                                      ? nlohmann::json(output.point->GetValue())
                                                      : nlohmann::json(nullptr);
                Emit(record);
            }
            if (m_Validate)
            {
                // A rejected result must not discard another delivery in the same Poll.
                try
                {
                    m_Validate(work);
                }
                catch (...)
                {
                    if (!rejected)
                    {
                        rejected = std::current_exception();
                    }
                }
            }
            else if (const auto* failure = std::get_if<render::GeometryWorkFailure>(&work.value))
            {
                std::cerr << "Geometry work #" << work.publication.sequence << ": "
                          << FormatError(failure->error) << '\n';
            }
            m_Latest.emplace(std::move(work), output);
        }
        batch.geometryWork.clear();
        if (batch.settlement.diagnostic &&
            batch.settlement.diagnostic->kind == render::SceneSessionErrorKind::Terminal)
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
                              {"error", FormatError(*batch.settlement.diagnostic)}});
                    }
                    slot.reset();
                }
            }
        }
        if (rejected)
        {
            std::rethrow_exception(rejected);
        }
        return batch;
    }
}
