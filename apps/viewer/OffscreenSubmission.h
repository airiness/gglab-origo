#pragma once

#include <origo/rendergraph/Execution.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace origo::viewer
{
    inline constexpr auto kOffscreenTimeout = std::chrono::seconds(5);
    inline constexpr auto kOffscreenRetry = std::chrono::milliseconds(5);

    [[noreturn]] inline void StopWithPendingWork(const char* description)
    {
        // Stack owners still hold unsettled GPU credentials; do not unwind them.
        std::cerr << "Origo Viewer: " << description << std::endl;
        std::_Exit(EXIT_FAILURE);
    }

    template <typename Batch> void CancelOutput(Batch& batch)
    {
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + kOffscreenTimeout;
        while (batch.HasPendingList())
        {
            const auto error = batch.Cancel();
            if (!batch.HasPendingList())
            {
                if (error)
                {
                    // Reset can fault the device while cancelling a rejected submission.
                    const auto cause =
                        error->kind == rhi::RhiErrorKind::DeviceLost         ? "device lost: "
                        : error->kind == rhi::RhiErrorKind::ExecutionUnknown ? "execution unknown: "
                                                                             : "";
                    throw std::runtime_error(std::string("cancel output submission: ") + cause +
                                             rhi::FormatError(*error));
                }
                return;
            }
            if (Clock::now() >= deadline)
            {
                if (error)
                {
                    std::cerr << "output submission cancellation: " << rhi::FormatError(*error)
                              << '\n';
                }
                StopWithPendingWork("timeout settling the output batch");
            }
            std::this_thread::sleep_for(kOffscreenRetry);
        }
    }

    template <typename Batch>
    rhi::SyncPoint SubmitOutput(Batch& batch, std::vector<rendergraph::RecordedReadback>& readbacks,
                                std::vector<rendergraph::CaptureReadback>& captures,
                                rendergraph::ExecutionObservation* observation = nullptr)
    {
        if (const auto& error = batch.GetRecordingError())
        {
            CancelOutput(batch);
            throw std::runtime_error("record output submission: " + rhi::FormatError(*error));
        }
        auto result = batch.Submit(readbacks, captures, observation);
        if (const auto* submitted = std::get_if<rhi::SyncPoint>(&result))
        {
            return *submitted;
        }
        CancelOutput(batch);
        const auto* rejection = std::get_if<rendergraph::SubmitNotEnqueued>(&result);
        throw std::runtime_error(
            "submit output submission: " +
            rhi::FormatError(rejection ? rejection->error : std::get<rhi::RhiError>(result)));
    }
}
