#include "GraphOverlay.h"

#include "CommandLine.h"
#include "ExecutableDirectory.h"
#include "shaders/GraphOverlayAbi.h"

#include <SandboxOverlay/Composite.h>
#include <SandboxOverlay/Overlay.h>
#include <imgui.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/Device.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace origo::sandbox
{
    namespace
    {
        namespace rg = rendergraph;
        using Stage = rhi::PipelineStage;
        using Kind = rhi::DescriptorKind;
        using Format = rhi::TextureFormat;
        using SandboxOverlayAbi::CompositePush;
        using SandboxOverlayAbi::OverlayPush;
        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr uint64_t kAcquireNs = 50'000'000;
        constexpr rhi::Scissor kMenu{16, 16, 424, 248};
        constexpr std::array<uint8_t, 4> kBackground{32, 64, 96, 255};
        constexpr std::array<uint8_t, 4> kAlternateBackground{96, 32, 64, 255};
        constexpr rg::ExecutionCapabilities kAttachments{.attachmentLoadStore = true};

        void Require(bool success, const char* message)
        {
            if (!success)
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

        template <typename T, typename... Other> T Take(std::variant<T, Other...> value)
        {
            if constexpr ((std::is_same_v<Other, rhi::RhiError> || ...))
            {
                if (const auto* error = std::get_if<rhi::RhiError>(&value))
                {
                    Check(*error);
                }
            }
            if constexpr ((std::is_same_v<Other, rg::GraphDiagnostic> || ...))
            {
                if (const auto* error = std::get_if<rg::GraphDiagnostic>(&value))
                {
                    throw std::runtime_error("graph overlay planning diagnostic " +
                                             std::to_string(static_cast<int>(error->code)));
                }
            }
            return std::get<T>(std::move(value));
        }

        template <typename T> auto Bytes(const T& input)
        {
            return std::as_bytes(std::span{&input, 1});
        }

        void Wait(rhi::Device& device, rhi::SyncPoint point)
        {
            Require(Take(device.GetGraphicsQueue().Wait(point, kWaitNs)) ==
                        rhi::CompletionStatus::Completed,
                    "graph overlay frame did not complete");
        }

        rg::SubmittedGraph Submit(rg::ExecutionBatch& batch)
        {
            if (auto error = batch.GetRecordingError())
            {
                Check(batch.Cancel());
                Check(error);
            }
            auto submitted = batch.Submit();
            if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submitted))
            {
                Check(batch.Cancel());
                Check(rejected->error);
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&submitted);
                error && error->kind != rhi::RhiErrorKind::DeviceLost &&
                error->kind != rhi::RhiErrorKind::ExecutionUnknown)
            {
                Check(batch.Cancel());
            }
            return Take(std::move(submitted));
        }

        rhi::PresentStatus Present(rhi::Swapchain& swapchain, rhi::PresentableImage image)
        {
            std::optional pending(std::move(image));
            for (;;)
            {
                auto result = swapchain.Present(std::move(*pending));
                if (auto* retry = std::get_if<rhi::PresentNotEnqueued>(&result))
                {
                    pending.emplace(std::move(retry->image));
                    continue;
                }
                return Take(std::move(result));
            }
        }

        void CancelWindow(rhi::Swapchain& swapchain, rg::ExecutionBatch& batch)
        {
            for (;;)
            {
                auto result = batch.CancelWindow();
                if (std::holds_alternative<rg::ReturnNotEnqueued>(result))
                {
                    continue;
                }
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
                {
                    static_cast<void>(Present(swapchain, std::move(returned->image)));
                }
                else if (const auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    Check(*error);
                }
                return;
            }
        }

        void ReturnAcquisition(rhi::Swapchain& swapchain, rhi::AcquiredImage image)
        {
            std::optional pending(std::move(image));
            std::optional<rhi::CommandList> list;
            for (;;)
            {
                auto result = list ? swapchain.CancelAcquired(std::move(*pending), std::move(*list))
                                   : swapchain.CancelAcquired(std::move(*pending));
                if (auto* retry = std::get_if<rhi::CancelNotEnqueued>(&result))
                {
                    pending.emplace(std::move(retry->image));
                    list.emplace(std::move(retry->list));
                    continue;
                }
                if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
                {
                    static_cast<void>(Present(swapchain, std::move(returned->image)));
                }
                else if (const auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    Check(*error);
                }
                return;
            }
        }

        struct ExternalTexture
        {
            ExternalTexture(rhi::Device& device, rhi::TextureDesc spec)
                : desc(std::move(spec)), owner(Take(device.CreateTexture(desc))),
                  state(owner.GetHandle())
            {
            }

            rhi::TextureDesc desc;
            rhi::OwnedTexture owner;
            rg::ImportedResource state;
        };

        struct ExternalBuffer
        {
            ExternalBuffer(rhi::Device& device, rhi::BufferDesc spec,
                           std::span<const std::byte> bytes)
                : desc(std::move(spec)), owner(Take(device.CreateBuffer(desc))),
                  state(owner.GetHandle())
            {
                Check(state.WriteBuffer(device, 0, bytes));
            }

            rhi::BufferDesc desc;
            rhi::OwnedBuffer owner;
            rg::ImportedResource state;
        };

        struct Composition
        {
            rg::TextureVersion Import(ExternalTexture& texture)
            {
                imports.push_back({resourceCount++, texture.state});
                return graph.ImportTexture(texture.desc.debugName, texture.owner.GetHandle(),
                                           {texture.desc}, texture.state.GetSnapshot());
            }

            rg::BufferVersion Import(ExternalBuffer& buffer)
            {
                imports.push_back({resourceCount++, buffer.state});
                return graph.ImportBuffer(buffer.desc.debugName, buffer.owner.GetHandle(),
                                          buffer.desc, buffer.state.GetSnapshot());
            }

            rg::TextureVersion Target(rhi::TextureDesc desc, bool windowed)
            {
                ++resourceCount;
                return windowed ? graph.ImportAcquiredTexture("Swapchain", {desc}, {})
                                : graph.CreateTexture("Offscreen output", {desc});
            }

            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
            rg::ResourceIndex resourceCount = 0;
        };

        struct ShaderProgram
        {
            const char* filename;
            shader::ShaderIdentity identity;
            uint64_t variant;
            uint32_t vertexPush;
            uint32_t fragmentPush;
        };

        rhi::OwnedGraphicsPipeline CreatePipeline(rhi::Device& device, Format format,
                                                  ShaderProgram program, rhi::ColorBlendMode blend)
        {
            const auto binding = device.GetBindlessInfo().value().strategy;
            const bool vulkan = binding == rhi::BindlessStrategy::VulkanMutableV1;
            std::error_code pathError;
            const auto directory = GetExecutableDirectory(pathError);
            Require(!pathError, "could not locate the sandbox executable");
            const auto path = directory / "shaders" / "SandboxOverlay" / program.filename;
            std::ifstream stream(path, std::ios::binary);
            Require(static_cast<bool>(stream), "could not open the graph overlay shader");
            const std::string bytes{std::istreambuf_iterator<char>{stream}, {}};
            const auto code = std::get<shader::ShaderContainer>(
                shader::ShaderContainer::Open(std::as_bytes(std::span(bytes))));
            const auto entry = [&](shader::ShaderStage stage)
            {
                return std::get<shader::ShaderEntry>(code.FindEntry(
                    program.identity, {vulkan ? shader::TargetProfile::VulkanSpirv16
                                              : shader::TargetProfile::D3d12Sm66,
                                       vulkan ? shader::BindingStrategy::VulkanMutableV1
                                              : shader::BindingStrategy::D3d12DirectV1,
                                       program.variant, stage}));
            };
            const auto describe =
                [&](const shader::ShaderEntry& shader, rhi::ShaderStage stage, uint32_t push)
            {
                return rhi::PipelineShader{stage,
                                           vulkan ? rhi::ShaderProfile::VulkanSpirv16
                                                  : rhi::ShaderProfile::D3d12Sm66,
                                           binding,
                                           shader.entryPoint,
                                           shader.bytecode,
                                           0,
                                           push};
            };
            return Take(device.CreateGraphicsPipeline(
                {.vertex = describe(entry(shader::ShaderStage::Vertex), rhi::ShaderStage::Vertex,
                                    program.vertexPush),
                 .fragment = describe(entry(shader::ShaderStage::Fragment),
                                      rhi::ShaderStage::Fragment, program.fragmentPush),
                 .colorFormat = format,
                 .colorBlend = blend}));
        }

        rhi::DrawArguments Draw(uint32_t count, rhi::Extent2D extent, rhi::Scissor scissor)
        {
            return {.vertexCount = count,
                    .viewport = {0, 0, static_cast<float>(extent.width),
                                 static_cast<float>(extent.height)},
                    .scissor = scissor};
        }

        std::optional<rhi::Scissor> ClipScissor(ImVec4 rect, const ImDrawData& data,
                                                rhi::Extent2D extent)
        {
            const auto x = [&](float value)
            { return (value - data.DisplayPos.x) * data.FramebufferScale.x; };
            const auto y = [&](float value)
            { return (value - data.DisplayPos.y) * data.FramebufferScale.y; };
            rect = {x(rect.x), y(rect.y), x(rect.z), y(rect.w)};
            if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.z) ||
                !std::isfinite(rect.w) || rect.z <= rect.x || rect.w <= rect.y)
            {
                return {};
            }
            const auto clamp = [](float value, uint32_t limit)
            { return static_cast<uint32_t>(std::clamp(value, 0.0f, static_cast<float>(limit))); };
            const uint32_t left = clamp(std::floor(rect.x), extent.width);
            const uint32_t top = clamp(std::floor(rect.y), extent.height);
            const uint32_t right = clamp(std::ceil(rect.z), extent.width);
            const uint32_t bottom = clamp(std::ceil(rect.w), extent.height);
            if (right <= left || bottom <= top)
            {
                return {};
            }
            return rhi::Scissor{left, top, right - left, bottom - top};
        }

        struct OverlayVertex
        {
            float x;
            float y;
            float u;
            float v;
            uint32_t rgba;
        };
        static_assert(sizeof(OverlayVertex) == 20);

        struct OverlayDraw
        {
            uint32_t vertexBase;
            uint32_t count;
            rhi::Scissor scissor;
        };

        struct DrawStream
        {
            std::vector<OverlayVertex> vertices;
            std::vector<OverlayDraw> draws;
        };

        DrawStream BuildDrawStream(const ImDrawData& data, ImTextureID font, rhi::Extent2D extent)
        {
            DrawStream stream;
            for (const auto* list : data.CmdLists)
            {
                for (const auto& cmd : list->CmdBuffer)
                {
                    const auto scissor = ClipScissor(cmd.ClipRect, data, extent);
                    if (cmd.ElemCount == 0 || !scissor)
                    {
                        continue;
                    }
                    Require(!cmd.UserCallback && cmd.GetTexID() == font,
                            "graph overlay expects ordinary draws using the font atlas");
                    constexpr auto kMaxVertexCount =
                        std::numeric_limits<uint32_t>::max() / sizeof(OverlayVertex);
                    Require(cmd.ElemCount <= kMaxVertexCount - stream.vertices.size(),
                            "graph overlay vertex stream is too large");
                    stream.draws.push_back(
                        {static_cast<uint32_t>(stream.vertices.size()), cmd.ElemCount, *scissor});
                    for (uint32_t index = 0; index < cmd.ElemCount; ++index)
                    {
                        const auto& vertex =
                            list->VtxBuffer[list->IdxBuffer[cmd.IdxOffset + index] + cmd.VtxOffset];
                        stream.vertices.push_back(
                            {(vertex.pos.x - data.DisplayPos.x) * data.FramebufferScale.x,
                             (vertex.pos.y - data.DisplayPos.y) * data.FramebufferScale.y,
                             vertex.uv.x, vertex.uv.y, vertex.col});
                    }
                }
            }
            return stream;
        }

        constexpr const char* HazardName(rg::HazardKind kind)
        {
            switch (kind)
            {
            case rg::HazardKind::ReadAfterWrite:
                return "read after write";
            case rg::HazardKind::WriteAfterRead:
                return "write after read";
            case rg::HazardKind::WriteAfterWrite:
                return "write after write";
            case rg::HazardKind::LayoutTransition:
                return "layout transition";
            case rg::HazardKind::Visibility:
                return "visibility";
            }
            return "unknown";
        }

        void ShowBarriers(const rg::GraphSnapshot& snapshot, std::optional<rg::PassIndex> pass)
        {
            for (const auto& barrier : snapshot.synchronization.barriers)
            {
                if (barrier.beforePass != pass)
                {
                    continue;
                }
                std::string reasons;
                for (const auto index : barrier.hazards)
                {
                    if (!reasons.empty())
                    {
                        reasons += ", ";
                    }
                    reasons += HazardName(snapshot.synchronization.hazards[index].kind);
                }
                ImGui::BulletText("%s - %s", snapshot.resources[barrier.resource].name.c_str(),
                                  reasons.c_str());
            }
        }
    }

    struct GraphOverlay::Impl
    {
        explicit Impl(rhi::Device& device)
            : device(device), pool(device), context(ImGui::CreateContext(), ImGui::DestroyContext),
              background(device, {1, 1, Format::Rgba8Unorm,
                                  rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                                  "Frame background"}),
              pointSampler(Take(device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp))),
              fontSampler(Take(device.GetBuiltinSampler(rhi::BuiltinSampler::LinearClamp)))
        {
            ImGui::SetCurrentContext(context.get());
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.BackendRendererName = "Origo RHI";
            io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
            ImGui::StyleColorsDark();
            UploadFont();
        }

        void UploadFont()
        {
            unsigned char* pixels = nullptr;
            int width = 0;
            int height = 0;
            auto* atlas = ImGui::GetIO().Fonts;
            atlas->GetTexDataAsRGBA32(&pixels, &width, &height);
            atlas->SetTexID(1);
            font = std::make_unique<ExternalTexture>(
                device,
                rhi::TextureDesc{static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                 Format::Rgba8Unorm,
                                 rhi::TextureUsage::CopyDestination | rhi::TextureUsage::Sampled,
                                 "Overlay font atlas"});
            const auto footprint = Take(device.GetCopyFootprint(font->desc));
            const auto rowBytes = static_cast<size_t>(width) * 4;
            std::vector<std::byte> bytes(footprint.sizeBytes);
            for (int row = 0; row < height; ++row)
            {
                std::memcpy(bytes.data() + row * size_t{footprint.rowPitchBytes},
                            pixels + row * rowBytes, rowBytes);
            }
            ExternalBuffer upload(device,
                                  {bytes.size(), rhi::MemoryUsage::Upload,
                                   rhi::BufferUsage::CopySource, "Font staging"},
                                  bytes);
            Composition frame;
            const auto from = frame.Import(upload);
            const auto to = frame.Import(*font);
            const auto pass = frame.graph.AddPass("Upload overlay font", rg::PassKind::Copy);
            const auto source = frame.graph.Read(pass, from, {rg::Usage::CopySource},
                                                 rg::BufferRange{0, bytes.size()});
            const auto target =
                frame.graph.Write(pass, to, {rg::Usage::CopyDestination}, rg::TextureRange{},
                                  rg::WriteCoverage::FullOverwrite);
            const rhi::BufferImageLayout layout{0, footprint.rowPitchBytes};
            frame.callbacks.push_back(
                {pass, rg::CopyCallback{[=](rg::CopyContext& commands)
                                        {
                                            static_cast<void>(commands.CopyBufferToTexture(
                                                source, target.token, layout));
                                        }}});
            frame.graph.Export(target.version, {rg::Usage::Sampled, Stage::FragmentShader},
                               rg::TextureRange{});
            auto batch = Take(rg::RecordOffscreen(Take(frame.graph.Compile()), device,
                                                  frame.imports, frame.callbacks));
            static_cast<void>(Submit(batch));
            atlas->ClearTexData();
        }

        void SetFormat(Format next)
        {
            if (format == next)
            {
                return;
            }
            namespace scene = shader::ids::SandboxOverlay::Composite;
            namespace ui = shader::ids::SandboxOverlay::Overlay;
            compositePipeline = CreatePipeline(device, next,
                                               {"Composite.orsc",
                                                {scene::kProgramId, scene::kLayoutSignature},
                                                scene::kDefaultVariantId,
                                                scene::kDefaultVertexPushSizeBytes,
                                                scene::kDefaultFragmentPushSizeBytes},
                                               rhi::ColorBlendMode::Opaque);
            overlayPipeline = CreatePipeline(device, next,
                                             {"Overlay.orsc",
                                              {ui::kProgramId, ui::kLayoutSignature},
                                              ui::kDefaultVariantId,
                                              ui::kDefaultVertexPushSizeBytes,
                                              ui::kDefaultFragmentPushSizeBytes},
                                             rhi::ColorBlendMode::Alpha);
            format = next;
        }

        rhi::SyncPoint RenderBackground()
        {
            Composition frame;
            const auto target = frame.Import(background);
            const auto clear =
                frame.graph.AddPass("Clear frame background", rg::PassKind::Graphics);
            const auto& rgba = alternate ? kAlternateBackground : kBackground;
            rg::AttachmentOps ops;
            std::ranges::transform(rgba, ops.clearColor.begin(),
                                   [](uint8_t value) { return value / 255.0f; });
            const auto color = frame.graph.UseAttachment(clear, target, {}, ops);
            frame.graph.Export(color.version, {rg::Usage::Sampled, Stage::FragmentShader},
                               rg::TextureRange{});
            auto batch = Take(rg::RecordOffscreen(Take(frame.graph.Compile()), device,
                                                  frame.imports, frame.callbacks));
            const auto submitted = Submit(batch);
            if (appliedBackground != alternate)
            {
                std::cout << "Graph overlay background " << (alternate ? "alternate" : "default")
                          << " at V1 " << submitted.point.GetValue() << std::endl;
                appliedBackground = alternate;
            }
            return submitted.point;
        }

        DrawStream BuildMenu(rhi::Extent2D extent, rhi::SyncPoint v1)
        {
            ImGui::SetCurrentContext(context.get());
            auto& io = ImGui::GetIO();
            io.DisplaySize = {static_cast<float>(extent.width), static_cast<float>(extent.height)};
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({static_cast<float>(kMenu.x), static_cast<float>(kMenu.y)},
                                    ImGuiCond_Always);
            ImGui::SetNextWindowSize(
                {static_cast<float>(kMenu.width), static_cast<float>(kMenu.height)},
                ImGuiCond_Always);
            if (ImGui::Begin("RenderGraph", nullptr,
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                 ImGuiWindowFlags_NoCollapse))
            {
                if (ImGui::Checkbox("Alternate background (next frame)", &alternate))
                {
                    std::cout << "Graph overlay background change queued after V1 " << v1.GetValue()
                              << std::endl;
                }
                ImGui::Separator();
                if (snapshot)
                {
                    for (rg::PassIndex pass = 0; pass < snapshot->passes.size(); ++pass)
                    {
                        ImGui::PushID(static_cast<int>(pass));
                        if (ImGui::TreeNodeEx(snapshot->passes[pass].name.c_str(),
                                              ImGuiTreeNodeFlags_DefaultOpen))
                        {
                            ShowBarriers(*snapshot, pass);
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                    if (ImGui::TreeNodeEx("Final target state", ImGuiTreeNodeFlags_DefaultOpen))
                    {
                        ShowBarriers(*snapshot, std::nullopt);
                        ImGui::TreePop();
                    }
                }
            }
            ImGui::End();
            ImGui::Render();
            return BuildDrawStream(*ImGui::GetDrawData(), io.Fonts->TexID, extent);
        }

        rg::WriteResult<rg::TextureRange> AddComposite(Composition& frame, rg::TextureVersion out,
                                                       rhi::Extent2D extent)
        {
            const auto input = frame.Import(background);
            const auto pass = frame.graph.AddPass("Composite", rg::PassKind::Graphics);
            const auto sampled = frame.graph.Read(
                pass, input, {rg::Usage::Sampled, Stage::FragmentShader}, rg::TextureRange{});
            const auto color = frame.graph.UseAttachment(pass, out, {}, {});
            frame.callbacks.push_back(
                {pass, rg::GraphicsCallback{
                           [=, this](rg::GraphicsContext& commands)
                           {
                               const CompositePush push{};
                               const std::array views{
                                   rg::ViewBinding{sampled, Kind::SampledTexture,
                                                   offsetof(CompositePush, textureIndex)}};
                               const std::array samplers{rg::SamplerBinding{
                                   pointSampler, offsetof(CompositePush, samplerIndex)}};
                               static_cast<void>(commands.Draw(
                                   color.token, compositePipeline.GetHandle(),
                                   Draw(3, extent, {0, 0, extent.width, extent.height}),
                                   {{}, Bytes(push), views, samplers}, "Composite background"));
                           }}});
            return color;
        }

        rg::WriteResult<rg::TextureRange> AddOverlay(Composition& frame, rg::TextureVersion target,
                                                     ExternalBuffer& vertices,
                                                     const DrawStream& stream, rhi::Extent2D extent)
        {
            const auto vertexBuffer = frame.Import(vertices);
            const auto fontTexture = frame.Import(*font);
            const auto pass = frame.graph.AddPass("Debug overlay", rg::PassKind::Graphics);
            const rg::BufferRange range{0, vertices.desc.sizeBytes};
            const auto vertexRead = frame.graph.Read(
                pass, vertexBuffer, {rg::Usage::ShaderResource, Stage::VertexShader}, range);
            const auto fontRead = frame.graph.Read(
                pass, fontTexture, {rg::Usage::Sampled, Stage::FragmentShader}, rg::TextureRange{});
            const auto color =
                frame.graph.UseAttachment(pass, target, {}, {.load = rg::AttachmentLoad::Load});
            frame.callbacks.push_back(
                {pass, rg::GraphicsCallback{
                           [=, &stream, this](rg::GraphicsContext& commands)
                           {
                               const std::array views{
                                   rg::ViewBinding{vertexRead, Kind::RawBufferSrv,
                                                   offsetof(OverlayPush, vertices), range},
                                   rg::ViewBinding{fontRead, Kind::SampledTexture,
                                                   offsetof(OverlayPush, textureIndex)}};
                               const std::array samplers{rg::SamplerBinding{
                                   fontSampler, offsetof(OverlayPush, samplerIndex)}};
                               const bool srgb =
                                   format == Format::Rgba8Srgb || format == Format::Bgra8Srgb;
                               OverlayPush push{};
                               push.scaleX = 2.0f / static_cast<float>(extent.width);
                               push.scaleY = -2.0f / static_cast<float>(extent.height);
                               push.decodeSrgb = srgb;
                               for (const auto& draw : stream.draws)
                               {
                                   push.vertexBase = draw.vertexBase;
                                   if (commands.Draw(color.token, overlayPipeline.GetHandle(),
                                                     Draw(draw.count, extent, draw.scissor),
                                                     {{}, Bytes(push), views, samplers}, "ImGui"))
                                   {
                                       break;
                                   }
                               }
                           }}});
            return color;
        }

        rg::WriteResult<rg::TextureRange> BuildOutput(Composition& frame, const DrawStream& stream,
                                                      std::optional<ExternalBuffer>& vertices,
                                                      rhi::Extent2D extent, bool windowed)
        {
            const auto target = frame.Target(
                {extent.width, extent.height, format.value(), rhi::TextureUsage::ColorAttachment},
                windowed);
            auto composited = AddComposite(frame, target, extent);
            if (!stream.draws.empty())
            {
                const auto bytes = std::as_bytes(std::span(stream.vertices));
                vertices.emplace(device,
                                 rhi::BufferDesc{bytes.size(), rhi::MemoryUsage::Dynamic,
                                                 rhi::BufferUsage::ShaderRead, "Overlay vertices"},
                                 bytes);
                composited = AddOverlay(frame, composited.version, *vertices, stream, extent);
            }
            if (windowed)
            {
                frame.graph.Export(composited.version, {rg::Usage::Present}, rg::TextureRange{});
            }
            return composited;
        }

        std::vector<std::byte> ReadOutput(rhi::Extent2D extent, bool showMenu)
        {
            SetFormat(Format::Rgba8Unorm);
            const auto v1 = RenderBackground();
            const auto stream = showMenu ? BuildMenu(extent, v1) : DrawStream{};
            Composition frame;
            std::optional<ExternalBuffer> vertices;
            const auto output = BuildOutput(frame, stream, vertices, extent, false);
            const auto plan = Take(frame.graph.Compile(kAttachments));
            auto planned = Take(rg::SnapshotGraph(plan));
            const auto footprint = Take(device.GetCopyFootprint({extent.width, extent.height}));
            rg::CapturePool captures(device, {1, footprint.sizeBytes});
            const std::array requests{
                rg::CaptureRequest{output.token, rg::CapturePosition::After, rg::TextureRange{}}};
            auto batch = Take(rg::RecordOffscreen(plan, device, frame.imports, frame.callbacks,
                                                  &pool, captures, requests));
            auto submitted = Submit(batch);
            Require(submitted.point.GetValue() == v1.GetValue() + 1,
                    "the captured output must use the next graphics submission after V1");
            if (showMenu)
            {
                using Access = rhi::Access;
                const auto& barriers = batch.GetRunRecord().barriers;
                Require(
                    stream.draws.size() >= 2 && stream.draws.back().vertexBase != 0 &&
                        planned.passes.size() == 2 && planned.passes[0].name == "Composite" &&
                        planned.passes[1].name == "Debug overlay" &&
                        std::ranges::any_of(barriers,
                                            [](const rg::RecordedBarrier& recorded)
                                            {
                                                const auto& barrier = recorded.barrier;
                                                return barrier.source.access ==
                                                           Access::ColorAttachmentWrite &&
                                                       barrier.destination.access ==
                                                           Access::ColorAttachmentReadWrite &&
                                                       barrier.texture &&
                                                       barrier.texture->before ==
                                                           barrier.texture->after;
                                            }),
                    "the overlay must use distinct draw offsets and a same-layout color barrier");
            }
            snapshot = std::move(planned);
            Wait(device, submitted.point);
            Require(submitted.captures.size() == 1, "the output color capture was not submitted");
            return Take(submitted.captures.front().Read()).bytes;
        }

        std::optional<rhi::PresentStatus> RenderWindow(rhi::Swapchain& swapchain)
        {
            if (lastWindowUse)
            {
                Wait(device, *lastWindowUse);
            }
            const auto info = swapchain.GetInfo();
            SetFormat(info.format);
            const auto v1 = RenderBackground();
            lastWindowUse = v1;
            const auto stream = BuildMenu(info.extent, v1);
            Composition frame;
            std::optional<ExternalBuffer> vertices;
            static_cast<void>(BuildOutput(frame, stream, vertices, info.extent, true));
            const auto plan = Take(frame.graph.Compile(kAttachments));
            auto planned = Take(rg::SnapshotGraph(plan));

            auto acquired = swapchain.Acquire(kAcquireNs);
            if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
            {
                return *status == rhi::AcquireStatus::OutOfDate
                           ? std::optional{rhi::PresentStatus::OutOfDate}
                           : std::nullopt;
            }
            auto image = Take(std::move(acquired));
            const bool suboptimal = image.IsSuboptimal();
            auto recorded = rg::RecordWindowed(plan, device, swapchain, std::move(image),
                                               frame.imports, frame.callbacks);
            if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
            {
                ReturnAcquisition(swapchain, std::move(image));
                Check(*error);
            }
            auto batch = Take(std::move(recorded));
            if (auto error = batch.GetRecordingError())
            {
                CancelWindow(swapchain, batch);
                Check(error);
            }
            auto submission = batch.SubmitWindow();
            if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submission))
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
            lastWindowUse = submitted.graph.point;
            const auto result = Present(swapchain, std::move(submitted.image));
            Require(lastWindowUse->GetValue() == v1.GetValue() + 1,
                    "presentation must settle the next graphics submission after V1");
            snapshot = std::move(planned);
            if (!reportedWindow && !stream.draws.empty() && result != rhi::PresentStatus::OutOfDate)
            {
                std::cout << "Graph overlay presented V2 " << lastWindowUse->GetValue() << " with "
                          << stream.draws.size() << " draws and "
                          << snapshot->synchronization.barriers.size() << " barriers" << std::endl;
                reportedWindow = true;
            }
            return suboptimal && result == rhi::PresentStatus::Presented
                       ? rhi::PresentStatus::Suboptimal
                       : result;
        }

        rhi::Device& device;
        rg::TransientPool pool;
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context;
        ExternalTexture background;
        std::unique_ptr<ExternalTexture> font;
        rhi::SamplerHandle pointSampler;
        rhi::SamplerHandle fontSampler;
        std::optional<Format> format;
        rhi::OwnedGraphicsPipeline compositePipeline;
        rhi::OwnedGraphicsPipeline overlayPipeline;
        std::optional<rg::GraphSnapshot> snapshot;
        std::optional<rhi::SyncPoint> lastWindowUse;
        std::optional<bool> appliedBackground;
        bool alternate = false;
        bool reportedWindow = false;
    };

    GraphOverlay::GraphOverlay(rhi::Device& device) : m_Impl(std::make_unique<Impl>(device))
    {
    }
    GraphOverlay::~GraphOverlay() = default;

    void GraphOverlay::MousePosition(float x, float y)
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        ImGui::GetIO().AddMousePosEvent(x, y);
    }

    void GraphOverlay::MouseButton(bool down)
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        ImGui::GetIO().AddMouseButtonEvent(0, down);
    }

    void GraphOverlay::Focus(bool focused)
    {
        ImGui::SetCurrentContext(m_Impl->context.get());
        ImGui::GetIO().AddFocusEvent(focused);
    }

    std::optional<rhi::PresentStatus> GraphOverlay::RenderWindow(rhi::Swapchain& swapchain)
    {
        return m_Impl->RenderWindow(swapchain);
    }

    ExitCode RunGraphOverlayCheck(const OverlayCheckOptions& options)
    try
    {
        auto instance = Take(rhi::Instance::Create({.backend = options.backend}));
        const auto candidates =
            Take(instance.EnumerateAdapters({.bindless = kGraphOverlayBindings}));
        auto selection = rhi::SelectAdapters(candidates, options.requestedAdapter);
        if (selection.attempts.empty() && !options.requestedAdapter)
        {
            std::cout << "No adapter meets the graph overlay requirements.\n";
            return ExitCode::Failure;
        }
        auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "graph overlay device", [&](const rhi::AdapterId& adapter)
            { return instance.CreateDevice(adapter, {.bindless = kGraphOverlayBindings}); }));
        std::cout << "Graph overlay adapter: " << device.GetAdapterInfo().name << '\n';
        {
            GraphOverlay overlay(device);
            constexpr rhi::Extent2D extent{480, 320};
            ImDrawData drawData;
            drawData.DisplayPos = {10, 20};
            drawData.FramebufferScale = {2, 2};
            const auto clipped = ClipScissor({8, 19, 18, 26}, drawData, extent);
            Require(!ClipScissor({20, 25, 20, 30}, drawData, extent) &&
                        !ClipScissor({-25, -20, 0, 10}, drawData, extent) && clipped &&
                        clipped->x == 0 && clipped->y == 0 && clipped->width == 16 &&
                        clipped->height == 12,
                    "empty and offscreen clip rectangles must be skipped and partial ones clamped");
            const auto without = overlay.m_Impl->ReadOutput(extent, false);
            // Seed the snapshot shown by the next menu with a real overlay pass.
            static_cast<void>(overlay.m_Impl->ReadOutput(extent, true));
            const auto with = overlay.m_Impl->ReadOutput(extent, true);
            const auto expected = Bytes(kBackground);
            Require(without.size() == size_t{extent.width} * extent.height * expected.size() &&
                        with.size() == without.size(),
                    "both overlay fixtures must produce tightly packed RGBA8 targets");
            size_t changed = 0;
            size_t titleText = 0;
            size_t graphText = 0;
            for (uint32_t y = 0; y < extent.height; ++y)
            {
                for (uint32_t x = 0; x < extent.width; ++x)
                {
                    const auto offset = (size_t{y} * extent.width + x) * expected.size();
                    const auto baseline = std::span(without).subspan(offset, expected.size());
                    const auto actual = std::span(with).subspan(offset, expected.size());
                    Require(std::ranges::equal(baseline, expected),
                            "compositing without the overlay must preserve the clear color");
                    if (!std::ranges::equal(actual, baseline))
                    {
                        Require(x >= kMenu.x && x < kMenu.x + kMenu.width && y >= kMenu.y &&
                                    y < kMenu.y + kMenu.height,
                                "the overlay changed a pixel outside its menu");
                        ++changed;
                    }
                    if (x >= kMenu.x + 5 && x < kMenu.x + 96 && y >= kMenu.y && y < kMenu.y + 19 &&
                        std::to_integer<uint8_t>(actual[0]) > 180)
                    {
                        ++titleText;
                    }
                    if (x >= kMenu.x + 32 && x < kMenu.x + kMenu.width && y >= kMenu.y + 64 &&
                        y < kMenu.y + kMenu.height && std::to_integer<uint8_t>(actual[0]) > 180)
                    {
                        ++graphText;
                    }
                }
            }
            Require(changed > 0 && titleText > 0 && graphText > 0,
                    "the menu, title or graph diagnostics were not drawn");
            std::cout << "Graph overlay RGBA8 " << extent.width << 'x' << extent.height << ": "
                      << changed << " menu pixels changed, all pixels outside the menu preserved\n";
        }
        Check(std::move(device).Shutdown());
        return ExitCode::Success;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return ExitCode::Failure;
    }
}
