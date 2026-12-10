#include "OffscreenCheck.h"

#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#include "ViewerScene.h"

#include <origo/rhi/Device.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <thread>

namespace origo::viewer
{
    namespace
    {
        namespace rg = rendergraph;
        using Clock = std::chrono::steady_clock;
        using ErrorKind = render::SceneSessionErrorKind;
        constexpr auto kTimeout = std::chrono::seconds(5);
        constexpr auto kRetryInterval = std::chrono::milliseconds(5);
        constexpr uint64_t kRetryWaitNs = 5'000'000;
        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr rhi::Extent2D kExtent{7, 5};
        constexpr std::array<uint8_t, 4> kBackground{16, 24, 32, 255};
        constexpr std::array<float, 4> kClearColor{kBackground[0] / 255.0f, kBackground[1] / 255.0f,
                                                   kBackground[2] / 255.0f, 1.0f};

        std::array<float, 4> Components(const glm::vec4& value)
        {
            return {value.x, value.y, value.z, value.w};
        }

        void Wait(rhi::Queue& queue, rhi::SyncPoint point)
        {
            if (Take(queue.Wait(point, kWaitNs)) != rhi::CompletionStatus::Completed)
            {
                throw std::runtime_error(
                    std::format("timeout at graphics point {}", point.GetValue()));
            }
        }

        [[noreturn]] void StopWithPendingWork(const char* description)
        {
            // Stack owners still hold unsettled GPU credentials; do not unwind them.
            std::cerr << "Origo Viewer: " << description << std::endl;
            std::_Exit(EXIT_FAILURE);
        }

        render::SceneCloseResult FinishSession(render::SceneSession& session, rhi::Queue& queue)
        try
        {
            const auto deadline = Clock::now() + kTimeout;
            auto closed = session.Close();
            while (!closed.canDestroy)
            {
                if (Clock::now() >= deadline)
                {
                    if (closed.settlement.pendingPoint)
                    {
                        std::cerr << "Pending scene graphics point: "
                                  << closed.settlement.pendingPoint->GetValue() << '\n';
                    }
                    if (closed.settlement.diagnostic)
                    {
                        std::cerr << "Scene cleanup: " << Describe(*closed.settlement.diagnostic)
                                  << '\n';
                    }
                    StopWithPendingWork("timeout settling the scene session");
                }
                if (closed.settlement.pendingPoint)
                {
                    const auto waited = queue.Wait(*closed.settlement.pendingPoint, kRetryWaitNs);
                    if (const auto* error = std::get_if<rhi::RhiError>(&waited))
                    {
                        std::cerr << "Scene cleanup: " << Describe(*error) << '\n';
                        std::this_thread::sleep_for(kRetryInterval);
                    }
                }
                else if (closed.settlement.cancellationPending || !closed.settlement.probesPending)
                {
                    std::this_thread::sleep_for(kRetryInterval);
                }
                static_cast<void>(session.Poll());
                closed = session.Close();
            }
            return closed;
        }
        catch (const std::exception& error)
        {
            StopWithPendingWork(error.what());
        }
        catch (...)
        {
            StopWithPendingWork("unexpected failure settling the scene session");
        }

        void Collect(render::SceneSession& session, std::vector<render::SceneProbeResult>& probes)
        {
            auto result = session.Poll();
            if (result.settlement.diagnostic &&
                result.settlement.diagnostic->kind == ErrorKind::Terminal)
            {
                throw std::runtime_error(Describe(*result.settlement.diagnostic));
            }
            std::ranges::move(result.probes, std::back_inserter(probes));
        }

        render::ScenePublishReceipt Publish(render::SceneSession& session,
                                            std::span<const render::SceneProbeRequest> requests,
                                            std::vector<render::SceneProbeResult>& probes)
        {
            const auto deadline = Clock::now() + kTimeout;
            for (;;)
            {
                auto result = session.Publish(requests, true);
                if (auto* receipt = std::get_if<render::ScenePublishReceipt>(&result))
                {
                    return std::move(*receipt);
                }
                const auto& error = std::get<render::SceneSessionError>(result);
                if (error.kind == ErrorKind::Terminal || error.kind == ErrorKind::InvalidWork ||
                    Clock::now() >= deadline)
                {
                    throw std::runtime_error("publish scene submission: " + Describe(error));
                }
                if (error.kind == ErrorKind::CancellationPending)
                {
                    Collect(session, probes);
                }
                std::this_thread::sleep_for(kRetryInterval);
            }
        }

