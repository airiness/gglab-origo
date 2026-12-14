#include "../SceneShaders.h"
#include "../ViewerError.h"
#include "../ViewerScene.h"

#include <origo/core/Require.h>
#include <origo/render/test/FixedWorkFixture.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <iostream>

namespace
{
    using namespace origo;

    void CheckCourtyard(rhi::Device& device, const std::filesystem::path& shaders,
                        const std::filesystem::path& testShaders)
    {
        auto courtyard = viewer::ViewerScene::CreateCourtyard();
        const auto instances = courtyard.GetInstances();
        const auto programs = viewer::SceneShaders::Load(shaders, true);
        const render::test::FixedWorkFixture work(device, testShaders);
        auto& scene = courtyard.GetScene();
        constexpr uint64_t kCourtyardStorageBytes = 74'944;
        constexpr uint64_t kCourtyardWorkBytes = 400;
        constexpr std::array counts{1u, 3u, 1u, 3u, 6u, 3u, 1u, 6u, 1u};
        std::vector<render::GeometryWorkItem> expected;
        core::Require(instances.size() == counts.size(), "Unexpected courtyard instance count");
        for (uint32_t slot = 0; slot < counts.size(); ++slot)
        {
            const auto& instance = instances[slot];
            for (uint32_t section = 0; section < counts[slot]; ++section)
            {
                expected.push_back({slot, section, instance.id.GetGeneration(),
                                    instance.geometry.GetGeneration()});
            }
        }
        const auto echo = instances[7].id;
        const std::array probes{render::SceneProbeRequest{instances[4].id, 4},
                                render::SceneProbeRequest{echo, 4}};
        work.Run(scene, programs.GetArtifacts(), kCourtyardStorageBytes,
                 {.maxOutstandingBytes = kCourtyardWorkBytes},
                 [&](render::SceneSession& session)
                 {
                     render::SceneViewDesc view{.extent = {32, 24}};
                     work.CheckFrame(session, {view, 9, 25, expected});
                     view.worldToView[3].x = 2.0f;
                     work.CheckFrame(session, {view, 9, 25, expected, probes});
                     core::Require(!scene.SetMaterialOverride(echo, 4, {}),
                                   "Could not restore Echo material");
                     work.CheckFrame(session, {view, 9, 25, expected, probes});
                     core::Require(!scene.SetRasterEnabled(echo, false), "Could not disable Echo");
                     std::fill(expected.begin() + 18, expected.begin() + 24,
                               render::GeometryWorkItem{});
                     work.CheckFrame(session, {view, 9, 19, expected, probes});
                 });
    }
}

int wmain(int argc, wchar_t** argv)
try
{
    using namespace origo;
    core::Require(argc == 4, "Expected backend, scene shaders and test shaders");
    const std::wstring_view backend = argv[1];
    core::Require(backend == L"vulkan" || backend == L"d3d12", "Unknown backend");
    auto instance = rhi::tests::Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    const rhi::BindlessDesc bindless{256, 8};
    auto selection =
        rhi::SelectAdapters(rhi::tests::Take(instance.EnumerateAdapters({.bindless = bindless})));
    auto device = rhi::tests::Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "courtyard work", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    std::cout << device.GetAdapterInfo().name << '\n';
    CheckCourtyard(device, argv[2], argv[3]);
    rhi::tests::Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
