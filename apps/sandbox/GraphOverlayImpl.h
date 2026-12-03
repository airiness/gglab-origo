#pragma once

#include "DrawTriangle.h"
#include "SandboxMenu.h"
#include "GraphInspector.h"
#include "GraphOverlay.h"
#include "shaders/GraphOverlayAbi.h"

#include <imgui.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/Device.h>

#include <array>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace origo::sandbox
{
    namespace overlay
    {
        namespace rg = rendergraph;
        inline constexpr rhi::Scissor kMenu{16, 16, 424, 248};
        inline constexpr std::array<uint8_t, 4> kBackground{32, 64, 96, 255};
        inline constexpr rg::ExecutionCapabilities kAttachments{.attachmentLoadStore = true};

        void Require(bool success, const char* message);
        void Check(const std::optional<rhi::RhiError>& error);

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

        void Wait(rhi::Device& device, rhi::SyncPoint point);
        rg::SubmittedGraph Submit(rg::ExecutionBatch& batch);
        std::optional<rhi::Scissor> ClipScissor(ImVec4 rect, const ImDrawData& data,
                                                rhi::Extent2D extent);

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
                const auto version =
                    graph.ImportTexture(texture.desc.debugName, texture.owner.GetHandle(),
                                        texture.desc, texture.state.GetSnapshot());
                rg::AddImportBinding(imports, {version.GetResourceIndex(), texture.state});
                return version;
            }

            rg::BufferVersion Import(ExternalBuffer& buffer)
            {
                const auto version =
                    graph.ImportBuffer(buffer.desc.debugName, buffer.owner.GetHandle(), buffer.desc,
                                       buffer.state.GetSnapshot());
                rg::AddImportBinding(imports, {version.GetResourceIndex(), buffer.state});
                return version;
            }

            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
        };

        struct OverlayDraw
        {
            uint32_t vertexBase;
            uint32_t count;
            rhi::Scissor scissor;
        };

        struct DrawStream
        {
            std::vector<SandboxOverlayAbi::PackedOverlayVertex> vertices;
            std::vector<OverlayDraw> draws;
        };

        struct SubmittedOutput
        {
            const char* caseName; // Static Sandbox case label.
            rhi::SyncPoint colorPoint;
            rhi::SyncPoint outputPoint;
            rg::GraphSnapshot graph;

            [[nodiscard]] GraphInspection Inspect() const
            {
                return {caseName, colorPoint.GetValue(), outputPoint.GetValue(), graph};
            }
        };
    }

    struct GraphOverlay::Impl
    {
        explicit Impl(rhi::Device& device);
        void UploadFont();
        void SetFormat(rhi::TextureFormat next);
        rhi::SyncPoint RenderCase(rhi::Extent2D extent);
        void DrawMenuControls(rhi::SyncPoint v1);
        overlay::DrawStream BuildMenu(rhi::Extent2D extent, rhi::SyncPoint v1);
        rendergraph::WriteResult<rendergraph::TextureRange>
        AddComposite(overlay::Composition& frame, rendergraph::TextureVersion out,
                     rhi::Extent2D extent);
        rendergraph::WriteResult<rendergraph::TextureRange>
        AddOverlay(overlay::Composition& frame, rendergraph::TextureVersion target,
                   overlay::ExternalBuffer& vertices, const overlay::DrawStream& stream,
                   rhi::Extent2D extent);
        rendergraph::WriteResult<rendergraph::TextureRange>
        BuildOutput(overlay::Composition& frame, rendergraph::TextureVersion target,
                    const overlay::DrawStream& stream,
                    std::optional<overlay::ExternalBuffer>& vertices, rhi::Extent2D extent);
        std::optional<rhi::PresentStatus> RenderWindow(rhi::Swapchain& swapchain);

        rhi::Device& device;
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context;
        std::optional<overlay::ExternalTexture> background;
        std::unique_ptr<overlay::ExternalTexture> font;
        rhi::SamplerHandle fontSampler;
        std::optional<rhi::TextureFormat> format;
        rhi::OwnedGraphicsPipeline compositePipeline;
        rhi::OwnedGraphicsPipeline overlayPipeline;
        std::optional<overlay::SubmittedOutput> lastSubmission;
        SandboxMenu menu;
        std::variant<GraphicsShader, rhi::RhiError> triangleShader;
        std::optional<rhi::OwnedGraphicsPipeline> trianglePipeline;
        std::optional<rhi::OwnedGraphicsPipeline> quadrantPipeline;
        std::optional<rhi::RhiError> trianglePipelineError;
        std::optional<rhi::SyncPoint> lastWindowUse;
        std::optional<CaseColor> reportedColor;
        uint64_t reportedGeneration = 0;
        bool reportedInspector = false;
    };
}
