#pragma once

#include <origo/render/SceneSession.h>

#include <chrono>
#include <optional>

namespace standalone
{
    inline constexpr origo::rhi::Extent2D kExtent{128, 96};
    inline constexpr auto kTimeout = std::chrono::seconds(10);

    [[noreturn]] void StopPending(const char* reason);
    struct Composition
    {
        origo::rhi::Extent2D target = kExtent;
        std::optional<origo::rhi::Extent2D> source{};
        origo::render::SceneOutputEncoding encoding = origo::render::SceneOutputEncoding::Linear;
    };

    void WriteOutput(origo::rhi::Device& device, origo::render::SceneSession& session,
                     origo::render::SceneViewReceipt& frame, Composition composition = {});
}
