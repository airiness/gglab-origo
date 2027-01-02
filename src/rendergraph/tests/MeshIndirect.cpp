#include <BindlessProbe/DrawMeshWork.h>
#include <BindlessProbe/GenerateMeshWork.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo;
    using namespace origo::rendergraph;
    using core::Require;
    using rhi::tests::Check;
    using Stage = rhi::PipelineStage;
    using Kind = rhi::DescriptorKind;
    using Flag = rhi::BufferUsage;
    using Memory = rhi::MemoryUsage;
    using Push = BindlessProbeAbi::MeshWorkPush;
    namespace produce = shader::ids::BindlessProbe::GenerateMeshWork;
    namespace consume = shader::ids::BindlessProbe::DrawMeshWork;

    constexpr uint32_t kFaces = 6;
    constexpr uint32_t kCapacity = 2 * kFaces;
    constexpr uint32_t kSize = 64;
    constexpr uint32_t kRowBytes = kSize * sizeof(std::array<uint8_t, 4>);
    constexpr uint32_t kItemBytes = 4 * sizeof(uint32_t);
    constexpr rhi::BufferRange kScene{0, (2 + 4 * kCapacity) * kItemBytes};
    constexpr rhi::BufferRange kWork{0, (kCapacity * kItemBytes)};
    // Requested, effective, dropped, incomplete and an unused count precede the record.
    constexpr rhi::BufferRange kRecord{5 * sizeof(uint32_t), sizeof(rhi::MeshIndirectRecord)};
    constexpr rhi::BufferRange kWords{0, kRecord.offsetBytes + kRecord.sizeBytes};
    constexpr AccessUse kUav{Usage::StructuredUav, Stage::ComputeShader};
    constexpr AccessUse kMesh{Usage::ShaderResource, Stage::MeshShader};
    constexpr auto kFull = WriteCoverage::FullOverwrite;
    const rhi::TextureDesc kTarget{kSize, kSize};
    const rhi::BufferDesc kList{kWork.sizeBytes, Memory::GpuOnly,
                                Flag::ShaderReadWrite | Flag::ShaderRead | Flag::CopyDestination |
                                    Flag::CopySource};

    struct Input
    {
        const char* name;
        uint32_t mask;
        uint32_t capacity = kCapacity;
        uint32_t countWord = 1;
        uint32_t groupLimit = kCapacity;
        bool stale = false;
    };
    constexpr Input kInputs[]{{"A", 1, kCapacity, 0},
                              {"AOne", 1},
                              {"B", 2},
                              {"stale", 2, kCapacity, 1, kCapacity, true},
                              {"B2", 2},
                              {"empty", 0},
                              {"full", 3},
                              {"overflow", 3, kFaces},
                              {"clamped", 3, kCapacity, 1, kFaces},
                              {"restore", 3}};

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        if (auto* value = std::get_if<T>(&result))
        {
            return std::move(*value);
        }
        if constexpr ((std::is_same_v<Errors, rhi::RhiError> || ...))
        {
            if (auto* error = std::get_if<rhi::RhiError>(&result))
            {
                Check(*error);
            }
        }
        if constexpr ((std::is_same_v<Errors, GraphDiagnostic> || ...))
        {
            if (auto* error = std::get_if<GraphDiagnostic>(&result))
            {
                std::cerr << "graph error " << static_cast<int>(error->code) << '\n';
            }
        }
        throw std::runtime_error("mesh graph input or execution failed");
    }

    struct Pipelines
    {
        rhi::OwnedComputePipeline compute;
        rhi::OwnedMeshPipeline mesh;
    };

    Pipelines Load(rhi::Device& device, const std::filesystem::path& directory)
    {
        const auto info = device.GetBindlessInfo().value();
        const auto& limits = info.meshShader.value();
        Require(limits.groupCount[0] >= kCapacity && limits.totalGroupCount >= kCapacity &&
                    limits.groupCount[1] && limits.groupCount[2],
                "insufficient mesh grid");
        const auto csBytes = Take(core::ReadBinaryFile(directory / "GenerateMeshWork.orsc"));
        const auto msBytes = Take(core::ReadBinaryFile(directory / "DrawMeshWork.orsc"));
        const auto producer = Take(shader::ShaderContainer::Open(csBytes));
        const auto consumer = Take(shader::ShaderContainer::Open(msBytes));
        const bool vk = info.strategy == rhi::BindlessStrategy::VulkanMutableV1;
        const auto key = [&](uint64_t variant, shader::ShaderStage stage)
        {
            return shader::ShaderKey{vk ? shader::TargetProfile::VulkanSpirv16
                                        : shader::TargetProfile::D3d12Sm66,
                                     vk ? shader::BindingStrategy::VulkanMutableV1
                                        : shader::BindingStrategy::D3d12DirectV1,
                                     variant, stage};
        };
        const auto cs =
            Take(producer.FindEntry({produce::kProgramId, produce::kLayoutSignature},
                                    key(produce::kDefaultVariantId, shader::ShaderStage::Compute)));
        const auto draw = [&](shader::ShaderStage stage)
        {
            return Take(consumer.FindEntry({consume::kProgramId, consume::kLayoutSignature},
                                           key(consume::kDefaultVariantId, stage)));
        };
        const auto ms = draw(shader::ShaderStage::Mesh);
        const auto ps = draw(shader::ShaderStage::Fragment);
        const auto describe = [&](const shader::ShaderEntry& entry, rhi::ShaderStage stage)
        {
            static_assert(produce::kDefaultComputePushSizeBytes == sizeof(Push) &&
                          produce::kDefaultComputePassSizeBytes == 0);
            if (stage != rhi::ShaderStage::Compute)
            {
                Require(entry.passSizeBytes == 0 && entry.pushSizeBytes == sizeof(Push),
                        "unexpected mesh work layout");
            }
            return rhi::PipelineShader{
                stage,
                vk ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                info.strategy,
                entry.entryPoint,
                entry.bytecode,
                0,
                sizeof(Push)};
        };
        std::cout << cs.entryPoint << " -> " << ms.entryPoint << " + " << ps.entryPoint << '\n';
        return {Take(device.CreateComputePipeline(
                    {describe(cs, rhi::ShaderStage::Compute), cs.threadGroupSize})),
                Take(device.CreateMeshPipeline(
                    {describe(ms, rhi::ShaderStage::Mesh), describe(ps, rhi::ShaderStage::Fragment),
                     ms.threadGroupSize, ms.maxOutputVertices, ms.maxOutputPrimitives}))};
    }

    struct External
    {
        External(rhi::Device& device, const rhi::BufferDesc& desc)
            : buffer(Take(device.CreateBuffer(desc))), state(buffer.GetHandle())
        {
        }
        rhi::OwnedBuffer buffer;
        ImportedResource state;
    };

    struct Frame
    {
        BufferVersion Import(std::string name, const rhi::BufferDesc& desc, External& owner)
        {
            const auto version = graph.ImportBuffer(std::move(name), owner.buffer.GetHandle(), desc,
                                                    owner.state.GetSnapshot());
            AddImportBinding(imports, {version.GetResourceIndex(), owner.state});
            return version;
        }

        BufferVersion Create(std::string name, const rhi::BufferDesc& desc,
                             std::span<const std::byte> data = {})
        {
            auto& owner = buffers.emplace_back(device, desc);
            if (!data.empty())
            {
                Check(owner.state.WriteBuffer(device, 0, data));
            }
            return Import(std::move(name), desc, owner);
        }

        ResourceIndex Readback(BufferVersion version, rhi::BufferRange bytes)
        {
            const auto pass = graph.AddPass("Read statistics", PassKind::Copy);
            const auto host =
                Create("Statistics", {bytes.sizeBytes, Memory::Readback, Flag::CopyDestination});
            const auto src = graph.Read(pass, version, {Usage::CopySource}, bytes);
            const auto dst = graph.Write(pass, host, {Usage::CopyDestination}, bytes, kFull);
            callbacks.push_back(
                {pass,
                 CopyCallback{
                     [=](rendergraph::CopyContext& context)
                     { Check(context.CopyBuffer(src, dst.token, {0, 0, bytes.sizeBytes})); }}});
            graph.Export(dst.version, {Usage::HostRead}, bytes);
            return host.GetResourceIndex();
        }

        ResourceIndex Readback(TextureVersion color)
        {
            const auto footprint = Take(device.GetCopyFootprint(kTarget));
            const auto host =
                Create("Image", {footprint.sizeBytes, Memory::Readback, Flag::CopyDestination});
            const auto pass = graph.AddPass("Read pixels", PassKind::Copy);
            const auto src = graph.Read(pass, color, {Usage::CopySource}, TextureRange{});
            std::vector<rhi::BufferRange> rows;
            for (uint32_t row = 0; row < kSize; ++row)
            {
                rows.push_back({row * footprint.rowPitchBytes, kRowBytes});
            }
            const auto dst = graph.Write(pass, host, {Usage::CopyDestination}, rows, kFull);
            callbacks.push_back(
                {pass, CopyCallback{[=](rendergraph::CopyContext& context)
                                    {
                                        Check(context.CopyTextureToReadback(
                                            src, dst.token, {0, footprint.rowPitchBytes}));
                                    }}});
            graph.Export(dst.version, {Usage::HostRead}, rows);
            return host.GetResourceIndex();
        }

        rhi::Device& device;
        Graph graph;
        std::deque<External> buffers;
        std::vector<ImportBinding> imports;
        std::vector<PassCallback> callbacks;
    };

    void CheckDraw(const ExecutionPlan& plan, const ExecutionBatch& batch, ResourceIndex work,
                   ResourceIndex words, bool stale, bool stats)
    {
        const auto& run = batch.GetRunRecord();
        Require(run.commands.size() == 2 && run.commands[0].pass == 1 &&
                    run.commands[1].pass == 2 &&
                    std::get<std::array<uint32_t, 3>>(run.commands[0].arguments) ==
                        std::array<uint32_t, 3>{1, 1, 1} &&
                    run.commands[0].accesses == std::vector<size_t>{0, 1, 2} &&
                    run.commands[1].accesses == std::vector<size_t>{0, 1, 2, 3},
                "wrong recorded command or binding order");
        const auto& draw = std::get<RecordedMeshDraw>(run.commands[1].arguments);
        Require(draw.argumentAccess == 1 && draw.bytes == kRecord, "wrong indirect record");
        Require(run.point.has_value(), "missing graphics submission point");
        const auto& sync = batch.GetSynchronization();
        const auto& pass = plan.GetPasses()[2];
        const auto edge = [&](size_t producer, size_t consumer, VersionId version,
                              rhi::BufferRange range, rhi::AccessScope destination)
        {
            const auto& read = pass.accesses.at(consumer);
            const auto& write = plan.GetPasses()[1].accesses.at(producer);
            return write.output == version && read.input == version && read.sources.size() == 1 &&
                   read.sources.front().range == ResourceRange{range} &&
                   read.sources.front().version == version.version &&
                   read.sources.front().producer == 1 &&
                   std::ranges::any_of(
                       run.barriers,
                       [&](const RecordedBarrier& emitted)
                       {
                           const auto& barrier = emitted.barrier;
                           return !emitted.capture && barrier.resource == version.resource &&
                                  barrier.beforePass == 2 &&
                                  barrier.source ==
                                      rhi::AccessScope{Stage::ComputeShader,
                                                       rhi::Access::ShaderReadWrite} &&
                                  barrier.destination == destination &&
                                  std::ranges::any_of(
                                      barrier.hazards,
                                      [&](size_t id)
                                      {
                                          const auto& hazard = sync.hazards.at(id);
                                          return hazard.kind == HazardKind::ReadAfterWrite &&
                                                 hazard.resource == version.resource &&
                                                 hazard.earlier ==
                                                     AccessLocation{Boundary::Pass, 1, producer} &&
                                                 hazard.later ==
                                                     AccessLocation{Boundary::Pass, 2, consumer};
                                      });
                       });
        };
        Require(edge(2, 1, {words, 1}, kRecord,
                     {Stage::DrawIndirect, rhi::Access::IndirectArgumentRead}),
                "missing command read");
        Require(edge(1, 3, {work, 2}, kWork, {Stage::MeshShader, rhi::Access::ShaderRead}) ==
                    !stale,
                "unexpected list producer");
        const auto selected = pass.accesses.at(3).input;
        if (stale)
        {
            Require(selected.resource != work && selected.version == 0 &&
                        pass.accesses.at(3).sources.at(0).importedRevision.has_value(),
                    "expected previous A");
        }
        if (stats)
        {
            Require(
                run.inputStatus == ShaderInputStatus::Available && run.shaderInputs.size() == 2 &&
                    run.shaderInputs[0].commandIndex == 0 &&
                    run.shaderInputs[0].programId == produce::kProgramId &&
                    std::get<RecordedView>(run.shaderInputs[0].fields.at(0).value).access == 1 &&
                    std::get<RecordedView>(run.shaderInputs[0].fields.at(1).value).access == 2 &&
                    run.shaderInputs[1].commandIndex == 1 &&
                    run.shaderInputs[1].programId == consume::kProgramId &&
                    std::get<RecordedView>(run.shaderInputs[1].fields.at(1).value).access == 3,
                "missing mesh work binding");
            std::cout << DumpGraph(plan) << DumpSynchronization(sync);
        }
        else
        {
            Require(run.inputStatus == ShaderInputStatus::NotRequested && run.shaderInputs.empty(),
                    "unexpected observation");
        }
        std::cout << "commands=dispatch,mesh-indirect list=" << work
                  << ".2 selected=" << selected.resource << '.' << selected.version
                  << " args=" << words << ".1 offset=" << draw.bytes.offsetBytes << '\n';
    }

    void Run(rhi::Device& device, TransientPool& pool, External& first, const Pipelines& pipelines,
             std::span<const std::byte> scene, const Input& input, bool stats, bool markers)
    {
        Frame frame{device};
        auto& graph = frame.graph;
        const auto models =
            frame.Create("Scene", {kScene.sizeBytes, Memory::Dynamic, Flag::ShaderRead}, scene);
        const auto list =
            &input == kInputs ? frame.Import("A", kList, first) : graph.CreateBuffer("Work", kList);
        const auto words = graph.CreateBuffer(
            "Words", {kWords.sizeBytes, Memory::GpuOnly,
                      Flag::ShaderReadWrite | Flag::IndirectArgument | Flag::CopySource});

        // The kernel updates a prefix. Initialize the whole view before declaring ReadWrite.
        const std::array<std::byte, kWork.sizeBytes> zeros{};
        const auto upload =
            frame.Create("Zeros", {kWork.sizeBytes, Memory::Upload, Flag::CopySource}, zeros);
        const auto init = graph.AddPass("Initialize list", PassKind::Copy);
        const auto src = graph.Read(init, upload, {Usage::CopySource}, kWork);
        const auto initialized = graph.Write(init, list, {Usage::CopyDestination}, kWork, kFull);
        frame.callbacks.push_back(
            {init,
             CopyCallback{
                 [=](rendergraph::CopyContext& context)
                 { Check(context.CopyBuffer(src, initialized.token, {0, 0, kWork.sizeBytes})); }}});

        const auto generate = graph.AddPass("Generate", PassKind::Compute);
        const auto data =
            graph.Read(generate, models, {Usage::ShaderResource, Stage::ComputeShader}, kScene);
        const auto work = graph.ReadWrite(generate, initialized.version, kUav, kWork);
        const auto args = graph.Write(generate, words, kUav, kWords, kFull);
        const Push request{.mask = input.mask,
                           .capacity = input.capacity,
                           .groupLimit = input.groupLimit,
                           .countWord = input.countWord};
        const std::array writes{
            ViewBinding{data, Kind::RawBufferSrv, offsetof(Push, sceneIndex), kScene},
            ViewBinding{work.token, Kind::StructuredBufferUav, offsetof(Push, listIndex), kWork,
                        sizeof(uint32_t)},
            ViewBinding{args.token, Kind::StructuredBufferUav, offsetof(Push, argumentIndex),
                        kWords, sizeof(uint32_t)}};
        const std::array outputFields{
            PushField{"list", offsetof(Push, listIndex), PushFieldKind::View},
            PushField{"arguments", offsetof(Push, argumentIndex), PushFieldKind::View}};
        const ShaderInputLayout outputs{produce::kProgramId, produce::kDefaultVariantId,
                                        outputFields};
        frame.callbacks.push_back(
            {generate, ComputeCallback{[&](ComputeContext& context)
                                       {
                                           Check(context.Dispatch(pipelines.compute.GetHandle(),
                                                                  {1, 1, 1},
                                                                  {.push = core::Bytes(request),
                                                                   .views = writes,
                                                                   .inputLayout = &outputs},
                                                                  "Generate mesh work"));
                                       }}});

        const auto draw = graph.AddPass("Draw", PassKind::Graphics);
        const auto target = graph.UseAttachment(draw, graph.CreateTexture("Color", kTarget), {},
                                                {.clearColor = {0, 0, 1, 1}});
        const auto indirect = graph.Read(draw, args.version, {Usage::IndirectArgument}, kRecord);
        const auto geometry = graph.Read(draw, models, kMesh, kScene);
        // The negative control legally binds a retained, completed A while generating B.
        const auto selected = input.stale ? frame.Import("Old A", kList, first) : work.version;
        const auto items = graph.Read(draw, selected, kMesh, kWork);
        const Push consumePush{.marker = markers};
        const std::array reads{
            ViewBinding{geometry, Kind::RawBufferSrv, offsetof(Push, sceneIndex), kScene},
            ViewBinding{items, Kind::RawBufferSrv, offsetof(Push, listIndex), kWork}};
        const std::array inputFields{
            PushField{"scene", offsetof(Push, sceneIndex), PushFieldKind::View},
            PushField{"list", offsetof(Push, listIndex), PushFieldKind::View}};
        const ShaderInputLayout inputs{consume::kProgramId, consume::kDefaultVariantId,
                                       inputFields};
        frame.callbacks.push_back(
            {draw,
             GraphicsCallback{
                 [&](GraphicsContext& context)
                 {
                     Check(context.DrawMeshIndirect(
                         target.token, pipelines.mesh.GetHandle(), indirect, {0, 0, kSize, kSize},
                         {0, 0, kSize, kSize},
                         {.push = core::Bytes(consumePush), .views = reads, .inputLayout = &inputs},
                         "Consume mesh work"));
                 }}});

        const auto image = frame.Readback(target.version);
        std::optional<ResourceIndex> listCopy, wordsCopy;
        if (stats)
        {
            listCopy = frame.Readback(work.version, kWork);
            wordsCopy = frame.Readback(args.version, kWords);
        }
        const auto plan = Take(graph.Compile());
        auto batch = Take(
            RecordOffscreen(plan, device, frame.imports, frame.callbacks,
                            RecordingOptions{.transients = &pool, .captureShaderInputs = stats}));
        if (const auto error = batch.GetRecordingError())
        {
            Check(batch.Cancel());
            Check(error);
        }
        auto result = batch.Submit();
        if (const auto* rejected = std::get_if<SubmitNotEnqueued>(&result))
        {
            Check(batch.Cancel());
            Check(rejected->error);
        }
        if (const auto* fault = std::get_if<rhi::RhiError>(&result))
        {
            if (batch.HasPendingList())
            {
                Check(batch.Cancel());
            }
            Check(*fault);
        }
        const auto submitted = Take(std::move(result));
        constexpr uint64_t waitNs = 5'000'000'000;
        Require(Take(device.GetGraphicsQueue().Wait(submitted.point, waitNs)) ==
                    rhi::CompletionStatus::Completed,
                "mesh graph timed out");
        std::cout << input.name << " completed=" << submitted.point.GetValue() << " stats=" << stats
                  << " markers=" << markers << '\n';
        CheckDraw(plan, batch, list.GetResourceIndex(), words.GetResourceIndex(), input.stale,
                  stats);
        Require(submitted.readbacks.size() == (stats ? 3u : 1u), "unexpected readback count");
        const auto save = [&](ResourceIndex index, const char* suffix)
        {
            const auto& copies = submitted.readbacks;
            const auto copy = std::ranges::find(copies, index, &RecordedReadback::resource);
            Require(copy != copies.end(), "missing readback");
            const auto mapping = Take(device.MapReadback(copy->buffer, copy->record));
            const auto bytes = mapping.GetBytes();
            std::ofstream file(std::filesystem::path("mesh-results") /
                                   (std::string(input.name) + suffix),
                               std::ios::binary);
            file.exceptions(std::ios::failbit | std::ios::badbit);
            if (index == image)
            {
                for (uint32_t row = 0; row < kSize; ++row)
                {
                    file.write(reinterpret_cast<const char*>(
                                   bytes.data() + row * mapping.GetLayout().rowPitchBytes),
                               kRowBytes);
                }
            }
            else
            {
                file.write(reinterpret_cast<const char*>(bytes.data()),
                           static_cast<std::streamsize>(bytes.size()));
            }
            file.close();
        };
        save(image, ".rgba");
        if (stats)
        {
            save(*listCopy, ".work");
            save(*wordsCopy, ".args");
        }
    }
}

