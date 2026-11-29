#include <origo/rendergraph/Graph.h>

#include <string>
#include <variant>

int main()
{
    using namespace origo::rendergraph;

    Graph graph;
    const auto target = graph.CreateTexture("Color", {{.width = 7, .height = 5}});
    const auto pass = graph.AddPass("Clear", PassKind::Graphics);
    const auto clear = graph.UseAttachment(pass, target, {}, {});
    graph.Export(clear.version, {Usage::CopySource}, TextureRange{});
    const auto result = graph.Compile();
    const auto* plan = std::get_if<ExecutionPlan>(&result);
    return plan && DumpGraph(*plan).find("export copy-source r0.v1") != std::string::npos ? 0 : 1;
}
