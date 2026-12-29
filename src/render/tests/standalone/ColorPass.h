#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/Pipeline.h>

#include <filesystem>

namespace standalone
{
    void RunColorPass(origo::rhi::Device& device, origo::render::SceneSession& session,
                      origo::rhi::OwnedGraphicsPipeline& pipeline,
                      const std::filesystem::path& directory, bool observe);
}
