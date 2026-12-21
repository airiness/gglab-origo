#include <origo/rendergraph/Graph.h>

#if ORIGO_CONSUMER_EXPECT_VULKAN || ORIGO_CONSUMER_EXPECT_D3D12
#include <origo/rendergraph/Execution.h>

#include <span>
#endif

#include <string>
#include <variant>

#if ORIGO_CONSUMER_EXPECT_VULKAN || ORIGO_CONSUMER_EXPECT_D3D12
#if !defined(ORIGO_RHI_HAS_VULKAN) || !defined(ORIGO_RHI_HAS_D3D12)
#error RenderGraph must propagate the RHI backend definitions.
#endif
static_assert(ORIGO_RHI_HAS_VULKAN == ORIGO_CONSUMER_EXPECT_VULKAN);
static_assert(ORIGO_RHI_HAS_D3D12 == ORIGO_CONSUMER_EXPECT_D3D12);

namespace
{
    namespace rg = origo::rendergraph;
    using RecordFunction = std::variant<rg::ExecutionBatch, origo::rhi::RhiError> (*)(
        const rg::ExecutionPlan&, origo::rhi::Device&, std::span<const rg::ImportBinding>,
        std::span<const rg::PassCallback>, rg::TransientPool*, const rg::RecordPreamble&,
        rg::ExecutionObservation*);

    // Reference the execution library at link time without opening a device.
    RecordFunction volatile recordOffscreen = &rg::RecordOffscreen;
}
#elif defined(ORIGO_RHI_HAS_VULKAN) || defined(ORIGO_RHI_HAS_D3D12)
#error The compiler-only consumer must not inherit RHI backend definitions.
#endif

int main()
{
#if ORIGO_CONSUMER_EXPECT_VULKAN || ORIGO_CONSUMER_EXPECT_D3D12
    if (!recordOffscreen)
    {
        return 1;
    }
#endif

    using namespace origo::rendergraph;

    Graph graph;
    const auto target = graph.CreateTexture("Color", {.width = 7, .height = 5});
    const auto pass = graph.AddPass("Clear", PassKind::Graphics);
    const auto clear = graph.UseAttachment(pass, target, {}, {});
    graph.Export(clear.version, {Usage::CopySource}, TextureRange{});
    const auto result = graph.Compile();
    const auto* plan = std::get_if<ExecutionPlan>(&result);
    return plan && DumpGraph(*plan).find("export copy-source r0.v1") != std::string::npos ? 0 : 1;
}
