#include "SceneGpu.h"

#include "SceneDeviceError.h"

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
        constexpr uint64_t kResidentDescriptors =
            rhi::BindlessInfo::kReservedResourceSlots + kSceneTables.size();
        constexpr auto kClear = "Clear scene table";
        constexpr auto kScatter = "Scatter scene table";

        std::optional<SceneResidencyFailure> DescribeFailure(ResidencyFailure reason)
        {
            switch (reason)
            {
            case ResidencyFailure::BlockTooLarge:
                return SceneResidencyFailure::BlockTooLarge;
            case ResidencyFailure::Retry:
                return SceneResidencyFailure::Retry;
            case ResidencyFailure::PublishRequired:
                return SceneResidencyFailure::PublishRequired;
            case ResidencyFailure::InsufficientCapacity:
                return SceneResidencyFailure::InsufficientCapacity;
            case ResidencyFailure::Fragmented:
                return SceneResidencyFailure::Fragmented;
            case ResidencyFailure::InvalidRequest:
            case ResidencyFailure::Busy:
                return {};
            }
            return {};
        }

        SceneGpuPublishResult RecordAndSubmit(SceneGpu::Work& work, bool includeGraphDiagnostics,
                                              WorkObservation* observation,
                                              [[maybe_unused]] SceneExecution* execution)
        {
            return std::visit(
                [&work, includeGraphDiagnostics,
                 execution](auto&& recorded) -> SceneGpuPublishResult
                {
                    if constexpr (std::is_same_v<std::decay_t<decltype(recorded)>, std::monostate>)
                    {
                        return std::visit([](auto&& submitted) -> SceneGpuPublishResult
                                          { return std::move(submitted); },
                                          work.Submit(includeGraphDiagnostics, execution));
                    }
                    else
                    {
                        return std::move(recorded);
                    }
                },
                work.Record(observation, execution, includeGraphDiagnostics));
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

    std::optional<CompactGeometryWork> SceneGpu::GetCompactWork() const
    {
        if (!m_Programs.work)
        {
            return {};
        }
        const auto& programs = *m_Programs.work;
        return CompactGeometryWork{{programs.clear.GetHandle()},
                                   {programs.append.GetHandle()},
                                   programs.finalize.GetHandle()};
    }

    GeometryWorkPrograms SceneGpu::GetWorkPrograms(GeometryWorkInspection inspection) const
    {
        const bool detailed = inspection == GeometryWorkInspection::Detailed;
        GeometryWorkPrograms work{
            .stages = {.fixed = detailed, .compact = true, .consume = detailed},
            .compact = GetCompactWork()};
        if (detailed && m_Programs.work && m_Programs.work->detailed)
        {
            const auto& programs = *m_Programs.work->detailed;
            work.fixed.emplace(programs.clearFixed.GetHandle(), programs.buildFixed.GetHandle());
            work.consumer.emplace(WorkKernel{programs.clearChecks.GetHandle()},
                                  WorkKernel{programs.consume.GetHandle()});
        }
        return work;
    }

    SceneGpu::~SceneGpu()
    {
        [[maybe_unused]] const auto error = Close();
        ORIGO_DEV_ASSERT(!error);
        m_Scene.gpuAttached = false;
    }

    SceneGpuResult<std::unique_ptr<SceneGpu>>
    SceneGpu::Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
                     uint64_t geometryStorageBytes, SceneGpuLimits limits)
    {
        return Create(scene, device, artifacts,
                      rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ShaderReadWrite,
                      geometryStorageBytes, limits);
    }

    SceneGpuResult<std::unique_ptr<SceneGpu>>
    SceneGpu::Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
                     rhi::BufferUsage tableUsage, uint64_t geometryStorageBytes,
                     SceneGpuLimits limits)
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
        const auto info = device.GetBindlessInfo();
        std::optional<GeometryStorageLayout> layout;
        if (!artifacts.geometry.empty() || !artifacts.composite.empty() ||
            !artifacts.clearGeometry.empty())
        {
            if (artifacts.geometry.empty() || artifacts.composite.empty() ||
                artifacts.clearGeometry.empty())
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, "rasterShaders"};
            }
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
        if (artifacts.work && (!layout || !artifacts.work->Complete()))
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "geometryWorkShaders"};
        }
        if (artifacts.work && artifacts.work->detailed && !artifacts.work->detailed->Complete())
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "detailedWorkShaders"};
        }
        if (artifacts.mesh)
        {
            if (!layout || !artifacts.work || !artifacts.mesh->Complete())
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, "meshShaders"};
            }
            if (!info->meshShader)
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, "meshShaderEnabled"};
            }
            if (auto error = CheckMeshShader(*info->meshShader))
            {
                return *error;
            }
        }
        if (info && kResidentDescriptors > info->resourceCapacity)
        {
            return SceneDescriptorCapacityError{kResidentDescriptors, info->resourceCapacity};
        }
        auto storage =
            SceneFrameStorage::Create(device, state.desc, limits.frameSlots, limits.scatter);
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
                                                gpu->m_Programs.clearGeometry.GetHandle(),
                                                limits.maxClearGroupsX, gpu->HasMeshPrograms());
        }
        gpu->m_Raster = std::move(raster);
        return gpu;
    }

    SceneTableVersions SceneGpu::ImportTables(rg::Graph& graph,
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

    SceneGpu::FrameGraph::FrameGraph(SceneGpu& gpu)
        : views{gpu.m_Tables[0]->srv, gpu.m_Tables[1]->srv, gpu.m_Tables[2]->srv,
                gpu.m_Tables[3]->srv},
          versions(gpu.ImportTables(graph, imports))
    {
    }

    void SceneGpu::AddClears(FrameGraph& frameGraph)
    {
        auto& graph = frameGraph.graph;
        auto& versions = frameGraph.versions;
        for (size_t i = 0; i < versions.size(); ++i)
        {
            const auto& table = DescribeSceneTable(kSceneTables[i]);
            const auto& alloc = m_Frames->GetTables()[i];
            const auto pass =
                graph.AddPass(std::format("{} ({})", kClear, table.name), rg::PassKind::Compute);
            const auto output =
                graph.Write(pass, versions[i], kUav, m_Tables[i]->srv.GetRange(), kFull);
            frameGraph.clears[i] = output.token;
            versions[i] = output.version;
            const std::array bindings{
                rg::ViewBinding{output.token, rhi::DescriptorKind::StructuredBufferUav,
                                offsetof(SceneAbi::ClearIndices, table),
                                m_Tables[i]->srv.GetRange(), table.recordStride}};
            frameGraph.passes.Add(
                bindings.size(),
                {pass, rg::ComputeCallback{
                           [pipeline = m_Programs.clear[i].GetHandle(), bindings,
                            capacity = alloc.capacity,
                            groups = alloc.clear.groupsX](rg::ComputeContext& context)
                           {
                               const SceneAbi::ClearIndices push{.capacity = capacity};
                               static_cast<void>(context.Dispatch(
                                   pipeline, {groups, 1, 1},
                                   {.push = core::Bytes(push), .views = bindings}, kClear));
                           }}});
        }
    }

    SceneUpdateCounts SceneGpu::AddScatter(FrameGraph& frameGraph, const PreparedSceneFrame& frame)
    {
        auto& graph = frameGraph.graph;
        auto& versions = frameGraph.versions;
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
                frameGraph.passes.Add(
                    bindings.size(),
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
                         std::optional<SceneGpuView> view)
        : m_Gpu(gpu), m_Queries(queries.begin(), queries.end()), m_View(std::move(view))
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
                if (RequiresQuarantine(*error))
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
                    if (RequiresQuarantine(*error))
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
    SceneGpu::PrepareSceneSubmission(std::span<const SceneProbeQuery> queries,
                                     std::optional<SceneGpuView> view,
                                     [[maybe_unused]] SceneExecution* execution)
    try
    {
        if (m_Closed)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare scene submission", "closed"};
        }
        if (view && !m_Raster)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare view", "rasterShaders"};
        }
        auto work = std::unique_ptr<Work>(new Work(*this, queries, std::move(view)));
        ORIGO_PROFILE_SCOPE(execution ? execution->graph.cpu : profiling::Context{},
                            execution->freeze);
        auto frozen = m_Scene.Freeze();
        if (const auto* error = std::get_if<SceneError>(&frozen))
        {
            return *error;
        }
        work->m_Candidate.emplace(std::get<RenderScene::Impl::SceneCandidate>(std::move(frozen)));
        work->m_Revision = work->m_Candidate->Get().revision;
        work->m_Sequence = m_Scene.sceneSubmissionSequence + 1;
        if (work->m_View && work->m_View->bindingInputs)
        {
            work->FreezeBinding(*work->m_View->bindingInputs);
        }
        return work;
    }
    catch (const std::bad_alloc&)
    {
        return SceneError{SceneErrorKind::OutOfMemory, "prepare scene submission", "candidate"};
    }

    void SceneGpu::Work::FreezeBinding(SceneSection target) noexcept
    try
    {
        const auto& scene = m_Gpu.m_Scene;
        if (auto error = RenderScene::Impl::ValidateId(
                &scene, target.instance, &RenderScene::Impl::instances, "freeze binding"))
        {
            m_BindingError = error->kind;
            return;
        }
        const auto& instance = *scene.instances[target.instance.GetSlot()].value;
        if (target.sectionIndex >= instance.sections.size())
        {
            m_BindingError = SceneErrorKind::InvalidSection;
            return;
        }
        const auto& geometry = *scene.geometries[instance.geometry.GetSlot()].value;
        if (!geometry.data)
        {
            m_BindingError = SceneErrorKind::InvalidGeometry;
            return;
        }
        const auto binding = scene.GetBinding(target);
        const auto& material = *scene.materials[binding.effectiveMaterial.GetSlot()].value;
        const auto& section = geometry.sections[target.sectionIndex];
        std::array<uint32_t, 3> indices;
        const auto first = static_cast<size_t>(section.firstTriangle) * indices.size();
        std::copy_n(geometry.data->triangleIndices.data() + first, indices.size(), indices.begin());
        m_Binding = std::make_shared<SceneBindingInputs>(SceneBindingInputs{
            m_Sequence, m_Revision, binding, instance.materialMap.base + target.sectionIndex,
            section.firstTriangle, section.triangleCount, indices,
            geometry.data->positions[indices[0]], instance.objectToWorld, material.linearRgba,
            instance.rasterEnabled});
    }
    catch (const std::bad_alloc&)
    {
        m_BindingError = SceneErrorKind::OutOfMemory;
    }

    SceneGpuResult<std::unique_ptr<SceneGpu::Work>>
    SceneGpu::PrepareRead(std::span<const SceneProbeQuery> queries)
    try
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
        auto work = std::unique_ptr<Work>(new Work(*this, queries, {}));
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
    catch (const std::bad_alloc&)
    {
        return SceneError{SceneErrorKind::OutOfMemory, "prepare scene read", "candidate"};
    }

    SceneGpuStatus SceneGpu::Work::Build(WorkObservation* observation,
                                         [[maybe_unused]] SceneExecution* execution)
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
        std::unique_ptr<FrameGraph> graph;
        auto status = [&]
        {
            ORIGO_PROFILE_SCOPE(execution ? execution->graph.cpu : profiling::Context{},
                                execution->build);
            return Assemble(graph,
                            observation && (observation->rejected || observation->rejectedUpgrade));
        }();
        if (!std::holds_alternative<std::monostate>(status))
        {
            return status;
        }
        return Compile(std::move(graph), observation, execution);
    }
    catch (const std::bad_alloc&)
    {
        return SceneError{SceneErrorKind::OutOfMemory, "build scene work", {}};
    }

    SceneGpuStatus SceneGpu::Work::Assemble(std::unique_ptr<FrameGraph>& working, bool rebuilding)
    {
        const auto handleFailure = [this](SceneGpuStatus failure)
        {
            const auto* error = std::get_if<rhi::RhiError>(&failure);
            if (m_Gpu.m_Scene.IsPublicationUnknown() || (error && RequiresQuarantine(*error)))
            {
                SettleWithoutPoint(SceneSubmitStatus::ExecutionUnknown);
            }
            return failure;
        };
        // A budget refusal can select Statistics before the first frame is prepared.
        if (!rebuilding || !m_Frame)
        {
            auto completion = m_Gpu.CollectCompleted();
            if (!std::holds_alternative<std::monostate>(completion))
            {
                return handleFailure(std::move(completion));
            }
        }
        working = std::make_unique<FrameGraph>(m_Gpu);
        const auto& views = working->views;
        if (!m_Frame)
        {
            const FrozenSceneUpdate readOnly{.revision = m_Revision};
            auto prepared = m_Gpu.m_Frames->Prepare(m_Candidate ? m_Candidate->Get() : readOnly,
                                                    views, m_Sequence, m_Binding.get());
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

        auto& graph = working->graph;
        auto& versions = working->versions;
        if (m_Candidate)
        {
            if (!m_Gpu.m_Initialized)
            {
                m_Gpu.AddClears(*working);
            }
            working->uploads = m_Gpu.AddScatter(*working, *m_Frame);
        }
        working->probeSources =
            AddSceneProbes(graph, working->imports, working->passes,
                           m_Gpu.m_Programs.probe.GetHandle(), m_Frame->root, versions, m_Queries);
        std::vector<RasterInstance> instances;
        std::vector<GeometryReadRequest> reads;
        const bool mesh = m_View && m_View->work && m_View->work->plan.mesh;
        MeshPlan meshPlan{};
        const auto& scene = m_Gpu.m_Scene;
        auto* workCounts = scene.GetWorkCounts();
        if (m_View)
        {
            MeshDemand demand;
            // SubmitView freezes and builds in one host call. Section enumeration therefore
            // observes the same accepted revision as the pending table writes.
            for (uint32_t slot = 0; slot < scene.instances.size(); ++slot)
            {
                if (workCounts)
                {
                    ++workCounts->rasterSlots;
                }
                const auto& instance = scene.instances[slot].value;
                if (!instance || !instance->rasterEnabled)
                {
                    continue;
                }
                const auto& geometry = *scene.geometries[instance->geometry.GetSlot()].value;
                if (workCounts)
                {
                    ++workCounts->enabledInstances;
                }
                if (mesh)
                {
                    demand.Include(geometry.sections);
                    if (workCounts)
                    {
                        workCounts->rasterSections += geometry.sections.size();
                    }
                }
                else
                {
                    instances.push_back({scene.GetInstanceId(slot), instance->objectToWorld,
                                         geometry.sections,
                                         geometry.data && !geometry.data->normals.empty()});
                }
                reads.push_back({instance->geometry, geometry.sections,
                                 geometry.GetRecord(instance->geometry.GetGeneration())});
            }
            if (mesh)
            {
                const auto& device = m_Gpu.m_Device;
                const auto info = device.GetBindlessInfo();
                const auto& work = m_View->work->plan;
                const auto planned =
                    PlanMeshWork(demand, work, m_View->desc.extent, *info->meshShader,
                                 device.GetMaxDispatchGroups()[0], device.GetMaxBufferSize(),
                                 info->maxStorageRangeBytes);
                if (const auto* error = std::get_if<GeometryWorkError>(&planned))
                {
                    return *error;
                }
                meshPlan = std::get<MeshPlan>(planned);
                working->mesh.emplace(work.capacity, work.request.frustumCulling,
                                      meshPlan.mayTruncate, meshPlan.groupCapacity ? 1u : 0u);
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
            auto status =
                m_Gpu.m_Geometry->Prepare(working->geometry.emplace(*m_Gpu.m_Geometry), graph,
                                          working->imports, working->passes, reads, deletions);
            if (const auto* error = std::get_if<SceneError>(&status))
            {
                return *error;
            }
            if (const auto* failure = std::get_if<ResidencyError>(&status))
            {
                const auto reason = DescribeFailure(failure->reason);
                if (!reason)
                {
                    return SceneError{failure->reason == ResidencyFailure::Busy
                                          ? SceneErrorKind::InUse
                                          : SceneErrorKind::InvalidScene,
                                      "prepare geometry", "reservation"};
                }
                const auto& space = failure->before;
                SceneResidencyError error{*reason,
                                          failure->failed.geometry,
                                          failure->failed.blockBytes,
                                          {space.blockCapacityBytes, space.freeBytes,
                                           space.largestFreeBytes, space.retiringBytes}};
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
            const auto& uploads = working->geometry->GetStats();
            raster.stats = {.geometryUploads = uploads.blocks,
                            .geometryUploadBytes = uploads.streamBytes,
                            .geometrySectionBytes = uploads.sectionBytes,
                            .geometryPaddingBytes = uploads.paddingBytes,
                            .geometryDirectoryBytes = uploads.directoryBytes,
                            .geometryClearBytes = uploads.clearBytes,
                            .geometryClearDispatches = uploads.clearDispatches};
            const auto& source = working->geometry->GetSource();
            auto& view = working->view.emplace(m_View->desc, versions);
            auto status = view.Prepare(m_Gpu.m_Device, graph, working->imports, views,
                                       m_Gpu.m_Frames->GetTables(), m_Revision, m_Sequence,
                                       source ? static_cast<uint32_t>(source->range.sizeBytes) : 0,
                                       !instances.empty() || m_View->work.has_value());
            if (mesh && std::holds_alternative<std::monostate>(status))
            {
                const auto& programs = *m_Gpu.m_Programs.mesh;
                const auto& work = *m_View->work;
                working->workSources =
                    work.AddComputePasses(graph, working->imports, working->passes, view, source);
                std::optional<MeshDrawBatch> batch;
                if (meshPlan.groupCapacity)
                {
                    if (!source)
                    {
                        return SceneError{SceneErrorKind::InvalidGeometry, "draw mesh", "geometry"};
                    }
                    batch.emplace(AddMeshPasses(graph, working->passes, view, *source,
                                                *working->workSources, work.plan, meshPlan,
                                                programs));
                }
                status = m_Gpu.m_Raster->AddPass(raster, graph, working->imports, working->passes,
                                                 view, {}, source, nullptr, &programs,
                                                 batch ? &*batch : nullptr);
            }
            else if (std::holds_alternative<std::monostate>(status))
            {
                status = m_Gpu.m_Raster->AddPass(
                    raster, graph, working->imports, working->passes, view, instances, source,
                    workCounts ? &workCounts->rasterSections : nullptr);
            }
            if (!mesh && m_View->work && std::holds_alternative<std::monostate>(status))
            {
                working->workSources = m_View->work->AddComputePasses(
                    graph, working->imports, working->passes, view, source);
            }
            if (const auto* error = std::get_if<SceneError>(&status))
            {
                return *error;
            }
            if (auto* error = std::get_if<rhi::RhiError>(&status))
            {
                return handleFailure(std::move(*error));
            }
        }
        return std::monostate{};
    }

    SceneGpuStatus SceneGpu::Work::Compile(std::unique_ptr<FrameGraph> working,
                                           WorkObservation* observation,
                                           [[maybe_unused]] SceneExecution* execution)
    {
        const auto& views = working->views;
        const auto& versions = working->versions;
        auto& graph = working->graph;
        const auto capacity = m_Gpu.m_Device.GetBindlessInfo()->resourceCapacity;
        const uint64_t required = kResidentDescriptors + working->passes.GetViewCount();
        if (required > capacity)
        {
            if (observation && observation->statistics && working->workSources &&
                required - working->workSources->detailedViews <= capacity)
            {
                observation->rejectedUpgrade = WorkAdmission::OverLimit;
            }
            return SceneDescriptorCapacityError{required, capacity};
        }
        // Copies add no shader views. Only charge an observation after the complete
        // compute and raster binding demand is known to fit the physical heap.
        if (working->workSources && observation)
        {
            const auto& work = *m_View->work;
            if (auto error =
                    observation->ledger.Reserve(observation->reservation, m_View->desc, work.plan))
            {
                return *error;
            }
        }
        auto copyError = AddProbeReadbacks(working->copies, graph, working->imports,
                                           working->passes, m_Gpu.m_Device, working->probeSources);
        if (!copyError && working->workSources && observation &&
            observation->reservation.IsGranted())
        {
            if (auto failure = m_View->work->AddReadbackPasses(
                    graph, working->imports, working->passes, working->copies, m_Gpu.m_Device,
                    *working->workSources))
            {
                // A failed shared copy, device fault or invalid use must keep its original error.
                if (observation->statistics && failure->error.kind == rhi::RhiErrorKind::Backend &&
                    observation->statistics->plan.*failure->role.bytes == 0)
                {
                    observation->rejectedUpgrade = WorkAdmission::AllocationFailed;
                }
                copyError = std::move(failure->error);
            }
        }
        if (copyError)
        {
            if (RequiresQuarantine(*copyError))
            {
                SettleWithoutPoint(SceneSubmitStatus::ExecutionUnknown);
            }
            return std::move(*copyError);
        }
        const rg::AccessUse tableExport{rg::Usage::ShaderResource,
                                        m_Gpu.m_Raster ? SceneReaders(m_Gpu.HasMeshPrograms())
                                                       : kCompute};
        for (size_t i = 0; i < versions.size(); ++i)
        {
            graph.Export(versions[i], tableExport, views[i].GetRange());
        }
        ORIGO_PROFILE_SCOPE(execution ? execution->graph.cpu : profiling::Context{},
                            execution->compile);
        auto compiled = graph.Compile({.attachmentLoadStore = m_View.has_value()});
        if (const auto* error = std::get_if<rg::GraphDiagnostic>(&compiled))
        {
            return *error;
        }
        m_Plan.emplace(std::get<rg::ExecutionPlan>(std::move(compiled)));
        m_Graph = std::move(working);
        return std::monostate{};
    }

    SceneGpuStatus SceneGpu::Work::Record(WorkObservation* observation, SceneExecution* execution,
                                          bool captureShaderInputs)
    {
        const auto restoreStatistics = [&]
        {
            // No list was acquired. Keep the frozen scene and any prepared upload frame.
            ORIGO_DEV_ASSERT(observation->statistics && !m_Graph && !m_Batch);
            observation->reservation.Release();
            m_View->work = std::move(observation->statistics);
            observation->statistics.reset();
            return Record(nullptr, {}, observation, execution, captureShaderInputs);
        };
        if (observation && observation->statistics)
        {
            // An optional upgrade must not displace the caller's Statistics observation.
            // The ledger is stable until this submission commits or the caller polls.
            const auto admission = observation->ledger.Inspect(&m_View->work->plan).admission;
            if (admission != WorkAdmission::Available)
            {
                observation->rejectedUpgrade = admission;
                return restoreStatistics();
            }
        }
        if (observation && (observation->capture || observation->statistics))
        {
            auto built = Build(observation, execution);
            if (observation->rejectedUpgrade)
            {
                return restoreStatistics();
            }
            if (!std::holds_alternative<std::monostate>(built))
            {
                return built;
            }
        }
        if (observation && observation->capture)
        {
            const auto& request = *observation->capture;
            const auto& sources = *m_Graph->workSources;
            const auto record = [&](std::span<const rg::CaptureRequest> copies)
            {
                return Record(&request.pool.get(), copies, observation, execution,
                              captureShaderInputs);
            };
            auto recorded = [&]() -> SceneGpuStatus
            {
                if (request.target == WorkCaptureTarget::CountsAroundAppend && sources.appendCounts)
                {
                    const rhi::BufferRange range{0, m_View->work->plan.countsBytes};
                    const std::array copies{
                        rg::CaptureRequest{*sources.appendCounts, rg::PassBoundary::Before, range},
                        rg::CaptureRequest{*sources.appendCounts, rg::PassBoundary::After, range}};
                    return record(copies);
                }
                if (request.target == WorkCaptureTarget::CountsBeforeFinalize &&
                    sources.countsInput)
                {
                    return record(std::span{&*sources.countsInput, 1});
                }
                if (request.target == WorkCaptureTarget::BucketAfterFinalize &&
                    sources.bucketOutput)
                {
                    return record(std::span{&*sources.bucketOutput, 1});
                }
                return SceneError{SceneErrorKind::InvalidScene, "record scene work", "workCapture"};
            }();
            const auto* rejected = std::get_if<rg::CaptureDiagnostic>(&recorded);
            if (!rejected)
            {
                return recorded;
            }
            observation->rejected = *rejected;
            return restoreStatistics();
        }
        return Record(nullptr, {}, observation, execution, captureShaderInputs);
    }

    SceneGpuStatus SceneGpu::Work::Record(rg::CapturePool* pool,
                                          std::span<const rg::CaptureRequest> captures,
                                          WorkObservation* observation, SceneExecution* execution,
                                          bool captureShaderInputs)
    {
        // Capture tokens belong to an already compiled submission, not to a rebuild or a borrowed read.
        if (pool && (!m_Candidate || !m_Plan))
        {
            return SceneError{SceneErrorKind::InvalidScene, "record scene work", "capture"};
        }
        if (m_Phase != Phase::Unrecorded || m_Gpu.m_Active)
        {
            return SceneError{SceneErrorKind::InUse, "record scene work", "batch"};
        }
        auto built = Build(observation, execution);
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
        auto recorded = rg::RecordOffscreen(
            *m_Plan, m_Gpu.m_Device, m_Graph->imports, m_Graph->passes.GetCallbacks(),
            rg::RecordingOptions{.transients = m_Gpu.m_Transients.get(),
                                 .preamble = std::move(borrow),
                                 .capturePool = pool,
                                 .captures = captures,
                                 .skippedCapture = pool && observation && observation->capture &&
                                                           !observation->capture->requireForDetailed
                                                       ? &observation->rejected
                                                       : nullptr,
                                 .timing = execution ? execution->timing : nullptr,
                                 .observation = execution ? &execution->graph : nullptr,
                                 .captureShaderInputs = captureShaderInputs});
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
        if (error && RequiresQuarantine(*error))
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

    SceneGpuSubmission SceneGpu::Work::Submit(bool includeGraphDiagnostics,
                                              SceneExecution* execution)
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
        const auto clears = std::ranges::count_if(m_Graph->clears, [](const auto& clear)
                                                  { return clear.has_value(); });
        ORIGO_DEV_ASSERT(clears ==
                         std::ranges::count(commands, kClear, &rg::RecordedCommand::name));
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
                std::vector<rg::CopyObservation> copies;
                for (const auto& item : snapshot->run.captures)
                {
                    const auto& c = item.capture;
                    copies.push_back({c.pass, c.position, c.version, c.range});
                }
                auto base = rg::PlanSynchronization(*m_Plan, {}, copies);
                if (auto* plan = std::get_if<rg::SynchronizationPlan>(&base))
                {
                    snapshot->baseBarriers = std::move(plan->barriers);
                }
            }
            catch (const std::bad_alloc&)
            {
                snapshot.reset();
                diagnostics = SceneError{SceneErrorKind::OutOfMemory, "capture scene graph", {}};
            }
        }
        std::vector<rg::RecordedReadback> records;
        auto submitted =
            m_Batch->Submit(records, data->captures, execution ? &execution->graph : nullptr);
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
        data->readbacks = std::move(m_Graph->copies.destinations);
        data->observationDiagnostic = data->readbacks.Route(records);
        if (m_Binding)
        {
            data->bindingInputs = std::move(m_Binding);
        }
        else if (m_BindingError)
        {
            data->bindingInputs = *m_BindingError;
        }
        if (m_View && m_View->work)
        {
            data->worldToClip = m_Graph->view->GetWorldToClip();
        }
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
            output.mesh = m_Graph->mesh;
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
                                            bool includeGraphDiagnostics,
                                            std::optional<SceneGpuView> view,
                                            WorkObservation* observation,
                                            [[maybe_unused]] SceneExecution* execution)
    {
        if (auto error = AdvancePublishCancellation())
        {
            return std::move(*error);
        }
        return std::visit(
            [&](auto&& prepared) -> SceneGpuPublishResult
            {
                if constexpr (std::is_same_v<std::decay_t<decltype(prepared)>,
                                             std::unique_ptr<Work>>)
                {
                    auto result =
                        RecordAndSubmit(*prepared, includeGraphDiagnostics, observation, execution);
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
            PrepareSceneSubmission(queries, std::move(view), execution));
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
