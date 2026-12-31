#include "SceneShaderFixture.h"
#include "SceneVisibility.h"

#include <origo/core/Require.h>
#include <origo/render/SceneSession.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <iostream>

namespace
{
    using namespace origo;
    using namespace render;
    using namespace render::detail;
    using core::Require;
    namespace rg = rendergraph;
    using Stage = rhi::PipelineStage;
    constexpr SceneDesc kScene{2, 1, 1, 12};
    constexpr uint64_t kStore = 4096;
    constexpr SceneStorageLimits kLimits{kStore, 16, kStore, 16};

    void CheckUnsupported(rhi::Device& device, test::SceneShaderFixture& fixture)
    {
        auto scene = std::get<RenderScene>(RenderScene::Create(kScene));
        auto shaders = fixture.Compact(fixture.Raster(fixture.Metadata()));
        shaders.mesh = SceneMeshShaders{};
        auto rejected = [&](std::string_view field)
        {
            auto result = SceneSession::Create(device, scene, shaders, kStore);
            auto& error = std::get<SceneSessionError>(result);
            Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                        std::get<SceneError>(error.cause).field == field,
                    "Invalid Mesh session accepted or misclassified");
        };
        rejected("meshShaders");
        shaders = fixture.Mesh(shaders);
        rejected("meshShaderEnabled");
        shaders.mesh.reset();
        auto session = std::get<std::unique_ptr<SceneSession>>(
            SceneSession::Create(device, scene, shaders, kStore));
        SceneViewRequest request{.view = {.extent = {64, 64}}, .mesh = SceneMeshRequest{}};
        const auto before = session->GetState();
        const auto error = std::get<SceneSessionError>(session->SubmitView(request));
        Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                    session->GetState().sequence == before.sequence,
                "Explicit Mesh must never submit Direct");
        Require(session->Close().canDestroy, "Rejected session retained a lease");
    }

    // Scripted buffers only supply typed, frozen table views. No callback is recorded or executed.
    struct Table
    {
        Table(rhi::Device& device, const SceneTableAllocation& allocation, uint32_t stride)
            : desc{allocation.sizeBytes, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ShaderRead},
              buffer(std::get<rhi::OwnedBuffer>(device.CreateBuffer(desc))),
              owner(buffer.GetHandle()),
              view(std::get<rg::ImportedStructuredView>(rg::ImportedStructuredView::Create(
                  device, buffer.GetHandle(), {0, allocation.sizeBytes}, stride)))
        {
            Require(!owner.WriteBuffer(device, 0, std::vector<std::byte>(allocation.sizeBytes)),
                    "Could not initialize the table");
        }

        rhi::BufferDesc desc;
        rhi::OwnedBuffer buffer;
        rg::ImportedResource owner;
        rg::ImportedStructuredView view;
    };

    enum class Fault
    {
        None,
        MissingRead,
        ShortRecord,
        StaleGroups
    };

    const rg::PlannedAccess& Find(const rg::PlannedPass& pass, const MeshBuffer& buffer,
                                  rg::AccessUse use)
    {
        const auto it = std::ranges::find_if(
            pass.accesses,
            [&](const auto& access)
            {
                return access.input.resource == buffer.version.GetResourceIndex() &&
                       access.use == use && access.ranges.size() == 1 &&
                       std::get<rhi::BufferRange>(access.ranges.front()) == buffer.range;
            });
        Require(it != pass.accesses.end(), "Missing buffer range or shader stage");
        return *it;
    }

    void CheckGraph(rhi::Device& device, Fault fault)
    {
        const auto allocations = std::get<SceneTableAllocations>(PlanSceneTables(kScene, kLimits));
        std::array<std::unique_ptr<Table>, kSceneTables.size()> tables;
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        const auto add = [&](size_t i)
        {
            tables[i] = std::make_unique<Table>(device, allocations[i],
                                                DescribeSceneTable(kSceneTables[i]).recordStride);
            auto& table = *tables[i];
            const auto v = graph.ImportBuffer("Table", table.buffer.GetHandle(), table.desc,
                                              table.owner.GetSnapshot());
            rg::AddImportBinding(imports, {v.GetResourceIndex(), table.owner});
            return v;
        };
        const SceneTableVersions versions{add(0), add(1), add(2), add(3)};
        const SceneTableViews views{tables[0]->view, tables[1]->view, tables[2]->view,
                                    tables[3]->view};
        PreparedSceneView view({.extent = {64, 64}}, versions);
        Require(std::holds_alternative<std::monostate>(
                    view.Prepare(device, graph, imports, views, allocations, 1, 1, kStore, true)),
                "Could not prepare the frozen view");
        const auto init = graph.AddPass("Initialize geometry", rg::PassKind::Compute);
        const auto storage = graph.CreateBuffer(
            "Geometry", {kStore, rhi::MemoryUsage::GpuOnly,
                         rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ShaderReadWrite});
        const rhi::BufferRange range{0, kStore};
        const auto data =
            graph.Write(init, storage, {rg::Usage::StructuredUav, Stage::ComputeShader}, range,
                        rg::WriteCoverage::FullOverwrite);
        const GeometrySource geometry{data.version, range};
        ScenePasses passes;
        GeometryWork work{};
        work.programs.compact.emplace();
        work.plan = std::get<GeometryWorkPlan>(
            PlanGeometryWork(kScene, {.compact = true}, {.capacity = 8}, kLimits, kStore));
        work.plan.mesh = fault != Fault::MissingRead;
        Require(!work.plan.checkBytes && !work.plan.listCopyBytes, "Unexpected detailed work");
        const auto sources = work.AddComputePasses(graph, imports, passes, view, geometry);
        auto batch =
            AddMeshPasses(graph, passes, view, geometry, sources, work.plan, {12, true}, {});
        if (fault == Fault::ShortRecord)
        {
            batch.arguments.range.sizeBytes -= sizeof(uint32_t);
        }
        if (fault == Fault::StaleGroups)
        {
            const auto replace = graph.AddPass("Overwrite groups", rg::PassKind::Compute);
            static_cast<void>(graph.Write(replace, batch.groups.version,
                                          {rg::Usage::StructuredUav, Stage::ComputeShader},
                                          batch.groups.range, rg::WriteCoverage::FullOverwrite));
        }
        const auto color = graph.CreateTexture(
            "Scene color", {64, 64, rhi::TextureFormat::Rgba8Unorm,
                            rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled});
        const auto output = AddVisibilityPasses(graph, passes, view, &batch, {}, {}, color);
        graph.Export(output.color.version, {rg::Usage::Sampled, Stage::FragmentShader}, {});
        const auto compiled = graph.Compile({.attachmentLoadStore = true});
        if (fault != Fault::None)
        {
            const auto& rejected = std::get<rg::GraphDiagnostic>(compiled);
            Require(
                (fault != Fault::MissingRead ||
                 rejected.code == rg::DiagnosticCode::MissingUsage) &&
                    (fault != Fault::ShortRecord ||
                     rejected.code == rg::DiagnosticCode::InvalidRange) &&
                    (fault != Fault::StaleGroups || rejected.code == rg::DiagnosticCode::StaleRead),
                "Graph fault was rejected for an unrelated reason");
            return;
        }
        const auto& plan = std::get<rg::ExecutionPlan>(compiled);
        Require(std::holds_alternative<rg::SynchronizationPlan>(rg::PlanSynchronization(plan)),
                "No synchronization plan");
        const auto list = plan.GetPasses();
        const auto pass = [&](std::string_view name) -> const rg::PlannedPass&
        {
            const auto it = std::ranges::find(list, name, &rg::PlannedPass::name);
            Require(it != list.end(), "Missing Mesh pass");
            return *it;
        };
        const auto& expand = pass("Expand mesh groups");
        const auto& settle = pass("Finalize mesh draw");
        const auto& draw = pass("Mesh visibility");
        const auto& resolve = pass("Resolve visibility");
        Require(list.size() == 9 && passes.GetCallbacks().size() == 8 &&
                    batch.items.range.sizeBytes == 8 * 16 &&
                    batch.groups.range.sizeBytes == 12 * 16,
                "Observation or truncation changed the graph");
        const rg::AccessUse compute{rg::Usage::ShaderResource, Stage::ComputeShader};
        const rg::AccessUse uav{rg::Usage::StructuredUav, Stage::ComputeShader};
        const rg::AccessUse mesh{rg::Usage::ShaderResource, Stage::MeshShader};
        const rg::AccessUse fragment{rg::Usage::ShaderResource, Stage::FragmentShader};
        for (const auto& buffer : {batch.items, batch.bucket, batch.groups, batch.header})
        {
            const auto v = Find(draw, buffer, mesh).input;
            Require(Find(resolve, buffer, fragment).input == v,
                    "Resolve used another buffer version");
            if (buffer.version == batch.items.version || buffer.version == batch.bucket.version)
            {
                Require(Find(expand, buffer, compute).input == v, "Expansion read a stale prefix");
            }
            else
            {
                const auto& writer = buffer.version == batch.header.version ? settle : expand;
                Require(Find(writer, buffer, uav).output == v, "Draw missed the last shader write");
            }
        }
        const auto& indirect = Find(draw, batch.arguments, {rg::Usage::IndirectArgument});
        Require(batch.arguments.range == rhi::BufferRange{0, 12} &&
                    Find(settle, batch.arguments, uav).output == indirect.input &&
                    std::ranges::count_if(
                        draw.accesses, [&](const auto& access)
                        { return access.input.resource == indirect.input.resource; }) == 1,
                "Indirect record must be a distinct single-use token");
        Require(std::ranges::any_of(resolve.accesses,
                                    [&](const auto& access)
                                    {
                                        return access.input.resource ==
                                                   output.visibility.version.GetResourceIndex() &&
                                               access.use == rg::AccessUse{rg::Usage::Sampled,
                                                                           Stage::FragmentShader};
                                    }),
                "Resolve did not sample visibility");
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Expected the scene shader directory");
        rhi::test::TestDevice fixture(rhi::BindlessDesc{128, 8});
        render::test::SceneShaderFixture shaders(argv[1]);
        CheckUnsupported(fixture.GetDevice(), shaders);
        for (auto fault :
             {Fault::None, Fault::MissingRead, Fault::ShortRecord, Fault::StaleGroups, Fault::None})
        {
            CheckGraph(fixture.GetDevice(), fault);
        }
        Require(!fixture.GetSubmitAttempts() && !fixture.GetMapAttempts() &&
                    !fixture.GetWaitAttempts(),
                "Graph-only tests must not execute work");
        std::cout << "Mesh admission and graph resource versions passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
