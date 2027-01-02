#include "Win32Offscreen.h"

#include <origo/rhi/test/TestDevice.h>

namespace
{
    using namespace origo;
    using namespace foundry;
    using rhi::test::TestDevice;

    // The fake executes no shaders. Supply only the ranges that the real host maps.
    TestDevice* backend;
    std::vector<std::vector<std::byte>> readbacks;
    size_t supplied = 0;

    void SupplyReadbacks()
    {
        const auto ids = backend->GetReadbackIds();
        while (supplied < ids.size() && supplied < readbacks.size())
        {
            backend->SetReadbackBytes(ids[supplied], readbacks[supplied]);
            ++supplied;
        }
    }

    int Record(int argc, char** argv)
    {
        const auto plan = ParsePlan(argc, argv);
        const bool mesh = plan.mesh.has_value();
        const bool detailed = plan.NeedsDetailedShaders();
        constexpr rhi::MeshShaderLimits limits{
            {128, 128, 128}, 128, 256, 256, 32768, 16384, {65535, 65535, 65535}, 1u << 22};
        constexpr uint64_t kStorageBytes = 64 * 1024;
        TestDevice fixture(OffscreenBindings(mesh), false, kStorageBytes, limits);
        auto& device = fixture.GetDevice();
        const auto binding = foundry::detail::CheckBinding(device, true, mesh);
        const fs::path inputs = argv[2];
        for (size_t i = 0;; ++i)
        {
            const auto path = inputs / std::to_string(i);
            if (!fs::exists(path))
            {
                break;
            }
            readbacks.push_back(Take(core::ReadBinaryFile(path)));
        }
        backend = &fixture;
        fixture.SetAfterSubmit(SupplyReadbacks);
        foundry::detail::WithShaders(
            argv[1], binding, detailed, mesh,
            [&](const render::SceneShaderArtifacts& shaders)
            {
                Require(shaders.mesh.has_value() == mesh &&
                            shaders.work.has_value() == (mesh || detailed) &&
                            bool(shaders.work && shaders.work->detailed) == detailed,
                        "Wrong shader selection");
                ReplayOffscreen(plan, device, shaders);
            });
        const bool draw = mesh && plan.name != "empty" && plan.mesh->experimentalCapacity != 0;
        const auto draws = fixture.GetRecordedMeshDraws();
        Require(draws.size() == size_t(draw) && (!draw || draws.front().offsetBytes == 0),
                "Unexpected recorded Mesh draws");
        Require(supplied == readbacks.size() && supplied == fixture.GetReadbackIds().size(),
                "Unexpected readback inventory");
        Require(!std::move(device).Shutdown() && !fixture.HasBackendViolations(),
                "Dirty scripted shutdown");
        return 0;
    }
}

int main(int argc, char** argv)
try
{
    return Record(argc, argv);
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
