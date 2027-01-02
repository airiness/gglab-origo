#include <origo/rendergraph/Graph.h>

int main()
{
    using namespace origo::rendergraph;
    Graph graph;
    const auto color = graph.CreateTexture("Color", {.width = 1, .height = 1});
    const auto pass = graph.AddPass("Clear", PassKind::Graphics);
    const auto clear = graph.UseAttachment(pass, color, {}, {});
    graph.Export(clear.version, {Usage::CopySource}, TextureRange{});
    if (!std::holds_alternative<ExecutionPlan>(graph.Compile()))
    {
        return 1;
    }

    Graph invalid;
    const auto empty = invalid.CreateTexture("Empty", {.width = 1, .height = 1});
    const auto copy = invalid.AddPass("Copy", PassKind::Copy);
    (void)invalid.Read(copy, empty, {Usage::CopySource}, TextureRange{});
    const auto result = invalid.Compile();
    const auto* error = std::get_if<GraphDiagnostic>(&result);
    return error && error->code == DiagnosticCode::UndefinedRead ? 0 : 1;
}