int wmain(int argc, wchar_t** argv)
try
{
    Require(argc == 6, "usage: origo-graph-mesh-tests vulkan|d3d12 <shaders> <scene.bin> "
                       "work|identities|color <adapter>");
    const std::wstring_view backend = argv[1], mode = argv[4];
    Require(backend == L"vulkan" || backend == L"d3d12", "unknown backend");
    Require(mode == L"work" || mode == L"identities" || mode == L"color",
            "unknown observation mode");
    const auto request = rhi::ParseAdapterRequest(std::filesystem::path(argv[5]).string());
    Require(request.has_value(), "invalid adapter");
    const auto scene = Take(core::ReadBinaryFile(argv[3]));
    Require(scene.size() == kScene.sizeBytes, "expected the two-cube mesh scene");
    auto instance = Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    constexpr rhi::BindlessDesc bindless{64, 4, true};
    auto selection =
        rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindless})), request);
    if (selection.attempts.empty())
    {
        std::cout << rhi::DescribeSelectionFailure(selection, "mesh graph").message << '\n';
        return 77;
    }
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "mesh graph", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    const auto& gpu = device.GetAdapterInfo();
    std::cout << gpu.name << '\n';
    if (gpu.deviceLuid)
    {
        std::cout << "luid=" << rhi::FormatAdapterLuid(*gpu.deviceLuid) << '\n';
    }
    if (gpu.deviceUuid)
    {
        std::cout << "uuid=" << rhi::FormatAdapterUuid(*gpu.deviceUuid) << '\n';
    }
    {
        const auto pipelines = Load(device, argv[2]);
        TransientPool pool(device);
        External first(device, kList);
        Require(std::filesystem::create_directory("mesh-results"), "use a fresh output directory");
        for (const auto& input : kInputs)
        {
            Run(device, pool, first, pipelines, scene, input, mode != L"color",
                mode == L"identities");
        }
    }
    Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
