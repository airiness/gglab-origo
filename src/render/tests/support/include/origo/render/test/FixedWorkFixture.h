#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/Pipeline.h>

#include <filesystem>
#include <functional>

namespace origo::render::test
{
    struct FixedWorkFrame
    {
        SceneViewDesc view;
        uint32_t instanceCapacity;
        uint64_t directDraws;
        std::span<const GeometryWorkItem> items;
        std::span<const SceneProbeRequest> probes{};
    };

    // Only tests load the fixed reference programs. The session still owns every submission.
    class FixedWorkFixture
    {
    public:
        FixedWorkFixture(rhi::Device& device, const std::filesystem::path& directory);

        // Real GPU checks must settle the session before propagating a failed assertion.
        void Run(RenderScene& scene, const SceneShaderArtifacts& shaders, uint64_t geometryBytes,
                 GeometryWorkBudget budget, const std::function<void(SceneSession&)>& check) const;

        [[nodiscard]] std::variant<SceneViewReceipt, SceneSessionError>
        Submit(SceneSession& session, const SceneViewRequest& request) const;

        void CheckFrame(SceneSession& session, const FixedWorkFrame& expected) const;

    private:
        rhi::Device& m_Device;
        rhi::OwnedComputePipeline m_Clear;
        rhi::OwnedComputePipeline m_Build;
    };
}
