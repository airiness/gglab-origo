#include "../HubFrame.h"
#include "../HubSchedule.h"
#include "../HubUi.h"

#include <origo/app/ImGuiSession.h>
#include <origo/app/WindowSubmission.h>
#include <origo/core/Require.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>

#include <imgui.h>

namespace origo::hub
{
    namespace
    {
        using core::Require;
        namespace rg = rendergraph;

        HubFrame Draw(app::ImGuiSession& ui, const rhi::SwapchainInfo& target, bool empty)
        {
            ui.BeginFrame(target.extent);
            if (!empty)
            {
                Preferences preferences;
                HubUi panel(preferences, false);
                Require(!panel.Draw("Vulkan", "Test adapter", {}), "Hub auto-launched a window");
            }
            ImGui::Render();
            return BuildFrame(target, ui.GetRenderer(), *ImGui::GetDrawData());
        }

        void CheckGraph(const HubFrame& frame, bool empty)
        {
            const auto passes = frame.plan.GetPasses();
            Require(passes.size() == (empty ? 1 : 2) && passes[0].accesses.size() == 1,
                    "unexpected Hub pass count");
            const auto& background = passes[0].accesses.front();
            Require(background.output && background.attachment &&
                        background.attachment->load == rhi::AttachmentLoadOp::Clear &&
                        background.attachment->store == rhi::AttachmentStoreOp::Store,
                    "background must initialize and store the acquired image");
            auto final = *background.output;
            if (empty)
            {
                Require(!frame.overlay, "empty UI frame retained a draw pass");
            }
            else
            {
                Require(frame.overlay && frame.overlay->drawCount, "missing UI geometry");
                const auto& accesses = passes[1].accesses;
                const auto ui = std::ranges::find_if(accesses, [](const auto& access)
                                                     { return access.attachment.has_value(); });
                Require(ui != accesses.end() && ui->output && ui->input == final &&
                            ui->attachment->load == rhi::AttachmentLoadOp::Load,
                        "UI must load the background version");
                final = *ui->output;
            }
            const auto exports = frame.plan.GetExports();
            Require(exports.size() == 1 && exports.front().input == final &&
                        exports.front().use.usage == rg::Usage::Present,
                    "only the final color version may be presented");
        }

        void CheckFontCancellation(const std::vector<std::byte>& shader)
        {
            rhi::test::TestDevice fixture(kUiBindings, true);
            bool rejected = false;
            {
                app::ImGuiSession ui(fixture.GetDevice(), shader);
                fixture.RejectNextSubmit();
                try
                {
                    ui.UploadFont();
                }
                catch (const std::runtime_error&)
                {
                    rejected = true;
                }
            }
            Require(rejected && fixture.GetSubmitAttempts() == 1 &&
                        !fixture.HasBackendViolations() && !ImGui::GetCurrentContext(),
                    "rejected font upload must settle before releasing the renderer");
        }

        void CheckReturnFocus(const std::vector<std::byte>& shader)
        {
            rhi::test::TestDevice fixture(kUiBindings, true);
            app::ImGuiSession ui(fixture.GetDevice(), shader);
            ui.UploadFont();
            Preferences preferences;
            const Request restored{Choice::Fixture};
            preferences.saved.last = restored;
            HubUi panel(preferences, false);
            const LastRun last{restored, {.exitCode = 0}};
            const auto draw = [&]
            {
                ui.BeginFrame({864, 584});
                const auto request = panel.Draw("Vulkan", "Test adapter", last);
                ImGui::Render();
                return request;
            };
            Require(!draw() && !draw(), "returning to Hub must wait for input");
            ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
            Require(draw() == restored, "Enter must activate the restored selection");
        }

        struct PanelInput
        {
            std::string clipboard;
            rhi::test::TestDevice fixture{kUiBindings, true};
            app::ImGuiSession ui;
            HubUi panel;
            std::optional<LastRun> last;
            std::vector<Request> launches;

