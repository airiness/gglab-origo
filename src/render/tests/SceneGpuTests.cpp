#include <origo/render/test/FixedWorkFixture.h>
#include "DetailedWorkTests.h"
#include "FrustumTests.h"
#include "GeometryProbe.h"
#include "SceneGpu.h"
#include "SceneShaderTarget.h"
#include "consumer/GeometryFixture.h"
#include "consumer/SceneTestSupport.h"
#include "shaders/TableReadbackLayout.h"

#include <SceneTestShaders/ProbeGeometry.h>
#include <SceneTestShaders/ReadSceneTableWords.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/shader/ShaderContainerWriter.h>

#ifdef ORIGO_SCENE_FAKE_TESTS
#include <origo/rhi/test/TestDevice.h>
#endif

#include <algorithm>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <numeric>

namespace
{
    namespace rg = origo::rendergraph;
    namespace rhi = origo::rhi;
    namespace shader = origo::shader;
    using namespace origo::render;
    using namespace origo::render::detail;

    using rhi::tests::Check;
    using UploadSlots = std::array<std::vector<uint32_t>, kSceneTables.size()>;

    struct CheckedSubmission : SceneSubmission
    {
        UploadSlots slots;
        std::vector<SceneScatterBatch> batches;
    };

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        return std::visit(
            [](auto&& value) -> T
            {
                using Value = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<Value, T>)
                {
                    return std::move(value);
                }
                else if constexpr (std::is_same_v<Value, rhi::RhiError>)
                {
                    throw std::runtime_error(rhi::FormatError(value));
                }
                else if constexpr (std::is_same_v<Value, rg::SubmitNotEnqueued>)
                {
                    throw std::runtime_error(rhi::FormatError(value.error));
                }
                else if constexpr (std::is_same_v<Value, rg::GraphDiagnostic>)
                {
                    throw std::runtime_error(std::format("graph diagnostic {}, pass {}",
                                                         static_cast<int>(value.code),
                                                         value.pass.value_or(size_t(-1))));
                }
                else if constexpr (std::is_same_v<Value, SceneResidencyError>)
                {
                    throw std::runtime_error(std::format("residency failure {}, slot {}",
                                                         static_cast<int>(value.reason),
                                                         value.geometry.GetSlot()));
                }
                else if constexpr (std::is_same_v<Value, SceneDescriptorCapacityError>)
                {
                    throw std::runtime_error(std::format("{} descriptors required, {} available",
                                                         value.required, value.capacity));
                }
                else if constexpr (std::is_same_v<Value, SceneError>)
                {
                    throw std::runtime_error(std::format(
                        "{}: {} ({})", value.operation, value.field, static_cast<int>(value.kind)));
                }
                else if constexpr (std::is_same_v<Value, rg::CaptureDiagnostic>)
                {
                    throw std::runtime_error(std::format("capture diagnostic {}, request {}",
                                                         static_cast<int>(value.code),
                                                         value.request));
                }
                else
                {
                    throw std::runtime_error(std::format("scene storage rejected {} entries for {}",
                                                         value.requestedEntries,
                                                         DescribeSceneTable(value.table).name));
                }
            },
            std::move(result));
    }

    template <typename... Results>
    bool HasSceneError(const std::variant<Results...>& result, SceneErrorKind kind)
    {
        const auto* error = std::get_if<SceneError>(&result);
        return error && error->kind == kind;
    }

    void CheckWork(SceneGpuStatus result)
    {
        static_cast<void>(Take(std::move(result)));
    }

    void Wait(rhi::Device& device, rhi::SyncPoint point)
    {
        origo::core::Require(Take(device.GetGraphicsQueue().Wait(point, 5'000'000'000)) ==
                                 rhi::CompletionStatus::Completed,
                             "Timed out waiting for scene readback");
    }

    std::vector<std::byte> Load(const std::filesystem::path& path)
    {
        auto loaded = origo::core::ReadBinaryFile(path);
        if (auto* bytes = std::get_if<std::vector<std::byte>>(&loaded); bytes && !bytes->empty())
        {
            return std::move(*bytes);
        }
        const auto* error = std::get_if<origo::core::BinaryFileError>(&loaded);
        const char* message = error && *error == origo::core::BinaryFileError::Read
                                  ? "Could not load "
                                  : "Missing scene shader artifact ";
        throw std::runtime_error(message + path.string());
    }

    using SceneTestAbi::TableWords;

    rhi::OwnedComputePipeline CreateTableReader(rhi::Device& device,
                                                std::span<const std::byte> bytes, bool vulkan)
    {
        namespace ids = shader::ids::SceneTestShaders::ReadSceneTableWords;
        const auto opened = shader::ShaderContainer::Open(bytes);
        origo::core::Require(std::holds_alternative<shader::ShaderContainer>(opened),
                             "Invalid test table reader shader container");
        const auto entry = std::get<shader::ShaderContainer>(opened).FindEntry(
            {ids::kProgramId, ids::kLayoutSignature},
            {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
             vulkan ? shader::BindingStrategy::VulkanMutableV1
                    : shader::BindingStrategy::D3d12DirectV1,
             ids::kDefaultVariantId, shader::ShaderStage::Compute});
        const auto* program = std::get_if<shader::ShaderEntry>(&entry);
        origo::core::Require(program && MatchesSceneTableGroup(program->threadGroupSize),
                             "Invalid test table reader shader entry");
        return Take(device.CreateComputePipeline(
            {{rhi::ShaderStage::Compute,
              vulkan ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
              device.GetBindlessInfo()->strategy, program->entryPoint, program->bytecode, 0,
              sizeof(TableWords)},
             program->threadGroupSize}));
    }

    SceneAbi::ProbeResult ReadProbe(rhi::Device& device, const SceneSubmission& sceneSubmission,
                                    size_t probe)
    {
        const auto& read = sceneSubmission.data->readbacks.probes.at(probe);
        origo::core::Require(read.record.has_value(), "Missing probe readback");
        const auto mapping = Take(device.MapReadback(read.buffer.GetHandle(), *read.record));
        const auto bytes = mapping.GetBytes();
        SceneAbi::ProbeResult result;
        origo::core::Require(bytes.size() == sizeof(result), "Incorrect probe readback byte size");
        std::memcpy(&result, bytes.data(), sizeof(result));
        return result;
    }

    void CheckProbe(const SceneAbi::ProbeResult& actual, const SceneAbi::ProbeResult& expected)
    {
        if (std::memcmp(&actual, &expected, sizeof(actual)) != 0)
        {
            const auto a = origo::core::Bytes(actual);
            const auto e = origo::core::Bytes(expected);
            const auto difference = std::ranges::mismatch(a, e);
            throw std::runtime_error(
                std::format("probe instance {} map base {} revision {} scene submission {} "
                            "differs at byte {}: actual {} expected {}",
                            expected.instanceSlot, expected.materialMapBase, expected.revisionLow,
                            expected.serialLow, difference.in1 - a.begin(),
                            std::to_integer<unsigned>(*difference.in1),
                            std::to_integer<unsigned>(*difference.in2)));
        }
    }

    SceneAbi::ProbeResult EmptyProbe(const SceneSubmission& sceneSubmission)
    {
        return {.revisionLow = static_cast<uint32_t>(sceneSubmission.revision),
                .revisionHigh = static_cast<uint32_t>(sceneSubmission.revision >> 32),
                .serialLow = static_cast<uint32_t>(sceneSubmission.sequence),
                .serialHigh = static_cast<uint32_t>(sceneSubmission.sequence >> 32)};
    }

    void Report(std::string_view label, const SceneSubmission& sceneSubmission,
                const UploadSlots& slots = {})
    {
        std::cout << std::format("{}: sceneSubmission={} point={} revision={} clear={} scatter={} "
                                 "uploads=[{},{},{},{}] bytes={} probes={}\n",
                                 label, sceneSubmission.sequence, sceneSubmission.point.GetValue(),
                                 sceneSubmission.revision, sceneSubmission.clearDispatches,
                                 sceneSubmission.scatterDispatches, sceneSubmission.uploads[0],
                                 sceneSubmission.uploads[1], sceneSubmission.uploads[2],
                                 sceneSubmission.uploads[3], sceneSubmission.uploadBytes,
                                 sceneSubmission.data->readbacks.probes.size());
        for (size_t table = 0; table < kSceneTables.size(); ++table)
        {
            std::cout << "  " << DescribeSceneTable(kSceneTables[table]).name << " targets:";
            for (const auto slot : slots[table])
            {
                std::cout << ' ' << slot;
            }
            std::cout << '\n';
        }
    }
}

namespace origo::render::detail
{
    struct SceneGpuTestAccess
    {
        static void CheckSequenceCarry(rhi::Device& device, const SceneShaderArtifacts& shaders)
        {
            // Separate graphs with synthetic roots, no session publication or counter mutation.
            constexpr SceneDesc desc{1, 1, 1, 1};
            auto scene = Take(RenderScene::Create(desc));
            auto gpu = Take(SceneGpu::Create(scene, device, shaders, 1024));
            const auto limits = *device.GetBindlessInfo();
            for (const auto sequence : {0xffffffffull, 0x100000000ull})
            {
                SceneGpu::FrameGraph frame(*gpu);
                gpu->AddClears(frame);
                const SceneViewDesc view{.extent = {16, 16}};
                auto& prepared = frame.view.emplace(view, frame.versions);
                Take(prepared.Prepare(device, frame.graph, frame.imports, frame.views,
                                      gpu->m_Frames->GetTables(), 0, sequence, 0, true));
                GeometryWork work{
                    .compact = gpu->GetCompactWork(), .request = {.capacity = 0}, .readback = true};
                work.plan = std::get<GeometryWorkPlan>(
                    work.Plan(desc,
                              {.maxStorageRangeBytes = limits.maxStorageRangeBytes,
                               .storageOffsetAlignmentBytes = limits.storageOffsetAlignmentBytes,
                               .maxDispatchGroupsX = device.GetMaxDispatchGroups()[0]},
                              device.GetMaxBufferSize()));
                Check(work.AddPasses(frame.graph, frame.imports, frame.passes, frame.copies, device,
                                     prepared, std::nullopt));
                const auto plan = Take(frame.graph.Compile());
                auto batch =
                    Take(rg::RecordOffscreen(plan, device, frame.imports,
                                             frame.passes.GetCallbacks(), gpu->m_Transients.get()));
                if (const auto error = batch.GetRecordingError())
                {
                    Check(batch.Cancel());
                    Check(error);
                }
                auto submission = batch.Submit();
                if (std::holds_alternative<rg::SubmitNotEnqueued>(submission))
                {
                    Check(batch.Cancel());
                }
                const auto result = Take(std::move(submission));
                Wait(device, result.point);
                auto& reads = frame.copies.destinations;
                core::Require(!reads.Route(result.readbacks) && result.readbacks.size() == 3,
                              "Missing synthetic statistics copies");
                const auto& read = reads.work.diagnostics.value();
                const auto mapping =
                    Take(device.MapReadback(read.buffer.GetHandle(), read.record.value()));
                SceneAbi::WorkDiagnostics diagnostics{};
                core::Require(mapping.GetBytes().size() == sizeof(diagnostics),
                              "Short diagnostic copy");
                std::memcpy(&diagnostics, mapping.GetBytes().data(), sizeof(diagnostics));
                const auto low = diagnostics.observedSequenceLow;
                const auto high = diagnostics.observedSequenceHigh;
                const auto observed = low | (uint64_t{high} << 32);
                std::cout << "Synthetic GPU root sequence=" << sequence << " low/high=" << low
                          << '/' << high << " observed=" << observed
                          << " point=" << result.point.GetValue() << '\n';
                core::Require(low == static_cast<uint32_t>(sequence) && high == sequence >> 32 &&
                                  observed == sequence,
                              "GPU sequence carry mismatch");
            }
        }

        static auto CreateCopyable(RenderScene& scene, rhi::Device& device,
                                   const SceneShaderArtifacts& artifacts)
        {
            using enum rhi::BufferUsage;
            return SceneGpu::Create(scene, device, artifacts,
                                    ShaderRead | ShaderReadWrite | CopySource | CopyDestination);
        }

        static rg::BufferVersion ReadWords(rg::Graph& graph,
                                           std::vector<rg::PassCallback>& callbacks,
                                           rg::BufferVersion input, rhi::BufferRange range,
                                           rhi::ComputePipelineHandle reader)
        {
            constexpr rg::AccessUse srv{rg::Usage::ShaderResource,
                                        rhi::PipelineStage::ComputeShader};
            constexpr rg::AccessUse uav{rg::Usage::StructuredUav,
                                        rhi::PipelineStage::ComputeShader};
            const auto pass = graph.AddPass("Read scene table words", rg::PassKind::Compute);
            const auto output =
                graph.Write(pass,
                            graph.CreateBuffer(
                                "Scene table word output",
                                {range.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                 rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource}),
                            uav, range, rg::WriteCoverage::FullOverwrite);
            const std::array bindings{
                rg::ViewBinding{graph.Read(pass, input, srv, range),
                                rhi::DescriptorKind::StructuredBufferSrv,
                                offsetof(TableWords, source), range, sizeof(uint32_t)},
                rg::ViewBinding{output.token, rhi::DescriptorKind::StructuredBufferUav,
                                offsetof(TableWords, destination), range, sizeof(uint32_t)}};
            callbacks.push_back(
                {pass, rg::ComputeCallback{
                           [reader, bindings,
                            words = static_cast<uint32_t>(range.sizeBytes / sizeof(uint32_t))](
                               rg::ComputeContext& context)
                           {
                               const TableWords push{.wordCount = words};
                               static_cast<void>(context.Dispatch(
                                   reader, {PlanSceneDispatch(words).groupsX, 1, 1},
                                   {.push = core::Bytes(push), .views = bindings},
                                   "Read scene table words"));
                           }}});
            return output.version;
        }

        // Verify every byte of the actual resident tables, including shader ABI padding and
        // the last record of the partial initialization group.
        static void CheckTableBytes(SceneGpu& gpu, rhi::ComputePipelineHandle reader,
                                    std::string_view label, std::byte expected, bool seed = false,
                                    size_t tableCount = kSceneTables.size())
        {
            auto& device = gpu.m_Device;
            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
            auto versions = gpu.ImportTables(graph, imports);
            struct Buffer
            {
                Buffer(rhi::Device& device, const rhi::BufferDesc& desc)
                    : owned(Take(device.CreateBuffer(desc))), state(owned.GetHandle())
                {
                }
                rhi::OwnedBuffer owned;
                rg::ImportedResource state;
            };
            std::deque<Buffer> buffers;
            const auto import = [&](const rhi::BufferDesc& desc, std::span<const std::byte> bytes)
            {
                auto& buffer = buffers.emplace_back(device, desc);
                if (!bytes.empty())
                {
                    Check(buffer.state.WriteBuffer(device, 0, bytes));
                }
                const auto version = graph.ImportBuffer(desc.debugName, buffer.owned.GetHandle(),
                                                        desc, buffer.state.GetSnapshot());
                rg::AddImportBinding(imports, {version.GetResourceIndex(), buffer.state});
                return version;
            };
            const auto copy = [&](const char* name, rg::BufferVersion source,
                                  rg::BufferVersion dest, rhi::BufferRange range)
            {
                const auto pass = graph.AddPass(name, rg::PassKind::Copy);
                const auto read = graph.Read(pass, source, {rg::Usage::CopySource}, range);
                const auto write = graph.Write(pass, dest, {rg::Usage::CopyDestination}, range,
                                               rg::WriteCoverage::FullOverwrite);
                callbacks.push_back(
                    {pass, rg::CopyCallback{[=](rg::CopyContext& context)
                                            {
                                                static_cast<void>(context.CopyBuffer(
                                                    read, write.token, {0, 0, range.sizeBytes}));
                                            }}});
                return write.version;
            };
            for (size_t i = 0; i < tableCount; ++i)
            {
                const auto range = gpu.m_Tables[i]->srv.GetRange();
                if (seed)
                {
                    const std::vector<std::byte> pattern(static_cast<size_t>(range.sizeBytes),
                                                         expected);
                    const auto upload = import({range.sizeBytes, rhi::MemoryUsage::Dynamic,
                                                rhi::BufferUsage::CopySource, "Seed pattern"},
                                               pattern);
                    versions[i] = copy("Seed resident scene table", upload, versions[i], range);
                }

                const auto output = ReadWords(graph, callbacks, versions[i], range, reader);
                const auto host = import({range.sizeBytes, rhi::MemoryUsage::Readback,
                                          rhi::BufferUsage::CopyDestination, "Table readback"},
                                         {});
                graph.Export(copy("Copy scene table words", output, host, range),
                             {rg::Usage::HostRead}, range);
            }
            const auto plan = Take(graph.Compile());
            auto batch =
                Take(rg::RecordOffscreen(plan, device, imports, callbacks, gpu.m_Transients.get()));
            if (const auto error = batch.GetRecordingError())
            {
                Check(batch.Cancel());
                Check(error);
            }
            auto submission = batch.Submit();
            if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submission))
            {
                Check(batch.Cancel());
                Check(rejected->error);
            }
            if (const auto* fault = std::get_if<rhi::RhiError>(&submission))
            {
                if (fault->kind != rhi::RhiErrorKind::DeviceLost &&
                    fault->kind != rhi::RhiErrorKind::ExecutionUnknown)
                {
                    Check(batch.Cancel());
                }
                Check(*fault);
            }
            const auto& result = std::get<rg::SubmittedGraph>(submission);
            Wait(device, result.point);
            origo::core::Require(result.readbacks.size() == tableCount,
                                 "Expected a readback per table");
            for (size_t i = 0; i < result.readbacks.size(); ++i)
            {
                const auto& read = result.readbacks[i];
                const auto mapping = Take(device.MapReadback(read.buffer, read.record));
                const auto bytes = mapping.GetBytes();
                const auto name = DescribeSceneTable(kSceneTables[i]).name;
                origo::core::Require(bytes.size() == gpu.m_Tables[i]->desc.sizeBytes,
                                     "Table readback size differs");
                const auto mismatch =
                    std::ranges::find_if(bytes, [expected](std::byte b) { return b != expected; });
                origo::core::Require(mismatch == bytes.end(),
                                     std::format("Table pattern: {} differs at byte {}", name,
                                                 mismatch - bytes.begin()));
                std::cout << std::format("{}: {} all {} bytes = {:02X}\n", label, name,
                                         bytes.size(), std::to_integer<unsigned>(expected));
            }
        }

        static auto RecordClearCapture(SceneGpu& gpu, std::span<const SceneProbeQuery> queries,
                                       rg::CapturePool& pool)
        {
            auto work = Take(gpu.PrepareSceneSubmission(queries));
            CheckWork(work->Build());
            const auto& frame = *work->m_Graph;
            std::vector<rg::CaptureRequest> requests;
            for (size_t i = 0; i < frame.clears.size(); ++i)
            {
                requests.push_back(
                    {frame.clears[i].value(), rg::PassBoundary::After, frame.views[i].GetRange()});
            }
            CheckWork(work->Record(&pool, requests));
            return work;
        }

        static auto PrepareView(SceneGpu& gpu)
        {
            const SceneViewDesc view{.extent = {32, 32}};
            return Take(gpu.PrepareSceneSubmission({}, SceneGpuView{view}));
        }

        static SceneGpuStatus RecordInspection(SceneGpu::Work& work, rg::CapturePool& pool,
                                               const test::GeometryProbe& probe)
        {
            std::unique_ptr<SceneGpu::FrameGraph> frame;
            CheckWork(work.Assemble(frame));
            const std::array requests{probe.AddPass(frame->graph, frame->passes,
                                                    frame->view.value(),
                                                    frame->geometry->GetSource().value())};
            auto status = work.Compile(std::move(frame));
            if (!std::holds_alternative<std::monostate>(status))
            {
                return status;
            }
            return work.Record(&pool, requests);
        }

        static const rg::ImportSnapshot& GeometryState(const SceneGpu& gpu)
        {
            return gpu.m_Geometry->m_Buffer->state.GetSnapshot();
        }

        static bool HasBuffer(const SceneGpu& gpu) { return gpu.m_Geometry->m_Buffer != nullptr; }

        static void CheckGeometryBarrier(const SceneGpu::Work& work, bool compute)
        {
            const auto& resources = work.m_Plan->GetResources();
            const auto geometry =
                std::ranges::find(resources, "Scene geometry", &rg::PlannedResource::name);
            const auto id = static_cast<size_t>(geometry - resources.begin());
            using Stage = rhi::PipelineStage;
            const auto expected =
                compute ? Stage::ComputeShader | Stage::VertexShader : Stage::VertexShader;
            auto stages = Stage::None;
            for (const auto& barrier : work.GetSynchronization()->barriers)
            {
                if (barrier.resource == id && barrier.destination.access == rhi::Access::CopyWrite)
                {
                    stages = stages | barrier.source.stage;
                }
            }
            core::Require((stages & (Stage::VertexShader | Stage::ComputeShader)) == expected,
                          "Partial upload must wait for actual submitted readers");
        }

        static void CheckMissingVisibility(SceneGpu& gpu)
        {
            using Stage = rhi::PipelineStage;
            const auto& buffer = *gpu.m_Geometry->m_Buffer;
            auto snapshot = GeometryState(gpu);
            for (auto& range : snapshot.ranges)
            {
                for (auto& visibility : range.gpu->visible)
                {
                    visibility.stage = Stage::VertexShader;
                }
            }
            rg::ImportedResource narrow(buffer.owner.GetHandle(), snapshot,
                                        buffer.state.GetLastUse());
            rg::Graph graph;
            const auto input =
                graph.ImportBuffer("Vertex only", buffer.owner.GetHandle(), buffer.desc, snapshot);
            const auto pass = graph.AddPass("New compute reader", rg::PassKind::Compute);
            static_cast<void>(graph.Read(pass, input,
                                         {rg::Usage::ShaderResource, Stage::ComputeShader},
                                         rhi::BufferRange{0, buffer.desc.sizeBytes}));
            const auto plan = Take(graph.Compile());
            const auto sync = rg::PlanSynchronization(plan);
            const auto* issue = std::get_if<rg::GraphDiagnostic>(&sync);
            const std::array imports{rg::ImportBinding{input.GetResourceIndex(), narrow}};
            const auto recorded = rg::RecordOffscreen(plan, gpu.m_Device, imports, {});
            const auto* error = std::get_if<rhi::RhiError>(&recorded);
            core::Require(issue && issue->code == rg::DiagnosticCode::MissingVisibility &&
                              issue->missingScope &&
                              issue->missingScope->stage == Stage::ComputeShader && error &&
                              error->message.find("Compute") != std::string::npos,
                          "A compute read requires visibility beyond the prior vertex reader");
        }

        // Prefill with nonzero data so observing
        // zero in every untouched byte cannot pass on a freshly zeroed allocation.
        static std::vector<std::byte> TransferStorage(SceneGpu& gpu, bool seed,
                                                      rhi::ComputePipelineHandle reader)
        {
            auto& store = *gpu.m_Geometry;
            auto& device = gpu.m_Device;
            const auto size = store.m_Buffer->desc.sizeBytes;
            using enum rhi::BufferUsage;
            const rhi::BufferDesc desc{size,
                                       seed ? rhi::MemoryUsage::Upload : rhi::MemoryUsage::Readback,
                                       seed ? CopySource : CopyDestination, "Geometry transfer"};
            SceneGeometry::Buffer host(desc, Take(device.CreateBuffer(desc)));
            if (seed)
            {
                Check(host.state.WriteBuffer(device, 0,
                                             std::vector<std::byte>(size, std::byte{0xa5})));
            }
            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            const auto data = store.m_Buffer->Import(graph, imports);
            const auto cpu = host.Import(graph, imports);
            std::vector<rg::PassCallback> callbacks;
            const rhi::BufferRange range{0, size};
            const auto source = seed ? cpu : ReadWords(graph, callbacks, data, range, reader);
            const auto pass = graph.AddPass("Copy geometry bytes", rg::PassKind::Copy);
            const auto input = graph.Read(pass, source, {rg::Usage::CopySource}, range);
            const auto output = graph.Write(pass, seed ? data : cpu, {rg::Usage::CopyDestination},
                                            range, rg::WriteCoverage::FullOverwrite);
            callbacks.push_back({pass, rg::CopyCallback{[=](rg::CopyContext& context)
                                                        {
                                                            static_cast<void>(context.CopyBuffer(
                                                                input, output.token, {0, 0, size}));
                                                        }}});
            if (!seed)
            {
                graph.Export(output.version, {rg::Usage::HostRead}, range);
            }
            const auto plan = Take(graph.Compile());
            auto batch =
                Take(rg::RecordOffscreen(plan, device, imports, callbacks, gpu.m_Transients.get()));
            Check(batch.GetRecordingError());
            const auto result = Take(batch.Submit());
            Wait(device, result.point);
            if (seed)
            {
                return {};
            }
            const auto& read = result.readbacks.at(0);
            const auto mapped = Take(device.MapReadback(read.buffer, read.record));
            const auto bytes = mapped.GetBytes();
            return {bytes.begin(), bytes.end()};
        }

        static void Dump(const SceneGpu::Work& work)
        {
            std::cout << rg::DumpGraph(work.m_Plan.value()) << '\n';
        }

        static const auto& ScatterBatches(const SceneGpu::Work& work)
        {
            return work.m_Frame->scatter.batches;
        }

        static const FrozenSceneUpdate& Frozen(const SceneGpu::Work& work)
        {
            return work.m_Candidate->Get();
        }

        static auto StateRevisions(const SceneGpu& gpu)
        {
            std::array<uint64_t, kSceneTables.size()> revisions{};
            for (size_t i = 0; i < revisions.size(); ++i)
            {
                revisions[i] = gpu.m_Tables[i]->imported.GetSnapshot().stateRevision;
            }
            return revisions;
        }

        static void ReportTableDescriptors(const SceneGpu& gpu)
        {
            std::cout << "  resident SRV indices:";
            for (const auto& table : gpu.m_Tables)
            {
                std::cout << ' ' << table->srv.GetIndex().GetValue();
            }
            std::cout << '\n';
        }
    };
}

