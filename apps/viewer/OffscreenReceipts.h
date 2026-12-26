#pragma once

#include <origo/render/SceneSession.h>

#include <vector>

namespace origo::viewer
{
    // Borrow graph observations only during the synchronous call. Keep numeric receipts
    // until after the batch so serializing a diagnostic never enters a measured interval.
    struct OffscreenAttempt
    {
        uint64_t step;
        uint64_t operation;
        bool warmup;
        rendergraph::ExecutionResult primary{};
        rendergraph::ExecutionResult output{};
        std::optional<render::SceneSessionErrorKind> error;
        bool recordingOutOfDescriptors = false;
        // A rejected attempt can be settled even when the measurement must stop.
        bool settled = false;
        uint64_t scene = 0, sequence = 0, revision = 0, point = 0, color = 0;

        void Published(const render::SceneViewReceipt& frame);
        void Rejected(const render::SceneSessionError& failure);
    };

    struct OffscreenReceipts
    {
        explicit OffscreenReceipts(size_t count);

        void Write() const;

        rendergraph::ExecutionIds ids;
        std::vector<OffscreenAttempt> attempts;
    };
}
