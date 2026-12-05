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
          m_Frames(std::move(frames)), m_Tables(std::move(tables)), m_Transients(device)
    {
        m_Scene.gpuAttached = true;
    }

    SceneGpu::~SceneGpu()
    {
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
        if (!scene.m_Impl || scene.m_Impl->published)
        {
            return SceneError{SceneErrorKind::InvalidScene, operation, "scene"};
        }
        auto& state = *scene.m_Impl;
        if (state.gpuAttached)
        {
            return SceneError{SceneErrorKind::InUse, operation, "gpuScene"};
        }
        auto storage = SceneFrameStorage::Create(device, state.desc, 1);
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
            {probe, rg::ComputeCallback{
                        [pipeline = m_Programs.probe.GetHandle(), command, queries,
                         outputs = std::move(outputs)](rg::ComputeContext& context)
                        {
                            for (size_t i = 0; i < queries.size(); ++i)
                            {
                                const SceneAbi::ProbeIndices push{
                                    .instanceSlot = queries[i].instanceSlot,
                                    .sectionIndex = queries[i].sectionIndex};
                                if (context.Dispatch(
                                        pipeline, {1, 1, 1},
                                        command.GetBindings(Bytes(push), std::span{&outputs[i], 1}),
                                        "Probe scene"))
                                {
                                    return;
                                }
                            }
                        }}});
        return {};
    }

    SceneGpuResult<SceneV1> SceneGpu::Publish(std::span<const SceneProbeQuery> queries)
    {
        return Publish(queries, nullptr);
    }

    SceneGpuResult<SceneV1> SceneGpu::Publish(std::span<const SceneProbeQuery> queries,
                                              rg::CapturePool* clearCapture)
    {
        if (m_LastPublication)
        {
            auto completion = m_Device.GetGraphicsQueue().Query(*m_LastPublication);
            if (auto* error = std::get_if<rhi::RhiError>(&completion))
            {
                return std::move(*error);
            }
            if (std::get<rhi::CompletionStatus>(completion) != rhi::CompletionStatus::Completed)
            {
                return SceneError{SceneErrorKind::InUse, "publish scene", "previousV1"};
            }
            const auto complete = m_LastPublication->GetValue();
            if (auto error = m_Scene.CollectCompleted(
                    [complete](SceneCompletionPoint point)
                    {
                        return point.queue == kSceneGraphicsQueue && point.value <= complete
                                   ? SceneCompletionStatus::Completed
                                   : SceneCompletionStatus::Pending;
                    }))
            {
                return *error;
            }
            m_LastPublication.reset();
        }

        auto frozen = m_Scene.Freeze();
        if (const auto* error = std::get_if<SceneError>(&frozen))
        {
            return *error;
        }
        const auto& candidate = std::get<RenderScene::Impl::SceneCandidate>(frozen);
        struct Publication
        {
            RenderScene::Impl& scene;
            const RenderScene::Impl::SceneCandidate& candidate;
            SceneFrameStorage& frames;
            std::optional<SceneFrameToken> frame;
            SceneSubmitStatus status = SceneSubmitStatus::Cancelled;
            std::optional<rhi::SyncPoint> point;

            ~Publication()
            {
                if (frame)
                {
                    [[maybe_unused]] const auto released = frames.Settle(*frame, status, point);
                    ORIGO_DEV_ASSERT(released);
                }
                const SceneCompletionPoint use{kSceneGraphicsQueue, point ? point->GetValue() : 0};
                [[maybe_unused]] const auto error = scene.Settle(candidate, {status, use});
                ORIGO_DEV_ASSERT(!error || status == SceneSubmitStatus::ExecutionUnknown);
            }
        } publication{m_Scene, candidate, *m_Frames};

        const auto& update = candidate.Get();
        const auto sequence = m_Scene.v1Sequence + 1;
        const SceneTableViews views{m_Tables[0]->srv, m_Tables[1]->srv, m_Tables[2]->srv,
                                    m_Tables[3]->srv};
        auto prepared = m_Frames->Prepare(update, views, sequence);
        if (const auto* error = std::get_if<SceneStorageError>(&prepared))
        {
            return *error;
        }
        if (const auto* error = std::get_if<SceneError>(&prepared))
        {
            return *error;
        }
        if (auto* error = std::get_if<rhi::RhiError>(&prepared))
        {
            publication.status = ExecutionUnknown(*error) ? SceneSubmitStatus::ExecutionUnknown
                                                          : SceneSubmitStatus::Cancelled;
            return std::move(*error);
        }
        const auto& frame = std::get<PreparedSceneFrame>(prepared);
        publication.frame = frame.token;

        FrameGraph frameGraph;
        auto& graph = frameGraph.graph;
        auto versions = ImportTables(graph, frameGraph.imports);
        if (!m_Initialized)
        {
            AddClears(frameGraph, versions, clearCapture != nullptr);
        }
        const auto uploads = AddScatter(frameGraph, versions, frame);
        if (auto error = AddProbes(frameGraph, versions, frame.root, queries))
        {
            publication.status = ExecutionUnknown(*error) ? SceneSubmitStatus::ExecutionUnknown
                                                          : SceneSubmitStatus::Cancelled;
            return std::move(*error);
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
        const auto& plan = std::get<rg::ExecutionPlan>(compiled);
        using Recorded = std::variant<rg::ExecutionBatch, rhi::RhiError, rg::CaptureDiagnostic>;
        auto recorded =
            clearCapture
                ? rg::RecordOffscreen(plan, m_Device, frameGraph.imports, frameGraph.callbacks,
                                      &m_Transients, *clearCapture, frameGraph.captures)
                : std::visit([](auto&& value) -> Recorded { return std::move(value); },
                             rg::RecordOffscreen(plan, m_Device, frameGraph.imports,
                                                 frameGraph.callbacks, &m_Transients));
        if (const auto* error = std::get_if<rg::CaptureDiagnostic>(&recorded))
        {
            return *error;
        }
        if (auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            publication.status = ExecutionUnknown(*error) ? SceneSubmitStatus::ExecutionUnknown
                                                          : SceneSubmitStatus::Cancelled;
            return std::move(*error);
        }
        auto& batch = std::get<rg::ExecutionBatch>(recorded);
        const auto cancel = [&](const rhi::RhiError& cause) -> SceneGpuResult<SceneV1>
        {
            if (auto error = batch.Cancel())
            {
                publication.status = SceneSubmitStatus::ExecutionUnknown;
                return std::move(*error);
            }
            return cause;
        };
        if (const auto& error = batch.GetRecordingError())
        {
            return cancel(*error);
        }
        const auto& commands = batch.GetRunRecord().commands;
        const auto clearCount = std::ranges::count(commands, kClear, &rg::RecordedCommand::name);
        const auto scatterCount =
            std::ranges::count(commands, kScatter, &rg::RecordedCommand::name);
        auto submitted = batch.Submit();
        if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submitted))
        {
            return cancel(rejected->error);
        }
        if (auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            if (ExecutionUnknown(*error))
            {
                publication.status = SceneSubmitStatus::ExecutionUnknown;
                return std::move(*error);
            }
            return cancel(*error);
        }
        auto& result = std::get<rg::SubmittedGraph>(submitted);
        publication.status = SceneSubmitStatus::Submitted;
        publication.point = result.point;
        m_LastPublication = result.point;
        m_Initialized = true;
        return SceneV1{result.point,
                       update.revision,
                       sequence,
                       uploads,
                       frame.scatter.uploadBytes,
                       static_cast<size_t>(clearCount),
                       static_cast<size_t>(scatterCount),
                       std::move(frameGraph.readbackBuffers),
                       std::move(result.readbacks),
                       std::move(result.captures)};
    }
}
