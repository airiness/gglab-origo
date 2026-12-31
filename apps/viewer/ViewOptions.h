#pragma once

#include <origo/viewer/CourtyardShot.h>
#include "SceneSelection.h"
#include "ViewerWork.h"

#if ORIGO_VIEWER_WINDOW
#include <origo/app/FramePacer.h>
#endif

#include <optional>
#include <string_view>

namespace origo::viewer
{
    struct ViewOptions
    {
#if ORIGO_VIEWER_WINDOW
        app::FramePacerDesc pacing;
        std::optional<bool> vsync;
#endif
        bool diagnostics = false;
#if ORIGO_VIEWER_CAPTURE
        bool captureSubmissions = false;
#if ORIGO_VIEWER_LIVE
        bool captureLive = false;
        bool captureLiveWork = false;
        bool captureLiveExport = false;
#endif
        bool captureWorkReady = false;
        uint64_t captureWorkOnce = 0;
#endif
        bool courtyard = true;
        SceneSelection selection;
        std::optional<double> animationTime;
        std::optional<CourtyardShot> shot;
        WorkOptions work;
        std::string_view profile;
        std::string_view displayMeasurement;
    };
}
