#include <origo/devtools/ImGuiRenderer.h>

#include "shaders/ImGuiAbi.h"

#include <DevtoolsOverlay/ImGui.h>
#include <imgui.h>
#include <origo/rhi/Device.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <stdexcept>

namespace origo::devtools
{
    namespace
    {
        namespace rg = rendergraph;
        namespace ui = shader::ids::DevtoolsOverlay::ImGui;
        using Format = rhi::TextureFormat;
        using Stage = rhi::PipelineStage;
        using Kind = rhi::DescriptorKind;
        using ImGuiAbi::OverlayPush;
        using ImGuiAbi::PackedOverlayVertex;
        constexpr ImTextureID kFontTextureId = 1;

        void Require(bool condition, const char* message)
        {
            if (!condition)
            {
                throw std::runtime_error(message);
            }
        }

        [[noreturn]] void Throw(const rhi::RhiError& error)
        {
            throw std::runtime_error(error.operation + ": " + error.message);
        }

        template <typename T> T Take(std::variant<T, rhi::RhiError> result)
        {
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                Throw(*error);
            }
            return std::get<T>(std::move(result));
        }

        rhi::PipelineShader ReadShader(const shader::ShaderContainer& container,
                                       rhi::BindlessStrategy binding, bool vertex)
        {
            const bool vulkan = binding == rhi::BindlessStrategy::VulkanMutableV1;
            const auto result = container.FindEntry(
                {ui::kProgramId, ui::kLayoutSignature},
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 ui::kDefaultVariantId,
                 vertex ? shader::ShaderStage::Vertex : shader::ShaderStage::Fragment});
            if (const auto* error = std::get_if<shader::ContainerError>(&result))
            {
                throw std::runtime_error(std::string("load ImGui shader: ") +
                                         (vulkan ? "spirv_1_6" : "sm_6_6") +
                                         (vertex ? " vertex: " : " fragment: ") +
                                         std::string(shader::DescribeContainerError(*error)));
            }
            const auto& entry = std::get<shader::ShaderEntry>(result);
            return {vertex ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment,
                    vulkan ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                    binding,
                    entry.entryPoint,
                    entry.bytecode,
                    0,
                    vertex ? ui::kDefaultVertexPushSizeBytes : ui::kDefaultFragmentPushSizeBytes};
        }

        struct FontTexture
        {
            FontTexture(rhi::Device& device, uint32_t width, uint32_t height)
                : desc{width, height, Format::Rgba8Unorm,
                       rhi::TextureUsage::CopyDestination | rhi::TextureUsage::Sampled,
                       "Overlay font atlas"},
                  owner(Take(device.CreateTexture(desc))), state(owner.GetHandle())
            {
            }

            rg::TextureVersion Import(ImGuiGraph frame)
            {
                const auto version = frame.graph.ImportTexture(desc.debugName, owner.GetHandle(),
                                                               desc, state.GetSnapshot());
                rg::AddImportBinding(frame.imports, {version.GetResourceIndex(), state});
                return version;
            }

            rhi::TextureDesc desc;
            rhi::OwnedTexture owner;
            rg::ImportedResource state;
        };

        struct OverlayDraw
        {
            uint32_t vertexBase;
            uint32_t count;
            rhi::Scissor scissor;
        };

        struct DrawStream
        {
            std::vector<PackedOverlayVertex> vertices;
            std::vector<OverlayDraw> draws;
        };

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
            {
                return static_cast<uint32_t>(
                    std::clamp(static_cast<double>(value), 0.0, static_cast<double>(limit)));
            };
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

        DrawStream BuildDrawStream(const ImDrawData& data, rhi::Extent2D extent)
        {
            DrawStream stream;
            for (const auto* list : data.CmdLists)
            {
                for (const auto& cmd : list->CmdBuffer)
                {
                    Require(!cmd.UserCallback, "ImGui renderer does not support draw callbacks");
                    const auto scissor = ClipScissor(cmd.ClipRect, data, extent);
                    if (cmd.ElemCount == 0 || !scissor)
                    {
                        continue;
                    }
                    Require(cmd.GetTexID() == kFontTextureId,
                            "ImGui renderer only supports draws using the font atlas");
                    constexpr auto kMaxVertexCount =
                        std::numeric_limits<uint32_t>::max() / sizeof(PackedOverlayVertex);
                    Require(cmd.ElemCount <= kMaxVertexCount - stream.vertices.size(),
                            "ImGui vertex stream is too large");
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
    }

    struct ImGuiBufferLease::Impl
    {
        Impl(rhi::Device& device, rhi::BufferDesc spec, std::span<const std::byte> bytes)
            : desc(std::move(spec)), owner(Take(device.CreateBuffer(desc))),
              state(owner.GetHandle())
        {
            if (auto error = state.WriteBuffer(device, 0, bytes))
            {
                Throw(*error);
            }
        }

        rg::BufferVersion Import(ImGuiGraph frame)
        {
            const auto version = frame.graph.ImportBuffer(desc.debugName, owner.GetHandle(), desc,
                                                          state.GetSnapshot());
            rg::AddImportBinding(frame.imports, {version.GetResourceIndex(), state});
            return version;
        }

        rhi::BufferDesc desc;
        rhi::OwnedBuffer owner;
        rg::ImportedResource state;
    };

    ImGuiBufferLease::ImGuiBufferLease(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    ImGuiBufferLease::ImGuiBufferLease(ImGuiBufferLease&&) noexcept = default;
    ImGuiBufferLease& ImGuiBufferLease::operator=(ImGuiBufferLease&&) noexcept = default;
    ImGuiBufferLease::~ImGuiBufferLease() = default;

    struct ImGuiRenderer::Impl
    {
        Impl(rhi::Device& device, std::span<const std::byte> shader)
            : device(device), shaderBytes(shader.begin(), shader.end()),
              fontSampler(Take(device.GetBuiltinSampler(rhi::BuiltinSampler::LinearClamp)))
        {
            const auto binding = device.GetBindlessInfo();
            Require(binding.has_value(), "ImGui renderer requires bindless bindings");
            const auto result = shader::ShaderContainer::Open(shaderBytes);
            if (const auto* error = std::get_if<shader::ContainerError>(&result))
            {
                throw std::runtime_error(std::string("load ImGui shader: ") +
                                         std::string(shader::DescribeContainerError(*error)));
            }
            const auto& container = std::get<shader::ShaderContainer>(result);
            vertex = ReadShader(container, binding->strategy, true);
            fragment = ReadShader(container, binding->strategy, false);
        }

        rhi::GraphicsPipelineHandle GetPipeline(Format format)
        {
            auto pipeline = pipelines.find(format);
            if (pipeline == pipelines.end())
            {
                pipeline = pipelines
                               .emplace(format, Take(device.CreateGraphicsPipeline(
                                                    {.vertex = vertex,
                                                     .fragment = fragment,
                                                     .colorFormat = format,
                                                     .colorBlend = rhi::ColorBlendMode::Alpha})))
                               .first;
            }
            return pipeline->second.GetHandle();
        }

        rhi::Device& device;
        std::vector<std::byte> shaderBytes;
        rhi::PipelineShader vertex{};
        rhi::PipelineShader fragment{};
        rhi::SamplerHandle fontSampler;
        std::optional<FontTexture> font;
        std::map<Format, rhi::OwnedGraphicsPipeline> pipelines;
    };

    ImGuiRenderer::ImGuiRenderer(rhi::Device& device, std::span<const std::byte> shader)
        : m_Impl(std::make_unique<Impl>(device, shader))
    {
    }

    ImGuiRenderer::~ImGuiRenderer() = default;

    ImGuiBufferLease ImGuiRenderer::AddFontUpload(ImGuiGraph frame, ImFontAtlas& atlas)
    {
        auto& impl = *m_Impl;
        Require(!impl.font || !impl.font->state.GetLastUse(), "ImGui font is already uploaded");
        unsigned char* pixels = nullptr;
        int width = 0;
        int height = 0;
        atlas.GetTexDataAsRGBA32(&pixels, &width, &height);
        Require(pixels && width > 0 && height > 0, "ImGui font atlas is empty");
        if (!impl.font)
        {
            impl.font.emplace(impl.device, static_cast<uint32_t>(width),
                              static_cast<uint32_t>(height));
        }
        auto& font = *impl.font;
        Require(font.desc.width == static_cast<uint32_t>(width) &&
                    font.desc.height == static_cast<uint32_t>(height),
                "ImGui font size changed during upload");
        const auto footprint = Take(impl.device.GetCopyFootprint(font.desc));
        const auto rowBytes = static_cast<size_t>(rhi::GetRgba8RowBytes(font.desc.width));
        std::vector<std::byte> bytes(footprint.sizeBytes);
        for (int row = 0; row < height; ++row)
        {
            std::memcpy(bytes.data() + row * size_t{footprint.rowPitchBytes},
                        pixels + row * rowBytes, rowBytes);
        }
        auto upload = std::make_unique<ImGuiBufferLease::Impl>(
            impl.device,
            rhi::BufferDesc{bytes.size(), rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource,
                            "Font staging"},
            bytes);
        const auto from = upload->Import(frame);
        const auto to = font.Import(frame);
        const auto pass = frame.graph.AddPass("Upload overlay font", rg::PassKind::Copy);
        const auto source = frame.graph.Read(pass, from, {rg::Usage::CopySource},
                                             rhi::BufferRange{0, bytes.size()});
        const auto target = frame.graph.Write(pass, to, {rg::Usage::CopyDestination},
                                              rg::TextureRange{}, rg::WriteCoverage::FullOverwrite);
        const rhi::BufferImageLayout layout{0, footprint.rowPitchBytes};
        frame.callbacks.push_back(
            {pass, rg::CopyCallback{[=](rg::CopyContext& commands)
                                    {
                                        static_cast<void>(commands.CopyBufferToTexture(
                                            source, target.token, layout));
                                    }}});
        frame.graph.Export(target.version, {rg::Usage::Sampled, Stage::FragmentShader},
                           rg::TextureRange{});
        atlas.SetTexID(kFontTextureId);
        return ImGuiBufferLease(std::move(upload));
    }

    std::optional<ImGuiDrawPass>
    ImGuiRenderer::AddDrawPass(ImGuiGraph frame, rg::TextureVersion target, Format format,
                               rhi::Extent2D extent, const ImDrawData& data, std::string_view name)
    {
        auto stream = BuildDrawStream(data, extent);
        if (stream.draws.empty())
        {
            return {};
        }

        auto& impl = *m_Impl;
        Require(impl.font && impl.font->state.GetLastUse(), "ImGui font upload was not submitted");
        const auto pipeline = impl.GetPipeline(format);
        const auto bytes = std::as_bytes(std::span(stream.vertices));
        auto vertices = std::make_unique<ImGuiBufferLease::Impl>(
            impl.device,
            rhi::BufferDesc{bytes.size(), rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ShaderRead,
                            "Overlay vertices"},
            bytes);
        const auto vertexBuffer = vertices->Import(frame);
        const auto fontTexture = impl.font->Import(frame);
        const auto pass = frame.graph.AddPass(std::string(name), rg::PassKind::Graphics);
        const rhi::BufferRange range{0, bytes.size()};
        const auto vertexRead = frame.graph.Read(
            pass, vertexBuffer, {rg::Usage::ShaderResource, Stage::VertexShader}, range);
        const auto fontRead = frame.graph.Read(
            pass, fontTexture, {rg::Usage::Sampled, Stage::FragmentShader}, rg::TextureRange{});
        const auto color =
            frame.graph.UseAttachment(pass, target, {}, {.load = rhi::AttachmentLoadOp::Load});
        const auto sampler = impl.fontSampler;
        const auto drawCount = stream.draws.size();
        frame.callbacks.push_back(
            {pass,
             rg::GraphicsCallback{
                 [=, draws = std::move(stream.draws)](rg::GraphicsContext& commands)
                 {
                     const std::array views{rg::ViewBinding{vertexRead, Kind::RawBufferSrv,
                                                            offsetof(OverlayPush, vertices), range},
                                            rg::ViewBinding{fontRead, Kind::SampledTexture,
                                                            offsetof(OverlayPush, textureIndex)}};
                     const std::array samplers{
                         rg::SamplerBinding{sampler, offsetof(OverlayPush, samplerIndex)}};
                     OverlayPush push{};
                     push.scaleX = 2.0f / static_cast<float>(extent.width);
                     push.scaleY = -2.0f / static_cast<float>(extent.height);
                     push.decodeSrgb = format == Format::Rgba8Srgb || format == Format::Bgra8Srgb;
                     for (const auto& draw : draws)
                     {
                         push.vertexBase = draw.vertexBase;
                         const rhi::DrawArguments arguments{
                             .vertexCount = draw.count,
                             .viewport = {0, 0, static_cast<float>(extent.width),
                                          static_cast<float>(extent.height)},
                             .scissor = draw.scissor};
                         if (commands.Draw(
                                 color.token, pipeline, arguments,
                                 {{}, std::as_bytes(std::span{&push, 1}), views, samplers},
                                 "ImGui"))
                         {
                             break;
                         }
                     }
                 }}});
        return ImGuiDrawPass{color, drawCount, ImGuiBufferLease(std::move(vertices))};
    }
}
