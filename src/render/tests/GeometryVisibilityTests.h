#pragma once

#include <origo/render/SceneShaderArtifacts.h>

namespace origo::rhi
{
    class Device;
}

namespace origo::render
{
    class SceneSession;

    namespace detail
    {
        class SceneGpu;
    }

    namespace test
    {
        [[nodiscard]] const detail::SceneGpu& GetSessionGpu(const SceneSession& session);
        void CheckGeometryVisibility(const SceneShaderArtifacts& shaders);
        void CheckGeometryVisibility(const SceneShaderArtifacts& shaders, rhi::Device& device);
    }
}
