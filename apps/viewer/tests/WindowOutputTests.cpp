#include "../SceneShaders.h"
#include "../ViewerError.h"
#include "../ViewerScene.h"
#include "../WindowOutput.h"

#include <origo/rhi/test/AllocationCounter.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace origo::viewer
{
    namespace tests
    {
        struct ViewerSceneTestAccess
        {
            static void CheckIdentityAfterReorder()
            {
                auto scene = ViewerScene::Create();
                const auto left = scene.GetInstance(InstanceKey::Left).id;
                const auto right = scene.GetInstance(InstanceKey::Right).id;
                scene.Select(InstanceKey::Right);
                std::ranges::reverse(scene.m_Instances);
                Require(scene.GetInstances().front().id == right &&
                            scene.GetSelected().id == right &&
                            scene.GetInstanceName(left) == "left" &&
                            scene.GetInstanceName(right) == "right",
                        "reordering must preserve selection and diagnostic identity");
                const auto other = ViewerScene::Create();
                Require(!scene.FindInstance(other.GetInstance(InstanceKey::Right).id) &&
                            scene.GetInstanceName({}) == "unknown",
                        "lookup must reject foreign and unknown instance IDs");
                Require(!scene.SetSelectedTranslation({5, 0, 0}) &&
                            scene.FindInstance(right)->translation == glm::vec3(5, 0, 0) &&
                            scene.FindInstance(left)->translation == glm::vec3(-2, 0, 0),
                        "editing after reorder must address the selected instance");
                const auto requests = scene.GetProbeRequests();
                Require(requests[0].instance == left && requests[0].sectionIndex == 0 &&
                            requests[1].instance == left && requests[1].sectionIndex == 1 &&
                            requests[2].instance == right && requests[2].sectionIndex == 0 &&
                            requests[3].instance == right && requests[3].sectionIndex == 1,
                        "probe identity must follow the fixed key and section sequence");
            }
        };
    }

    namespace
    {
        void CheckOutput(const WindowOutput& output, const render::ScenePublishReceipt& publication,
                         uint64_t colorRevision)
        {
            const auto& last = output.GetLastSubmission();
            Require(last && last->scene == publication.sceneId &&
                        last->sceneSequence == publication.sequence &&
                        last->scenePoint.GetValue() == publication.point.GetValue() &&
                        last->colorRevision == colorRevision &&
                        last->point.GetValue() > publication.point.GetValue() && last->run.point &&
                        last->run.point->GetValue() == last->point.GetValue(),
                    "Output submission does not name the scene submission it consumed");
        }

        void CheckRejectedOutput(WindowOutput& output, render::SceneSession& session,
                                 render::SceneViewReceipt view, std::string_view operation)
        {
            const auto sequence = view.publication.sequence;
            try
            {
                output.Render(session, std::move(view), true);
            }
            catch (const std::runtime_error& error)
            {
                Require(std::string_view(error.what()).starts_with(operation) &&
                            output.IsPending() &&
                            output.GetSceneSequenceWithoutOutput() == sequence,
                        "failed Output submission did not retain its image and report a missing "
                        "output");
                return;
            }
            throw std::runtime_error("expected output submission to fail");
        }
    }

    void CheckWindowSettlement(const render::SceneShaderArtifacts& shaders)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{256, 8}, true);
        auto& device = fixture.GetDevice();
        auto swapchain = fixture.MakeSwapchain({32, 16});
        WindowOutput output(device, swapchain);
        auto scene = ViewerScene::CreateRasterFixture();
        auto session = Take(render::SceneSession::Create(device, scene.GetScene(), shaders));
        try
        {
            const auto probes = scene.GetProbeRequests();
            render::SceneViewDesc view{.extent = {32, 16}};
            auto frameA = Take(session->SubmitView(view, std::span(probes).first(1), true));
            const auto a = frameA.publication;
            const auto aColor = frameA.color.GetContentRevision();
            output.Render(*session, std::move(frameA), true);
            CheckOutput(output, a, aColor);
            const auto aOutputPoint = output.GetLastSubmission()->point;
            Require(output.GetLastSubmission()->presentation == rhi::PresentStatus::Presented,
                    "A did not present");

            view.worldToView[3].x = 1;
            auto frameB = Take(session->SubmitView(view, {}, true));
            const auto b = frameB.publication;
            fixture.SkipNextAcquire(rhi::AcquireStatus::NotReady);
            output.Render(*session, std::move(frameB), true);
            CheckOutput(output, a, aColor);
            const auto* bGraph = std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                &b.graphDiagnostics);
            Require(a.revision == b.revision && a.sequence < b.sequence && bGraph && *bGraph &&
                        (*bGraph)->run.point &&
                        (*bGraph)->run.point->GetValue() == b.point.GetValue() &&
                        output.GetSceneSequenceWithoutOutput() == b.sequence &&
                        output.GetAcquireStatus() == rhi::AcquireStatus::NotReady,
                    "B must retain its own scene submission while the last output submission still "
                    "names A");
            Require(session->Poll().probes.empty() && fixture.GetMapAttempts() == 0,
                    "A's readback mapped before its completion point");

            // Completing the producer alone must not release the color still read by A's output.
            fixture.Complete(a.point);
            const auto blocked = session->SubmitView(view);
            const auto* retry = std::get_if<render::SceneSessionError>(&blocked);
            Require(retry && retry->kind == render::SceneSessionErrorKind::Retry,
                    "A's color was not protected by the in-flight output point");
            fixture.Complete(aOutputPoint);
            auto frameC = Take(session->SubmitView(view, {}, true));
            const auto c = frameC.publication;
            const auto cColor = frameC.color.GetContentRevision();
            Require(c.revision == b.revision && cColor != aColor,
                    "C must write a new color while keeping the scene revision");
            fixture.RejectNextPresent();
            rhi::test::AllocationCounts counts;
            {
                rhi::test::AllocationCounter counter(fixture, c.point.GetValue() + 1, counts);
                output.Render(*session, std::move(frameC), true);
            }
            std::cout << "Viewer Output Submission allocations before enqueue: "
                      << counts.beforeEnqueue
                      << ", after enqueue before Present: " << counts.afterEnqueue
                      << ", from Present entry: " << counts.afterPresentEntry << '\n';
            CheckOutput(output, c, cColor);
            Require(counts.beforeEnqueue > 0 && counts.afterEnqueue == 0 &&
                        output.GetLastSubmission()->graph &&
                        !output.GetLastSubmission()->graph->synchronization.barriers.empty(),
                    "Viewer must hand off the image and recorded graph without allocating");
            Require(output.IsPending() && !output.GetLastSubmission()->presentation,
                    "Rejected present did not retain C's submitted output submission");
            fixture.InvalidateNextPresent();
            output.Settle();
            CheckOutput(output, c, cColor);
            Require(!output.IsPending() && output.NeedsRebuild() &&
                        output.GetLastSubmission()->presentation == rhi::PresentStatus::OutOfDate,
                    "Out-of-date present erased C or failed to request a rebuild");

            const auto delivered = session->Poll();
            Require(delivered.probes.size() == 1 && fixture.GetMapAttempts() == 1 &&
                        delivered.probes.front().publication.sequence == a.sequence &&
                        delivered.probes.front().publication.revision == a.revision &&
                        delivered.probes.front().publication.point.GetValue() ==
                            a.point.GetValue() &&
                        delivered.probes.front().request.instance == probes.front().instance,
                    "A's delayed readback lost its original identity after B and C");

            fixture.Complete(output.GetLastSubmission()->point);
            Require(Take(swapchain.Rebuild({48, 20})) == rhi::RebuildStatus::Rebuilt,
                    "Could not rebuild after out-of-date present");
            output.OnRebuilt();
            view.extent = {48, 20};
            auto d = Take(session->SubmitView(view, {}, true));
            fixture.RejectNextSubmit();
            CheckRejectedOutput(output, *session, std::move(d), "submit output submission");
            fixture.RejectNextSubmit();
            output.Settle();
            Require(output.IsPending(), "A rejected cancellation lost the original batch");
            output.Settle();
            Require(!output.IsPending(), "Retry did not settle the acquired image");
            CheckOutput(output, c, cColor);
            auto e = Take(session->SubmitView(view, {}, true));
            const auto ePoint = e.publication.point;
            fixture.FailNextBegin();
            CheckRejectedOutput(output, *session, std::move(e), "record output submission");
            output.Settle();
            Require(!output.IsPending(), "A preflight failure did not return the raw acquisition");
            CheckOutput(output, c, cColor);
            fixture.Complete(ePoint);
            auto frameF = Take(session->SubmitView(view, {}, true));
            const auto f = frameF.publication;
            const auto fColor = frameF.color.GetContentRevision();
            output.Render(*session, std::move(frameF), true);
            CheckOutput(output, f, fColor);
            Require(output.GetLastSubmission()->target.extent.width == 48 &&
                        output.GetLastSubmission()->target.extent.height == 20,
                    "The next Output submission did not use the rebuilt extent");
            fixture.Complete(output.GetLastSubmission()->point);
            Require(session->Close().canDestroy && !fixture.HasBackendViolations(),
                    "Fake backend observed unsettled work");
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << std::endl;
            // A failed assertion may leave the scripted GPU or image settlement held.
            std::_Exit(EXIT_FAILURE);
        }
    }
}

int main(int argc, char** argv)
try
{
    origo::viewer::Require(argc == 2, "expected the scene shader directory");
    if (std::string_view(argv[1]) == "--instance-identity")
    {
        origo::viewer::tests::ViewerSceneTestAccess::CheckIdentityAfterReorder();
        return 0;
    }
    const auto shaders = origo::viewer::SceneShaders::Load(argv[1], true);
    origo::viewer::CheckWindowSettlement(shaders.GetArtifacts());
    std::cout << "Viewer scene and output submissions settled independently\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
