#include <ToolchainSample/WriteBuffer.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>
#include <origo/math/Math.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>
#include <origo/shader/ShaderContainer.h>

#if ORIGO_WRITE_BUFFER_HAS_RENDERGRAPH
#include <origo/rendergraph/Execution.h>
#endif

#include <array>
#include <bit>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo;
    namespace ids = shader::ids::ToolchainSample::WriteBuffer;

    constexpr uint64_t kPassRangeBytes = 256;
    constexpr size_t kThreadCount = 8;
    constexpr size_t kOutputWords = kThreadCount + 9;
    constexpr uint64_t kOutputBytes = kOutputWords * sizeof(uint32_t);
    constexpr uint64_t kTimeoutNs = 5'000'000'000;

    void Check(const std::optional<rhi::RhiError>& error)
    {
        if (error)
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
    }

    template <typename T, typename... Other> T Take(std::variant<T, Other...> result)
    {
        if (auto* error = std::get_if<rhi::RhiError>(&result))
        {
            Check(*error);
        }
        return std::get<T>(std::move(result));
    }

    std::array<rhi::OwnedComputePipeline, 2> LoadPipelines(rhi::Device& device,
                                                           const std::filesystem::path& artifact)
    {
        const auto loaded = core::ReadBinaryFile(artifact);
        if (const auto* error = std::get_if<core::BinaryFileError>(&loaded))
        {
            throw std::runtime_error(*error == core::BinaryFileError::Open
                                         ? "cannot open WriteBuffer.orsc"
                                         : "cannot read WriteBuffer.orsc");
        }
        const auto opened = shader::ShaderContainer::Open(std::get<std::vector<std::byte>>(loaded));
        if (const auto* error = std::get_if<shader::ContainerError>(&opened))
        {
            throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
        }
        const auto& container = std::get<shader::ShaderContainer>(opened);
        const auto strategy = device.GetBindlessInfo()->strategy;
        const bool vulkan = strategy == rhi::BindlessStrategy::VulkanMutableV1;
        const auto create = [&](uint64_t variantId, uint32_t passBytes, uint32_t pushBytes)
        {
            const auto found = container.FindEntry(
                {ids::kProgramId, ids::kLayoutSignature},
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 variantId, shader::ShaderStage::Compute});
            if (const auto* error = std::get_if<shader::ContainerError>(&found))
            {
                throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
            }
            const auto& entry = std::get<shader::ShaderEntry>(found);
            return Take(device.CreateComputePipeline(
                {{rhi::ShaderStage::Compute,
                  vulkan ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                  strategy, entry.entryPoint, entry.bytecode, passBytes, pushBytes},
                 entry.threadGroupSize}));
        };
        return {create(ids::kDefaultVariantId, ids::kDefaultComputePassSizeBytes,
                       ids::kDefaultComputePushSizeBytes),
                create(ids::kBoostedVariantId, ids::kBoostedComputePassSizeBytes,
                       ids::kBoostedComputePushSizeBytes)};
    }

    void VerifyOutput(std::span<const std::byte> bytes, uint32_t base, const char* variant)
    {
        std::array<uint32_t, kOutputWords> actual{};
        if (bytes.size() != sizeof(actual))
        {
            throw std::runtime_error("unexpected readback size");
        }
        std::memcpy(actual.data(), bytes.data(), bytes.size());
        const auto expect = [&](size_t index, uint32_t value)
        {
            if (actual[index] != value)
            {
                throw std::runtime_error(std::string(variant) + " word " + std::to_string(index) +
                                         ": expected " + std::to_string(value) + ", got " +
                                         std::to_string(actual[index]));
            }
        };
        for (uint32_t i = 0; i < kThreadCount; ++i)
        {
            expect(i, 3 * i + base);
        }
        constexpr std::array diagnostic{3.f, 4.f, 5.f, 17.f, 23.f, 13.f, 23.f, 38.f, 1.f};
        for (size_t i = 0; i < diagnostic.size(); ++i)
        {
            expect(kThreadCount + i, std::bit_cast<uint32_t>(diagnostic[i]));
        }
        std::cout << variant << ": 3*i+" << base << "; matrix product (13,23,38,1)\n";
    }

