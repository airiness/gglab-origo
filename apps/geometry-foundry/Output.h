#pragma once
#include "Offscreen.h"

namespace origo::foundry
{
    using Pixels = std::array<std::byte, kExtent.width * kExtent.height * 4>;

    // File delivery is independent of the completed composite and readback.
    rhi::SyncPoint ReadOutput(rhi::Device& device, render::SceneSession& session,
                              render::SceneViewReceipt& frame,
                              rg::ExecutionObservation* observation, Json& output, Pixels& bytes);
    void SaveOutput(const fs::path& destination, const Pixels& bytes, Json& output);
}