namespace
{
    void CheckFirstClear(rhi::Device& device, const SceneShaderArtifacts& artifacts,
                         rhi::ComputePipelineHandle reader)
    {
        auto scene = Take(RenderScene::Create({65, 65, 65, 65}));
        const auto gpu = Take(SceneGpuTestAccess::CreateCopyable(scene, device, artifacts));
        SceneGpuTestAccess::CheckTableBytes(*gpu, reader, "Prefill", std::byte{0xa5}, true);
        const std::array queries{SceneProbeQuery{0, 0}, SceneProbeQuery{64, 0}};
        constexpr std::array sizes{
            65 * sizeof(SceneAbi::InstanceRecord), 65 * sizeof(SceneAbi::GeometryRecord),
            65 * sizeof(SceneAbi::MaterialRecord), 65 * sizeof(SceneAbi::MaterialMapRecord)};
        rg::CapturePool pool(device, {sizes.size(), sizes[0] + sizes[1] + sizes[2] + sizes[3]});
        origo::core::Require(HasSceneError(gpu->PrepareRead(queries), SceneErrorKind::InvalidScene),
                             "Uninitialized scene must have no readable publication");
        auto cancelled = SceneGpuTestAccess::RecordClearCapture(*gpu, queries, pool);
        Check(cancelled->Cancel());
        origo::core::Require(HasSceneError(gpu->PrepareRead(queries), SceneErrorKind::InvalidScene),
                             "Cancelling first scene submission must leave the scene unpublished");
        SceneGpuTestAccess::CheckTableBytes(*gpu, reader, "After cancelled first scene submission",
                                            std::byte{0xa5});
        auto rebuilt = SceneGpuTestAccess::RecordClearCapture(*gpu, queries, pool);
        auto first = Take(rebuilt->Submit());
        Wait(device, first.point);
        origo::core::Require(first.sequence == 1 && first.revision == 0 &&
                                 first.clearDispatches == 4 && first.scatterDispatches == 0 &&
                                 first.uploadBytes == 0,
                             "An empty first scene submission must still clear all four tables");
        for (size_t i = 0; i < queries.size(); ++i)
        {
            CheckProbe(ReadProbe(device, first, i), EmptyProbe(first));
        }
        origo::core::Require(first.data->captures.size() == sizes.size(),
                             "Expected four cleared table captures");
        for (size_t i = 0; i < sizes.size(); ++i)
        {
            const auto captured = Take(first.data->captures[i].Read());
            const auto name = DescribeSceneTable(kSceneTables[i]).name;
            origo::core::Require(captured.bytes.size() == sizes[i],
                                 "Cleared table readback size differs");
            const auto mismatch = std::ranges::find_if(captured.bytes, [](std::byte value)
                                                       { return value != std::byte{0}; });
            origo::core::Require(mismatch == captured.bytes.end(),
                                 std::format("Clear: {} differs at byte {}", name,
                                             mismatch - captured.bytes.begin()));
            std::cout << std::format("First clear: {} all {} bytes, entries 0 through 64\n", name,
                                     captured.bytes.size());
        }
        Report("Empty first scene submission", first);
        SceneGpuTestAccess::CheckTableBytes(*gpu, reader, "First clear compute read", std::byte{0});
        const auto unchanged = Take(gpu->Publish(queries));
        Wait(device, unchanged.point);
        origo::core::Require(unchanged.clearDispatches == 0 && unchanged.scatterDispatches == 0 &&
                                 unchanged.revision == first.revision && unchanged.sequence == 2,
                             "Empty published tables must not be cleared again");
        CheckProbe(ReadProbe(device, unchanged, 1), EmptyProbe(unchanged));
    }

