#include "ExitCode.h"
#include "GraphOverlayImpl.h"
#include "OffscreenBatch.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/test/AllocationCounter.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <iostream>
#include <string_view>

namespace origo::sandbox
{
    namespace
    {
        rendergraph::ExecutionBatch* delayedBatch = nullptr;
        size_t cancelAttempts = 0;
        bool delayUntilTimeout = false;
    }

    std::optional<rhi::RhiError> TryCancelOffscreenBatch(rendergraph::ExecutionBatch& batch)
    {
        if (delayedBatch)
        {
            core::Require(&batch == delayedBatch && batch.HasPendingList(),
                          "offscreen cancellation must keep the same pending batch");
            ++cancelAttempts;
            if (delayUntilTimeout || cancelAttempts == 1)
            {
                return rhi::RhiError{"scripted cancel", "offscreen cancellation deferred"};
            }
        }
        return batch.Cancel();
    }
}

namespace origo::sandbox::tests
{
    using namespace overlay;

    constexpr int kNoAdapter = 77;

    void CheckOffscreenCancellation(bool timeout)
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        const rhi::TextureDesc desc{4, 4, rhi::TextureFormat::Rgba8Unorm,
                                    rhi::TextureUsage::ColorAttachment};
        const auto texture = Take(device.CreateTexture(desc));
        rg::ImportedResource state(texture.GetHandle());
        rg::Graph graph;
        const auto target =
            graph.ImportTexture("Offscreen target", texture.GetHandle(), desc, state.GetSnapshot());
        const auto clear = graph.AddPass("Clear offscreen target", rg::PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(clear, target, {}, {}));
        const auto plan = Take(graph.Compile());
        const std::array imports{rg::ImportBinding{target.GetResourceIndex(), state}};
        auto batch = Take(rg::RecordOffscreen(plan, device, imports, {}));
        delayedBatch = &batch;
        delayUntilTimeout = timeout;
        cancelAttempts = 0;
        fixture.RejectNextSubmit();
        const auto result = SubmitOffscreenBatch(batch);
        delayedBatch = nullptr;
        const auto* error = std::get_if<rhi::RhiError>(&result);
        core::Require(
            !timeout && cancelAttempts == 2 && !batch.HasPendingList() &&
                !batch.GetRunRecord().point && !state.GetLastUse() &&
                fixture.GetLastSubmittedValue() == 0 && fixture.GetSubmitAttempts() == 1 && error &&
                error->operation == "fake submit" && !fixture.HasBackendViolations(),
            "deferred cancellation must settle the original batch and preserve the rejection");

