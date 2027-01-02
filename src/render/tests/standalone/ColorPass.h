#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/Pipeline.h>

#include <filesystem>
#include <vector>

namespace standalone
{
#if defined(SCENE_MESH_COLOR)
    std::vector<std::byte> ReadSwapProgram(const std::filesystem::path& root);
#endif

    void RunColorPass(origo::rhi::Device& device, origo::render::SceneSession& session,
                      origo::rhi::OwnedGraphicsPipeline& pipeline,
                      const std::filesystem::path& directory, bool observe);
}
