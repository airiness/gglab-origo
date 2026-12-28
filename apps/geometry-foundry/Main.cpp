#include "Replay.h"

#include <origo/core/Fnv1a.h>
#include <origo/core/Require.h>
#include <origo/geometry/ProceduralGeometry.h>

#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <utility>

namespace
{
    using namespace origo;
    using namespace origo::foundry;

    // Unit diameter along the widest axis. The contact sphere is a simulation proxy.
    auto MakeShapes()
    {
        return std::array{geometry::MakePlane(1, 1).value(), geometry::MakeCube(1).value(),
                          geometry::MakeSphere(0.5f, 32, 16).value(),
                          geometry::MakeCylinder(0.5f, 1, 32).value(),
                          geometry::MakeTorus(0.375f, 0.125f, 48, 20).value()};
    }

    uint64_t Digest(const geometry::ProceduralGeometry& mesh)
    {
        auto hash = core::kFnv1aOffsetBasis;
        const auto add = [&](uint64_t value) { core::AppendFnv1aLittleEndian64(hash, value); };
        const auto vector = [&](glm::vec3 v)
        {
            for (const auto component : {v.x, v.y, v.z})
            {
                add(std::bit_cast<uint32_t>(component));
            }
        };
        vector(mesh.boundsMin);
        vector(mesh.boundsMax);
        add(mesh.positions.size());
        for (size_t i = 0; i < mesh.positions.size(); ++i)
        {
            vector(mesh.positions[i]);
            vector(mesh.normals[i]);
        }
        add(mesh.triangleIndices.size());
        for (const auto index : mesh.triangleIndices)
        {
            add(index);
        }
        for (const auto section : mesh.sections)
        {
            add(section.firstTriangle);
            add(section.triangleCount);
        }
        return hash;
    }
}

int main(int argc, char** argv)
{
    try
    {
        core::Require(argc >= 2 && argc <= 4,
                      "Usage: origo-foundry-replay recipe [new-trace [reference-trace]]");
        if (argc == 4)
        {
            core::Require(std::filesystem::is_regular_file(argv[3]), "Missing reference trace");
        }
        // Text mode on Windows can hide trailing records after a SUB byte.
        std::ifstream input(argv[1], std::ios::binary);
        core::Require(input.is_open(), "Cannot open recipe");
        auto recording = Load(input);
        const auto shapes = MakeShapes();
        std::ofstream trace;
        if (argc >= 3)
        {
            core::Require(!std::filesystem::exists(argv[2]), "Trace already exists");
            trace.open(argv[2]);
            Save(trace, recording);
            for (size_t i = 0; i < shapes.size(); ++i)
            {
                const auto& mesh = shapes[i];
                trace << "shape " << i << " vertices " << mesh.positions.size() << " triangles "
                      << mesh.triangleIndices.size() / 3 << " sections " << mesh.sections.size()
                      << " digest " << Digest(mesh) << '\n';
            }
        }
        Replay replay(std::move(recording));
        const auto& world = replay.GetWorld();
        if (trace.is_open())
        {
            WriteCheckpoint(trace, world, {});
        }
        while (const auto changes = replay.Advance())
        {
            if (trace.is_open())
            {
                WriteCheckpoint(trace, world, *changes);
            }
        }
        if (trace.is_open())
        {
            trace.close();
            core::Require(trace.good(), "Could not finish trace");
        }
        if (argc == 4)
        {
            CompareFiles(argv[3], argv[2]);
        }
        uint64_t sections = 0;
        for (const auto& object : world.active)
        {
            sections += shapes.at(static_cast<size_t>(object.shape)).sections.size();
        }
        std::cout << "ticks " << world.tick << " births " << world.births << " rejected "
                  << world.rejected << " deaths " << world.deaths << " live " << world.active.size()
                  << " sections " << sections << '\n';
        std::cout.flush();
        core::Require(std::cout.good(), "Could not write summary");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