        void CancelOutput(rg::ExecutionBatch& batch)
        {
            const auto deadline = Clock::now() + kTimeout;
            while (batch.HasPendingList())
            {
                const auto error = batch.Cancel();
                if (error && Clock::now() >= deadline && batch.HasPendingList())
                {
                    std::cerr << "output submission cancellation: " << Describe(*error) << '\n';
                    StopWithPendingWork("timeout settling the output batch");
                }
                if (error && batch.HasPendingList())
                {
                    std::this_thread::sleep_for(kRetryInterval);
                }
            }
        }

        rhi::SyncPoint SubmitOutput(rg::ExecutionBatch& batch,
                                    std::vector<rg::RecordedReadback>& readbacks,
                                    std::vector<rg::CaptureReadback>& captures)
        {
            if (const auto& error = batch.GetRecordingError())
            {
                CancelOutput(batch);
                throw std::runtime_error("record output submission: " + Describe(*error));
            }
            auto result = batch.Submit(readbacks, captures);
            if (const auto* submitted = std::get_if<rhi::SyncPoint>(&result))
            {
                return *submitted;
            }
            CancelOutput(batch);
            const auto* rejection = std::get_if<rg::SubmitNotEnqueued>(&result);
            throw std::runtime_error(
                "submit output submission: " +
                Describe(rejection ? rejection->error : std::get<rhi::RhiError>(result)));
        }

        rg::WriteResult<rg::TextureRange> AddBackground(rg::Graph& graph, rg::TextureVersion target)
        {
            const auto pass = graph.AddPass("Clear Viewer background", rg::PassKind::Graphics);
            return graph.UseAttachment(pass, target, {}, {.clearColor = kClearColor});
        }

        void CheckOutput(rhi::Device& device, const render::ScenePublishReceipt& sceneSubmission)
        {
            const rhi::TextureDesc desc{
                kExtent.width, kExtent.height, rhi::TextureFormat::Rgba8Unorm,
                rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySource,
                "Viewer output"};
            const auto target = Take(device.CreateTexture(desc));
            rg::ImportedResource state(target.GetHandle());
            rg::Graph graph;
            const auto version =
                graph.ImportTexture(desc.debugName, target.GetHandle(), desc, state.GetSnapshot());
            const std::array imports{rg::ImportBinding{version.GetResourceIndex(), state}};
            const auto output = AddBackground(graph, version);
            const std::array requests{
                rg::CaptureRequest{output.token, rg::PassBoundary::After, rg::TextureRange{}}};
            const auto footprint = Take(device.GetCopyFootprint(desc));
            rg::CapturePool captures(device, {1, footprint.sizeBytes});
            const auto plan = Take(graph.Compile());
            std::vector<rg::RecordedReadback> readbacks;
            std::vector<rg::CaptureReadback> captured;
            auto batch =
                Take(rg::RecordOffscreen(plan, device, imports, {}, nullptr, captures, requests));
            const auto point = SubmitOutput(batch, readbacks, captured);
            const auto& run = batch.GetRunRecord();
            Require(point.GetValue() == sceneSubmission.point.GetValue() + 1 && run.point &&
                        run.point->GetValue() == point.GetValue() && run.passes.size() == 1 &&
                        plan.GetPasses()[run.passes.front()].name == "Clear Viewer background" &&
                        run.captures.size() == 1 &&
                        run.captures.front().readbackDestination.access == rhi::Access::HostRead &&
                        captured.size() == 1,
                    "Output submission must record the background clear and HostRead capture "
                    "directly after scene submission");
            Wait(device.GetGraphicsQueue(), point);
            const auto readback = Take(captured.front().Read());
            constexpr auto pixelCount = kExtent.width * kExtent.height;
            Require(readback.point.GetValue() == point.GetValue() && readback.extent &&
                        readback.extent->width == kExtent.width &&
                        readback.extent->height == kExtent.height &&
                        readback.bytes.size() == pixelCount * kBackground.size(),
                    "unexpected output submission capture identity, extent or row layout");
            for (size_t index = 0; index < readback.bytes.size(); ++index)
            {
                Require(readback.bytes[index] == std::byte{kBackground[index % kBackground.size()]},
                        "Output submission background pixel did not match RGBA8(16,24,32,255)");
            }
            Emit({{"event", "output"},
                  {"scene", sceneSubmission.sceneId},
                  {"sceneSubmissionSequence", sceneSubmission.sequence},
                  {"sceneSubmissionPoint", sceneSubmission.point.GetValue()},
                  {"outputSubmissionPoint", point.GetValue()},
                  {"extent", {kExtent.width, kExtent.height}},
                  {"pixelsMatched", pixelCount},
                  {"rgba", kBackground},
                  {"pass", "Clear Viewer background"},
                  {"capture", "HostRead"}});
        }

