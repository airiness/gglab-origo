#include "OffscreenCheck.h"

#include "OffscreenProfile.h"
#include "OffscreenReceipts.h"
#include "OffscreenSubmission.h"
#if ORIGO_VIEWER_PROFILING
#include "BenchmarkCoverage.h"
#include "ProfileExport.h"
#include "ViewerProfile.h"
#endif
#include <origo/viewer/OrbitCamera.h>
#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#include <origo/viewer/ViewerScene.h>

#include <origo/core/Fnv1a.h>
#include <origo/core/Require.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/RhiError.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <limits>
#include <thread>

namespace origo::viewer
{
    namespace
    {
        namespace rg = rendergraph;
        using Clock = std::chrono::steady_clock;
        struct BenchmarkRun
        {
            // Reserve the same delivery storage before warmup in every recording mode.
            render::ScenePollResult observations;
            OffscreenReceipts* receipts = nullptr;
#if ORIGO_VIEWER_PROFILING
            std::unique_ptr<ViewerProfile> profile;
            std::unique_ptr<profiling::MeasurementWindow> window;
            std::optional<BenchmarkCoverage> coverage;

            static uint64_t Now()
            {
                return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                 Clock::now().time_since_epoch())
                                                 .count());
            }
#endif
        };
        using ErrorKind = render::SceneSessionErrorKind;
        constexpr auto kTimeout = kOffscreenTimeout;
        constexpr auto kRetryInterval = kOffscreenRetry;
        constexpr uint64_t kRetryWaitNs = 5'000'000;
        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr rhi::Extent2D kExtent{7, 5};
        constexpr std::array<uint8_t, 4> kBackground{16, 24, 32, 255};
        constexpr std::array<float, 4> kClearColor{kBackground[0] / 255.0f, kBackground[1] / 255.0f,
                                                   kBackground[2] / 255.0f, 1.0f};

        void Wait(rhi::Queue& queue, rhi::SyncPoint point)
        {
            if (Take(queue.Wait(point, kWaitNs)) != rhi::CompletionStatus::Completed)
            {
                throw std::runtime_error(
                    std::format("timeout at graphics point {}", point.GetValue()));
            }
        }

        render::SceneSettlement Collect(render::SceneSession& session,
                                        std::vector<render::SceneProbeResult>& probes,
                                        WorkHistory* work = nullptr, BenchmarkRun* run = nullptr)
        {
            const auto receive = [&](auto&& probe) { probes.push_back(std::move(probe)); };
            auto settlement = [&]
            {
                if (!run)
                {
                    return DispatchObservations(session.Poll(), work, receive);
                }
                const auto observe = [run]([[maybe_unused]] const render::ScenePollResult& batch)
                {
#if ORIGO_VIEWER_PROFILING
                    if (run->profile)
                    {
                        run->profile->Collect(batch);
                    }
#endif
                };
                return PollObservations(session, run->observations, work, receive, observe);
            }();
            if (settlement.diagnostic && settlement.diagnostic->kind == ErrorKind::Terminal)
            {
                throw std::runtime_error(FormatError(*settlement.diagnostic));
            }
            return settlement;
        }

        render::SceneCloseResult FinishSession(render::SceneSession& session, rhi::Queue& queue,
                                               std::exception_ptr& failure, WorkHistory* work,
                                               BenchmarkRun* run = nullptr)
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
                        std::cerr << "Scene cleanup: " << FormatError(*closed.settlement.diagnostic)
                                  << '\n';
                    }
                    StopWithPendingWork("timeout settling the scene session");
                }
                if (closed.settlement.pendingPoint)
                {
                    const auto waited = queue.Wait(*closed.settlement.pendingPoint, kRetryWaitNs);
                    if (const auto* error = std::get_if<rhi::RhiError>(&waited))
                    {
                        std::cerr << "Scene cleanup: " << rhi::FormatError(*error) << '\n';
                        std::this_thread::sleep_for(kRetryInterval);
                    }
                }
                else if (closed.settlement.cancellationPending ||
                         (!closed.settlement.probesPending &&
                          !closed.settlement.geometryWorkPending))
                {
                    std::this_thread::sleep_for(kRetryInterval);
                }
                try
                {
                    std::vector<render::SceneProbeResult> late;
                    Collect(session, late, work, run);
                    core::Require(late.empty(),
                                  "A required scene probe was only collected during close");
                }
                catch (...)
                {
                    if (!failure)
                    {
                        failure = std::current_exception();
                    }
                }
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
                    CheckObservations(*receipt);
                    return std::move(*receipt);
                }
                const auto& error = std::get<render::SceneSessionError>(result);
                if (error.kind == ErrorKind::Terminal || error.kind == ErrorKind::InvalidWork ||
                    Clock::now() >= deadline)
                {
                    throw std::runtime_error("publish scene submission: " + FormatError(error));
                }
                if (error.kind == ErrorKind::CancellationPending)
                {
                    Collect(session, probes);
                }
                std::this_thread::sleep_for(kRetryInterval);
            }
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
            core::Require(
                point.GetValue() == sceneSubmission.point.GetValue() + 1 && run.point &&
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
            core::Require(readback.point.GetValue() == point.GetValue() && readback.extent &&
                              readback.extent->width == kExtent.width &&
                              readback.extent->height == kExtent.height &&
                              readback.bytes.size() == pixelCount * kBackground.size(),
                          "unexpected output submission capture identity, extent or row layout");
            for (size_t index = 0; index < readback.bytes.size(); ++index)
            {
                core::Require(
                    readback.bytes[index] == std::byte{kBackground[index % kBackground.size()]},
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
                throw std::runtime_error("capture scene submission graph: " + FormatError(*error));
            }
            const auto* diagnostics =
                std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    &receipt.graphDiagnostics);
            core::Require(
                receipt.sceneId == state.sceneId && receipt.revision == revision &&
                    state.acceptedRevision == revision && state.publishedRevision == revision &&
                    receipt.sequence == sequence && state.sequence == sequence &&
                    receipt.probeStatus == render::SceneProbeStatus::Submitted &&
                    receipt.uploadCounts == counts &&
                    (bytes ? receipt.uploadBytes == *bytes : receipt.uploadBytes > 0),
                "scene submission receipt did not match the accepted revision, probe budget or "
                "upload counts");
            core::Require(
                diagnostics && *diagnostics && (*diagnostics)->run.point &&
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
            core::Require(probes.size() == requests.size(),
                          "expected four probes for one scene submission");
            for (size_t index = 0; index < probes.size(); ++index)
            {
                const auto& probe = probes[index];
                const auto* instance = scene.FindInstance(probe.request.instance);
                const auto section = probe.request.sectionIndex;
                const auto& publication = probe.publication;
                core::Require(
                    instance && publication.sceneId == sceneSubmission.sceneId &&
                        publication.sequence == sceneSubmission.sequence &&
                        publication.revision == sceneSubmission.revision &&
                        publication.point.GetValue() == sceneSubmission.point.GetValue() &&
                        probe.request.instance == requests[index].instance &&
                        section == requests[index].sectionIndex,
                    "probe was not delivered with the expected original scene submission and "
                    "instance identity");
                if (const auto* error = std::get_if<render::SceneSessionError>(&probe.value))
                {
                    throw std::runtime_error("read scene submission probe: " + FormatError(*error));
                }
                const auto& value = std::get<render::SceneProbeValue>(probe.value);
                const glm::vec4 color =
                    section == 0 ? glm::vec4(1, 0, 0, 1) : glm::vec4(0, 1, 0, 1);
                const glm::vec4 transformed(
                    instance->id == scene.GetFixture().left ? -1.0f : rightX, 2, 3, 1);
                core::Require(
                    value.geometry == instance->geometry &&
                        value.material == scene.GetMaterials()[section].id &&
                        value.IsRasterEnabled() && value.baseColor == color &&
                        value.transformedPoint == transformed,
                    "GPU probe returned unexpected geometry, material, raster flag, color or "
                    "transformed point");
                nlohmann::json record{{"event", "probe"},
                                      {"sequence", sceneSubmission.sequence},
                                      {"revision", sceneSubmission.revision},
                                      {"point", sceneSubmission.point.GetValue()},
                                      {"key", instance->name},
                                      {"instance", ObjectId(instance->id)},
                                      {"section", section}};
                record.update(DescribeProbeValue(value));
                Emit(record);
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

            const auto right = scene.GetFixture().right;
            core::Require(scene.Select(right),
                          "the Right action did not select the right instance");
            const auto selected = scene.GetSelected().id;
            core::Require(selected == right, "the selected identity does not match Right");
            if (const auto error = scene.SetSelectedTranslation({5, 0, 0}))
            {
                throw std::runtime_error(FormatError(*error));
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
            core::Require(probes.size() == 8,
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

        using Pixel = std::array<uint8_t, 4>;
        constexpr Pixel kRed{255, 0, 0, 255};
        constexpr Pixel kGreen{0, 255, 0, 255};
        constexpr Pixel kBlue{0, 0, 255, 255};
        constexpr Pixel kCyan{0, 255, 255, 255};
        constexpr Pixel kMagenta{255, 0, 255, 255};

        struct PixelSample
        {
            uint32_t x;
            uint32_t y;
            Pixel expected;
        };

        render::SceneViewReceipt SubmitView(render::SceneSession& session, rhi::Queue& queue,
                                            const render::SceneViewDesc& view,
                                            std::span<const render::SceneProbeRequest> probes = {},
                                            std::optional<render::GeometryWorkRequest> work = {},
                                            WorkHistory* history = nullptr)
        {
            return SubmitOffscreenView(
                session, queue,
                {.view = view,
                 .probes = probes,
                 .includeGraphDiagnostics = true,
                 .geometryWork = work,
                 .bindingInputs = probes.empty() ? std::nullopt : std::optional{probes.back()}},
                history, nullptr, 0);
        }
    }

    render::SceneViewReceipt SubmitOffscreenView(render::SceneSession& session, rhi::Queue& queue,
                                                 const render::SceneViewRequest& request,
                                                 WorkHistory* history, OffscreenReceipts* receipts,
                                                 uint64_t step)
    {
        const auto deadline = Clock::now() + kTimeout;
        for (;;)
        {
            std::optional<render::SceneExecution> execution;
            OffscreenAttempt* attempt = nullptr;
            if (receipts)
            {
                const auto operation = receipts->ids.Next();
                attempt =
                    &receipts->attempts.emplace_back(OffscreenAttempt{step, operation, false});
                execution.emplace(render::SceneExecution{{receipts->ids, operation}});
            }
            auto result = session.SubmitView(request, execution ? &*execution : nullptr);
            if (attempt)
            {
                attempt->primary = execution->graph.result;
            }
            if (auto* receipt = std::get_if<render::SceneViewReceipt>(&result))
            {
                if (attempt)
                {
                    attempt->Published(*receipt);
                }
                // With a history, Track owns this check and must first register the group.
                if (!history)
                {
                    CheckObservations(receipt->publication);
                }
                return std::move(*receipt);
            }
            const auto error = std::get<render::SceneSessionError>(std::move(result));
            if (attempt)
            {
                attempt->Rejected(error);
            }
            if ((error.kind != ErrorKind::Retry && error.kind != ErrorKind::CancellationPending) ||
                Clock::now() >= deadline)
            {
                throw std::runtime_error("submit offscreen view: " + FormatError(error));
            }
            std::vector<render::SceneProbeResult> late;
            for (;;)
            {
                const auto settlement = Collect(session, late, history);
                core::Require(late.empty(), "Unexpected probe from an earlier offscreen view");
                if (settlement.pendingPoint)
                {
                    Wait(queue, *settlement.pendingPoint);
                }
                if (!settlement.cancellationPending)
                {
                    break;
                }
                core::Require(Clock::now() < deadline, "timeout settling the cancelled scene view");
                std::this_thread::sleep_for(kRetryInterval);
            }
            if (attempt)
            {
                attempt->settled = true;
            }
        }
    }

    namespace
    {
        // Preserve the graph outcome even if readback or validation fails after submission.
        struct OutputReceipt
        {
            OffscreenAttempt* attempt;
            rg::ExecutionObservation* observation;

            ~OutputReceipt()
            {
                if (attempt && observation)
                {
                    attempt->output = observation->result;
                }
            }
        };

        struct CompositeCapture
        {
            rg::CaptureData pixels;
            nlohmann::json graph;
        };

        CompositeCapture CaptureComposite(rhi::Device& device, render::SceneSession& session,
                                          render::SceneViewReceipt& frame, rhi::Extent2D extent,
                                          render::SceneOutputEncoding encoding, bool describeGraph,
                                          OffscreenProfile* profile = nullptr,
                                          rg::ExecutionObservation* receipt = nullptr)
        {
            const auto revision = frame.color.GetContentRevision();
            const rhi::TextureDesc desc{extent.width, extent.height, rhi::TextureFormat::Rgba8Unorm,
                                        rhi::TextureUsage::ColorAttachment |
                                            rhi::TextureUsage::CopySource,
                                        "Offscreen output"};
            const auto target = Take(device.CreateTexture(desc));
            rg::ImportedResource state(target.GetHandle());
            rg::Graph graph;
            const auto texture =
                graph.ImportTexture(desc.debugName, target.GetHandle(), desc, state.GetSnapshot());
            std::vector imports{rg::ImportBinding{texture.GetResourceIndex(), state}};
            std::vector<rg::PassCallback> callbacks;
            const auto [output, source] = Take(session.AddCompositePass(
                graph, imports, callbacks, frame.color, {texture, extent, desc.format, encoding}));
            const auto producer = source.state.get().GetLastUse();
            core::Require(producer && producer->GetValue() == frame.publication.point.GetValue(),
                          "Output color must have been produced by the scene submission");
            const std::array capture{
                rg::CaptureRequest{output.token, rg::PassBoundary::After, rg::TextureRange{}}};
            const auto footprint = Take(device.GetCopyFootprint(desc));
            rg::CapturePool pool(device, {1, footprint.sizeBytes});
            const auto plan = Take(graph.Compile({.attachmentLoadStore = true}));
            const auto& ranges = plan.GetResources()[source.resource].initial.ranges;
            core::Require(
                ranges.size() == 1 && ranges.front().contentRevision == revision,
                "Output graph must import the exact scene color version from the receipt");
            std::vector<rg::RecordedReadback> readbacks;
            std::vector<rg::CaptureReadback> captured;
            auto* observation = profile ? profile->Output() : receipt;
            auto batch = Take(rg::RecordOffscreen(plan, device, imports, callbacks, nullptr, pool,
                                                  capture, observation));
            const auto point = SubmitOutput(batch, readbacks, captured, observation);
            const auto& run = batch.GetRunRecord();
            core::Require(
                point.GetValue() > frame.publication.point.GetValue() && run.passes.size() == 1 &&
                    plan.GetPasses()[run.passes.front()].name == "Composite scene color" &&
                    captured.size() == 1 && run.captures.size() == 1 &&
                    run.captures.front().readbackDestination.access == rhi::Access::HostRead,
                "Output submission did not composite and capture the published scene color");
            {
                ORIGO_PROFILE_SCOPE(profile ? profile->cpu : profiling::Context{},
                                    profile->waitScope);
                Wait(device.GetGraphicsQueue(), point);
            }
            auto pixels = Take(captured.front().Read());
            core::Require(pixels.point.GetValue() == point.GetValue() && pixels.extent == extent &&
                              pixels.bytes.size() == size_t{extent.width} * extent.height * 4,
                          "Wrong output capture identity or size");
            return {std::move(pixels),
                    describeGraph
                        ? DescribeGraph(rg::SnapshotGraph(plan, batch.GetSynchronization()), run)
                        : nlohmann::json{}};
        }

        render::ScenePublishReceipt
        CheckWorldFrame(rhi::Device& device, render::SceneSession& session,
                        const render::SceneViewDesc& view, const char* step,
                        std::initializer_list<PixelSample> samples, uint64_t geometryUploads,
                        uint64_t draws, std::span<const render::SceneProbeRequest> probes = {})
        {
            auto frame = SubmitView(session, device.GetGraphicsQueue(), view, probes);
            const auto& publication = frame.publication;
            const auto revision = frame.color.GetContentRevision();
            const auto* diagnostics =
                std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    &publication.graphDiagnostics);
            core::Require(
                diagnostics && *diagnostics && frame.raster.geometryUploads == geometryUploads &&
                    frame.raster.geometryDirectoryBytes == 32 * geometryUploads &&
                    (geometryUploads ||
                     (!frame.raster.geometryUploadBytes && !frame.raster.geometrySectionBytes &&
                      !frame.raster.geometryPaddingBytes && !frame.raster.geometryClearBytes)) &&
                    frame.raster.draws == draws && revision != 0,
                "Unexpected geometry submission statistics or color version");
            if (std::string_view(step) == "shared")
            {
                core::Require(frame.raster.geometryClearBytes == kViewerGeometryStorageBytes &&
                                  frame.raster.geometryClearDispatches == 1 &&
                                  frame.raster.geometrySectionBytes == 16,
                              "First view after metadata publication must initialize geometry");
            }
            const auto& sceneGraph = (*diagnostics)->graph;
            const auto depth =
                std::ranges::find(sceneGraph.resources, "Scene Depth", &rg::PlannedResource::name);
            const auto geometryPass =
                std::ranges::find(sceneGraph.passes, "Geometry Pass", &rg::PlannedPass::name);
            core::Require(depth != sceneGraph.resources.end() &&
                              std::get<rhi::TextureDesc>(depth->spec).format ==
                                  rhi::TextureFormat::D32Float &&
                              geometryPass != sceneGraph.passes.end() &&
                              std::ranges::any_of(geometryPass->accesses,
                                                  [](const rg::PlannedAccess& access)
                                                  {
                                                      return access.use.usage ==
                                                                 rg::Usage::DepthAttachment &&
                                                             access.attachment &&
                                                             access.attachment->clearDepth ==
                                                                 rhi::kReverseZClearDepth;
                                                  }),
                          "Scene graph must declare and clear reverse-Z depth");
            const auto& commands = (*diagnostics)->run.commands;
            core::Require(
                static_cast<uint64_t>(std::ranges::count(commands, "Draw geometry section",
                                                         &rg::RecordedCommand::name)) == draws,
                "Geometry draw statistics differ from recorded commands");

            const auto capture = CaptureComposite(device, session, frame, view.extent,
                                                  render::SceneOutputEncoding::Linear, false);
            const auto& pixels = capture.pixels;
            auto records = nlohmann::json::array();
            for (const auto& sample : samples)
            {
                const size_t offset = 4 * (size_t{sample.y} * view.extent.width + sample.x);
                Pixel actual{};
                for (size_t channel = 0; channel < actual.size(); ++channel)
                {
                    actual[channel] = std::to_integer<uint8_t>(pixels.bytes[offset + channel]);
                }
                if (actual != sample.expected)
                {
                    throw std::runtime_error(std::format("{} at ({}, {}): read RGBA {},{},{},{}",
                                                         step, sample.x, sample.y, actual[0],
                                                         actual[1], actual[2], actual[3]));
                }
                records.push_back({{"x", sample.x}, {"y", sample.y}, {"rgba", actual}});
            }
            std::vector<render::SceneProbeResult> delivered;
            const auto settlement = Collect(session, delivered);
            core::Require(!settlement.diagnostic && delivered.size() == probes.size(),
                          "Scene probes did not settle with the rendered publication");
            for (const auto& probe : delivered)
            {
                core::Require(probe.publication.sequence == publication.sequence &&
                                  std::holds_alternative<render::SceneProbeValue>(probe.value),
                              "Rendered scene probe reported another publication");
            }
            Emit({{"event", "world-frame"},
                  {"step", step},
                  {"bindingInputs", DescribeBinding(publication.bindingInputs)},
                  {"scene", publication.sceneId},
                  {"sceneSubmissionSequence", publication.sequence},
                  {"sceneSubmissionPoint", publication.point.GetValue()},
                  {"outputSubmissionPoint", pixels.point.GetValue()},
                  {"colorRevision", revision},
                  {"sceneRevision", publication.revision},
                  {"tableUploads", publication.uploadCounts},
                  {"tableBytes", publication.uploadBytes},
                  {"geometryUploads", frame.raster.geometryUploads},
                  {"geometryBytes", frame.raster.geometryUploadBytes},
                  {"geometryClearBytes", frame.raster.geometryClearBytes},
                  {"geometryDirectoryBytes", frame.raster.geometryDirectoryBytes},
                  {"geometrySectionBytes", frame.raster.geometrySectionBytes},
                  {"geometryPaddingBytes", frame.raster.geometryPaddingBytes},
                  {"geometryClearDispatches", frame.raster.geometryClearDispatches},
                  {"draws", frame.raster.draws},
                  {"triangles", frame.raster.triangles},
                  {"directionalLight", view.directionalLight.has_value()},
                  {"samples", records}});
            return publication;
        }

        render::GeometryId MakeWorldQuad(render::RenderScene& scene, render::MaterialId lower,
                                         render::MaterialId upper)
        {
            constexpr std::array<glm::vec3, 4> positions{
                {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
            constexpr std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
            const std::array sections{render::GeometrySection{0, 1, lower},
                                      render::GeometrySection{1, 1, upper}};
            return Take(scene.CreateGeometry({4, 2, {-1, -1, 0}, {1, 1, 0}, sections},
                                             {positions, indices}));
        }

        glm::mat4 PlaceQuad(float x, float z, float scale = 1.0f)
        {
            auto transform = glm::mat4(scale);
            transform[3] = {x, 0, z, 1};
            return transform;
        }

        void CheckWorldSequence(render::RenderScene& scene, render::SceneSession& session,
                                rhi::Device& device)
        {
            const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
            const auto green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
            const auto blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
            const auto cyan = Take(scene.CreateMaterial({{0, 1, 1, 1}}));
            const auto magenta = Take(scene.CreateMaterial({{1, 0, 1, 1}}));
            const auto shared = MakeWorldQuad(scene, red, green);
            const auto left = Take(scene.CreateInstance({shared, PlaceQuad(-2, -4)}));
            const std::array override{render::MaterialOverride{1, blue}};
            const auto right =
                Take(scene.CreateInstance({shared, PlaceQuad(2, -4), true, override}));
            const render::SceneViewDesc view{.extent = {128, 96}, .clearColor = kClearColor};
            const std::array probes{render::SceneProbeRequest{left, 1},
                                    render::SceneProbeRequest{right, 1}};
            auto& queue = device.GetGraphicsQueue();
            const auto pure = Take(session.Publish());
            CheckObservations(pure);
            Wait(queue, pure.point);
            auto lit = view;
            lit.directionalLight = render::SceneDirectionalLight{};
            const auto rejectedLight = session.SubmitView({.view = lit});
            const auto* failure = std::get_if<render::SceneSessionError>(&rejectedLight);
            const auto* lightingError =
                failure ? std::get_if<render::SceneError>(&failure->cause) : nullptr;
            core::Require(lightingError && lightingError->field == "geometryNormals" &&
                              session.GetState().sequence == pure.sequence,
                          "A lit view without normals must not publish or initialize geometry");
            const auto initial = CheckWorldFrame(
                device, session, view, "shared",
                {{40, 54, kRed}, {40, 42, kGreen}, {88, 54, kRed}, {88, 42, kBlue}}, 1, 4, probes);
            core::Require(initial.revision == pure.revision && initial.uploadBytes == 0,
                          "Rendering a previously published scene must leave table writes at zero");
            core::Require(!scene.SetTransform(right, PlaceQuad(4, -4)), "Could not move Right");
            const auto moved = CheckWorldFrame(device, session, view, "moved",
                                               {{40, 54, kRed},
                                                {40, 42, kGreen},
                                                {88, 54, kBackground},
                                                {88, 42, kBackground},
                                                {112, 54, kRed},
                                                {112, 42, kBlue}},
                                               0, 4, probes);
            core::Require(moved.uploadCounts == std::array<uint64_t, 4>{1, 0, 0, 0} &&
                              moved.uploadBytes == 112,
                          "Right movement must upload one instance table update");
            std::optional<render::SceneOverrideEdit> edit;
            core::Require(!scene.SetMaterialOverride(right, 1, std::nullopt, &edit) && edit,
                          "Could not clear override");
            Emit({{"event", "override-edit"}, {"edit", DescribeEdit(*edit)}});
            const auto restored = CheckWorldFrame(device, session, view, "default-material",
                                                  {{112, 42, kGreen}}, 0, 4);
            core::Require(restored.uploadCounts == std::array<uint64_t, 4>{0, 0, 0, 1},
                          "Restoring the default must only update the material map");
            core::Require(!scene.SetRasterEnabled(right, false), "Could not hide Right");
            const auto hidden = CheckWorldFrame(device, session, view, "hidden",
                                                {{40, 42, kGreen}, {112, 42, kBackground}}, 0, 2);
            auto movedCamera = view;
            movedCamera.worldToView[3].x = -1;
            const auto camera = CheckWorldFrame(device, session, movedCamera, "camera",
                                                {{28, 42, kGreen}, {40, 42, kBackground}}, 0, 2);
            core::Require(camera.revision == hidden.revision && camera.uploadBytes == 0 &&
                              camera.sequence > hidden.sequence,
                          "Camera movement must produce new color without editing scene tables");

            const auto replacement = MakeWorldQuad(scene, cyan, cyan);
            core::Require(!scene.SetInstanceGeometry(left, replacement), "Could not rebind Left");
            const auto inUse = scene.DestroyGeometry(shared);
            core::Require(inUse && inUse->kind == render::SceneErrorKind::InUse,
                          "Hidden Right must retain its geometry reference");
            core::Require(!scene.SetInstanceGeometry(right, replacement) &&
                              !scene.DestroyGeometry(shared),
                          "Could not retire the old shared geometry");
            CheckWorldFrame(device, session, view, "rebind", {{40, 42, kCyan}}, 1, 2);

            core::Require(!scene.SetRasterEnabled(left, false), "Could not hide Left");
            const auto near = Take(scene.CreateInstance({replacement, PlaceQuad(0, -4, 0.5f)}));
            const std::array farOverride{render::MaterialOverride{0, magenta},
                                         render::MaterialOverride{1, magenta}};
            const auto far =
                Take(scene.CreateInstance({replacement, PlaceQuad(0, -8, 2), true, farOverride}));
            const std::initializer_list<PixelSample> depth{
                {65, 50, kCyan}, {73, 48, kMagenta}, {80, 48, kBackground}};
            CheckWorldFrame(device, session, view, "near-first", depth, 0, 4);
            core::Require(!scene.SetTransform(near, PlaceQuad(0, -8, 2)) &&
                              !scene.SetTransform(far, PlaceQuad(0, -4, 0.5f)),
                          "Could not reverse depth draw order");
            for (const auto& material : farOverride)
            {
                core::Require(
                    !scene.SetMaterialOverride(near, material.sectionIndex, material.material) &&
                        !scene.SetMaterialOverride(far, material.sectionIndex, std::nullopt),
                    "Could not exchange depth materials");
            }
            CheckWorldFrame(device, session, view, "far-first", depth, 0, 4);

            core::Require(!scene.SetRasterEnabled(near, false) &&
                              !scene.SetRasterEnabled(far, false),
                          "Could not empty the view");
            const std::array metadataSections{render::GeometrySection{0, 1, red}};
            const auto metadata = Take(scene.CreateGeometry({3, 1, {}, {}, metadataSections}));
            const auto missing = Take(scene.CreateInstance({metadata}));
            const auto before = session.GetState();
            const auto rejected = session.SubmitView({.view = view});
            const auto* error = std::get_if<render::SceneSessionError>(&rejected);
            const auto* cause = error ? std::get_if<render::SceneError>(&error->cause) : nullptr;
            core::Require(cause && error->kind == ErrorKind::InvalidWork &&
                              cause->field == "geometryData" &&
                              std::get<render::GeometryId>(cause->object) == metadata &&
                              session.GetState().acceptedRevision == before.acceptedRevision &&
                              session.GetState().sequence == before.sequence &&
                              session.GetState().publishedRevision == before.publishedRevision,
                          "Missing geometry payload must reject work before enqueue");
            core::Require(!scene.DestroyInstance(missing),
                          "Could not remove the metadata instance");

            {
                auto first = SubmitView(session, queue, view);
                auto second = SubmitView(session, queue, view);
                Wait(queue, second.publication.point);
                const auto blocked = session.SubmitView({.view = view});
                const auto* full = std::get_if<render::SceneSessionError>(&blocked);
                core::Require(full && full->kind == ErrorKind::Retry &&
                                  std::get<render::SceneError>(full->cause).field == "colorSlots" &&
                                  session.GetState().sequence == second.publication.sequence,
                              "Color leases must prevent reuse until returned");
            }
            CheckWorldFrame(device, session, view, "background",
                            {{65, 50, kBackground}, {88, 42, kBackground}}, 0, 0);
        }

        void CheckWorldLighting(render::RenderScene& scene, render::SceneSession& session,
                                rhi::Device& device)
        {
            const auto material = Take(scene.CreateMaterial({{1, 0.5f, 0.25f, 1}}));
            constexpr std::array<glm::vec3, 4> positions{
                {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
            constexpr std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
            const std::array sections{render::GeometrySection{0, 2, material}};
            const render::GeometryDesc desc{4, 2, {-1, -1, 0}, {1, 1, 0}, sections};
            // An accepted finite normal whose squared length overflows in FP32.
            constexpr float kLargeNormal = std::numeric_limits<float>::max() / 2;
            constexpr glm::vec3 kDiagonal{kLargeNormal, 0, kLargeNormal};
            constexpr std::array normals{kDiagonal, kDiagonal, kDiagonal, kDiagonal};
            const auto shared = Take(scene.CreateGeometry(desc, {positions, indices, normals}));
            auto stretched = PlaceQuad(-2, -4);
            stretched[2].z = 2;
            auto mirrored = stretched;
            mirrored[0].x = -1;
            mirrored[3].x = 2;
            const auto left = Take(scene.CreateInstance({shared, stretched}));
            const auto right = Take(scene.CreateInstance({shared, mirrored}));
            render::SceneViewDesc view{.extent = {128, 96},
                                       .clearColor = kClearColor,
                                       .directionalLight =
                                           render::SceneDirectionalLight{{2, 0, 0}, 0.25f, 0.5f}};
            // Inverse transpose maps (1,0,1) to (1,0,0.5) on the left and (-1,0,0.5) on the right.
            constexpr Pixel kFacing{178, 89, 44, 255};
            constexpr Pixel kAmbient{64, 32, 16, 255};
            const auto lit = CheckWorldFrame(
                device, session, view, "lit-mirrored",
                {{40, 48, kFacing}, {88, 48, kAmbient}, {64, 48, kBackground}}, 1, 2);
            view.directionalLight->towardLight.x = -2;
            const auto relit = CheckWorldFrame(
                device, session, view, "relight-mirrored",
                {{40, 48, kAmbient}, {88, 48, kFacing}, {64, 48, kBackground}}, 0, 2);
            core::Require(relit.revision == lit.revision && relit.uploadBytes == 0,
                          "Changing the view light must not publish scene edits");

            constexpr glm::vec3 kFacingX(1, 0, 0);
            constexpr glm::vec3 kFacingZ(0, 0, 1);
            constexpr std::array smoothNormals{kFacingX, kFacingZ, kFacingZ, kFacingX};
            const auto smooth =
                Take(scene.CreateGeometry(desc, {positions, indices, smoothNormals}));
            core::Require(!scene.SetInstanceGeometry(left, smooth) &&
                              !scene.SetTransform(left, PlaceQuad(0, -4)) &&
                              !scene.SetRasterEnabled(right, false),
                          "Could not switch to interpolated normals");
            view.directionalLight->towardLight.x = 1;
            // Interpolate normals and normalize at the fragment, rather than interpolating color.
            CheckWorldFrame(device, session, view, "lit-smooth",
                            {{62, 48, {164, 82, 41, 255}}, {69, 48, {108, 54, 27, 255}}}, 1, 1);
        }
    }

    namespace
    {
        template <typename Check>
        void RunCheckedScene(rhi::Device& device, render::RenderScene& scene,
                             const render::SceneShaderArtifacts& shaders, Check check,
                             render::GeometryWorkBudget budget = {}, WorkHistory* history = nullptr,
                             BenchmarkRun* run = nullptr)
        {
            auto session = Take(render::SceneSession::Create(device, scene, shaders,
                                                             kViewerGeometryStorageBytes, budget));
            std::exception_ptr failure;
            try
            {
                if (run)
                {
                    run->observations = session->CreatePollBuffer();
                }
                check(*session);
            }
            catch (...)
            {
                failure = std::current_exception();
#if ORIGO_VIEWER_PROFILING
                if (run && run->profile)
                {
                    static_cast<void>(run->profile->Finish(profiling::Presentation::Failed));
                }
#endif
            }
            const auto closed =
                FinishSession(*session, device.GetGraphicsQueue(), failure, history, run);
            // A measurement aborts on the first rejection. Close may finish cancelling
            // that last attempt. Fault settlement only releases CPU ownership.
            if (run && run->receipts && !run->receipts->attempts.empty() &&
                closed.status == render::SceneCloseStatus::Closed)
            {
                auto& last = run->receipts->attempts.back();
                if (last.error == ErrorKind::CancellationPending)
                {
                    last.settled = true;
                }
            }
            session.reset();
            if (closed.status == render::SceneCloseStatus::Faulted)
            {
                const auto reason = closed.settlement.diagnostic
                                        ? FormatError(*closed.settlement.diagnostic)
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

        bool MatchesCourtyardStatistics(const render::GeometryWorkStatistics& stats,
                                        uint32_t capacity)
        {
            // All nine instances are visible in every fixed capture, including the edited shot.
            constexpr auto kSections = kCourtyardMapCapacity;
            const auto effective = std::min(kSections, capacity);
            return stats.testedInstances == kCourtyardInstances &&
                   stats.passedInstances == kCourtyardInstances &&
                   stats.requestedCount == kSections && stats.effectiveCount == effective &&
                   stats.droppedCount == kSections - effective &&
                   stats.overflow == (effective < kSections ? 1u : 0u) && !stats.numericFallbacks &&
                   !stats.invalidInputs && !stats.invalidWorkItems;
        }

        void CheckCourtyardWork(const render::GeometryWorkResult& result)
        {
            if (const auto* failure = std::get_if<render::GeometryWorkFailure>(&result.value))
            {
                throw std::runtime_error(FormatError(failure->error));
            }
            const auto* data = GetWorkDetails(result);
            core::Require((data != nullptr) == (result.request.inspection ==
                                                render::GeometryWorkInspection::Detailed),
                          "Unexpected work inspection");
            const auto& stats =
                data ? data->statistics : std::get<render::GeometryWorkStatistics>(result.value);
            core::Require(result.materialMapCapacity == kCourtyardMapCapacity &&
                              stats.observedSequence == result.publication.sequence &&
                              MatchesCourtyardStatistics(stats, result.capacity),
                          "Invalid courtyard statistics");
            if (data)
            {
                core::Require(data->fixed.size() == result.materialMapCapacity &&
                                  data->list.size() == result.capacity &&
                                  data->checks.size() == result.capacity,
                              "Incomplete courtyard consumption");
            }
        }

        void CollectCourtyardWork(render::SceneSession& session, WorkHistory& history,
                                  BenchmarkRun* run = nullptr)
        {
            std::vector<render::SceneProbeResult> probes;
            const auto deadline = Clock::now() + kTimeout;
            // The composite wait already covers its scene producer.
            for (;;)
            {
#if ORIGO_VIEWER_PROFILING
                if (run && run->window)
                {
                    // Seal an expired window before collecting results from the final wait.
                    run->window->Collect(BenchmarkRun::Now());
                }
#endif
                bool pending = Collect(session, probes, &history, run).geometryWorkPending;
#if ORIGO_VIEWER_PROFILING
                pending |= run && run->profile && run->profile->HasPending();
#endif
                if (!pending || Clock::now() >= deadline)
                {
                    break;
                }
                std::this_thread::sleep_for(kRetryInterval);
            }
#if ORIGO_VIEWER_PROFILING
            core::Require(!run || !run->profile || !run->profile->HasPending(),
                          "Missing courtyard profiling delivery");
#endif
            core::Require(probes.empty() && !history.PendingCount(),
                          "Missing courtyard work delivery");
        }

        struct OutputSlot
        {
            rhi::OwnedTexture texture;
            rg::ImportedResource state{texture.GetHandle()};
        };

        rhi::SyncPoint Composite(rhi::Device& device, render::SceneSession& session,
                                 render::SceneViewReceipt& frame, OutputSlot& slot,
                                 const rhi::TextureDesc& desc, rg::ExecutionObservation* execution,
                                 rg::TimingRequest* timing,
                                 [[maybe_unused]] BenchmarkRun& benchmark)
        {
            rg::Graph graph;
            const auto texture = graph.ImportTexture(desc.debugName, slot.texture.GetHandle(), desc,
                                                     slot.state.GetSnapshot());
            std::vector imports{rg::ImportBinding{texture.GetResourceIndex(), slot.state}};
            std::vector<rg::PassCallback> callbacks;
            const auto composite =
                Take(session.AddCompositePass(graph, imports, callbacks, frame.color,
                                              {texture,
                                               {desc.width, desc.height},
                                               desc.format,
                                               render::SceneOutputEncoding::Srgb}));
            const auto producer = composite.sceneColor.state.get().GetLastUse();
            core::Require(producer && device.GetGraphicsQueue().Owns(*producer) &&
                              producer->GetValue() == frame.publication.point.GetValue(),
                          "Composite must read the submitted scene color");
            const auto plan = Take(graph.Compile({.attachmentLoadStore = true}));
            std::vector<rg::RecordedReadback> readbacks;
            std::vector<rg::CaptureReadback> captures;
#if ORIGO_VIEWER_PROFILING
            if (benchmark.profile)
            {
                const auto& ranges =
                    plan.GetResources()[composite.sceneColor.resource].initial.ranges;
                core::Require(ranges.size() == 1 && ranges.front().contentRevision,
                              "Missing imported color");
                benchmark.profile->Imported(*producer, *ranges.front().contentRevision);
            }
#endif
            auto batch = Take(rg::RecordOffscreen(
                plan, device, imports, callbacks,
                rg::RecordingOptions{.timing = timing, .observation = execution}));
            const auto point = SubmitOutput(batch, readbacks, captures, execution);
            const auto& run = batch.GetRunRecord();
            core::Require(
                run.commands.size() == 1 &&
                    std::holds_alternative<rhi::DrawArguments>(run.commands[0].arguments) &&
                    readbacks.empty() && captures.empty() && slot.state.GetLastUse() &&
                    slot.state.GetLastUse()->GetValue() == point.GetValue(),
                "Expected one composite draw without readback");
            return point;
        }

        struct BatchResult
        {
            uint64_t firstSequence = 0;
            uint64_t lastSequence = 0;
            uint64_t firstScenePoint = 0;
            uint64_t lastOutputPoint = 0;
            uint64_t draws = 0;
            uint64_t triangles = 0;
            std::optional<render::SceneMeshReceipt> mesh;
            uint64_t indirectDrawsTotal = 0;
            uint64_t tableBytes = 0;
            uint32_t composites = 0;
            uint32_t observations = 0;
            uint32_t budgetFull = 0;
            uint32_t reuseWaits = 0;
            int64_t submittedNs = 0;
            int64_t completedNs = 0;
            int64_t collectedNs = 0;
        };

        void CheckShotProducer(const render::SceneViewRequest& request,
                               const render::SceneViewReceipt& frame)
        {
            CheckSceneProducer(request, frame);
            // Each fixed shot has all courtyard sections as candidates, before culling.
            if (frame.mesh)
            {
                const auto& mesh = *frame.mesh;
                core::Require(mesh.indirectDraws == (mesh.capacity ? 1u : 0u) &&
                                  mesh.mayTruncate == (mesh.capacity < kCourtyardMapCapacity),
                              "Invalid fixed-shot Mesh receipt");
            }
        }

        BatchResult RunBatch(rhi::Device& device, render::SceneSession& session,
                             const render::SceneViewRequest& request, WorkHistory& history,
                             std::span<OutputSlot> slots, const rhi::TextureDesc& desc,
                             uint32_t count, BenchmarkRun& run, uint32_t pollInterval, bool warmup)
        {
            auto& queue = device.GetGraphicsQueue();
            std::vector<render::SceneProbeResult> probes;
            BatchResult result;
            const auto start = Clock::now();
            const auto elapsed = [start]
            {
                return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start)
                    .count();
            };
            for (uint32_t i = 0; i < count; ++i)
            {
                render::SceneExecution* execution = nullptr;
                rg::ExecutionObservation* output = nullptr;
                rg::TimingRequest* timing = nullptr;
#if ORIGO_VIEWER_PROFILING
                auto* profile = run.profile.get();
                if (profile)
                {
                    if (run.coverage && i >= BenchmarkCoverage::kHistory)
                    {
                        run.coverage->Checkpoint(profile->Records(), i);
                    }
                    if (run.window && run.window->Collect(BenchmarkRun::Now()))
                    {
                        break;
                    }
                    profile->Begin();
                    execution = profile->Scene();
                    output = profile->Output();
                    timing = profile->Timing();
                }
#endif
                auto& slot = slots[i % slots.size()];
                // Both batches start drained. Only wait for reuse, never for this unit's samples.
                if (const auto previous = slot.state.GetLastUse();
                    i >= slots.size() && previous &&
                    Take(queue.Query(*previous)) != rhi::CompletionStatus::Completed)
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->WaitScope());
                    if (profile)
                    {
                        profile->ReuseWait(previous->GetValue());
                    }
#endif
                    Wait(queue, *previous);
                    ++result.reuseWaits;
                }
                const auto settlement = [&]
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->PollScope());
#endif
                    if (pollInterval > 1 && i % pollInterval != 0)
                    {
                        // Exercise work backpressure without starving independent query pages.
#if ORIGO_VIEWER_PROFILING
                        if (profile)
                        {
                            profile->CollectGpu();
                        }
#endif
                        return render::SceneSettlement{};
                    }
                    return Collect(session, probes, &history, &run);
                }();
                if (settlement.diagnostic)
                {
                    throw std::runtime_error(FormatError(*settlement.diagnostic));
                }
                // A rejected submission invalidates the whole timing run, not just one sample.
                OffscreenAttempt* attempt = nullptr;
                if (run.receipts)
                {
                    core::Require(execution && output,
                                  "Measurement requires execution observations");
                    attempt = &run.receipts->attempts.emplace_back(
                        OffscreenAttempt{i + 1, execution->graph.operation, warmup});
                }
                auto frame = [&]
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->SceneScope());
#endif
                    auto submitted = session.SubmitView(request, execution);
                    if (attempt)
                    {
                        attempt->primary = execution->graph.result;
                        if (const auto* error = std::get_if<render::SceneSessionError>(&submitted))
                        {
                            attempt->Rejected(*error);
                        }
                        else
                        {
                            attempt->Published(std::get<render::SceneViewReceipt>(submitted));
                        }
                    }
                    return Take(std::move(submitted));
                }();
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    profile->Submitted(frame, request.view, request.geometryWork);
                }
#endif
                auto* work = history.Track(frame, request.view, request.geometryWork);
                CheckShotProducer(request, frame);
                const auto& receipt = frame.publication;
                if (!i)
                {
                    result.firstSequence = receipt.sequence;
                    result.firstScenePoint = receipt.point.GetValue();
                }
                const auto point = [&]
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->OutputScope());
#endif
                    const OutputReceipt recordOutput{attempt, output};
                    return Composite(device, session, frame, slot, desc, output, timing, run);
                }();
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    const auto handle = profile->Finish(profiling::Presentation::Offscreen);
                    if (run.window)
                    {
                        run.window->Observe(handle);
                        run.window->Collect(BenchmarkRun::Now());
                    }
                }
#endif
                if (i == count - 1)
                {
                    result.submittedNs = elapsed();
                    Wait(queue, point);
                    result.completedNs = elapsed();
                }
                if (work)
                {
                    work->point = point;
                    ++result.observations;
                }
                if (frame.geometryWorkStatus == render::GeometryWorkObservationStatus::BudgetFull)
                {
                    ++result.budgetFull;
                }
                result.lastSequence = receipt.sequence;
                result.lastOutputPoint = point.GetValue();
                result.draws += frame.raster.draws;
                result.triangles += frame.raster.triangles;
                if (frame.mesh)
                {
                    result.mesh = frame.mesh;
                    result.indirectDrawsTotal += frame.mesh->indirectDraws;
                }
                result.tableBytes += receipt.uploadBytes;
                ++result.composites;
            }
            // Drain a truncated batch at its last business point, without altering the sealed set.
            if (result.composites && result.composites < count)
            {
                result.submittedNs = elapsed();
                Wait(queue, *slots[(result.composites - 1) % slots.size()].state.GetLastUse());
                result.completedNs = elapsed();
            }
            CollectCourtyardWork(session, history, &run);
            result.collectedNs = elapsed();
            core::Require(probes.empty(), "Unexpected courtyard probes");
            return result;
        }
    }

    void ProfileOffscreen(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                          std::string_view mode)
    {
        OffscreenProfile profile(mode);
        auto fixture = ViewerScene::CreateRasterFixture();
        auto& scene = fixture.GetScene();
        const auto left = fixture.GetFixture().left;
        const auto right = fixture.GetFixture().right;
        constexpr float kQuadDepth = -5.0f;
        constexpr float kInitialOffset = 2.0f;
        constexpr float kMovedOffset = 1.0f;
        constexpr float kAlternateViewOffset = 0.5f;
        constexpr rhi::Extent2D kProfileExtent{128, 96};
        core::Require(!scene.SetTransform(left, PlaceQuad(-kInitialOffset, kQuadDepth)) &&
                          !scene.SetTransform(right, PlaceQuad(kInitialOffset, kQuadDepth)),
                      "place profiling fixture");

        RunCheckedScene(
            device, scene, shaders,
            [&](render::SceneSession& session)
            {
                auto& queue = device.GetGraphicsQueue();
                std::vector<render::SceneProbeResult> probes;
                auto collect = [&]
                {
                    ORIGO_PROFILE_SCOPE(profile.cpu, profile.pollScope);
                    Collect(session, probes);
                };
                auto wait = [&](rhi::SyncPoint point)
                {
                    ORIGO_PROFILE_SCOPE(profile.cpu, profile.waitScope);
                    Wait(queue, point);
                };

                profile.Begin(scene);
                const auto pure = [&]
                {
                    ORIGO_PROFILE_SCOPE(profile.cpu, profile.operationScope);
                    auto receipt = [&]
                    {
                        ORIGO_PROFILE_SCOPE(profile.cpu, profile.sceneScope);
                        return Take(session.Publish({}, false, profile.Scene()));
                    }();
                    wait(receipt.point);
                    collect();
                    return receipt;
                }();
                profile.Finish(scene, "publish", &pure);

                render::SceneViewDesc view{.extent = kProfileExtent, .clearColor = kClearColor};
                for (const std::string_view step : {"initial", "move", "repeat", "alternate"})
                {
                    profile.Begin(scene);
                    uint64_t hash = 0;
                    auto frame = [&]
                    {
                        ORIGO_PROFILE_SCOPE(profile.cpu, profile.operationScope);
                        if (step == "move")
                        {
                            ORIGO_PROFILE_SCOPE(profile.cpu, profile.editScope);
                            core::Require(
                                !scene.SetTransform(right, PlaceQuad(kMovedOffset, kQuadDepth)),
                                "move fixture");
                        }
                        if (step == "alternate")
                        {
                            view.worldToView[3].x = kAlternateViewOffset;
                        }
                        auto submitted = [&]
                        {
                            ORIGO_PROFILE_SCOPE(profile.cpu, profile.sceneScope);
                            return Take(session.SubmitView({.view = view}, profile.Scene()));
                        }();
                        if (step == "alternate")
                        {
                            wait(submitted.publication.point);
                        }
                        else
                        {
                            ORIGO_PROFILE_SCOPE(profile.cpu, profile.outputScope);
                            const auto captured = CaptureComposite(
                                device, session, submitted, view.extent,
                                render::SceneOutputEncoding::Linear, false, &profile);
                            hash = core::kFnv1aOffsetBasis;
                            core::AppendFnv1aBytes(hash, captured.pixels.bytes);
                        }
                        collect();
                        return submitted;
                    }();
                    profile.Finish(scene, step, &frame.publication, &frame.raster, &view,
                                   frame.color.GetContentRevision(), hash);
                }
            });
    }

    void RunOffscreenCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders)
    {
        auto scene = ViewerScene::CreateProbeFixture();
        RunCheckedScene(device, scene.GetScene(), shaders, [&](render::SceneSession& session)
                        { CheckSequence(scene, session, device); });
    }

    void CaptureCourtyard(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                          CourtyardShot shot, const std::filesystem::path& image,
                          const SceneSelection& selection, const WorkOptions& options,
                          DetailedExport* detailed, OffscreenReceipts* receipts)
    {
        const auto time = GetShotTime(shot);
        auto scene = ViewerScene::CreateCourtyardForShot(shot);
        auto request =
            selection.MakeRequest(scene, OrbitCamera::ForCourtyardShot(shot), kCourtyardShotExtent);
        request.includeGraphDiagnostics = true;
        request.geometryWork = options.request;
        const auto& view = request.view;
        std::vector<std::byte> reference;
        auto& queue = device.GetGraphicsQueue();
        WorkHistory history(queue, true, CheckCourtyardWork, detailed);
        RunCheckedScene(
            device, scene.GetScene(), shaders,
            [&](render::SceneSession& session)
            {
                uint64_t revision = 0;
                for (const bool repeat : {false, true})
                {
                    auto frame = SubmitOffscreenView(session, queue, request, &history, receipts,
                                                     repeat ? 2 : 1);
                    auto* work = history.Track(frame, view, options.request);
                    CheckShotProducer(request, frame);
                    const auto& receipt = frame.publication;
                    const auto* diagnostics =
                        std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                            &receipt.graphDiagnostics);
                    core::Require(diagnostics && *diagnostics, "Missing scene graph snapshot");
                    std::optional<rg::ExecutionObservation> output;
                    if (receipts)
                    {
                        output.emplace(rg::ExecutionObservation{
                            receipts->ids, receipts->attempts.back().operation});
                    }
                    const OutputReceipt recordOutput{receipts ? &receipts->attempts.back()
                                                              : nullptr,
                                                     output ? &*output : nullptr};
                    auto capture = CaptureComposite(device, session, frame, view.extent,
                                                    render::SceneOutputEncoding::Srgb, true,
                                                    nullptr, recordOutput.observation);
                    if (work)
                    {
                        work->point = capture.pixels.point;
                    }
                    if (options.request && (repeat || options.pollInterval.value_or(1) == 1))
                    {
                        CollectCourtyardWork(session, history);
                    }
                    if (repeat)
                    {
                        core::Require(
                            revision == receipt.revision && receipt.uploadBytes == 0 &&
                                frame.raster.geometryUploadBytes == 0 &&
                                frame.raster.geometryDirectoryBytes == 0 &&
                                frame.raster.geometryClearBytes == 0 &&
                                frame.raster.geometrySectionBytes == 0 &&
                                frame.raster.geometryPaddingBytes == 0 &&
                                capture.pixels.bytes == reference,
                            "The unchanged courtyard must produce identical pixels without "
                            "uploads");
                    }
                    else
                    {
                        revision = receipt.revision;
                        reference = std::move(capture.pixels.bytes);
                    }
                    nlohmann::json record{
                        {"event", "courtyard-capture"},
                        {"shot", GetShotName(shot)},
                        {"repeat", repeat},
                        {"animationPhaseSeconds", time},
                        {"scene", receipt.sceneId},
                        {"sceneRevision", receipt.revision},
                        {"sceneSubmissionSequence", receipt.sequence},
                        {"sceneSubmissionPoint", receipt.point.GetValue()},
                        {"geometryWorkStatus", WorkStatusName(frame.geometryWorkStatus)},
                        {"outputSubmissionPoint", capture.pixels.point.GetValue()},
                        {"colorRevision", frame.color.GetContentRevision()},
                        {"tableUploads", receipt.uploadCounts},
                        {"tableBytes", receipt.uploadBytes},
                        {"geometryUploads", frame.raster.geometryUploads},
                        {"geometryBytes", frame.raster.geometryUploadBytes},
                        {"geometryClearBytes", frame.raster.geometryClearBytes},
                        {"geometryDirectoryBytes", frame.raster.geometryDirectoryBytes},
                        {"geometrySectionBytes", frame.raster.geometrySectionBytes},
                        {"geometryPaddingBytes", frame.raster.geometryPaddingBytes},
                        {"geometryClearDispatches", frame.raster.geometryClearDispatches},
                        {"sceneGraph", DescribeGraph((*diagnostics)->graph, (*diagnostics)->run)},
                        {"outputGraph", std::move(capture.graph)}};
                    record.update(
                        DescribeDrawing(frame.raster.draws, frame.raster.triangles, frame.mesh));
                    record.update(DescribeView(view));
                    Emit(record);
                }
            },
            options.Budget(), &history);
        std::vector<std::byte> rgb;
        rgb.reserve(reference.size() / 4 * 3);
        for (size_t i = 0; i < reference.size(); i += 4)
        {
            core::Require(reference[i + 3] == std::byte{255}, "Courtyard capture must be opaque");
            rgb.push_back(reference[i]);
            rgb.push_back(reference[i + 1]);
            rgb.push_back(reference[i + 2]);
        }
        std::ofstream stream(image, std::ios::binary | std::ios::trunc);
        stream << "P6\n" << view.extent.width << ' ' << view.extent.height << "\n255\n";
        stream.write(reinterpret_cast<const char*>(rgb.data()),
                     static_cast<std::streamsize>(rgb.size()));
        stream.close();
        if (!stream)
        {
            throw std::runtime_error("Could not write courtyard capture: " + image.string());
        }
    }

    void BenchmarkCourtyard(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                            CourtyardShot shot, const BenchmarkOptions& benchmark,
                            const SceneSelection& selection, const WorkOptions& options,
                            [[maybe_unused]] const nlohmann::json& deviceInfo,
                            OffscreenReceipts* receipts)
    {
        auto scene = ViewerScene::CreateCourtyardForShot(shot);
        const auto extent = benchmark.extent;
        auto request = selection.MakeRequest(scene, OrbitCamera::ForCourtyardShot(shot), extent);
        request.geometryWork = options.request;
        const auto& view = request.view;
        const rhi::TextureDesc desc{extent.width, extent.height, rhi::TextureFormat::Rgba8Unorm,
                                    rhi::TextureUsage::ColorAttachment, "Offscreen output"};
        OutputSlot slots[]{{Take(device.CreateTexture(desc))}, {Take(device.CreateTexture(desc))}};
        static_assert(std::size(slots) == kFrameSlots);
        WorkHistory history(device.GetGraphicsQueue(), false, CheckCourtyardWork);
        BatchResult batch;
        BenchmarkRun run;
        run.receipts = receipts;
        const auto budget = options.Budget();
        RunCheckedScene(
            device, scene.GetScene(), shaders,
            [&](render::SceneSession& session)
            {
#if ORIGO_VIEWER_PROFILING
                if (!benchmark.mode.empty() && benchmark.report.empty())
                {
                    run.profile = std::make_unique<ViewerProfile>(device, scene.GetScene(), "off",
                                                                  0, ViewerProfile::kDefaultBudget,
                                                                  BenchmarkCoverage::kHistory);
                    BenchmarkCoverage::Configure(*run.profile, benchmark.mode);
                }
                else if (!benchmark.mode.empty())
                {
                    run.profile = std::make_unique<ViewerProfile>(
                        device, scene.GetScene(), benchmark.mode, benchmark.frames,
                        benchmark.budgetBytes.value_or(ViewerProfile::kDefaultBudget),
                        ViewerProfile::kHistoryGroups, nullptr,
                        receipts ? &receipts->ids : nullptr);
                    const auto count = static_cast<size_t>(benchmark.frames) + benchmark.warmup;
                    const auto deadline = benchmark.deadlineMs
                                              ? BenchmarkRun::Now() + *benchmark.deadlineMs
                                              : UINT64_MAX;
                    run.window = std::make_unique<profiling::MeasurementWindow>(
                        run.profile->Records(),
                        profiling::WindowPlan{benchmark.frames, benchmark.warmup, count, deadline,
                                              profiling::Anchor::Scene, benchmark.mode != "cpu",
                                              benchmark.mode != "cpu",
                                              options.request.has_value()});
                }
#endif
                const auto interval = options.pollInterval.value_or(1);
                RunBatch(device, session, request, history, slots, desc, benchmark.warmup, run,
                         interval, true);
#if ORIGO_VIEWER_PROFILING
                if (run.profile && !run.window)
                {
                    run.coverage.emplace();
                }
#endif
                batch = RunBatch(device, session, request, history, slots, desc, benchmark.frames,
                                 run, interval, false);
#if ORIGO_VIEWER_PROFILING
                if (run.coverage)
                {
                    run.coverage->Finish(run.profile->Records(), benchmark.frames);
                }
                if (run.window)
                {
                    auto& window = *run.window;
                    if (!window.Collect(BenchmarkRun::Now()))
                    {
                        window.Stop();
                    }
                    core::Require(window.Report().data && !run.profile->HasPending(),
                                  "Unsettled measurement results");
                }
#endif
            },
            budget, &history, &run);
        auto record = DescribeView(view);
        record.update(DescribeDrawing(batch.draws, batch.triangles, batch.mesh));
        if (batch.mesh)
        {
            record["indirectDrawsTotal"] = batch.indirectDrawsTotal;
        }
        record.update(
            {{"event", "courtyard-benchmark"},
             {"schemaVersion", 1},
             {"shot", GetShotName(shot)},
             {"animationPhaseSeconds", GetShotTime(shot)},
             {"warmup", benchmark.warmup},
             {"frames", benchmark.frames},
             {"outputSlots", std::size(slots)},
             {"compactShaders", shaders.work && shaders.work->Complete()},
             {"detailedShaders",
              shaders.work && shaders.work->detailed && shaders.work->detailed->Complete()},
             {"workBudgetBytes", budget.maxOutstandingBytes},
             {"workBudgetGroups", budget.maxOutstandingGroups},
             {"workPollInterval", options.pollInterval.value_or(1)},
             {"inspection", options.request ? InspectionName(options.request->inspection) : "None"},
             {"capacity", options.request ? nlohmann::json(options.request->capacity.value_or(
                                                kCourtyardMapCapacity))
                                          : nlohmann::json(nullptr)},
             {"firstSequence", batch.firstSequence},
             {"lastSequence", batch.lastSequence},
             {"firstScenePoint", batch.firstScenePoint},
             {"lastOutputPoint", batch.lastOutputPoint},
             {"tableBytes", batch.tableBytes},
             {"composites", batch.composites},
             {"observations", batch.observations},
             {"budgetFull", batch.budgetFull},
             {"reuseWaits", batch.reuseWaits},
             {"submittedNs", batch.submittedNs},
             {"completedNs", batch.completedNs},
             {"collectedNs", batch.collectedNs}});
#if ORIGO_VIEWER_PROFILING
        if (run.coverage)
        {
            record["coverage"] = run.coverage->Describe(benchmark.mode);
        }
#endif
        Emit(record);
#if ORIGO_VIEWER_PROFILING
        if (run.window)
        {
            ExportProfile(*run.window, benchmark, deviceInfo, record);
        }
#endif
    }

    void RunWorldCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders)
    {
        auto scene = Take(render::RenderScene::Create({6, 4, 5, 16}));
        RunCheckedScene(device, scene, shaders, [&](render::SceneSession& session)
                        { CheckWorldSequence(scene, session, device); });
        auto lighting = Take(render::RenderScene::Create({2, 2, 1, 2}));
        RunCheckedScene(device, lighting, shaders, [&](render::SceneSession& session)
                        { CheckWorldLighting(lighting, session, device); });
    }
}
