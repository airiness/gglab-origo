#pragma once

#include <origo/rendergraph/Execution.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

struct ImDrawData;
struct ImFontAtlas;

namespace origo::devtools
{
    struct ImGuiGraph
    {
        rendergraph::Graph& graph;
        std::vector<rendergraph::ImportBinding>& imports;
        std::vector<rendergraph::PassCallback>& callbacks;
    };

    // Keep the lease until the host submits or cancels the batch, including retries. Dropping
    // it then hands storage retirement to the RHI, which tracks the actual GPU use.
    class ImGuiBufferLease
    {
    public:
        ImGuiBufferLease(ImGuiBufferLease&&) noexcept;
        ImGuiBufferLease& operator=(ImGuiBufferLease&&) noexcept;
        ~ImGuiBufferLease();

    private:
        friend class ImGuiRenderer;
        struct Impl;
        explicit ImGuiBufferLease(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_Impl;
    };

    struct ImGuiDrawPass
    {
        rendergraph::WriteResult<rendergraph::TextureRange> output;
        size_t drawCount;
        ImGuiBufferLease vertices;
    };

    // The host supplies the device, a matching ImGui shader container and the current atlas.
    // The renderer copies shader bytes and must outlive its recorded batches. The host owns
    // the ImGui context and drives graph compilation, recording, submission and presentation.
    class ImGuiRenderer
    {
    public:
        ImGuiRenderer(rhi::Device& device, std::span<const std::byte> shader);
        ~ImGuiRenderer();

        ImGuiRenderer(const ImGuiRenderer&) = delete;
        ImGuiRenderer& operator=(const ImGuiRenderer&) = delete;

        // Add one upload for the host's atlas and submit it on graphics before adding draw
        // passes. The atlas can release CPU pixels after this call. Both APIs throw on
        // preparation failure; discard the graph under construction if either throws.
        [[nodiscard]] ImGuiBufferLease AddFontUpload(ImGuiGraph frame, ImFontAtlas& atlas);
        // Copies the draw stream during the call. Only ordinary font-atlas draws are supported.
        // An empty result leaves the target unchanged.
        [[nodiscard]] std::optional<ImGuiDrawPass>
        AddDrawPass(ImGuiGraph frame, rendergraph::TextureVersion target, rhi::TextureFormat format,
                    rhi::Extent2D extent, const ImDrawData& data, std::string_view name);

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