#if ORIGO_WRITE_BUFFER_HAS_RENDERGRAPH
    void CheckGraphWriteBuffer(rhi::Device& device,
                               const std::array<rhi::OwnedComputePipeline, 2>& pipelines,
                               const ToolchainAbi::Transform& pass,
                               std::span<const std::byte> records,
                               std::span<const std::byte> nested)
    {
        using namespace rendergraph;
        using enum rhi::BufferUsage;
        using Stage = rhi::PipelineStage;
        const rhi::BufferDesc uploadDesc{records.size() + nested.size(), rhi::MemoryUsage::Upload,
                                         CopySource};
        const rhi::BufferDesc constantsDesc{kPassRangeBytes, rhi::MemoryUsage::Dynamic,
                                            ConstantBuffer};
        const rhi::BufferDesc readbackDesc{kOutputBytes, rhi::MemoryUsage::Readback,
                                           CopyDestination};
        auto upload = Take(device.CreateBuffer(uploadDesc));
        auto constants = Take(device.CreateBuffer(constantsDesc));
        auto readbackA = Take(device.CreateBuffer(readbackDesc));
        auto readbackB = Take(device.CreateBuffer(readbackDesc));
        ImportedResource uploadState(upload.GetHandle());
        ImportedResource constantsState(constants.GetHandle());
        ImportedResource readbackStateA(readbackA.GetHandle());
        ImportedResource readbackStateB(readbackB.GetHandle());
        std::array<std::byte, kPassRangeBytes> passBytes{};
        std::memcpy(passBytes.data(), &pass, sizeof(pass));
        Check(uploadState.WriteBuffer(device, 0, records));
        Check(uploadState.WriteBuffer(device, records.size(), nested));
        Check(constantsState.WriteBuffer(device, 0, passBytes));

        TransientPool pool(device);
        Graph graph;
        const auto source =
            graph.ImportBuffer("Upload", upload.GetHandle(), uploadDesc, uploadState.GetSnapshot());
        const auto passData = graph.ImportBuffer("Constants", constants.GetHandle(), constantsDesc,
                                                 constantsState.GetSnapshot());
        const auto outA =
            graph.ImportBuffer("Default readback", readbackA.GetHandle(), readbackDesc, {});
        const auto outB =
            graph.ImportBuffer("Boosted readback", readbackB.GetHandle(), readbackDesc, {});
        const auto inputA = graph.CreateBuffer(
            "Records", {records.size(), rhi::MemoryUsage::GpuOnly, CopyDestination | ShaderRead});
        const auto inputB = graph.CreateBuffer(
            "Nested", {nested.size(), rhi::MemoryUsage::GpuOnly, CopyDestination | ShaderRead});
        const auto copy = graph.AddPass("Upload", PassKind::Copy);
        const auto recordsIn =
            graph.Read(copy, source, {Usage::CopySource}, rhi::BufferRange{0, records.size()});
        const auto nestedIn = graph.Read(copy, source, {Usage::CopySource},
                                         rhi::BufferRange{records.size(), nested.size()});
        const auto recordsOut =
            graph.Write(copy, inputA, {Usage::CopyDestination}, rhi::BufferRange{0, records.size()},
                        WriteCoverage::FullOverwrite);
        const auto nestedOut =
            graph.Write(copy, inputB, {Usage::CopyDestination}, rhi::BufferRange{0, nested.size()},
                        WriteCoverage::FullOverwrite);
        std::vector<PassCallback> callbacks{
            {copy, CopyCallback{[&](CopyContext& context)
                                {
                                    Check(context.CopyBuffer(recordsIn, recordsOut.token,
                                                             {0, 0, records.size()}));
                                    Check(context.CopyBuffer(nestedIn, nestedOut.token,
                                                             {records.size(), 0, nested.size()}));
                                }}}};
        constexpr rhi::BufferRange resultBytes{0, kOutputBytes};
        constexpr rhi::BufferRange constantBytes{0, kPassRangeBytes};
        const auto addVariant = [&](BufferVersion host, size_t variant)
        {
            const auto output =
                graph.CreateBuffer("Shader results", {kOutputBytes, rhi::MemoryUsage::GpuOnly,
                                                      CopySource | ShaderReadWrite});
            const auto shaderPass =
                graph.AddPass(variant == 0 ? "Default" : "Boosted", PassKind::Compute);
            const auto readRecords = graph.Read(shaderPass, recordsOut.version,
                                                {Usage::ShaderResource, Stage::ComputeShader},
                                                rhi::BufferRange{0, records.size()});
            const auto readNested = graph.Read(shaderPass, nestedOut.version,
                                               {Usage::ShaderResource, Stage::ComputeShader},
                                               rhi::BufferRange{0, nested.size()});
            const auto cb = graph.Read(
                shaderPass, passData, {Usage::ConstantBuffer, Stage::ComputeShader}, constantBytes);
            const auto written =
                graph.Write(shaderPass, output, {Usage::StructuredUav, Stage::ComputeShader},
                            resultBytes, WriteCoverage::FullOverwrite);
            const auto pipeline = pipelines[variant].GetHandle();
            callbacks.push_back(
                {shaderPass,
                 ComputeCallback{
                     [=](ComputeContext& context)
                     {
                         using Kind = rhi::DescriptorKind;
                         const ToolchainAbi::WriteBufferIndices indices{};
                         const std::array views{
                             ViewBinding{written.token, Kind::StructuredBufferUav,
                                         offsetof(ToolchainAbi::WriteBufferIndices, output),
                                         resultBytes, sizeof(uint32_t)},
                             ViewBinding{readRecords,
                                         Kind::StructuredBufferSrv,
                                         offsetof(ToolchainAbi::WriteBufferIndices, records),
                                         {0, records.size()},
                                         sizeof(ToolchainAbi::Transform)},
                             ViewBinding{readNested,
                                         Kind::StructuredBufferSrv,
                                         offsetof(ToolchainAbi::WriteBufferIndices, nested),
                                         {0, nested.size()},
                                         sizeof(ToolchainAbi::Nested)}};
                         Check(context.Dispatch(pipeline, {1, 1, 1},
                                                {ConstantBinding{cb, constantBytes},
                                                 core::Bytes(indices),
                                                 views,
                                                 {}}));
                     }}});
            const auto download = graph.AddPass("Readback", PassKind::Copy);
            const auto read =
                graph.Read(download, written.version, {Usage::CopySource}, resultBytes);
            const auto write = graph.Write(download, host, {Usage::CopyDestination}, resultBytes,
                                           WriteCoverage::FullOverwrite);
            callbacks.push_back(
                {download, CopyCallback{[=](CopyContext& context)
                                        {
                                            Check(context.CopyBuffer(
                                                read, write.token, {0, 0, resultBytes.sizeBytes}));
                                        }}});
            graph.Export(write.version, {Usage::HostRead}, resultBytes);
        };
        addVariant(outA, 0);
        addVariant(outB, 1);
        const std::array imports{ImportBinding{source.GetResourceIndex(), uploadState},
                                 ImportBinding{passData.GetResourceIndex(), constantsState},
                                 ImportBinding{outA.GetResourceIndex(), readbackStateA},
                                 ImportBinding{outB.GetResourceIndex(), readbackStateB}};
        const auto plan = std::get<ExecutionPlan>(graph.Compile());
        auto batch = Take(RecordOffscreen(plan, device, imports, callbacks, &pool));
        if (const auto error = batch.GetRecordingError())
        {
            Check(batch.Cancel());
            Check(error);
        }
        auto submitted = batch.Submit();
        if (const auto* retry = std::get_if<SubmitNotEnqueued>(&submitted))
        {
            const auto error = retry->error;
            Check(batch.Cancel());
            Check(error);
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&submitted))
        {
            if (error->kind != rhi::RhiErrorKind::DeviceLost &&
                error->kind != rhi::RhiErrorKind::ExecutionUnknown)
            {
                Check(batch.Cancel());
            }
            Check(*error);
        }
        const auto& sent = std::get<SubmittedGraph>(submitted);
        if (Take(device.GetGraphicsQueue().Wait(sent.point, kTimeoutNs)) !=
            rhi::CompletionStatus::Completed)
        {
            throw std::runtime_error("WriteBuffer graph timed out");
        }
        VerifyOutput(
            Take(device.MapReadback(sent.readbacks.at(0).buffer, sent.readbacks.at(0).record))
                .GetBytes(),
            54, "graph default");
        VerifyOutput(
            Take(device.MapReadback(sent.readbacks.at(1).buffer, sent.readbacks.at(1).record))
                .GetBytes(),
            65, "graph Boosted");
    }
