#include "MeshEvidence.h"
#include "MeshProbeLayout.h"
#include "SceneShaderTarget.h"

#include <SceneShaders/Composite.h>
#include <SceneTestShaders/ProbeLinearColor.h>
#include <SceneTestShaders/ProbeMeshArguments.h>
#include <SceneTestShaders/ProbeMeshBytes.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>

#include <algorithm>

namespace origo::render::test::mesh
{
    namespace
    {
        namespace generate = shader::ids::SceneTestShaders::ProbeMeshArguments;
        namespace paint = shader::ids::SceneTestShaders::ProbeMeshBytes;
        namespace composite = shader::ids::SceneShaders::Composite;
        using Push = SceneTestAbi::MeshProbe;
        using Stage = shader::ShaderStage;
        using Kind = rhi::DescriptorKind;
        constexpr rhi::TextureDesc kTarget{kSide, kSide, rhi::TextureFormat::Rgba8Unorm,
                                           rhi::TextureUsage::ColorAttachment |
                                               rhi::TextureUsage::Sampled};
        constexpr rhi::BufferRange kRecord{0, sizeof(rhi::MeshIndirectRecord)};
        constexpr rhi::Viewport kViewport{0, 0, kSide, kSide};
        constexpr rhi::Scissor kScissor{0, 0, kSide, kSide};

        struct ReadPixels
        {
            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
            std::vector<rg::CaptureRequest> requests;

            std::vector<std::byte> Sample(rhi::Device& device, rg::TextureVersion source,
                                          std::span<const std::byte> program,
                                          rhi::test::TestDevice* script, const fs::path& directory,
                                          uint32_t groups = 0)
            {
                const auto target =
                    detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
                const auto container = Take(shader::ShaderContainer::Open(program));
                const auto stage = [&](Stage type)
                {
                    const auto entry = Take(
                        container.FindEntry({composite::kProgramId, composite::kLayoutSignature},
                                            target.MakeKey(composite::kDefaultVariantId, type)));
                    return target.DescribeStage(entry, 0, sizeof(SceneAbi::CompositeIndices));
                };
                auto pipeline = Take(
                    device.CreateGraphicsPipeline({stage(Stage::Vertex), stage(Stage::Fragment)}));
                const auto pass = graph.AddPass("Read linear RGBA8", rg::PassKind::Graphics);
                const auto input = graph.Read(
                    pass, source, {rg::Usage::Sampled, rhi::PipelineStage::FragmentShader}, {});
                const auto output =
                    graph.UseAttachment(pass, graph.CreateTexture("Readback", kTarget), {}, {});
                callbacks.push_back(
                    {pass,
                     rg::GraphicsCallback{
                         [&](rg::GraphicsContext& context)
                         {
                             const SceneAbi::CompositeIndices push{};
                             const std::array views{
                                 rg::ViewBinding{input, Kind::SampledTexture,
                                                 offsetof(SceneAbi::CompositeIndices, color)}};
                             static_cast<void>(context.Draw(
                                 output.token, pipeline.GetHandle(),
                                 {.vertexCount = 3, .viewport = kViewport, .scissor = kScissor},
                                 {.push = core::Bytes(push), .views = views}, "Sample bytes"));
                         }}});
                requests.push_back({output.token, rg::PassBoundary::After, rg::TextureRange{}});
                rg::TransientPool transient(device);
                rg::CapturePool pool(device, {2, 1024 * 1024});
                const auto plan = Take(graph.Compile());
                auto batch = Take(rg::RecordOffscreen(
                    plan, device, imports, callbacks,
                    {.transients = &transient, .capturePool = &pool, .captures = requests}));
                if (const auto error = batch.GetRecordingError())
                {
                    static_cast<void>(batch.Cancel());
                    throw std::runtime_error(rhi::FormatError(*error));
                }
                auto result = batch.Submit();
                if (!std::holds_alternative<rg::SubmittedGraph>(result) && batch.HasPendingList())
                {
                    static_cast<void>(batch.Cancel());
                }
                auto submitted = Take(std::move(result));
                Complete(device, submitted.point, script);
                Require(submitted.captures.size() == requests.size(), "Probe capture missing");
                std::vector<std::byte> pixels;
                for (auto& ticket : submitted.captures)
                {
                    if (script)
                    {
                        ticket.Discard();
                        continue;
                    }
                    auto data = Take(ticket.Read());
                    Require(data.point.GetValue() == submitted.point.GetValue(), "Stale capture");
                    if (data.extent)
                    {
                        Require(pixels.empty() && data.extent->width == kSide &&
                                    data.extent->height == kSide &&
                                    data.bytes.size() == kSide * kSide * 4,
                                "Wrong RGBA extent");
                        pixels = std::move(data.bytes);
                        Save(directory / (requests.size() == 1 ? "lease.rgba" : "color.rgba"),
                             pixels);
                    }
                    else
                    {
                        Save(directory / "arguments.bin", data.bytes);
                        const std::array expected{groups, 1u, 1u};
                        Require(std::ranges::equal(data.bytes, core::Bytes(expected)),
                                "Wrong device-generated arguments");
                    }
                }
                Require(script || !pixels.empty(), "Missing sampled output");
                std::cout << "sample point=" << submitted.point.GetValue() << '\n';
                return pixels;
            }
        };
    }