    using Float4 = decltype(SceneAbi::ProbeResult::baseColor);
    constexpr Float4 kRed{{1, 0, 0, 1}};
    constexpr Float4 kGreen{{0, 1, 0, 1}};
    constexpr Float4 kBlue{{0, 0, 1, 1}};
    constexpr Float4 kYellow{{1, 1, 0, 1}};
    constexpr Float4 kPoint{{1, 2, 3, 1}};

    void CheckEdit(const std::optional<SceneError>& error)
    {
        if (error)
        {
            throw std::runtime_error(std::format("{}: {} ({})", error->operation, error->field,
                                                 static_cast<int>(error->kind)));
        }
    }

    GeometryId CreateCube(RenderScene& scene, MaterialId material, float size)
    {
        auto data = test::Cube();
        for (auto& position : data.positions)
        {
            position *= size;
        }
        const auto faces = test::Faces(material);
        return Take(scene.CreateGeometry({24, 12, glm::vec3(-size), glm::vec3(size), faces},
                                         {data.positions, data.triangleIndices, data.normals}));
    }

    rhi::OwnedComputePipeline CreateGeometryReader(rhi::Device& device,
                                                   std::span<const std::byte> bytes)
    {
        namespace ids = shader::ids::SceneTestShaders::ProbeGeometry;
        const auto target = GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
        const auto container =
            std::get<shader::ShaderContainer>(shader::ShaderContainer::Open(bytes));
        const auto entry = std::get<shader::ShaderEntry>(container.FindEntry(
            {ids::kProgramId, ids::kLayoutSignature},
            target.MakeKey(ids::kDefaultVariantId, shader::ShaderStage::Compute)));
        return Take(device.CreateComputePipeline(
            {target.DescribeStage(entry, sizeof(SceneAbi::SceneViewConstants),
                                  sizeof(SceneTestAbi::GeometryProbeIndices)),
             entry.threadGroupSize}));
    }

    void CheckCorner(SceneSubmission& submission, uint32_t base, float size, uint32_t material)
    {
        origo::core::Require(submission.data->captures.size() == 1, "Expected one geometry result");
        const auto capture = Take(submission.data->captures.front().Read());
        SceneTestAbi::GeometryProbeResult result{};
        origo::core::Require(capture.bytes.size() == sizeof(result), "Wrong geometry probe length");
        std::memcpy(&result, capture.bytes.data(), sizeof(result));
        origo::core::Require(result.status == SceneTestAbi::kSuccess,
                             std::format("Geometry probe failed at load {}", result.status));
        const auto& address = result.address;
        const auto input = test::Cube();
        const auto corner = input.triangleIndices[26];
        const auto position = input.positions[corner] * size;
        const auto normal = input.normals[corner];
        origo::core::Require(
            address.generation == 1 && address.blockBaseBytes == base &&
                address.blockBytes == 768 && address.flags == 3 &&
                address.positionOffsetBytes == 0 && address.indexOffsetBytes == 288 &&
                address.normalOffsetBytes == 432 && address.sectionOffsetBytes == 720 &&
                result.firstTriangle == 8 && result.triangleCount == 2 &&
                result.materialSlot == material && result.materialGeneration == 1 &&
                result.index0 == input.triangleIndices[24] &&
                result.index1 == input.triangleIndices[25] && result.index2 == corner &&
                std::ranges::equal(result.position.components,
                                   std::array{position.x, position.y, position.z, 1.0f}) &&
                std::ranges::equal(result.normal.components,
                                   std::array{normal.x, normal.y, normal.z, 0.0f}) &&
                std::ranges::equal(result.baseColor.components,
                                   std::array{static_cast<float>(material), 0.0f, 0.0f, 1.0f}),
            "GPU geometry directory, topology, material or vertex mismatch");
        std::cout << std::format("Geometry probe base {} section 4 index {} material {} size {}\n",
                                 base, corner, material, size);
    }

    void CheckSharedGeometry(rhi::Device& device, const SceneShaderArtifacts& artifacts,
                             rhi::ComputePipelineHandle pipeline, rhi::ComputePipelineHandle words,
                             bool cancelReader)
    {
        using origo::core::Require;
        using Access = SceneGpuTestAccess;
        using Stage = rhi::PipelineStage;
        // 128 directory entries place the first block at byte 4096. Split initialization
        // into six full groups and a one-record tail, with untouched bytes on both sides.
        auto scene = Take(RenderScene::Create({2, 128, 6, 24}));
        std::array<MaterialId, 6> materials;
        for (uint32_t i = 0; i < materials.size(); ++i)
        {
            materials[i] = Take(scene.CreateMaterial({{float(i), 0, 0, 1}}));
        }
        const auto a = CreateCube(scene, materials[3], 0.7f);
        const auto amber = test::MakeInstance(scene, a);
        const std::array overrides{MaterialOverride{4, materials[5]}};
        const auto echo =
            Take(scene.CreateInstance({.geometry = a, .materialOverrides = overrides}));
        const auto gpu =
            Take(SceneGpu::Create(scene, device, artifacts, 6160, {.maxClearGroupsX = 1}));
        const auto published = Take(gpu->Publish({}));
        Wait(device, published.point);
        Require(!Access::HasBuffer(*gpu), "Metadata publication allocated geometry");
        const auto cancelled = Access::PrepareView(*gpu);
        CheckWork(cancelled->Record());
        Check(cancelled->Cancel());
        // Cancellation leaves the real allocation available, but does not initialize it.
        Require(Access::HasBuffer(*gpu), "The first view did not allocate geometry");
        Access::TransferStorage(*gpu, true, words);
        const auto first = Access::PrepareView(*gpu);
        CheckWork(first->Record());
        auto initial = Take(first->Submit());
        Wait(device, initial.point);
        initial.color.reset();
        Require(initial.revision == published.revision && !initial.uploadBytes &&
                    initial.sequence == published.sequence + 1 &&
                    initial.raster.geometryUploads == 1 &&
                    initial.raster.geometryClearDispatches == 7 &&
                    initial.raster.geometryClearBytes == 6160 &&
                    initial.raster.geometryUploadBytes == 720 &&
                    initial.raster.geometrySectionBytes == 48 &&
                    initial.raster.geometryDirectoryBytes == 32 && initial.raster.draws == 12,
                "First accepted view did not fully initialize one shared block");
        const auto before = Access::GeometryState(*gpu);
        const auto& history = *before.ranges.front().gpu;
        Require(history.readers.size() == 1 && history.readers[0].stage == Stage::VertexShader &&
                    history.visible.size() == 1 &&
                    history.visible[0].stage == (Stage::VertexShader | Stage::ComputeShader),
                "First upload did not cover both shader stages");
        Access::CheckMissingVisibility(*gpu);
        rg::CapturePool pool(device, {2, 2 * sizeof(SceneTestAbi::GeometryProbeResult)});
        const auto inspect = [&](InstanceId instance)
        {
            auto work = Access::PrepareView(*gpu);
            CheckWork(Access::RecordInspection(*work, pool, {pipeline, {instance.GetSlot(), 4}}));
            return work;
        };
        const auto second = inspect(echo);
        if (cancelReader)
        {
            Check(second->Cancel());
            Require(Access::GeometryState(*gpu) == before,
                    "Cancelled compute read changed history");
        }
        else
        {
            auto read = Take(second->Submit());
            Wait(device, read.point);
            CheckCorner(read, 4096, 0.7f, 5);
            const auto& after = Access::GeometryState(*gpu);
            Require(!read.uploadBytes && !read.raster.geometryUploads &&
                        !read.raster.geometryClearBytes &&
                        after.stateRevision == before.stateRevision + 1 &&
                        after.ranges.front().contentRevision ==
                            before.ranges.front().contentRevision,
                    "Read-only geometry changed the stored content");
        }

        const auto b = CreateCube(scene, materials[3], 1.4f);
        CheckEdit(scene.SetInstanceGeometry(amber, b));
        const auto third = inspect(amber);
        Access::CheckGeometryBarrier(*third, !cancelReader);
        auto updated = Take(third->Submit());
        Wait(device, updated.point);
        updated.color.reset();
        CheckCorner(updated, 4864, 1.4f, 3);
        Require(updated.raster.geometryUploads == 1 && !updated.raster.geometryClearBytes,
                "Updating a second slot must preserve the first allocation");
        auto unchanged = Take(inspect(echo)->Submit());
        Wait(device, unchanged.point);
        unchanged.color.reset();
        CheckCorner(unchanged, 4096, 0.7f, 5);
        const auto bytes = Access::TransferStorage(*gpu, false, words);
        const auto zero = [&](size_t begin, size_t end)
        {
            return std::ranges::all_of(std::span(bytes).subspan(begin, end - begin),
                                       [](std::byte value) { return value == std::byte{0}; });
        };
        Require(bytes.size() == 6160 && zero(64, 4096) && zero(5632, 6160),
                "Geometry clear or partial copy left dirty gaps or tail bytes");
        CheckWork(gpu->CollectCompleted());
        Require(!gpu->Close(), "Shared geometry inspection did not settle");
    }

