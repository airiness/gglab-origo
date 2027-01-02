#include "MeshWork.h"

#include <origo/core/Require.h>
#include <origo/render/SceneSession.h>

#include <array>
#include <iostream>

namespace
{
    using namespace origo;
    using namespace render;
    using namespace render::detail;
    using core::Require;

    constexpr uint32_t kRow = 32768;
    constexpr uint32_t kMaxCleared = 65535 * 64;
    constexpr uint32_t kMaxRecord = 1u << 22;
    constexpr uint64_t kBufferBytes = uint64_t{kMaxRecord} * 16;
    constexpr rhi::MeshShaderLimits kLimits{{16, 1, 1},     16,        48, 16, 32768, 4,
                                            {kRow, 128, 1}, kMaxRecord};

    auto Plan(MeshDemand demand, uint32_t capacity = 12,
              const rhi::MeshShaderLimits& mesh = kLimits, uint32_t clearLimit = 65535,
              uint64_t bytes = kBufferBytes)
    {
        const GeometryWorkPlan work{.maps = 12, .capacity = capacity};
        return PlanMeshWork(demand, work, {64, 64}, mesh, clearLimit, bytes, bytes);
    }

    void CheckGroups()
    {
        const SceneViewRequest direct{};
        const SceneMeshRequest mesh{};
        Require(!direct.mesh && !direct.geometryWork && mesh.frustumCulling &&
                    !mesh.experimentalCapacity,
                "Explicit Mesh and complete default");
        MeshDemand demand;
        const std::array sphere{GeometrySection{0, 960}};
        demand.Include(sphere);
        Require(demand.groups == 60 && demand.sections == 1, "Sphere must span 60 groups");
        std::array<GeometrySection, 6> cube{};
        for (auto& face : cube)
        {
            face.triangleCount = 2;
        }
        demand.Include(cube);
        Require(demand.groups == 66 && demand.sections == 7, "Section boundaries lost");
        const auto complete = std::get<MeshPlan>(Plan(demand));
        const auto cut = std::get<MeshPlan>(Plan(demand, 6));
        Require(!complete.mayTruncate && cut.mayTruncate && complete.groupCapacity == 66 &&
                    cut.groupCapacity == 66,
                "Cut must preserve worst-case group storage");
        Require(std::get<GeometryWorkError>(Plan(demand, 1, kLimits, 65535, 16 * 66 - 1)).field ==
                    "maxBufferBytes",
                "One byte short cannot drop a group");
        const auto zero = std::get<MeshPlan>(Plan(demand, 0));
        const auto empty = std::get<MeshPlan>(Plan({}));
        Require(zero.mayTruncate && !zero.groupCapacity && !empty.mayTruncate &&
                    !empty.groupCapacity,
                "Static empty cases must not allocate groups");
        MeshDemand twice;
        twice.Include(cube);
        twice.Include(cube);
        Require(twice.sections == 12 && twice.groups == 12 &&
                    std::get<MeshPlan>(Plan(twice, 6)).mayTruncate,
                "Shared geometry counted once");
        MeshDemand tail;
        tail.Include(std::array{GeometrySection{0, 16}, GeometrySection{16, 17}});
        Require(tail.groups == 3, "The last partial group is required");
    }

    void CheckMixedBudget()
    {
        MeshDemand demand;
        demand.Include(
            std::array{GeometrySection{0, 1}, GeometrySection{1, 33}, GeometrySection{34, 2}});
        constexpr uint32_t groups = 1 + 3 + 1;
        constexpr uint64_t bytes = groups * 16;
        Require(demand.sections == 3 && demand.groups == groups, "Mixed section demand");
        for (const auto capacity : {3u, 2u, 1u})
        {
            const GeometryWorkPlan work{.maps = 3, .capacity = capacity};
            const auto plan = [&](uint64_t buffer, uint64_t storage)
            { return PlanMeshWork(demand, work, {64, 64}, kLimits, 65535, buffer, storage); };
            const auto accept = [&]
            {
                const auto p = std::get<MeshPlan>(plan(bytes, bytes));
                Require(p.groupCapacity == groups && p.mayTruncate == (capacity < 3),
                        "Truncation changed the worst-case group budget");
            };
            accept();
            for (const bool storage : {false, true})
            {
                const auto error = std::get<GeometryWorkError>(storage ? plan(bytes, bytes - 1)
                                                                       : plan(bytes - 1, bytes));
                Require(error.resource == "meshGroups" && error.actual == bytes &&
                            error.expected == bytes - 1 &&
                            error.field == (storage ? "maxStorageRangeBytes" : "maxBufferBytes"),
                        "One byte short must reject the entire expansion");
                accept();
            }
        }
    }