        void CheckPublication(const render::SceneSession& session,
                              const render::ScenePublishReceipt& receipt, std::string_view step,
                              uint64_t revision, uint64_t sequence,
                              const std::array<uint64_t, 4>& counts, std::optional<uint64_t> bytes)
        {
            const auto state = session.GetState();
            if (const auto* error = std::get_if<render::SceneError>(&receipt.graphDiagnostics))
            {
                throw std::runtime_error("capture scene submission graph: " + Describe(*error));
            }
            const auto* diagnostics =
                std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    &receipt.graphDiagnostics);
            Require(receipt.sceneId == state.sceneId && receipt.revision == revision &&
                        state.acceptedRevision == revision && state.publishedRevision == revision &&
                        receipt.sequence == sequence && state.sequence == sequence &&
                        receipt.probeStatus == render::SceneProbeStatus::Submitted &&
                        receipt.uploadCounts == counts &&
                        (bytes ? receipt.uploadBytes == *bytes : receipt.uploadBytes > 0),
                    "scene submission receipt did not match the accepted revision, probe budget or "
                    "upload counts");
            Require(diagnostics && *diagnostics && (*diagnostics)->run.point &&
                        (*diagnostics)->run.point->GetValue() == receipt.point.GetValue() &&
                        std::ranges::any_of(
                            (*diagnostics)->run.barriers, [](const rg::RecordedBarrier& entry)
                            { return entry.barrier.destination.access == rhi::Access::HostRead; }),
                    "scene submission graph does not record the probe's HostRead dependency at the "
                    "submitted point");
            Emit({{"event", "publication"},
                  {"step", step},
                  {"scene", receipt.sceneId},
                  {"revision", receipt.revision},
                  {"sequence", receipt.sequence},
                  {"point", receipt.point.GetValue()},
                  {"uploads", receipt.uploadCounts},
                  {"bytes", receipt.uploadBytes}});
        }

