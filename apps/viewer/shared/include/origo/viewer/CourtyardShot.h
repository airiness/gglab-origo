#pragma once

#include <origo/render/SceneView.h>

#include <string_view>

namespace origo::viewer
{
    enum class CourtyardShot
    {
        Overview,
        Reverse,
        ReverseEdited
    };

    inline constexpr rhi::Extent2D kCourtyardShotExtent{960, 720};
    inline constexpr render::SceneDirectionalLight kCourtyardLight{
        {-0.45f, 0.84f, 0.55f}, 0.34f, 0.72f};

    [[nodiscard]] constexpr std::string_view GetShotName(CourtyardShot shot)
    {
        switch (shot)
        {
        case CourtyardShot::Overview:
            return "overview";
        case CourtyardShot::Reverse:
            return "reverse";
        case CourtyardShot::ReverseEdited:
            return "reverse-edited";
        }
        return {};
    }

    [[nodiscard]] constexpr double GetShotTime(CourtyardShot shot)
    {
        return shot == CourtyardShot::Overview ? 0.0 : 2.0;
    }
}
