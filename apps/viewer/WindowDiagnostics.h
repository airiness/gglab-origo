#pragma once

#include <origo/app/FramePacer.h>
#include <origo/rhi/Swapchain.h>

#include <nlohmann/json_fwd.hpp>

namespace origo::viewer
{
    struct OutputSubmission;

    struct WindowConditions
    {
        app::FramePacerDesc pacing;
        rhi::SwapchainInfo surface;

        [[nodiscard]] nlohmann::json Describe() const;
    };

    [[nodiscard]] const char* PresentName(const OutputSubmission& output);
    void ReportControl(bool diagnostics, const char* name);
    void ReportWindowOutput(const OutputSubmission& output, bool includeGraph);
}
