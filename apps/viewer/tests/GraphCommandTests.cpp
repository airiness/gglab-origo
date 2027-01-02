#include "GraphCommandTests.h"

#include "../ViewerDiagnostics.h"

#include <origo/core/Require.h>

#include <array>
#include <iostream>
#include <utility>

namespace origo::viewer::tests
{
    namespace
    {
        namespace rg = rendergraph;
        using Groups = std::array<uint32_t, 3>;

        template <typename T> bool SameRectangle(const T& a, const T& b)
        {
            return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
        }

        void RequireDifferent(const rg::RecordedCommand& a, const rg::RecordedCommand& b)
        {
            core::Require(!SameCommand(a, b) && !SameCommand(b, a),
                          "Command comparison missed a changed field or kind");
        }
    }

    bool SameCommand(const rg::RecordedCommand& a, const rg::RecordedCommand& b)
    {
        if (a.name != b.name || a.pass != b.pass || a.accesses != b.accesses)
        {
            return false;
        }
        if (const auto* x = std::get_if<Groups>(&a.arguments))
        {
            const auto* y = std::get_if<Groups>(&b.arguments);
            return y && *x == *y;
        }
        if (const auto* x = std::get_if<rhi::DrawArguments>(&a.arguments))
        {
            const auto* y = std::get_if<rhi::DrawArguments>(&b.arguments);
            return y && x->firstVertex == y->firstVertex && x->vertexCount == y->vertexCount &&
                   x->firstInstance == y->firstInstance && x->instanceCount == y->instanceCount;
        }
        if (const auto* x = std::get_if<rg::RecordedMeshDraw>(&a.arguments))
        {
            const auto* y = std::get_if<rg::RecordedMeshDraw>(&b.arguments);
            return y && x->argumentAccess == y->argumentAccess && x->bytes == y->bytes &&
                   SameRectangle(x->viewport, y->viewport) && SameRectangle(x->scissor, y->scissor);
        }
        return false;
    }

    void CheckGraphCommands()
    {
        // The argument is pass access 2 at position 1 in the command access list.
        constexpr size_t kArgumentAccess = 2;
        constexpr uint64_t kOffsetBeyondFourGiB = (uint64_t{1} << 32) + 52;
        constexpr rhi::BufferRange kRecord{kOffsetBeyondFourGiB, sizeof(rhi::MeshIndirectRecord)};
        rg::GraphSnapshot graph;
        graph.resources.resize(3);
        graph.resources[0].name = "Color";
        graph.resources[1].name = "Items";
        graph.resources[2].name = "Arguments";
        graph.passes = {{.name = "Prepare",
                         .kind = rg::PassKind::Compute,
                         .accesses = {{.input = {2, 0},
                                       .output = rg::VersionId{2, 1},
                                       .use = {rg::Usage::StructuredUav},
                                       .mode = rg::AccessMode::Write}}},
                        {.name = "Render",
                         .kind = rg::PassKind::Graphics,
                         .accesses = {{.input = {0, 0},
                                       .use = {rg::Usage::ColorAttachment},
                                       .mode = rg::AccessMode::Write},
                                      {.input = {1, 1},
                                       .use = {rg::Usage::ShaderResource},
                                       .mode = rg::AccessMode::Read},
                                      {.input = {2, 1},
                                       .use = {rg::Usage::IndirectArgument},
                                       .mode = rg::AccessMode::Read,
                                       .ranges = {kRecord}}}}};
        rg::GraphRunRecord run;
        run.passes = {0, 1};
        run.commands = {
            {0, "Prepare", Groups{3, 4, 5}, {0}},
            {1, "Render", rhi::DrawArguments{6, 12, 2, 7}, {0}},
            {1,
             "Render",
             rg::RecordedMeshDraw{
                 kArgumentAccess, kRecord, {1.25f, 2.5f, 96.75f, 64.5f}, {3, 4, 91, 57}},
             {0, kArgumentAccess, 1}}};
        run.inputStatus = rg::ShaderInputStatus::Available;
        run.shaderInputs = {{2, 71, 89, {{"capacity", 13u}}}};
        const auto& mesh = run.commands.back();
        for (const auto& command : run.commands)
        {
            const auto copy = command;
            core::Require(SameCommand(command, copy), "Identical commands differ");
            for (const auto& other : run.commands)
            {
                if (&command != &other)
                {
                    auto changed = command;
                    changed.arguments = other.arguments;
                    RequireDifferent(command, changed);
                }
            }
        }
        const auto check = [&](auto change)
        {
            auto changed = mesh;
            change(std::get<rg::RecordedMeshDraw>(changed.arguments));
            RequireDifferent(mesh, changed);
        };
        check([](auto& draw) { ++draw.argumentAccess; });
        check([](auto& draw) { draw.bytes.offsetBytes += 4; });
        check([](auto& draw) { draw.bytes.sizeBytes += 4; });
        check([](auto& draw) { ++draw.viewport.x; });
        check([](auto& draw) { ++draw.viewport.y; });
        check([](auto& draw) { ++draw.viewport.width; });
        check([](auto& draw) { ++draw.viewport.height; });
        check([](auto& draw) { ++draw.scissor.x; });
        check([](auto& draw) { ++draw.scissor.y; });
        check([](auto& draw) { ++draw.scissor.width; });
        check([](auto& draw) { ++draw.scissor.height; });
        auto changed = mesh;
        ++changed.pass;
        RequireDifferent(mesh, changed);
        changed = mesh;
        changed.name += " copy";
        RequireDifferent(mesh, changed);
        changed = mesh;
        std::swap(changed.accesses[0], changed.accesses[1]);
        RequireDifferent(mesh, changed);
        changed = run.commands[0];
        ++std::get<Groups>(changed.arguments)[2];
        RequireDifferent(run.commands[0], changed);
        changed = run.commands[1];
        ++std::get<rhi::DrawArguments>(changed.arguments).firstInstance;
        RequireDifferent(run.commands[1], changed);
        std::cout << DescribeGraph(graph, run).dump() << '\n';
    }
}
