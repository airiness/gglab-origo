#pragma once

#include <origo/rhi/Pipeline.h>
#include <origo/shader/ShaderContainer.h>

#include <cstdint>
#include <exception>

namespace origo::render::detail
{
    struct SceneShaderTarget
    {
        shader::TargetProfile containerProfile;
        shader::BindingStrategy containerBinding;
        rhi::ShaderProfile pipelineProfile;
        rhi::BindlessStrategy deviceBinding;

        [[nodiscard]] constexpr shader::ShaderKey MakeKey(std::uint64_t variant,
                                                          shader::ShaderStage stage) const noexcept
        {
            return {containerProfile, containerBinding, variant, stage};
        }

        // The validated entry and the returned description borrow the same container bytes.
        [[nodiscard]] constexpr rhi::PipelineShader
        DescribeStage(const shader::ShaderEntry& entry, std::uint32_t passBytes,
                      std::uint32_t pushBytes) const noexcept
        {
            return {ToRhiStage(entry.key.stage),
                    pipelineProfile,
                    deviceBinding,
                    entry.entryPoint,
                    entry.bytecode,
                    passBytes,
                    pushBytes};
        }

    private:
        static constexpr rhi::ShaderStage ToRhiStage(shader::ShaderStage stage) noexcept
        {
            switch (stage)
            {
            case shader::ShaderStage::Vertex:
                return rhi::ShaderStage::Vertex;
            case shader::ShaderStage::Fragment:
                return rhi::ShaderStage::Fragment;
            case shader::ShaderStage::Compute:
                return rhi::ShaderStage::Compute;
            case shader::ShaderStage::Mesh:
                return rhi::ShaderStage::Mesh;
            }
            std::terminate();
        }
    };

    [[nodiscard]] constexpr SceneShaderTarget
    GetSceneShaderTarget(rhi::BindlessStrategy binding) noexcept
    {
        switch (binding)
        {
        case rhi::BindlessStrategy::VulkanMutableV1:
            return {shader::TargetProfile::VulkanSpirv16, shader::BindingStrategy::VulkanMutableV1,
                    rhi::ShaderProfile::VulkanSpirv16, binding};
        case rhi::BindlessStrategy::D3d12DirectV1:
            return {shader::TargetProfile::D3d12Sm66, shader::BindingStrategy::D3d12DirectV1,
                    rhi::ShaderProfile::D3d12Sm66, binding};
        }
        std::terminate();
    }
}
