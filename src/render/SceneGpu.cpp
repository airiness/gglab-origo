#include "SceneGpu.h"

#include <origo/core/Bytes.h>
#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <format>
#include <new>

namespace origo::render::detail
{
    namespace
    {
        namespace rg = rendergraph;
        constexpr auto kCompute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse kSrv{rg::Usage::ShaderResource, kCompute};
        constexpr rg::AccessUse kUav{rg::Usage::StructuredUav, kCompute};
        constexpr auto kFull = rg::WriteCoverage::FullOverwrite;
        constexpr uint64_t kSceneGraphicsQueue = 1;
        constexpr auto kClear = "Clear scene table";
        constexpr auto kScatter = "Scatter scene table";

        bool ExecutionUnknown(const rhi::RhiError& error)
        {
            return error.kind == rhi::RhiErrorKind::ExecutionUnknown ||
                   error.kind == rhi::RhiErrorKind::DeviceLost;
        }

        SceneGpuPublishResult RecordAndSubmit(SceneGpu::Work& work, bool includeGraphDiagnostics)
        {
            return std::visit(
                [&work, includeGraphDiagnostics](auto&& recorded) -> SceneGpuPublishResult
                {
                    if constexpr (std::is_same_v<std::decay_t<decltype(recorded)>, std::monostate>)
                    {
                        return std::visit([](auto&& submitted) -> SceneGpuPublishResult
                                          { return std::move(submitted); },
                                          work.Submit(includeGraphDiagnostics));
                    }
                    else
                    {
                        return std::move(recorded);
                    }
                },
                work.Record());
        }
    }

    SceneGpu::Table::Table(rhi::BufferDesc description, rhi::OwnedBuffer owned,
                           rg::ImportedStructuredView view)
        : desc(std::move(description)), buffer(std::move(owned)), imported(buffer.GetHandle()),
          srv(std::move(view))
    {
    }

    SceneGpu::SceneGpu(RenderScene::Impl& scene, rhi::Device& device, SceneGpuPrograms programs,
                       std::unique_ptr<SceneFrameStorage> frames, Tables tables)
        : m_Scene(scene), m_Device(device), m_Programs(std::move(programs)),
          m_Frames(std::move(frames)), m_Tables(std::move(tables)),
          m_Transients(std::make_unique<rg::TransientPool>(device))
    {
        m_Scene.gpuAttached = true;
    }

    SceneGpu::~SceneGpu()
    {
        [[maybe_unused]] const auto error = Close();
        ORIGO_DEV_ASSERT(!error);
        m_Scene.gpuAttached = false;
    }

