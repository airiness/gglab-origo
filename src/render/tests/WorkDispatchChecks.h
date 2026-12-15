#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/test/TestDevice.h>

#include <map>

namespace origo::render::test
{
    struct ResidentWorkInputs
    {
        std::map<std::string, uint64_t> buffers;
        std::vector<std::byte> view;

        bool operator==(const ResidentWorkInputs&) const = default;
    };

    // Resident Detailed control: no scatter, probes or test kernels in the command stream.
    [[nodiscard]] ResidentWorkInputs
    CheckWorkDispatches(const rhi::test::TestDevice& backend, size_t first,
                        const SceneShaderArtifacts& shaders, const ScenePublishReceipt& receipt,
                        uint32_t maps, const GeometryWorkRequest& request);
}