            PanelInput(const std::vector<std::byte>& shader, Preferences& preferences)
                : ui(fixture.GetDevice(), shader), panel(preferences, true)
            {
                ui.UploadFont();
                // Keep the test independent of the desktop and its clipboard contents.
                auto& platform = ImGui::GetPlatformIO();
                platform.Platform_ClipboardUserData = &clipboard;
                platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text)
                {
                    *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) =
                        text;
                };
                platform.Platform_GetClipboardTextFn = [](ImGuiContext*)
                {
                    return static_cast<std::string*>(
                               ImGui::GetPlatformIO().Platform_ClipboardUserData)
                        ->c_str();
                };
                // Paired clicks on the same row must not depend on machine speed.
                ImGui::GetIO().MouseDoubleClickTime = 60;
            }

            bool Visible(const char* name) const
            {
                const auto controls = panel.GetControls();
                return std::ranges::find(controls, name, &HubControl::name) != controls.end();
            }

            HubControl Control(const char* name) const
            {
                const auto controls = panel.GetControls();
                const auto found = std::ranges::find(controls, name, &HubControl::name);
                Require(found != controls.end(), std::string("Missing Hub control: ") + name);
                return *found;
            }

            void Draw()
            {
                ui.BeginFrame({864, 584});
                const auto request = panel.Draw("Vulkan", "Test adapter", last);
                ImGui::Render();
                if (request)
                {
                    launches.push_back(*request);
                }
            }

            void Click(const char* name)
            {
                auto& io = ImGui::GetIO();
                const auto item = Control(name);
                io.AddMousePosEvent((item.left + item.right) * 0.5f,
                                    (item.top + item.bottom) * 0.5f);
                io.AddMouseButtonEvent(0, true);
                Draw();
                io.AddMouseButtonEvent(0, false);
                Draw();
            }

