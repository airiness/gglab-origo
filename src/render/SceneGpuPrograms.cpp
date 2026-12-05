#include "SceneGpu.h"

#include <SceneShaders/ClearSceneTable.h>
#include <SceneShaders/ProbeScene.h>
#include <SceneShaders/ScatterSceneTable.h>

#include <origo/rhi/Device.h>
#include <origo/shader/ShaderContainer.h>

#include <format>

namespace origo::render::detail
{
    namespace
    {
        using namespace shader::ids::SceneShaders;
        constexpr std::array kClearVariants{
            ClearSceneTable::kDefaultVariantId, ClearSceneTable::kGeometryVariantId,
            ClearSceneTable::kMaterialVariantId, ClearSceneTable::kMaterialMapVariantId};
        constexpr std::array kScatterVariants{
            ScatterSceneTable::kDefaultVariantId, ScatterSceneTable::kGeometryVariantId,
            ScatterSceneTable::kMaterialVariantId, ScatterSceneTable::kMaterialMapVariantId};
        constexpr std::array kTableGroup{SceneAbi::kTableGroupSize, 1u, 1u};

        struct Kernel
        {
            const char* name;
            shader::ShaderIdentity identity;
            uint64_t variant;
            uint32_t passBytes;
            uint32_t pushBytes;
            std::array<uint32_t, 3> group;
        };

        std::variant<rhi::OwnedComputePipeline, rhi::RhiError>
        CreatePipeline(rhi::Device& device, rhi::BindlessStrategy strategy,
                       std::span<const std::byte> bytes, const Kernel& kernel)
        {
            const auto invalid = [&](std::string_view reason)
            {
                return rhi::RhiError{"create scene pipeline",
                                     std::format("{}: {}", kernel.name, reason),
                                     {},
                                     rhi::RhiErrorKind::InvalidUsage};
            };
            const auto container = shader::ShaderContainer::Open(bytes);
            if (const auto* error = std::get_if<shader::ContainerError>(&container))
            {
                return invalid(shader::DescribeContainerError(*error));
            }
            const bool vulkan = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            const auto entry = std::get<shader::ShaderContainer>(container).FindEntry(
                kernel.identity,
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 kernel.variant, shader::ShaderStage::Compute});
            if (const auto* error = std::get_if<shader::ContainerError>(&entry))
            {
                return invalid(shader::DescribeContainerError(*error));
            }
            const auto& program = std::get<shader::ShaderEntry>(entry);
            if (program.threadGroupSize != kernel.group)
            {
                return invalid("unexpected compute thread-group size");
            }
            return device.CreateComputePipeline(
                {{rhi::ShaderStage::Compute,
                  vulkan ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                  strategy, program.entryPoint, program.bytecode, kernel.passBytes,
                  kernel.pushBytes},
                 program.threadGroupSize});
        }
    }

    std::variant<SceneGpuPrograms, rhi::RhiError>
    SceneGpuPrograms::Create(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        const auto bindless = device.GetBindlessInfo();
        if (!bindless)
        {
            return rhi::RhiError{"create scene pipelines",
                                 "scene kernels require a bindless device",
                                 {},
                                 rhi::RhiErrorKind::InvalidUsage};
        }
        const auto strategy = bindless->strategy;
        SceneGpuPrograms result;
        for (size_t i = 0; i < kSceneTables.size(); ++i)
        {
            auto clear =
                CreatePipeline(device, strategy, artifacts.clear,
                               {"Clear scene table",
                                {ClearSceneTable::kProgramId, ClearSceneTable::kLayoutSignature},
                                kClearVariants[i],
                                0,
                                sizeof(SceneAbi::ClearIndices),
                                kTableGroup});
            if (auto* error = std::get_if<rhi::RhiError>(&clear))
            {
                return std::move(*error);
            }
            result.clear[i] = std::get<rhi::OwnedComputePipeline>(std::move(clear));

            auto scatter = CreatePipeline(
                device, strategy, artifacts.scatter,
                {"Scatter scene table",
                 {ScatterSceneTable::kProgramId, ScatterSceneTable::kLayoutSignature},
                 kScatterVariants[i],
                 0,
                 sizeof(SceneAbi::ScatterIndices),
                 kTableGroup});
            if (auto* error = std::get_if<rhi::RhiError>(&scatter))
            {
                return std::move(*error);
            }
            result.scatter[i] = std::get<rhi::OwnedComputePipeline>(std::move(scatter));
        }

        auto probe = CreatePipeline(device, strategy, artifacts.probe,
                                    {"Probe scene",
                                     {ProbeScene::kProgramId, ProbeScene::kLayoutSignature},
                                     ProbeScene::kDefaultVariantId,
                                     sizeof(SceneAbi::SceneRoot),
                                     sizeof(SceneAbi::ProbeIndices),
                                     {1, 1, 1}});
        if (auto* error = std::get_if<rhi::RhiError>(&probe))
        {
            return std::move(*error);
        }
        result.probe = std::get<rhi::OwnedComputePipeline>(std::move(probe));
        return result;
    }
}