        void CheckProbes(const ViewerScene& scene,
                         const render::ScenePublishReceipt& sceneSubmission,
                         std::span<const render::SceneProbeResult> probes, float rightX)
        {
            const auto requests = scene.GetProbeRequests();
            Require(probes.size() == requests.size(),
                    "expected four probes for one scene submission");
            for (size_t index = 0; index < probes.size(); ++index)
            {
                const auto& probe = probes[index];
                const auto* instance = scene.FindInstance(probe.request.instance);
                const auto section = probe.request.sectionIndex;
                const auto& publication = probe.publication;
                Require(instance && publication.sceneId == sceneSubmission.sceneId &&
                            publication.sequence == sceneSubmission.sequence &&
                            publication.revision == sceneSubmission.revision &&
                            publication.point.GetValue() == sceneSubmission.point.GetValue() &&
                            probe.request.instance == requests[index].instance &&
                            section == requests[index].sectionIndex,
                        "probe was not delivered with the expected original scene submission and "
                        "instance identity");
                if (const auto* error = std::get_if<render::SceneSessionError>(&probe.value))
                {
                    throw std::runtime_error("read scene submission probe: " + Describe(*error));
                }
                const auto& value = std::get<render::SceneProbeValue>(probe.value);
                const glm::vec4 color =
                    section == 0 ? glm::vec4(1, 0, 0, 1) : glm::vec4(0, 1, 0, 1);
                const glm::vec4 transformed(instance->key == InstanceKey::Left ? -1.0f : rightX, 2,
                                            3, 1);
                Require(value.geometry == scene.GetGeometry() &&
                            value.material == scene.GetMaterials()[section] &&
                            value.IsRasterEnabled() && value.baseColor == color &&
                            value.transformedPoint == transformed,
                        "GPU probe returned unexpected geometry, material, raster flag, color or "
                        "transformed point");
                Emit({{"event", "probe"},
                      {"sequence", sceneSubmission.sequence},
                      {"revision", sceneSubmission.revision},
                      {"point", sceneSubmission.point.GetValue()},
                      {"key", instance->name},
                      {"instance", ObjectId(instance->id)},
                      {"section", section},
                      {"geometry", ObjectId(value.geometry)},
                      {"material", ObjectId(value.material)},
                      {"rasterEnabled", value.IsRasterEnabled()},
                      {"rgba", Components(value.baseColor)},
                      {"transformedPoint", Components(value.transformedPoint)}});
            }
        }

        void CheckSequence(ViewerScene& scene, render::SceneSession& session, rhi::Device& device)
        {
            auto& queue = device.GetGraphicsQueue();
            const auto requests = scene.GetProbeRequests();
            std::vector<render::SceneProbeResult> probes;
            const auto initialRevision = session.GetState().acceptedRevision;
            const auto first = Publish(session, requests, probes);
            CheckPublication(session, first, "initial", initialRevision, 1, {2, 1, 2, 4}, {});
            CheckOutput(device, first);

            scene.Select(InstanceKey::Right);
            const auto selected = scene.GetSelected().id;
            Require(selected == scene.GetInstance(InstanceKey::Right).id,
                    "the Right action did not select the right instance");
            if (const auto error = scene.SetSelectedTranslation({5, 0, 0}))
            {
                throw std::runtime_error(Describe(*error));
            }
            Emit({{"event", "edit"},
                  {"key", "right"},
                  {"instance", ObjectId(selected)},
                  {"translation", {5, 0, 0}}});
            const auto moved = Publish(session, requests, probes);
            CheckPublication(session, moved, "move-right", first.revision + 1, 2, {1, 0, 0, 0},
                             112);
            Wait(queue, moved.point);
            Collect(session, probes);
            Require(probes.size() == 8,
                    "expected the original and moved probe groups after the edit");
            CheckProbes(scene, first, std::span(probes).first(4), 3);
            CheckProbes(scene, moved, std::span(probes).subspan(4), 6);
            probes.clear();

            const auto unchanged = Publish(session, requests, probes);
            CheckPublication(session, unchanged, "read-again", moved.revision, 3, {0, 0, 0, 0}, 0);
            CheckOutput(device, unchanged);
            Collect(session, probes);
            CheckProbes(scene, unchanged, probes, 6);
        }
    }

    void RunOffscreenCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders)
    {
        auto scene = ViewerScene::Create();
        auto session = Take(render::SceneSession::Create(device, scene.GetScene(), shaders));
        std::exception_ptr failure;
        try
        {
            CheckSequence(scene, *session, device);
        }
        catch (...)
        {
            failure = std::current_exception();
        }
        const auto closed = FinishSession(*session, device.GetGraphicsQueue());
        session.reset();
        if (closed.status == render::SceneCloseStatus::Faulted)
        {
            const auto reason = closed.settlement.diagnostic
                                    ? Describe(*closed.settlement.diagnostic)
                                    : "scene session faulted during close";
            if (!failure)
            {
                throw std::runtime_error(reason);
            }
            std::cerr << "Scene cleanup: " << reason << '\n';
        }
        if (failure)
        {
            std::rethrow_exception(failure);
        }
    }
}
