#pragma once

#include "CourtyardShot.h"
#include "ViewerWork.h"

#include <optional>
#include <string_view>

namespace origo::viewer
{
    struct ViewOptions
    {
        bool diagnostics = false;
        bool courtyard = true;
        std::optional<double> animationTime;
        std::optional<CourtyardShot> shot;
        WorkOptions work;
        std::string_view profile;
        std::string_view displayMeasurement;
    };
}
