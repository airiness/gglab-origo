#include "BindingInputs.h"

#include "../ViewerDiagnostics.h"
#include "../ViewerError.h"

#include <origo/core/Require.h>
#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/WorkBudget.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <array>
#include <chrono>

namespace origo::viewer::test
{
    namespace
    {
        using core::Require;
        constexpr uint32_t kSections = 2;
        constexpr render::SceneViewDesc kView{.extent = {32, 32}};
        constexpr render::GeometryWorkRequest kWork{
            .inspection = render::GeometryWorkInspection::Detailed, .frustumCulling = false};
        constexpr auto kTimeoutNs = std::chrono::nanoseconds(std::chrono::seconds(5)).count();

        render::ScenePublishReceipt Publish(render::SceneSession& session,
                                            render::SceneSection target)
        {
            auto frame = Take(session.SubmitView({.view = kView,
                                                  .includeGraphDiagnostics = true,
                                                  .geometryWork = kWork,
                                                  .bindingInputs = target}));
            const auto& receipt = frame.publication;
            const auto& inputs =
                std::get<std::shared_ptr<const render::SceneBindingInputs>>(receipt.bindingInputs);
            const auto& commands = std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                                       receipt.graphDiagnostics)
                                       ->run.commands;
            Require(frame.geometryWorkStatus == render::GeometryWorkObservationStatus::Submitted &&
                        !receipt.observationDiagnostic && inputs &&
                        inputs->binding.target == target && receipt.revision == inputs->revision &&
                        receipt.sequence == inputs->sequence && frame.raster.draws == kSections,
                    "Expected a sample of the submitted section and a Detailed observation");
            Emit({{"event", "publication"},
                  {"scene", receipt.sceneId},
                  {"sequence", receipt.sequence},
                  {"revision", receipt.revision},
                  {"point", receipt.point.GetValue()},
                  {"tableUploads", receipt.uploadCounts},
                  {"tableBytes", receipt.uploadBytes},
                  {"geometryUploads", frame.raster.geometryUploads},
                  {"geometryBytes", frame.raster.geometryUploadBytes},
                  {"scatter", std::ranges::count(commands, "Scatter scene table",
                                                 &rendergraph::RecordedCommand::name)}});
            return receipt;
        }

        void Deliver(render::SceneSession& session, rhi::Queue& queue,
                     std::span<const render::ScenePublishReceipt> receipts)
        {
            Require(rhi::tests::Take(queue.Wait(receipts.back().point, kTimeoutNs)) ==
                        rhi::CompletionStatus::Completed,
                    "Binding submission timed out");
            const auto poll = session.Poll();
            Require(!poll.settlement.diagnostic && !poll.settlement.geometryWorkPending &&
                        poll.probes.empty() && poll.geometryWork.size() == receipts.size(),
                    "Incomplete binding deliveries");
            for (size_t index = 0; index < receipts.size(); ++index)
            {
                const auto& result = poll.geometryWork[index];
                Require(MatchesWork(result, receipts[index], kView, kWork, queue) &&
                            result.publication.bindingInputs == receipts[index].bindingInputs,
                        "Delayed work lost the original binding inputs");
                Emit(DescribeWork(result));
            }
        }
    }

    void CheckBindingInputs(rhi::Device& device, const render::SceneShaderArtifacts& shaders)
    {
        auto scene = Take(render::RenderScene::Create({1, 2, 2, kSections}));
        const auto a = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto b = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
        constexpr std::array<glm::vec3, 4> positions{
            {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
        const auto mesh = [&](std::span<const uint32_t> indices, uint32_t first)
        {
            const std::array sections{render::GeometrySection{0, first, a},
                                      render::GeometrySection{first, 1, a}};
            return Take(scene.CreateGeometry({4, first + 1, {-1, -1, 0}, {1, 1, 0}, sections},
                                             {positions, indices}));
        };
        const auto left = mesh(std::array<uint32_t, 6>{0, 1, 2, 2, 3, 0}, 1);
        const auto right = mesh(std::array<uint32_t, 9>{0, 1, 2, 2, 3, 0, 3, 0, 1}, 2);
        Require(left.GetGeneration() == right.GetGeneration() && left.GetSlot() != right.GetSlot(),
                "Rebinding must preserve the generation but change the slot");
        glm::mat4 transform(1);
        transform[0].x = 2;
        transform[3] = {0.5f, -0.25f, -6, 1};
        const std::array overrides{render::MaterialOverride{1, b}};
        const render::SceneSection target{
            Take(scene.CreateInstance({left, transform, true, overrides})), 1};

        Emit({{"event", "objects"},
              {"instance", ObjectId(target.instance)},
              {"left", ObjectId(left)},
              {"right", ObjectId(right)},
              {"a", ObjectId(a)},
              {"b", ObjectId(b)}});
        constexpr auto kGroup = render::test::WorkBudget{kSections, kSections}.ConsumptionBytes();
        constexpr uint64_t kGeometryBytes = 1024;
        render::test::RunWorkSession(
            device, scene, shaders, kGeometryBytes, {2 * kGroup, 2},
            [&](render::SceneSession& session)
            {
                auto& queue = device.GetGraphicsQueue();
                const auto before = Publish(session, target);
                Require(!scene.SetInstanceGeometry(target.instance, right), "Rebind geometry");
                const std::array pair{before, Publish(session, target)};
                Deliver(session, queue, pair);

                // Both geometries and materials are resident. Start a new checkpoint
                // without any edit, then publish each logical change in isolation.
                Deliver(session, queue, std::array{Publish(session, target)});
                for (const auto material :
                     {std::optional{a}, std::optional<render::MaterialId>{}, std::optional{b}})
                {
                    const auto previous = session.GetState();
                    std::optional<render::SceneOverrideEdit> edit;
                    Require(!scene.SetMaterialOverride(target.instance, target.sectionIndex,
                                                       material, &edit) &&
                                edit && edit->revision == previous.acceptedRevision + 1 &&
                                edit->revision == session.GetState().acceptedRevision &&
                                session.GetState().publishedRevision == previous.publishedRevision,
                            "Override must advance acceptance alone");
                    Emit({{"event", "override-edit"}, {"edit", DescribeEdit(*edit)}});
                    Deliver(session, queue, std::array{Publish(session, target)});
                }
            });
    }
}