        auto faulted = Take(rg::RecordOffscreen(plan, device, imports, {}));
        fixture.RejectNextSubmit();
        fixture.FailNextReset(rhi::RhiErrorKind::DeviceLost);
        const auto fault = SubmitOffscreenBatch(faulted);
        const auto* terminal = std::get_if<rhi::RhiError>(&fault);
        core::Require(!faulted.HasPendingList() && !faulted.GetRunRecord().point && terminal &&
                          terminal->kind == rhi::RhiErrorKind::DeviceLost &&
                          terminal->operation == "fake reset",
                      "terminal cancellation must settle the batch and report the device fault");
    }

    struct GraphOverlayTestAccess
    {
        static std::vector<std::byte> ReadOutput(GraphOverlay::Impl& overlay,
                                                 rg::TransientPool& pool, rhi::Extent2D extent,
                                                 bool showMenu)
        {
            constexpr auto format = rhi::TextureFormat::Rgba8Unorm;
            overlay.SetFormat(format);
            const auto sceneSubmission = overlay.RenderCase(extent);
            const auto* menuDraws =
                showMenu ? &overlay.BuildMenu(extent, sceneSubmission) : nullptr;
            Composition frame;
            const auto target =
                frame.graph.CreateTexture("Offscreen output", {extent.width, extent.height, format,
                                                               rhi::TextureUsage::ColorAttachment});
            const auto output = overlay.BuildOutput(frame, target, menuDraws, extent);
            const auto plan = Take(frame.graph.Compile(kAttachments));
            auto pending =
                std::make_unique<SubmittedOutput>(SubmittedOutput{"Offscreen overlay",
                                                                  sceneSubmission,
                                                                  sceneSubmission,
                                                                  rg::SnapshotGraph(plan, {}),
                                                                  {}});
            const auto footprint =
                Take(overlay.device.GetCopyFootprint({extent.width, extent.height}));
            rg::CapturePool captures(overlay.device, {1, footprint.sizeBytes});
            const std::array requests{rg::CaptureRequest{
                output.color.token, rg::PassBoundary::After, rg::TextureRange{}}};
            std::vector<rg::RecordedReadback> readbacks;
            std::vector<rg::CaptureReadback> captured;
            auto batch = Take(rg::RecordOffscreen(plan, overlay.device, frame.imports,
                                                  frame.callbacks, &pool, captures, requests));
            const auto point = Take(SubmitOffscreenBatch(batch, readbacks, captured));
            core::Require(
                point.GetValue() == sceneSubmission.GetValue() + 1,
                "the captured output must use the next graphics submission after scene submission");
            pending->outputPoint = point;
            std::move(batch).TransferRecording(pending->run, &pending->graph.synchronization);
            if (showMenu)
            {
                using Access = rhi::Access;
                const auto& barriers = pending->run.barriers;
                const auto& planned = pending->graph;
                core::Require(
                    output.drawCount >= 2 && planned.passes.size() == 2 &&
                        planned.passes[0].name == "Composite" &&
                        planned.passes[1].name == "Debug overlay" &&
                        std::ranges::any_of(barriers,
                                            [](const rg::RecordedBarrier& recorded)
                                            {
                                                const auto& barrier = recorded.barrier;
                                                return barrier.source.access ==
                                                           Access::ColorAttachmentWrite &&
                                                       barrier.destination.access ==
                                                           Access::ColorAttachmentReadWrite &&
                                                       barrier.texture &&
                                                       barrier.texture->before ==
                                                           barrier.texture->after;
                                            }),
                    "the overlay must record multiple draws and a same-layout color barrier");
            }
            overlay.lastSubmission = std::move(pending);
            Wait(overlay.device, point);
            core::Require(captured.size() == 1, "the output color capture was not submitted");
            return Take(captured.front().Read()).bytes;
        }

        static void CheckCaseDrawExtent(GraphOverlay& overlay, rhi::Swapchain& swapchain,
                                        const rhi::test::TestDevice& fixture)
        {
            auto& host = *overlay.m_Impl;
            const auto& draws = fixture.GetRecordedDraws();
            const auto firstDraw = draws.size();
            core::Require(overlay.RenderWindow(swapchain) == rhi::PresentStatus::Presented &&
                              draws.size() > firstDraw,
                          "expected a presented case draw");
            const auto extent = swapchain.GetInfo().extent;
            const auto& draw = draws[firstDraw];
            core::Require(host.background->desc.width == extent.width &&
                              host.background->desc.height == extent.height &&
                              draw.viewport.x == 0 && draw.viewport.y == 0 &&
                              draw.viewport.width == extent.width &&
                              draw.viewport.height == extent.height && draw.scissor.x == 0 &&
                              draw.scissor.y == 0 && draw.scissor.width == extent.width &&
                              draw.scissor.height == extent.height,
                          "Scene submission texture, recorded viewport and scissor must cover the "
                          "drawable extent");
        }

        static void CheckOverlayClipping(GraphOverlay::Impl& host, rhi::test::TestDevice& fixture)
        {
            constexpr auto format = rhi::TextureFormat::Rgba8Unorm;
            constexpr rhi::Extent2D extent{480, 320};
            host.SetFormat(format);
            host.RenderCase(extent);
            ImGui::SetCurrentContext(host.context.get());
            ImGui::GetIO().DisplaySize = {240, 160};
            ImGui::NewFrame();
            auto* list = ImGui::GetForegroundDrawList();
            const auto addDraw = [&](ImVec2 start, ImVec2 end)
            {
                list->PushClipRect(start, end);
                list->AddRectFilled({8, 19}, {18, 26}, IM_COL32_WHITE);
                list->PopClipRect();
            };
            addDraw({20, 25}, {20, 30});
            addDraw({-25, -20}, {0, 10});
            addDraw({8, 19}, {18, 26});
            ImGui::Render();
            auto* data = ImGui::GetDrawData();
            data->DisplayPos = {10, 20};
            data->FramebufferScale = {2, 2};
            Composition frame;
            const auto target =
                frame.graph.CreateTexture("Clipped overlay", {extent.width, extent.height, format,
                                                              rhi::TextureUsage::ColorAttachment});
            const auto output = host.BuildOutput(frame, target, data, extent);
            core::Require(output.drawCount == 1, "empty and offscreen ImGui clips must be skipped");
            // Recording must use the captured draw stream, not the next ImGui frame's data.
            ImGui::NewFrame();
            ImGui::EndFrame();
            const auto firstDraw = fixture.GetRecordedDraws().size();
            rg::TransientPool pool(host.device);
            auto batch =
                Take(rg::RecordOffscreen(Take(frame.graph.Compile(kAttachments)), host.device,
                                         frame.imports, frame.callbacks, &pool));
            const auto point = Take(SubmitOffscreenBatch(batch));
            Wait(host.device, point);
            const auto& draws = fixture.GetRecordedDraws();
            core::Require(draws.size() == firstDraw + 2,
                          "expected the composite and one overlay draw");
            const auto& scissor = draws.back().scissor;
            core::Require(scissor.x == 0 && scissor.y == 0 && scissor.width == 16 &&
                              scissor.height == 12,
                          "the renderer must scale and clamp the partial ImGui clip");
        }

        static void CheckWindowSettlement(GraphOverlay& overlay, rhi::Swapchain& swapchain,
                                          rhi::test::TestDevice& fixture)
        {
            auto& host = *overlay.m_Impl;
            fixture.RejectNextPresent();
            rhi::test::AllocationCounts counts;
            const auto outputValue = fixture.GetLastSubmittedValue() + 2;
            std::optional<rhi::PresentStatus> status;
            {
                rhi::test::AllocationCounter counter(fixture, outputValue, counts);
                status = overlay.RenderWindow(swapchain);
            }
            std::cout << "Sandbox Output Submission allocations before enqueue: "
                      << counts.beforeEnqueue
                      << ", after enqueue before Present: " << counts.afterEnqueue
                      << ", from Present entry: " << counts.afterPresentEntry << '\n';
            core::Require(!status && overlay.HasPendingWindowWork() && host.lastSubmission &&
                              host.lastSubmission->outputPoint.GetValue() == outputValue &&
                              counts.beforeEnqueue > 0 && counts.afterEnqueue == 0,
                          "present rejection must preserve the graph output");
            const auto outputPoint = host.lastSubmission->outputPoint.GetValue();
            const auto submits = fixture.GetSubmitAttempts();
            const auto presents = fixture.GetPresentAttempts();
            fixture.RejectNextPresent();
            core::Require(!overlay.RenderWindow(swapchain) && overlay.HasPendingWindowWork() &&
                              fixture.GetSubmitAttempts() == submits &&
                              fixture.GetPresentAttempts() == presents + 1,
                          "pending graph output must retry once without rendering another frame");
            core::Require(overlay.SettleWindow(swapchain) == rhi::PresentStatus::Presented &&
                              !overlay.HasPendingWindowWork() &&
                              fixture.GetSubmitAttempts() == submits &&
                              host.lastSubmission->outputPoint.GetValue() == outputPoint,
                          "closing must finish the original graph presentation");

#if ORIGO_SANDBOX_PROFILING
            host.profile = std::make_unique<SandboxProfile>(host.device, false);
            host.profile->ToggleRecording();
#endif
            fixture.RejectSubmitAfter(1);
            bool outputRejected = false;
            try
            {
                static_cast<void>(overlay.RenderWindow(swapchain));
            }
            catch (const std::runtime_error& error)
            {
                outputRejected =
                    std::string_view(error.what()).find("not enqueued") != std::string_view::npos;
            }
            core::Require(outputRejected && host.windowBatch && host.windowVertices &&
                              host.lastSubmission->outputPoint.GetValue() == outputPoint,
                          "failed graph submission must retain its batch and overlay vertex lease");
            const auto scenePoint = fixture.GetLastSubmittedValue();
#if ORIGO_SANDBOX_PROFILING
            const auto* failed = host.profile->LastOperation();
            core::Require(failed && !failed->valid && failed->sceneGraph.id.point == scenePoint &&
                              !failed->outputGraph.id.point && !failed->producerPoint &&
                              failed->presentation == profiling::Presentation::NoOutput &&
                              host.profile->Pending(),
                          "Rejected output lost the independent graph or invented a submission");
#endif
            fixture.RejectNextSubmit();
            core::Require(!overlay.SettleWindow(swapchain) && host.windowBatch &&
                              host.windowVertices && fixture.GetLastSubmittedValue() == scenePoint,
                          "rejected graph cancellation must keep the original batch and lease");
            core::Require(
                !overlay.SettleWindow(swapchain) && overlay.HasPendingWindowWork() &&
                    !host.windowBatch && !host.windowVertices &&
                    fixture.GetLastSubmittedValue() == scenePoint + 1,
                "the return must submit once and then hold the cleanup image for present");
            fixture.RejectNextPresent();
            core::Require(!overlay.SettleWindow(swapchain) && overlay.HasPendingWindowWork(),
                          "rejected graph cleanup presentation lost its image");
            core::Require(overlay.SettleWindow(swapchain) == rhi::PresentStatus::Presented &&
                              !overlay.HasPendingWindowWork() &&
                              fixture.GetLastSubmittedValue() == scenePoint + 1 &&
                              host.lastSubmission->outputPoint.GetValue() == outputPoint,
                          "cleanup presentation must keep the previous successful output record");
#if ORIGO_SANDBOX_PROFILING
            fixture.Complete(*host.lastWindowUse);
            host.profile->Close();
            core::Require(!host.profile->Pending() && !failed->Pending() &&
                              failed->sceneGraph.state == profiling::Availability::Available &&
                              !failed->outputGraph.id.point,
                          "Cleanup did not settle only the independent admission");
            host.profile.reset();
#endif
        }

#if ORIGO_SANDBOX_PROFILING
        static void CheckProfileAbort(GraphOverlay& overlay, rhi::Swapchain& swapchain,
                                      rhi::test::TestDevice& fixture)
        {
            auto& host = *overlay.m_Impl;
            host.profile = std::make_unique<SandboxProfile>(host.device, false);
            auto& profile = *host.profile;
            profile.ToggleRecording();
            for (bool acquired : {false, true})
            {
                if (acquired)
                {
                    fixture.FailNextBegin(1); // Only the output list, after the independent graph.
                }
                else
                {
                    fixture.FailNextAcquire();
                }
                const auto expected = fixture.GetLastSubmittedValue() + 1;
                bool failed = false;
                try
                {
                    static_cast<void>(overlay.RenderWindow(swapchain));
                }
                catch (const std::runtime_error& error)
                {
                    failed = std::string_view(error.what())
                                 .find(acquired ? "fake begin" : "fake acquire") !=
                             std::string_view::npos;
                }
                const auto* row = profile.LastOperation();
                core::Require(failed && row && !row->valid && row->scopeCount &&
                                  row->sceneGraph.id.point == expected &&
                                  !row->outputGraph.id.point && row->Pending() &&
                                  overlay.HasPendingWindowWork() == acquired,
                              "Aborted frame did not close the original independent operation");
                for (int i = 0; i < 2 && overlay.HasPendingWindowWork(); ++i)
                {
                    static_cast<void>(overlay.SettleWindow(swapchain));
                }
                fixture.Complete(*host.lastWindowUse);
                profile.Boundary();
                core::Require(!overlay.HasPendingWindowWork() && !profile.Pending() &&
                                  !row->Pending() &&
                                  row->sceneGraph.state == profiling::Availability::Available &&
                                  row->presentation == profiling::Presentation::NoOutput,
                              "Window cleanup stranded or reassigned the failed attempt");
            }
            profile.Close();
            host.profile.reset();
        }

        static void CheckProfileSettlement(GraphOverlay& overlay, rhi::Swapchain& swapchain,
                                           rhi::test::TestDevice& fixture, bool diagnostics)
        {
            auto& host = *overlay.m_Impl;
            host.profile = std::make_unique<SandboxProfile>(host.device, diagnostics);
            auto& profile = *host.profile;
            profile.ToggleRecording();
            fixture.RejectNextPresent();
            rhi::test::AllocationCounts counts;
            const auto outputValue = fixture.GetLastSubmittedValue() + 2;
            {
                rhi::test::AllocationCounter counter(fixture, outputValue, counts);
                core::Require(!overlay.RenderWindow(swapchain), "Expected a presentation retry");
            }
            const auto* row = profile.LastOperation();
            core::Require(row && row->presentation == profiling::Presentation::Pending &&
                              row->outputGraph.id.point == outputValue && counts.beforeEnqueue &&
                              !counts.afterEnqueue,
                          "Profiling allocated between output submission and Present");
            core::Require(row->counterCount == 2 &&
                              row->counters[0].definition != row->counters[1].definition &&
                              row->counters[0].scope == profiling::kNoScope &&
                              row->counters[1].scope == profiling::kNoScope &&
                              std::get<uint64_t>(row->counters[0].value) == row->draws &&
                              std::get<uint64_t>(row->counters[1].value) > 0,
                          "Draw totals must be unique operation counters for pinning");
            fixture.FailNextPresent();
            bool failed = false;
            try
            {
                static_cast<void>(overlay.SettleWindow(swapchain));
            }
            catch (const std::runtime_error& error)
            {
                failed =
                    std::string_view(error.what()).find("fake present") != std::string_view::npos;
            }
            core::Require(
                failed && !overlay.HasPendingWindowWork() && row == profile.LastOperation() &&
                    row->presentation == profiling::Presentation::Failed && !row->Eligible(),
                "Present failure did not settle the original Sandbox output");
            fixture.Complete(host.lastSubmission->outputPoint);
            const auto start = host.startNs;
            profile.ToggleRecording();
            for (int i = 0; i < 2; ++i)
            {
                core::Require(overlay.RenderWindow(swapchain) == rhi::PresentStatus::Presented &&
                                  !profile.Pending() && !row->Pending() &&
                                  profile.LastOperation() == row && host.startNs == start,
                              "Stopping must drain existing work without starting a new clock");
            }
            profile.ToggleRecording();
            core::Require(overlay.RenderWindow(swapchain) == rhi::PresentStatus::Presented &&
                              profile.LastOperation() != row &&
                              profile.LastOperation()->host->startNs > start &&
                              !profile.LastOperation()->host->intervalNs,
                          "Resumed recording inherited the stopped interval");
            fixture.Complete(host.lastSubmission->outputPoint);
            profile.Close();
            host.profile.reset();
        }
#endif

        static int MenuContracts()
        {
            constexpr rhi::Extent2D extent{544, 336};
            // Include the compact profiler's history geometry in the overlay vertex stream.
            constexpr uint64_t kOverlayStorageBytes = 1024 * 1024;
            rhi::test::TestDevice fixture(kGraphOverlayBindings, true, kOverlayStorageBytes);
            auto& device = fixture.GetDevice();
            const auto optional = CheckCaseBindings("Triangle", kDrawTriangleBindings, {1, 1},
                                                    device.GetBindlessInfo());
            const auto disabled = CheckCaseBindings("Triangle", kDrawTriangleBindings,
                                                    kGraphOverlayBindings, std::nullopt);
            core::Require(
                optional && optional->message.find("does not support") != std::string::npos &&
                    disabled && disabled->message.find("not enabled") != std::string::npos,
                "optional case availability must report unsupported and disabled separately");
            const auto base =
                rhi::SelectAdapters(fixture.QueryWindowAdapters({8, 3}, std::nullopt));
            const auto menu =
                rhi::SelectAdapters(fixture.QueryWindowAdapters({8, 3}, kGraphOverlayBindings));
            core::Require(
                base.attempts.size() == 1 && menu.attempts.empty() &&
                    menu.candidates.front().rejectionReasons.front().find("descriptor capacity") !=
                        std::string::npos,
                "menu adapter selection must reject insufficient bindless capacity even with "
                "presentation");
            auto swapchain = fixture.MakeSwapchain(extent);
            {
                GraphOverlay overlay(device);
                auto& host = *overlay.m_Impl;
                core::Require(!host.lastSubmission &&
                                  overlay.RenderWindow(swapchain) == rhi::PresentStatus::Presented,
                              "first menu output was not submitted");
                const auto previous = *host.lastSubmission;
#if ORIGO_SANDBOX_PROFILING
                host.profile = std::make_unique<SandboxProfile>(device, false);
                host.profile->Toggle();
                host.profile->ToggleRecording();
#endif
                host.menu.requested = SandboxCase::Clear;
                for (const auto status :
                     {rhi::AcquireStatus::Timeout, rhi::AcquireStatus::OutOfDate})
                {
                    fixture.SkipNextAcquire(status);
                    const auto result = overlay.RenderWindow(swapchain);
                    const auto& record = *host.lastSubmission;
                    core::Require(
                        result == (status == rhi::AcquireStatus::Timeout
                                       ? std::nullopt
                                       : std::optional{rhi::PresentStatus::OutOfDate}) &&
                            host.menu.active == CaseColor::Red && !host.menu.firstRed &&
                            host.background->state.GetLastUse()->GetValue() ==
                                fixture.GetLastSubmittedValue() &&
                            host.lastWindowUse->GetValue() == fixture.GetLastSubmittedValue() &&
                            record.scenePoint.GetValue() == previous.scenePoint.GetValue() &&
                            record.outputPoint.GetValue() == previous.outputPoint.GetValue() &&
                            std::string_view(record.caseName) == "Graph diagnostics",
                        "a skipped acquisition must keep the prior output submission record "
                        "and only advance scene submission");
#if ORIGO_SANDBOX_PROFILING
                    const auto* row = host.profile->LastOperation();
                    core::Require(row && row->valid && row->Workload().starts_with("Clear") &&
                                      !row->scene && !row->sequence && row->color &&
                                      row->sceneGraph.id.point == fixture.GetLastSubmittedValue() &&
                                      !row->outputGraph.id.point && !row->producerPoint &&
                                      row->acquireSkip == (status == rhi::AcquireStatus::Timeout
                                                               ? profiling::AcquireSkip::Timeout
                                                               : profiling::AcquireSkip::OutOfDate),
                                  "Skipped acquire lost the independent graph or reused an output");
                    core::Require(row->counterCount == 1 &&
                                      row->counters[0].scope == profiling::kNoScope &&
                                      std::get<uint64_t>(row->counters[0].value) == 0,
                                  "Clear must publish zero independent draws and no output count");
#endif
                }
                const auto skipped = fixture.GetLastSubmittedValue();
                fixture.InvalidateNextPresent();
                core::Require(overlay.RenderWindow(swapchain) == rhi::PresentStatus::OutOfDate,
                              "expected an out-of-date present");
                const auto& record = *host.lastSubmission;
                core::Require(
                    std::string_view(record.caseName) == "Clear" &&
                        record.scenePoint.GetValue() == skipped + 1 &&
                        record.outputPoint.GetValue() == fixture.GetLastSubmittedValue() &&
                        record.outputPoint.GetValue() == skipped + 2 &&
                        record.graph.passes.size() == 2 &&
                        record.graph.passes[0].name == "Composite" &&
                        record.graph.passes[1].name == "Debug overlay" && record.run.point &&
                        record.run.point->GetValue() == record.outputPoint.GetValue() &&
                        !record.run.barriers.empty() &&
                        !record.graph.synchronization.barriers.empty() && !host.menu.firstRed,
                    "present failure must retain the new output record without starting the "
                    "red timer");
#if ORIGO_SANDBOX_PROFILING
                const auto* failed = host.profile->LastOperation();
                core::Require(failed &&
                                  failed->presentation == profiling::Presentation::OutOfDate &&
                                  failed->producerPoint == record.scenePoint.GetValue() &&
                                  failed->producerColor == failed->color &&
                                  failed->outputGraph.id.point == record.outputPoint.GetValue(),
                              "Out-of-date present lost its real producer or output");
#endif
                core::Require(overlay.RenderWindow(swapchain) == rhi::PresentStatus::Presented &&
                                  host.menu.firstRed.has_value(),
                              "first presented red frame must start the timer");
                const auto start = *host.menu.firstRed;
                core::Require(
                    host.menu.NextColor(start + std::chrono::milliseconds(999)) == CaseColor::Red &&
                        host.menu.NextColor(start + std::chrono::seconds(1)) == CaseColor::Cyan,
                    "clear transitions at one second from the first presented red");
                host.menu.requested = SandboxCase::Triangle;
                fixture.FailNextPipeline();
                core::Require(overlay.RenderWindow(swapchain) == rhi::PresentStatus::Presented &&
                                  host.trianglePipelineError &&
                                  std::holds_alternative<GraphicsShader>(host.triangleShader) &&
                                  std::string_view(host.lastSubmission->caseName) == "Clear" &&
                                  host.menu.firstRed == start,
                              "pipeline failure must preserve the current case and timer");
#if ORIGO_SANDBOX_PROFILING
                fixture.RejectNextPresent();
                core::Require(!overlay.RenderWindow(swapchain), "Expected a presentation retry");
                const auto* pending = host.profile->LastOperation();
                core::Require(
                    pending && pending->presentation == profiling::Presentation::Pending &&
                        overlay.SettleWindow(swapchain) == rhi::PresentStatus::Presented &&
                        host.profile->LastOperation() == pending &&
                        pending->presentation == profiling::Presentation::Presented,
                    "Retry did not settle the original operation");
                core::Require(host.profile->Pending(), "Expected in-flight GPU timestamps");
                fixture.Complete(host.lastSubmission->outputPoint);
                host.profile->Close();
                const auto* settled = host.profile->LastOperation();
                core::Require(!host.profile->Pending() && settled &&
                                  settled->sceneGraph.state == profiling::Availability::Available &&
                                  settled->outputGraph.state == profiling::Availability::Available,
                              "Last graph timings were not collected at shutdown");
                host.profile.reset();
                CheckProfileSettlement(overlay, swapchain, fixture, true);
                CheckProfileSettlement(overlay, swapchain, fixture, false);
                CheckProfileAbort(overlay, swapchain, fixture);
#endif
                host.menu.requested = SandboxCase::Diagnostics;
                host.menu.quadrants = true;
                CheckCaseDrawExtent(overlay, swapchain, fixture);
                core::Require(Take(swapchain.Rebuild({624, 368})) == rhi::RebuildStatus::Rebuilt,
                              "fixture swapchain was not resized");
                CheckCaseDrawExtent(overlay, swapchain, fixture);
                CheckOverlayClipping(host, fixture);
                CheckWindowSettlement(overlay, swapchain, fixture);
            }
            Check(std::move(swapchain).Shutdown());
            core::Require(!fixture.HasBackendViolations(),
                          "fake backend reported a lifetime violation");
            return 0;
        }

        static int Run(rhi::BackendKind backend, const std::optional<rhi::AdapterRequest>& adapter)
        {
            auto instance = Take(rhi::Instance::Create({.backend = backend}));
            const auto candidates =
                Take(instance.EnumerateAdapters({.bindless = kGraphOverlayBindings}));
            auto selection = rhi::SelectAdapters(candidates, adapter);
            if (selection.attempts.empty() && !adapter)
            {
                std::cout << "No adapter meets the graph overlay requirements.\n";
                return kNoAdapter;
            }
            auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
                selection, "graph overlay device", [&](const rhi::AdapterId& selected)
                { return instance.CreateDevice(selected, {.bindless = kGraphOverlayBindings}); }));
            std::cout << "Graph overlay adapter: " << device.GetAdapterInfo().name << '\n';
            {
                GraphOverlay overlay(device);
                rg::TransientPool pool(device);
                constexpr rhi::Extent2D extent{480, 320};
                const auto without = ReadOutput(*overlay.m_Impl, pool, extent, false);
                overlay.m_Impl->menu.showInspector = false;
                const auto hidden = ReadOutput(*overlay.m_Impl, pool, extent, true);
                overlay.m_Impl->menu.showInspector = true;
                const auto with = ReadOutput(*overlay.m_Impl, pool, extent, true);
                const auto expected = core::Bytes(kBackground);
                core::Require(without.size() ==
                                      size_t{extent.width} * extent.height * expected.size() &&
                                  hidden.size() == without.size() && with.size() == without.size(),
                              "overlay fixtures must produce tightly packed RGBA8 targets");
                size_t changed = 0;
                size_t titleText = 0;
                size_t graphText = 0;
                size_t hiddenGraphText = 0;
                for (uint32_t y = 0; y < extent.height; ++y)
                {
                    for (uint32_t x = 0; x < extent.width; ++x)
                    {
                        const auto offset = (size_t{y} * extent.width + x) * expected.size();
                        const auto baseline = std::span(without).subspan(offset, expected.size());
                        const auto actual = std::span(with).subspan(offset, expected.size());
                        core::Require(
                            std::ranges::equal(baseline, expected),
                            "compositing without the overlay must preserve the clear color");
                        if (!std::ranges::equal(actual, baseline))
                        {
                            core::Require(x >= kMenu.x && x < kMenu.x + kMenu.width &&
                                              y >= kMenu.y && y < kMenu.y + kMenu.height,
                                          "the overlay changed a pixel outside its menu");
                            ++changed;
                        }
                        if (x >= kMenu.x + 5 && x < kMenu.x + 96 && y >= kMenu.y &&
                            y < kMenu.y + 19 && std::to_integer<uint8_t>(actual[0]) > 180)
                        {
                            ++titleText;
                        }
                        if (x >= kMenu.x + 32 && x < kMenu.x + kMenu.width && y >= kMenu.y + 122 &&
                            y < kMenu.y + kMenu.height)
                        {
                            graphText += std::to_integer<uint8_t>(actual[0]) > 180;
                            hiddenGraphText += std::to_integer<uint8_t>(hidden[offset]) > 180;
                        }
                    }
                }
                core::Require(changed > 0 && titleText > 0 && graphText > 0 && hiddenGraphText == 0,
                              "the menu must draw inspector text only when the panel is visible");
                std::cout << "Graph overlay RGBA8 " << extent.width << 'x' << extent.height << ": "
                          << changed
                          << " menu pixels changed, all pixels outside the menu preserved\n";
            }
            Check(std::move(device).Shutdown());
            return static_cast<int>(ExitCode::Success);
        }
    };
}

