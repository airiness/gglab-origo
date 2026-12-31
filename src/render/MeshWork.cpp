#include "MeshWork.h"

#include <SceneShaders/ClearMeshGroups.h>
#include <SceneShaders/ExpandMeshGroups.h>
#include <SceneShaders/FinalizeMeshDraw.h>
#include <SceneShaders/MeshVisibility.h>

#include <origo/core/Bytes.h>
#include <origo/core/CheckedArithmetic.h>

#include <algorithm>
#include <limits>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    namespace
    {
        // A single record must also fit the common dispatch and visibility encoding limits.
        constexpr uint32_t kMaxGroups = 1u << 22;
        static_assert(kMaxGroups <= (1u << (32 - SceneAbi::kVisibilityTriangleBits)));
        static_assert(SceneAbi::kMeshVerticesPerGroup ==
                      SceneAbi::kMeshTrianglesPerGroup * SceneAbi::kTriangleCorners);
        static_assert(sizeof(SceneAbi::MeshGroup) == 16 && sizeof(SceneAbi::MeshDrawHeader) == 16);
    }

    void MeshDemand::Include(std::span<const GeometrySection> input)
    {
        // Each instance owns disjoint map slots. Both the number of sections and each
        // triangle count are bounded by uint32_t, so their product fits in uint64_t.
        sections += input.size();
        for (const auto& section : input)
        {
            groups +=
                PlanSceneDispatch(section.triangleCount, SceneAbi::kMeshTrianglesPerGroup).groupsX;
        }
    }

    std::optional<GeometryWorkError> CheckMeshShader(const rhi::MeshShaderLimits& limits)
    {
        constexpr auto threads = SceneAbi::kMeshTrianglesPerGroup;
        // Charge two full vectors for position and flat code, plus three index words per
        // primitive, with both arrays rounded up to a multiple of 32 elements.
        constexpr auto vertexSlots = (SceneAbi::kMeshVerticesPerGroup + 31u) & ~31u;
        constexpr auto primitiveSlots = (threads + 31u) & ~31u;
        constexpr auto outputBytes = vertexSlots * 2 * sizeof(glm::vec4) +
                                     primitiveSlots * SceneAbi::kTriangleCorners * sizeof(uint32_t);
        constexpr auto sharedBytes = sizeof(uint32_t); // groupshared invalidGroup
        for (auto check :
             {GeometryWorkError{"mesh", "localSizeX", threads, limits.localSize[0]},
              GeometryWorkError{"mesh", "localSizeY", 1, limits.localSize[1]},
              GeometryWorkError{"mesh", "localSizeZ", 1, limits.localSize[2]},
              GeometryWorkError{"mesh", "invocations", threads, limits.invocations},
              GeometryWorkError{"mesh", "outputVertices", SceneAbi::kMeshVerticesPerGroup,
                                limits.outputVertices},
              GeometryWorkError{"mesh", "outputPrimitives", threads, limits.outputPrimitives},
              GeometryWorkError{"mesh", "outputMemoryBytes", outputBytes, limits.outputMemoryBytes},
              GeometryWorkError{"mesh", "sharedMemoryBytes", sharedBytes,
                                limits.sharedMemoryBytes}})
        {
            if (check.actual > check.expected)
            {
                return check;
            }
        }
        return {};
    }

    std::variant<MeshPlan, GeometryWorkError>
    PlanMeshWork(MeshDemand demand, const GeometryWorkPlan& work, rhi::Extent2D extent,
                 const rhi::MeshShaderLimits& mesh, uint32_t computeGroupsX,
                 uint64_t maxBufferBytes, uint64_t maxStorageRangeBytes)
    {
        const auto pixels = uint64_t{extent.width} * extent.height;
        // RGBA8 visibility and linear color, D32 depth. Allocation remains subject to RHI limits.
        constexpr uint64_t bytesPerPixel = 3 * sizeof(uint32_t);
        if (!pixels)
        {
            return GeometryWorkError{"mesh", "minimum pixels", pixels, 1};
        }
        if (!core::TryMultiply(pixels, bytesPerPixel))
        {
            return GeometryWorkError{"mesh", "pixels", pixels,
                                     std::numeric_limits<uint64_t>::max() / bytesPerPixel};
        }
        if (demand.sections > work.maps)
        {
            return GeometryWorkError{"mesh", "sections", demand.sections, work.maps};
        }
        const bool mayTruncate = work.capacity < demand.sections;
        if (!work.capacity || !demand.sections)
        {
            return MeshPlan{0, mayTruncate};
        }
        if (demand.groups < demand.sections)
        {
            return GeometryWorkError{"mesh", "minimum groups", demand.groups, demand.sections};
        }
        if (demand.groups > kMaxGroups)
        {
            return GeometryWorkError{"mesh", "groupCapacity", demand.groups, kMaxGroups};
        }
        const auto groups = static_cast<uint32_t>(demand.groups);
        // A nonempty group table also bounds each single-record allocation. All views
        // start at byte zero. PlanGeometryWork already checks the storage alignment.
        static_assert(sizeof(SceneAbi::MeshGroup) >= sizeof(rhi::MeshIndirectRecord));
        const auto bytes = demand.groups * sizeof(SceneAbi::MeshGroup);
        const uint64_t x = std::min(groups, SceneAbi::kMeshRowWidth);
        const auto y = PlanSceneDispatch(groups, SceneAbi::kMeshRowWidth).groupsX;
        const auto computeLimit = std::min(computeGroupsX, kSceneMaxDispatchGroupsX);
        for (auto check :
             {GeometryWorkError{"meshGroups", "maxBufferBytes", bytes, maxBufferBytes},
              GeometryWorkError{"meshGroups", "maxStorageRangeBytes", bytes, maxStorageRangeBytes},
              GeometryWorkError{"clearMeshGroups", "groupsX", PlanWorkDispatch(groups).groupsX,
                                computeLimit},
              GeometryWorkError{"expandMeshGroups", "groupsX",
                                PlanWorkDispatch(work.capacity).groupsX, computeLimit},
              GeometryWorkError{"mesh", "groupsX", x, mesh.groupCount[0]},
              GeometryWorkError{"mesh", "groupsY", y, mesh.groupCount[1]},
              GeometryWorkError{"mesh", "groupsZ", 1, mesh.groupCount[2]},
              GeometryWorkError{"mesh", "totalGroupCount", x * y, mesh.totalGroupCount}})
        {
            if (check.actual > check.expected)
            {
                return check;
            }
        }
        return MeshPlan{groups, mayTruncate};
    }

    namespace
    {
        constexpr auto kCompute = rhi::PipelineStage::ComputeShader;
        constexpr auto kMesh = rhi::PipelineStage::MeshShader;
        constexpr rg::AccessUse kUav{rg::Usage::StructuredUav, kCompute};
        constexpr auto kView = rg::PushFieldKind::View;
        constexpr auto kValue = rg::PushFieldKind::Uint32;
        constexpr auto kStorage = rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::ShaderRead;
        constexpr auto kArguments =
            rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::IndirectArgument;
        using Clear = SceneAbi::ClearMeshIndices;
        using Expand = SceneAbi::ExpandMeshIndices;
        using Finalize = SceneAbi::FinalizeMeshIndices;
        using Draw = SceneAbi::MeshDrawIndices;

        MeshBuffer Storage(rg::Graph& graph, const char* name, uint64_t bytes,
                           rhi::BufferUsage usage = kStorage)
        {
            return {graph.CreateBuffer(name, {bytes, rhi::MemoryUsage::GpuOnly, usage}),
                    {0, bytes}};
        }

        template <typename T>
        rg::ViewBinding Write(rg::Graph& graph, rg::PassHandle pass, MeshBuffer& buffer,
                              uint32_t offset)
        {
            const auto output = graph.Write(pass, buffer.version, kUav, buffer.range,
                                            rg::WriteCoverage::FullOverwrite);
            buffer.version = output.version;
            return {output.token, rhi::DescriptorKind::StructuredBufferUav, offset, buffer.range,
                    sizeof(T)};
        }

        template <typename T>
        rg::ViewBinding Update(rg::Graph& graph, rg::PassHandle pass, MeshBuffer& buffer,
                               uint32_t offset)
        {
            const auto output = graph.ReadWrite(pass, buffer.version, kUav, buffer.range);
            buffer.version = output.version;
            return {output.token, rhi::DescriptorKind::StructuredBufferUav, offset, buffer.range,
                    sizeof(T)};
        }

        template <typename T>
        rg::ViewBinding Read(rg::Graph& graph, rg::PassHandle pass, const MeshBuffer& buffer,
                             uint32_t offset, rhi::PipelineStage stage = kCompute)
        {
            const auto token =
                graph.Read(pass, buffer.version, {rg::Usage::ShaderResource, stage}, buffer.range);
            return {token, rhi::DescriptorKind::StructuredBufferSrv, offset, buffer.range,
                    sizeof(T)};
        }

        rg::ViewBinding ReadGeometry(rg::Graph& graph, rg::PassHandle pass,
                                     const GeometrySource& geometry, rhi::PipelineStage stage,
                                     uint32_t offset)
        {
            const auto token = graph.Read(pass, geometry.version,
                                          {rg::Usage::ShaderResource, stage}, geometry.range);
            return {token, rhi::DescriptorKind::RawBufferSrv, offset, geometry.range};
        }

        void ClearGroups(rg::Graph& graph, ScenePasses& passes, MeshBuffer& groups,
                         MeshBuffer& counter, uint32_t groupCapacity,
                         rhi::ComputePipelineHandle pipeline)
        {
            const auto pass = graph.AddPass("Clear mesh groups", rg::PassKind::Compute);
            const std::array bindings{
                Write<SceneAbi::MeshGroup>(graph, pass, groups, offsetof(Clear, groups)),
                Write<SceneAbi::MeshDrawHeader>(graph, pass, counter, offsetof(Clear, counter))};
            namespace program = shader::ids::SceneShaders::ClearMeshGroups;
            static constexpr std::array fields{
                rg::PushField{"groups", offsetof(Clear, groups), kView},
                rg::PushField{"counter", offsetof(Clear, counter), kView},
                rg::PushField{"groupCapacity", offsetof(Clear, groupCapacity), kValue}};
            static constexpr rg::ShaderInputLayout layout{program::kProgramId,
                                                          program::kDefaultVariantId, fields};
            passes.Add(
                bindings.size(),
                {pass,
                 rg::ComputeCallback{
                     [pipeline, bindings, groupCapacity](rg::ComputeContext& context)
                     {
                         const Clear push{.groupCapacity = groupCapacity};
                         static_cast<void>(context.Dispatch(
                             pipeline, {PlanWorkDispatch(groupCapacity).groupsX, 1, 1},
                             {.push = core::Bytes(push), .views = bindings, .inputLayout = &layout},
                             "Clear mesh groups"));
                     }}});
        }

        void ExpandGroups(rg::Graph& graph, ScenePasses& passes, MeshDrawBatch& batch,
                          MeshBuffer& counter, rhi::ComputePipelineHandle pipeline)
        {
            const auto pass = graph.AddPass("Expand mesh groups", rg::PassKind::Compute);
            const auto command = batch.view.Read(graph, pass, kCompute, kCompute);
            const std::array bindings{
                ReadGeometry(graph, pass, batch.geometry, kCompute, offsetof(Expand, geometryData)),
                Read<SceneAbi::WorkItem>(graph, pass, batch.items, offsetof(Expand, items)),
                Read<SceneAbi::WorkBucket>(graph, pass, batch.bucket, offsetof(Expand, bucket)),
                Update<SceneAbi::MeshGroup>(graph, pass, batch.groups, offsetof(Expand, groups)),
                Update<SceneAbi::MeshDrawHeader>(graph, pass, counter, offsetof(Expand, counter))};
            namespace program = shader::ids::SceneShaders::ExpandMeshGroups;
            static constexpr std::array fields{
                rg::PushField{"geometryData", offsetof(Expand, geometryData), kView},
                rg::PushField{"items", offsetof(Expand, items), kView},
                rg::PushField{"bucket", offsetof(Expand, bucket), kView},
                rg::PushField{"groups", offsetof(Expand, groups), kView},
                rg::PushField{"counter", offsetof(Expand, counter), kView},
                rg::PushField{"capacity", offsetof(Expand, capacity), kValue},
                rg::PushField{"groupCapacity", offsetof(Expand, groupCapacity), kValue}};
            static constexpr rg::ShaderInputLayout layout{program::kProgramId,
                                                          program::kDefaultVariantId, fields};
            passes.Add(
                bindings.size(),
                {pass,
                 rg::ComputeCallback{
                     [command, pipeline, bindings, capacity = batch.capacity,
                      groupCapacity = batch.groupCapacity](rg::ComputeContext& context)
                     {
                         const Expand push{.capacity = capacity, .groupCapacity = groupCapacity};
                         static_cast<void>(command.Dispatch(
                             context, pipeline, {PlanWorkDispatch(push.capacity).groupsX, 1, 1},
                             core::Bytes(push), bindings, "Expand mesh groups", &layout));
                     }}});
        }

        void FinalizeDraw(rg::Graph& graph, ScenePasses& passes, MeshDrawBatch& batch,
                          const MeshBuffer& counts, const MeshBuffer& counter,
                          rhi::ComputePipelineHandle pipeline)
        {
            const auto pass = graph.AddPass("Finalize mesh draw", rg::PassKind::Compute);
            const auto command = batch.view.Read(graph, pass, kCompute, kCompute);
            const std::array bindings{
                Read<SceneAbi::WorkCounts>(graph, pass, counts, offsetof(Finalize, counts)),
                Read<SceneAbi::WorkBucket>(graph, pass, batch.bucket, offsetof(Finalize, bucket)),
                Read<SceneAbi::MeshDrawHeader>(graph, pass, counter, offsetof(Finalize, counter)),
                Write<SceneAbi::MeshDrawHeader>(graph, pass, batch.header,
                                                offsetof(Finalize, header)),
                Write<uint32_t>(graph, pass, batch.arguments, offsetof(Finalize, arguments))};
            namespace program = shader::ids::SceneShaders::FinalizeMeshDraw;
            static constexpr std::array fields{
                rg::PushField{"counts", offsetof(Finalize, counts), kView},
                rg::PushField{"bucket", offsetof(Finalize, bucket), kView},
                rg::PushField{"counter", offsetof(Finalize, counter), kView},
                rg::PushField{"header", offsetof(Finalize, header), kView},
                rg::PushField{"arguments", offsetof(Finalize, arguments), kView},
                rg::PushField{"capacity", offsetof(Finalize, capacity), kValue},
                rg::PushField{"groupCapacity", offsetof(Finalize, groupCapacity), kValue}};
            static constexpr rg::ShaderInputLayout layout{program::kProgramId,
                                                          program::kDefaultVariantId, fields};
            passes.Add(bindings.size(),
                       {pass, rg::ComputeCallback{
                                  [command, pipeline, bindings, capacity = batch.capacity,
                                   groupCapacity = batch.groupCapacity](rg::ComputeContext& context)
                                  {
                                      const Finalize push{.capacity = capacity,
                                                          .groupCapacity = groupCapacity};
                                      static_cast<void>(command.Dispatch(
                                          context, pipeline, {1, 1, 1}, core::Bytes(push), bindings,
                                          "Finalize mesh draw", &layout));
                                  }}});
        }
    }

    MeshDrawBatch AddMeshPasses(rg::Graph& graph, ScenePasses& passes,
                                const PreparedSceneView& view, const GeometrySource& geometry,
                                const WorkCopySources& sources, const GeometryWorkPlan& work,
                                const MeshPlan& plan, const MeshPrograms& programs)
    {
        // Only the final arguments are an indirect source. The header remains an SRV.
        auto counter = Storage(graph, "Mesh group counter", sizeof(SceneAbi::MeshDrawHeader));
        const MeshBuffer counts{*sources.counts, {0, work.countsBytes}};
        MeshDrawBatch batch{
            {*sources.list, {0, work.listBytes}},
            {*sources.bucket, {0, work.bucketBytes}},
            Storage(graph, "Mesh groups", plan.groupCapacity * sizeof(SceneAbi::MeshGroup)),
            Storage(graph, "Mesh draw header", sizeof(SceneAbi::MeshDrawHeader)),
            Storage(graph, "Mesh arguments", sizeof(rhi::MeshIndirectRecord), kArguments),
            geometry,
            work.capacity,
            plan.groupCapacity,
            graph,
            view};
        ClearGroups(graph, passes, batch.groups, counter, plan.groupCapacity,
                    programs.clearGroups.GetHandle());
        ExpandGroups(graph, passes, batch, counter, programs.expandGroups.GetHandle());
        FinalizeDraw(graph, passes, batch, counts, counter, programs.finalizeDraw.GetHandle());
        return batch;
    }

    void AddMeshDraw(rg::Graph& graph, ScenePasses& passes, rg::PassHandle pass,
                     rg::AccessToken color, const PreparedSceneView& view,
                     const MeshDrawBatch& batch, rhi::MeshPipelineHandle pipeline)
    {
        const auto arguments = graph.Read(pass, batch.arguments.version,
                                          {rg::Usage::IndirectArgument}, batch.arguments.range);
        const auto command = view.Read(graph, pass, kMesh, kMesh);
        const std::array bindings{
            ReadGeometry(graph, pass, batch.geometry, kMesh, offsetof(Draw, geometryData)),
            Read<SceneAbi::WorkItem>(graph, pass, batch.items, offsetof(Draw, items), kMesh),
            Read<SceneAbi::WorkBucket>(graph, pass, batch.bucket, offsetof(Draw, bucket), kMesh),
            Read<SceneAbi::MeshGroup>(graph, pass, batch.groups, offsetof(Draw, groups), kMesh),
            Read<SceneAbi::MeshDrawHeader>(graph, pass, batch.header, offsetof(Draw, header),
                                           kMesh)};
        namespace program = shader::ids::SceneShaders::MeshVisibility;
        static constexpr std::array fields{
            rg::PushField{"geometryData", offsetof(Draw, geometryData), kView},
            rg::PushField{"items", offsetof(Draw, items), kView},
            rg::PushField{"bucket", offsetof(Draw, bucket), kView},
            rg::PushField{"groups", offsetof(Draw, groups), kView},
            rg::PushField{"header", offsetof(Draw, header), kView},
            rg::PushField{"capacity", offsetof(Draw, capacity), kValue},
            rg::PushField{"groupCapacity", offsetof(Draw, groupCapacity), kValue}};
        static constexpr rg::ShaderInputLayout layout{program::kProgramId,
                                                      program::kDefaultVariantId, fields};
        passes.Add(
            bindings.size(),
            {pass, rg::GraphicsCallback{
                       [command, pipeline, bindings, capacity = batch.capacity,
                        groupCapacity = batch.groupCapacity, color, arguments,
                        extent = view.GetView().extent](rg::GraphicsContext& context)
                       {
                           const Draw push{.capacity = capacity, .groupCapacity = groupCapacity};
                           const rhi::Viewport viewport{0, 0, static_cast<float>(extent.width),
                                                        static_cast<float>(extent.height)};
                           const rhi::Scissor scissor{0, 0, extent.width, extent.height};
                           static_cast<void>(command.DrawMeshIndirect(
                               context, color, pipeline, arguments, viewport, scissor,
                               core::Bytes(push), bindings, layout));
                       }}});
    }
}