    rhi::OwnedGraphicsPipeline LinearColor(rhi::Device& device, const fs::path& probes)
    {
        namespace program = shader::ids::SceneTestShaders::ProbeLinearColor;
        static_assert(program::kDefaultFragmentPushSizeBytes == sizeof(uint32_t));
        const auto target = detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
        const auto bytes = Take(core::ReadBinaryFile(probes / "ProbeLinearColor.orsc"));
        const auto container = Take(shader::ShaderContainer::Open(bytes));
        const auto stage = [&](Stage type)
        {
            const auto entry =
                Take(container.FindEntry({program::kProgramId, program::kLayoutSignature},
                                         target.MakeKey(program::kDefaultVariantId, type)));
            return target.DescribeStage(entry, 0, sizeof(uint32_t));
        };
        return Take(device.CreateGraphicsPipeline({stage(Stage::Vertex), stage(Stage::Fragment)}));
    }

    std::vector<std::byte> ReadColor(rhi::Device& device, detail::SceneColorStorage& color,
                                     std::span<const std::byte> program,
                                     rhi::test::TestDevice* script, const fs::path& directory)
    {
        ReadPixels read;
        const auto source = read.graph.ImportTexture("Scene Color", color.texture.GetHandle(),
                                                     color.desc, color.imported.GetSnapshot());
        rg::AddImportBinding(read.imports, {source.GetResourceIndex(), color.imported});
        return read.Sample(device, source, program, script, directory);
    }