    void CheckPublishedReuse(rhi::Device& device, const SceneShaderArtifacts& artifacts,
                             rhi::ComputePipelineHandle pipeline, rhi::ComputePipelineHandle words,
                             bool roomForBoth)
    {
        using origo::core::Require;
        using Access = SceneGpuTestAccess;
        auto scene = Take(RenderScene::Create({1, 2, 1, 12}));
        const auto material = Take(scene.CreateMaterial({{0, 0, 0, 1}}));
        const auto a = CreateCube(scene, material, 1);
        const auto b = CreateCube(scene, material, 2);
        const auto instance = test::MakeInstance(scene, a);
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts, roomForBoth ? 1600 : 832));
        const SceneViewDesc view{.extent = {16, 16}};
        rg::CapturePool pool(device, {1, sizeof(SceneTestAbi::GeometryProbeResult)});
        const auto inspect = [&]
        {
            const auto work = Access::PrepareView(*gpu);
            CheckWork(Access::RecordInspection(*work, pool, {pipeline, {0, 4}}));
            auto frame = Take(work->Submit());
            Wait(device, frame.point);
            return frame;
        };
        {
            auto initial = inspect();
            CheckCorner(initial, 64, 1, 0);
        }
        const auto original = Access::TransferStorage(*gpu, false, words);
        const auto read = Take(gpu->Publish({}, false, SceneGpuView{view}));
        Require(!read.raster.geometryUploads && !read.uploadBytes,
                "Expected a read-only view of A");
        CheckEdit(scene.SetInstanceGeometry(instance, b));
        CheckEdit(scene.DestroyGeometry(a));
        if (roomForBoth)
        {
            const auto state = Access::GeometryState(*gpu);
            const auto cancelled = Access::PrepareView(*gpu);
            CheckWork(cancelled->Record());
            Check(cancelled->Cancel());
            Require(Access::GeometryState(*gpu) == state, "Cancelled rebind published a directory");
        }
        else
        {
            Wait(device, read.point);
            const auto rejected = gpu->Publish({}, false, SceneGpuView{view});
            Require(std::get<SceneResidencyError>(rejected).reason ==
                        SceneResidencyFailure::PublishRequired,
                    "A completed reader cannot replace the deletion publication");
            const auto deletion = Take(gpu->Publish({}));
            Wait(device, deletion.point);
        }
        auto reused = inspect();
        Require((reused.uploadBytes != 0) == roomForBoth && reused.raster.geometryUploads == 1 &&
                    reused.raster.geometryDirectoryBytes == 32 &&
                    !reused.raster.geometryClearBytes &&
                    reused.sequence == read.sequence + (roomForBoth ? 1 : 2) &&
                    reused.revision == RenderSceneTestAccess::Read(scene).acceptedRevision,
                "The replacement must publish the edits and upload the new block exactly once");
        CheckCorner(reused, roomForBoth ? 832 : 64, 2, 0);
        const auto after = Access::TransferStorage(*gpu, false, words);
        const auto unchanged = std::ranges::equal(std::span(original).subspan(64, 768),
                                                  std::span(after).subspan(64, 768));
        Require(unchanged == roomForBoth, "Only the single-block store may overwrite A");
    }

    glm::mat4 TranslateX(float x)
    {
        glm::mat4 transform{1.0f};
        transform[3][0] = x;
        return transform;
    }

    struct SharedScene
    {
        RenderScene scene;
        MaterialId red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        MaterialId green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        MaterialId blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
        std::array<GeometrySection, 2> quadSections{GeometrySection{0, 1, red},
                                                    GeometrySection{1, 1, green}};
        std::array<GeometrySection, 1> triangleSections{GeometrySection{0, 1, green}};
        GeometryId quad = Take(scene.CreateGeometry({.vertexCount = 4,
                                                     .triangleCount = 2,
                                                     .boundsMax = {1, 1, 0},
                                                     .sections = quadSections}));
        GeometryId triangle = Take(scene.CreateGeometry({.vertexCount = 3,
                                                         .triangleCount = 1,
                                                         .boundsMax = {2, 1, 0},
                                                         .sections = triangleSections}));
        InstanceId left = Take(scene.CreateInstance({.geometry = quad}));
        InstanceId right = Take(scene.CreateInstance({.geometry = quad}));
        std::array<SceneProbeQuery, 4> queries{
            SceneProbeQuery{left.GetSlot(), 0}, SceneProbeQuery{left.GetSlot(), 1},
            SceneProbeQuery{right.GetSlot(), 0}, SceneProbeQuery{right.GetSlot(), 1}};

        explicit SharedScene(uint32_t mapCapacity = 4)
            : scene(Take(RenderScene::Create({2, 2, 3, mapCapacity})))
        {
            CheckEdit(scene.SetMaterialOverride(right, 1, blue));
        }
    };

    SceneAbi::ProbeResult ExpectedProbe(const SceneSubmission& sceneSubmission, InstanceId instance,
                                        GeometryId geometry, MaterialId material, Float4 color,
                                        uint32_t base, Float4 point, bool quad)
    {
        auto expected = EmptyProbe(sceneSubmission);
        expected.valid = 1;
        expected.instanceSlot = instance.GetSlot();
        expected.instanceGeneration = instance.GetGeneration();
        expected.geometrySlot = geometry.GetSlot();
        expected.geometryGeneration = geometry.GetGeneration();
        expected.materialSlot = material.GetSlot();
        expected.materialGeneration = material.GetGeneration();
        expected.flags = SceneAbi::kRasterEnabled;
        expected.vertexCount = quad ? 4u : 3u;
        expected.triangleCount = quad ? 2u : 1u;
        expected.sectionCount = expected.triangleCount;
        expected.materialMapBase = base;
        expected.baseColor = color;
        expected.boundsMax = {{quad ? 1.0f : 2.0f, 1, 0, 0}};
        expected.transformedPoint = point;
        return expected;
    }

    void VerifyProbe(rhi::Device& device, const SceneSubmission& sceneSubmission, size_t query,
                     const SceneAbi::ProbeResult& expected)
    {
        const auto actual = ReadProbe(device, sceneSubmission, query);
        CheckProbe(actual, expected);
        const auto print = [](const auto& v)
        {
            const auto& c = v.components;
            return std::format("({},{},{},{})", c[0], c[1], c[2], c[3]);
        };
        std::cout << std::format(
            "  probe {} exact: valid={} instance={}:{} geometry={}:{} material={}:{} "
            "map={} flags={} vertices={} triangles={} sections={} color={} bounds={}/{} point={}\n",
            query, actual.valid, actual.instanceSlot, actual.instanceGeneration,
            actual.geometrySlot, actual.geometryGeneration, actual.materialSlot,
            actual.materialGeneration, actual.materialMapBase, actual.flags, actual.vertexCount,
            actual.triangleCount, actual.sectionCount, print(actual.baseColor),
            print(actual.boundsMin), print(actual.boundsMax), print(actual.transformedPoint));
    }

    void CheckSharedLeft(rhi::Device& device, const SceneSubmission& sceneSubmission,
                         const SharedScene& setup, Float4 color = kRed, uint32_t base = 0)
    {
        VerifyProbe(device, sceneSubmission, 0,
                    ExpectedProbe(sceneSubmission, setup.left, setup.quad, setup.red, color, base,
                                  kPoint, true));
        VerifyProbe(device, sceneSubmission, 1,
                    ExpectedProbe(sceneSubmission, setup.left, setup.quad, setup.green, kGreen,
                                  base, kPoint, true));
    }

    CheckedSubmission PublishChecked(rhi::Device& device, SceneGpu& gpu,
                                     std::span<const SceneProbeQuery> queries,
                                     std::string_view label, bool dump = false)
    {
        auto work = Take(gpu.PrepareSceneSubmission(queries));
        CheckWork(work->Build());
        auto batches = SceneGpuTestAccess::ScatterBatches(*work);
        UploadSlots slots;
        for (const auto& batch : batches)
        {
            const auto bytes = EncodeSceneScatterBatch(SceneGpuTestAccess::Frozen(*work), batch);
            const auto stride = DescribeSceneTable(batch.table).updateStride;
            auto& targets = slots[static_cast<size_t>(batch.table)];
            for (size_t i = 0; i < batch.count; ++i)
            {
                uint32_t target;
                std::memcpy(&target, bytes.data() + i * stride, sizeof(target));
                targets.push_back(target);
            }
        }
        CheckWork(work->Record());
        if (dump)
        {
            std::cout << label << " execution plan\n";
            SceneGpuTestAccess::ReportTableDescriptors(gpu);
            SceneGpuTestAccess::Dump(*work);
        }
        auto sceneSubmission = Take(work->Submit());
        Wait(device, sceneSubmission.point);
        Report(label, sceneSubmission, slots);
        return {std::move(sceneSubmission), std::move(slots), std::move(batches)};
    }

    void CheckUploads(const CheckedSubmission& sceneSubmission, const UploadSlots& slots,
                      uint64_t bytes, size_t scatters, size_t clears = 0)
    {
        SceneUpdateCounts counts{};
        for (size_t table = 0; table < counts.size(); ++table)
        {
            counts[table] = slots[table].size();
        }
        origo::core::Require(sceneSubmission.uploads == counts && sceneSubmission.slots == slots &&
                                 sceneSubmission.uploadBytes == bytes &&
                                 sceneSubmission.scatterDispatches == scatters &&
                                 sceneSubmission.clearDispatches == clears,
                             "Unexpected physical upload slots, bytes or dispatch counts");
    }

    void CancelOutput(rhi::Device& device)
    {
        rg::Graph output;
        const auto pass = output.AddPass("Cancelled output", rg::PassKind::Graphics);
        const auto color = output.CreateTexture("Cancelled output color", {1, 1});
        static_cast<void>(output.UseAttachment(pass, color, {}, {}));
        rg::TransientPool pool(device);
        auto batch = Take(rg::RecordOffscreen(Take(output.Compile()), device, {}, {}, &pool));
        origo::core::Require(!batch.GetRecordingError(),
                             "Record independent output before cancelling");
        Check(batch.Cancel());
    }

    void CheckPublicPublication(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        SharedScene setup;
        auto& scene = setup.scene;
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts));
        const auto first =
            PublishChecked(device, *gpu, setup.queries, "Public 1: first publication", true);
        origo::core::Require(first.sequence == 1 && first.revision == 8,
                             "Wrong first publication identity");
        CheckUploads(first, {{{0, 1}, {0, 1}, {0, 1, 2}, {0, 1, 2, 3}}}, 624, 4, 4);
        CheckSharedLeft(device, first, setup);
        const auto oldRight0 =
            ExpectedProbe(first, setup.right, setup.quad, setup.red, kRed, 2, kPoint, true);
        const auto oldRight1 =
            ExpectedProbe(first, setup.right, setup.quad, setup.blue, kBlue, 2, kPoint, true);
        VerifyProbe(device, first, 2, oldRight0);
        VerifyProbe(device, first, 3, oldRight1);

        CheckEdit(scene.SetTransform(setup.right, TranslateX(5)));
        CheckEdit(scene.SetInstanceGeometry(setup.right, setup.triangle));
        const auto rebound =
            PublishChecked(device, *gpu, setup.queries, "Public 2: move and rebind right", true);
        origo::core::Require(rebound.sequence == 2 && rebound.revision == 10,
                             "Wrong rebinding identity");
        CheckUploads(rebound, {{{1}, {}, {}, {2}}}, 144, 2);
        CheckSharedLeft(device, rebound, setup);
        VerifyProbe(device, rebound, 2,
                    ExpectedProbe(rebound, setup.right, setup.triangle, setup.green, kGreen, 2,
                                  {{6, 2, 3, 1}}, false));
        VerifyProbe(device, rebound, 3, EmptyProbe(rebound));

        CheckEdit(scene.DestroyInstance(setup.right));
        auto cancelled = Take(gpu->PrepareSceneSubmission(setup.queries));
        CheckWork(cancelled->Record());
        Check(cancelled->Cancel());
        origo::core::Require(HasSceneError(scene.CreateInstance({.geometry = setup.quad}),
                                           SceneErrorKind::OutOfCapacity),
                             "Cancelling the tombstone must not free its instance slot");
        const auto deleted =
            PublishChecked(device, *gpu, setup.queries, "Public 3: delete right", true);
        origo::core::Require(deleted.sequence == 3 && deleted.revision == 11,
                             "Wrong deletion identity");
        CheckUploads(deleted, {{{1}, {}, {}, {}}}, 112, 1);
        CheckSharedLeft(device, deleted, setup);
        VerifyProbe(device, deleted, 2, EmptyProbe(deleted));
        VerifyProbe(device, deleted, 3, EmptyProbe(deleted));

        CheckWork(gpu->CollectCompleted());
        const auto replacement = Take(scene.CreateInstance({.geometry = setup.quad}));
        origo::core::Require(replacement.GetSlot() == setup.right.GetSlot() &&
                                 replacement.GetGeneration() == setup.right.GetGeneration() + 1,
                             "Retired instance slot must be reused with a new generation");
        const auto stale = scene.SetRasterEnabled(setup.right, false);
        origo::core::Require(stale && stale->kind == SceneErrorKind::StaleId,
                             "Old handle must be rejected after same-slot reuse");
        const auto reused =
            PublishChecked(device, *gpu, setup.queries, "Public 4: reuse retired slot", true);
        origo::core::Require(reused.sequence == 4 && reused.revision == 12, "Wrong reuse identity");
        CheckUploads(reused, {{{1}, {}, {}, {2, 3}}}, 176, 2);
        CheckSharedLeft(device, reused, setup);
        VerifyProbe(
            device, reused, 2,
            ExpectedProbe(reused, replacement, setup.quad, setup.red, kRed, 2, kPoint, true));
        VerifyProbe(
            device, reused, 3,
            ExpectedProbe(reused, replacement, setup.quad, setup.green, kGreen, 2, kPoint, true));
        std::cout << "Deferred first-publication readback after same-slot reuse\n";
        VerifyProbe(device, first, 2, oldRight0);
        VerifyProbe(device, first, 3, oldRight1);
    }

    void CheckEditBoundaries(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        SharedScene setup;
        auto& scene = setup.scene;
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts));
        const auto first = PublishChecked(device, *gpu, setup.queries, "Edit fixture first");
        CheckEdit(scene.SetMaterialOverride(setup.right, 1, std::nullopt));
        const auto map = PublishChecked(device, *gpu, setup.queries, "Mapping-only override reset");
        CheckUploads(map, {{{}, {}, {}, {3}}}, 32, 1);
        CheckSharedLeft(device, map, setup);
        VerifyProbe(device, map, 2,
                    ExpectedProbe(map, setup.right, setup.quad, setup.red, kRed, 2, kPoint, true));
        VerifyProbe(
            device, map, 3,
            ExpectedProbe(map, setup.right, setup.quad, setup.green, kGreen, 2, kPoint, true));
        CheckEdit(scene.SetTransform(setup.right, TranslateX(2)));
        CheckEdit(scene.SetTransform(setup.right, TranslateX(5)));
        CheckEdit(scene.SetMaterialColor(setup.red, {1, 1, 0, 1}));
        const auto shared = PublishChecked(device, *gpu, setup.queries, "Coalesced move and color");
        origo::core::Require(shared.revision == first.revision + 4,
                             "All accepted edits must advance revision");
        CheckUploads(shared, {{{1}, {}, {0}, {}}}, 160, 2);
        CheckSharedLeft(device, shared, setup, kYellow);
        VerifyProbe(device, shared, 2,
                    ExpectedProbe(shared, setup.right, setup.quad, setup.red, kYellow, 2,
                                  {{6, 2, 3, 1}}, true));
        VerifyProbe(device, shared, 3,
                    ExpectedProbe(shared, setup.right, setup.quad, setup.green, kGreen, 2,
                                  {{6, 2, 3, 1}}, true));
        const auto unchanged = PublishChecked(device, *gpu, setup.queries, "No accepted edit");
        CheckUploads(unchanged, {}, 0, 0);
        origo::core::Require(unchanged.revision == shared.revision &&
                                 unchanged.sequence == shared.sequence + 1,
                             "No-edit scene submission advances sequence only");
        CheckSharedLeft(device, unchanged, setup, kYellow);
        VerifyProbe(device, unchanged, 2,
                    ExpectedProbe(unchanged, setup.right, setup.quad, setup.red, kYellow, 2,
                                  {{6, 2, 3, 1}}, true));
        CheckEdit(scene.SetMaterialOverride(setup.right, 1, setup.blue));
        const auto blue = PublishChecked(device, *gpu, setup.queries, "Restore blue override");
        CheckEdit(scene.SetInstanceGeometry(setup.right, setup.triangle));
        auto work = Take(gpu->PrepareSceneSubmission(setup.queries));
        CheckWork(work->Record());
        Check(work->Cancel());
        auto old = Take(gpu->PrepareRead(setup.queries));
        CheckWork(old->Record());
        const auto kept = Take(old->Submit());
        Wait(device, kept.point);
        origo::core::Require(kept.revision == blue.revision && kept.sequence == blue.sequence,
                             "Cancelled rebind changed publication identity");
        CheckSharedLeft(device, kept, setup, kYellow);
        VerifyProbe(device, kept, 3,
                    ExpectedProbe(kept, setup.right, setup.quad, setup.blue, kBlue, 2,
                                  {{6, 2, 3, 1}}, true));
        CheckEdit(scene.SetTransform(setup.right, TranslateX(7)));
        const std::array queries{setup.queries[0], setup.queries[1], setup.queries[2],
                                 setup.queries[3], SceneProbeQuery{setup.right.GetSlot(), 2}};
        const auto retried = PublishChecked(device, *gpu, queries, "Rebuild cancelled rebind");
        CheckUploads(retried, {{{1}, {}, {}, {2}}}, 144, 2);
        origo::core::Require(retried.revision == kept.revision + 2 &&
                                 retried.sequence == kept.sequence + 1,
                             "Retry must publish both accepted edits once");
        CheckSharedLeft(device, retried, setup, kYellow);
        VerifyProbe(device, retried, 2,
                    ExpectedProbe(retried, setup.right, setup.triangle, setup.green, kGreen, 2,
                                  {{8, 2, 3, 1}}, false));
        VerifyProbe(device, retried, 3, EmptyProbe(retried));
        VerifyProbe(device, retried, 4, EmptyProbe(retried));
        CancelOutput(device);
        auto read = Take(gpu->PrepareRead(queries));
        CheckWork(read->Record());
        const auto afterOutput = Take(read->Submit());
        Wait(device, afterOutput.point);
        origo::core::Require(afterOutput.sequence == retried.sequence &&
                                 afterOutput.revision == retried.revision,
                             "Cancelled output must retain the rebind publication");
        Report("Read J after cancelling output", afterOutput);
        VerifyProbe(device, afterOutput, 2,
                    ExpectedProbe(afterOutput, setup.right, setup.triangle, setup.green, kGreen, 2,
                                  {{8, 2, 3, 1}}, false));
    }

    using FixedItems = std::vector<GeometryWorkItem>;

    void CheckFixedGeometryWork(const SceneShaderArtifacts& shaders,
                                const test::FixedWorkFixture& work)
    {
        using origo::core::Require;
        constexpr SceneViewDesc view{.extent = {32, 24}};
        constexpr uint64_t kExpectedItemBytes = 16;
        // A swapped dispatch capacity is invisible if both counts round to the same group.
        for (const auto desc : {SceneDesc{1, 1, 1, 65}, SceneDesc{65, 1, 1, 1}})
        {
            auto empty = Take(RenderScene::Create(desc));
            work.Run(
                empty, shaders, 1024,
                {.maxOutstandingBytes = desc.materialMapCapacity * 2 * kExpectedItemBytes + 48},
                [&](SceneSession& session)
                {
                    work.CheckStatistics(session, view, {.capacity = 0});
                    work.CheckFrame(session, {view, desc.instanceCapacity, 0,
                                              FixedItems(desc.materialMapCapacity)});
                    work.CheckFrame(
                        session,
                        {view, desc.instanceCapacity, 0, FixedItems(desc.materialMapCapacity)},
                        test::FixedWorkMode::CompareAll);
                });
        }
        for (const uint32_t capacity : {1u, 63u, 64u, 65u})
        {
            auto scene = Take(RenderScene::Create({capacity, 1, 1, capacity}));
            work.Run(
                scene, shaders, 1024,
                {.maxOutstandingBytes = capacity * 2 * kExpectedItemBytes + 48},
                [&](SceneSession& session)
                {
                    FixedItems expected(capacity);
                    work.CheckFrame(session, {view, capacity, 0, expected});
                    const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
                    const auto cube = test::Cube();
                    const std::array sections{GeometrySection{0, 12, material}};
                    const auto mesh = Take(
                        scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), sections},
                                             {cube.positions, cube.triangleIndices, cube.normals}));
                    InstanceId last{};
                    for (uint32_t i = 0; i < capacity; ++i)
                    {
                        last = Take(scene.CreateInstance({mesh, glm::mat4(1), i == capacity - 1}));
                    }
                    expected.back() = {capacity - 1, 0, last.GetGeneration(), mesh.GetGeneration()};
                    work.CheckFrame(session, {view, capacity, 1, expected});
                    CheckEdit(scene.DestroyInstance(last));
                    expected.back() = {};
                    work.CheckFrame(session, {view, capacity, 0, expected});
                    const auto reused = Take(scene.CreateInstance({mesh}));
                    Require(reused.GetSlot() == last.GetSlot() &&
                                reused.GetGeneration() != last.GetGeneration(),
                            "The deleted instance slot did not recycle");
                    expected.back().instanceSlot = capacity - 1;
                    expected.back().instanceGeneration = reused.GetGeneration();
                    expected.back().geometryGeneration = mesh.GetGeneration();
                    work.CheckFrame(session, {view, capacity, 1, expected});
                    work.CheckFrame(session, {view, capacity, 1, expected},
                                    test::FixedWorkMode::CompareAll);
                });
        }

        // Growing the first instance must move its mapping past a live neighbor. Recycle
        // the destination geometry slot first so the two generation fields cannot alias.
        auto scene = Take(RenderScene::Create({2, 2, 2, 8}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto accent = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        const auto cube = test::Cube();
        const auto addMesh = [&](std::span<const GeometrySection> sections)
        {
            return Take(scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), sections},
                                             {cube.positions, cube.triangleIndices, cube.normals}));
        };
        const std::array single{GeometrySection{0, 12, material}};
        const auto original = addMesh(single);
        const auto retired = addMesh(single);
        const auto first = Take(scene.CreateInstance({original}));
        const auto neighbor = Take(scene.CreateInstance({original}));
        work.Run(scene, shaders, 2048, {.maxOutstandingBytes = 16 * kExpectedItemBytes + 48},
                 [&](SceneSession& session)
                 {
                     FixedItems expected(8);
                     expected[0] = {0, 0, first.GetGeneration(), original.GetGeneration()};
                     expected[1] = {1, 0, neighbor.GetGeneration(), original.GetGeneration()};
                     work.CheckFrame(session, {view, 2, 2, expected});
                     CheckEdit(scene.DestroyGeometry(retired));
                     work.CheckFrame(session, {view, 2, 2, expected});
                     const auto faces = test::Faces(material);
                     const auto replacement = addMesh(faces);
                     Require(replacement.GetSlot() == retired.GetSlot() &&
                                 replacement.GetGeneration() != first.GetGeneration(),
                             "Expected distinct instance and geometry generations");
                     CheckEdit(scene.SetInstanceGeometry(first, replacement));
                     expected[0] = {};
                     for (uint32_t i = 0; i < 6; ++i)
                     {
                         expected[2 + i] = {0, i, first.GetGeneration(),
                                            replacement.GetGeneration()};
                     }
                     work.CheckFrame(session, {view, 2, 7, expected});
                     const std::array queries{SceneProbeRequest{first, 4},
                                              SceneProbeRequest{neighbor, 0}};
                     work.CheckFrame(session, {view, 2, 7, expected, queries},
                                     test::FixedWorkMode::CompareAll);
                     CheckEdit(scene.SetMaterialOverride(first, 4, accent));
                     work.CheckFrame(session, {view, 2, 7, expected, queries});
                     CheckEdit(scene.SetMaterialColor(accent, {0, 0, 1, 1}));
                     work.CheckFrame(session, {view, 2, 7, expected, queries});
                     CheckEdit(scene.SetMaterialOverride(first, 4, {}));
                     work.CheckFrame(session, {view, 2, 7, expected, queries});
                     CheckEdit(scene.SetRasterEnabled(first, false));
                     CheckEdit(scene.SetRasterEnabled(neighbor, false));
                     work.CheckFrame(session, {view, 2, 0, FixedItems(8)});
                     work.CheckFrame(session, {view, 2, 0, FixedItems(8)},
                                     test::FixedWorkMode::CompareFrustum);
                     work.CheckStatistics(session, view);
                 });
    }

    void CheckFixedMapBases(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        SharedScene setup(5);
        auto& state = RenderSceneTestAccess::Edit(setup.scene);
        auto& left = *state.instances[setup.left.GetSlot()].value;
        auto& right = *state.instances[setup.right.GetSlot()].value;
        // Both ranges are freshly allocated, equally sized and still unreferenced by any scene submission.
        std::swap(left.materialMap, right.materialMap);
        origo::core::Require(left.materialMap == MaterialMapRange{2, 2} &&
                                 right.materialMap == MaterialMapRange{0, 2},
                             "Could not install the fixed map ranges");
        const auto gpu = Take(SceneGpu::Create(setup.scene, device, artifacts));
        const std::array queries{setup.queries[0], setup.queries[1], setup.queries[2],
                                 setup.queries[3], SceneProbeQuery{setup.right.GetSlot(), 2}};
        const auto first = PublishChecked(device, *gpu, queries, "Fixed bases L=2 R=0");
        CheckSharedLeft(device, first, setup, kRed, 2);
        VerifyProbe(
            device, first, 2,
            ExpectedProbe(first, setup.right, setup.quad, setup.red, kRed, 0, kPoint, true));
        VerifyProbe(
            device, first, 3,
            ExpectedProbe(first, setup.right, setup.quad, setup.blue, kBlue, 0, kPoint, true));
        // R's section 2 would alias L's first map entry without the section bounds check.
        VerifyProbe(device, first, 4, EmptyProbe(first));
        CheckEdit(setup.scene.SetInstanceGeometry(setup.right, setup.triangle));
        // The fixture deliberately chooses the last physical map entry for the relocated instance.
        constexpr MaterialMapRange last{4, 1};
        origo::core::Require(state.materialMaps.Find(1) == last && state.materialMaps.ReserveEdit(),
                             "Last map slot must be free");
        state.materialMaps.Resize(right.materialMap, last);
        right.materialMap = last;
        auto cancelled = Take(gpu->PrepareSceneSubmission(setup.queries));
        CheckWork(cancelled->Record());
        Check(cancelled->Cancel());
        auto oldRead = Take(gpu->PrepareRead(setup.queries));
        CheckWork(oldRead->Record());
        const auto old = Take(oldRead->Submit());
        Wait(device, old.point);
        VerifyProbe(device, old, 2,
                    ExpectedProbe(old, setup.right, setup.quad, setup.red, kRed, 0, kPoint, true));
        VerifyProbe(
            device, old, 3,
            ExpectedProbe(old, setup.right, setup.quad, setup.blue, kBlue, 0, kPoint, true));
        const auto moved = PublishChecked(device, *gpu, queries, "Fixed last map entry R=4");
        CheckUploads(moved, {{{1}, {}, {}, {4}}}, 144, 2);
        CheckSharedLeft(device, moved, setup, kRed, 2);
        VerifyProbe(device, moved, 2,
                    ExpectedProbe(moved, setup.right, setup.triangle, setup.green, kGreen, 4,
                                  kPoint, false));
        VerifyProbe(device, moved, 3, EmptyProbe(moved));
        VerifyProbe(device, moved, 4, EmptyProbe(moved));
    }

    void CheckMatrixAndScatterSplits(rhi::Device& device, const SceneShaderArtifacts& artifacts,
                                     bool rangeLimit)
    {
        const uint32_t count = rangeLimit ? 5u : 66u;
        const uint32_t edits = rangeLimit ? count : 65u;
        auto scene = Take(RenderScene::Create({count, 1, 1, count}));
        const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const std::array sections{GeometrySection{0, 1, red}};
        const auto geometry = Take(scene.CreateGeometry(
            {.vertexCount = 3, .triangleCount = 1, .boundsMax = {2, 1, 0}, .sections = sections}));
        std::vector<InstanceId> instances;
        std::vector<SceneProbeQuery> queries;
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            instances.push_back(Take(scene.CreateInstance({.geometry = geometry})));
            queries.push_back({slot, 0});
            origo::core::Require(instances.back().GetSlot() == slot, "Unexpected instance slot");
        }
        const auto limits = rangeLimit ? SceneScatterLimits{.alignment = 256, .maxRangeBytes = 512}
                                       : SceneScatterLimits{.maxGroupsX = 1};
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts, 0, {.scatter = limits}));
        static_cast<void>(PublishChecked(device, *gpu, {}, "Scatter split fixture first"));
        UploadSlots slots;
        for (uint32_t slot = 0; slot < edits; ++slot)
        {
            CheckEdit(
                scene.SetTransform(instances[slot], TranslateX(static_cast<float>(slot + 2))));
            slots[0].push_back(slot);
        }
        // GLM constructor vectors are columns; the expected mul(M,v) is written independently.
        const glm::mat4 asymmetric{{0, 2, 0, 0}, {-3, 0, 0, 0}, {0, 0, 4, 0}, {5, 7, 11, 1}};
        CheckEdit(scene.SetTransform(instances.front(), asymmetric));
        const auto split = PublishChecked(device, *gpu, queries,
                                          rangeLimit ? "512 B scatter range split"
                                                     : "One group per scatter split");
        using Update = SceneAbi::InstanceUpdate;
        CheckUploads(split, slots, edits * sizeof(Update), 2);
        const auto firstCount = rangeLimit ? 4u : 64u;
        const auto firstSize = firstCount * sizeof(Update);
        const auto alignment =
            std::max(device.GetBindlessInfo()->storageOffsetAlignmentBytes, limits.alignment);
        const auto step = std::lcm(alignment, uint64_t{sizeof(Update)});
        const auto nextOffset = ((firstSize + step - 1) / step) * step;
        for (size_t i = 0; i < split.batches.size(); ++i)
        {
            const auto& batch = split.batches[i];
            std::cout << std::format("  scatter {}: offset={} size={} count={} groups={} tail={}\n",
                                     i, batch.offsetBytes, batch.sizeBytes, batch.count,
                                     batch.dispatch.groupsX, batch.dispatch.tailThreads);
        }
        origo::core::Require(split.batches.size() == 2, "Expected exactly two scatter input views");
        const auto& first = split.batches[0];
        const auto& last = split.batches[1];
        origo::core::Require(
            first.table == SceneTable::Instance && first.firstUpdate == 0 &&
                first.count == firstCount && first.offsetBytes == 0 &&
                first.sizeBytes == firstSize && first.dispatch.groupsX == 1 &&
                first.dispatch.tailThreads == firstCount && last.table == SceneTable::Instance &&
                last.firstUpdate == firstCount && last.count == 1 &&
                last.offsetBytes == nextOffset && last.sizeBytes == sizeof(Update) &&
                last.dispatch.groupsX == 1 && last.dispatch.tailThreads == 1,
            "Scatter dispatches must use the largest legal batch and aligned input slices");
        if (rangeLimit && alignment == 256)
        {
            origo::core::Require(nextOffset == 1792, "Unexpected offset at 256 B alignment");
        }
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            Float4 point = kPoint;
            if (slot == 0)
            {
                point = {{-1, 9, 23, 1}};
            }
            else if (slot < edits)
            {
                point.components[0] += static_cast<float>(slot + 2);
            }
            VerifyProbe(
                device, split, slot,
                ExpectedProbe(split, instances[slot], geometry, red, kRed, slot, point, false));
        }
    }

    void CheckSameAddressScatter(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        auto scene = Take(RenderScene::Create({4, 4, 2, 8}));
        const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
        const auto single = test::MakeGeometry(scene, {red});
        const auto pair = test::MakeGeometry(scene, {blue, blue});
        const auto triple = test::MakeGeometry(scene, {red, red, red});
        const auto replacementPair = test::MakeGeometry(scene, {red, red});
        const auto moved = test::MakeInstance(scene, single); // [0,1)
        test::MakeInstance(scene, single);                    // [1,2)
        const auto hole = test::MakeInstance(scene, pair);    // [2,4)
        test::MakeInstance(scene, single);                    // [4,5)
        CheckEdit(scene.DestroyInstance(hole));
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts));
        static_cast<void>(PublishChecked(device, *gpu, {}, "Same-address fixture first"));
        CheckWork(gpu->CollectCompleted());

        CheckEdit(scene.SetInstanceGeometry(moved, pair));
        const auto& state = RenderSceneTestAccess::Read(scene);
        const auto& mapping = state.instances[moved.GetSlot()].value->materialMap;
        origo::core::Require(mapping == MaterialMapRange{2, 2}, "Intermediate B must occupy [2,4)");
        CheckEdit(scene.SetInstanceGeometry(moved, triple));
        const auto replacement = test::MakeInstance(scene, replacementPair);
        origo::core::Require(mapping == MaterialMapRange{5, 3} &&
                                 state.instances[replacement.GetSlot()].value->materialMap ==
                                     MaterialMapRange{2, 2},
                             "Final candidate must use C and give B's address to its new owner");
        const std::array queries{
            SceneProbeQuery{moved.GetSlot(), 0}, SceneProbeQuery{moved.GetSlot(), 1},
            SceneProbeQuery{moved.GetSlot(), 2}, SceneProbeQuery{replacement.GetSlot(), 0},
            SceneProbeQuery{replacement.GetSlot(), 1}};
        const auto sceneSubmission =
            PublishChecked(device, *gpu, queries, "Same physical map, new owner");
        CheckUploads(sceneSubmission,
                     {{{moved.GetSlot(), replacement.GetSlot()}, {}, {}, {2, 3, 5, 6, 7}}}, 384, 2);
        for (size_t i = 0; i < queries.size(); ++i)
        {
            const bool relocated = i < 3;
            auto expected = ExpectedProbe(sceneSubmission, relocated ? moved : replacement,
                                          relocated ? triple : replacementPair, red, kRed,
                                          relocated ? 5u : 2u, kPoint, false);
            expected.boundsMax = {{1, 1, 0, 0}};
            expected.triangleCount = expected.sectionCount = relocated ? 3u : 2u;
            VerifyProbe(device, sceneSubmission, i, expected);
        }
    }

    void CheckSharedMaterialRetirement(rhi::Device& device, const SceneShaderArtifacts& artifacts,
                                       rhi::ComputePipelineHandle reader)
    {
        auto scene = Take(RenderScene::Create({2, 2, 2, 2}));
        const auto shared = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        const auto leftGeometry = test::MakeGeometry(scene, {shared});
        const auto rightGeometry = test::MakeGeometry(scene, {green});
        const auto left = test::MakeInstance(scene, leftGeometry);
        const auto right = test::MakeInstance(scene, rightGeometry);
        CheckEdit(scene.SetMaterialOverride(right, 0, shared));
        const std::array queries{SceneProbeQuery{left.GetSlot(), 0},
                                 SceneProbeQuery{right.GetSlot(), 0}};
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts));
        static_cast<void>(PublishChecked(device, *gpu, queries, "Shared default and override"));
        CheckEdit(scene.SetMaterialColor(shared, {1, 1, 0, 1}));
        const auto recolored = PublishChecked(device, *gpu, queries, "Update shared material");
        const auto expected = [](const SceneSubmission& sceneSubmission, InstanceId instance,
                                 GeometryId geometry, MaterialId material, Float4 color,
                                 uint32_t base)
        {
            auto probe = ExpectedProbe(sceneSubmission, instance, geometry, material, color, base,
                                       kPoint, false);
            probe.boundsMax = {{1, 1, 0, 0}};
            return probe;
        };
        CheckUploads(recolored, {{{}, {}, {0}, {}}}, 48, 1);
        VerifyProbe(device, recolored, 0,
                    expected(recolored, left, leftGeometry, shared, kYellow, 0));
        VerifyProbe(device, recolored, 1,
                    expected(recolored, right, rightGeometry, shared, kYellow, 1));

        CheckEdit(scene.SetMaterialOverride(right, 0, std::nullopt));
        CheckEdit(scene.DestroyInstance(left));
        const auto stillDefault = scene.DestroyMaterial(shared);
        origo::core::Require(stillDefault && stillDefault->kind == SceneErrorKind::InUse,
                             "An unused geometry still references its default material");
        CheckEdit(scene.DestroyGeometry(leftGeometry));
        CheckEdit(scene.DestroyMaterial(shared));
        const auto deleted = PublishChecked(device, *gpu, queries, "Delete shared material");
        CheckUploads(deleted, {{{0}, {0}, {0}, {1}}}, 256, 4);
        VerifyProbe(device, deleted, 0, EmptyProbe(deleted));
        VerifyProbe(device, deleted, 1, expected(deleted, right, rightGeometry, green, kGreen, 1));
        origo::core::Require(HasSceneError(scene.CreateMaterial({}), SceneErrorKind::OutOfCapacity),
                             "The tombstone must be collected before allocation");
        CheckWork(gpu->CollectCompleted());
        const auto blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
        origo::core::Require(blue.GetSlot() == shared.GetSlot() &&
                                 blue.GetGeneration() == shared.GetGeneration() + 1,
                             "Reused material must advance generation");
        const auto stale = scene.SetMaterialColor(shared, {1, 0, 0, 1});
        origo::core::Require(stale && stale->kind == SceneErrorKind::StaleId,
                             "Old material handle survived");
        CheckEdit(scene.SetMaterialOverride(right, 0, blue));
        const auto reused = PublishChecked(device, *gpu, queries, "Reuse shared material slot");
        CheckUploads(reused, {{{}, {}, {0}, {1}}}, 80, 2);
        VerifyProbe(device, reused, 1, expected(reused, right, rightGeometry, blue, kBlue, 1));

        CheckEdit(scene.DestroyInstance(right));
        CheckEdit(scene.DestroyGeometry(rightGeometry));
        CheckEdit(scene.DestroyMaterial(blue));
        CheckEdit(scene.DestroyMaterial(green));
        const auto empty = PublishChecked(device, *gpu, queries, "Delete all scene objects");
        CheckUploads(empty, {{{1}, {1}, {0, 1}, {}}}, 272, 3);
        VerifyProbe(device, empty, 0, EmptyProbe(empty));
        VerifyProbe(device, empty, 1, EmptyProbe(empty));
        SceneGpuTestAccess::CheckTableBytes(*gpu, reader, "Object tombstones", std::byte{0}, false,
                                            3);
        const auto read = PublishChecked(device, *gpu, queries, "Read empty scene again");
        CheckUploads(read, {}, 0, 0);
        origo::core::Require(read.sequence == empty.sequence + 1 && read.revision == empty.revision,
                             "Empty scene submission must still advance the sequence");
        VerifyProbe(device, read, 0, EmptyProbe(read));
        VerifyProbe(device, read, 1, EmptyProbe(read));
        CheckWork(gpu->CollectCompleted());
        const auto& state = RenderSceneTestAccess::Read(scene);
        origo::core::Require(state.instances.CanInsert(2) && state.geometries.CanInsert(2) &&
                                 state.materials.CanInsert(2) &&
                                 state.materialMaps.Find(2) == MaterialMapRange{0, 2},
                             "All object slots and one coalesced map range must be available");
        std::cout << "All object slots reusable and map free range=[0,2)\n";
    }

    void CheckIncremental(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        auto scene = Take(RenderScene::Create({2, 2, 3, 4}));
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts));
        const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        const auto blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
        const std::array quadSections{GeometrySection{0, 1, red}, GeometrySection{1, 1, green}};
        const std::array triangleSections{GeometrySection{0, 1, green}};
        const auto quad = Take(scene.CreateGeometry({.vertexCount = 4,
                                                     .triangleCount = 2,
                                                     .boundsMax = {1, 1, 0},
                                                     .sections = quadSections}));
        static_cast<void>(Take(scene.CreateGeometry({.vertexCount = 3,
                                                     .triangleCount = 1,
                                                     .boundsMax = {2, 1, 0},
                                                     .sections = triangleSections})));
        const auto left = Take(scene.CreateInstance({.geometry = quad}));
        const auto right = Take(scene.CreateInstance({.geometry = quad}));
        origo::core::Require(!scene.SetMaterialOverride(right, 1, blue),
                             "Could not set the right material override");
        const std::array queries{
            SceneProbeQuery{left.GetSlot(), 0}, SceneProbeQuery{left.GetSlot(), 1},
            SceneProbeQuery{right.GetSlot(), 0}, SceneProbeQuery{right.GetSlot(), 1}};
        const auto check =
            [&](const SceneSubmission& sceneSubmission, float x, Float4 sharedColor = kRed)
        {
            Wait(device, sceneSubmission.point);
            origo::core::Require(sceneSubmission.data->readbacks.probes.size() == queries.size(),
                                 "Expected one output for each probe query");
            const std::array ids{left, left, right, right};
            const std::array materials{red, green, red, blue};
            const std::array colors{sharedColor, kGreen, sharedColor, kBlue};
            for (size_t i = 0; i < queries.size(); ++i)
            {
                const bool isRight = i >= 2;
                auto expected = EmptyProbe(sceneSubmission);
                expected.valid = 1;
                expected.instanceSlot = ids[i].GetSlot();
                expected.instanceGeneration = ids[i].GetGeneration();
                expected.geometrySlot = quad.GetSlot();
                expected.geometryGeneration = quad.GetGeneration();
                expected.materialSlot = materials[i].GetSlot();
                expected.materialGeneration = materials[i].GetGeneration();
                expected.flags = SceneAbi::kRasterEnabled;
                expected.vertexCount = 4;
                expected.triangleCount = 2;
                expected.sectionCount = 2;
                expected.materialMapBase = isRight ? 2u : 0u;
                expected.baseColor = colors[i];
                expected.boundsMax = {{1, 1, 0, 0}};
                expected.transformedPoint = {{isRight ? x : 1.0f, 2, 3, 1}};
                CheckProbe(ReadProbe(device, sceneSubmission, i), expected);
            }
        };

        const auto first = Take(gpu->Publish(queries));
        origo::core::Require(first.sequence == 1 && first.revision == 8 &&
                                 first.clearDispatches == 4 && first.scatterDispatches == 4 &&
                                 first.uploads == SceneUpdateCounts{2, 2, 3, 4} &&
                                 first.uploadBytes == 624,
                             "Unexpected first scene submission upload totals");
        check(first, 1.0f);
        Report("Initial shared scene", first);

        glm::mat4 transform{1.0f};
        transform[3][0] = 5.0f;
        origo::core::Require(!scene.SetTransform(right, transform),
                             "Could not move the right instance");
        const auto moved = Take(gpu->Publish(queries));
        origo::core::Require(moved.sequence == 2 && moved.revision == first.revision + 1 &&
                                 moved.clearDispatches == 0 && moved.scatterDispatches == 1 &&
                                 moved.uploads == SceneUpdateCounts{1, 0, 0, 0} &&
                                 moved.uploadBytes == 112,
                             "Moving only R must upload exactly one 112-byte record");
        check(moved, 6.0f);
        Report("Move right instance (left x=1, right x=6)", moved);

        const auto unchanged = Take(gpu->Publish(queries));
        origo::core::Require(
            unchanged.sequence == 3 && unchanged.revision == moved.revision &&
                unchanged.clearDispatches == 0 && unchanged.scatterDispatches == 0 &&
                unchanged.uploads == SceneUpdateCounts{} && unchanged.uploadBytes == 0,
            "An unchanged scene submission must keep the revision, advance the sequence and "
            "upload zero bytes");
        check(unchanged, 6.0f);
        check(first, 1.0f);
        origo::core::Require(first.data->readbacks.probes.front().buffer.GetHandle() !=
                                     moved.data->readbacks.probes.front().buffer.GetHandle() &&
                                 moved.data->readbacks.probes.front().buffer.GetHandle() !=
                                     unchanged.data->readbacks.probes.front().buffer.GetHandle(),
                             "Each scene submission must hold independent readback storage");
        Report("No scene edits (left x=1, right x=6)", unchanged);

        transform[3][0] = 7.0f;
        origo::core::Require(!scene.SetTransform(right, transform),
                             "Could not stage the next right transform");
        CheckEdit(scene.SetMaterialColor(red, {1, 1, 0, 1}));
        const auto next = Take(gpu->PrepareSceneSubmission(queries));
        CheckWork(next->Build());
        const auto oldStates = SceneGpuTestAccess::StateRevisions(*gpu);
        const auto oldReader = Take(gpu->PrepareRead(queries));
        CheckWork(oldReader->Record());
        origo::core::Require(HasSceneError(next->Record(), SceneErrorKind::InUse),
                             "A recorded old reader must hold the graphics list");
        const auto old = Take(oldReader->Submit());
        const auto readStates = SceneGpuTestAccess::StateRevisions(*gpu);
        for (size_t i = 0; i < oldStates.size(); ++i)
        {
            origo::core::Require(readStates[i] > oldStates[i],
                                 "A reader must advance each table snapshot");
            std::cout << std::format("  old reader table {} state revision {} -> {}\n", i,
                                     oldStates[i], readStates[i]);
        }
        const auto stale = next->Record();
        const auto* staleError = std::get_if<rhi::RhiError>(&stale);
        origo::core::Require(staleError && staleError->message.find("stale") != std::string::npos,
                             "The prior plan must reject snapshots advanced by the old reader");
        CheckWork(next->Record());
        const auto& sync = *next->GetSynchronization();
        const auto hasBarrier = [&](auto condition)
        {
            return std::ranges::any_of(sync.barriers,
                                       [&](const rg::PlannedBarrier& barrier)
                                       {
                                           return std::ranges::any_of(
                                               barrier.hazards, [&](size_t index)
                                               { return condition(sync.hazards[index]); });
                                       });
        };
        origo::core::Require(
            hasBarrier(
                [](const rg::GpuHazard& hazard)
                {
                    return hazard.resource == 0 && hazard.kind == rg::HazardKind::WriteAfterRead &&
                           hazard.earlier.boundary == rg::Boundary::Import;
                }) &&
                hasBarrier(
                    [](const rg::GpuHazard& hazard)
                    {
                        return hazard.resource == 0 &&
                               hazard.kind == rg::HazardKind::ReadAfterWrite &&
                               hazard.earlier.boundary == rg::Boundary::Pass &&
                               hazard.later.boundary == rg::Boundary::Pass;
                    }) &&
                std::ranges::any_of(sync.barriers,
                                    [](const rg::PlannedBarrier& barrier)
                                    {
                                        return barrier.source.stage == rhi::PipelineStage::Copy &&
                                               barrier.destination.stage ==
                                                   rhi::PipelineStage::Host;
                                    }),
            "Expected old reader to scatter, scatter to probe, and copy to host barriers");
        SceneGpuTestAccess::Dump(*next);
        const auto latest = Take(next->Submit());
        origo::core::Require(
            old.point.GetValue() < latest.point.GetValue() && old.sequence == unchanged.sequence &&
                old.revision == unchanged.revision && old.uploadBytes == 0 &&
                latest.sequence == old.sequence + 1 && latest.revision == old.revision + 2 &&
                latest.uploadBytes == 160,
            "A read must preserve the publication and its replacement must strictly follow it");
        check(old, 6.0f);
        check(latest, 8.0f, kYellow);
        Report("Read A without waiting before B (right x=6)", old);
        Report("Publish B after A and rebuild its stale plan (right x=8)", latest);

        const auto staleRead = Take(gpu->PrepareRead(queries));
        const auto sameRevision = Take(gpu->Publish(queries));
        origo::core::Require(
            sameRevision.revision == latest.revision &&
                sameRevision.sequence == latest.sequence + 1,
            "An unchanged scene submission must still invalidate reads selected at the "
            "previous sequence");
        origo::core::Require(
            HasSceneError(staleRead->Record(), SceneErrorKind::StaleId),
            "An unrecorded read from the previous scene submission must become stale");
        origo::core::Require(gpu->Close().has_value(),
                             "A stale but borrowed root must block Close");
        Check(staleRead->Cancel());
        CancelOutput(device);
        check(sameRevision, 8.0f, kYellow);
        const auto afterOutput = Take(gpu->PrepareRead(queries));
        CheckWork(afterOutput->Record());
        const auto stillPublished = Take(afterOutput->Submit());
        origo::core::Require(
            stillPublished.revision == sameRevision.revision &&
                stillPublished.sequence == sameRevision.sequence,
            "Cancelling the output must leave the successful scene submission published");
        check(stillPublished, 8.0f, kYellow);
        Report("Read latest scene submission after cancelling output", stillPublished);
        origo::core::Require(!gpu->Close(), "Close should succeed once holds are settled");
    }

