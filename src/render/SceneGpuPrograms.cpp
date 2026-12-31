#include "SceneGpu.h"
#include "SceneShaderTarget.h"

#include <SceneShaders/AppendWork.h>
#include <SceneShaders/BuildFixedWork.h>
#include <SceneShaders/ClearCompactWork.h>
#include <SceneShaders/ClearFixedWork.h>
#include <SceneShaders/ClearGeometry.h>
#include <SceneShaders/ClearMeshGroups.h>
#include <SceneShaders/ClearSceneTable.h>
#include <SceneShaders/ClearWorkChecks.h>
#include <SceneShaders/ConsumeWork.h>
#include <SceneShaders/ExpandMeshGroups.h>
#include <SceneShaders/FinalizeMeshDraw.h>
#include <SceneShaders/FinalizeWork.h>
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
        constexpr std::array kWorkGroup{SceneAbi::kWorkGroupSize, 1u, 1u};
        static_assert(ClearCompactWork::kDefaultComputePushSizeBytes ==
                      sizeof(SceneAbi::ClearCompactIndices));
        static_assert(AppendWork::kDefaultComputePassSizeBytes ==
                      sizeof(SceneAbi::SceneViewConstants));
        static_assert(AppendWork::kDefaultComputePushSizeBytes ==
                      sizeof(SceneAbi::AppendWorkIndices));
        static_assert(FinalizeWork::kDefaultComputePushSizeBytes ==
                      sizeof(SceneAbi::FinalizeWorkIndices));
        static_assert(ClearMeshGroups::kDefaultComputePassSizeBytes == 0 &&
                      ClearMeshGroups::kDefaultComputePushSizeBytes ==
                          sizeof(SceneAbi::ClearMeshIndices));
        static_assert(ExpandMeshGroups::kDefaultComputePassSizeBytes ==
                          sizeof(SceneAbi::SceneViewConstants) &&
                      ExpandMeshGroups::kDefaultComputePushSizeBytes ==
                          sizeof(SceneAbi::ExpandMeshIndices));
        static_assert(FinalizeMeshDraw::kDefaultComputePassSizeBytes ==
                          sizeof(SceneAbi::SceneViewConstants) &&
                      FinalizeMeshDraw::kDefaultComputePushSizeBytes ==
                          sizeof(SceneAbi::FinalizeMeshIndices));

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
        CreatePipeline(rhi::Device& device, SceneShaderTarget target,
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
            const auto entry = std::get<shader::ShaderContainer>(container).FindEntry(
                kernel.identity, target.MakeKey(kernel.variant, shader::ShaderStage::Compute));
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
                {target.DescribeStage(program, kernel.passBytes, kernel.pushBytes),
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
        const auto target = GetSceneShaderTarget(bindless->strategy);
        SceneGpuPrograms result;
        for (size_t i = 0; i < kSceneTables.size(); ++i)
        {
            auto clear =
                CreatePipeline(device, target, artifacts.clear,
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
                device, target, artifacts.scatter,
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

        if (!artifacts.geometry.empty())
        {
            auto clear =
                CreatePipeline(device, target, artifacts.clearGeometry,
                               {"Clear geometry",
                                {ClearGeometry::kProgramId, ClearGeometry::kLayoutSignature},
                                ClearGeometry::kDefaultVariantId,
                                0,
                                sizeof(SceneAbi::ClearIndices),
                                {SceneAbi::kGeometryClearGroupSize, 1u, 1u}});
            if (auto* error = std::get_if<rhi::RhiError>(&clear))
            {
                return std::move(*error);
            }
            result.clearGeometry = std::get<rhi::OwnedComputePipeline>(std::move(clear));
        }

        if (artifacts.work)
        {
            struct Program
            {
                std::span<const std::byte> bytes;
                rhi::OwnedComputePipeline& pipeline;
                Kernel kernel;
            };
            const auto load =
                [&](std::initializer_list<Program> programs) -> std::optional<rhi::RhiError>
            {
                for (const auto& program : programs)
                {
                    auto created = CreatePipeline(device, target, program.bytes, program.kernel);
                    if (auto* error = std::get_if<rhi::RhiError>(&created))
                    {
                        return std::move(*error);
                    }
                    program.pipeline = std::get<rhi::OwnedComputePipeline>(std::move(created));
                }
                return {};
            };
            const auto& compact = *artifacts.work;
            auto& work = result.work.emplace();
            if (auto error = load(
                    {Program{compact.clear,
                             work.clear,
                             {"Clear compact work",
                              {ClearCompactWork::kProgramId, ClearCompactWork::kLayoutSignature},
                              ClearCompactWork::kDefaultVariantId,
                              0,
                              sizeof(SceneAbi::ClearCompactIndices),
                              kWorkGroup}},
                     Program{compact.append,
                             work.append,
                             {"Append work",
                              {AppendWork::kProgramId, AppendWork::kLayoutSignature},
                              AppendWork::kDefaultVariantId,
                              sizeof(SceneAbi::SceneViewConstants),
                              sizeof(SceneAbi::AppendWorkIndices),
                              kWorkGroup}},
                     Program{compact.finalize,
                             work.finalize,
                             {"Finalize work",
                              {FinalizeWork::kProgramId, FinalizeWork::kLayoutSignature},
                              FinalizeWork::kDefaultVariantId,
                              0,
                              sizeof(SceneAbi::FinalizeWorkIndices),
                              {1, 1, 1}}}}))
            {
                return std::move(*error);
            }
            if (artifacts.mesh)
            {
                const auto& shaders = *artifacts.mesh;
                auto& mesh = result.mesh.emplace();
                if (auto error = load(
                        {Program{shaders.clearGroups,
                                 mesh.clearGroups,
                                 {"Clear mesh groups",
                                  {ClearMeshGroups::kProgramId, ClearMeshGroups::kLayoutSignature},
                                  ClearMeshGroups::kDefaultVariantId,
                                  0,
                                  sizeof(SceneAbi::ClearMeshIndices),
                                  kWorkGroup}},
                         Program{
                             shaders.expandGroups,
                             mesh.expandGroups,
                             {"Expand mesh groups",
                              {ExpandMeshGroups::kProgramId, ExpandMeshGroups::kLayoutSignature},
                              ExpandMeshGroups::kDefaultVariantId,
                              sizeof(SceneAbi::SceneViewConstants),
                              sizeof(SceneAbi::ExpandMeshIndices),
                              kWorkGroup}},
                         Program{
                             shaders.finalizeDraw,
                             mesh.finalizeDraw,
                             {"Finalize mesh draw",
                              {FinalizeMeshDraw::kProgramId, FinalizeMeshDraw::kLayoutSignature},
                              FinalizeMeshDraw::kDefaultVariantId,
                              sizeof(SceneAbi::SceneViewConstants),
                              sizeof(SceneAbi::FinalizeMeshIndices),
                              {1, 1, 1}}}}))
                {
                    return std::move(*error);
                }
                if (auto error = mesh.CreateRaster(device, shaders))
                {
                    return std::move(*error);
                }
            }
            if (compact.detailed)
            {
                const auto& shaders = *compact.detailed;
                auto& detailed = work.detailed.emplace();
                if (auto error = load(
                        {Program{shaders.clearFixed,
                                 detailed.clearFixed,
                                 {"Clear fixed work",
                                  {ClearFixedWork::kProgramId, ClearFixedWork::kLayoutSignature},
                                  ClearFixedWork::kDefaultVariantId,
                                  0,
                                  sizeof(SceneAbi::ClearIndices),
                                  kWorkGroup}},
                         Program{shaders.buildFixed,
                                 detailed.buildFixed,
                                 {"Build fixed work",
                                  {BuildFixedWork::kProgramId, BuildFixedWork::kLayoutSignature},
                                  BuildFixedWork::kDefaultVariantId,
                                  sizeof(SceneAbi::SceneViewConstants),
                                  sizeof(SceneAbi::FixedWorkIndices),
                                  kWorkGroup}},
                         Program{shaders.clearChecks,
                                 detailed.clearChecks,
                                 {"Clear work checks",
                                  {ClearWorkChecks::kProgramId, ClearWorkChecks::kLayoutSignature},
                                  ClearWorkChecks::kDefaultVariantId,
                                  0,
                                  sizeof(SceneAbi::ClearWorkChecksIndices),
                                  kWorkGroup}},
                         Program{shaders.consume,
                                 detailed.consume,
                                 {"Consume work",
                                  {ConsumeWork::kProgramId, ConsumeWork::kLayoutSignature},
                                  ConsumeWork::kDefaultVariantId,
                                  sizeof(SceneAbi::SceneViewConstants),
                                  sizeof(SceneAbi::ConsumeWorkIndices),
                                  kWorkGroup}}}))
                {
                    return std::move(*error);
                }
            }
        }
        auto probe = CreatePipeline(device, target, artifacts.probe,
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