            void Enter()
            {
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
                Draw();
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
                Draw();
            }
        };

        void CheckCopy(const std::vector<std::byte>& shader)
        {
            Preferences preferences;
            preferences.directory = "C:/Origo's lab/Debug";
            const Request shot{.choice = Choice::ReverseEdited, .diagnostics = true};
            preferences.saved.last = shot;
            preferences.warning = "Settings are read-only";
            PanelInput input(shader, preferences);
            input.last =
                LastRun{shot, {.exitCode = 1, .stage = "shader", .error = "Missing shader"}};
            const auto checkHiddenCapacity = [&]
            {
                Require(!input.Visible("work-auto") && !input.Visible("work-capacity"),
                        "capacity controls must be hidden when geometry work is disabled");
            };
            input.Draw();
            checkHiddenCapacity();
            input.Click("copy");
            const auto failure = input.Control("run-failure");
            const auto notice = input.Control("copy-notice");
            const auto warning = input.Control("settings-warning");
            Require(failure.left < failure.right && failure.right < notice.left &&
                        notice.right < warning.left,
                    "status messages overlap");
            const auto expected = MakeCommand(shot).CopyText(preferences.directory);
            Require(input.clipboard == expected,
                    "Copy did not receive the standalone launch command");
            input.Click("mesh");
            input.Click("copy");
            auto mesh = shot;
            mesh.mesh = true;
            Require(input.clipboard == MakeCommand(mesh).CopyText(preferences.directory),
                    "Mesh selection missing from Copy");
            input.Click("mesh");
            input.Click("work-statistics");
            input.Click("work-auto");
            input.Click("copy");
            Require(input.clipboard.find("'--geometry-work' '0'") != std::string::npos,
                    "explicit zero capacity was not copied");
            input.Click("work-detailed");
            input.Click("copy");
            Require(input.clipboard.find("'--geometry-work' 'detailed:0'") != std::string::npos,
                    "switching inspection lost the explicit capacity");
            input.Click("console");
            Require(!input.Visible("mesh"), "Mesh leaked into Console");
            input.Click("watch");
            input.Click("copy");
            Require(input.clipboard == MakeCommand({Choice::Watch}).CopyText(preferences.directory),
                    "Viewer options leaked into Console");
            input.Click("fixed-shot");
            input.Click("work-none");
            checkHiddenCapacity();
            input.Click("copy");
            Require(input.clipboard == expected,
                    "disabling inspection changed the original launch command");
            input.Click("work-detailed");
            input.Click("work-capacity");
            input.Enter();
            input.Click("copy");
            Require(input.clipboard.find("'--geometry-work' 'detailed:0'") != std::string::npos,
                    "re-enabling inspection lost the explicit capacity");
            Require(input.launches.empty(), "editing or copying launched a window");
        }

        void CheckUnavailable(const std::vector<std::byte>& shader)
        {
            Preferences preferences;
            preferences.saved.last =
                Request{.choice = Choice::Fixture, .work = WorkMode::Detailed, .workCapacity = 8};
            PanelInput input(shader, preferences);
            input.Draw();
            input.Draw();
            Require(!input.Visible("mesh"), "Mesh leaked into Fixture");
            input.Enter();
            input.Click("run");
            input.Click("copy");
            Require(input.Visible("unavailable") && !input.Visible("preview") &&
                        input.launches.empty() && input.clipboard.empty(),
                    "invalid work capacity was exported or launched");
            input.Click("fixed-shot");
            input.Click("mesh");
            input.Click("run");
            input.Click("copy");
            Require(input.Visible("unavailable") && input.launches.empty() &&
                        input.clipboard.empty(),
                    "Mesh silently accepted a conflicting work capacity");
            input.Click("mesh");
            input.Click("copy");
            input.Click("run");
            const Request shot{
                .choice = Choice::Overview, .work = WorkMode::Detailed, .workCapacity = 8};
            Require(input.Visible("preview") && input.launches == std::vector<Request>{shot} &&
                        input.clipboard == MakeCommand(shot, true).CopyText(preferences.directory),
                    "selecting a compatible shot did not restore the detailed request");
        }

        void CheckRecordingFailure(const std::vector<std::byte>& shader)
        {
            rhi::test::TestDevice fixture(kUiBindings, true, 4);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            {
                app::ImGuiSession ui(device, shader);
                HubOutput output(device, swapchain);
                ui.UploadFont();
                auto frame = Draw(ui, swapchain.GetInfo(), false);
                Require(!output.Acquire(), "could not acquire an image");
                bool failed = false;
                try
                {
                    static_cast<void>(output.Submit(frame));
                }
                catch (const std::runtime_error& error)
                {
                    failed = std::string_view(error.what()).starts_with("record output submission");
                }
                const bool pending = output.IsPending();
                const auto previous = fixture.GetLastSubmittedValue();
                const auto attempts = fixture.GetSubmitAttempts();
                fixture.RejectNextSubmit();
                Require(failed && pending && !output.Settle() && output.IsPending() &&
                            fixture.GetSubmitAttempts() == attempts + 1 &&
                            fixture.GetLastSubmittedValue() == previous &&
                            !fixture.GetPresentAttempts(),
                        "record failure lost the acquired image");
                Require(!output.Settle() && !output.IsPending() &&
                            fixture.GetSubmitAttempts() == attempts + 2 &&
                            fixture.GetLastSubmittedValue() == previous + 1 &&
                            fixture.GetPresentAttempts() == 1,
                        "return after failed recording must not publish output");
            }
            Require(!fixture.HasBackendViolations(), "unsafe cleanup after failed recording");
        }

        // Hub does not request execution records. Exercise that opt-in path directly.
        void CheckUnpublishedRuns(const std::vector<std::byte>& shader)
        {
            rhi::test::TestDevice fixture(kUiBindings, true);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            app::ImGuiSession ui(device, shader);
            ui.UploadFont();
            auto frame = Draw(ui, swapchain.GetInfo(), true);
            app::WindowSubmission output(device, swapchain, "Hub");
            const auto fail = [&]
            {
                Require(!output.Acquire(), "could not acquire a test image");
                rg::GraphRunRecord run;
                try
                {
                    static_cast<void>(
                        output.Submit(frame.plan, frame.imports, frame.callbacks, &run));
                }
                catch (const std::runtime_error& error)
                {
                    Require(
                        std::string_view(error.what()).starts_with("submit output submission") &&
                            !run.point,
                        "failed submission published a graph run");
                    return;
                }
                throw std::runtime_error("expected a failed submission");
            };
            fixture.RejectNextSubmit();
            fail();
            Require(output.HasPendingBatch() && !output.Settle() && !output.IsPending(),
                    "failed to return a rejected graph");
            fixture.FailNextSubmit(rhi::RhiErrorKind::ExecutionUnknown);
            fail();
            Require(!output.IsPending() && fixture.RetainsNativeDevice(),
                    "unknown graph execution escaped quarantine");
        }

        void CheckUnknownSubmission(const std::vector<std::byte>& shader)
        {
            constexpr auto fault = rhi::RhiErrorKind::ExecutionUnknown;
            rhi::test::TestDevice fixture(kUiBindings, true, 1024 * 1024);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            {
                app::ImGuiSession ui(device, shader);
                HubOutput output(device, swapchain);
                ui.UploadFont();
                auto frame = Draw(ui, swapchain.GetInfo(), false);
                Require(!output.Acquire(), "could not acquire the terminal test image");
                const auto submits = fixture.GetSubmitAttempts();
                fixture.FailNextSubmit(fault);
                bool failed = false;
                try
                {
                    static_cast<void>(output.Submit(frame));
                }
                catch (const std::runtime_error& error)
                {
                    failed =
                        std::string_view(error.what())
                            .starts_with(
                                "submit output submission: fake submit: terminal submission fault");
                }
                Require(
                    failed && !output.IsPending() && !output.Settle() &&
                        fixture.GetSubmitAttempts() == submits + 1 &&
                        !fixture.GetPresentAttempts() && fixture.RetainsNativeDevice(),
                    "unknown execution must quarantine the UI batch without returning the image");
            }
            const auto closed = std::move(swapchain).Shutdown();
            const auto shutdown = std::move(device).Shutdown();
            Require(closed && closed->kind == fault && shutdown && shutdown->kind == fault &&
                        fixture.RetainsNativeDevice() && !fixture.HasBackendViolations(),
                    "unknown execution was treated as safe to release during shutdown");
        }

        void CheckRebuildPolicy(const std::vector<std::byte>& shader)
        {
            rhi::test::TestDevice fixture(kUiBindings, true);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            app::ImGuiSession ui(device, shader);
            HubOutput output(device, swapchain);
            ui.UploadFont();
            const auto present = [&](rhi::PresentStatus expected)
            {
                auto frame = Draw(ui, swapchain.GetInfo(), true);
                Require(!output.Acquire(), "could not acquire a test image");
                const auto point = output.Submit(frame);
                Require(output.Settle() == expected, "lost the actual presentation status");
                fixture.Complete(point);
            };
            const auto rebuild = [&]
            {
                Require(output.NeedsRebuild(), "required rebuild suppressed");
                Require(std::get<rhi::RebuildStatus>(swapchain.Rebuild(
                            swapchain.GetInfo().extent)) == rhi::RebuildStatus::Rebuilt,
                        "swapchain rebuild failed");
                output.OnRebuilt();
                Require(!output.NeedsRebuild(), "rebuild did not settle");
            };

            fixture.MakeNextAcquireSuboptimal();
            present(rhi::PresentStatus::Presented);
            Require(std::get<rhi::RebuildStatus>(swapchain.Rebuild({0, 0})) ==
                        rhi::RebuildStatus::Deferred,
                    "zero extent should defer");
            rebuild();
            fixture.MakeNextAcquireSuboptimal();
            fixture.MakeNextPresentSuboptimal();
            present(rhi::PresentStatus::Suboptimal);
            Require(!output.NeedsRebuild(), "persistent suboptimal surface retried twice");

            fixture.SkipNextAcquire(rhi::AcquireStatus::OutOfDate);
            Require(output.Acquire() == rhi::AcquireStatus::OutOfDate, "lost out-of-date acquire");
            rebuild();
            fixture.MakeNextPresentSuboptimal();
            present(rhi::PresentStatus::Suboptimal);
            rebuild();
            fixture.InvalidateNextPresent();
            present(rhi::PresentStatus::OutOfDate);
            rebuild();
            fixture.MakeNextAcquireSuboptimal();
            present(rhi::PresentStatus::Presented);
            rebuild();
            output.RequestRebuild();
            rebuild();
            fixture.MakeNextPresentSuboptimal();
            present(rhi::PresentStatus::Suboptimal);
            Require(output.NeedsRebuild() && !fixture.HasBackendViolations(),
                    "restore did not reset the suboptimal retry");
        }

        void CheckSchedule()
        {
            using namespace std::chrono_literals;
            const app::FrameTime start{};
            HubSchedule schedule;
            schedule.Reset(start);
            Require(schedule.Plan(start, false).frameDue, "Hub delayed its first frame");
            schedule.OnFrameStarted(start);
            for (const auto elapsed : {3ms, 6ms, 9ms, 12ms})
            {
                const auto plan = schedule.Plan(start + elapsed, false);
                Require(!plan.frameDue && plan.wakeDeadline == start + 16'666'667ns &&
                            !schedule.CheckOutputDue(start + elapsed, false),
                        "Input triggered an early Hub frame or graphics query");
            }
            Require(schedule.CheckOutputDue(start + 1ms, true),
                    "Minimize did not start draining the previous output");

            // A rejected Present needs progress before the next frame. Input, minimize and
            // restore must neither consume its retry nor push it into the future.
            schedule.PollLater(start + 1ms);
            schedule.Reset(start + 2ms);
            for (const bool paused : {false, true})
            {
                const auto plan = schedule.Plan(start + 3ms, paused);
                Require(!plan.frameDue && plan.wakeDeadline == start + 6ms &&
                            !schedule.CheckOutputDue(start + 5ms, paused) &&
                            schedule.CheckOutputDue(start + 6ms, paused),
                        "Pending presentation followed the message pump");
            }
            schedule.PollLater(start + 6ms);
            Require(!schedule.CheckOutputDue(start + 10ms, true) &&
                        schedule.CheckOutputDue(start + 11ms, true),
                    "The previous graphics point lost its bounded recheck");
            schedule.OutputReady();
            Require(!schedule.Plan(start + 11ms, true).wakeDeadline &&
                        schedule.Plan(start + 11ms, false).frameDue,
                    "An idle Hub kept waking or blocked restore");

            schedule.RetryFrame(start + 11ms);
            Require(!schedule.Plan(start + 14ms, false).frameDue &&
                        schedule.Plan(start + 16ms, false).frameDue &&
                        !schedule.Plan(start + 14ms, true).wakeDeadline,
                    "Deferred rebuild spun, drifted or woke a minimized window");
            schedule.OnFrameStarted(start + 16ms);
            schedule.RetryFrame(start + 17ms);
            Require(!schedule.Plan(start + 22ms, false).frameDue &&
                        schedule.Plan(start + 33ms, false).frameDue,
                    "An acquire skip discarded the actual frame start");
            HubSchedule reentered;
            Require(reentered.Plan(start + 17ms, false).frameDue,
                    "Hub reentry inherited an earlier deadline");
        }

        void CheckWindow(const std::vector<std::byte>& shader)
        {
            // The expanded panel's non-indexed vertex stream can exceed the fake's 64 KiB.
            rhi::test::TestDevice fixture(kUiBindings, true, 1024 * 1024);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            try
            {
                app::ImGuiSession ui(device, shader);
                HubOutput output(device, swapchain);
                ui.UploadFont();
                const auto fontPoint = fixture.GetLastSubmittedValue();
                Require(fontPoint != 0, "font upload was not enqueued");
                auto empty = Draw(ui, swapchain.GetInfo(), true);
                CheckGraph(empty, true);
                fixture.SkipNextAcquire(rhi::AcquireStatus::NotReady);
                Require(output.Acquire() == rhi::AcquireStatus::NotReady && !output.IsPending(),
                        "acquire skip retained an image");
                const auto writes = fixture.GetWriteAttempts();
                const auto draws = fixture.GetRecordedDraws().size();
                auto frame = Draw(ui, swapchain.GetInfo(), false);
                CheckGraph(frame, false);
                const auto drawCount = frame.overlay->drawCount;
                const auto expectedDraws = draws + drawCount;
                Require(!output.Acquire(), "could not acquire an image");
                const auto point = output.Submit(frame);
                Require(point.GetValue() > fontPoint, "UI did not follow the font upload");
                const auto attempts = fixture.GetSubmitAttempts();
                fixture.RejectNextPresent();
                Require(!output.Settle() && output.IsPending(), "lost a rejected present");
                Require(output.Settle() == rhi::PresentStatus::Presented && !output.IsPending() &&
                            attempts == fixture.GetSubmitAttempts() &&
                            fixture.GetWriteAttempts() == writes + 1 &&
                            fixture.GetRecordedDraws().size() == expectedDraws,
                        "present retry must not resubmit the frame");
                fixture.Complete(point);

                // Collect the previous frame before counting the next frame's vertex buffer.
                Require(std::get<rhi::CompletionStatus>(device.GetGraphicsQueue().Query(point)) ==
                            rhi::CompletionStatus::Completed,
                        "previous UI frame did not complete");
                const auto buffers = fixture.GetObservationCounts().liveBuffers + 1;
                const auto presents = fixture.GetPresentAttempts();
                Require(!output.Acquire(), "could not acquire a second image");
                fixture.RejectNextSubmit();
                bool failed = false;
                try
                {
                    auto rejected = Draw(ui, swapchain.GetInfo(), false);
                    static_cast<void>(output.Submit(rejected));
                }
                catch (const std::runtime_error& error)
                {
                    failed = std::string_view(error.what()).starts_with("submit output submission");
                }
                const bool heldOnSubmit = failed && output.IsPending() &&
                                          fixture.GetLastSubmittedValue() == point.GetValue() &&
                                          fixture.GetObservationCounts().liveBuffers == buffers &&
                                          fixture.GetSubmitAttempts() == attempts + 1;
                fixture.RejectNextSubmit();
                const bool heldOnReturn = !output.Settle() && output.IsPending() &&
                                          fixture.GetObservationCounts().liveBuffers == buffers &&
                                          fixture.GetSubmitAttempts() == attempts + 2 &&
                                          fixture.GetLastSubmittedValue() == point.GetValue() &&
                                          fixture.GetPresentAttempts() == presents;
                fixture.RejectNextPresent();
                const bool returned = !output.Settle() && output.IsPending() &&
                                      fixture.GetSubmitAttempts() == attempts + 3 &&
                                      fixture.GetPresentAttempts() == presents + 1 &&
                                      fixture.GetLastSubmittedValue() == point.GetValue() + 1 &&
                                      fixture.GetObservationCounts().liveBuffers + 1 == buffers;
                Require(!output.Settle() && !output.IsPending() &&
                            fixture.GetSubmitAttempts() == attempts + 3 &&
                            fixture.GetPresentAttempts() == presents + 2 &&
                            fixture.GetWriteAttempts() == writes + 2 &&
                            fixture.GetRecordedDraws().size() == expectedDraws + drawCount,
                        "cleanup presentation retried the submission or published UI output");
                Require(heldOnSubmit, "lost a rejected UI batch or its vertices");
                Require(heldOnReturn, "lost the vertex lease or published a rejected cancellation");
                Require(returned,
                        "return did not release cancelled vertices or retain the present token");

                // A consumed return credential must not suppress the next real presentation.
                Require(!output.Acquire(), "acquire before failed cleanup presentation");
                fixture.FailNextPresent();
                bool presentFailed = false;
                try
                {
                    output.Settle();
                }
                catch (const std::runtime_error& error)
                {
                    presentFailed =
                        std::string_view(error.what()).starts_with("present output submission");
                }
                Require(presentFailed && !output.IsPending() && !output.Acquire(),
                        "Cleanup presentation failure left a pending image");
                const auto recovered = output.Submit(empty);
                Require(output.Settle() == rhi::PresentStatus::Presented,
                        "Previous return swallowed the next business presentation");
                fixture.Complete(recovered);
            }
            catch (const std::exception& error)
            {
                std::cerr << error.what() << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
            Require(!ImGui::GetCurrentContext() && !fixture.HasBackendViolations(),
                    "Hub leaked a context or released GPU objects too early");
        }
    }
}

int main(int argc, char** argv)
try
{
    using namespace origo;
    core::Require(argc == 2, "expected the ImGui shader path");
    const auto shader = app::ReadImGuiShader(argv[1], "Hub");
    hub::CheckFontCancellation(shader);
    hub::CheckReturnFocus(shader);
    hub::CheckCopy(shader);
    hub::CheckUnavailable(shader);
    hub::CheckRecordingFailure(shader);
    hub::CheckRebuildPolicy(shader);
    hub::CheckSchedule();
    hub::CheckWindow(shader);
    hub::CheckUnpublishedRuns(shader);
    hub::CheckUnknownSubmission(shader);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