#endif

    void CheckWriteBuffer(rhi::Device& device, const std::filesystem::path& artifact, bool graph)
    {
        using enum rhi::BufferUsage;
        using Stage = rhi::PipelineStage;
        constexpr rhi::AccessScope copied{Stage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope read{Stage::ComputeShader, rhi::Access::ShaderRead};
        constexpr rhi::AccessScope written{Stage::ComputeShader, rhi::Access::ShaderReadWrite};
        constexpr rhi::AccessScope copy{Stage::Copy, rhi::Access::CopyRead};
        constexpr rhi::AccessScope host{Stage::Host, rhi::Access::HostRead};
        static_assert(sizeof(ToolchainAbi::Transform) == 80 && sizeof(ToolchainAbi::Nested) == 320);
        ToolchainAbi::Transform pass{};
        const glm::mat4 transform{glm::vec4{2, 0, 0, 0}, glm::vec4{0, 3, 0, 0},
                                  glm::vec4{0, 0, 5, 0}, glm::vec4{7, 11, 13, 1}};
        // Only the packed scalar values cross the shader ABI, not the GLM object.
        pass.matrix =
            std::bit_cast<shader::ColumnMajorFloat4x4>(math::ToColumnMajorArray(transform));
        std::array<ToolchainAbi::Transform, 2> records{};
        records[0].translation = {{101, 102, 103}};
        records[0].weight = 104;
        records[1].translation = {{3, 4, 5}};
        records[1].weight = 17;
        std::array<ToolchainAbi::Nested, 2> nested{};
        float sentinel = 200;
        for (auto& record : nested)
        {
            for (auto& row : record.values)
            {
                for (auto& value : row)
                {
                    value.weight = sentinel++;
                }
            }
        }
        nested[1].values[1][0].weight = 23;

        auto pipelines = LoadPipelines(device, artifact);
        if (graph)
        {
#if ORIGO_WRITE_BUFFER_HAS_RENDERGRAPH
            CheckGraphWriteBuffer(device, pipelines, pass, core::Bytes(records),
                                  core::Bytes(nested));
            return;
#else
            throw std::runtime_error("RenderGraph is not enabled in this build");
#endif
        }
        auto staging = Take(device.CreateBuffer(
            {sizeof(records) + sizeof(nested), rhi::MemoryUsage::Upload, CopySource}));
        auto inputA = Take(device.CreateBuffer(
            {sizeof(records), rhi::MemoryUsage::GpuOnly, CopyDestination | ShaderRead}));
        auto inputB = Take(device.CreateBuffer(
            {sizeof(nested), rhi::MemoryUsage::GpuOnly, CopyDestination | ShaderRead}));
        auto constants =
            Take(device.CreateBuffer({kPassRangeBytes, rhi::MemoryUsage::Dynamic, ConstantBuffer}));
        Check(device.WriteBuffer(staging.GetHandle(), 0, core::Bytes(records)));
        Check(device.WriteBuffer(staging.GetHandle(), sizeof(records), core::Bytes(nested)));
        Check(device.WriteBuffer(constants.GetHandle(), 0, core::Bytes(pass)));
        auto srvA = Take(device.CreateStructuredBufferSrv(inputA.GetHandle(), {0, sizeof(records)},
                                                          sizeof(records[0])));
        auto srvB = Take(device.CreateStructuredBufferSrv(inputB.GetHandle(), {0, sizeof(nested)},
                                                          sizeof(nested[0])));
        const auto makeOutput = [&]
        {
            return Take(device.CreateBuffer(
                {kOutputBytes, rhi::MemoryUsage::GpuOnly, CopySource | ShaderReadWrite}));
        };
        const std::array outputs{makeOutput(), makeOutput()};
        const auto makeUav = [&](size_t i)
        {
            return Take(device.CreateStructuredBufferUav(outputs[i].GetHandle(), {0, kOutputBytes},
                                                         sizeof(uint32_t)));
        };
        const std::array uavs{makeUav(0), makeUav(1)};
        const std::array readbacks{Take(device.CreateReadbackBuffer(kOutputBytes)),
                                   Take(device.CreateReadbackBuffer(kOutputBytes))};
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        Check(list.CopyBuffer(staging.GetHandle(), inputA.GetHandle(), {0, 0, sizeof(records)}));
        Check(list.CopyBuffer(staging.GetHandle(), inputB.GetHandle(),
                              {sizeof(records), 0, sizeof(nested)}));
        Check(list.Barrier(inputA.GetHandle(), copied, read));
        Check(list.Barrier(inputB.GetHandle(), copied, read));
        const auto descriptors = [&](size_t i)
        {
            return std::array<rhi::DescriptorReference, 3>{uavs[i].GetHandle(), srvA.GetHandle(),
                                                           srvB.GetHandle()};
        };
        const auto indices = [&](size_t i)
        {
            return ToolchainAbi::WriteBufferIndices{
                Take(device.GetBindlessIndex(uavs[i].GetHandle())).GetValue(),
                Take(device.GetBindlessIndex(srvA.GetHandle())).GetValue(),
                Take(device.GetBindlessIndex(srvB.GetHandle())).GetValue(), 0};
        };
        const rhi::PassConstants passRange{constants.GetHandle(), 0, kPassRangeBytes};
        const auto dispatch = [&](size_t i, const rhi::BindingArguments& bindings)
        {
            Check(list.Dispatch(pipelines[i].GetHandle(), bindings, {1, 1, 1}));
            Check(list.Barrier(outputs[i].GetHandle(), written, copy));
            const auto copyRecord = Take(list.CopyBufferToReadback(
                outputs[i].GetHandle(), readbacks[i].GetHandle(), {0, 0, kOutputBytes}));
            Check(list.Barrier(readbacks[i].GetHandle(), copied, host));
            return copyRecord;
        };
        const auto defaultCopy = dispatch(0, {passRange, core::Bytes(indices(0)), descriptors(0)});
        const auto boostedCopy = dispatch(1, {passRange, core::Bytes(indices(1)), descriptors(1)});
        const auto submitted = Take(queue.Submit(std::move(list)));
        if (Take(queue.Wait(submitted, kTimeoutNs)) != rhi::CompletionStatus::Completed)
        {
            throw std::runtime_error("WriteBuffer timed out");
        }
        VerifyOutput(Take(device.MapReadback(readbacks[0].GetHandle(), defaultCopy)).GetBytes(), 54,
                     "default");
        VerifyOutput(Take(device.MapReadback(readbacks[1].GetHandle(), boostedCopy)).GetBytes(), 65,
                     "Boosted");
    }
}

int wmain(int argc, wchar_t** argv)
try
{
    if ((argc != 3 && (argc != 4 || std::wstring_view(argv[3]) != L"--graph")) ||
        (std::wstring_view(argv[1]) != L"vulkan" && std::wstring_view(argv[1]) != L"d3d12"))
    {
        throw std::runtime_error(
            "usage: origo-write-buffer-readback vulkan|d3d12 <WriteBuffer.orsc> [--graph]");
    }
    const auto backend = std::wstring_view(argv[1]) == L"vulkan" ? rhi::BackendKind::Vulkan
                                                                 : rhi::BackendKind::D3D12;
    auto instance = Take(rhi::Instance::Create({backend}));
    constexpr rhi::BindlessDesc bindless{8, 3};
    auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindless})));
    if (selection.attempts.empty())
    {
        std::cout << rhi::DescribeSelectionFailure(selection, "WriteBuffer device").message << '\n';
        return 77;
    }
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "WriteBuffer device", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    std::cout << device.GetAdapterInfo().name << '\n';
    for (const auto& detail : device.GetAdapterInfo().backendDetails)
    {
        std::cout << detail.key << '=' << detail.value << '\n';
    }
    CheckWriteBuffer(device, argv[2], argc == 4);
    Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
