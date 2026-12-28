#include "Replay.h"

#include <origo/core/Fnv1a.h>
#include <origo/core/Require.h>
#include <origo/geometry/ProceduralGeometry.h>

#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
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

    void CheckLine(std::istream& input)
    {
        input >> std::ws;
        core::Require(input.eof() && !input.bad(), "Extra command fields");
    }

    void Record(const char* path, const char* checkpoints)
    {
        core::Require(!std::filesystem::exists(path), "Recipe already exists");
        std::string line;
        std::string command;
        std::getline(std::cin, line);
        std::istringstream header(line);
        header >> command;
        core::Require(command == "start", "Expected start tickHz capacity seed candidateBudget");
        LiveRecording live(ReadStart(header));
        CheckLine(header);
        const auto& world = live.GetWorld();
        std::optional<Intent> draft;
        std::ofstream trace;
        if (checkpoints)
        {
            core::Require(std::filesystem::weakly_canonical(path) !=
                              std::filesystem::weakly_canonical(checkpoints),
                          "Use separate recipe and checkpoint files");
            core::Require(!std::filesystem::exists(checkpoints), "Checkpoint file already exists");
            trace.open(checkpoints);
            WriteCheckpoint(trace, world, {});
        }

        const auto queue = [&](const Intent& intent)
        {
            const auto serial = live.Commit(intent);
            std::cout << "queued tick " << world.tick + 1 << " event " << serial << '\n';
        };
        std::cout << "ready tick 0\n";
        while (std::getline(std::cin, line))
        {
            std::istringstream input(line);
            if (!(input >> command))
            {
                continue;
            }
            if (command == "preview" || command == "queue")
            {
                const auto intent = ReadIntent(input);
                CheckLine(input);
                if (command == "preview")
                {
                    draft = intent;
                    std::cout << "preview ";
                    WriteIntent(std::cout, *draft);
                    continue;
                }
                queue(intent);
                continue;
            }
            if (command == "advance" || command == "step")
            {
                int64_t count = 1;
                if (command == "advance")
                {
                    core::Require(input >> count && count > 0 &&
                                      static_cast<Tick>(count) <=
                                          std::numeric_limits<uint32_t>::max() - world.tick,
                                  "Invalid tick count");
                }
                CheckLine(input);
                for (int64_t i = 0; i < count; ++i)
                {
                    const auto changes =
                        command == "step" ? std::optional{live.Step()} : live.Advance();
                    if (!changes)
                    {
                        break;
                    }
                    if (trace.is_open())
                    {
                        WriteCheckpoint(trace, world, *changes);
                    }
                }
                std::cout << "tick " << world.tick << " births " << world.births << " rejected "
                          << world.rejected << " deaths " << world.deaths << " live "
                          << world.active.size() << '\n';
                continue;
            }

            CheckLine(input);
            if (command == "commit" || command == "cancel")
            {
                core::Require(draft.has_value(), "No preview");
                if (command == "commit")
                {
                    queue(*draft);
                }
                else
                {
                    std::cout << "cancelled preview\n";
                }
                draft.reset();
            }
            else if (command == "pause" || command == "resume")
            {
                live.SetPaused(command == "pause");
                std::cout << command << " tick " << world.tick << '\n';
            }
            else if (command == "stop")
            {
                core::Require(!draft, "Commit or cancel the preview first");
                const auto recording = live.Stop();
                if (trace.is_open())
                {
                    trace.close();
                    core::Require(trace.good(), "Could not finish checkpoints");
                }
                core::Require(!std::filesystem::exists(path), "Recipe already exists");
                std::ofstream output(path);
                Save(output, recording);
                output.close();
                core::Require(output.good(), "Could not finish recording");
                std::cout << "saved ticks " << recording.GetEnd() << " events "
                          << recording.GetEvents().size() << '\n';
                return;
            }
            else
            {
                throw std::runtime_error("Unknown recording command");
            }
        }
        throw std::runtime_error("Missing stop command");
    }
}

int main(int argc, char** argv)
{
    try
    {
        if (argc >= 2 && std::string_view(argv[1]) == "--record")
        {
            core::Require(argc == 3 || argc == 4,
                          "Usage: origo-foundry-replay --record new-recipe [new-checkpoints]");
            Record(argv[2], argc == 4 ? argv[3] : nullptr);
            std::cout.flush();
            core::Require(std::cout.good(), "Could not write recording progress");
            return 0;
        }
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