    void CheckLimits()
    {
        Require(!CheckMeshShader(kLimits), "Minimal local shape rejected");
        auto limits = kLimits;
        --limits.sharedMemoryBytes;
        Require(CheckMeshShader(limits).value().field == "sharedMemoryBytes",
                "Shared error flag is live");
        limits = kLimits;
        --limits.outputVertices;
        Require(CheckMeshShader(limits).value().field == "outputVertices", "Vertex limit ignored");
        limits = kLimits;
        limits.outputMemoryBytes = 1;
        Require(CheckMeshShader(limits).value().field == "outputMemoryBytes",
                "Vertex payload ignored");
        limits = kLimits;
        --limits.invocations;
        Require(CheckMeshShader(limits).value().field == "invocations", "Group size ignored");
        limits = kLimits;
        --limits.outputPrimitives;
        Require(CheckMeshShader(limits).value().field == "outputPrimitives",
                "Primitive limit ignored");
        limits = kLimits;
        --limits.localSize[0];
        Require(CheckMeshShader(limits).value().field == "localSizeX", "Local size ignored");
        Require(std::get<GeometryWorkError>(Plan({2, 1})).field == "minimum groups",
                "A nonempty section must reserve at least one group");
        Require(std::get<GeometryWorkError>(Plan({13, 13})).field == "sections",
                "More candidate sections than map slots");
        const GeometryWorkPlan work{.maps = 1, .capacity = 1};
        const auto plan = [&](rhi::Extent2D extent, uint64_t storage)
        { return PlanMeshWork({1, 1}, work, extent, kLimits, 65535, kBufferBytes, storage); };
        Require(std::get<GeometryWorkError>(plan({1, 1}, 15)).field == "maxStorageRangeBytes",
                "Short group range accepted");
        Require(std::get<GeometryWorkError>(plan({0, 1}, 16)).field == "minimum pixels" &&
                    std::get<GeometryWorkError>(plan({UINT32_MAX, UINT32_MAX}, 16)).field ==
                        "pixels",
                "Invalid attachment footprint accepted");
        for (const auto n : {1u, kRow - 1, kRow, kRow + 1, kMaxCleared})
        {
            Require(std::get<MeshPlan>(Plan({1, n})).groupCapacity == n, "Legal boundary rejected");
        }
        Require(std::get<GeometryWorkError>(Plan({1, kMaxCleared + 1})).resource ==
                    "clearMeshGroups",
                "Initialization exceeded compute X");
        Require(std::get<GeometryWorkError>(Plan({1, kMaxRecord + 1})).field == "groupCapacity",
                "Overlarge table silently clamped");
        Require(std::get<GeometryWorkError>(Plan({1, 65}, 1, kLimits, 1)).resource ==
                    "clearMeshGroups",
                "Smaller compute limit ignored");
        limits = kLimits;
        limits.totalGroupCount = 2 * kRow - 1;
        Require(std::get<GeometryWorkError>(Plan({1, kRow + 1}, 12, limits)).field ==
                    "totalGroupCount",
                "Padded dispatch overflow accepted");
        ++limits.totalGroupCount;
        Require(std::get<MeshPlan>(Plan({1, kRow + 1}, 12, limits)).groupCapacity == kRow + 1,
                "Padding boundary recovery failed");
        limits.groupCount[1] = 1;
        Require(std::get<GeometryWorkError>(Plan({1, kRow + 1}, 12, limits)).field == "groupsY",
                "Second row beyond device Y");
        limits = kLimits;
        --limits.groupCount[0];
        Require(std::get<GeometryWorkError>(Plan({1, kRow}, 12, limits)).field == "groupsX",
                "Full row beyond device X");
        limits = kLimits;
        limits.groupCount[2] = 0;
        Require(std::get<GeometryWorkError>(Plan({1, 1}, 12, limits)).field == "groupsZ",
                "Missing Z axis accepted");
    }
}

int main()
{
    try
    {
        CheckGroups();
        CheckMixedBudget();
        CheckLimits();
        std::cout << "Mesh demand, capacity, dispatch and output limits passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
