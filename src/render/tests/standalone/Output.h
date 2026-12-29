#pragma once

#include <origo/render/SceneSession.h>

#include <chrono>

namespace standalone
{
    inline constexpr origo::rhi::Extent2D kExtent{128, 96};
    inline constexpr auto kTimeout = std::chrono::seconds(10);

    [[noreturn]] void StopPending(const char* reason);
    void WriteOutput(origo::rhi::Device& device, origo::render::SceneSession& session,
                     origo::render::SceneViewReceipt& frame);
}
