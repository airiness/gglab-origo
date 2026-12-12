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
            HubUi panel(preferences, false);
            const auto draw = [&]
            {
                ui.BeginFrame({864, 584});
                Require(!panel.Draw("Vulkan", "Test adapter", {}), "Copy must not launch a window");
                ImGui::Render();
            };
            draw();
            auto& io = ImGui::GetIO();
            io.AddMousePosEvent(315, 468);
            io.AddMouseButtonEvent(0, true);
            draw();
            io.AddMouseButtonEvent(0, false);
            draw();
            Require(clipboard ==
                        MakeCommand(preferences.saved.last).PowerShell(preferences.directory),
                    "Copy did not receive the standalone launch command");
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
                output.Settle();
                Require(failed && pending && !output.IsPending(),
                        "record failure lost the acquired image");
            }
            Require(!fixture.HasBackendViolations(), "unsafe cleanup after failed recording");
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

                auto rejected = Draw(ui, swapchain.GetInfo(), false);
                Require(!output.Acquire(), "could not acquire a second image");
                fixture.RejectNextSubmit();
                bool failed = false;
                try
                {
                    static_cast<void>(output.Submit(rejected.plan, rejected.imports,
                                                    rejected.callbacks,
                                                    std::move(rejected.overlay)));
                }
                catch (const std::runtime_error& error)
                {
                    failed = std::string_view(error.what()).starts_with("submit output submission");
                }
                Require(failed && output.IsPending(), "lost a rejected UI batch");
                fixture.RejectNextSubmit();
                output.Settle();
                Require(output.IsPending(), "lost a rejected cancellation");
                output.Settle();
                Require(!output.IsPending(), "failed to settle the cancelled UI batch");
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
    hub::CheckWindow(shader);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
