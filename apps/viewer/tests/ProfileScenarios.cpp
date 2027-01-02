#include "../OffscreenProfile.h"
#include "../ViewerDiagnostics.h"
#include "../ViewerError.h"
#include <origo/viewer/ViewerScene.h>

#include <origo/core/Require.h>
#include <origo/rhi/Instance.h>

#include <iostream>

namespace
{
    using namespace origo;
    using namespace origo::viewer;
    namespace rg = rendergraph;
    using core::Require;

    constexpr int kNoAdapter = 77;
    constexpr uint64_t kWaitTimeoutNs = 5'000'000'000;

    void Exercise(rhi::Device& device, std::string_view mode)
    {
        OffscreenProfile profile(mode);
        auto fixture = ViewerScene::CreateRasterFixture();
        auto& scene = fixture.GetScene();
        const auto* right = fixture.FindInstance(fixture.GetFixture().right);
        Require(right && !fixture.GetMaterials().empty(), "missing raster fixture");
        const auto firstInvalidSection = static_cast<uint32_t>(right->overrides.size());
        const std::array overrides{
            render::MaterialOverride{firstInvalidSection, fixture.GetMaterials().front().id}};
        profile.Begin(scene);
        {
            ORIGO_PROFILE_SCOPE(profile.cpu, profile.operationScope);
            ORIGO_PROFILE_SCOPE(profile.cpu, profile.editScope);
            const auto error = scene.SetInstanceGeometry(right->id, right->geometry, overrides);
            Require(error && error->kind == render::SceneErrorKind::InvalidSection &&
                        error->sectionIndex == firstInvalidSection,
                    "expected rejected edit before publication");
        }
        profile.Finish(scene, "failed-edit");

        constexpr rhi::Extent2D kTargetExtent{7, 5};
        const rhi::TextureDesc desc{kTargetExtent.width, kTargetExtent.height,
                                    rhi::TextureFormat::Rgba8Unorm,
                                    rhi::TextureUsage::ColorAttachment, "Independent output"};
        const auto target = Take(device.CreateTexture(desc));
        rg::ImportedResource state(target.GetHandle());
        rg::Graph graph;
        const auto texture =
            graph.ImportTexture(desc.debugName, target.GetHandle(), desc, state.GetSnapshot());
        const auto pass = graph.AddPass("Clear independent output", rg::PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(pass, texture, {}, {}));
        const auto plan = Take(graph.Compile());
        const std::array imports{rg::ImportBinding{texture.GetResourceIndex(), state}};
        for (const bool cancel : {true, false})
        {
            profile.Begin(scene);
            {
                ORIGO_PROFILE_SCOPE(profile.cpu, profile.operationScope);
                auto* observation = profile.Scene() ? &profile.Scene()->graph : nullptr;
                auto batch =
                    Take(rg::RecordOffscreen(plan, device, imports, {}, nullptr, {}, observation));
                if (batch.GetRecordingError())
                {
                    static_cast<void>(batch.Cancel());
                    throw std::runtime_error("failed to record independent graph");
                }
                if (cancel)
                {
                    Require(!batch.Cancel() && !batch.GetRunRecord().point && !state.GetLastUse(),
                            "cancelled graph must not publish");
                    if (observation)
                    {
                        observation->result = batch.GetExecution();
                    }
                }
                else
                {
                    auto result = batch.Submit(observation);
                    if (batch.HasPendingList())
                    {
                        static_cast<void>(batch.Cancel());
                    }
                    const auto* sent = std::get_if<rg::SubmittedGraph>(&result);
                    Require(sent, "failed to submit independent graph");
                    ORIGO_PROFILE_SCOPE(profile.cpu, profile.waitScope);
                    Require(Take(device.GetGraphicsQueue().Wait(sent->point, kWaitTimeoutNs)) ==
                                rhi::CompletionStatus::Completed,
                            "independent graph did not complete");
                }
            }
            profile.Finish(scene, cancel ? "cancel" : "standalone");
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 3 || argc == 4, "expected <backend> <mode> [adapter]");
        const std::string_view backend = argv[1];
        Require(backend == "vulkan" || backend == "d3d12", "unknown backend");
        std::optional<rhi::AdapterRequest> adapter;
        if (argc == 4)
        {
            adapter = rhi::ParseAdapterRequest(argv[3]);
            Require(adapter.has_value(), "invalid adapter");
        }
        const auto api = backend == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
        auto instance = Take(rhi::Instance::Create({api}));
        auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters()), adapter);
        if (selection.attempts.empty() && !adapter)
        {
            return kNoAdapter;
        }
        auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "profile scenarios",
            [&](const rhi::AdapterId& id) { return instance.CreateDevice(id, {}); }));
        Emit({{"event", "device"},
              {"backend", backend},
              {"adapter", DescribeAdapter(device.GetAdapterInfo())}});
        Exercise(device, argv[2]);
        Require(!std::move(device).Shutdown(), "device shutdown failed");
        Emit({{"event", "complete"}, {"status", "passed"}});
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