#ifdef ORIGO_SCENE_FAKE_TESTS
    void CheckThreadGroupRejection(const SceneShaderArtifacts& artifacts)
    {
        const auto opened = shader::ShaderContainer::Open(artifacts.clear);
        origo::core::Require(std::holds_alternative<shader::ShaderContainer>(opened),
                             "Clear shader container could not be decoded");
        const auto& container = std::get<shader::ShaderContainer>(opened);
        std::vector<shader::ShaderEntry> entries;
        for (size_t i = 0; i < container.GetEntryCount(); ++i)
        {
            auto entry = container.GetEntry(i).value();
            entry.threadGroupSize = {32, 1, 1};
            entries.push_back(entry);
        }
        const auto encoded = shader::EncodeShaderContainer(container.GetIdentity(),
                                                           container.GetProvenance(), entries);
        origo::core::Require(std::holds_alternative<std::vector<std::byte>>(encoded),
                             "Invalid test fixture container");
        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        fixture.FailNextPipeline();
        const auto rejected = SceneGpuPrograms::Create(
            fixture.GetDevice(),
            {std::get<std::vector<std::byte>>(encoded), artifacts.scatter, artifacts.probe});
        const auto* error = std::get_if<rhi::RhiError>(&rejected);
        origo::core::Require(error && error->kind == rhi::RhiErrorKind::InvalidUsage &&
                                 error->message.find("unexpected compute thread-group size") !=
                                     std::string::npos,
                             "Mismatched reflected group must be rejected");
        const auto next = SceneGpuPrograms::Create(fixture.GetDevice(), artifacts);
        origo::core::Require(std::holds_alternative<rhi::RhiError>(next) &&
                                 std::holds_alternative<SceneGpuPrograms>(
                                     SceneGpuPrograms::Create(fixture.GetDevice(), artifacts)),
                             "Bad reflection must leave the next native pipeline call untouched");
        std::cout << "Reflected (32,1,1) group rejected before first pipeline call\n";
    }

    void CheckControlledRetirement(const SceneShaderArtifacts& artifacts)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        SharedScene setup;
        const auto gpu = Take(SceneGpu::Create(setup.scene, fixture.GetDevice(), artifacts));
        const auto first = Take(gpu->Publish(setup.queries));
        CheckEdit(setup.scene.DestroyInstance(setup.right));
        CheckEdit(setup.scene.DestroyMaterial(setup.blue));
        const auto tombstone = Take(gpu->Publish(setup.queries));
        const auto& state = RenderSceneTestAccess::Read(setup.scene);
        const auto requireOccupied = [&]
        {
            origo::core::Require(
                HasSceneError(setup.scene.CreateInstance({.geometry = setup.quad}),
                              SceneErrorKind::OutOfCapacity) &&
                    HasSceneError(setup.scene.CreateMaterial({}), SceneErrorKind::OutOfCapacity),
                "In-flight tombstones must retain both object slots");
        };
        CheckWork(gpu->CollectCompleted());
        requireOccupied();
        origo::core::Require(!state.materialMaps.Find(2) &&
                                 state.materialMaps.GetStats().retiring == 2,
                             "The in-flight original read must hold the retired range");
        fixture.Complete(first.point);
        CheckWork(gpu->CollectCompleted());
        requireOccupied();
        origo::core::Require(state.materialMaps.Find(2) == MaterialMapRange{2, 2},
                             "The last old read has completed and released its range");
        fixture.Complete(tombstone.point);
        CheckWork(gpu->CollectCompleted());
        const auto right = Take(setup.scene.CreateInstance({.geometry = setup.quad}));
        const auto blue = Take(setup.scene.CreateMaterial({{0, 0, 1, 1}}));
        origo::core::Require(right.GetSlot() == setup.right.GetSlot() &&
                                 right.GetGeneration() == setup.right.GetGeneration() + 1 &&
                                 blue.GetSlot() == setup.blue.GetSlot() &&
                                 blue.GetGeneration() == setup.blue.GetGeneration() + 1,
                             "Completion must release both tombstoned slots with new generations");
        std::cout << "Controlled completion: old map read and both tombstone slots respected\n";
    }

    void CheckReboundEndFailure(const SceneShaderArtifacts& artifacts)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        SharedScene setup;
        auto& scene = setup.scene;
        const auto gpu = Take(SceneGpu::Create(scene, fixture.GetDevice(), artifacts));
        const auto first = Take(gpu->Publish(setup.queries));
        const auto& state = RenderSceneTestAccess::Read(scene);
        CheckEdit(scene.SetInstanceGeometry(setup.right, setup.triangle));
        const auto work = Take(gpu->PrepareSceneSubmission(setup.queries));
        CheckWork(work->Record());
        fixture.FailNextEnd();
        const auto attempts = fixture.GetSubmitAttempts();
        origo::core::Require(
            std::holds_alternative<rhi::RhiError>(work->Submit()) &&
                HasSceneError(work->Submit(), SceneErrorKind::InvalidScene) &&
                fixture.GetSubmitAttempts() == attempts &&
                HasSceneError(gpu->PrepareRead(setup.queries), SceneErrorKind::InUse),
            "End failure must retain its lease without attempting native submit");
        CheckEdit(scene.SetTransform(setup.right, TranslateX(7)));
        Check(work->Cancel());
        const auto& right = state.instances[setup.right.GetSlot()];
        origo::core::Require(state.published->revision == first.revision &&
                                 state.sceneSubmissionSequence == first.sequence &&
                                 right.dirtyRevision == state.acceptedRevision &&
                                 right.value->sections.front().dirtyRevision != 0,
                             "Both accepted edits must survive confirmed cancellation");
        auto rebuilt = Take(gpu->PrepareSceneSubmission(setup.queries));
        const auto& frozen = SceneGpuTestAccess::Frozen(*rebuilt);
        origo::core::Require(frozen.instances.size() == 1 && frozen.materialMaps.size() == 1 &&
                                 frozen.instances.front().record.geometrySlot ==
                                     setup.triangle.GetSlot() &&
                                 frozen.instances.front().record.objectToWorld[3][0] == 7 &&
                                 frozen.materialMaps.front().materialSlot == setup.green.GetSlot(),
                             "Refrozen payload must use J, x=7 and the default green material");
        CheckWork(rebuilt->Record());
        const auto latest = Take(rebuilt->Submit());
        origo::core::Require(latest.sequence == first.sequence + 1 &&
                                 latest.revision == state.acceptedRevision &&
                                 fixture.GetSubmitAttempts() == attempts + 1,
                             "Recovered submission must publish latest revision exactly once");
        fixture.Complete(latest.point);
        CheckWork(gpu->CollectCompleted());
        std::cout
            << "End failure on rebind: zero native submits, latest J and x=7 published once\n";
    }

    void CheckSettlement(const SceneShaderArtifacts& artifacts)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        auto& device = fixture.GetDevice();
        auto scene = Take(RenderScene::Create({2, 2, 2, 2}));
        auto& state = RenderSceneTestAccess::Edit(scene);
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const std::array queries{SceneProbeQuery{0, 0}};
        origo::core::Require(HasSceneError(gpu->PrepareRead(queries), SceneErrorKind::InvalidScene),
                             "An uninitialized scene must reject read borrows");
        const auto abandoned = Take(gpu->PrepareSceneSubmission(queries));
        origo::core::Require(gpu->Close().has_value(), "A CPU-frozen candidate must block Close");
        CheckWork(abandoned->Record());
        Check(abandoned->Cancel());
        origo::core::Require(!state.published && state.sceneSubmissionSequence == 0,
                             "Cancellation cannot initialize the scene");
        const auto initial = Take(gpu->Publish(queries));
        origo::core::Require(initial.clearDispatches == 4,
                             "Rebuilding a cancelled first scene submission must clear all tables");
        fixture.Complete(initial.point);

        const auto outdatedRead = Take(gpu->PrepareRead(queries));
        const auto otherRead = Take(gpu->PrepareRead(queries));
        CheckWork(otherRead->Record());
        const auto read = Take(otherRead->Submit());
        fixture.Complete(read.point);
        const auto beforeStale = fixture.GetBeginAttempts();
        const auto stale = outdatedRead->Record();
        const auto* staleError = std::get_if<rhi::RhiError>(&stale);
        origo::core::Require(
            staleError && staleError->message.find("stale") != std::string::npos &&
                state.sceneSubmissionSequence == initial.sequence &&
                fixture.GetBeginAttempts() == beforeStale,
            "A read with stale table state must fail before borrowing the list at the same "
            "scene submission");
        Check(outdatedRead->Cancel());
        const auto onlyReader = Take(gpu->PrepareRead(queries));
        CheckWork(onlyReader->Record());
        origo::core::Require(gpu->Close().has_value(),
                             "A recorded read borrow alone must block Close");
        Check(onlyReader->Cancel());

        const auto a = Take(gpu->PrepareRead(queries));
        const auto b = Take(gpu->PrepareRead(queries));
        origo::core::Require(!scene.SetMaterialColor(material, {0, 1, 0, 1}),
                             "Stage green material");
        const auto replacement = Take(gpu->PrepareSceneSubmission(queries));
        const auto snapshot = std::array{fixture.GetBeginAttempts(), fixture.GetWriteAttempts(),
                                         fixture.GetWaitAttempts()};
        origo::core::Require(
            HasSceneError(replacement->Build(), SceneErrorKind::InUse) &&
                HasSceneError(gpu->PrepareRead(queries), SceneErrorKind::InUse) &&
                fixture.GetBeginAttempts() == snapshot[0] &&
                fixture.GetWriteAttempts() == snapshot[1] &&
                fixture.GetWaitAttempts() == snapshot[2] && gpu->Close().has_value(),
            "Two borrowed roots must block without writing, waiting or beginning another list");
        Check(a->Cancel());
        CheckWork(replacement->Record());

        const auto borrowed = Take(state.BorrowPublished());
        const auto beforeBlocked = fixture.GetSubmitAttempts();
        origo::core::Require(HasSceneError(replacement->Submit(), SceneErrorKind::InUse) &&
                                 fixture.GetSubmitAttempts() == beforeBlocked &&
                                 state.sceneSubmissionSequence == initial.sequence,
                             "An unsettled old borrow must reject admission before native submit");
        origo::core::Require(!state.SettleRead(borrowed, {SceneSubmitStatus::Cancelled}),
                             "Release the old borrow");
        const auto dispatches = fixture.GetDispatchAttempts();
        fixture.RejectNextSubmit();
        origo::core::Require(
            std::holds_alternative<rg::SubmitNotEnqueued>(replacement->Submit()) &&
                state.sceneSubmissionSequence == initial.sequence && gpu->Close().has_value(),
            "The same recorded replacement must retain its lease after a definite rejection");
        origo::core::Require(!scene.SetMaterialColor(material, {0, 0, 1, 1}),
                             "Edit while the first update is frozen");
        const auto green = Take(replacement->Submit());
        origo::core::Require(
            green.revision + 1 == state.acceptedRevision &&
                state.published->revision == green.revision &&
                state.materials[material.GetSlot()].dirtyRevision == state.acceptedRevision &&
                fixture.GetDispatchAttempts() == dispatches &&
                green.sequence == initial.sequence + 1,
            "Retry must submit the original batch once and preserve the later edit");
        origo::core::Require(
            HasSceneError(b->Record(), SceneErrorKind::StaleId),
            "The second root held during retry must remain bound to the old publication");
        Check(b->Cancel());

        const auto failed = Take(gpu->PrepareSceneSubmission(queries));
        CheckWork(failed->Record());
        fixture.FailNextEnd();
        const auto beforeEnd = fixture.GetSubmitAttempts();
        origo::core::Require(
            std::holds_alternative<rhi::RhiError>(failed->Submit()) &&
                HasSceneError(failed->Submit(), SceneErrorKind::InvalidScene) &&
                fixture.GetSubmitAttempts() == beforeEnd &&
                state.sceneSubmissionSequence == green.sequence && gpu->Close().has_value(),
            "End failure must leave cancel-only work without admitting GPU commands");
        origo::core::Require(
            HasSceneError(gpu->PrepareRead(queries), SceneErrorKind::InUse),
            "An in-flight frame and cancel-only frame must both retain their slots");
        origo::core::Require(!scene.SetMaterialColor(material, {1, 1, 0, 1}),
                             "Edit before confirming cancellation");
        Check(failed->Cancel());
        Check(failed->Cancel());
        const auto latest = Take(gpu->Publish(queries));
        origo::core::Require(
            latest.sequence == green.sequence + 1 && latest.revision == state.acceptedRevision &&
                latest.uploads == SceneUpdateCounts{0, 0, 1, 0} &&
                state.materials[material.GetSlot()].dirtyRevision == 0 &&
                fixture.GetWaitAttempts() == snapshot[2],
            "The rebuilt submission must publish only the latest edit without CPU waits");
        origo::core::Require(!gpu->Close(),
                             "Close must allow already submitted work to retire asynchronously");
        fixture.Complete(latest.point);
        CheckWork(gpu->CollectCompleted());
        origo::core::Require(!fixture.HasBackendViolations(),
                             "No held resource may be reused before completion");
        std::cout << "Rejected admission, two held roots, first cancellation, exact batch retry, "
                     "End failure and delayed retirement passed\n";
    }

    void CheckPublishFailureRecovery(const SceneShaderArtifacts& artifacts)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        auto scene = Take(RenderScene::Create({1, 1, 1, 1}));
        const auto gpu = Take(SceneGpu::Create(scene, fixture.GetDevice(), artifacts));
        const auto& state = RenderSceneTestAccess::Read(scene);
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));

        fixture.RejectNextSubmit();
        const auto rejected = gpu->Publish({});
        const auto* rejection = std::get_if<rg::SubmitNotEnqueued>(&rejected);
        origo::core::Require(
            rejection && rejection->error.operation == "fake submit" && !state.published &&
                state.sceneSubmissionSequence == 0 && fixture.GetSubmitAttempts() == 1,
            "Publish must report the rejection and cancel the unsubmitted first scene submission");

        CheckEdit(scene.SetMaterialColor(material, {0, 1, 0, 1}));
        fixture.FailNextEnd();
        const auto unfinished = gpu->Publish({});
        const auto* endError = std::get_if<rhi::RhiError>(&unfinished);
        origo::core::Require(
            endError && endError->operation == "fake end" && !state.published &&
                state.sceneSubmissionSequence == 0 && fixture.GetSubmitAttempts() == 1,
            "Publish must cancel after End fails without attempting native submission");

        CheckEdit(scene.SetMaterialColor(material, {0, 0, 1, 1}));
        const auto published = Take(gpu->Publish({}));
        origo::core::Require(
            published.sequence == 1 && published.revision == state.acceptedRevision &&
                published.clearDispatches == 4 &&
                published.uploads == SceneUpdateCounts{0, 0, 1, 0} &&
                fixture.GetSubmitAttempts() == 2,
            "Publish must rebuild from the latest edit and still initialize the tables");
        fixture.Complete(published.point);
        CheckWork(gpu->CollectCompleted());
        origo::core::Require(!fixture.HasBackendViolations(),
                             "Publish must release its cancelled work");
        std::cout << "Publish cancelled rejected and unfinished batches before rebuilding scene "
                     "submission\n";
    }

    void CheckInspectionDescriptors(const SceneShaderArtifacts& artifacts,
                                    std::span<const std::byte> shader)
    {
        // The initial direct view uses 19 slots. This separate compute pass needs its own
        // raw SRV, even for the same version and range, plus one result UAV.
        constexpr uint32_t required = 21;
        for (const auto capacity : {required - 1, required})
        {
            rhi::test::TestDevice fixture(rhi::BindlessDesc{capacity, 8});
            auto& device = fixture.GetDevice();
            const auto reader = CreateGeometryReader(device, shader);
            auto scene = Take(RenderScene::Create({1, 1, 1, 6}));
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
            test::MakeInstance(scene, CreateCube(scene, material, 1));
            auto gpu = Take(SceneGpu::Create(scene, device, artifacts, 1024));
            rg::CapturePool pool(device, {1, sizeof(SceneTestAbi::GeometryProbeResult)});
            const SceneViewDesc view{.extent = {16, 16}};
            auto work = Take(gpu->PrepareSceneSubmission({}, SceneGpuView{view}));
            auto status =
                SceneGpuTestAccess::RecordInspection(*work, pool, {reader.GetHandle(), {0, 4}});
            if (capacity < required)
            {
                const auto& demand = std::get<SceneDescriptorCapacityError>(status);
                origo::core::Require(demand.required == required && demand.capacity == capacity &&
                                         !fixture.GetBeginAttempts(),
                                     "A second raw view must not be hidden by pass-local caching");
                Check(work->Cancel());
            }
            else
            {
                CheckWork(std::move(status));
                const auto frame = Take(work->Submit());
                fixture.Complete(frame.point);
                origo::core::Require(frame.raster.draws == 6 && frame.data->captures.size() == 1,
                                     "The exact-fit heap must record both consumers");
            }
            CheckWork(gpu->CollectCompleted());
            origo::core::Require(!gpu->Close() && !fixture.HasBackendViolations(),
                                 "Descriptor inspection did not settle");
        }
    }

    void CheckGeometryRetry(const SceneShaderArtifacts& artifacts)
    {
        using origo::core::Require;
        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        auto scene = Take(RenderScene::Create({1, 2, 1, 12}));
        const auto material = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        const auto a = CreateCube(scene, material, 1);
        const auto b = CreateCube(scene, material, 2);
        const auto instance = test::MakeInstance(scene, a);
        // A third frame lets the next prepare reach residency while both readers are in flight.
        auto gpu =
            Take(SceneGpu::Create(scene, fixture.GetDevice(), artifacts, 832, {.frameSlots = 3}));
        const auto initial = SceneGpuTestAccess::PrepareView(*gpu);
        CheckWork(initial->Record());
        fixture.RejectNextSubmit();
        const auto rejected = initial->Submit();
        Require(std::holds_alternative<rg::SubmitNotEnqueued>(rejected),
                "The first attempt must remain recorded");
        const auto commands = fixture.GetDispatchAttempts();
        const auto first = Take(initial->Submit());
        Require(first.raster.geometryUploads == 1 && first.raster.geometryClearDispatches == 1 &&
                    fixture.GetDispatchAttempts() == commands,
                "Retry recorded the same upload twice");
        fixture.Complete(first.point);
        const SceneViewDesc view{.extent = {16, 16}};
        const auto read = Take(gpu->Publish({}, false, SceneGpuView{view})).point;
        CheckEdit(scene.SetInstanceGeometry(instance, b));
        CheckEdit(scene.DestroyGeometry(a));
        const auto deletion = Take(gpu->Publish({}));
        const auto blocked = gpu->Publish({}, false, SceneGpuView{view});
        const auto* error = std::get_if<SceneResidencyError>(&blocked);
        const auto& state = RenderSceneTestAccess::Read(scene);
        Require(error && error->reason == SceneResidencyFailure::Retry && error->waitFor &&
                    error->waitFor->GetValue() == read.GetValue() &&
                    error->before.retiringBytes == 768 && error->geometry == b &&
                    state.sceneSubmissionSequence == deletion.sequence &&
                    state.published->revision == deletion.revision &&
                    state.acceptedRevision == deletion.revision,
                "Only the last reader may be a geometry retry point");
        fixture.Complete(read);
        const auto reused = Take(gpu->Publish({}, false, SceneGpuView{view}));
        Require(reused.sequence == deletion.sequence + 1 && !reused.uploadBytes &&
                    !reused.raster.geometryClearBytes && reused.raster.geometryUploads == 1,
                "Only the new geometry and address should be uploaded");
        fixture.Complete(reused.point);
        CheckWork(gpu->CollectCompleted());
    }

    void CheckUnknownExecution(const SceneShaderArtifacts& artifacts)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        auto scene = Take(RenderScene::Create({1, 1, 1, 6}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        test::MakeInstance(scene, CreateCube(scene, material, 1));
        const auto gpu = Take(SceneGpu::Create(scene, fixture.GetDevice(), artifacts, 1024));
        const auto work = SceneGpuTestAccess::PrepareView(*gpu);
        CheckWork(work->Record());
        fixture.FailNextSubmit(rhi::RhiErrorKind::ExecutionUnknown);
        const auto result = work->Submit();
        const auto* error = std::get_if<rhi::RhiError>(&result);
        const auto& state = RenderSceneTestAccess::Read(scene);
        origo::core::Require(
            error && error->kind == rhi::RhiErrorKind::ExecutionUnknown && !state.published &&
                state.sceneSubmissionSequence == 0 &&
                HasSceneError(gpu->PrepareSceneSubmission({}), SceneErrorKind::ExecutionUnknown) &&
                HasSceneError(gpu->PrepareRead({}), SceneErrorKind::ExecutionUnknown),
            "Execution uncertainty must isolate the frame and stop all new scene work");
        origo::core::Require(!gpu->Close(),
                             "A terminal outcome settles the pending batch for teardown");
        std::cout << "Execution-unknown quarantine passed\n";
    }
#endif
}

