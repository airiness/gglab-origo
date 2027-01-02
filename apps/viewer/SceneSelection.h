#pragma once

#include <origo/core/Require.h>
#include <origo/viewer/ViewerScene.h>

namespace origo::viewer
{
    // Work observation can change without changing the producer.
    struct SceneSelection
    {
        bool directionalLight = true;
        std::optional<render::SceneMeshRequest> mesh{};

        [[nodiscard]] render::SceneViewRequest
        MakeRequest(const ViewerScene& scene, const OrbitCamera& camera, rhi::Extent2D extent) const
        {
            core::Require(!mesh || !directionalLight, "Mesh requires directional light off");
            auto request = scene.MakeViewRequest(camera, extent, directionalLight);
            request.mesh = mesh;
            return request;
        }
    };

    inline void CheckSceneProducer(const render::SceneViewRequest& request,
                                   const render::SceneViewReceipt& frame)
    {
        core::Require(request.mesh.has_value() == frame.mesh.has_value(),
                      "Scene producer does not match the submitted request");
        if (frame.mesh)
        {
            const auto& mesh = *frame.mesh;
            core::Require(
                !request.view.directionalLight && !frame.raster.draws && !frame.raster.triangles &&
                    mesh.indirectDraws <= 1 && (mesh.capacity || !mesh.indirectDraws) &&
                    mesh.frustumCulling == request.mesh->frustumCulling &&
                    mesh.capacity ==
                        request.mesh->experimentalCapacity.value_or(kCourtyardMapCapacity) &&
                    (!mesh.mayTruncate || mesh.capacity < kCourtyardMapCapacity),
                "Invalid Mesh courtyard receipt");
        }
    }
}
