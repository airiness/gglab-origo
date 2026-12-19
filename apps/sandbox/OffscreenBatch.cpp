#include "OffscreenBatch.h"

#include "ExitCode.h"

#include <origo/rhi/RhiError.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace origo::sandbox
{
    namespace
    {
        rhi::RhiError SettleFailedBatch(rendergraph::ExecutionBatch& batch,
                                        const rhi::RhiError& failure)
        {
            using Clock = std::chrono::steady_clock;
            const auto deadline = Clock::now() + std::chrono::seconds(5);
            while (batch.HasPendingList())
            {
                auto error = TryCancelOffscreenBatch(batch);
                if (!batch.HasPendingList())
                {
                    if (error)
                    {
                        return std::move(*error);
                    }
                    break;
                }
                if (Clock::now() >= deadline)
                {
                    try
                    {
                        std::cerr << "Sandbox shutdown timed out settling an offscreen batch after "
                                  << rhi::FormatError(failure) << '\n';
                        if (error)
                        {
                            std::cerr << rhi::FormatError(*error) << '\n';
                        }
                        std::cerr.flush();
                    }
                    catch (...)
                    {
                        std::fputs("Sandbox shutdown timed out settling an offscreen batch\n",
                                   stderr);
                        std::fflush(stderr);
                    }
                    // Keep the batch and the resources it borrows alive until process exit.
                    std::_Exit(static_cast<int>(ExitCode::Failure));
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
            return failure;
        }
    }

    std::variant<rhi::SyncPoint, rhi::RhiError>
    SubmitOffscreenBatch(rendergraph::ExecutionBatch& batch,
                         std::vector<rendergraph::RecordedReadback>& readbacks,
                         std::vector<rendergraph::CaptureReadback>& captures,
                         rendergraph::ExecutionObservation* observation)
    {
        if (const auto& error = batch.GetRecordingError())
        {
            return SettleFailedBatch(batch, *error);
        }
        auto result = batch.Submit(readbacks, captures, observation);
        if (const auto* point = std::get_if<rhi::SyncPoint>(&result))
        {
            return *point;
        }
        const auto* rejected = std::get_if<rendergraph::SubmitNotEnqueued>(&result);
        return SettleFailedBatch(batch,
                                 rejected ? rejected->error : std::get<rhi::RhiError>(result));
    }

    std::variant<rhi::SyncPoint, rhi::RhiError>
    SubmitOffscreenBatch(rendergraph::ExecutionBatch& batch,
                         rendergraph::ExecutionObservation* observation)
    {
        std::vector<rendergraph::RecordedReadback> readbacks;
        std::vector<rendergraph::CaptureReadback> captures;
        return SubmitOffscreenBatch(batch, readbacks, captures, observation);
    }
}