    SceneGpuResult<std::unique_ptr<SceneGpu>>
    SceneGpu::Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
                     uint64_t geometryStorageBytes)
    {
        return Create(scene, device, artifacts,
                      rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ShaderReadWrite,
                      geometryStorageBytes);
    }

    SceneGpuResult<std::unique_ptr<SceneGpu>>
    SceneGpu::Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
                     rhi::BufferUsage tableUsage, uint64_t geometryStorageBytes)
    {
        constexpr auto operation = "create GPU scene";
        if (!scene.m_Impl || scene.m_Impl->sceneSubmissionSequence ||
            scene.m_Impl->IsPublicationUnknown())
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "scene"};
        }
        auto& state = *scene.m_Impl;
        if (state.gpuAttached)
        {
            return SceneError{SceneErrorKind::InUse, operation, "gpuScene"};
        }
        std::optional<GeometryStorageLayout> layout;
        if (!artifacts.geometry.empty() || !artifacts.composite.empty() ||
            !artifacts.clearGeometry.empty())
        {
            if (artifacts.geometry.empty() || artifacts.composite.empty() ||
                artifacts.clearGeometry.empty())
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, "rasterShaders"};
            }
            const auto info = device.GetBindlessInfo();
            if (!info)
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, "bindless"};
            }
            layout = PlanGeometryStorage(state.desc.geometryCapacity, geometryStorageBytes,
                                         info->maxStorageRangeBytes, device.GetMaxBufferSize());
            if (!layout)
            {
                const auto field =
                    geometryStorageBytes > device.GetMaxBufferSize()    ? "maxBufferSize"
                    : geometryStorageBytes > info->maxStorageRangeBytes ? "maxStorageRangeBytes"
                                                                        : "geometryStorageBytes";
                return SceneError{SceneErrorKind::InvalidCapacity, operation, field};
            }
        }
        auto storage = SceneFrameStorage::Create(device, state.desc, 2);
        if (const auto* error = std::get_if<SceneStorageError>(&storage))
        {
            return *error;
        }
        if (const auto* error = std::get_if<SceneError>(&storage))
        {
            return *error;
        }
        if (auto* error = std::get_if<rhi::RhiError>(&storage))
        {
            return std::move(*error);
        }
        auto& frames = std::get<std::unique_ptr<SceneFrameStorage>>(storage);
        auto programs = SceneGpuPrograms::Create(device, artifacts);
        if (auto* error = std::get_if<rhi::RhiError>(&programs))
        {
            return std::move(*error);
        }

        Tables tables;
        for (size_t i = 0; i < tables.size(); ++i)
        {
            const auto& table = DescribeSceneTable(kSceneTables[i]);
            rhi::BufferDesc desc{frames->GetTables()[i].sizeBytes, rhi::MemoryUsage::GpuOnly,
                                 tableUsage, std::string(table.name)};
            auto buffer = device.CreateBuffer(desc);
            if (auto* error = std::get_if<rhi::RhiError>(&buffer))
            {
                return std::move(*error);
            }
            auto& owned = std::get<rhi::OwnedBuffer>(buffer);
            auto view = rg::ImportedStructuredView::Create(device, owned.GetHandle(),
                                                           {0, desc.sizeBytes}, table.recordStride);
            if (auto* error = std::get_if<rhi::RhiError>(&view))
            {
                return std::move(*error);
            }
            tables[i] =
                std::make_unique<Table>(std::move(desc), std::move(owned),
                                        std::get<rg::ImportedStructuredView>(std::move(view)));
        }
        std::unique_ptr<SceneRaster> raster;
        if (layout)
        {
            auto loaded = SceneRaster::Create(device, artifacts);
            if (auto* error = std::get_if<rhi::RhiError>(&loaded))
            {
                return std::move(*error);
            }
            raster = std::get<std::unique_ptr<SceneRaster>>(std::move(loaded));
        }
        auto gpu = std::unique_ptr<SceneGpu>(
            new SceneGpu(state, device, std::get<SceneGpuPrograms>(std::move(programs)),
                         std::move(frames), std::move(tables)));
        if (layout)
        {
            gpu->m_Geometry =
                std::make_unique<SceneGeometry>(device, state.id, kSceneGraphicsQueue, *layout,
                                                gpu->m_Programs.clearGeometry.GetHandle());
        }
        gpu->m_Raster = std::move(raster);
        return gpu;
    }

    SceneGpu::TableVersions SceneGpu::ImportTables(rg::Graph& graph,
                                                   std::vector<rg::ImportBinding>& imports)
    {
        const auto import = [&](Table& table)
        {
            const auto version = graph.ImportBuffer(table.desc.debugName, table.buffer.GetHandle(),
                                                    table.desc, table.imported.GetSnapshot());
            rg::AddImportBinding(imports, {version.GetResourceIndex(), table.imported});
            return version;
        };
        return {import(*m_Tables[0]), import(*m_Tables[1]), import(*m_Tables[2]),
                import(*m_Tables[3])};
    }

    struct SceneGpu::FrameGraph
    {
        std::optional<SceneGeometry::Transaction> geometry;
        std::optional<SceneRaster::Frame> raster;
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
        std::vector<rg::CaptureRequest> captures;
        SceneProbe probe;
        SceneUpdateCounts uploads{};
    };

    void SceneGpu::AddClears(FrameGraph& frameGraph, TableVersions& versions, bool capture)
    {
        auto& graph = frameGraph.graph;
        for (size_t i = 0; i < versions.size(); ++i)
        {
            const auto& table = DescribeSceneTable(kSceneTables[i]);
            const auto& alloc = m_Frames->GetTables()[i];
            const auto pass =
                graph.AddPass(std::format("{} ({})", kClear, table.name), rg::PassKind::Compute);
            const auto output =
                graph.Write(pass, versions[i], kUav, m_Tables[i]->srv.GetRange(), kFull);
            if (capture)
            {
                frameGraph.captures.push_back(
                    {output.token, rg::PassBoundary::After, m_Tables[i]->srv.GetRange()});
            }
            versions[i] = output.version;
            const rg::ViewBinding write{output.token, rhi::DescriptorKind::StructuredBufferUav,
                                        offsetof(SceneAbi::ClearIndices, table),
                                        m_Tables[i]->srv.GetRange(), table.recordStride};
            frameGraph.callbacks.push_back(
                {pass,
                 rg::ComputeCallback{
                     [pipeline = m_Programs.clear[i].GetHandle(), write, capacity = alloc.capacity,
                      groups = alloc.clear.groupsX](rg::ComputeContext& context)
                     {
                         const SceneAbi::ClearIndices push{.capacity = capacity};
                         static_cast<void>(context.Dispatch(
                             pipeline, {groups, 1, 1},
                             {.push = core::Bytes(push), .views = std::span{&write, 1}}, kClear));
                     }}});
        }
    }

    SceneUpdateCounts SceneGpu::AddScatter(FrameGraph& frameGraph, TableVersions& versions,
                                           const PreparedSceneFrame& frame)
    {
        auto& graph = frameGraph.graph;
        SceneUpdateCounts uploads{};
        if (frame.updates)
        {
            const auto& buffer = *frame.updates;
            const auto input = graph.ImportBuffer(
                "Scene scatter input", buffer.handle,
                {buffer.sizeBytes, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ShaderRead},
                buffer.imported.get().GetSnapshot());
            rg::AddImportBinding(frameGraph.imports, {input.GetResourceIndex(), buffer.imported});
            for (const auto& batch : frame.scatter.batches)
            {
                const auto i = static_cast<size_t>(batch.table);
                const auto& table = DescribeSceneTable(batch.table);
                const auto pass = graph.AddPass(std::format("{} ({})", kScatter, table.name),
                                                rg::PassKind::Compute);
                const rhi::BufferRange batchBytes{batch.offsetBytes, batch.sizeBytes};
                const auto updates = graph.Read(pass, input, kSrv, batchBytes);
                const auto output =
                    graph.ReadWrite(pass, versions[i], kUav, m_Tables[i]->srv.GetRange());
                versions[i] = output.version;
                const std::array bindings{
                    rg::ViewBinding{updates, rhi::DescriptorKind::StructuredBufferSrv,
                                    offsetof(SceneAbi::ScatterIndices, input), batchBytes,
                                    table.updateStride},
                    rg::ViewBinding{output.token, rhi::DescriptorKind::StructuredBufferUav,
                                    offsetof(SceneAbi::ScatterIndices, table),
                                    m_Tables[i]->srv.GetRange(), table.recordStride}};
                uploads[i] += batch.count;
                frameGraph.callbacks.push_back(
                    {pass, rg::ComputeCallback{
                               [pipeline = m_Programs.scatter[i].GetHandle(), bindings,
                                count = batch.count,
                                groups = batch.dispatch.groupsX](rg::ComputeContext& context)
                               {
                                   const SceneAbi::ScatterIndices push{.count = count};
                                   static_cast<void>(context.Dispatch(
                                       pipeline, {groups, 1, 1},
                                       {.push = core::Bytes(push), .views = bindings}, kScatter));
                               }}});
            }
        }
        return uploads;
    }

    SceneGpu::Work::Work(SceneGpu& gpu, std::span<const SceneProbeQuery> queries,
                         rg::CapturePool* capture)
        : m_Gpu(gpu), m_Queries(queries.begin(), queries.end()), m_Capture(capture)
    {
        ++m_Gpu.m_Outstanding;
    }

    SceneGpu::Work::~Work()
    {
        ORIGO_DEV_ASSERT(!m_Batch);
        if (m_Phase == Phase::Unrecorded && !m_Batch)
        {
            static_cast<void>(Cancel());
        }
    }

    bool SceneGpu::Work::SelectsCurrentPublication() const
    {
        const auto& scene = m_Gpu.m_Scene;
        return scene.published && scene.published->revision == m_Revision &&
               scene.sceneSubmissionSequence == m_Sequence;
    }

    SceneGpuStatus SceneGpu::CollectCompleted()
    {
        while (!m_Points.empty())
        {
            const auto point = *m_Points.front();
            auto completion = m_Device.GetGraphicsQueue().Query(point);
            if (auto* error = std::get_if<rhi::RhiError>(&completion))
            {
                if (ExecutionUnknown(*error))
                {
                    m_Scene.QuarantinePublication();
                }
                return std::move(*error);
            }
            if (std::get<rhi::CompletionStatus>(completion) != rhi::CompletionStatus::Completed)
            {
                break;
            }
            m_Completed = point.GetValue();
            m_Points.pop_front();
        }
        if (m_Raster)
        {
            const auto point = m_Raster->GetLastColorUse();
            if (point && point->GetValue() > m_Completed)
            {
                auto completion = m_Device.GetGraphicsQueue().Query(*point);
                if (auto* error = std::get_if<rhi::RhiError>(&completion))
                {
                    if (ExecutionUnknown(*error))
                    {
                        m_Scene.QuarantinePublication();
                    }
                    return std::move(*error);
                }
                if (std::get<rhi::CompletionStatus>(completion) == rhi::CompletionStatus::Completed)
                {
                    m_Completed = point->GetValue();
                    while (!m_Points.empty() && m_Points.front()->GetValue() <= m_Completed)
                    {
                        m_Points.pop_front();
                    }
                }
            }
            m_Geometry->Collect({kSceneGraphicsQueue, m_Completed});
        }
        if (auto error = m_Scene.CollectCompleted(
                [this](SceneCompletionPoint point)
                {
                    return point.queue == kSceneGraphicsQueue && point.value <= m_Completed
                               ? SceneCompletionStatus::Completed
                               : SceneCompletionStatus::Pending;
                }))
        {
            return *error;
        }
        return std::monostate{};
    }

    std::optional<rhi::SyncPoint> SceneGpu::GetPendingCompletion() const
    {
        // All scene work currently uses graphics. The latest point covers the earlier uses.
        const auto scene = m_Points.empty() ? std::nullopt : m_Points.back();
        const auto color = m_Raster ? m_Raster->GetLastColorUse() : std::nullopt;
        return color && color->GetValue() > m_Completed &&
                       (!scene || color->GetValue() > scene->GetValue())
                   ? color
                   : scene;
    }

    std::optional<SceneError> SceneGpu::Close()
    {
        if (m_Outstanding || (m_Raster && m_Raster->HasColorLease()))
        {
            return SceneError{SceneErrorKind::InUse, "close GPU scene", "sceneWork"};
        }
        if (!m_Closed)
        {
            m_Closed = true;
            m_Scene.ClosePublication();
            m_Transients.reset();
            m_Frames.reset();
            m_Geometry.reset();
            m_Raster.reset();
            m_Tables = {};
            m_Programs = {};
        }
        return {};
    }

    SceneGpuResult<std::unique_ptr<SceneGpu::Work>>
    SceneGpu::PrepareSceneSubmission(std::span<const SceneProbeQuery> queries)
    {
        return PrepareSceneSubmission(queries, nullptr);
    }

    SceneGpuResult<std::unique_ptr<SceneGpu::Work>>
    SceneGpu::PrepareSceneSubmission(std::span<const SceneProbeQuery> queries,
                                     rg::CapturePool* capture)
    {
        if (m_Closed)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare scene submission", "closed"};
        }
        auto work = std::unique_ptr<Work>(new Work(*this, queries, capture));
        auto frozen = m_Scene.Freeze();
        if (const auto* error = std::get_if<SceneError>(&frozen))
        {
            return *error;
        }
        work->m_Candidate.emplace(std::get<RenderScene::Impl::SceneCandidate>(std::move(frozen)));
        work->m_Revision = work->m_Candidate->Get().revision;
        work->m_Sequence = m_Scene.sceneSubmissionSequence + 1;
        return work;
    }

    SceneGpuResult<std::unique_ptr<SceneGpu::Work>>
    SceneGpu::PrepareRead(std::span<const SceneProbeQuery> queries)
    {
        if (m_Scene.IsPublicationUnknown())
        {
            return SceneError{SceneErrorKind::ExecutionUnknown, "prepare scene read",
                              "publication"};
        }
        if (m_Closed || !m_Scene.published)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare scene read", "published"};
        }
        auto work = std::unique_ptr<Work>(new Work(*this, queries, nullptr));
        work->m_Revision = m_Scene.published->revision;
        work->m_Sequence = m_Scene.sceneSubmissionSequence;
        return std::visit(
            [&](auto&& result) -> SceneGpuResult<std::unique_ptr<Work>>
            {
                if constexpr (std::is_same_v<std::decay_t<decltype(result)>, std::monostate>)
                {
                    return std::move(work);
                }
                else
                {
                    return std::move(result);
                }
            },
            work->Build());
    }

    SceneGpuStatus SceneGpu::Work::Build()
    try
    {
        if (m_Phase != Phase::Unrecorded)
        {
            return SceneError{SceneErrorKind::InUse, "build scene work", "batch"};
        }
        if (!m_Candidate && !SelectsCurrentPublication())
        {
            return SceneError{SceneErrorKind::StaleId, "build scene read", "published"};
        }
        if (m_Plan)
        {
            return std::monostate{};
        }
        const auto handleFailure = [this](SceneGpuStatus failure)
        {
            const auto* error = std::get_if<rhi::RhiError>(&failure);
            if (m_Gpu.m_Scene.IsPublicationUnknown() || (error && ExecutionUnknown(*error)))
            {
                SettleWithoutPoint(SceneSubmitStatus::ExecutionUnknown);
            }
            return failure;
        };
        auto completion = m_Gpu.CollectCompleted();
        if (!std::holds_alternative<std::monostate>(completion))
        {
            return handleFailure(std::move(completion));
        }
        const SceneTableViews views{m_Gpu.m_Tables[0]->srv, m_Gpu.m_Tables[1]->srv,
                                    m_Gpu.m_Tables[2]->srv, m_Gpu.m_Tables[3]->srv};
        if (!m_Frame)
        {
            const FrozenSceneUpdate readOnly{.revision = m_Revision};
            auto prepared = m_Gpu.m_Frames->Prepare(m_Candidate ? m_Candidate->Get() : readOnly,
                                                    views, m_Sequence);
            auto status = std::visit(
                [this](auto&& result) -> SceneGpuStatus
                {
                    if constexpr (std::is_same_v<std::decay_t<decltype(result)>,
                                                 PreparedSceneFrame>)
                    {
                        m_Frame.emplace(std::move(result));
                        return std::monostate{};
                    }
                    else
                    {
                        return std::move(result);
                    }
                },
                std::move(prepared));
            if (!std::holds_alternative<std::monostate>(status))
            {
                return handleFailure(std::move(status));
            }
        }

        auto working = std::make_unique<FrameGraph>();
        auto& graph = working->graph;
        auto versions = m_Gpu.ImportTables(graph, working->imports);
        if (m_Candidate)
        {
            if (!m_Gpu.m_Initialized)
            {
                // A geometry inspection requests one result, not the four initial clear images.
                m_Gpu.AddClears(*working, versions, m_Capture && !m_GeometryProbe);
            }
            working->uploads = m_Gpu.AddScatter(*working, versions, *m_Frame);
        }
        if (auto error = working->probe.AddPasses(
                graph, working->imports, working->callbacks, m_Gpu.m_Device,
                m_Gpu.m_Programs.probe.GetHandle(), m_Frame->root, versions, views, m_Queries))
        {
            return handleFailure(std::move(*error));
        }
        std::vector<RasterInstance> instances;
        const auto& scene = m_Gpu.m_Scene;
        if (m_View)
        {
            // SubmitView freezes and builds in one host call. Section enumeration therefore
            // observes the same accepted revision as the pending table writes.
            for (uint32_t slot = 0; slot < scene.instances.size(); ++slot)
            {
                const auto& instance = scene.instances[slot].value;
                if (!instance || !instance->rasterEnabled)
                {
                    continue;
                }
                const auto& geometry = *scene.geometries[instance->geometry.GetSlot()].value;
                if (!geometry.data)
                {
                    return SceneError{SceneErrorKind::InvalidGeometry, "prepare view",
                                      "geometryData", instance->geometry};
                }
                instances.push_back({scene.GetInstanceId(slot), instance->geometry,
                                     instance->objectToWorld, geometry.sections,
                                     geometry.GetRecord(instance->geometry.GetGeneration())});
            }
        }
        if (m_Candidate && m_Gpu.m_Geometry)
        {
            std::vector<GeometryId> deletions;
            for (const auto& update : m_Candidate->Get().geometries)
            {
                if (!update.record.generation)
                {
                    deletions.push_back(scene.GetGeometryId(update.slot));
                }
            }
            // Count the reserved null slot, permanent table SRVs, clear UAVs, scatter
            // input/output pairs and the optional metadata probe outputs.
            const uint64_t descriptors = 1 + views.size() +
                                         (m_Gpu.m_Initialized ? 0 : views.size()) +
                                         2 * m_Frame->scatter.batches.size() + m_Queries.size() +
                                         m_GeometryProbe.has_value();
            auto status = m_Gpu.m_Geometry->Prepare(working->geometry.emplace(*m_Gpu.m_Geometry),
                                                    graph, working->imports, working->callbacks,
                                                    instances, deletions, descriptors);
            if (const auto* error = std::get_if<SceneError>(&status))
            {
                return *error;
            }
            if (const auto* failure = std::get_if<ResidencyError>(&status))
            {
                SceneResidencyError error{failure->reason, failure->failed, failure->before};
                if (failure->waitFor)
                {
                    const auto point = std::ranges::find_if(
                        m_Gpu.m_Points, [&](const auto& value)
                        { return value->GetValue() == failure->waitFor->value; });
                    if (point == m_Gpu.m_Points.end())
                    {
                        return SceneError{SceneErrorKind::InvalidScene, "prepare geometry",
                                          "lastReader"};
                    }
                    error.waitFor = *point;
                }
                return error;
            }
            if (auto* error = std::get_if<rhi::RhiError>(&status))
            {
                return handleFailure(std::move(*error));
            }
        }
        if (m_View)
        {
            auto& raster = working->raster.emplace();
            raster.stats = working->geometry->GetStats();
            auto status = m_Gpu.m_Raster->AddPass(
                raster, graph, working->imports, working->callbacks, *m_View, instances,
                working->geometry->GetSource(), views, versions, m_Gpu.m_Frames->GetTables(),
                m_Revision, m_Sequence);
            if (const auto* error = std::get_if<SceneError>(&status))
            {
                return *error;
            }
            if (auto* error = std::get_if<rhi::RhiError>(&status))
            {
                return handleFailure(std::move(*error));
            }
            if (m_GeometryProbe && raster.root)
            {
                m_GeometryProbe->AddPass(graph, working->callbacks, working->captures, *raster.root,
                                         *raster.viewConstants, versions, views,
                                         *working->geometry->GetSource());
            }
        }
        const rg::AccessUse tableExport{rg::Usage::ShaderResource,
                                        m_Gpu.m_Raster ? kCompute | rhi::PipelineStage::VertexShader
                                                       : kCompute};
        for (size_t i = 0; i < versions.size(); ++i)
        {
            graph.Export(versions[i], tableExport, views[i].GetRange());
        }
        auto compiled = graph.Compile({.attachmentLoadStore = m_View.has_value()});
        if (const auto* error = std::get_if<rg::GraphDiagnostic>(&compiled))
        {
            return *error;
        }
        m_Plan.emplace(std::get<rg::ExecutionPlan>(std::move(compiled)));
        m_Graph = std::move(working);
        return std::monostate{};
    }
    catch (const std::bad_alloc&)
    {
        return SceneError{SceneErrorKind::OutOfMemory, "build scene work", {}};
    }

    SceneGpuStatus SceneGpu::Work::Record()
    {
        if (m_Phase != Phase::Unrecorded || m_Gpu.m_Active)
        {
            return SceneError{SceneErrorKind::InUse, "record scene work", "batch"};
        }
        auto built = Build();
        if (!std::holds_alternative<std::monostate>(built))
        {
            return built;
        }
        if (m_Gpu.m_Scene.IsPublicationUnknown())
        {
            return SceneError{SceneErrorKind::ExecutionUnknown, "record scene work", "publication"};
        }

        std::optional<SceneError> rejectedBorrow;
        rg::RecordPreamble borrow;
        if (!m_Candidate)
        {
            borrow = [this, &rejectedBorrow]() -> std::optional<rhi::RhiError>
            {
                auto borrowed = m_Gpu.m_Scene.BorrowPublished();
                if (const auto* error = std::get_if<SceneError>(&borrowed))
                {
                    rejectedBorrow = *error;
                    return rhi::RhiError{"record scene read",
                                         "could not borrow the publication",
                                         {},
                                         rhi::RhiErrorKind::InvalidUsage};
                }
                m_Read = std::get<SceneReadToken>(borrowed);
                return {};
            };
        }
        using Recorded = std::variant<rg::ExecutionBatch, rhi::RhiError, rg::CaptureDiagnostic>;
        auto recorded =
            m_Capture
                ? rg::RecordOffscreen(*m_Plan, m_Gpu.m_Device, m_Graph->imports, m_Graph->callbacks,
                                      m_Gpu.m_Transients.get(), *m_Capture, m_Graph->captures)
                : std::visit([](auto&& value) -> Recorded { return std::move(value); },
                             rg::RecordOffscreen(*m_Plan, m_Gpu.m_Device, m_Graph->imports,
                                                 m_Graph->callbacks, m_Gpu.m_Transients.get(),
                                                 borrow));
        if (auto* batch = std::get_if<rg::ExecutionBatch>(&recorded))
        {
            m_Batch.emplace(std::move(*batch));
            m_Gpu.m_Active = this;
            if (const auto& error = m_Batch->GetRecordingError())
            {
                SettleWithoutPoint(SceneSubmitStatus::CancelOnly);
                if (rejectedBorrow)
                {
                    return *rejectedBorrow;
                }
                return *error;
            }
            m_Phase = Phase::Recorded;
            return std::monostate{};
        }

        auto* error = std::get_if<rhi::RhiError>(&recorded);
        if (error && ExecutionUnknown(*error))
        {
            SettleWithoutPoint(SceneSubmitStatus::ExecutionUnknown);
        }
        else if (m_Candidate)
        {
            // Keep the candidate and its frame data. The next Build uses current imports.
            m_Plan.reset();
            m_Graph.reset();
        }
        if (error)
        {
            return std::move(*error);
        }
        return std::get<rg::CaptureDiagnostic>(recorded);
    }

    const rg::SynchronizationPlan* SceneGpu::Work::GetSynchronization() const
    {
        return m_Batch ? &m_Batch->GetSynchronization() : nullptr;
    }

    void SceneGpu::Work::SettleWithoutPoint(SceneSubmitStatus status)
    {
        ORIGO_DEV_ASSERT(m_Phase != Phase::Settled && status != SceneSubmitStatus::Submitted);
        if (m_Frame)
        {
            [[maybe_unused]] const auto settled = m_Gpu.m_Frames->Settle(m_Frame->token, status);
            ORIGO_DEV_ASSERT(settled);
        }

        auto& scene = m_Gpu.m_Scene;
        if (m_Candidate)
        {
            [[maybe_unused]] const auto error = scene.Settle(*m_Candidate, {status});
            ORIGO_DEV_ASSERT(!error || status == SceneSubmitStatus::ExecutionUnknown);
        }
        else if (m_Read)
        {
            [[maybe_unused]] const auto error = scene.SettleRead(*m_Read, {status});
            ORIGO_DEV_ASSERT(!error || status == SceneSubmitStatus::ExecutionUnknown);
        }
        else if (status == SceneSubmitStatus::ExecutionUnknown)
        {
            scene.QuarantinePublication();
        }

        switch (status)
        {
        case SceneSubmitStatus::NotEnqueued:
            // The same recorded list, frame and scene use remain eligible for submission.
            break;
        case SceneSubmitStatus::CancelOnly:
        case SceneSubmitStatus::CancelPending:
            m_Phase = Phase::CancelOnly;
            break;
        case SceneSubmitStatus::Cancelled:
        case SceneSubmitStatus::ExecutionUnknown:
            ReleaseSettled();
            break;
        case SceneSubmitStatus::Submitted:
            break;
        }
    }

    void SceneGpu::Work::ReleaseSettled() noexcept
    {
        ORIGO_DEV_ASSERT(m_Phase != Phase::Settled && (!m_Batch || !m_Batch->HasPendingList()));
        if (m_Gpu.m_Active == this)
        {
            m_Gpu.m_Active = nullptr;
        }
        m_Batch.reset();
        m_Plan.reset();
        m_Graph.reset();
        m_Frame.reset();
        m_Candidate.reset();
        m_Read.reset();
        m_Phase = Phase::Settled;
        --m_Gpu.m_Outstanding;
    }

    SceneGpuSubmission SceneGpu::Work::Submit(bool includeGraphDiagnostics)
    {
        if (m_Phase != Phase::Recorded || m_Gpu.m_Active != this ||
            !m_Gpu.m_Frames->CanSubmit(m_Frame->token))
        {
            return SceneError{SceneErrorKind::InvalidScene, "submit scene work", "batch"};
        }
        auto& scene = m_Gpu.m_Scene;
        auto admitted = m_Candidate ? scene.Admit(*m_Candidate) : scene.Admit(*m_Read);
        if (const auto* error = std::get_if<SceneError>(&admitted))
        {
            return *error;
        }
        std::unique_ptr<SceneSubmissionData> data;
        try
        {
            data = std::make_unique<SceneSubmissionData>();
        }
        catch (const std::bad_alloc&)
        {
            return SceneError{SceneErrorKind::OutOfMemory, "prepare scene submission", {}};
        }
        const auto& commands = m_Batch->GetRunRecord().commands;
        const auto clears = std::ranges::count(commands, kClear, &rg::RecordedCommand::name);
        const auto scatters = std::ranges::count(commands, kScatter, &rg::RecordedCommand::name);
        std::shared_ptr<SceneGraphDiagnostics> snapshot;
        SceneGraphDiagnosticsResult diagnostics;
        if (includeGraphDiagnostics)
        {
            try
            {
                snapshot = std::make_shared<SceneGraphDiagnostics>(
                    SceneGraphDiagnostics{rg::SnapshotGraph(*m_Plan, m_Batch->GetSynchronization()),
                                          m_Batch->GetRunRecord()});
            }
            catch (const std::bad_alloc&)
            {
                diagnostics = SceneError{SceneErrorKind::OutOfMemory, "capture scene graph", {}};
            }
        }
        auto submitted = m_Batch->Submit(data->probes.records, data->captures);
        if (auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submitted))
        {
            SettleWithoutPoint(SceneSubmitStatus::NotEnqueued);
            return std::move(*rejected);
        }
        if (auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            SettleWithoutPoint(m_Batch->HasPendingList() ? SceneSubmitStatus::CancelOnly
                                                         : SceneSubmitStatus::ExecutionUnknown);
            return std::move(*error);
        }

        const auto point = std::get<rhi::SyncPoint>(submitted);
        if (snapshot)
        {
            snapshot->run.point = m_Batch->GetRunRecord().point;
            diagnostics = std::shared_ptr<const SceneGraphDiagnostics>(std::move(snapshot));
        }
        if (m_Graph->geometry)
        {
            m_Graph->geometry->Commit({kSceneGraphicsQueue, point.GetValue()});
        }
        m_Gpu.m_Frames->CommitSubmitted(m_Frame->token, point);
        scene.CommitSubmitted(std::get<RenderScene::Impl::SubmitPermit>(std::move(admitted)),
                              {kSceneGraphicsQueue, point.GetValue()});
        if (m_Candidate)
        {
            m_Gpu.m_Initialized = true;
        }
        m_Point.front() = point;
        m_Gpu.m_Points.splice(m_Gpu.m_Points.end(), m_Point);
        m_Graph->probe.TransferBuffers(data->probes.buffers);
        for (size_t table = 0; table < data->uploadSlots.size(); ++table)
        {
            data->uploadSlots[table].swap(m_Frame->uploadSlots[table]);
        }
        data->scatterBatches.swap(m_Frame->scatter.batches);
        SceneSubmission output{point,
                               m_Revision,
                               m_Sequence,
                               m_Graph->uploads,
                               m_Frame->scatter.uploadBytes,
                               static_cast<size_t>(clears),
                               static_cast<size_t>(scatters),
                               std::move(data),
                               std::move(diagnostics)};
        if (m_Graph->raster)
        {
            output.color = std::move(m_Graph->raster->color);
            output.raster = m_Graph->raster->stats;
        }
        ReleaseSettled();
        return output;
    }

    std::optional<rhi::RhiError> SceneGpu::Work::Cancel()
    {
        if (m_Phase == Phase::Settled)
        {
            return {};
        }
        if (m_Batch)
        {
            if (auto error = CancelBatch())
            {
                SettleWithoutPoint(m_Batch->HasPendingList() ? SceneSubmitStatus::CancelPending
                                                             : SceneSubmitStatus::ExecutionUnknown);
                return error;
            }
        }
        SettleWithoutPoint(m_Gpu.m_Scene.IsPublicationUnknown()
                               ? SceneSubmitStatus::ExecutionUnknown
                               : SceneSubmitStatus::Cancelled);
        return {};
    }

    SceneGpuPublishResult SceneGpu::Publish(std::span<const SceneProbeQuery> queries,
                                            bool includeGraphDiagnostics, const SceneViewDesc* view)
    {
        return Publish(queries, nullptr, includeGraphDiagnostics, view);
    }

    SceneGpuPublishResult SceneGpu::Publish(std::span<const SceneProbeQuery> queries,
                                            rg::CapturePool* clearCapture,
                                            bool includeGraphDiagnostics, const SceneViewDesc* view)
    {
        if (auto error = AdvancePublishCancellation())
        {
            return std::move(*error);
        }
        if (view && !m_Raster)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare view", "rasterShaders"};
        }
        return std::visit(
            [&](auto&& prepared) -> SceneGpuPublishResult
            {
                if constexpr (std::is_same_v<std::decay_t<decltype(prepared)>,
                                             std::unique_ptr<Work>>)
                {
                    if (view)
                    {
                        prepared->m_View = *view;
                    }
                    auto result = RecordAndSubmit(*prepared, includeGraphDiagnostics);
                    if (std::holds_alternative<SceneSubmission>(result))
                    {
                        return result;
                    }
                    if (auto error = CancelPublishWork(std::move(prepared)))
                    {
                        return std::move(*error);
                    }
                    return result;
                }
                else
                {
                    return std::move(prepared);
                }
            },
            PrepareSceneSubmission(queries, clearCapture));
    }

    bool SceneGpu::HasPendingPublishCancellation() const
    {
        return m_PendingPublishCancellation != nullptr;
    }

    std::optional<rhi::RhiError> SceneGpu::AdvancePublishCancellation()
    {
        if (m_PendingPublishCancellation)
        {
            return CancelPublishWork(std::move(m_PendingPublishCancellation));
        }
        return {};
    }

    std::optional<rhi::RhiError> SceneGpu::CancelPublishWork(std::unique_ptr<Work> work)
    {
        auto error = work->Cancel();
        if (work->m_Phase != Work::Phase::Settled)
        {
            m_PendingPublishCancellation = std::move(work);
        }
        return error;
    }
}
