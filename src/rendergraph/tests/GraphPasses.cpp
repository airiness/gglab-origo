#include <BindlessProbe/AttachmentBlend.h>
#include <BindlessProbe/DrawGeneratedVertices.h>
#include <BindlessProbe/DualStageSampling.h>
#include <BindlessProbe/GenerateVertices.h>
#include <BindlessProbe/FragmentSampling.h>
#include <BindlessProbe/VertexSampling.h>
#include <BindlessProbe/ReverseZ.h>
#include <BindlessProbe/ShiftGeneratedVertices.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/win32/Surface.h>
#include <origo/rhi/RhiError.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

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
    using rhi::tests::Check;
    using Pixel = std::array<uint8_t, 4>;

    constexpr Pixel kBlack{0, 0, 0, 255};
    constexpr Pixel kRed{255, 0, 0, 255};
    constexpr Pixel kCyan{0, 255, 255, 255};
    constexpr Pixel kBlue{0, 0, 255, 255};
    const rhi::TextureDesc kTarget{32, 16};
    const rhi::DrawArguments kDraw{
        .vertexCount = 3,
        .viewport = {0, 0, static_cast<float>(kTarget.width), static_cast<float>(kTarget.height)},
        .scissor = {0, 0, kTarget.width, kTarget.height}};
    constexpr uint64_t kWaitNs = 5'000'000'000;

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            Check(*error);
        }
        return std::get<T>(std::move(result));
    }

    struct Program
    {
        Program(rhi::Device& device, const std::filesystem::path& path, shader::ShaderIdentity id,
                uint64_t variant)
            : bytes(Read(path)), strategy(device.GetBindlessInfo()->strategy), identity(id),
              variant(variant)
        {
        }

        static std::vector<std::byte> Read(const std::filesystem::path& path)
        {
            auto loaded = core::ReadBinaryFile(path);
            if (const auto* error = std::get_if<core::BinaryFileError>(&loaded))
            {
                throw std::runtime_error(*error == core::BinaryFileError::Open
                                             ? "could not open shader artifact"
                                             : "could not read shader artifact");
            }
            return std::get<std::vector<std::byte>>(std::move(loaded));
        }

        shader::ShaderEntry Entry(shader::ShaderStage stage) const
        {
            const auto data = shader::ShaderContainer::Open(bytes);
            core::Require(std::holds_alternative<shader::ShaderContainer>(data),
                          "invalid shader container");
            const bool vulkan = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            const auto entry = std::get<shader::ShaderContainer>(data).FindEntry(
                identity,
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 variant, stage});
            core::Require(std::holds_alternative<shader::ShaderEntry>(entry),
                          "missing shader stage");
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

        rhi::OwnedGraphicsPipeline
        Graphics(rhi::Device& device, uint32_t vsPass, uint32_t vsPush, uint32_t fsPass,
                 uint32_t fsPush, std::optional<Format> depth = {},
                 Format colorFormat = Format::Rgba8Unorm,
                 rhi::ColorBlendMode blend = rhi::ColorBlendMode::Opaque) const
        {
            return Take(device.CreateGraphicsPipeline(
                {.vertex = Describe(Entry(shader::ShaderStage::Vertex), rhi::ShaderStage::Vertex,
                                    vsPass, vsPush),
                 .fragment = Describe(Entry(shader::ShaderStage::Fragment),
                                      rhi::ShaderStage::Fragment, fsPass, fsPush),
                 .colorFormat = colorFormat,
                 .cullMode = rhi::CullMode::None,
                 .depthFormat = depth,
                 .colorBlend = blend}));
        }

        std::vector<std::byte> bytes;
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

    constexpr uint32_t kTwoPassMarkers = 2 * (1 + 2);
    constexpr TimingBudget kTwoPassBudget{1, kTwoPassMarkers, kTwoPassMarkers * sizeof(uint64_t),
                                          1};

    void CheckTiming(GpuTimings& pool, rhi::SyncPoint point, size_t bodies)
    {
        const auto sample = pool.Poll();
        core::Require(sample && !sample->error && !pool.Pending() && !pool.Poll() &&
                          sample->point->GetValue() == point.GetValue() &&
                          sample->plan.passes.size() == bodies &&
                          sample->ticks.size() == 2 * (1 + bodies),
                      "missing or duplicate graph sample");
        const auto graph = std::get<rhi::TimestampDelta>(sample->Measure());
        std::cout << "GPU graph point " << point.GetValue() << " page " << sample->recording.page
                  << " generation " << sample->recording.generation << " ns " << graph.nanoseconds;
        for (const auto& pass : sample->plan.passes)
        {
            const auto body = std::get<rhi::TimestampDelta>(sample->Measure(pass.pass));
            core::Require(body.ticks <= graph.ticks, "pass duration exceeds graph");
            std::cout << " / " << pass.name << " ns " << body.nanoseconds;
        }
        std::cout << '\n';
    }

    struct Fixture
    {
        explicit Fixture(rhi::Device& device) : device(device), pool(device) {}

        TextureVersion Texture(std::string name, rhi::TextureDesc desc)
        {
            return graph.CreateTexture(std::move(name), std::move(desc));
        }

        TextureVersion Import(std::string name, rhi::TextureHandle handle,
                              const rhi::TextureDesc& desc, ImportedResource& state)
        {
            const auto version =
                graph.ImportTexture(std::move(name), handle, desc, state.GetSnapshot());
            AddImportBinding(imports, {version.GetResourceIndex(), state});
            return version;
        }

        BufferVersion Buffer(std::string name, rhi::BufferDesc desc)
        {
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
            const auto version = graph.ImportBuffer(std::move(name), buffer.owned.GetHandle(), desc,
                                                    buffer.state.GetSnapshot());
            AddImportBinding(imports, {version.GetResourceIndex(), buffer.state});
            return version;
        }

        void CopyBuffer(BufferVersion source, BufferVersion& destination, rhi::BufferRange range)
        {
            const auto pass = graph.AddPass("Upload buffer", PassKind::Copy);
            const auto read = graph.Read(pass, source, {Usage::CopySource}, range);
            const auto write = graph.Write(pass, destination, {Usage::CopyDestination}, range,
                                           WriteCoverage::FullOverwrite);
            callbacks.push_back({pass, CopyCallback{[=](rendergraph::CopyContext& context)
                                                    {
                                                        Check(context.CopyBuffer(
                                                            read, write.token,
                                                            {range.offsetBytes, range.offsetBytes,
                                                             range.sizeBytes}));
                                                    }}});
            destination = write.version;
        }

        AccessToken Capture(TextureVersion texture, const rhi::TextureDesc& desc = kTarget,
                            TextureRange range = {})
        {
            const auto footprint = Take(device.GetCopyFootprint(
                desc, rhi::TextureSubresource{range.firstMip, range.firstLayer}));
            const auto host = Import("Readback", {footprint.sizeBytes, MemoryUsage::Readback,
                                                  BufferUsage::CopyDestination});
            const auto pass = graph.AddPass("Read color", PassKind::Copy);
            const auto source = graph.Read(pass, texture, {Usage::CopySource}, range);
            const auto width = std::max(1u, desc.width >> range.firstMip);
            std::vector<rhi::BufferRange> rows(std::max(1u, desc.height >> range.firstMip));
            for (size_t row = 0; row < rows.size(); ++row)
            {
                rows[row] = {row * footprint.rowPitchBytes, width * sizeof(Pixel)};
            }
            const auto write = graph.Write(pass, host, {Usage::CopyDestination}, rows,
                                           WriteCoverage::FullOverwrite);
            callbacks.push_back(
                {pass, CopyCallback{[=](rendergraph::CopyContext& context)
                                    {
                                        Check(context.CopyTextureToReadback(
                                            source, write.token, {0, footprint.rowPitchBytes}));
                                    }}});
            graph.Export(write.version, {Usage::HostRead}, rows);
            return source;
        }

        std::pair<SubmittedGraph, SynchronizationPlan>
        Run(CapturePool* captures = nullptr, std::span<const CaptureRequest> requests = {},
            bool wait = true, TimingRequest* timing = nullptr)
        {
            const auto plan = std::get<ExecutionPlan>(graph.Compile({.textureSubresources = true}));
            size_t preambles = 0;
            const auto preamble = [&]() -> std::optional<rhi::RhiError>
            {
                ++preambles;
                return {};
            };
            auto batch = Take(RecordOffscreen(plan, device, imports, callbacks,
                                              RecordingOptions{.transients = &pool,
                                                               .preamble = preamble,
                                                               .capturePool = captures,
                                                               .captures = requests,
                                                               .timing = timing}));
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
            if (wait)
            {
                core::Require(Take(device.GetGraphicsQueue().Wait(sent.point, kWaitNs)) ==
                                  rhi::CompletionStatus::Completed,
                              "graph GPU work timed out");
            }
            core::Require(preambles == 1, "expected one preamble per graph");
            run = batch.GetRunRecord();
            return {std::move(sent), batch.GetSynchronization()};
        }

        void PixelAt(const RecordedReadback& image, uint32_t x, uint32_t y, Pixel expect)
        {
            auto mapping = Take(device.MapReadback(image.buffer, image.record));
            const auto bytes = mapping.GetBytes().subspan(
                y * mapping.GetLayout().rowPitchBytes + x * sizeof(Pixel), sizeof(Pixel));
            core::Require(std::ranges::equal(bytes, core::Bytes(expect)),
                          "graph pixel did not match");
        }

        rhi::Device& device;
        TransientPool pool;
        Graph graph;
        std::deque<ExternalBuffer> buffers;
        std::vector<ImportBinding> imports;
        std::vector<PassCallback> callbacks;
        GraphRunRecord run;
    };

    void CheckTimingPages(rhi::Device& device)
    {
        constexpr size_t pageCount = 2;
        constexpr size_t rounds = 4;
        GpuTimings pool(device, {pageCount, kTwoPassMarkers,
                                 pageCount * kTwoPassMarkers * sizeof(uint64_t), pageCount});
        std::array<rhi::TimestampRecording, pageCount> previous{};
        for (size_t round = 0; round < rounds; ++round)
        {
            std::array frames{Fixture(device), Fixture(device)};
            std::vector<SubmittedGraph> submitted;
            for (size_t i = 0; i < pageCount; ++i)
            {
                auto& frame = frames[i];
                const auto image = frame.Texture("Color", kTarget);
                const auto pass = frame.graph.AddPass("Clear", PassKind::Graphics);
                const auto color =
                    i == 0 ? std::array{1.f, 0.f, 0.f, 1.f} : std::array{0.f, 0.f, 1.f, 1.f};
                const auto output =
                    frame.graph.UseAttachment(pass, image, {}, {.clearColor = color});
                frame.Capture(output.version);
                TimingRequest timing{pool, (i + round) % pageCount == 0 ? TimingMode::All
                                                                        : TimingMode::Graph};
                submitted.push_back(frame.Run(nullptr, {}, false, &timing).first);
            }
            core::Require(
                pool.Pending() == pageCount &&
                    submitted[1].point.GetValue() == submitted[0].point.GetValue() + 1 &&
                    Take(device.GetGraphicsQueue().Wait(submitted.back().point, kWaitNs)) ==
                        rhi::CompletionStatus::Completed,
                "expected two independent submissions with no extra timing work");
            std::array<bool, pageCount> seen{};
            for (size_t n = 0; n < pageCount; ++n)
            {
                auto sample = pool.Poll();
                core::Require(sample && !sample->error, "missing completed page");
                const auto i =
                    static_cast<size_t>(sample->point->GetValue() - submitted[0].point.GetValue());
                core::Require(i < pageCount && !seen[i] &&
                                  sample->recording.count ==
                                      ((i + round) % pageCount == 0 ? kTwoPassMarkers : 2) &&
                                  (!round || previous[i].page == sample->recording.page) &&
                                  sample->recording.generation > previous[i].generation &&
                                  std::holds_alternative<rhi::TimestampDelta>(sample->Measure()),
                              "wrong page, generation or prefix");
                for (const auto& pass : sample->plan.passes)
                {
                    core::Require(
                        std::holds_alternative<rhi::TimestampDelta>(sample->Measure(pass.pass)),
                        "invalid graphics or copy body");
                }
                previous[i] = sample->recording;
                seen[i] = true;
                frames[i].PixelAt(submitted[i].readbacks.at(0), 0, 0, i == 0 ? kRed : kBlue);
            }
            core::Require(previous[0].page != previous[1].page && !pool.Pending() && !pool.Poll(),
                          "overlapping recordings must not share a page");
        }
        std::cout << "GPU timing pages verified " << pageCount << " x " << rounds << '\n';
    }

    void CheckGeneratedVertices(rhi::Device& device, const std::filesystem::path& shaders,
                                bool observe)
    {
        namespace cs = shader::ids::BindlessProbe::GenerateVertices;
        namespace gs = shader::ids::BindlessProbe::DrawGeneratedVertices;
        using Push = BindlessProbeAbi::GeneratedVerticesPush;
        constexpr uint32_t stride = sizeof(BindlessProbeAbi::GeneratedVertex);
        constexpr rhi::BufferRange range{0, 3 * stride};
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
            requests.push_back({write.token, PassBoundary::After, range});
            const auto computeHandle = compute.GetHandle();
            fixture.callbacks.push_back(
                {generate, ComputeCallback{[=](ComputeContext& context)
                                           {
                                               const Push push{.triangleIndex = index};
                                               const std::array views{ViewBinding{
                                                   write.token, Kind::StructuredBufferUav,
                                                   offsetof(Push, descriptorIndex), range, stride}};
                                               Check(context.Dispatch(
                                                   computeHandle, {1, 1, 1},
                                                   {.push = core::Bytes(push), .views = views},
                                                   "Generate triangle"));
                                           }}});

            const auto target = fixture.Texture("Color", kTarget);
            const auto draw = graph.AddPass(index == 0 ? "Draw A" : "Draw B", PassKind::Graphics);
            const auto read =
                graph.Read(draw, vertices, {Usage::ShaderResource, Stage::VertexShader}, range);
            if (index == 0)
            {
                requests.push_back({read, PassBoundary::Before, range});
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
                                                  {.push = core::Bytes(push), .views = views},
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
                                                    item.later.boundary != Boundary::Observation;
                                         });
        };
        core::Require(hazards(HazardKind::ReadAfterWrite) == 2 &&
                          hazards(HazardKind::WriteAfterRead) == 1,
                      "expected two compute-to-vertex and one vertex-to-compute dependency");
        fixture.PixelAt(output.readbacks.at(0), 5, 5, kRed);
        fixture.PixelAt(output.readbacks.at(0), 21, 5, kBlack);
        fixture.PixelAt(output.readbacks.at(1), 5, 5, kBlack);
        fixture.PixelAt(output.readbacks.at(1), 21, 5, kCyan);
        std::cout << "48-byte vertices: A red/black, B black/cyan\n";
        core::Require(
            fixture.run.point && fixture.run.point->GetValue() == output.point.GetValue() &&
                fixture.run.commands.size() == 4 && fixture.run.commands[1].accesses.size() == 2,
            "runtime command, binding, and submission evidence is incomplete");
        if (observe)
        {
            core::Require(output.captures.size() == 3 && fixture.run.captures.size() == 3 &&
                              fixture.run.captures.front().capture.requests.size() == 2 &&
                              fixture.run.captures.front().capture.requests ==
                                  output.captures.front().GetCapture().requests,
                          "capture requests did not share only the identical copy");
            const auto producedA = Take(output.captures[0].Read());
            const auto drawnA = Take(output.captures[1].Read());
            const auto producedB = Take(output.captures[2].Read());
            constexpr std::array a{-0.875f, 0.75f, 1.0f,    0.0f,   -0.125f, 0.75f,
                                   1.0f,    0.0f,  -0.875f, -0.75f, 1.0f,    0.0f};
            constexpr std::array b{0.125f, 0.75f, 0.0f,   1.0f,   0.875f, 0.75f,
                                   0.0f,   1.0f,  0.125f, -0.75f, 0.0f,   1.0f};
            core::Require(
                producedA.bytes == drawnA.bytes &&
                    std::ranges::equal(producedA.bytes, core::Bytes(a)) &&
                    std::ranges::equal(producedB.bytes, core::Bytes(b)) &&
                    producedA.capture.version == drawnA.capture.version &&
                    producedA.capture.version != producedB.capture.version &&
                    producedB.point.GetValue() == output.point.GetValue(),
                "pass observations disagreed with the reference versions or vertex bytes");
            std::cout << "Capture verified 48 bytes at after(Generate A), before(Draw A), and "
                         "after(Generate B)\n";
        }
        else
        {
            core::Require(output.captures.empty() && fixture.run.captures.empty() &&
                              sync.observations.empty(),
                          "disabled capture inserted observation work");
        }
    }

    uint64_t CheckInPlaceCapture(rhi::Device& device, const std::filesystem::path& shaders,
                                 TimingRequest& timing)
    {
        namespace init = shader::ids::BindlessProbe::GenerateVertices;
        namespace shift = shader::ids::BindlessProbe::ShiftGeneratedVertices;
        using Push = BindlessProbeAbi::GeneratedVerticesPush;
        constexpr auto stride = sizeof(BindlessProbeAbi::GeneratedVertex);
        constexpr rhi::BufferRange range{0, 3 * stride};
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
                                                      {.push = core::Bytes(push), .views = views}));
                           }}});
        };
        record(initial, written.token, populate.GetHandle());
        record(update, shifted.token, modify.GetHandle());
        const std::array requests{CaptureRequest{shifted.token, PassBoundary::Before, range},
                                  CaptureRequest{shifted.token, PassBoundary::After, range}};
        CapturePool captures(device, {2, 2 * range.sizeBytes});
        auto [output, sync] = fixture.Run(&captures, requests, true, &timing);
        const auto before = Take(output.captures.at(0).Read());
        const auto after = Take(output.captures.at(1).Read());
        core::Require(
            before.bytes.size() == range.sizeBytes && after.bytes.size() == range.sizeBytes &&
                before.capture.version.version + 1 == after.capture.version.version &&
                before.point.GetValue() == after.point.GetValue() && before.bytes != after.bytes,
            "before/after observations did not preserve separate contents and receipts");
        std::array<float, 12> expected{};
        std::memcpy(expected.data(), before.bytes.data(), before.bytes.size());
        for (size_t vertex = 0; vertex < 3; ++vertex)
        {
            expected[vertex * 4] += 1.0f;
        }
        core::Require(std::ranges::equal(after.bytes, core::Bytes(expected)) &&
                          std::get<rhi::BufferDesc>(fixture.run.allocations.front().spec).usage ==
                              (BufferUsage::ShaderReadWrite | BufferUsage::CopySource) &&
                          sync.observations.size() == 2,
                      "in-place GPU update or observation allocation was incorrect");
        std::cout << "In-place before/after copies verified against the same submission\n";
        return output.point.GetValue();
    }

    void CheckTimedUpdates(rhi::Device& device, const std::filesystem::path& shaders)
    {
        GpuTimings pool(device, kTwoPassBudget);
        const std::array targets{TimingTarget{"Shift in place"}};
        uint64_t previous = 0;
        uint64_t generation = 0;
        uint64_t page = 0;
        for (auto mode :
             {TimingMode::Off, TimingMode::Graph, TimingMode::Selected, TimingMode::All,
              TimingMode::All, TimingMode::Selected, TimingMode::Graph, TimingMode::Off})
        {
            TimingRequest request{pool, mode};
            if (mode == TimingMode::Selected)
            {
                request.targets = targets;
            }
            const auto point = CheckInPlaceCapture(device, shaders, request);
            core::Require(!previous || point == previous + 1, "timing changed submission count");
            previous = point;
            if (mode == TimingMode::Off)
            {
                core::Require(!pool.Poll() && !pool.Pending(),
                              "off unexpectedly measured the graph");
                continue;
            }
            const auto result = pool.Poll();
            const size_t bodies = mode == TimingMode::All        ? 2
                                  : mode == TimingMode::Selected ? 1
                                                                 : 0;
            core::Require(
                result && !result->error && !pool.Pending() && result->point->GetValue() == point &&
                    result->plan.passes.size() == bodies &&
                    (!page || result->recording.page == page) &&
                    result->recording.generation > generation &&
                    (mode != TimingMode::Selected || result->plan.passes.front().pass == 1),
                "timed capture must use the same point and a new generation");
            page = result->recording.page;
            generation = result->recording.generation;
            const auto graph = std::get<rhi::TimestampDelta>(result->Measure());
            for (const auto& pass : result->plan.passes)
            {
                core::Require(std::get<rhi::TimestampDelta>(result->Measure(pass.pass)).ticks <=
                                  graph.ticks,
                              "compute timing outside the graph");
            }
            std::cout << "GPU compute point " << point << " generation " << generation << " bodies "
                      << bodies << " ns " << graph.nanoseconds << '\n';
        }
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
        const rhi::TextureDesc texel{1, 1, Format::Rgba8Unorm,
                                     TextureUsage::CopyDestination | TextureUsage::Sampled};
        const auto footprint = Take(device.GetCopyFootprint(texel));
        constexpr std::array pixels{Pixel{0, 255, 0, 255}, Pixel{0, 0, 0, 255},
                                    Pixel{255, 64, 0, 255}};
        const uint64_t slot = std::max<uint64_t>(footprint.offsetAlignment, footprint.sizeBytes);
        std::vector<std::byte> data(static_cast<size_t>(slot * pixels.size()));
        for (size_t index = 0; index < pixels.size(); ++index)
        {
            const auto bytes = core::Bytes(pixels[index]);
            std::ranges::copy(bytes, data.data() + index * slot);
        }
        const auto staging = fixture.Import(
            "Texels", {data.size(), MemoryUsage::Upload, BufferUsage::CopySource}, data);
        auto image = fixture.Texture("Sampled texel", texel);
        const auto upload = [&](size_t index)
        {
            const auto offset = index * slot;
            const auto pass = graph.AddPass("Overwrite texel", PassKind::Copy);
            const auto read = graph.Read(pass, staging, {Usage::CopySource},
                                         rhi::BufferRange{offset, sizeof(Pixel)});
            const auto write = graph.Write(pass, image, {Usage::CopyDestination}, TextureRange{},
                                           WriteCoverage::FullOverwrite);
            fixture.callbacks.push_back(
                {pass, CopyCallback{[=](rendergraph::CopyContext& context)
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
                {pass,
                 GraphicsCallback{
                     [=](GraphicsContext& context)
                     {
                         const Push push{};
                         const std::array views{
                             ViewBinding{read, Kind::SampledTexture, offsetof(Push, textureIndex)}};
                         const std::array samplers{
                             SamplerBinding{sampler, offsetof(Push, samplerIndex)}};
                         Check(context.Draw(
                             color.token, pipeline, kDraw,
                             {.push = core::Bytes(push), .views = views, .samplers = samplers}));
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
        core::Require(multi && same, "missing reader scope or same-layout write dependency");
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
            {draw, GraphicsCallback{
                       [=](GraphicsContext& context)
                       {
                           const Push push{};
                           const std::array views{ViewBinding{sample, Kind::SampledTexture,
                                                              offsetof(Push, textureIndex)}};
                           const std::array samplers{
                               SamplerBinding{sampler, offsetof(Push, samplerIndex)}};
                           Check(context.Draw(
                               color.token, pipeline, kDraw,
                               {.push = core::Bytes(push), .views = views, .samplers = samplers}));
                       }}});
        fixture.Capture(color.version, desc, targetMip);
        const std::array observations{CaptureRequest{color.token, PassBoundary::After, targetMip}};
        CapturePool captures(device, {1, Take(device.GetCopyFootprint(desc)).sizeBytes});

        auto [output, sync] = fixture.Run(&captures, observations);
        const auto observed = Take(output.captures.at(0).Read());
        core::Require(observed.extent == rhi::Extent2D{desc.width, desc.height} &&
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
        core::Require(rangeWas(1, sampledMip, Layout::ColorAttachment, Layout::ShaderReadOnly) &&
                          rangeWas(1, targetMip, Layout::Undefined, Layout::ColorAttachment),
                      "draw barriers did not preserve distinct mip layouts");
        core::Require(std::ranges::count_if(sync.barriers, [](const PlannedBarrier& barrier)
                                            { return barrier.resource == 0; }) == 4,
                      "unexpected mip chain barrier");
        fixture.PixelAt(output.readbacks.at(0), 5, 5, {0, 255, 0, 255});
        fixture.PixelAt(output.readbacks.at(0), 21, 5, kBlack);
        const auto pixels =
            Take(device.MapReadback(output.readbacks[0].buffer, output.readbacks[0].record));
        const size_t rowBytes = desc.width * sizeof(Pixel);
        for (uint32_t row = 0; row < desc.height; ++row)
        {
            core::Require(
                std::ranges::equal(
                    std::span{observed.bytes}.subspan(row * rowBytes, rowBytes),
                    pixels.GetBytes().subspan(row * pixels.GetLayout().rowPitchBytes, rowBytes)),
                "pass capture and business readback disagreed");
        }
        std::cout << "Texture graph barriers:\n" << DumpSynchronization(sync);
    }

    void CheckSubresourceLayers(rhi::Device& device)
    {
        const rhi::TextureDesc desc{5,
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
            graph.Read(copy, upload, {Usage::CopySource}, rhi::BufferRange{0, sizeof(texels)});
        const auto written = graph.Write(copy, cleared.version, {Usage::CopyDestination}, second,
                                         WriteCoverage::FullOverwrite);
        produce.callbacks.push_back(
            {copy, CopyCallback{[=](rendergraph::CopyContext& context)
                                {
                                    Check(context.CopyBufferToTexture(
                                        input, written.token, {0, footprint.rowPitchBytes}));
                                }}});
        produce.Capture(written.version, desc, first);
        produce.Capture(written.version, desc, second);
        const auto [output, sync] = produce.Run();
        produce.PixelAt(output.readbacks.at(0), 4, 2, kRed);
        produce.PixelAt(output.readbacks.at(1), 1, 0, kCyan);
        core::Require(std::ranges::any_of(
                          sync.barriers,
                          [&](const PlannedBarrier& barrier)
                          {
                              return barrier.resource == 0 && barrier.beforePass == 2 &&
                                     barrier.physicalRange == ResourceRange{second} &&
                                     barrier.texture &&
                                     barrier.texture->after == rhi::ImageLayout::CopyDestination;
                          }),
                      "selected mip and layer did not get the upload barrier");
        const auto published = state.GetSnapshot();
        for (const auto& range : {first, second})
        {
            const auto piece =
                std::ranges::find(published.ranges, ResourceRange{range}, &ImportedRange::range);
            core::Require(piece != published.ranges.end() && piece->contentRevision &&
                              piece->layout == rhi::ImageLayout::CopySource,
                          "selected subresource did not publish its copy layout and contents");
        }

        Fixture consume(device);
        const auto imported = consume.Import("Published layers", physical.GetHandle(), desc, state);
        consume.Capture(imported, desc, second);
        consume.Capture(imported, desc, first);
        const auto [again, reimported] = consume.Run();
        core::Require(std::ranges::none_of(reimported.barriers, [](const PlannedBarrier& barrier)
                                           { return barrier.resource == 0; }),
                      "reimport changed the published physical layout of a copied subresource");
        consume.PixelAt(again.readbacks.at(0), 1, 0, kCyan);
        consume.PixelAt(again.readbacks.at(1), 4, 2, kRed);

        Graph negative;
        const auto sparse =
            negative.ImportTexture("Sparse", physical.GetHandle(), desc, state.GetSnapshot());
        const auto read = negative.AddPass("Read an unwritten mip", PassKind::Copy);
        static_cast<void>(negative.Read(read, sparse, {Usage::CopySource}, unwritten));
        const auto failure =
            std::get<GraphDiagnostic>(negative.Compile({.textureSubresources = true}));
        core::Require(failure.code == DiagnosticCode::UndefinedRead &&
                          failure.range == ResourceRange{unwritten},
                      "an untouched mip borrowed another layer's contents");
        std::cout << "Layered graph barriers:\n" << DumpSynchronization(sync);
    }

    constexpr Stage kGraphicsReaders = Stage::VertexShader | Stage::FragmentShader;
    const rhi::TextureDesc kIntermediate{1, 1, Format::Rgba8Unorm,
                                         TextureUsage::ColorAttachment | TextureUsage::Sampled |
                                             TextureUsage::CopySource};
    constexpr std::array kGreenClear{0.0f, 1.0f, 0.0f, 1.0f};

    rhi::OwnedGraphicsPipeline MakeSamplingPipeline(rhi::Device& device,
                                                    const std::filesystem::path& shaders,
                                                    Stage stage, Format format = Format::Rgba8Unorm)
    {
        namespace vs = shader::ids::BindlessProbe::VertexSampling;
        namespace fs = shader::ids::BindlessProbe::FragmentSampling;
        if (stage == Stage::VertexShader)
        {
            return Program(device, shaders / "VertexSampling.orsc",
                           {vs::kProgramId, vs::kLayoutSignature}, vs::kDefaultVariantId)
                .Graphics(device, vs::kDefaultVertexPassSizeBytes, vs::kDefaultVertexPushSizeBytes,
                          vs::kDefaultFragmentPassSizeBytes, vs::kDefaultFragmentPushSizeBytes, {},
                          format);
        }
        return Program(device, shaders / "FragmentSampling.orsc",
                       {fs::kProgramId, fs::kLayoutSignature}, fs::kDefaultVariantId)
            .Graphics(device, fs::kDefaultVertexPassSizeBytes, fs::kDefaultVertexPushSizeBytes,
                      fs::kDefaultFragmentPassSizeBytes, fs::kDefaultFragmentPushSizeBytes, {},
                      format);
    }

    struct SamplePass
    {
        AccessToken input;
        WriteResult<TextureRange> color;
    };

    SamplePass Sample(Fixture& fixture, TextureVersion input, TextureVersion output,
                      rhi::GraphicsPipelineHandle pipeline, Stage stage,
                      rhi::Extent2D extent = {kTarget.width, kTarget.height})
    {
        using Push = BindlessProbeAbi::SampledTextureIndices;
        auto& graph = fixture.graph;
        const auto pass = graph.AddPass("Sample published image", PassKind::Graphics);
        const auto read = graph.Read(pass, input, {Usage::Sampled, stage}, TextureRange{});
        const auto target = graph.UseAttachment(pass, output, {}, {.clearColor = {0, 0, 0, 1}});
        const auto sampler =
            Take(fixture.device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp));
        fixture.callbacks.push_back(
            {pass, GraphicsCallback{
                       [=](GraphicsContext& context)
                       {
                           const Push push{};
                           const std::array views{ViewBinding{read, Kind::SampledTexture,
                                                              offsetof(Push, textureIndex)}};
                           const std::array samplers{
                               SamplerBinding{sampler, offsetof(Push, samplerIndex)}};
                           const rhi::DrawArguments draw{
                               .vertexCount = 3,
                               .viewport = {0, 0, float(extent.width), float(extent.height)},
                               .scissor = {0, 0, extent.width, extent.height}};
                           Check(context.Draw(
                               target.token, pipeline, draw,
                               {.push = core::Bytes(push), .views = views, .samplers = samplers}));
                       }}});
        return {read, target};
    }

    WriteResult<TextureRange> Produce(Fixture& fixture, rhi::TextureHandle image,
                                      ImportedResource& state, std::array<float, 4> clear,
                                      Stage exportTo = Stage::None)
    {
        auto& graph = fixture.graph;
        const auto input = fixture.Import("Intermediate", image, kIntermediate, state);
        const auto pass = graph.AddPass("Produce intermediate", PassKind::Graphics);
        const auto written = graph.UseAttachment(pass, input, {}, {.clearColor = clear});
        if (exportTo != Stage::None)
        {
            graph.Export(written.version, {Usage::Sampled, exportTo}, TextureRange{});
        }
        return written;
    }

    enum class CaptureSource
    {
        ColorAttachment,
        CopySource,
        AfterShaderReads,
        BetweenShaderReads
    };

    void CheckCrossGraphCapture(rhi::Device& device, const std::filesystem::path& shaders,
                                CaptureSource source)
    {
        using Layout = rhi::ImageLayout;
        using Access = rhi::Access;
        constexpr rhi::AccessScope colorWrite{Stage::ColorAttachmentOutput,
                                              Access::ColorAttachmentWrite};
        constexpr rhi::AccessScope copyRead{Stage::Copy, Access::CopyRead};
        auto image = Take(device.CreateTexture(kIntermediate));
        ImportedResource state(image.GetHandle());
        CapturePool captures(device, {1, Take(device.GetCopyFootprint(kIntermediate)).sizeBytes});
        Fixture a(device);
        const auto written = Produce(a, image.GetHandle(), state, kGreenClear);
        CaptureRequest request{written.token, PassBoundary::After, TextureRange{}};
        auto layout = Layout::ColorAttachment;
        auto scope = colorWrite;
        std::optional<rhi::OwnedGraphicsPipeline> vertex;
        std::optional<rhi::OwnedGraphicsPipeline> fragment;
        if (source == CaptureSource::CopySource)
        {
            a.Capture(written.version, kIntermediate);
            request = {a.Capture(written.version, kIntermediate), PassBoundary::Before,
                       TextureRange{}};
            layout = Layout::CopySource;
            scope = copyRead;
        }
        else if (source == CaptureSource::AfterShaderReads ||
                 source == CaptureSource::BetweenShaderReads)
        {
            vertex.emplace(MakeSamplingPipeline(device, shaders, Stage::VertexShader));
            fragment.emplace(MakeSamplingPipeline(device, shaders, Stage::FragmentShader));
            const auto output = a.Texture("Preview", kTarget);
            const auto first =
                Sample(a, written.version, output, vertex->GetHandle(), Stage::VertexShader);
            const auto second = Sample(a, written.version, first.color.version,
                                       fragment->GetHandle(), Stage::FragmentShader);
            const auto third = Sample(a, written.version, second.color.version, vertex->GetHandle(),
                                      Stage::VertexShader);
            const auto anchor =
                source == CaptureSource::BetweenShaderReads ? second.input : third.input;
            request = {anchor, PassBoundary::Before, TextureRange{}};
            layout = Layout::ShaderReadOnly;
            scope = {kGraphicsReaders, Access::ShaderRead};
        }

        auto [first, aSync] = a.Run(&captures, std::span{&request, 1}, false);
        const auto& observed = aSync.observations.at(0);
        core::Require(a.run.captures.size() == 1 && first.captures.size() == 1 &&
                          state.GetSnapshot().ranges.at(0).layout == layout &&
                          state.GetLastUse()->GetValue() == first.point.GetValue(),
                      "capture must publish the source's business layout at its submission point");
        if (layout == Layout::CopySource)
        {
            core::Require(observed.beforeCopy.empty() && observed.afterCopy.empty(),
                          "capture can share an already established copy-source layout");
        }
        else
        {
            const auto& before = observed.beforeCopy.at(0);
            const auto& after = observed.afterCopy.at(0);
            core::Require(
                observed.beforeCopy.size() == 1 && observed.afterCopy.size() == 1 &&
                    before.texture && before.texture->before == layout &&
                    before.texture->after == Layout::CopySource && before.source == scope &&
                    before.destination == copyRead && after.texture &&
                    after.texture->before == Layout::CopySource && after.texture->after == layout &&
                    after.source == copyRead && after.destination == scope,
                "observation barriers must order copy reads and restore the business scope");
        }

        Fixture b(device);
        const auto overwritten = Produce(b, image.GetHandle(), state, {1, 0, 0, 1});
        b.Capture(overwritten.version, kIntermediate);
        const auto [last, bSync] = b.Run();
        const auto& overwrite = bSync.barriers.at(0);
        core::Require(
            last.point.GetValue() == first.point.GetValue() + 1 && overwrite.resource == 0 &&
                overwrite.beforePass == 0 && overwrite.texture &&
                overwrite.texture->before == layout &&
                overwrite.texture->after == Layout::ColorAttachment && overwrite.source == scope &&
                overwrite.destination == colorWrite,
            "the next submission must order the source scope before overwriting the image");
        const auto captured = Take(first.captures.at(0).Read());
        constexpr Pixel green{0, 255, 0, 255};
        core::Require(std::ranges::equal(captured.bytes, core::Bytes(green)),
                      "capture must still contain the pre-overwrite pixel");
        b.PixelAt(last.readbacks.at(0), 0, 0, kRed);
        std::cout << "Cross-graph capture handoff passed: " << DumpSynchronization(aSync);
    }

    enum class ReaderOutcome
    {
        Submitted,
        Cancelled,
        MissingVisibility
    };

    void CheckCrossGraphReaders(rhi::Device& device, const std::filesystem::path& shaders,
                                ReaderOutcome outcome)
    {
        const auto vertex = MakeSamplingPipeline(device, shaders, Stage::VertexShader);
        const auto fragment = MakeSamplingPipeline(device, shaders, Stage::FragmentShader);
        auto image = Take(device.CreateTexture(kIntermediate));
        ImportedResource state(image.GetHandle());
        const auto advertised =
            outcome == ReaderOutcome::MissingVisibility ? Stage::VertexShader : kGraphicsReaders;

        Fixture a(device);
        const auto written = Produce(a, image.GetHandle(), state, kGreenClear, advertised);
        const auto preview = a.Texture("Vertex preview", kTarget);
        a.Capture(Sample(a, written.version, preview, vertex.GetHandle(), Stage::VertexShader)
                      .color.version);
        const auto [first, aSync] = a.Run(nullptr, {}, false);
        const auto published = state.GetSnapshot();
        const auto& initial = *published.ranges.front().gpu;
        core::Require(
            initial.readers.size() == 1 && initial.readers.front().stage == Stage::VertexShader &&
                initial.visible.size() == 1 && initial.visible.front().stage == advertised,
            "advertising visibility recorded a reader that never ran");

        Fixture b(device);
        const auto input = b.Import("Intermediate", image.GetHandle(), kIntermediate, state);
        const auto output = b.Texture("Fragment preview", kTarget);
        b.Capture(
            Sample(b, input, output, fragment.GetHandle(), Stage::FragmentShader).color.version);
        const auto plan = std::get<ExecutionPlan>(b.graph.Compile());
        std::optional<SubmittedGraph> second;
        if (outcome == ReaderOutcome::MissingVisibility)
        {
            const auto issue = std::get<GraphDiagnostic>(PlanSynchronization(plan));
            const auto failed = RecordOffscreen(plan, device, b.imports, b.callbacks, &b.pool);
            const auto* error = std::get_if<rhi::RhiError>(&failed);
            core::Require(issue.code == DiagnosticCode::MissingVisibility && issue.missingScope &&
                              issue.missingScope->stage == Stage::FragmentShader && error &&
                              error->message.find("Fragment") != std::string::npos,
                          "an imported fragment read without visibility was accepted");
        }
        else if (outcome == ReaderOutcome::Cancelled)
        {
            auto batch = Take(RecordOffscreen(plan, device, b.imports, b.callbacks, &b.pool));
            const auto recording = batch.GetRecordingError();
            Check(batch.Cancel());
            Check(recording);
        }
        else
        {
            auto [submitted, sync] = b.Run(nullptr, {}, false);
            core::Require(std::ranges::none_of(sync.barriers, [](const auto& barrier)
                                               { return barrier.resource == 0; }) &&
                              state.GetSnapshot().ranges.front().contentRevision ==
                                  published.ranges.front().contentRevision &&
                              state.GetSnapshot().stateRevision == published.stateRevision + 1 &&
                              state.GetLastUse()->GetValue() == submitted.point.GetValue(),
                          "a read-only graph should only publish its actual access and use point");
            second.emplace(std::move(submitted));
        }
        if (!second)
        {
            core::Require(state.GetSnapshot() == published &&
                              state.GetLastUse()->GetValue() == first.point.GetValue(),
                          "unsubmitted reader changed the import snapshot");
        }

        Fixture c(device);
        const auto overwritten = Produce(c, image.GetHandle(), state, {1, 0, 0, 1});
        c.Capture(overwritten.version, kIntermediate);
        const auto [last, cSync] = c.Run();
        const auto sources = second ? kGraphicsReaders : Stage::VertexShader;
        const auto overwrite = std::ranges::find_if(
            cSync.barriers,
            [](const auto& barrier)
            {
                return barrier.resource == 0 && barrier.texture &&
                       barrier.texture->after == rhi::ImageLayout::ColorAttachment;
            });
        core::Require(overwrite != cSync.barriers.end() && overwrite->source.stage == sources &&
                          last.point.GetValue() == first.point.GetValue() + (second ? 2u : 1u),
                      "the overwrite did not order exactly the submitted readers");
        a.PixelAt(first.readbacks.at(0), 5, 5, kCyan);
        if (second)
        {
            b.PixelAt(second->readbacks.at(0), 5, 5, {0, 255, 0, 255});
        }
        c.PixelAt(last.readbacks.at(0), 0, 0, kRed);
        std::cout << "A at " << first.point.GetValue() << ", C at " << last.point.GetValue()
                  << ", overwrite waits for " << (second ? "Vertex and Fragment" : "Vertex")
                  << (outcome == ReaderOutcome::Cancelled ? " after B cancellation"
                      : outcome == ReaderOutcome::MissingVisibility
                          ? " after Fragment visibility rejection"
                          : " after B submission")
                  << '\n';
    }

    void CheckExternalReplacement(rhi::Device& device, const std::filesystem::path& shaders)
    {
        const rhi::TextureDesc desc{1, 1, Format::Rgba8Unorm,
                                    TextureUsage::CopyDestination | TextureUsage::Sampled};
        constexpr rhi::AccessScope write{Stage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope read{Stage::FragmentShader, rhi::Access::ShaderRead};
        constexpr auto sampled = rhi::ImageLayout::ShaderReadOnly;
        const auto footprint = Take(device.GetCopyFootprint(desc));
        auto& queue = device.GetGraphicsQueue();
        const auto publish = [&](rhi::TextureHandle texture, Pixel pixel, uint64_t revision)
        {
            auto source = Take(device.CreateBuffer(
                {footprint.sizeBytes, MemoryUsage::Upload, BufferUsage::CopySource}));
            Check(device.WriteBuffer(source.GetHandle(), 0, core::Bytes(pixel)));
            auto list = Take(queue.Begin());
            Check(list.Barrier(
                texture,
                {rhi::ImageLayout::Undefined, rhi::ImageLayout::CopyDestination, {}, write}));
            Check(list.CopyBufferToTexture(source.GetHandle(), texture,
                                           {0, footprint.rowPitchBytes}));
            Check(list.Barrier(texture, {rhi::ImageLayout::CopyDestination, sampled, write, read}));
            const auto point = Take(queue.Submit(std::move(list)));
            return ImportedResource(texture,
                                    {revision,
                                     TextureRange{},
                                     {{TextureRange{}, revision, sampled, read.stage, read.access,
                                       GpuAccessHistory{write, read, {read}, {}}}}},
                                    point);
        };
        const auto pipeline = MakeSamplingPipeline(device, shaders, Stage::FragmentShader);
        const auto draw =
            [&](Fixture& frame, rhi::TextureHandle image, ImportedResource& publication)
        {
            const auto imported = frame.Import("Host texture", image, desc, publication);
            const auto target = frame.Texture("Output", kTarget);
            frame.Capture(
                Sample(frame, imported, target, pipeline.GetHandle(), Stage::FragmentShader)
                    .color.version);
            return frame.Run(nullptr, {}, false);
        };
        auto t1 = Take(device.CreateTexture(desc));
        auto first = publish(t1.GetHandle(), {0, 255, 0, 255}, 1);
        Fixture a(device);
        const auto [old, oldSync] = draw(a, t1.GetHandle(), first);
        auto t2 = Take(device.CreateTexture(desc));
        auto second = publish(t2.GetHandle(), {0, 64, 0, 255}, 2);
        t1.Reset();
        Fixture b(device);
        const auto [current, currentSync] = draw(b, t2.GetHandle(), second);
        core::Require(Take(queue.Wait(current.point, kWaitNs)) == rhi::CompletionStatus::Completed,
                      "external publication timed out");
        for (const auto* sync : {&oldSync, &currentSync})
        {
            core::Require(std::ranges::none_of(sync->barriers, [](const auto& barrier)
                                               { return barrier.resource == 0; }),
                          "first graph sample should use the upload's established visibility");
        }
        core::Require(first.GetLastUse()->GetValue() == old.point.GetValue() &&
                          second.GetLastUse()->GetValue() == current.point.GetValue() &&
                          first.GetSnapshot().ranges.front().contentRevision == 1 &&
                          second.GetSnapshot().ranges.front().contentRevision == 2,
                      "replacing a publication changed an earlier graph's read");
        a.PixelAt(old.readbacks.at(0), 5, 5, {0, 255, 0, 255});
        b.PixelAt(current.readbacks.at(0), 5, 5, {0, 64, 0, 255});
        std::cout << "Externally uploaded T1/T2 sampled without CPU waits\n";
    }

    struct TestWindow
    {
        HWND handle;
        ~TestWindow() { DestroyWindow(handle); }
    };

    void PresentWindow(rhi::Swapchain& swapchain, rhi::PresentableImage&& image)
    {
        std::optional<rhi::PresentableImage> pending(std::move(image));
        for (;;)
        {
            auto presented = swapchain.Present(std::move(*pending));
            if (auto* retry = std::get_if<rhi::PresentNotEnqueued>(&presented))
            {
                pending.emplace(std::move(retry->image));
                continue;
            }
            const auto status = Take(std::move(presented));
            core::Require(status == rhi::PresentStatus::Presented ||
                              status == rhi::PresentStatus::Suboptimal,
                          "window presentation was not accepted");
            return;
        }
    }

    void CancelWindow(rhi::Swapchain& swapchain, ExecutionBatch& batch)
    {
        for (;;)
        {
            auto returned = batch.CancelWindow();
            if (std::holds_alternative<ReturnNotEnqueued>(returned))
            {
                continue;
            }
            if (auto* image = std::get_if<rhi::ReturnedImage>(&returned))
            {
                PresentWindow(swapchain, std::move(image->image));
            }
            else if (const auto* error = std::get_if<rhi::RhiError>(&returned))
            {
                Check(*error);
            }
            return;
        }
    }

    void CheckWindowHandoff(rhi::BackendKind backend, const std::filesystem::path& shaders,
                            std::optional<rhi::AdapterRequest> adapterRequest)
    {
        auto instance = Take(rhi::Instance::Create({.backend = backend, .presentation = true}));
        const auto module = GetModuleHandleW(nullptr);
        constexpr rhi::Extent2D initial{64, 48};
        const TestWindow window{CreateWindowExW(0, L"STATIC", L"Origo graph handoff", WS_POPUP, 0,
                                                0, initial.width, initial.height, nullptr, nullptr,
                                                module, nullptr)};
        core::Require(window.handle != nullptr, "could not create the graph test window");
        ShowWindow(window.handle, SW_SHOWNOACTIVATE);
        auto surface = Take(rhi::win32::CreateSurface(instance, {window.handle, module}));
        const rhi::BindlessDesc bindings{8, 4};
        auto selection = rhi::SelectAdapters(
            Take(instance.EnumerateAdapters({.surface = &surface, .bindless = bindings})),
            adapterRequest);
        auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "RenderGraph window device",
            [&](const rhi::AdapterId& adapter)
            {
                return instance.CreateDevice(adapter,
                                             {.presentation = &surface, .bindless = bindings});
            }));
        auto& queue = device.GetGraphicsQueue();
        auto swapchain = Take(rhi::Swapchain::Create(device, queue, surface, {initial}));
        auto texture = Take(device.CreateTexture(kIntermediate));
        ImportedResource state(texture.GetHandle());
        constexpr Pixel green{0, 255, 0, 255};
        const rhi::TextureDesc scratchDesc{1, 1, Format::Rgba8Unorm, TextureUsage::ColorAttachment};
        const auto footprint = Take(device.GetCopyFootprint(kIntermediate));
        TransientPool transients(device);
        GpuTimings windowTimings(device, kTwoPassBudget);
        TimingRequest timing{windowTimings, TimingMode::All};
        CapturePool windowCaptures(device, {2, 2 * footprint.sizeBytes});
        const auto recordOutput =
            [&](rhi::AcquiredImage&& image, rhi::GraphicsPipelineHandle pipeline)
        {
            const auto info = swapchain.GetInfo();
            Fixture fixture(device);
            auto& graph = fixture.graph;
            const auto input = fixture.Import("scene submission intermediate", texture.GetHandle(),
                                              kIntermediate, state);
            const auto scratch = fixture.Texture("output submission transient", scratchDesc);
            const auto clear =
                graph.AddPass("Clear output submission transient", PassKind::Graphics);
            const auto cleared =
                graph.UseAttachment(clear, scratch, {}, {.clearColor = {0, 1, 1, 1}});
            const auto output = graph.ImportAcquiredTexture(
                "Swapchain",
                {info.extent.width, info.extent.height, info.format, TextureUsage::ColorAttachment},
                {});
            const auto sampled =
                Sample(fixture, input, output, pipeline, Stage::FragmentShader, info.extent);
            graph.Export(sampled.color.version, {Usage::Present}, TextureRange{});
            const std::array requests{
                CaptureRequest{cleared.token, PassBoundary::After, TextureRange{}},
                CaptureRequest{sampled.input, PassBoundary::Before, TextureRange{}}};
            const auto plan = std::get<ExecutionPlan>(graph.Compile());
            auto recorded = RecordWindowed(plan, device, swapchain, std::move(image),
                                           fixture.imports, fixture.callbacks,
                                           RecordingOptions{.transients = &transients,
                                                            .capturePool = &windowCaptures,
                                                            .captures = requests,
                                                            .timing = &timing});
            if (!std::holds_alternative<ExecutionBatch>(recorded))
            {
                auto returned = swapchain.CancelAcquired(std::move(image));
                if (auto* returnedImage = std::get_if<rhi::ReturnedImage>(&returned))
                {
                    PresentWindow(swapchain, std::move(returnedImage->image));
                }
                core::Require(!std::holds_alternative<CaptureDiagnostic>(recorded),
                              "window capture preflight rejected a non-acquired resource");
            }
            return Take(std::move(recorded));
        };
        const auto presentOutput = [&](rhi::SyncPoint sceneSubmission)
        {
            std::vector<RecordedReadback> readbacks;
            std::vector<CaptureReadback> captured;
            auto pipeline = MakeSamplingPipeline(device, shaders, Stage::FragmentShader,
                                                 swapchain.GetInfo().format);
            auto acquired = Take(swapchain.Acquire(kWaitNs));
            auto batch = recordOutput(std::move(acquired), pipeline.GetHandle());
            if (const auto recordingError = batch.GetRecordingError())
            {
                CancelWindow(swapchain, batch);
                Check(recordingError);
            }
            auto submission = batch.SubmitWindow(readbacks, captured);
            if (const auto* rejected = std::get_if<SubmitNotEnqueued>(&submission))
            {
                CancelWindow(swapchain, batch);
                Check(rejected->error);
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&submission);
                error && error->kind != rhi::RhiErrorKind::DeviceLost &&
                error->kind != rhi::RhiErrorKind::ExecutionUnknown)
            {
                CancelWindow(swapchain, batch);
            }
            auto submitted = Take(std::move(submission));
            const auto point = submitted.point;
            core::Require(point.GetValue() == sceneSubmission.GetValue() + 1 &&
                              state.GetLastUse()->GetValue() == point.GetValue() &&
                              state.GetSnapshot().ranges.front().layout ==
                                  rhi::ImageLayout::ShaderReadOnly,
                          "Output submission must extend the frame's last use exactly once");
            PresentWindow(swapchain, std::move(submitted.image));
            core::Require(Take(queue.Wait(point, kWaitNs)) == rhi::CompletionStatus::Completed &&
                              captured.size() == 2,
                          "Output submission must complete with both requested captures");
            CheckTiming(windowTimings, point, 2);
            const auto after = Take(captured[0].Read());
            const auto before = Take(captured[1].Read());
            core::Require(
                after.point.GetValue() == point.GetValue() &&
                    after.capture.position == PassBoundary::After &&
                    after.capture.requests == std::vector<size_t>{0} &&
                    std::ranges::equal(after.bytes, core::Bytes(kCyan)) &&
                    before.point.GetValue() == point.GetValue() &&
                    before.capture.position == PassBoundary::Before &&
                    before.capture.requests == std::vector<size_t>{1} &&
                    std::ranges::equal(before.bytes, core::Bytes(green)),
                "Output submission captures must contain the transient clear and original "
                "imported texel");
        };
        {
            Fixture frame(device);
            const auto intermediate =
                Produce(frame, texture.GetHandle(), state, kGreenClear, Stage::FragmentShader);
            CapturePool captures(device, {1, footprint.sizeBytes});
            const std::array requests{
                CaptureRequest{intermediate.token, PassBoundary::After, TextureRange{}}};
            auto [sceneSubmission, sync] = frame.Run(&captures, requests, false);
            presentOutput(sceneSubmission.point);
            core::Require(
                std::ranges::equal(Take(sceneSubmission.captures.front().Read()).bytes,
                                   core::Bytes(green)) &&
                    state.GetSnapshot().ranges.front().contentRevision == 1 &&
                    state.GetSnapshot().stateRevision == 2,
                "window scene and output submissions disagree with the intermediate content");
        }
        const auto generation = swapchain.GetInfo().generation;
        ShowWindow(window.handle, SW_SHOWMINNOACTIVE);
        core::Require(Take(swapchain.Rebuild({})) == rhi::RebuildStatus::Deferred,
                      "the minimized window must defer rebuilding");
        Fixture skipped(device);
        static_cast<void>(
            Produce(skipped, texture.GetHandle(), state, {0, 0, 0, 1}, Stage::FragmentShader));
        const auto [sceneSubmission, sync] = skipped.Run(nullptr, {}, false);
        core::Require(
            state.GetLastUse()->GetValue() == sceneSubmission.point.GetValue() &&
                state.GetSnapshot().stateRevision == 3,
            "an unavailable output must leave the frame settled at scene submission alone");

        ShowWindow(window.handle, SW_SHOWNOACTIVATE);
        constexpr rhi::Extent2D resized{80, 56};
        core::Require(SetWindowPos(window.handle, nullptr, 0, 0, resized.width, resized.height,
                                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != 0,
                      "could not resize the graph test window");
        core::Require(Take(swapchain.Rebuild(resized)) == rhi::RebuildStatus::Rebuilt &&
                          swapchain.GetInfo().generation > generation,
                      "the resumed window must have a new swapchain generation");
        {
            auto pipeline = MakeSamplingPipeline(device, shaders, Stage::FragmentShader,
                                                 swapchain.GetInfo().format);
            auto acquired = Take(swapchain.Acquire(kWaitNs));
            auto cancelled = recordOutput(std::move(acquired), pipeline.GetHandle());
            CancelWindow(swapchain, cancelled);
            core::Require(!windowTimings.Pending() && !windowTimings.Poll() &&
                              !cancelled.GetRunRecord().point &&
                              state.GetSnapshot().stateRevision == 3,
                          "window cancellation published an output submission");
        }
        Fixture resumed(device);
        static_cast<void>(
            Produce(resumed, texture.GetHandle(), state, kGreenClear, Stage::FragmentShader));
        auto [again, planned] = resumed.Run(nullptr, {}, false);
        presentOutput(again.point);
        Check(std::move(swapchain).Shutdown());
        texture.Reset();
        std::cout << "Window scene and output submissions, skip, acquire return, and resumed "
                     "generation verified\n";
        std::cout << "Window output submission presented with matching imported Before and "
                     "transient After captures\n";
    }

    void CheckColorBlend(rhi::Device& device, const std::filesystem::path& shaders)
    {
        namespace ids = shader::ids::BindlessProbe::AttachmentBlend;
        const auto alpha =
            Program(device, shaders / "AttachmentBlend.orsc",
                    {ids::kProgramId, ids::kLayoutSignature}, ids::kDefaultVariantId)
                .Graphics(device, ids::kDefaultVertexPassSizeBytes,
                          ids::kDefaultVertexPushSizeBytes, ids::kDefaultFragmentPassSizeBytes,
                          ids::kDefaultFragmentPushSizeBytes, {}, Format::Rgba8Unorm,
                          rhi::ColorBlendMode::Alpha);
        const auto draw =
            [pipeline = alpha.GetHandle()](Fixture& fixture, PassHandle pass, AccessToken color)
        {
            fixture.callbacks.push_back(
                {pass, GraphicsCallback{[=](GraphicsContext& context)
                                        {
                                            constexpr BindlessProbeAbi::AttachmentBlendDraw red{
                                                {{1.0f, 0.0f, 0.0f, 0.0f}}};
                                            auto arguments = kDraw;
                                            arguments.scissor = {1, 1, 5, 4};
                                            Check(context.Draw(color, pipeline, arguments,
                                                               {.push = core::Bytes(red)}));
                                        }}});
        };

        for (const bool overwrite : {false, true})
        {
            Fixture clear(device);
            auto target = clear.Texture("Color", kTarget);
            if (overwrite)
            {
                const auto prepare = clear.graph.AddPass("Establish old green", PassKind::Graphics);
                target =
                    clear.graph.UseAttachment(prepare, target, {}, {.clearColor = {0, 1, 0, 1}})
                        .version;
            }
            const auto blend = clear.graph.AddPass("Clear blue and blend red", PassKind::Graphics);
            const auto output =
                clear.graph.UseAttachment(blend, target, {}, {.clearColor = {0, 0, 1, 0.2f}});
            draw(clear, blend, output.token);
            clear.Capture(output.version);
            const auto plan = std::get<ExecutionPlan>(clear.graph.Compile());
            const PassIndex blendIndex = overwrite ? 1 : 0;
            const auto& attachment = plan.GetPasses()[blendIndex].accesses.front();
            core::Require(attachment.mode == AccessMode::Write && attachment.sources.empty(),
                          "clear with blending must not consume the previous version");
            const auto [submitted, sync] = clear.Run();
            const auto barrier =
                std::ranges::find_if(sync.barriers,
                                     [&](const PlannedBarrier& item)
                                     {
                                         return item.beforePass == blendIndex &&
                                                item.resource == attachment.input.resource;
                                     });
            const auto hazard =
                overwrite ? HazardKind::WriteAfterWrite : HazardKind::LayoutTransition;
            core::Require(barrier != sync.barriers.end() &&
                              barrier->destination.access == rhi::Access::ColorAttachmentWrite &&
                              barrier->hazards.size() == 1 &&
                              sync.hazards[barrier->hazards.front()].kind == hazard,
                          "the clear must synchronize the initial layout or the previous writer");
            clear.PixelAt(submitted.readbacks.front(), 2, 2, {170, 0, 85, 187});
            clear.PixelAt(submitted.readbacks.front(), 0, 0, {0, 0, 255, 51});
        }

        Fixture discard(device);
        const auto undefined = discard.Texture("Undefined color", kTarget);
        const auto pass = discard.graph.AddPass("Discard and blend", PassKind::Graphics);
        const auto discarded = discard.graph.UseAttachment(
            pass, undefined, {}, {.load = rhi::AttachmentLoadOp::Discard});
        draw(discard, pass, discarded.token);
        const auto discardPlan =
            std::get<ExecutionPlan>(discard.graph.Compile({.attachmentLoadStore = true}));
        auto batch = Take(RecordOffscreen(discardPlan, device, discard.imports, discard.callbacks,
                                          &discard.pool));
        const auto error = batch.GetRecordingError();
        const bool rejected = error && error->kind == rhi::RhiErrorKind::InvalidUsage &&
                              error->operation == "draw" && batch.GetRunRecord().commands.empty() &&
                              std::holds_alternative<rhi::RhiError>(batch.Submit());
        Check(batch.Cancel());
        core::Require(rejected,
                      "Discard with alpha blending must reject the draw during recording");
        std::cout << "Color blend: first-use and overwrite Clear match pixels without input "
                     "dependencies; Discard is rejected\n";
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
        const rhi::TextureDesc depth{kTarget.width, kTarget.height, Format::D32Float,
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
        std::ranges::copy(core::Bytes(identity), constants.begin());
        Fixture fixture(device);
        auto& graph = fixture.graph;
        const auto input = fixture.Import(
            "Vertex upload", {sizeof(vertices), MemoryUsage::Upload, BufferUsage::CopySource},
            core::Bytes(vertices));
        const auto cb = fixture.Import(
            "Identity", {kConstantBytes, MemoryUsage::Dynamic, BufferUsage::ConstantBuffer},
            constants);
        auto gpuVertices = fixture.Buffer("Depth vertices",
                                          {sizeof(vertices), MemoryUsage::GpuOnly,
                                           BufferUsage::CopyDestination | BufferUsage::ShaderRead});
        constexpr rhi::BufferRange vertexBytes{0, sizeof(vertices)};
        constexpr rhi::BufferRange constantBytes{0, kConstantBytes};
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
                               for (const bool isNear : {nearFirst, !nearFirst})
                               {
                                   const Push push{.firstRecord = isNear ? 0u : kDraw.vertexCount,
                                                   .packedColor = Pack(isNear ? kRed : kBlue)};
                                   const std::array views{ViewBinding{
                                       srv, Kind::StructuredBufferSrv, offsetof(Push, vertexSrv),
                                       vertexBytes, sizeof(Vertex)}};
                                   Check(context.Draw(out.token, pipeline, kDraw,
                                                      {ConstantBinding{passData, constantBytes},
                                                       core::Bytes(push),
                                                       views,
                                                       {}}));
                               }
                           }}});
            fixture.Capture(out.version);
        }
        const auto [output, sync] = fixture.Run();
        core::Require(std::ranges::count_if(sync.barriers,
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
    core::Require(argc == 3 || argc == 4,
                  "usage: origo-graph-pass-tests vulkan|d3d12 <shader directory> [adapter]");
    std::optional<rhi::AdapterRequest> adapterRequest;
    if (argc == 4)
    {
        adapterRequest = rhi::ParseAdapterRequest(std::filesystem::path(argv[3]).string());
        core::Require(adapterRequest.has_value(), "invalid adapter");
    }
    const std::wstring_view backend = argv[1];
    core::Require(backend == L"vulkan" || backend == L"d3d12", "unknown backend");
    auto instance = Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    const rhi::BindlessDesc bindless{32, 4};
    auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindless})),
                                         adapterRequest);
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
    CheckTimedUpdates(device, argv[2]);
    CheckTimingPages(device);
    CheckSampling(device, argv[2]);
    CheckSubresourceSampling(device, argv[2]);
    CheckSubresourceLayers(device);
    CheckColorBlend(device, argv[2]);
    CheckDepth(device, argv[2]);
    CheckCrossGraphReaders(device, argv[2], ReaderOutcome::Submitted);
    CheckCrossGraphReaders(device, argv[2], ReaderOutcome::Cancelled);
    CheckCrossGraphReaders(device, argv[2], ReaderOutcome::MissingVisibility);
    CheckCrossGraphCapture(device, argv[2], CaptureSource::ColorAttachment);
    CheckCrossGraphCapture(device, argv[2], CaptureSource::CopySource);
    CheckCrossGraphCapture(device, argv[2], CaptureSource::AfterShaderReads);
    CheckCrossGraphCapture(device, argv[2], CaptureSource::BetweenShaderReads);
    CheckExternalReplacement(device, argv[2]);
    Check(std::move(device).Shutdown());
    CheckWindowHandoff(instance.GetBackendKind(), argv[2], adapterRequest);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
