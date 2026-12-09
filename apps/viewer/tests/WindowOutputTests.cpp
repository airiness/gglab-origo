#include "../SceneShaders.h"
#include "../ViewerError.h"
#include "../ViewerScene.h"
#include "../WindowOutput.h"

#include <origo/rhi/test/TestDevice.h>

#include <cstdlib>
#include <iostream>

namespace origo::viewer
{
    namespace
    {
        void CheckOutput(const WindowOutput& output, const render::ScenePublishReceipt& publication)
        {
            const auto& last = output.GetLastSubmission();
            Require(last && last->scene == publication.sceneId &&
                        last->sceneSequence == publication.sequence &&
                        last->scenePoint.GetValue() == publication.point.GetValue() &&
                        last->point.GetValue() > publication.point.GetValue() && last->run.point &&
                        last->run.point->GetValue() == last->point.GetValue(),
                    "Output submission does not name the scene submission it consumed");
        }

        void CheckRejectedOutput(WindowOutput& output,
                                 const render::ScenePublishReceipt& publication,
                                 std::string_view operation)
        {
            try
            {
                output.Render(publication, true);
            }
            catch (const std::runtime_error& error)
            {
                Require(std::string_view(error.what()).starts_with(operation) &&
                            output.IsPending() &&
                            output.GetSceneSequenceWithoutOutput() == publication.sequence,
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
        auto scene = ViewerScene::Create();
        auto session = Take(render::SceneSession::Create(device, scene.GetScene(), shaders));
        try
        {
            const auto probes = scene.GetProbeRequests();
            const auto a = Take(session->Publish(std::span(probes).first(1), true));
            output.Render(a, true);
            CheckOutput(output, a);
            Require(output.GetLastSubmission()->presentation == rhi::PresentStatus::Presented,
                    "A did not present");

            const auto b = Take(session->Publish({}, true));
            fixture.SkipNextAcquire(rhi::AcquireStatus::NotReady);
            output.Render(b, true);
            CheckOutput(output, a);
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

            // Free A's frame slot for C, but leave its probe uncollected across the output changes.
            fixture.Complete(a.point);
            const auto c = Take(session->Publish({}, true));
            fixture.RejectNextPresent();
            output.Render(c, true);
            CheckOutput(output, c);
            Require(output.IsPending() && !output.GetLastSubmission()->presentation,
                    "Rejected present did not retain C's submitted output submission");
            fixture.InvalidateNextPresent();
            output.Settle();
            CheckOutput(output, c);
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
            const auto d = Take(session->Publish({}, true));
            fixture.RejectNextSubmit();
            CheckRejectedOutput(output, d, "submit output submission");
            fixture.RejectNextSubmit();
            output.Settle();
            Require(output.IsPending(), "A rejected cancellation lost the original batch");
            output.Settle();
            Require(!output.IsPending(), "Retry did not settle the acquired image");
            CheckOutput(output, c);
            const auto e = Take(session->Publish({}, true));
            fixture.FailNextBegin();
            CheckRejectedOutput(output, e, "record output submission");
            output.Settle();
            Require(!output.IsPending(), "A preflight failure did not return the raw acquisition");
            CheckOutput(output, c);
            fixture.Complete(e.point);
            const auto f = Take(session->Publish({}, true));
            output.Render(f, true);
            CheckOutput(output, f);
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
    const auto shaders = origo::viewer::SceneShaders::Load(argv[1]);
    origo::viewer::CheckWindowSettlement(shaders.GetArtifacts());
    std::cout << "Viewer scene and output submissions settled independently\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
