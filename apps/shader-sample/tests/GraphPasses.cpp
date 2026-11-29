#include <BindlessProbe/DrawGeneratedVertices.h>
#include <BindlessProbe/DualStageSampling.h>
#include <BindlessProbe/GenerateVertices.h>
#include <BindlessProbe/ReverseZ.h>
#include <BindlessProbe/ShiftGeneratedVertices.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace
{
    using namespace origo;
    using namespace origo::rendergraph;
    using Stage = rhi::PipelineStage;
    using Kind = rhi::DescriptorKind;
    using Format = rhi::TextureFormat;
    using rhi::BufferUsage;
    using rhi::MemoryUsage;
    using rhi::TextureUsage;
    using Pixel = std::array<uint8_t, 4>;

    constexpr Pixel kBlack{0, 0, 0, 255};
    constexpr Pixel kRed{255, 0, 0, 255};
    constexpr Pixel kCyan{0, 255, 255, 255};
    constexpr Pixel kBlue{0, 0, 255, 255};
    constexpr rhi::TextureDesc kTarget{32, 16};
    constexpr rhi::DrawArguments kDraw{
        .vertexCount = 3,
        .viewport = {0, 0, static_cast<float>(kTarget.width), static_cast<float>(kTarget.height)},
        .scissor = {0, 0, kTarget.width, kTarget.height}};
    constexpr uint64_t kWaitNs = 5'000'000'000;

    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    void Check(const std::optional<rhi::RhiError>& error)
    {
        if (error)
        {
            throw std::runtime_error(error->operation + ": " + error->message);
        }
    }

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            Check(*error);
        }
        return std::get<T>(std::move(result));
    }

    template <typename T> auto Bytes(const T& data)
    {
        return std::as_bytes(std::span{&data, 1});
    }

    struct Program
    {
        Program(rhi::Device& device, const std::filesystem::path& path, shader::ShaderIdentity id,
                uint64_t variant)
            : bytes(Read(path)), strategy(device.GetBindlessInfo()->strategy), identity(id),
              variant(variant)
        {
        }

        static std::string Read(const std::filesystem::path& path)
        {
            std::ifstream stream(path, std::ios::binary);
            Require(static_cast<bool>(stream), "could not open shader artifact");
            return {std::istreambuf_iterator<char>{stream}, {}};
        }

        shader::ShaderEntry Entry(shader::ShaderStage stage) const
        {
            const auto data = shader::ShaderContainer::Open(std::as_bytes(std::span(bytes)));
            Require(std::holds_alternative<shader::ShaderContainer>(data),
                    "invalid shader container");
            const bool vulkan = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            const auto entry = std::get<shader::ShaderContainer>(data).FindEntry(
                identity,
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 variant, stage});
            Require(std::holds_alternative<shader::ShaderEntry>(entry), "missing shader stage");
            return std::get<shader::ShaderEntry>(entry);
        }

        rhi::PipelineShader Describe(const shader::ShaderEntry& entry, rhi::ShaderStage stage,
                                     uint32_t pass, uint32_t push) const
        {
            return {stage,
                    strategy == rhi::BindlessStrategy::VulkanMutableV1
                        ? rhi::ShaderProfile::VulkanSpirv16
                        : rhi::ShaderProfile::D3d12Sm66,
                    strategy,
                    entry.entryPoint,
                    entry.bytecode,
                    pass,
                    push};
        }

        rhi::OwnedGraphicsPipeline Graphics(rhi::Device& device, uint32_t vsPass, uint32_t vsPush,
                                            uint32_t fsPass, uint32_t fsPush,
                                            std::optional<Format> depth = {}) const
        {
            return Take(device.CreateGraphicsPipeline(
                {.vertex = Describe(Entry(shader::ShaderStage::Vertex), rhi::ShaderStage::Vertex,
                                    vsPass, vsPush),
                 .fragment = Describe(Entry(shader::ShaderStage::Fragment),
                                      rhi::ShaderStage::Fragment, fsPass, fsPush),
                 .cullMode = rhi::CullMode::None,
                 .depthFormat = depth}));
        }

        std::string bytes;
        rhi::BindlessStrategy strategy;
        shader::ShaderIdentity identity;
        uint64_t variant;
    };

    struct ExternalBuffer
    {
        ExternalBuffer(rhi::Device& device, const rhi::BufferDesc& spec)
            : owned(Take(device.CreateBuffer(spec))), state(owned.GetHandle())
        {
        }
        rhi::OwnedBuffer owned;
        ImportedResource state;
    };

    struct Fixture
    {
        explicit Fixture(rhi::Device& device) : device(device), pool(device) {}

        TextureVersion Texture(std::string name, rhi::TextureDesc desc)
        {
            ++resourceCount;
            return graph.CreateTexture(std::move(name), {std::move(desc)});
        }

        TextureVersion Import(std::string name, rhi::TextureHandle handle,
                              const rhi::TextureDesc& desc, ImportedResource& state)
        {
            imports.push_back({resourceCount++, state});
            return graph.ImportTexture(std::move(name), handle, {desc}, state.GetSnapshot());
        }

        BufferVersion Buffer(std::string name, rhi::BufferDesc desc)
        {
            ++resourceCount;
            return graph.CreateBuffer(std::move(name), std::move(desc));
        }

        BufferVersion Import(std::string name, rhi::BufferDesc desc,
                             std::span<const std::byte> bytes = {})
        {
            auto& buffer = buffers.emplace_back(device, desc);
            if (!bytes.empty())
            {
                Check(buffer.state.WriteBuffer(device, 0, bytes));
            }
            imports.push_back({resourceCount++, buffer.state});
            return graph.ImportBuffer(std::move(name), buffer.owned.GetHandle(), desc,
                                      buffer.state.GetSnapshot());
        }

        void CopyBuffer(BufferVersion source, BufferVersion& destination, BufferRange range)
        {
            const auto pass = graph.AddPass("Upload buffer", PassKind::Copy);
            const auto read = graph.Read(pass, source, {Usage::CopySource}, range);
            const auto write = graph.Write(pass, destination, {Usage::CopyDestination}, range,
                                           WriteCoverage::FullOverwrite);
            callbacks.push_back({pass, CopyCallback{[=](CopyContext& context)
                                                    {
                                                        Check(context.CopyBuffer(
                                                            read, write.token,
                                                            {range.offsetBytes, range.offsetBytes,
                                                             range.sizeBytes}));
                                                    }}});
            destination = write.version;
        }

        void Capture(TextureVersion texture, const rhi::TextureDesc& desc = kTarget,
                     TextureRange range = {})
        {
            const auto footprint = Take(device.GetCopyFootprint(
                desc, rhi::TextureSubresource{range.firstMip, range.firstLayer}));
            const auto host = Import("Readback", {footprint.sizeBytes, MemoryUsage::Readback,
                                                  BufferUsage::CopyDestination});
            const auto pass = graph.AddPass("Read color", PassKind::Copy);
            const auto source = graph.Read(pass, texture, {Usage::CopySource}, range);
            const auto width = std::max(1u, desc.width >> range.firstMip);
            std::vector<BufferRange> rows(std::max(1u, desc.height >> range.firstMip));
            for (size_t row = 0; row < rows.size(); ++row)
            {
                rows[row] = {row * footprint.rowPitchBytes, width * sizeof(Pixel)};
            }
            const auto write = graph.Write(pass, host, {Usage::CopyDestination}, rows,
                                           WriteCoverage::FullOverwrite);
            callbacks.push_back(
                {pass, CopyCallback{[=](CopyContext& context)
                                    {
                                        Check(context.CopyTextureToReadback(
                                            source, write.token, {0, footprint.rowPitchBytes}));
                                    }}});
            graph.Export(write.version, {Usage::HostRead}, rows);
        }

        std::pair<SubmittedGraph, SynchronizationPlan>
        Run(CapturePool* captures = nullptr, std::span<const CaptureRequest> requests = {})
        {
            const auto plan = std::get<ExecutionPlan>(
                graph.Compile({.textureSubresources = true, .combinedShaderReadStages = true}));
            auto batch =
                captures ? Take(RecordOffscreen(graph, plan, device, imports, callbacks, &pool,
                                                *captures, requests))
                         : Take(RecordOffscreen(graph, plan, device, imports, callbacks, &pool));
            if (const auto error = batch.GetRecordingError())
            {
                static_cast<void>(batch.Cancel());
                Check(error);
            }
            auto submitted = batch.Submit();
            if (const auto* retry = std::get_if<SubmitNotEnqueued>(&submitted))
            {
                static_cast<void>(batch.Cancel());
                Check(retry->error);
            }
            if (const auto* fault = std::get_if<rhi::RhiError>(&submitted))
            {
                if (fault->kind != rhi::RhiErrorKind::DeviceLost &&
                    fault->kind != rhi::RhiErrorKind::ExecutionUnknown)
                {
                    static_cast<void>(batch.Cancel());
                }
                Check(*fault);
            }
            auto sent = std::get<SubmittedGraph>(std::move(submitted));
            Require(Take(device.GetGraphicsQueue().Wait(sent.point, kWaitNs)) ==
                        rhi::CompletionStatus::Completed,
                    "graph GPU work timed out");
            run = batch.GetRunRecord();
            return {std::move(sent), batch.GetSynchronization()};
        }

        void PixelAt(const RecordedReadback& image, uint32_t x, uint32_t y, Pixel expect)
        {
            auto mapping = Take(device.MapReadback(image.buffer, image.record));
            const auto bytes = mapping.GetBytes().subspan(
                y * mapping.GetLayout().rowPitchBytes + x * sizeof(Pixel), sizeof(Pixel));
            Require(std::ranges::equal(bytes, Bytes(expect)), "graph pixel did not match");
        }

        rhi::Device& device;
        TransientPool pool;
        Graph graph;
        std::deque<ExternalBuffer> buffers;
        std::vector<ImportBinding> imports;
        std::vector<PassCallback> callbacks;
        ResourceIndex resourceCount = 0;
        GraphRunRecord run;
    };

    void CheckGeneratedVertices(rhi::Device& device, const std::filesystem::path& shaders,
                                bool observe)
    {
        namespace cs = shader::ids::BindlessProbe::GenerateVertices;
        namespace gs = shader::ids::BindlessProbe::DrawGeneratedVertices;
        using Push = BindlessProbeAbi::GeneratedVerticesPush;
        constexpr uint32_t stride = sizeof(BindlessProbeAbi::GeneratedVertex);
        constexpr BufferRange range{0, 3 * stride};
        static_assert(range.sizeBytes == 48);
        const Program producer(device, shaders / "GenerateVertices.orsc",
                               {cs::kProgramId, cs::kLayoutSignature}, cs::kDefaultVariantId);
        const auto shaderEntry = producer.Entry(shader::ShaderStage::Compute);
        const auto compute = Take(device.CreateComputePipeline(
            {producer.Describe(shaderEntry, rhi::ShaderStage::Compute,
                               cs::kDefaultComputePassSizeBytes, cs::kDefaultComputePushSizeBytes),
             shaderEntry.threadGroupSize}));
        const auto graphics =
            Program(device, shaders / "DrawGeneratedVertices.orsc",
                    {gs::kProgramId, gs::kLayoutSignature}, gs::kDefaultVariantId)
                .Graphics(device, gs::kDefaultVertexPassSizeBytes, gs::kDefaultVertexPushSizeBytes,
                          gs::kDefaultFragmentPassSizeBytes, gs::kDefaultFragmentPushSizeBytes);
        Fixture fixture(device);
        auto& graph = fixture.graph;
        auto vertices = fixture.Buffer(
            "Generated vertices",
            {range.sizeBytes, MemoryUsage::GpuOnly,
             BufferUsage::ShaderRead | BufferUsage::ShaderReadWrite | BufferUsage::CopySource});
        std::vector<CaptureRequest> requests;
        for (uint32_t index = 0; index < 2; ++index)
        {
            const auto generate =
                graph.AddPass(index == 0 ? "Generate A" : "Generate B", PassKind::Compute);
            const auto write =
                graph.Write(generate, vertices, {Usage::StructuredUav, Stage::ComputeShader}, range,
                            WriteCoverage::FullOverwrite);
            vertices = write.version;
            requests.push_back({write.token, CapturePosition::After, range});
            const auto computeHandle = compute.GetHandle();
            fixture.callbacks.push_back(
                {generate,
                 ComputeCallback{[=](ComputeContext& context)
                                 {
                                     const Push push{.triangleIndex = index};
                                     const std::array views{ViewBinding{
                                         write.token, Kind::StructuredBufferUav,
                                         offsetof(Push, descriptorIndex), range, stride}};
                                     Check(context.Dispatch(computeHandle, {1, 1, 1},
                                                            {.push = Bytes(push), .views = views},
                                                            "Generate triangle"));
                                 }}});

            const auto target = fixture.Texture("Color", kTarget);
            const auto draw = graph.AddPass(index == 0 ? "Draw A" : "Draw B", PassKind::Graphics);
            const auto read =
                graph.Read(draw, vertices, {Usage::ShaderResource, Stage::VertexShader}, range);
            if (index == 0)
            {
                requests.push_back({read, CapturePosition::Before, range});
            }
            const auto color = graph.UseAttachment(draw, target, {}, {.clearColor = {0, 0, 0, 1}});
            const auto graphicsHandle = graphics.GetHandle();
            fixture.callbacks.push_back(
                {draw, GraphicsCallback{
                           [=](GraphicsContext& context)
                           {
                               const Push push{};
                               const std::array views{ViewBinding{read, Kind::StructuredBufferSrv,
                                                                  offsetof(Push, descriptorIndex),
                                                                  range, stride}};
                               Check(context.Draw(color.token, graphicsHandle, kDraw,
                                                  {.push = Bytes(push), .views = views},
                                                  "Draw triangle"));
                           }}});
            fixture.Capture(color.version);
        }

        // Duplicate the same observation without increasing its slot or byte budget.
        requests.push_back(requests.front());
        CapturePool captures(device, {3, 3 * range.sizeBytes});
        auto [output, sync] = observe ? fixture.Run(&captures, requests) : fixture.Run();
        const auto hazards = [&](HazardKind kind)
        {
            return std::ranges::count_if(sync.hazards,
                                         [kind](const GpuHazard& item)
                                         {
                                             return item.resource == 0 && item.kind == kind &&
                                                    item.later.boundary != Boundary::Capture;
                                         });
        };
        Require(hazards(HazardKind::ReadAfterWrite) == 2 &&
                    hazards(HazardKind::WriteAfterRead) == 1,
                "expected two compute-to-vertex and one vertex-to-compute dependency");
        fixture.PixelAt(output.readbacks.at(0), 5, 5, kRed);
        fixture.PixelAt(output.readbacks.at(0), 21, 5, kBlack);
        fixture.PixelAt(output.readbacks.at(1), 5, 5, kBlack);
        fixture.PixelAt(output.readbacks.at(1), 21, 5, kCyan);
        std::cout << "48-byte vertices: A red/black, B black/cyan\n";
        Require(fixture.run.point && fixture.run.point->GetValue() == output.point.GetValue() &&
                    fixture.run.commands.size() == 4 &&
                    fixture.run.commands[1].accesses.size() == 2,
                "runtime command, binding, and submission evidence is incomplete");
        if (observe)
        {
            Require(output.captures.size() == 3 && fixture.run.captures.size() == 3 &&
                        output.captures.front().GetCapture().requests.size() == 2,
                    "capture requests did not share only the identical copy");
            const auto producedA = Take(output.captures[0].Read());
            const auto drawnA = Take(output.captures[1].Read());
            const auto producedB = Take(output.captures[2].Read());
            constexpr std::array a{-0.875f, 0.75f, 1.0f,    0.0f,   -0.125f, 0.75f,
                                   1.0f,    0.0f,  -0.875f, -0.75f, 1.0f,    0.0f};
            constexpr std::array b{0.125f, 0.75f, 0.0f,   1.0f,   0.875f, 0.75f,
                                   0.0f,   1.0f,  0.125f, -0.75f, 0.0f,   1.0f};
            Require(producedA.bytes == drawnA.bytes &&
                        std::ranges::equal(producedA.bytes, Bytes(a)) &&
                        std::ranges::equal(producedB.bytes, Bytes(b)) &&
                        producedA.capture.version == drawnA.capture.version &&
                        producedA.capture.version != producedB.capture.version &&
                        producedB.point.GetValue() == output.point.GetValue(),
                    "pass observations disagreed with the reference versions or vertex bytes");
            std::cout << "Capture verified 48 bytes at after(Generate A), before(Draw A), and "
                         "after(Generate B)\n";
        }
        else
        {
            Require(output.captures.empty() && fixture.run.captures.empty() &&
                        sync.captures.empty(),
                    "disabled capture inserted observation work");
        }
    }

    void CheckInPlaceCapture(rhi::Device& device, const std::filesystem::path& shaders)
    {
        namespace init = shader::ids::BindlessProbe::GenerateVertices;
        namespace shift = shader::ids::BindlessProbe::ShiftGeneratedVertices;
        using Push = BindlessProbeAbi::GeneratedVerticesPush;
        constexpr auto stride = sizeof(BindlessProbeAbi::GeneratedVertex);
        constexpr BufferRange range{0, 3 * stride};
        const auto pipeline =
            [&](const char* file, shader::ShaderIdentity identity, uint64_t variant)
        {
            Program program(device, shaders / file, identity, variant);
            const auto entry = program.Entry(shader::ShaderStage::Compute);
            return Take(device.CreateComputePipeline(
                {program.Describe(entry, rhi::ShaderStage::Compute, 0, sizeof(Push)),
                 entry.threadGroupSize}));
        };
        const auto populate =
            pipeline("GenerateVertices.orsc", {init::kProgramId, init::kLayoutSignature},
                     init::kDefaultVariantId);
        const auto modify =
            pipeline("ShiftGeneratedVertices.orsc", {shift::kProgramId, shift::kLayoutSignature},
                     shift::kDefaultVariantId);
        Fixture fixture(device);
        auto& graph = fixture.graph;
        const auto buffer =
            fixture.Buffer("In-place vertices",
                           {range.sizeBytes, MemoryUsage::GpuOnly, BufferUsage::ShaderReadWrite});
        const auto initial = graph.AddPass("Populate", PassKind::Compute);
        const AccessUse uav{Usage::StructuredUav, Stage::ComputeShader};
        const auto written = graph.Write(initial, buffer, uav, range, WriteCoverage::FullOverwrite);
        const auto update = graph.AddPass("Shift in place", PassKind::Compute);
        const auto shifted = graph.ReadWrite(update, written.version, uav, range);
        const auto record =
            [&](PassHandle pass, AccessToken token, rhi::ComputePipelineHandle shader)
        {
            fixture.callbacks.push_back(
                {pass, ComputeCallback{
                           [=](ComputeContext& context)
                           {
                               const Push push{};
                               const std::array views{ViewBinding{token, Kind::StructuredBufferUav,
                                                                  offsetof(Push, descriptorIndex),
                                                                  range, stride}};
                               Check(context.Dispatch(shader, {1, 1, 1},
                                                      {.push = Bytes(push), .views = views}));
                           }}});
        };
        record(initial, written.token, populate.GetHandle());
        record(update, shifted.token, modify.GetHandle());
        const std::array requests{CaptureRequest{shifted.token, CapturePosition::Before, range},
                                  CaptureRequest{shifted.token, CapturePosition::After, range}};
        CapturePool captures(device, {2, 2 * range.sizeBytes});
        auto [output, sync] = fixture.Run(&captures, requests);
        const auto before = Take(output.captures.at(0).Read());
        const auto after = Take(output.captures.at(1).Read());
        Require(before.bytes.size() == range.sizeBytes && after.bytes.size() == range.sizeBytes &&
                    before.capture.version.version + 1 == after.capture.version.version &&
                    before.point.GetValue() == after.point.GetValue() &&
                    before.bytes != after.bytes,
                "before/after observations did not preserve separate contents and receipts");
        std::array<float, 12> expected{};
        std::memcpy(expected.data(), before.bytes.data(), before.bytes.size());
        for (size_t vertex = 0; vertex < 3; ++vertex)
        {
            expected[vertex * 4] += 1.0f;
        }
        Require(std::ranges::equal(after.bytes, Bytes(expected)) &&
                    std::get<rhi::BufferDesc>(fixture.run.allocatedResources.front().spec).usage ==
                        (BufferUsage::ShaderReadWrite | BufferUsage::CopySource) &&
                    sync.captures.size() == 2,
                "in-place GPU update or observation allocation was incorrect");
        std::cout << "In-place before/after copies verified against the same submission\n";
    }

    void CheckSampling(rhi::Device& device, const std::filesystem::path& shaders)
    {
        namespace ids = shader::ids::BindlessProbe::DualStageSampling;
        using Push = BindlessProbeAbi::SampledTextureIndices;
        constexpr auto stages = Stage::VertexShader | Stage::FragmentShader;
        auto graphics =
            Program(device, shaders / "DualStageSampling.orsc",
                    {ids::kProgramId, ids::kLayoutSignature}, ids::kDefaultVariantId)
                .Graphics(device, ids::kDefaultVertexPassSizeBytes,
                          ids::kDefaultVertexPushSizeBytes, ids::kDefaultFragmentPassSizeBytes,
                          ids::kDefaultFragmentPushSizeBytes);
        Fixture fixture(device);
        auto& graph = fixture.graph;
        constexpr rhi::TextureDesc texel{1, 1, Format::Rgba8Unorm,
                                         TextureUsage::CopyDestination | TextureUsage::Sampled};
        const auto footprint = Take(device.GetCopyFootprint(texel));
        constexpr std::array pixels{Pixel{0, 255, 0, 255}, Pixel{0, 0, 0, 255},
                                    Pixel{255, 64, 0, 255}};
        const uint64_t slot = std::max<uint64_t>(footprint.offsetAlignment, footprint.sizeBytes);
        std::vector<std::byte> data(static_cast<size_t>(slot * pixels.size()));
        for (size_t index = 0; index < pixels.size(); ++index)
        {
            const auto bytes = Bytes(pixels[index]);
            std::ranges::copy(bytes, data.data() + index * slot);
        }
        const auto staging = fixture.Import(
            "Texels", {data.size(), MemoryUsage::Upload, BufferUsage::CopySource}, data);
        auto image = fixture.Texture("Sampled texel", texel);
        const auto upload = [&](size_t index)
        {
            const auto offset = index * slot;
            const auto pass = graph.AddPass("Overwrite texel", PassKind::Copy);
            const auto read =
                graph.Read(pass, staging, {Usage::CopySource}, BufferRange{offset, sizeof(Pixel)});
            const auto write = graph.Write(pass, image, {Usage::CopyDestination}, TextureRange{},
                                           WriteCoverage::FullOverwrite);
            fixture.callbacks.push_back(
                {pass, CopyCallback{[=](CopyContext& context)
                                    {
                                        Check(context.CopyBufferToTexture(
                                            read, write.token, {offset, footprint.rowPitchBytes}));
                                    }}});
            image = write.version;
        };
        const auto draw = [&]
        {
            const auto target = fixture.Texture("Color", kTarget);
            const auto pass = graph.AddPass("Sample in vertex and fragment", PassKind::Graphics);
            const auto read = graph.Read(pass, image, {Usage::Sampled, stages}, TextureRange{});
            const auto color = graph.UseAttachment(pass, target, {}, {.clearColor = {0, 0, 0, 1}});
            const auto sampler = Take(device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp));
            const auto pipeline = graphics.GetHandle();
            fixture.callbacks.push_back(
                {pass, GraphicsCallback{
                           [=](GraphicsContext& context)
                           {
                               const Push push{};
                               const std::array views{ViewBinding{read, Kind::SampledTexture,
                                                                  offsetof(Push, textureIndex)}};
                               const std::array samplers{
                                   SamplerBinding{sampler, offsetof(Push, samplerIndex)}};
                               Check(context.Draw(
                                   color.token, pipeline, kDraw,
                                   {.push = Bytes(push), .views = views, .samplers = samplers}));
                           }}});
            fixture.Capture(color.version);
        };
        upload(0);
        draw();
        upload(1);
        upload(2);
        draw();
        const auto [output, sync] = fixture.Run();
        const auto multi =
            std::ranges::any_of(sync.barriers,
                                [=](const PlannedBarrier& barrier)
                                {
                                    return barrier.source.stage == stages &&
                                           barrier.destination.access == rhi::Access::CopyWrite;
                                });
        const auto same = std::ranges::any_of(
            sync.barriers,
            [](const PlannedBarrier& barrier)
            {
                return barrier.texture &&
                       barrier.texture->before == rhi::ImageLayout::CopyDestination &&
                       barrier.texture->after == rhi::ImageLayout::CopyDestination;
            });
        Require(multi && same, "missing reader scope or same-layout write dependency");
        fixture.PixelAt(output.readbacks.at(0), 5, 5, {0, 255, 0, 255});
        fixture.PixelAt(output.readbacks.at(0), 21, 5, kBlack);
        fixture.PixelAt(output.readbacks.at(1), 5, 5, kBlack);
        fixture.PixelAt(output.readbacks.at(1), 21, 5, {0, 64, 0, 255});
        std::cout << "vertex/fragment sampling and same-layout overwrites\n";
    }

    void CheckSubresourceSampling(rhi::Device& device, const std::filesystem::path& shaders)
    {
        namespace ids = shader::ids::BindlessProbe::DualStageSampling;
        using Push = BindlessProbeAbi::SampledTextureIndices;
        constexpr auto stages = Stage::VertexShader | Stage::FragmentShader;
        const auto graphics =
            Program(device, shaders / "DualStageSampling.orsc",
                    {ids::kProgramId, ids::kLayoutSignature}, ids::kDefaultVariantId)
                .Graphics(device, ids::kDefaultVertexPassSizeBytes,
                          ids::kDefaultVertexPushSizeBytes, ids::kDefaultFragmentPassSizeBytes,
                          ids::kDefaultFragmentPushSizeBytes);
        Fixture fixture(device);
        auto& graph = fixture.graph;
        auto desc = kTarget;
        desc.usage = desc.usage | TextureUsage::Sampled;
        desc.mipCount = 2;
        constexpr TextureRange sampledMip{.firstMip = 1};
        constexpr TextureRange targetMip{};
        const auto image = fixture.Texture("Mip chain", desc);
        const auto clear = graph.AddPass("Generate sampled mip", PassKind::Graphics);
        const auto initialized =
            graph.UseAttachment(clear, image, sampledMip, {.clearColor = {0, 1, 0, 1}});

        const auto draw = graph.AddPass("Sample mip 1 into mip 0", PassKind::Graphics);
        const auto sample =
            graph.Read(draw, initialized.version, {Usage::Sampled, stages}, sampledMip);
        const auto color =
            graph.UseAttachment(draw, initialized.version, targetMip, {.clearColor = {0, 0, 0, 1}});
        const auto sampler = Take(device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp));
        const auto pipeline = graphics.GetHandle();
        fixture.callbacks.push_back(
            {draw,
             GraphicsCallback{[=](GraphicsContext& context)
                              {
                                  const Push push{};
                                  const std::array views{ViewBinding{sample, Kind::SampledTexture,
                                                                     offsetof(Push, textureIndex)}};
                                  const std::array samplers{
                                      SamplerBinding{sampler, offsetof(Push, samplerIndex)}};
                                  Check(context.Draw(
                                      color.token, pipeline, kDraw,
                                      {.push = Bytes(push), .views = views, .samplers = samplers}));
                              }}});
        fixture.Capture(color.version, desc, targetMip);
        const std::array observations{
            CaptureRequest{color.token, CapturePosition::After, targetMip}};
        CapturePool captures(device, {1, Take(device.GetCopyFootprint(desc)).sizeBytes});

        auto [output, sync] = fixture.Run(&captures, observations);
        const auto observed = Take(output.captures.at(0).Read());
        Require(observed.extent == rhi::Extent2D{desc.width, desc.height} &&
                    observed.bytes.size() == size_t{desc.width} * desc.height * sizeof(Pixel),
                "texture capture did not strip row pitch padding");
        using Layout = rhi::ImageLayout;
        const auto rangeWas = [&](PassIndex pass, TextureRange range, Layout before, Layout after)
        {
            return std::ranges::any_of(
                sync.barriers,
                [&](const PlannedBarrier& barrier)
                {
                    return barrier.resource == 0 && barrier.beforePass == pass &&
                           barrier.physicalRange == ResourceRange{range} && barrier.texture &&
                           barrier.texture->before == before && barrier.texture->after == after;
                });
        };
        Require(rangeWas(1, sampledMip, Layout::ColorAttachment, Layout::ShaderReadOnly) &&
                    rangeWas(1, targetMip, Layout::Undefined, Layout::ColorAttachment),
                "draw barriers did not preserve distinct mip layouts");
        Require(std::ranges::count_if(sync.barriers, [](const PlannedBarrier& barrier)
                                      { return barrier.resource == 0; }) == 4,
                "unexpected mip chain barrier");
        fixture.PixelAt(output.readbacks.at(0), 5, 5, {0, 255, 0, 255});
        fixture.PixelAt(output.readbacks.at(0), 21, 5, kBlack);
        const auto pixels =
            Take(device.MapReadback(output.readbacks[0].buffer, output.readbacks[0].record));
        const size_t rowBytes = desc.width * sizeof(Pixel);
        for (uint32_t row = 0; row < desc.height; ++row)
        {
            Require(std::ranges::equal(std::span{observed.bytes}.subspan(row * rowBytes, rowBytes),
                                       pixels.GetBytes().subspan(
                                           row * pixels.GetLayout().rowPitchBytes, rowBytes)),
                    "pass capture and business readback disagreed");
        }
        std::cout << "Texture graph barriers:\n" << DumpSynchronization(sync);
    }

    void CheckSubresourceLayers(rhi::Device& device)
    {
        constexpr rhi::TextureDesc desc{5,
                                        3,
                                        Format::Rgba8Unorm,
                                        TextureUsage::ColorAttachment | TextureUsage::CopySource |
                                            TextureUsage::CopyDestination,
                                        {},
                                        2,
                                        2};
        constexpr TextureRange first{};
        constexpr TextureRange second{.firstMip = 1, .firstLayer = 1};
        constexpr TextureRange unwritten{.firstMip = 1};
        constexpr std::array texels{kCyan, kCyan};
        const auto physical = Take(device.CreateTexture(desc));
        ImportedResource state(physical.GetHandle());

        Fixture produce(device);
        auto& graph = produce.graph;
        const auto image = produce.Import("Layered texture", physical.GetHandle(), desc, state);
        const auto clearFirst = graph.AddPass("Clear mip 0, layer 0", PassKind::Graphics);
        const auto initialized =
            graph.UseAttachment(clearFirst, image, first, {.clearColor = {1, 0, 0, 1}});
        const auto clearSecond = graph.AddPass("Clear mip 1, layer 1", PassKind::Graphics);
        const auto cleared = graph.UseAttachment(clearSecond, initialized.version, second,
                                                 {.clearColor = {0, 0, 1, 1}});
        const auto footprint = Take(device.GetCopyFootprint(desc, rhi::TextureSubresource{1, 1}));
        const auto upload = produce.Import(
            "Layer texels", {footprint.sizeBytes, MemoryUsage::Upload, BufferUsage::CopySource},
            std::as_bytes(std::span{texels}));
        const auto copy = graph.AddPass("Overwrite mip 1, layer 1", PassKind::Copy);
        const auto input =
            graph.Read(copy, upload, {Usage::CopySource}, BufferRange{0, sizeof(texels)});
        const auto written = graph.Write(copy, cleared.version, {Usage::CopyDestination}, second,
                                         WriteCoverage::FullOverwrite);
        produce.callbacks.push_back(
            {copy, CopyCallback{[=](CopyContext& context)
                                {
                                    Check(context.CopyBufferToTexture(
                                        input, written.token, {0, footprint.rowPitchBytes}));
                                }}});
        produce.Capture(written.version, desc, first);
        produce.Capture(written.version, desc, second);
        const auto [output, sync] = produce.Run();
        produce.PixelAt(output.readbacks.at(0), 4, 2, kRed);
        produce.PixelAt(output.readbacks.at(1), 1, 0, kCyan);
        Require(std::ranges::any_of(sync.barriers,
                                    [&](const PlannedBarrier& barrier)
                                    {
                                        return barrier.resource == 0 && barrier.beforePass == 2 &&
                                               barrier.physicalRange == ResourceRange{second} &&
                                               barrier.texture &&
                                               barrier.texture->after ==
                                                   rhi::ImageLayout::CopyDestination;
                                    }),
                "selected mip and layer did not get the upload barrier");
        const auto published = state.GetSnapshot();
        for (const auto& range : {first, second})
        {
            const auto piece =
                std::ranges::find(published.ranges, ResourceRange{range}, &ImportedRange::range);
            Require(piece != published.ranges.end() && piece->contentRevision &&
                        piece->layout == rhi::ImageLayout::CopySource,
                    "selected subresource did not publish its copy layout and contents");
        }

        Fixture consume(device);
        const auto imported = consume.Import("Published layers", physical.GetHandle(), desc, state);
        consume.Capture(imported, desc, second);
        consume.Capture(imported, desc, first);
        const auto [again, reimported] = consume.Run();
        Require(std::ranges::none_of(reimported.barriers, [](const PlannedBarrier& barrier)
                                     { return barrier.resource == 0; }),
                "reimport changed the published physical layout of a copied subresource");
        consume.PixelAt(again.readbacks.at(0), 1, 0, kCyan);
        consume.PixelAt(again.readbacks.at(1), 4, 2, kRed);

        Graph negative;
        const auto sparse =
            negative.ImportTexture("Sparse", physical.GetHandle(), {desc}, state.GetSnapshot());
        const auto read = negative.AddPass("Read an unwritten mip", PassKind::Copy);
        static_cast<void>(negative.Read(read, sparse, {Usage::CopySource}, unwritten));
        const auto failure =
            std::get<GraphDiagnostic>(negative.Compile({.textureSubresources = true}));
        Require(failure.code == DiagnosticCode::UndefinedRead &&
                    failure.range == ResourceRange{unwritten},
                "an untouched mip borrowed another layer's contents");
        std::cout << "Layered graph barriers:\n" << DumpSynchronization(sync);
    }

    uint32_t Pack(Pixel values)
    {
        return std::bit_cast<uint32_t>(values);
    }

    void CheckDepth(rhi::Device& device, const std::filesystem::path& shaders)
    {
        namespace ids = shader::ids::BindlessProbe::ReverseZ;
        using Push = BindlessProbeAbi::ReverseZDraw;
        using Vertex = BindlessProbeAbi::ReverseZVertex;
        constexpr rhi::TextureDesc depth{kTarget.width, kTarget.height, Format::D32Float,
                                         TextureUsage::DepthAttachment};
        constexpr uint64_t kConstantBytes = 256;
        const auto graphics =
            Program(device, shaders / "ReverseZ.orsc", {ids::kProgramId, ids::kLayoutSignature},
                    ids::kDefaultVariantId)
                .Graphics(device, ids::kDefaultVertexPassSizeBytes,
                          ids::kDefaultVertexPushSizeBytes, ids::kDefaultFragmentPassSizeBytes,
                          ids::kDefaultFragmentPushSizeBytes, Format::D32Float);
        constexpr std::array vertices{
            Vertex{{{-0.75f, 0.75f, 0.75f, 1.0f}}},  Vertex{{{-0.75f, -0.75f, 0.75f, 1.0f}}},
            Vertex{{{0.75f, 0.75f, 0.75f, 1.0f}}},   Vertex{{{-0.75f, 0.75f, 0.25f, 1.0f}}},
            Vertex{{{-0.75f, -0.75f, 0.25f, 1.0f}}}, Vertex{{{0.75f, 0.75f, 0.25f, 1.0f}}}};
        constexpr std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        std::array<std::byte, kConstantBytes> constants{};
        std::ranges::copy(Bytes(identity), constants.begin());
        Fixture fixture(device);
        auto& graph = fixture.graph;
        const auto input = fixture.Import(
            "Vertex upload", {sizeof(vertices), MemoryUsage::Upload, BufferUsage::CopySource},
            Bytes(vertices));
        const auto cb = fixture.Import(
            "Identity", {kConstantBytes, MemoryUsage::Dynamic, BufferUsage::ConstantBuffer},
            constants);
        auto gpuVertices = fixture.Buffer("Depth vertices",
                                          {sizeof(vertices), MemoryUsage::GpuOnly,
                                           BufferUsage::CopyDestination | BufferUsage::ShaderRead});
        constexpr BufferRange vertexBytes{0, sizeof(vertices)};
        constexpr BufferRange constantBytes{0, kConstantBytes};
        fixture.CopyBuffer(input, gpuVertices, vertexBytes);
        for (const bool nearFirst : {true, false})
        {
            const auto color = fixture.Texture("Color", kTarget);
            const auto z = fixture.Texture("D32", depth);
            const auto pass = graph.AddPass("Reverse-Z", PassKind::Graphics);
            const auto out = graph.UseAttachment(pass, color, {}, {.clearColor = {0, 0, 0, 1}});
            static_cast<void>(graph.UseAttachment(pass, z, {TextureAspect::Depth}, {}));
            const auto srv = graph.Read(pass, gpuVertices,
                                        {Usage::ShaderResource, Stage::VertexShader}, vertexBytes);
            const auto passData =
                graph.Read(pass, cb, {Usage::ConstantBuffer, Stage::VertexShader}, constantBytes);
            const auto pipeline = graphics.GetHandle();
            fixture.callbacks.push_back(
                {pass, GraphicsCallback{
                           [=](GraphicsContext& context)
                           {
                               for (const bool near : {nearFirst, !nearFirst})
                               {
                                   const Push push{.firstRecord = near ? 0u : kDraw.vertexCount,
                                                   .packedColor = Pack(near ? kRed : kBlue)};
                                   const std::array views{ViewBinding{
                                       srv, Kind::StructuredBufferSrv, offsetof(Push, vertexSrv),
                                       vertexBytes, sizeof(Vertex)}};
                                   Check(context.Draw(out.token, pipeline, kDraw,
                                                      {ConstantBinding{passData, constantBytes},
                                                       Bytes(push),
                                                       views,
                                                       {}}));
                               }
                           }}});
            fixture.Capture(out.version);
        }
        const auto [output, sync] = fixture.Run();
        Require(std::ranges::count_if(sync.barriers,
                                      [](const PlannedBarrier& barrier)
                                      {
                                          return barrier.texture &&
                                                 barrier.texture->after ==
                                                     rhi::ImageLayout::DepthAttachment;
                                      }) == 2,
                "expected two depth-attachment transitions");
        fixture.PixelAt(output.readbacks.at(0), 10, 5, kRed);
        fixture.PixelAt(output.readbacks.at(1), 10, 5, kRed);
        std::cout << "D32 reverse-Z: near geometry wins in both orders\n";
    }
}

int wmain(int argc, wchar_t** argv)
try
{
    Require(argc == 3, "usage: origo-graph-pass-tests vulkan|d3d12 <shader directory>");
    const std::wstring_view backend = argv[1];
    Require(backend == L"vulkan" || backend == L"d3d12", "unknown backend");
    auto instance = Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    const rhi::BindlessDesc bindless{32, 4};
    auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindless})));
    if (selection.attempts.empty())
    {
        std::cout << rhi::DescribeSelectionFailure(selection, "RenderGraph device").message << '\n';
        return 77;
    }
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "RenderGraph device", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    std::cout << device.GetAdapterInfo().name << '\n';
    CheckGeneratedVertices(device, argv[2], false);
    CheckGeneratedVertices(device, argv[2], true);
    CheckInPlaceCapture(device, argv[2]);
    CheckSampling(device, argv[2]);
    CheckSubresourceSampling(device, argv[2]);
    CheckSubresourceLayers(device);
    CheckDepth(device, argv[2]);
    Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
