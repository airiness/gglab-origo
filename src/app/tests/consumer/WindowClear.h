#pragma once

#include <origo/app/WindowSubmission.h>

#include <array>
#include <utility>

namespace consumer
{
    inline auto WindowBackground(origo::rendergraph::Graph& graph,
                                 const origo::rhi::SwapchainInfo& info, std::array<float, 4> color)
    {
        namespace rg = origo::rendergraph;
        const auto image =
            graph.ImportAcquiredTexture("Window",
                                        {info.extent.width, info.extent.height, info.format,
                                         origo::rhi::TextureUsage::ColorAttachment},
                                        {});
        const auto pass = graph.AddPass("Clear", rg::PassKind::Graphics);
        const auto output = graph.UseAttachment(pass, image, {}, {.clearColor = color});
        return std::pair{output.version, pass};
    }

    inline auto WindowClear(const origo::rhi::SwapchainInfo& info, std::array<float, 4> color)
    {
        namespace rg = origo::rendergraph;
        rg::Graph graph;
        const auto [background, pass] = WindowBackground(graph, info, color);
        graph.Export(background, {rg::Usage::Present}, rg::TextureRange{});
        return std::pair{std::get<rg::ExecutionPlan>(graph.Compile()), pass};
    }
}
