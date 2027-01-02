#pragma once

#include <origo/viewer/CourtyardShot.h>
#include "SceneSelection.h"
#include "ViewerWork.h"

#include <origo/render/SceneSession.h>

#include <filesystem>
#include <string_view>
#include <nlohmann/json_fwd.hpp>

namespace origo::rhi
{
    class Device;
}

namespace origo::viewer
{
    struct OffscreenReceipts;

    // Retry the same view only after the previous operation releases its pending cancellation.
    render::SceneViewReceipt SubmitOffscreenView(render::SceneSession& session, rhi::Queue& queue,
                                                 const render::SceneViewRequest& request,
                                                 WorkHistory* history, OffscreenReceipts* receipts,
                                                 uint64_t step);

    struct BenchmarkOptions
    {
        uint32_t warmup;
        uint32_t frames;
        rhi::Extent2D extent;
        std::string_view mode;
        std::filesystem::path report;
        std::optional<size_t> budgetBytes;
        std::optional<uint32_t> deadlineMs;
    };

    void ProfileOffscreen(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                          std::string_view mode);
    void RunOffscreenCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
    void RunWorldCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
    void CaptureCourtyard(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                          CourtyardShot shot, const std::filesystem::path& image,
                          const SceneSelection& selection, const WorkOptions& options,
                          DetailedExport* detailed, OffscreenReceipts* receipts);
    void BenchmarkCourtyard(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                            CourtyardShot shot, const BenchmarkOptions& benchmark,
                            const SceneSelection& selection, const WorkOptions& options,
                            const nlohmann::json& deviceInfo, OffscreenReceipts* receipts);
}
