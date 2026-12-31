#pragma once

#include <origo/viewer/CourtyardShot.h>

#include <origo/rhi/Swapchain.h>

#include <optional>
#include <nlohmann/json_fwd.hpp>

namespace origo::render
{
    struct SceneProbeResult;
    struct ScenePublishReceipt;
    struct SceneViewReceipt;
}

namespace origo::viewer
{
    struct OutputSubmission;
    struct WindowConditions;
    class ViewerScene;

    [[nodiscard]] const char* PresentModeName(rhi::PresentMode mode);
    [[nodiscard]] nlohmann::json DescribeWindowConditions(const WindowConditions& conditions);
    [[nodiscard]] const char* PresentName(const OutputSubmission& output);
    void ReportControl(bool diagnostics, const char* name);
    void ReportPublication(const ViewerScene& scene, const render::SceneViewReceipt& frame,
                           const render::SceneViewDesc& view, std::optional<CourtyardShot> shot,
                           bool animationPlaying);
    void ReportProbe(const ViewerScene& scene, const render::SceneProbeResult& probe);
    [[nodiscard]] nlohmann::json DescribeSkippedOutput(const render::ScenePublishReceipt& scene,
                                                       uint64_t colorRevision,
                                                       rhi::AcquireStatus status);
    void ReportWindowOutput(const OutputSubmission& output, bool includeGraph);
}
