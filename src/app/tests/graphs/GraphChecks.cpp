#include "GraphChecks.h"
#include "shaders/GraphCompositeAbi.h"
#include <GraphChecks/Composite.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <iostream>
#include <thread>

namespace origo::checks
{
    namespace
    {
        using GraphChecksAbi::CompositePush;
        namespace ids = shader::ids::GraphChecks::Composite;
        rhi::OwnedGraphicsPipeline Pipeline(rhi::Device& device, std::span<const std::byte> bytes,
                                            rhi::TextureFormat format, bool pattern)
        {
            const auto opened = shader::ShaderContainer::Open(bytes);
            Require(std::holds_alternative<shader::ShaderContainer>(opened),
                    "Invalid composite container");
            const auto& container = std::get<shader::ShaderContainer>(opened);
            const auto strategy = device.GetBindlessInfo()->strategy;
            const bool vk = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            const auto stage = [&](bool vertex)
            {
                const auto entry = container.FindEntry(
                    {ids::kProgramId, ids::kLayoutSignature},
                    {vk ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                     vk ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                     pattern ? ids::kQuadrantsVariantId : ids::kDefaultVariantId,
                     vertex ? shader::ShaderStage::Vertex : shader::ShaderStage::Fragment});
                Require(std::holds_alternative<shader::ShaderEntry>(entry),
                        "Missing composite shader entry");
                const auto& data = std::get<shader::ShaderEntry>(entry);
                return rhi::PipelineShader{
                    vertex ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment,
                    vk ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                    strategy,
                    data.entryPoint,
                    data.bytecode,
                    0,
                    pattern ? (vertex ? ids::kQuadrantsVertexPushSizeBytes
                                      : ids::kQuadrantsFragmentPushSizeBytes)
                            : (vertex ? ids::kDefaultVertexPushSizeBytes
                                      : ids::kDefaultFragmentPushSizeBytes)};
            };
            return Take(device.CreateGraphicsPipeline(
                {.vertex = stage(true), .fragment = stage(false), .colorFormat = format}));
        }
        rhi::DrawArguments Fullscreen(rhi::Extent2D size)
        {
            return {
                .vertexCount = 3,
                .viewport = {0, 0, static_cast<float>(size.width), static_cast<float>(size.height)},
                .scissor = {0, 0, size.width, size.height}};
        }
        uint64_t Revision(const rg::ImportSnapshot& state)
        {
            Require(state.ranges.size() == 1 && state.ranges[0].contentRevision.has_value(),
                    "missing imported color revision");
            return *state.ranges[0].contentRevision;
        }
    }
    Options Parse(std::span<char*> args)
    {
        Require(args.size() >= 2 && std::string_view(args[0]) == "--backend",
                "expected --backend vulkan|d3d12");
        const std::string_view backend = args[1];
        Require(backend == "vulkan" || backend == "d3d12", "invalid backend");
        Options options{backend == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12};
        for (size_t i = 2; i < args.size(); ++i)
        {
            const std::string_view arg = args[i];
            if (arg == "--window" && !options.window)
            {
                options.window = true;
            }
            else if (arg == "--desktop" && options.window && options.desktop.empty() &&
                     i + 1 < args.size())
            {
                options.desktop = args[++i];
                Require(!options.desktop.empty(), "empty desktop name");
            }
            else if (arg == "--adapter" && !options.adapter && i + 1 < args.size())
            {
                options.adapter = rhi::ParseAdapterRequest(args[++i]);
                Require(options.adapter.has_value(), "invalid adapter");
            }
            else
            {
                throw std::invalid_argument("unexpected option: " + std::string(arg));
            }
        }
        return options;
    }
    std::optional<rhi::Device> OpenDevice(rhi::Instance& instance, const Options& options)
    {
        auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters({nullptr, kBindings})),
                                             options.adapter);
        if (options.adapter && std::holds_alternative<rhi::AdapterUuid>(*options.adapter))
        {
            const auto& uuid = std::get<rhi::AdapterUuid>(*options.adapter);
            Require(std::ranges::count_if(selection.candidates, [&](const auto& candidate)
                                          { return candidate.adapter.deviceUuid == uuid; }) == 1,
                    "expected a unique adapter UUID");
        }
        if (selection.attempts.empty() && !options.adapter)
        {
            std::cerr << "No eligible graph adapter.\n";
            return {};
        }
        auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "graph test device", [&](const rhi::AdapterId& id)
            { return instance.CreateDevice(id, {.bindless = kBindings}); }));
        const auto& adapter = device.GetAdapterInfo();
        std::cout << "Adapter: " << adapter.name << " "
                  << (adapter.deviceUuid ? rhi::FormatAdapterUuid(*adapter.deviceUuid)
                                         : rhi::FormatAdapterRequest(*adapter.deviceLuid))
                  << std::endl;
        return device;
    }
    std::vector<std::byte> ReadShader(const std::filesystem::path& path)
    {
        auto data = core::ReadBinaryFile(path);
        Require(std::holds_alternative<std::vector<std::byte>>(data), "Cannot read test shader");
        return std::get<std::vector<std::byte>>(std::move(data));
    }
    void Wait(rhi::Device& device, rhi::SyncPoint point)
    {
        Require(Take(device.GetGraphicsQueue().Wait(point, kWaitNs)) ==
                    rhi::CompletionStatus::Completed,
                "graph wait timed out");
    }
    rg::TextureVersion Frame::Import(rhi::TextureHandle handle, const rhi::TextureDesc& desc,
                                     rg::ImportedResource& state)
    {
        const auto input = graph.ImportTexture(desc.debugName, handle, desc, state.GetSnapshot());
        rg::AddImportBinding(imports, {input.GetResourceIndex(), state});
        return input;
    }
    rg::ExecutionPlan Frame::Compile()
    {
        auto plan = graph.Compile({.attachmentLoadStore = true});
        if (const auto* err = std::get_if<rg::GraphDiagnostic>(&plan))
        {
            throw std::runtime_error(
                std::format("graph diagnostic {}", static_cast<int>(err->code)));
        }
        return std::get<rg::ExecutionPlan>(std::move(plan));
    }
    rg::ExecutionBatch Frame::Record(rhi::Device& device, const rg::ExecutionPlan& plan,
                                     const rg::RecordingOptions& options)
    {
        auto result = rg::RecordOffscreen(plan, device, imports, callbacks, options);
        if (auto* diagnostic = std::get_if<rg::CaptureDiagnostic>(&result))
        {
            throw std::runtime_error(
                std::format("capture diagnostic {}", static_cast<int>(diagnostic->code)));
        }
        return Take(std::move(result));
    }
    Background::Background(rhi::Device& device, rhi::Extent2D size,
                           std::span<const std::byte> shader, rhi::TextureFormat output)
        : extent(size), desc{size.width, size.height, kFormat,
                             rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                                 rhi::TextureUsage::CopySource,
                             "Background"},
          owner(Take(device.CreateTexture(desc))), state(owner.GetHandle()),
          quadrants(Pipeline(device, shader, kFormat, true)),
          composite(Pipeline(device, shader, output, false))
    {
    }
    Color Background::Produce(Frame& frame, bool pattern)
    {
        auto target = frame.Import(owner.GetHandle(), desc, state);
        auto pass = frame.graph.AddPass(pattern ? "Quadrants" : "Clear", rg::PassKind::Graphics);
        const auto color =
            frame.graph.UseAttachment(pass, target, {}, {.clearColor = {0, 1, 1, 1}});
        if (pattern)
        {
            frame.callbacks.push_back(
                {pass, rg::GraphicsCallback{
                           [=, this](rg::GraphicsContext& ctx)
                           {
                               const CompositePush push{0, extent.width / 2, extent.height / 2, 0};
                               Check(ctx.Draw(color.token, quadrants.GetHandle(),
                                              Fullscreen(extent), {{}, core::Bytes(push)},
                                              "Quadrants"));
                           }}});
        }
        frame.graph.Export(color.version, {rg::Usage::Sampled, rhi::PipelineStage::FragmentShader},
                           rg::TextureRange{});
        return color;
    }
    Color Background::Composite(Frame& frame, rg::TextureVersion target)
    {
        const auto input = frame.Import(owner.GetHandle(), desc, state);
        const auto pass = frame.graph.AddPass("Composite", rg::PassKind::Graphics);
        const auto sampled =
            frame.graph.Read(pass, input, {rg::Usage::Sampled, rhi::PipelineStage::FragmentShader},
                             rg::TextureRange{});
        const auto color = frame.graph.UseAttachment(pass, target, {}, {});
        frame.callbacks.push_back(
            {pass, rg::GraphicsCallback{
                       [=, this](rg::GraphicsContext& ctx)
                       {
                           const CompositePush push{};
                           const std::array views{
                               rg::ViewBinding{sampled, rhi::DescriptorKind::SampledTexture,
                                               offsetof(CompositePush, textureIndex)}};
                           Check(ctx.Draw(color.token, composite.GetHandle(), Fullscreen(extent),
                                          {{}, core::Bytes(push), views, {}}, "Composite"));
                       }}});
        return color;
    }
    Source Background::Published() const
    {
        return {state.GetLastUse().value(), Revision(state.GetSnapshot())};
    }
    Source Background::Imported(const Frame& frame, const rg::ExecutionPlan& plan) const
    {
        const auto& access = plan.GetPasses().front().accesses.front();
        const auto slot = access.input.resource;
        const auto binding = std::ranges::find(frame.imports, slot, &rg::ImportBinding::resource);
        Require(binding != frame.imports.end() && &binding->state.get() == &state &&
                    access.sources.size() == 1 &&
                    access.sources.front().importedRevision ==
                        Revision(plan.GetResources()[slot].initial),
                "wrong background import");
        return {binding->state.get().GetLastUse().value(),
                access.sources.front().importedRevision.value()};
    }
    void VerifyOutput(rhi::Device& device, const Snapshot& snapshot, Source producer,
                      rhi::SyncPoint output)
    {
        const auto& queue = device.GetGraphicsQueue();
        Require(queue.Owns(snapshot.input.point) && queue.Owns(producer.point) &&
                    queue.Owns(snapshot.run.point.value()) && queue.Owns(output),
                "foreign queue");
        Require(snapshot.input.point.GetValue() == producer.point.GetValue() &&
                    snapshot.input.revision == producer.revision,
                "wrong producer identity");
        Require(snapshot.run.point->GetValue() == output.GetValue() &&
                    output.GetValue() == producer.point.GetValue() + 1,
                "wrong output point");
        Require(
            !snapshot.graph.passes.empty() && snapshot.graph.passes.front().name == "Composite" &&
                !snapshot.run.commands.empty() &&
                snapshot.run.commands.front().name == "Composite" &&
                std::holds_alternative<rhi::DrawArguments>(snapshot.run.commands.front().arguments),
            "missing sampled output draw");
        const auto& input = snapshot.graph.passes.front().accesses.at(0);
        Require(input.sources.size() == 1 &&
                    input.sources.front().importedRevision == producer.revision &&
                    Revision(snapshot.graph.resources.at(input.input.resource).initial) ==
                        producer.revision,
                "stale sampled color");
    }
    void SettlementDeadline::Retry(std::string_view operation, const rhi::RhiError& error) const
    {
        if (std::chrono::steady_clock::now() >= end)
        {
            // Unwinding would destroy a pending command list or swapchain token.
            if (cause)
            {
                std::cerr << rhi::FormatError(*cause) << '\n';
            }
            std::cerr << "Timeout " << operation << ": " << rhi::FormatError(error) << std::endl;
            std::_Exit(EXIT_FAILURE);
        }
        std::this_thread::sleep_for(kRetryDelay);
    }
    [[noreturn]] void CancelOffscreen(rg::ExecutionBatch& batch, const rhi::RhiError& cause)
    {
        const SettlementDeadline deadline{&cause};
        while (batch.HasPendingList())
        {
            const auto error = batch.Cancel();
            if (!batch.HasPendingList())
            {
                Check(error);
                break;
            }
            deadline.Retry("cancelling offscreen graph", *error);
        }
        rhi::tests::CheckError(cause);
    }
    rg::SubmittedGraph Submit(rg::ExecutionBatch& batch, rg::ExecutionObservation* observation)
    {
        if (const auto& error = batch.GetRecordingError())
        {
            CancelOffscreen(batch, *error);
        }
        auto result = batch.Submit(observation);
        if (auto* submitted = std::get_if<rg::SubmittedGraph>(&result))
        {
            return std::move(*submitted);
        }
        const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&result);
        CancelOffscreen(batch, rejected ? rejected->error : std::get<rhi::RhiError>(result));
    }
    std::vector<std::byte> ReadPixels(rhi::Device& device, rg::SubmittedGraph& submitted,
                                      rhi::Extent2D extent)
    {
        Wait(device, submitted.point);
        Require(submitted.captures.size() == 1, "missing color capture");
        auto data = Take(submitted.captures.front().Read());
        Require(device.GetGraphicsQueue().Owns(data.point) &&
                    data.point.GetValue() == submitted.point.GetValue() && data.extent == extent &&
                    data.bytes.size() == rhi::GetRgba8RowBytes(extent.width) * extent.height,
                "readback point or extent mismatch");
        return std::move(data.bytes);
    }
    void CheckPixels(std::span<const std::byte> pixels, rhi::Extent2D size, bool pattern)
    {
        constexpr Pixel colors[] = {
            {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}};
        Require(pixels.size() == rhi::GetRgba8RowBytes(size.width) * size.height,
                "incorrect color byte count");
        for (uint32_t y = 0; y < size.height; ++y)
        {
            for (uint32_t x = 0; x < size.width; ++x)
            {
                const auto expected =
                    pattern ? colors[(x >= size.width / 2) + 2 * (y >= size.height / 2)]
                            : Pixel{0, 255, 255, 255};
                for (size_t i = 0; i < expected.size(); ++i)
                {
                    if (std::to_integer<uint8_t>(pixels[4 * (y * size.width + x) + i]) !=
                        expected[i])
                    {
                        throw std::runtime_error(
                            std::format("wrong background at ({}, {}) channel {}", x, y, i));
                    }
                }
            }
        }
    }
}
