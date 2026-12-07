#include "SceneGpu.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <deque>
#include <format>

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
        constexpr rhi::BufferRange kProbeBytes{0, sizeof(SceneAbi::ProbeResult)};

        template <typename T> auto Bytes(const T& data)
        {
            return std::as_bytes(std::span{&data, 1});
        }

        bool ExecutionUnknown(const rhi::RhiError& error)
        {
            return error.kind == rhi::RhiErrorKind::ExecutionUnknown ||
                   error.kind == rhi::RhiErrorKind::DeviceLost;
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
    SceneGpu::Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        return Create(scene, device, artifacts,
                      rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ShaderReadWrite);
    }

    SceneGpuResult<std::unique_ptr<SceneGpu>>
    SceneGpu::Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
                     rhi::BufferUsage tableUsage)
    {
        constexpr auto operation = "create GPU scene";
        if (!scene.m_Impl || scene.m_Impl->v1Sequence || scene.m_Impl->IsPublicationUnknown())
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "scene"};
        }
        auto& state = *scene.m_Impl;
        if (state.gpuAttached)
        {
            return SceneError{SceneErrorKind::InUse, operation, "gpuScene"};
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
        return std::unique_ptr<SceneGpu>(
            new SceneGpu(state, device, std::get<SceneGpuPrograms>(std::move(programs)),
                         std::move(frames), std::move(tables)));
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
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
        std::vector<rg::CaptureRequest> captures;
        std::vector<rhi::OwnedBuffer> readbackBuffers;
        std::deque<rg::ImportedResource> readbackOwners;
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
                             {.push = Bytes(push), .views = std::span{&write, 1}}, kClear));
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
                                       {.push = Bytes(push), .views = bindings}, kScatter));
                               }}});
            }
        }
        return uploads;
    }

    std::optional<rhi::RhiError> SceneGpu::AddProbes(FrameGraph& frameGraph,
                                                     const TableVersions& versions,
                                                     const SceneRootBinding& binding,
                                                     std::span<const SceneProbeQuery> queries)
    {
        if (queries.empty())
        {
            return {};
        }
        auto& graph = frameGraph.graph;
        const auto root = binding.Import(graph, frameGraph.imports);
        const auto probe = graph.AddPass("Probe scene", rg::PassKind::Compute);
        const auto constant =
            graph.Read(probe, root, {rg::Usage::ConstantBuffer, kCompute}, binding.GetSlice());
        const SceneTableReads reads{
            graph.Read(probe, versions[0], kSrv, m_Tables[0]->srv.GetRange()),
            graph.Read(probe, versions[1], kSrv, m_Tables[1]->srv.GetRange()),
            graph.Read(probe, versions[2], kSrv, m_Tables[2]->srv.GetRange()),
            graph.Read(probe, versions[3], kSrv, m_Tables[3]->srv.GetRange())};
        const auto command = binding.Bind(constant, reads);
        std::vector<rg::ViewBinding> outputs;
        outputs.reserve(queries.size());
        frameGraph.readbackBuffers.reserve(queries.size());
        for (size_t i = 0; i < queries.size(); ++i)
        {
            const auto output =
                graph.Write(probe,
                            graph.CreateBuffer(
                                "Scene probe result",
                                {kProbeBytes.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                 rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource}),
                            kUav, kProbeBytes, kFull);
            outputs.push_back({output.token, rhi::DescriptorKind::StructuredBufferUav,
                               offsetof(SceneAbi::ProbeIndices, output), kProbeBytes,
                               sizeof(SceneAbi::ProbeResult)});

            auto created = m_Device.CreateReadbackBuffer(kProbeBytes.sizeBytes);
            if (auto* error = std::get_if<rhi::RhiError>(&created))
            {
                return std::move(*error);
            }
            const auto handle = frameGraph.readbackBuffers
                                    .emplace_back(std::get<rhi::OwnedBuffer>(std::move(created)))
                                    .GetHandle();
            auto& owner = frameGraph.readbackOwners.emplace_back(handle);
            const auto host = graph.ImportBuffer("Scene probe readback", handle,
                                                 {kProbeBytes.sizeBytes, rhi::MemoryUsage::Readback,
                                                  rhi::BufferUsage::CopyDestination},
                                                 owner.GetSnapshot());
            rg::AddImportBinding(frameGraph.imports, {host.GetResourceIndex(), owner});
            const auto copy = graph.AddPass("Copy scene probe result", rg::PassKind::Copy);
            const auto source =
                graph.Read(copy, output.version, {rg::Usage::CopySource}, kProbeBytes);
            const auto target =
                graph.Write(copy, host, {rg::Usage::CopyDestination}, kProbeBytes, kFull);
            frameGraph.callbacks.push_back(
                {copy,
                 rg::CopyCallback{[source, destination = target.token](rg::CopyContext& context)
                                  {
                                      static_cast<void>(context.CopyBuffer(
                                          source, destination, {0, 0, kProbeBytes.sizeBytes}));
                                  }}});
            graph.Export(target.version, {rg::Usage::HostRead}, kProbeBytes);
        }
        frameGraph.callbacks.push_back(
            {probe, rg::ComputeCallback{[pipeline = m_Programs.probe.GetHandle(), command, queries,
                                         outputs = std::move(outputs)](rg::ComputeContext& context)
                                        {
                                            for (size_t i = 0; i < queries.size(); ++i)
                                            {
                                                const SceneAbi::ProbeIndices push{
                                                    .instanceSlot = queries[i].instanceSlot,
                                                    .sectionIndex = queries[i].sectionIndex};
                                                if (command.Dispatch(
                                                        context, pipeline, {1, 1, 1}, Bytes(push),
                                                        std::span{&outputs[i], 1}, "Probe scene"))
                                                {
                                                    return;
                                                }
                                            }
                                        }}});
        return {};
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
        if (!m_Settled && !m_Batch)
        {
            static_cast<void>(Cancel());
        }
    }

    bool SceneGpu::Work::SelectsCurrentPublication() const
    {
        const auto& scene = m_Gpu.m_Scene;
        return scene.published && scene.published->revision == m_Revision &&
               scene.v1Sequence == m_Sequence;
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

    std::optional<SceneError> SceneGpu::Close()
    {
        if (m_Outstanding)
        {
            return SceneError{SceneErrorKind::InUse, "close GPU scene", "sceneWork"};
        }
        if (!m_Closed)
        {
            m_Closed = true;
            m_Scene.ClosePublication();
            m_Transients.reset();
            m_Frames.reset();
            m_Tables = {};
            m_Programs = {};
        }
        return {};
    }

    SceneGpuResult<std::unique_ptr<SceneGpu::Work>>
    SceneGpu::PrepareV1(std::span<const SceneProbeQuery> queries)
    {
        return PrepareV1(queries, nullptr);
    }

    SceneGpuResult<std::unique_ptr<SceneGpu::Work>>
    SceneGpu::PrepareV1(std::span<const SceneProbeQuery> queries, rg::CapturePool* clearCapture)
    {
        if (m_Closed)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare V1", "closed"};
        }
        auto work = std::unique_ptr<Work>(new Work(*this, queries, clearCapture));
        auto frozen = m_Scene.Freeze();
        if (const auto* error = std::get_if<SceneError>(&frozen))
        {
            return *error;
        }
        work->m_Candidate.emplace(std::get<RenderScene::Impl::SceneCandidate>(std::move(frozen)));
        work->m_Revision = work->m_Candidate->Get().revision;
        work->m_Sequence = m_Scene.v1Sequence + 1;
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
        work->m_Sequence = m_Scene.v1Sequence;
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
    {
        if (m_Settled || m_Batch)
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
                Mark(SceneSubmitStatus::ExecutionUnknown);
                Release();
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
                m_Gpu.AddClears(*working, versions, m_Capture != nullptr);
            }
            working->uploads = m_Gpu.AddScatter(*working, versions, *m_Frame);
        }
        if (auto error = m_Gpu.AddProbes(*working, versions, m_Frame->root, m_Queries))
        {
            return handleFailure(std::move(*error));
        }
        for (size_t i = 0; i < versions.size(); ++i)
        {
            graph.Export(versions[i], kSrv, views[i].GetRange());
        }
        auto compiled = graph.Compile();
        if (const auto* error = std::get_if<rg::GraphDiagnostic>(&compiled))
        {
            return *error;
        }
        m_Plan.emplace(std::get<rg::ExecutionPlan>(std::move(compiled)));
        m_Graph = std::move(working);
        return std::monostate{};
    }

    SceneGpuStatus SceneGpu::Work::Record()
    {
        if (m_Settled || m_Batch || m_Gpu.m_Active)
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
                Mark(SceneSubmitStatus::CancelOnly);
                if (rejectedBorrow)
                {
                    return *rejectedBorrow;
                }
                return *error;
            }
            return std::monostate{};
        }

        auto* error = std::get_if<rhi::RhiError>(&recorded);
        if (error && ExecutionUnknown(*error))
        {
            Mark(SceneSubmitStatus::ExecutionUnknown);
            Release();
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

    void SceneGpu::Work::Mark(SceneSubmitStatus status)
    {
        if (status == SceneSubmitStatus::CancelOnly || status == SceneSubmitStatus::CancelPending)
        {
            m_CancelOnly = true;
        }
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
    }

    void SceneGpu::Work::Release() noexcept
    {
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
        m_Settled = true;
        --m_Gpu.m_Outstanding;
    }

    SceneGpuSubmission SceneGpu::Work::Submit()
    {
        if (m_Settled || !m_Batch || m_Gpu.m_Active != this || m_CancelOnly ||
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
        const auto& commands = m_Batch->GetRunRecord().commands;
        const auto clears = std::ranges::count(commands, kClear, &rg::RecordedCommand::name);
        const auto scatters = std::ranges::count(commands, kScatter, &rg::RecordedCommand::name);
        auto submitted = m_Batch->Submit();
        if (auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submitted))
        {
            Mark(SceneSubmitStatus::NotEnqueued);
            return std::move(*rejected);
        }
        if (auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            if (m_Batch->HasPendingList())
            {
                Mark(SceneSubmitStatus::CancelOnly);
            }
            else
            {
                Mark(SceneSubmitStatus::ExecutionUnknown);
                Release();
            }
            return std::move(*error);
        }

        auto& graph = std::get<rg::SubmittedGraph>(submitted);
        const auto point = graph.point;
        m_Gpu.m_Frames->CommitSubmitted(m_Frame->token, point);
        scene.CommitSubmitted(std::get<RenderScene::Impl::SubmitPermit>(std::move(admitted)),
                              {kSceneGraphicsQueue, point.GetValue()});
        if (m_Candidate)
        {
            m_Gpu.m_Initialized = true;
        }
        m_Point.front() = point;
        m_Gpu.m_Points.splice(m_Gpu.m_Points.end(), m_Point);
        SceneV1 output{point,
                       m_Revision,
                       m_Sequence,
                       m_Graph->uploads,
                       m_Frame->scatter.uploadBytes,
                       static_cast<size_t>(clears),
                       static_cast<size_t>(scatters),
                       std::move(m_Graph->readbackBuffers),
                       std::move(graph.readbacks),
                       std::move(graph.captures),
                       std::move(m_Frame->uploadSlots),
                       std::move(m_Frame->scatter.batches)};
        Release();
        return output;
    }

    std::optional<rhi::RhiError> SceneGpu::Work::Cancel()
    {
        if (m_Settled)
        {
            return {};
        }
        if (m_Batch)
        {
            if (auto error = m_Batch->Cancel())
            {
                if (m_Batch->HasPendingList())
                {
                    Mark(SceneSubmitStatus::CancelPending);
                }
                else
                {
                    Mark(SceneSubmitStatus::ExecutionUnknown);
                    Release();
                }
                return error;
            }
        }
        Mark(m_Gpu.m_Scene.IsPublicationUnknown() ? SceneSubmitStatus::ExecutionUnknown
                                                  : SceneSubmitStatus::Cancelled);
        Release();
        return {};
    }

    SceneGpuResult<SceneV1> SceneGpu::Publish(std::span<const SceneProbeQuery> queries)
    {
        return Publish(queries, nullptr);
    }

    SceneGpuResult<SceneV1> SceneGpu::Publish(std::span<const SceneProbeQuery> queries,
                                              rg::CapturePool* clearCapture)
    {
        if (m_Automatic)
        {
            if (auto error = m_Automatic->Cancel())
            {
                return std::move(*error);
            }
            m_Automatic.reset();
        }
        return std::visit(
            [&](auto&& prepared) -> SceneGpuResult<SceneV1>
            {
                if constexpr (std::is_same_v<std::decay_t<decltype(prepared)>,
                                             std::unique_ptr<Work>>)
                {
                    auto& work = *prepared;
                    const auto cancel = [&]() -> std::optional<rhi::RhiError>
                    {
                        auto error = work.Cancel();
                        if (!work.m_Settled)
                        {
                            m_Automatic = std::move(prepared);
                        }
                        return error;
                    };
                    return std::visit(
                        [&](auto&& result) -> SceneGpuResult<SceneV1>
                        {
                            if constexpr (std::is_same_v<std::decay_t<decltype(result)>,
                                                         std::monostate>)
                            {
                                auto submitted = work.Submit();
                                if (auto* output = std::get_if<SceneV1>(&submitted))
                                {
                                    return std::move(*output);
                                }
                                if (auto error = cancel())
                                {
                                    return std::move(*error);
                                }
                                if (auto* retry = std::get_if<rg::SubmitNotEnqueued>(&submitted))
                                {
                                    return std::move(retry->error);
                                }
                                if (auto* error = std::get_if<SceneError>(&submitted))
                                {
                                    return *error;
                                }
                                return std::get<rhi::RhiError>(std::move(submitted));
                            }
                            else
                            {
                                if (auto error = cancel())
                                {
                                    return std::move(*error);
                                }
                                return std::move(result);
                            }
                        },
                        work.Record());
                }
                else
                {
                    return std::move(prepared);
                }
            },
            PrepareV1(queries, clearCapture));
    }
}