    void Qualify(rhi::Device& device, const fs::path& programs, const fs::path& probes,
                 const fs::path& output, rhi::test::TestDevice* script)
    {
        const auto csBytes = Take(core::ReadBinaryFile(probes / "ProbeMeshArguments.orsc"));
        const auto msBytes = Take(core::ReadBinaryFile(probes / "ProbeMeshBytes.orsc"));
        const auto compositeBytes = Take(core::ReadBinaryFile(programs / "Composite.orsc"));
        const auto target = detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
        const auto cs =
            Take(Take(shader::ShaderContainer::Open(csBytes))
                     .FindEntry({generate::kProgramId, generate::kLayoutSignature},
                                target.MakeKey(generate::kDefaultVariantId, Stage::Compute)));
        const auto draw = Take(shader::ShaderContainer::Open(msBytes));
        const auto stage = [&](Stage type)
        {
            return Take(draw.FindEntry({paint::kProgramId, paint::kLayoutSignature},
                                       target.MakeKey(paint::kDefaultVariantId, type)));
        };
        const auto ms = stage(Stage::Mesh), ps = stage(Stage::Fragment);
        const auto describe = [&](const shader::ShaderEntry& entry)
        {
            Require(!entry.passSizeBytes && entry.pushSizeBytes == sizeof(Push),
                    "Unexpected probe layout");
            return target.DescribeStage(entry, 0, sizeof(Push));
        };
        // Compute-only containers carry block sizes in their generated header.
        static_assert(!generate::kDefaultComputePassSizeBytes &&
                      generate::kDefaultComputePushSizeBytes == sizeof(Push));
        auto compute = Take(device.CreateComputePipeline(
            {target.DescribeStage(cs, 0, sizeof(Push)), cs.threadGroupSize}));
        auto mesh = Take(device.CreateMeshPipeline({describe(ms), describe(ps), ms.threadGroupSize,
                                                    ms.maxOutputVertices, ms.maxOutputPrimitives}));
        for (uint32_t groups : {0, 1})
        {
            const auto directory = output / (groups ? "probe-bytes" : "probe-empty");
            Require(script || fs::create_directory(directory), "Probe output already exists");
            ReadPixels read;
            auto& graph = read.graph;
            const auto generatePass = graph.AddPass("Generate record", rg::PassKind::Compute);
            const auto buffer =
                graph.CreateBuffer("Arguments", {kRecord.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                                 rhi::BufferUsage::ShaderReadWrite |
                                                     rhi::BufferUsage::IndirectArgument});
            const auto args = graph.Write(
                generatePass, buffer, {rg::Usage::StructuredUav, rhi::PipelineStage::ComputeShader},
                kRecord, rg::WriteCoverage::FullOverwrite);
            const Push push{.groups = groups, .width = kSide};
            read.callbacks.push_back(
                {generatePass,
                 rg::ComputeCallback{[&](rg::ComputeContext& context)
                                     {
                                         const std::array views{rg::ViewBinding{
                                             args.token, Kind::StructuredBufferUav,
                                             offsetof(Push, arguments), kRecord, 4}};
                                         static_cast<void>(context.Dispatch(
                                             compute.GetHandle(), {1, 1, 1},
                                             {.push = core::Bytes(push), .views = views},
                                             "Generate record"));
                                     }}});
            read.requests.push_back({args.token, rg::PassBoundary::After, kRecord});
            const auto pass = graph.AddPass("Probe bytes", rg::PassKind::Graphics);
            const auto color = graph.UseAttachment(pass, graph.CreateTexture("Probe", kTarget), {},
                                                   {.clearColor = {0, 0, 0, 0}});
            const auto indirect =
                graph.Read(pass, args.version, {rg::Usage::IndirectArgument}, kRecord);
            read.callbacks.push_back(
                {pass, rg::GraphicsCallback{[&](rg::GraphicsContext& context)
                                            {
                                                static_cast<void>(context.DrawMeshIndirect(
                                                    color.token, mesh.GetHandle(), indirect,
                                                    kViewport, kScissor,
                                                    {.push = core::Bytes(push)}, "Probe bytes"));
                                            }}});
            const auto bytes =
                read.Sample(device, color.version, compositeBytes, script, directory, groups);
            if (script)
            {
                continue;
            }
            for (size_t offset = 0; offset < bytes.size(); offset += 4)
            {
                const auto i = static_cast<uint32_t>((offset / 4) % 256);
                const std::array pattern{i, 255u - i, i ^ 85u, (i + 37u) % 256};
                for (size_t c = 0; c < 4; ++c)
                {
                    Require(std::to_integer<uint32_t>(bytes[offset + c]) ==
                                (groups ? pattern[c] : 0),
                            std::format("Probe mismatch at byte {}", offset + c));
                }
            }
            std::cout << "qualified indirect=(" << groups << ",1,1) bytes=" << bytes.size() << '\n';
        }
    }
}
