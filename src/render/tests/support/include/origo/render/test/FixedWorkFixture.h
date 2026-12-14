#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/Pipeline.h>

#include <filesystem>

namespace origo::render::test
{
    // Only tests load the fixed reference programs. The session still owns every submission.
    class FixedWorkFixture
    {
    public:
        FixedWorkFixture(rhi::Device& device, const std::filesystem::path& directory);

        static void SetBudget(SceneSession& session, uint64_t bytes, size_t groups = 2);

        [[nodiscard]] std::variant<SceneViewReceipt, SceneSessionError>
        Submit(SceneSession& session, const SceneViewRequest& request) const;

        void CheckFrame(SceneSession& session, uint32_t instanceCapacity,
                        const std::vector<GeometryWorkItem>& expected,
                        std::span<const SceneProbeRequest> probes = {}) const;

    private:
        rhi::Device& m_Device;
        rhi::OwnedComputePipeline m_Clear;
        rhi::OwnedComputePipeline m_Build;
    };
}