int wmain(int argc, wchar_t** argv)
try
{
    origo::core::Require(argc == 4 || argc == 5,
                         "usage: render-scene-gpu vulkan|d3d12|fake <shader directory> "
                         "<test shader directory> | --invalid-consumer <file>");
    const bool invalidConsumer = argc == 5;
    origo::core::Require(!invalidConsumer || std::wstring_view(argv[3]) == L"--invalid-consumer",
                         "Expected --invalid-consumer");
    const std::wstring_view backend = argv[1];
    const std::filesystem::path directory(argv[2]);
    const auto clear = Load(directory / "ClearSceneTable.orsc");
    const auto scatter = Load(directory / "ScatterSceneTable.orsc");
    const auto probe = Load(directory / "ProbeScene.orsc");
    const SceneShaderArtifacts artifacts{clear, scatter, probe};
    const auto geometry = Load(directory / "Geometry.orsc");
    const auto composite = Load(directory / "Composite.orsc");
    const auto clearGeometry = Load(directory / "ClearGeometry.orsc");
    const auto reset = Load(directory / "ClearCompactWork.orsc");
    const auto append = Load(directory / "AppendWork.orsc");
    const auto finalize = Load(directory / "FinalizeWork.orsc");
    const SceneShaderArtifacts raster{clear,         scatter, probe,  geometry, composite,
                                      clearGeometry, reset,   append, finalize};
#ifdef ORIGO_SCENE_FAKE_TESTS
    if (backend == L"fake")
    {
        CheckThreadGroupRejection(artifacts);
        CheckControlledRetirement(artifacts);
        CheckReboundEndFailure(artifacts);
        CheckSettlement(artifacts);
        CheckPublishFailureRecovery(artifacts);
        CheckInspectionDescriptors(raster,
                                   Load(std::filesystem::path(argv[3]) / "ProbeGeometry.orsc"));
        CheckGeometryRetry(raster);
        CheckUnknownExecution(raster);
        return 0;
    }
#endif
    origo::core::Require(backend == L"vulkan" || backend == L"d3d12", "Unknown backend");
    auto instance = Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    const rhi::BindlessDesc bindless{256, 8};
    auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindless})));
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "scene GPU test", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    const auto& adapter = device.GetAdapterInfo();
    std::cout << (backend == L"vulkan" ? "Vulkan: " : "D3D12: ") << adapter.name << '\n';
    if (adapter.driver)
    {
        std::cout << adapter.driver->name << ' ' << adapter.driver->info << '\n';
    }
    for (const auto& detail : adapter.backendDetails)
    {
        std::cout << detail.label << ": " << detail.value << '\n';
    }

    {
        const auto clearFixed = Load(directory / "ClearFixedWork.orsc");
        const auto buildFixed = Load(directory / "BuildFixedWork.orsc");
        const auto clearChecks = Load(directory / "ClearWorkChecks.orsc");
        const auto consume =
            Load(invalidConsumer ? std::filesystem::path(argv[4]) : directory / "ConsumeWork.orsc");
        auto detailed = raster;
        detailed.clearFixedWork = clearFixed;
        detailed.buildFixedWork = buildFixed;
        detailed.clearWorkChecks = clearChecks;
        detailed.consumeWork = consume;
        test::CheckDetailedWork(device, detailed, invalidConsumer);
    }
    if (invalidConsumer)
    {
        Check(std::move(device).Shutdown());
        return 0;
    }

    const auto geometryProbe = Load(std::filesystem::path(argv[3]) / "ProbeGeometry.orsc");
    const auto readWords = Load(std::filesystem::path(argv[3]) / "ReadSceneTableWords.orsc");
    {
        const auto tableReader = CreateTableReader(device, readWords, backend == L"vulkan");
        CheckFirstClear(device, artifacts, tableReader.GetHandle());
        CheckSharedMaterialRetirement(device, artifacts, tableReader.GetHandle());
        const auto reader = CreateGeometryReader(device, geometryProbe);
        CheckSharedGeometry(device, raster, reader.GetHandle(), tableReader.GetHandle(), false);
        CheckSharedGeometry(device, raster, reader.GetHandle(), tableReader.GetHandle(), true);
        CheckPublishedReuse(device, raster, reader.GetHandle(), tableReader.GetHandle(), false);
        CheckPublishedReuse(device, raster, reader.GetHandle(), tableReader.GetHandle(), true);
    }
    {
        const test::FixedWorkFixture work(device, argv[3]);
        CheckFixedGeometryWork(raster, work);
        test::CheckFrustum(raster, work);
        SceneGpuTestAccess::CheckSequenceCarry(device, raster);
    }
    CheckPublicPublication(device, artifacts);
    CheckEditBoundaries(device, artifacts);
    CheckFixedMapBases(device, artifacts);
    CheckMatrixAndScatterSplits(device, artifacts, true);
    CheckMatrixAndScatterSplits(device, artifacts, false);
    CheckSameAddressScatter(device, artifacts);
    CheckIncremental(device, artifacts);
    Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
