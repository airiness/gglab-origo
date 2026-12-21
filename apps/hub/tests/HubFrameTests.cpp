#include "../HubFrame.h"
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
            preferences.saved.last.choice = Choice::Clear;
            HubUi panel(preferences, false);
            const LastRun last{preferences.saved.last, {.exitCode = 0}};
            const auto draw = [&]
            {
                ui.BeginFrame({864, 584});
                const auto request = panel.Draw("Vulkan", "Test adapter", last);
                ImGui::Render();
                return request;
            };
            Require(!draw() && !draw(), "returning to Hub must wait for input");
            ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
            Require(draw() == preferences.saved.last, "Enter must activate the restored selection");
        }

        void CheckCopy(const std::vector<std::byte>& shader)
        {
            std::string clipboard;
            rhi::test::TestDevice fixture(kUiBindings, true);
            app::ImGuiSession ui(fixture.GetDevice(), shader);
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
                return static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData)
                    ->c_str();
            };
            Preferences preferences;
            preferences.directory = "C:/Origo's lab/Debug";
            preferences.saved.last.choice = Choice::ReverseEdited;
            preferences.saved.last.diagnostics = true;
            preferences.warning = "Settings are read-only";
            const LastRun last{preferences.saved.last,
                               {.exitCode = 1, .stage = "shader", .error = "Missing shader"}};
            HubUi panel(preferences, true);
            const auto control = [&](const char* name)
            {
                const auto controls = panel.GetControls();
                const auto found = std::ranges::find(controls, name, &HubControl::name);
                Require(found != controls.end(), "Expected a visible Hub control");
                return *found;
            };
            const auto draw = [&]
            {
                ui.BeginFrame({864, 584});
                Require(!panel.Draw("Vulkan", "Test adapter", last),
                        "Copy must not launch a window");
                ImGui::Render();
            };
            const auto checkHiddenCapacity = [&]
            {
                const auto isCapacityControl = [](const HubControl& item)
                { return item.name == "work-auto" || item.name == "work-capacity"; };
                Require(std::ranges::none_of(panel.GetControls(), isCapacityControl),
                        "capacity controls must be hidden when geometry work is disabled");
            };
            draw();
            checkHiddenCapacity();
            auto& io = ImGui::GetIO();
            const auto click = [&](const char* name)
            {
                const auto item = control(name);
                io.AddMousePosEvent((item.left + item.right) * 0.5f,
                                    (item.top + item.bottom) * 0.5f);
                io.AddMouseButtonEvent(0, true);
                draw();
                io.AddMouseButtonEvent(0, false);
                draw();
            };
            click("copy");
            const auto failure = control("run-failure");
            const auto notice = control("copy-notice");
            const auto warning = control("settings-warning");
            Require(failure.left < failure.right && failure.right < notice.left &&
                        notice.right < warning.left,
                    "status messages overlap");
            Require(clipboard ==
                        MakeCommand(preferences.saved.last).CopyText(preferences.directory),
                    "Copy did not receive the standalone launch command");
            click("work-statistics");
            click("work-auto");
            click("copy");
            Require(clipboard.find("'--geometry-work' '0'") != std::string::npos,
                    "explicit zero capacity was not copied");
            click("work-detailed");
            click("copy");
            Require(clipboard.find("'--geometry-work' 'detailed:0'") != std::string::npos,
                    "switching inspection lost the explicit capacity");
            click("clear");
            click("copy");
            Require(clipboard.find("--geometry-work") == std::string::npos,
                    "Viewer options leaked into Sandbox");
            click("fixed-shot");
            click("work-none");
            checkHiddenCapacity();
            click("copy");
            Require(clipboard ==
                        MakeCommand(preferences.saved.last).CopyText(preferences.directory),
                    "disabling inspection changed the original launch command");
            click("work-detailed");
            control("work-capacity");
            click("copy");
            Require(clipboard.find("'--geometry-work' 'detailed:0'") != std::string::npos,
                    "re-enabling inspection lost the explicit capacity");
        }

        void CheckRecordingFailure(const std::vector<std::byte>& shader)
        {
            rhi::test::TestDevice fixture(kUiBindings, true, 4);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            {
                app::ImGuiSession ui(device, shader);
                app::WindowSubmission output(device, swapchain, "Hub");
                ui.UploadFont();
                auto frame = Draw(ui, swapchain.GetInfo(), false);
                Require(!output.Acquire(), "could not acquire an image");
                bool failed = false;
                try
                {
                    static_cast<void>(output.Submit(frame.plan, frame.imports, frame.callbacks,
                                                    std::move(frame.overlay)));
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

        void CheckUnknownSubmission(const std::vector<std::byte>& shader)
        {
            constexpr auto fault = rhi::RhiErrorKind::ExecutionUnknown;
            rhi::test::TestDevice fixture(kUiBindings, true, 1024 * 1024);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            {
                app::ImGuiSession ui(device, shader);
                app::WindowSubmission output(device, swapchain, "Hub");
                ui.UploadFont();
                auto frame = Draw(ui, swapchain.GetInfo(), false);
                Require(!output.Acquire(), "could not acquire the terminal test image");
                const auto submits = fixture.GetSubmitAttempts();
                rg::GraphRunRecord run;
                fixture.FailNextSubmit(fault);
                bool failed = false;
                try
                {
                    static_cast<void>(output.Submit(frame.plan, frame.imports, frame.callbacks,
                                                    std::move(frame.overlay), &run));
                }
                catch (const std::runtime_error& error)
                {
                    failed =
                        std::string_view(error.what())
                            .starts_with(
                                "submit output submission: fake submit: terminal submission fault");
                }
                Require(
                    failed && !output.IsPending() && !output.Settle() && !run.point &&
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
            app::WindowSubmission output(device, swapchain, "Hub");
            ui.UploadFont();
            const auto present = [&](rhi::PresentStatus expected)
            {
                auto frame = Draw(ui, swapchain.GetInfo(), true);
                Require(!output.Acquire(), "could not acquire a test image");
                const auto point = output.Submit(frame.plan, frame.imports, frame.callbacks,
                                                 std::move(frame.overlay));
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

        void CheckWindow(const std::vector<std::byte>& shader)
        {
            // The expanded panel's non-indexed vertex stream can exceed the fake's 64 KiB.
            rhi::test::TestDevice fixture(kUiBindings, true, 1024 * 1024);
            auto& device = fixture.GetDevice();
            auto swapchain = fixture.MakeSwapchain({864, 584});
            try
            {
                app::ImGuiSession ui(device, shader);
                app::WindowSubmission output(device, swapchain, "Hub");
                ui.UploadFont();
                const auto fontPoint = fixture.GetLastSubmittedValue();
                Require(fontPoint != 0, "font upload was not enqueued");
                auto empty = Draw(ui, swapchain.GetInfo(), true);
                CheckGraph(empty, true);
                fixture.SkipNextAcquire(rhi::AcquireStatus::NotReady);
                Require(output.Acquire() == rhi::AcquireStatus::NotReady && !output.IsPending(),
                        "acquire skip retained an image");
                auto frame = Draw(ui, swapchain.GetInfo(), false);
                CheckGraph(frame, false);
                Require(!output.Acquire(), "could not acquire an image");
                const auto point = output.Submit(frame.plan, frame.imports, frame.callbacks,
                                                 std::move(frame.overlay));
                Require(point.GetValue() > fontPoint, "UI did not follow the font upload");
                const auto attempts = fixture.GetSubmitAttempts();
                fixture.RejectNextPresent();
                Require(!output.Settle() && output.IsPending(), "lost a rejected present");
                Require(output.Settle() == rhi::PresentStatus::Presented && !output.IsPending() &&
                            attempts == fixture.GetSubmitAttempts(),
                        "present retry must not resubmit the frame");
                fixture.Complete(point);

                // Collect the previous frame before counting the next frame's vertex buffer.
                Require(std::get<rhi::CompletionStatus>(device.GetGraphicsQueue().Query(point)) ==
                            rhi::CompletionStatus::Completed,
                        "previous UI frame did not complete");
                auto rejected = Draw(ui, swapchain.GetInfo(), false);
                const auto buffers = fixture.GetObservationCounts().liveBuffers;
                const auto presents = fixture.GetPresentAttempts();
                rg::GraphRunRecord run;
                Require(!output.Acquire(), "could not acquire a second image");
                fixture.RejectNextSubmit();
                bool failed = false;
                try
                {
                    static_cast<void>(output.Submit(rejected.plan, rejected.imports,
                                                    rejected.callbacks, std::move(rejected.overlay),
                                                    &run));
                }
                catch (const std::runtime_error& error)
                {
                    failed = std::string_view(error.what()).starts_with("submit output submission");
                }
                const bool heldOnSubmit = failed && output.IsPending() && !run.point &&
                                          fixture.GetObservationCounts().liveBuffers == buffers &&
                                          fixture.GetSubmitAttempts() == attempts + 1;
                fixture.RejectNextSubmit();
                const bool heldOnReturn = !output.Settle() && output.IsPending() && !run.point &&
                                          fixture.GetObservationCounts().liveBuffers == buffers &&
                                          fixture.GetSubmitAttempts() == attempts + 2 &&
                                          fixture.GetLastSubmittedValue() == point.GetValue() &&
                                          fixture.GetPresentAttempts() == presents;
                fixture.RejectNextPresent();
                const bool returned = !output.Settle() && output.IsPending() && !run.point &&
                                      fixture.GetSubmitAttempts() == attempts + 3 &&
                                      fixture.GetPresentAttempts() == presents + 1 &&
                                      fixture.GetLastSubmittedValue() == point.GetValue() + 1 &&
                                      fixture.GetObservationCounts().liveBuffers + 1 == buffers;
                Require(!output.Settle() && !output.IsPending() && !run.point &&
                            fixture.GetSubmitAttempts() == attempts + 3 &&
                            fixture.GetPresentAttempts() == presents + 2,
                        "cleanup presentation retried the submission or published UI output");
                Require(heldOnSubmit, "lost a rejected UI batch or its vertices");
                Require(heldOnReturn, "lost the vertex lease or published a rejected cancellation");
                Require(returned,
                        "return did not release cancelled vertices or retain the present token");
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
    hub::CheckRecordingFailure(shader);
    hub::CheckRebuildPolicy(shader);
    hub::CheckWindow(shader);
    hub::CheckUnknownSubmission(shader);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