int main(int argc, char** argv)
try
{
    using namespace origo;
    if (argc == 2 && std::string_view(argv[1]) == "--menu-contracts")
    {
        return sandbox::tests::GraphOverlayTestAccess::MenuContracts();
    }
    if (argc == 2 && (std::string_view(argv[1]) == "--offscreen-cancel-retry" ||
                      std::string_view(argv[1]) == "--offscreen-cancel-timeout"))
    {
        sandbox::tests::CheckOffscreenCancellation(std::string_view(argv[1]) ==
                                                   "--offscreen-cancel-timeout");
        return 0;
    }
    const std::string_view backend = argc >= 3 ? argv[2] : "";
    if ((argc != 3 && argc != 5) || std::string_view(argv[1]) != "--backend" ||
        (backend != "vulkan" && backend != "d3d12"))
    {
        std::cerr << "Usage: origo-sandbox-overlay-tests --backend vulkan|d3d12 [--adapter <id>]\n";
        return static_cast<int>(sandbox::ExitCode::InvalidArguments);
    }
    std::optional<rhi::AdapterRequest> adapter;
    if (argc == 5)
    {
        if (std::string_view(argv[3]) != "--adapter" ||
            !(adapter = rhi::ParseAdapterRequest(argv[4])))
        {
            std::cerr << "Expected --adapter followed by a valid adapter ID.\n";
            return static_cast<int>(sandbox::ExitCode::InvalidArguments);
        }
    }
    return sandbox::tests::GraphOverlayTestAccess::Run(
        backend == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12, adapter);
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return static_cast<int>(origo::sandbox::ExitCode::Failure);
}
