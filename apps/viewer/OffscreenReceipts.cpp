#include "OffscreenReceipts.h"

#include "ViewerDiagnostics.h"

#include <origo/app/ExecutionRun.h>

namespace origo::viewer
{
    namespace
    {
        const char* Status(rendergraph::ExecutionStatus status)
        {
            using enum rendergraph::ExecutionStatus;
            switch (status)
            {
            case None:
                return "none";
            case Recorded:
                return "recorded";
            case Cancelled:
                return "cancelled";
            case NotEnqueued:
                return "not-enqueued";
            case Submitted:
                return "submitted";
            case Failed:
                return "failed";
            }
            return "unknown";
        }

        const char* Decision(const OffscreenAttempt& attempt)
        {
            if (attempt.error)
            {
                using enum render::SceneSessionErrorKind;
                switch (*attempt.error)
                {
                case CancellationPending:
                    return "cancellation-pending";
                case Retry:
                    return "retry";
                case InvalidWork:
                    return "invalid-work";
                case Terminal:
                    return "terminal";
                }
            }
            return attempt.sequence ? "published" : "incomplete";
        }

        nlohmann::json Graph(const rendergraph::ExecutionResult& result)
        {
            const auto& key = result.key;
            return {{"run", key.run},        {"operation", key.operation},
                    {"graph", key.graph},    {"submission", key.submission},
                    {"point", result.point}, {"status", Status(result.status)}};
        }
    }

    OffscreenReceipts::OffscreenReceipts(size_t count) : ids(app::NewExecutionRun())
    {
        Emit({{"event", "execution-run"}, {"run", ids.Run()}});
        attempts.reserve(count);
    }

    void OffscreenAttempt::Published(const render::SceneViewReceipt& frame)
    {
        const auto& receipt = frame.publication;
        scene = receipt.sceneId;
        sequence = receipt.sequence;
        revision = receipt.revision;
        point = receipt.point.GetValue();
        color = frame.color.GetContentRevision();
    }

    void OffscreenAttempt::Rejected(const render::SceneSessionError& failure)
    {
        using enum render::SceneSessionErrorKind;
        error = failure.kind;
        // SceneSession reports a pending cancellation separately from a completed rejection.
        settled = failure.kind != CancellationPending && failure.kind != Terminal;
        const auto* cause = std::get_if<rhi::RhiError>(&failure.cause);
        recordingOutOfDescriptors =
            failure.kind == Retry && cause && cause->kind == rhi::RhiErrorKind::OutOfDescriptors &&
            primary.status == rendergraph::ExecutionStatus::Failed && !primary.key.submission;
    }

    void OffscreenReceipts::Write() const
    {
        for (const auto& a : attempts)
        {
            nlohmann::json record{{"event", "execution-attempt"},
                                  {"run", ids.Run()},
                                  {"step", a.step},
                                  {"warmup", a.warmup},
                                  {"operation", a.operation},
                                  {"decision", Decision(a)},
                                  {"settled", a.settled},
                                  {"primary", Graph(a.primary)},
                                  {"output", Graph(a.output)},
                                  {"scene", a.scene},
                                  {"sequence", a.sequence},
                                  {"revision", a.revision},
                                  {"point", a.point},
                                  {"color", a.color}};
            if (a.recordingOutOfDescriptors)
            {
                record["recordingFailure"] = "out-of-descriptors";
            }
            Emit(record);
        }
    }
}
