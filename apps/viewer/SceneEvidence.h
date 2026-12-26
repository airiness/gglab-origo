#pragma once

#include <origo/capture/SceneEvidence.h>
#include <origo/render/SceneSession.h>

namespace origo::viewer
{
    [[nodiscard]] capture::SceneEvidence
    ProjectScene(capture::GraphId primary, const render::ScenePublishReceipt& receipt,
                 const render::SceneOverrideEdit* edit) noexcept;
    [[nodiscard]] capture::SceneResults
    ProjectResults(const capture::SceneEvidence& scene, const render::GeometryWorkStatistics* stats,
                   const render::GeometryWorkDetails* details) noexcept;
}
