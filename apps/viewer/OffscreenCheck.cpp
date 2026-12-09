#include "OffscreenCheck.h"

#include "ViewerError.h"
#include "ViewerScene.h"

#include <origo/rhi/Device.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <thread>

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    namespace
    {
        namespace rg = rendergraph;
        using Clock = std::chrono::steady_clock;
        using Json = nlohmann::json;
        using ErrorKind = render::SceneSessionErrorKind;
        constexpr auto kTimeout = std::chrono::seconds(5);
        constexpr auto kRetryInterval = std::chrono::milliseconds(5);
        constexpr uint64_t kRetryWaitNs = 5'000'000;
        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr rhi::Extent2D kExtent{7, 5};
        constexpr std::array<uint8_t, 4> kBackground{16, 24, 32, 255};
        constexpr std::array<float, 4> kClearColor{kBackground[0] / 255.0f, kBackground[1] / 255.0f,
                                                   kBackground[2] / 255.0f, 1.0f};

        void Emit(const Json& record)
        {
            std::cout << "ORIGO_VIEWER " << record.dump() << std::endl;
        }

        template <typename Id> Json ObjectId(Id id)
        {
            return {{"scene", id.GetSceneId()},
                    {"slot", id.GetSlot()},
                    {"generation", id.GetGeneration()}};
        }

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
                    throw std::runtime_error("publish V1: " + Describe(error));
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
                    std::cerr << "V2 cancellation: " << Describe(*error) << '\n';
                    StopWithPendingWork("timeout settling the output batch");
                }
                if (error && batch.HasPendingList())
                {
                    std::this_thread::sleep_for(kRetryInterval);
                }
            }
        }

        rg::SubmittedGraph SubmitOutput(rg::ExecutionBatch& batch)
        {
            if (const auto& error = batch.GetRecordingError())
            {
                CancelOutput(batch);
                throw std::runtime_error("record V2: " + Describe(*error));
            }
            auto result = batch.Submit();
            if (auto* submitted = std::get_if<rg::SubmittedGraph>(&result))
            {
                return std::move(*submitted);
            }
            CancelOutput(batch);
            const auto* rejection = std::get_if<rg::SubmitNotEnqueued>(&result);
            throw std::runtime_error(
                "submit V2: " +
                Describe(rejection ? rejection->error : std::get<rhi::RhiError>(result)));
        }

        rg::WriteResult<rg::TextureRange> AddBackground(rg::Graph& graph, rg::TextureVersion target)
        {
            const auto pass = graph.AddPass("Clear Viewer background", rg::PassKind::Graphics);
            return graph.UseAttachment(pass, target, {}, {.clearColor = kClearColor});
        }

        void CheckOutput(rhi::Device& device, const render::ScenePublishReceipt& v1)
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
            auto batch =
                Take(rg::RecordOffscreen(plan, device, imports, {}, nullptr, captures, requests));
            auto v2 = SubmitOutput(batch);
            const auto& run = batch.GetRunRecord();
            Require(v2.point.GetValue() == v1.point.GetValue() + 1 && run.point &&
                        run.point->GetValue() == v2.point.GetValue() && run.passes.size() == 1 &&
                        plan.GetPasses()[run.passes.front()].name == "Clear Viewer background" &&
                        run.captures.size() == 1 &&
                        run.captures.front().readbackDestination.access == rhi::Access::HostRead &&
                        v2.captures.size() == 1,
                    "V2 must record the background clear and HostRead capture directly after V1");
            Wait(device.GetGraphicsQueue(), v2.point);
            const auto readback = Take(v2.captures.front().Read());
            constexpr auto pixelCount = kExtent.width * kExtent.height;
            Require(readback.point.GetValue() == v2.point.GetValue() && readback.extent &&
                        readback.extent->width == kExtent.width &&
                        readback.extent->height == kExtent.height &&
                        readback.bytes.size() == pixelCount * kBackground.size(),
                    "unexpected V2 capture identity, extent or row layout");
            for (size_t index = 0; index < readback.bytes.size(); ++index)
            {
                Require(readback.bytes[index] == std::byte{kBackground[index % kBackground.size()]},
                        "V2 background pixel did not match RGBA8(16,24,32,255)");
            }
            Emit({{"event", "output"},
                  {"scene", v1.sceneId},
                  {"v1Sequence", v1.sequence},
                  {"v1Point", v1.point.GetValue()},
                  {"v2Point", v2.point.GetValue()},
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
                throw std::runtime_error("capture V1 graph: " + Describe(*error));
            }
            const auto* diagnostics =
                std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    &receipt.graphDiagnostics);
            Require(
                receipt.sceneId == state.sceneId && receipt.revision == revision &&
                    state.acceptedRevision == revision && state.publishedRevision == revision &&
                    receipt.sequence == sequence && state.sequence == sequence &&
                    receipt.probeStatus == render::SceneProbeStatus::Submitted &&
                    receipt.uploadCounts == counts &&
                    (bytes ? receipt.uploadBytes == *bytes : receipt.uploadBytes > 0),
                "V1 receipt did not match the accepted revision, probe budget or upload counts");
            Require(
                diagnostics && *diagnostics && (*diagnostics)->run.point &&
                    (*diagnostics)->run.point->GetValue() == receipt.point.GetValue() &&
                    std::ranges::any_of(
                        (*diagnostics)->run.barriers, [](const rg::RecordedBarrier& entry)
                        { return entry.barrier.destination.access == rhi::Access::HostRead; }),
                "V1 graph does not record the probe's HostRead dependency at the submitted point");
            Emit({{"event", "publication"},
                  {"step", step},
                  {"scene", receipt.sceneId},
                  {"revision", receipt.revision},
                  {"sequence", receipt.sequence},
                  {"point", receipt.point.GetValue()},
                  {"uploads", receipt.uploadCounts},
                  {"bytes", receipt.uploadBytes}});
        }

        void CheckProbes(const ViewerScene& scene, const render::ScenePublishReceipt& v1,
                         std::span<const render::SceneProbeResult> probes, float rightX)
        {
            Require(probes.size() == 4, "expected four probes for one V1");
            for (size_t index = 0; index < probes.size(); ++index)
            {
                const auto& probe = probes[index];
                const auto& instance = scene.GetInstances()[index / 2];
                const auto section = index % 2;
                const auto& publication = probe.publication;
                Require(
                    publication.sceneId == v1.sceneId && publication.sequence == v1.sequence &&
                        publication.revision == v1.revision &&
                        publication.point.GetValue() == v1.point.GetValue() &&
                        probe.request.instance == instance.id &&
                        probe.request.sectionIndex == section,
                    "probe was not delivered with the expected original V1 and instance identity");
                if (const auto* error = std::get_if<render::SceneSessionError>(&probe.value))
                {
                    throw std::runtime_error("read V1 probe: " + Describe(*error));
                }
                const auto& value = std::get<render::SceneProbeValue>(probe.value);
                const glm::vec4 color =
                    section == 0 ? glm::vec4(1, 0, 0, 1) : glm::vec4(0, 1, 0, 1);
                const glm::vec4 transformed(instance.key == InstanceKey::Left ? -1.0f : rightX, 2,
                                            3, 1);
                Require(value.geometry == scene.GetGeometry() &&
                            value.material == scene.GetMaterials()[section] &&
                            value.IsRasterEnabled() && value.baseColor == color &&
                            value.transformedPoint == transformed,
                        "GPU probe returned unexpected geometry, material, raster flag, color or "
                        "transformed point");
                Emit({{"event", "probe"},
                      {"sequence", v1.sequence},
                      {"revision", v1.revision},
                      {"point", v1.point.GetValue()},
                      {"key", instance.name},
                      {"instance", ObjectId(instance.id)},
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
            const auto& instances = scene.GetInstances();
            const std::array requests{render::SceneProbeRequest{instances[0].id, 0},
                                      render::SceneProbeRequest{instances[0].id, 1},
                                      render::SceneProbeRequest{instances[1].id, 0},
                                      render::SceneProbeRequest{instances[1].id, 1}};
            std::vector<render::SceneProbeResult> probes;
            const auto initialRevision = session.GetState().acceptedRevision;
            const auto first = Publish(session, requests, probes);
            CheckPublication(session, first, "initial", initialRevision, 1, {2, 1, 2, 4}, {});
            CheckOutput(device, first);

            scene.Select(InstanceKey::Right);
            const auto selected = scene.GetSelected().id;
            Require(selected == instances[1].id,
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
