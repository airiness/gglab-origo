#pragma once

#include "DrawTriangle.h"
#include "GraphOverlay.h"
#include "SandboxMenu.h"
#include "WindowImageSettlement.h"

#include <imgui.h>
#include <origo/devtools/ImGuiRenderer.h>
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

            devtools::ImGuiGraph ImGuiView() { return {graph, imports, callbacks}; }

            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
        };

        struct ComposedOutput
        {
            rg::WriteResult<rg::TextureRange> color;
            size_t drawCount = 0;
            std::optional<devtools::ImGuiBufferLease> vertices;
        };

        struct SubmittedOutput
        {
            const char* caseName; // Static Sandbox case label.
            rhi::SyncPoint scenePoint;
            rhi::SyncPoint outputPoint;
            rg::GraphSnapshot graph;
            rg::GraphRunRecord run;
        };
    }

    struct GraphOverlay::Impl
    {
        explicit Impl(rhi::Device& device);
        void SetFormat(rhi::TextureFormat next);
        rhi::SyncPoint RenderCase(rhi::Extent2D extent);
        void DrawMenuControls(rhi::SyncPoint sceneSubmission);
        const ImDrawData& BuildMenu(rhi::Extent2D extent, rhi::SyncPoint sceneSubmission);
        rendergraph::WriteResult<rendergraph::TextureRange>
        AddComposite(overlay::Composition& frame, rendergraph::TextureVersion out,
                     rhi::Extent2D extent);
        overlay::ComposedOutput BuildOutput(overlay::Composition& frame,
                                            rendergraph::TextureVersion target,
                                            const ImDrawData* menuDraws, rhi::Extent2D extent);
        std::optional<rhi::PresentStatus> RenderWindow(rhi::Swapchain& swapchain);
        bool HasPendingWindowWork() const;
        std::optional<rhi::PresentStatus> SettleWindow(rhi::Swapchain& swapchain);

        struct PresentedOutput
        {
            rhi::SwapchainInfo target;
            CaseColor color;
            size_t drawCount;
            bool inspector;
            bool suboptimal;
        };

        rhi::Device& device;
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context;
        devtools::ImGuiRenderer renderer;
        std::optional<overlay::ExternalTexture> background;
        std::optional<rhi::TextureFormat> format;
        rhi::OwnedGraphicsPipeline compositePipeline;
        std::optional<overlay::SubmittedOutput> lastSubmission;
        SandboxMenu menu;
        std::variant<GraphicsShader, rhi::RhiError> triangleShader;
        std::optional<rhi::OwnedGraphicsPipeline> trianglePipeline;
        std::optional<rhi::OwnedGraphicsPipeline> quadrantPipeline;
        std::optional<rhi::RhiError> trianglePipelineError;
        std::optional<rhi::SyncPoint> lastWindowUse;
        WindowImageSettlement windowImage;
        std::optional<devtools::ImGuiBufferLease> windowVertices;
        std::optional<rendergraph::ExecutionBatch> windowBatch;
        std::optional<PresentedOutput> presenting;
        std::optional<CaseColor> reportedColor;
        uint64_t reportedGeneration = 0;
        bool reportedInspector = false;
    };
}
