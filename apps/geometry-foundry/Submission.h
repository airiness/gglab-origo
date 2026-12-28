#pragma once

#include <origo/render/SceneSession.h>

#include <stdexcept>

namespace origo::foundry
{
    inline constexpr unsigned kAttemptLimit = 4;

    inline const char* ExecutionName(rendergraph::ExecutionStatus status)
    {
        using enum rendergraph::ExecutionStatus;
        switch (status)
        {
        case None:
            return "none";
        case Recorded:
            return "recorded";
        case NotEnqueued:
            return "not-enqueued";
        case Submitted:
            return "submitted";
        case Cancelled:
            return "cancelled";
        case Failed:
            return "failed";
        }
        return "unknown";
    }

    // An attempt owns no world advancement or edits. Only a definitive rejection
    // may return to submit. Pending cancellation has its own settlement first.
    template <typename Submit, typename Recover> auto SubmitTarget(Submit submit, Recover recover)
    {
        for (unsigned attempt = 1;; ++attempt)
        {
            auto result = submit();
            auto* error = std::get_if<render::SceneSessionError>(&result);
            if (!error)
            {
                return std::get<0>(std::move(result));
            }
            using enum render::SceneSessionErrorKind;
            if (error->kind != Retry && error->kind != CancellationPending)
            {
                throw std::runtime_error("Scene submission stopped");
            }
            if (error->kind == CancellationPending || attempt < kAttemptLimit)
            {
                // Drain even the last cancel-only batch. A failed settlement throws.
                recover(*error);
            }
            if (attempt == kAttemptLimit)
            {
                throw std::runtime_error("Scene submission retry limit");
            }
        }
    }
}
