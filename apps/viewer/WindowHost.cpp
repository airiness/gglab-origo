#include "WindowHost.h"

#include <origo/viewer/OrbitCamera.h>
#include "SceneEditor.h"
#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#include <origo/viewer/ViewerScene.h>
#include "WindowCameraInput.h"
#include "WindowConditions.h"
#include "WindowDiagnostics.h"
#include "WindowOutput.h"
#include "WindowSchedule.h"
#if ORIGO_VIEWER_LIVE
#include "LiveCapture.h"
#endif
#if ORIGO_VIEWER_CAPTURE
#include "Investigation.h"
#include "WindowCapture.h"
#endif
#if ORIGO_VIEWER_PROFILING
#include "WindowProfile.h"
#include "WindowTiming.h"
#endif

#include <origo/app/ImGuiSession.h>
#include <origo/core/Require.h>
#include <origo/devtools/GraphInspector.h>
#include <origo/rhi/RhiError.h>

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cstdlib>
#include <format>
#include <iostream>
#include <stdexcept>
#include <thread>

#include <imgui.h>

namespace origo::viewer
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using Json = nlohmann::json;
        constexpr platform::ClientExtent kInitialExtent{1000, 780};
        // Leave space beside the courtyard for the interactive property panel.
        constexpr glm::vec3 kPanelTargetOffset{-4.0f, 0, 0};
        constexpr auto kShutdownBudget = std::chrono::seconds(5);
        constexpr auto kShutdownPollInterval = std::chrono::milliseconds(5);

        [[noreturn]] void ExitWithUnsettledWork(const char* operation)
        {
            std::cerr << "Viewer shutdown timed out: " << operation << std::endl;
            // Preserve the owners of unresolved batches and image credentials until process exit.
            std::_Exit(EXIT_FAILURE);
        }

        ViewerScene CreateWindowScene(const ViewOptions& options)
        {
            if (!options.courtyard)
            {
                return ViewerScene::CreateRasterFixture();
            }
            return options.shot ? ViewerScene::CreateCourtyardForShot(*options.shot)
                                : ViewerScene::CreateCourtyard(options.animationTime.value_or(0));
        }

        // A failed creation has no actual mode. A failed rebuild must not publish a new one.
        struct WindowPresentation
        {
            WindowConditions conditions;
            const Json& deviceInfo;
            app::RunResult& result;
            bool diagnostics;

            [[noreturn]] void Fail(const std::string& reason) const
            {
                result.stage = conditions.surface.generation ? "swapchain rebuild" : "swapchain";
                if (diagnostics)
                {
                    Json record{{"event", "window-presentation-error"},
                                {"stage", result.stage},
                                {"backend", deviceInfo.at("backend")},
                                {"adapter", deviceInfo.at("adapter")},
                                {"vsyncRequested", conditions.VsyncName()},
                                {"error", reason}};
                    if (conditions.surface.generation)
                    {
                        record["lastAccepted"] = DescribeWindowConditions(conditions);
                    }
                    Emit(record);
                }
                throw std::runtime_error(std::format(
                    "{}: {} on {}, VSync {} (requested {}, last accepted generation {}): {}",
                    result.stage, result.backend, result.adapter, conditions.VsyncName(),
                    PresentModeName(conditions.RequestedMode()), conditions.surface.generation,
                    reason));
            }

            void Publish(const rhi::SwapchainInfo& info)
            {
                if (!conditions.AcceptSurface(info))
                {
                    Fail(std::format("unexpected swapchain generation {}: {}x{}, present mode {}",
                                     info.generation, info.extent.width, info.extent.height,
                                     PresentModeName(info.presentMode)));
                }
                if (diagnostics)
                {
                    auto record = DescribeWindowConditions(conditions);
                    record["event"] = "window-conditions";
                    record["backend"] = deviceInfo.at("backend");
                    record["adapter"] = deviceInfo.at("adapter");
                    Emit(record);
                }
            }
        };

        class Host
        {
        public:
            Host(app::Window& window, rhi::Device& device, rhi::Swapchain& swapchain,
                 const render::SceneShaderArtifacts& shaders, std::span<const std::byte> imgui,
                 const ViewOptions& options, WindowPresentation& presentation)
                : m_Window(window), m_Device(device), m_Swapchain(swapchain),
#if ORIGO_VIEWER_CAPTURE
                  m_OnceAt(options.captureWorkOnce),
                  m_Capture(options.captureSubmissions
                                ? std::make_unique<WindowCapture>(device.GetGraphicsQueue())
                                : nullptr),
#endif
                  m_Output(device, swapchain,
                           [this](const auto& output) { OnOutputSettled(output); }),
                  m_Diagnostics(options.diagnostics), m_Presentation(presentation),
                  m_Shot(options.shot),
                  m_Ui(m_Shot ? nullptr : std::make_unique<app::ImGuiSession>(device, imgui)),
                  m_Scene(CreateWindowScene(options)),
                  m_Camera(options.shot        ? OrbitCamera::ForCourtyardShot(*options.shot)
                           : options.courtyard ? OrbitCamera::ForCourtyardShot(
                                                     CourtyardShot::Overview, kPanelTargetOffset)
                                               : OrbitCamera{}),
                  m_Editor(m_Scene, m_Diagnostics),
                  m_Session(Take(render::SceneSession::Create(device, m_Scene.GetScene(), shaders,
                                                              kViewerGeometryStorageBytes,
                                                              options.work.Budget()))),
#if ORIGO_VIEWER_PROFILING
                  m_Profiler(device, m_Scene.GetScene(), options, presentation.deviceInfo,
#if ORIGO_VIEWER_CAPTURE
                             presentation.conditions, m_Capture.get()),
#else
                             presentation.conditions),
#endif
#endif
                  m_Work(options.work.request), m_WorkEnabled(m_Work.has_value()),
                  m_History(device.GetGraphicsQueue(), m_Diagnostics),
                  m_Schedule(presentation.conditions.pacing, options.work.pollInterval.value_or(1)),
                  m_RequestProbe(!options.shot),
                  m_Inspect(options.diagnostics && options.shot.has_value()),
                  m_Selection(options.selection),
                  m_PlayAnimation(options.courtyard && !options.animationTime && !options.shot)
            {
#if ORIGO_VIEWER_CAPTURE
                const auto maps = options.courtyard ? kCourtyardMapCapacity : kFixtureMapCapacity;
                if (m_Capture && !m_Shot)
                {
                    m_Investigation.emplace(*m_Capture, m_Diagnostics, maps);
                }
                m_Output.SetCapture(m_Capture.get());
                m_History.SetCapture(m_Capture.get());
#if ORIGO_VIEWER_LIVE
                if (options.captureLive)
                {
                    m_Live.emplace(m_Capture->History(),
                                   presentation.deviceInfo.at("backend").get<std::string>(),
                                   options.captureLiveWork, options.captureLiveExport ? maps : 0);
                    Emit({{"event", "live-capture"}, {"endpoint", m_Live->Endpoint()}});
                }
#endif
#endif
            }

            void Run()
            {
                std::exception_ptr failure;
                try
                {
                    if (m_Ui)
                    {
                        m_Ui->UploadFont();
                    }
                    m_Window.Show();
                    m_Schedule.Reset(Clock::now());
                    while (Pump())
                    {
                        Tick();
#if ORIGO_VIEWER_LIVE
                        // Publish after the last poll, including a tick that puts the host
                        // to sleep. A queued measurement starts on the next operation.
                        if (m_Live)
                        {
                            const bool restricted = InvestigationLocked();
                            m_Live->Publish(m_Capture->History(), restricted,
                                            m_Investigation->Shared());
                            m_Live->Advance(*m_Capture, restricted, !m_OnceAt);
                        }
#endif
#if ORIGO_VIEWER_PROFILING
                        if (m_Profiler.DisplayDone())
                        {
                            break;
                        }
#endif
                        const auto next = Plan(Clock::now());
                        const auto timeout = app::EventWaitTimeout(Clock::now(), next.wakeDeadline);
                        if (timeout == Clock::duration::zero())
                        {
                            continue;
                        }
#if ORIGO_VIEWER_PROFILING
                        m_Timing.WaitForEvents([&] { m_Window.WaitForEventsWithTimeout(timeout); });
#else
                        m_Window.WaitForEventsWithTimeout(timeout);
#endif
                    }
                }
                catch (...)
                {
                    failure = std::current_exception();
#if ORIGO_VIEWER_PROFILING
                    // A scene can already be queued when output recording or reporting fails.
                    m_Profiler.FinishAttempt(profiling::Presentation::Failed);
#endif
                }
#if ORIGO_VIEWER_LIVE
                // Withdraw access before draining submissions, including exceptional shutdown.
                if (m_Live)
                {
                    m_Live->Revoke();
                    m_Live->Advance(*m_Capture, true, false);
                }
                m_Live.reset();
#endif
                Close(failure);
#if ORIGO_VIEWER_CAPTURE
                ReportCapture(true);
#endif
                if (failure)
                {
                    std::rethrow_exception(failure);
                }
#if ORIGO_VIEWER_PROFILING
                m_Profiler.ReportDisplay();
#endif
            }

        private:
            bool Pump()
            {
                for (const auto& event : m_Window.PumpEvents())
                {
                    if (std::holds_alternative<platform::WindowCloseRequested>(event) ||
                        std::holds_alternative<platform::WindowThreadQuit>(event))
                    {
                        return false;
                    }
                    if (std::holds_alternative<platform::WindowMinimized>(event))
                    {
                        // The same pump can also contain the restore.
                        m_SawMinimize = true;
                        m_CameraInput.Invalidate();
                    }
                    if (!m_Shot && !RouteCamera(event))
                    {
                        app::FeedImGuiInput(ImGui::GetIO(), event);
                    }
                }
                return true;
            }

            bool CanStartCamera(glm::vec2 point) const
            {
                const auto client = m_Window.GetClientExtent();
                const auto& surface = m_Presentation.conditions.surface;
                const bool overPanel = point.x >= m_PanelMin.x && point.x < m_PanelMax.x &&
                                       point.y >= m_PanelMin.y && point.y < m_PanelMax.y;
                // Route using the event position, not the previous ImGui frame's hover state.
                return !overPanel && !m_UiButtons && client.width == surface.extent.width &&
                       client.height == surface.extent.height &&
#if ORIGO_VIEWER_PROFILING
                       !m_Profiler.Panel().Contains(point.x, point.y) &&
#endif
                       !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
            }

            bool RouteCamera(const platform::WindowEvent& event)
            {
                const auto* focus = std::get_if<platform::FocusChanged>(&event);
                if ((focus && !focus->focused) ||
                    std::holds_alternative<platform::WindowMinimized>(event) ||
                    (std::holds_alternative<platform::PointerCaptureLost>(event) &&
                     (m_CameraInput.Drag() || m_UiButtons)))
                {
                    m_CameraInput.EndDrag();
                    m_UiButtons = 0;
#if ORIGO_VIEWER_PROFILING
                    m_Profiler.Panel().CancelInput();
#endif
                    auto& io = ImGui::GetIO();
                    io.ClearEventsQueue();
                    io.ClearInputKeys();
                    io.ClearInputMouse();
                }
                if (const auto* button = std::get_if<platform::PointerButtonChanged>(&event))
                {
                    const auto mask = 1u << static_cast<unsigned>(button->button);
                    if (const auto drag = m_CameraInput.Drag())
                    {
                        if (!button->pressed && button->button == *drag)
                        {
                            m_CameraInput.EndDrag();
                        }
                        return true;
                    }
                    const glm::vec2 point{button->x, button->y};
                    if (button->pressed && CanStartCamera(point) &&
                        m_CameraInput.BeginDrag(button->button, point))
                    {
#if ORIGO_VIEWER_PROFILING
                        m_Profiler.Panel().CancelInput();
#endif
                        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                        return true;
                    }
                    m_UiButtons = button->pressed ? m_UiButtons | mask : m_UiButtons & ~mask;
                }
                if (const auto* moved = std::get_if<platform::PointerMoved>(&event);
                    moved && m_CameraInput.Move(m_Camera, {moved->x, moved->y}))
                {
                    return true;
                }
                if (m_CameraInput.Drag() &&
                    std::holds_alternative<platform::PointerScrolled>(event))
                {
                    return true;
                }
                if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event);
                    wheel && wheel->deltaY != 0 && CanStartCamera({wheel->x, wheel->y}))
                {
                    return m_CameraInput.Zoom(m_Camera, {wheel->x, wheel->y}, wheel->deltaY);
                }
                return false;
            }

            [[nodiscard]] bool Drawable() const
            {
                return !m_Minimized && !m_Cancelling && !m_Output.IsPending();
            }

            [[nodiscard]] app::FramePlan Plan(app::FrameTime now) const
            {
                std::optional<app::FrameTime> cutoff;
#if ORIGO_VIEWER_PROFILING
                cutoff = m_Profiler.Deadline();
#endif
#if ORIGO_VIEWER_LIVE
                if (m_Live && m_Live->Jobs())
                {
                    if (const auto ms = m_Live->Jobs()->DeadlineMs())
                    {
                        const app::FrameTime expiry{std::chrono::milliseconds{ms}};
                        if (!cutoff || expiry < *cutoff)
                        {
                            cutoff = expiry;
                        }
                    }
                }
#endif
                return m_Schedule.Plan(now, Drawable(), cutoff);
            }

            [[nodiscard]] bool MeasurementLocked() const
            {
#if ORIGO_VIEWER_PROFILING
                return m_Profiler.Measuring();
#else
                return false;
#endif
            }

#if ORIGO_VIEWER_CAPTURE
            [[nodiscard]] bool InvestigationLocked() const
            {
#if ORIGO_VIEWER_PROFILING
                return MeasurementLocked() || m_Profiler.MeasurementStarting();
#else
                return false;
#endif
            }

            void ReportCapture(bool closing)
            {
                if (m_Capture)
                {
#if ORIGO_VIEWER_PROFILING
                    if (auto* recorder = m_Profiler.Recorder())
                    {
                        m_Capture->SyncProfile(recorder->Records());
                    }
#endif
                    if (closing && m_OnceAt)
                    {
                        Emit({{"event", "work-once"},
                              {"run", m_Capture->Ids().Run()},
                              {"decision", "not-reached"},
                              {"remainingAttempts", m_OnceAt}});
                    }
                    m_Capture->Report(closing);
                    if (m_Investigation)
                    {
                        m_Investigation->FlushFiles(InvestigationLocked());
                    }
                }
            }
#endif

            void Tick()
            {
#if ORIGO_VIEWER_CAPTURE
                ReportCapture(false);
#endif
#if ORIGO_VIEWER_LIVE
                if (m_Live)
                {
                    m_Live->Advance(*m_Capture, MeasurementLocked(), !m_OnceAt);
                }
#endif
                const auto extent = m_Window.GetClientExtent();
                const rhi::Extent2D client{extent.width, extent.height};
                const bool minimized = !client.width || !client.height;
                const bool interrupted = m_SawMinimize || minimized != m_Minimized;
                m_SawMinimize = false;
                if (interrupted)
                {
                    m_Output.RequestRebuild();
                    m_LastAnimationTick.reset();
                    if (!minimized)
                    {
                        m_Schedule.Reset(Clock::now());
                    }
                    if (minimized != m_Minimized && m_Diagnostics)
                    {
                        Emit({{"event", minimized ? "minimized" : "restored"}});
                    }
                    m_Minimized = minimized;
                }

#if ORIGO_VIEWER_PROFILING
                // Seal an expired measurement before a poll can deliver late results.
                const auto& conditions = m_Presentation.conditions;
                m_Profiler.Prepare(conditions, m_WorkEnabled,
                                   m_MeasurementSurface.Changed(client, conditions.surface,
                                                                m_Output.NeedsRebuild()));
                const auto* profile = m_Profiler.Recorder();
                m_Timing.Enable(profile && profile->Enabled());
#endif
                const auto preflight = m_Schedule.Prepare(
                    Clock::now(), Drawable(), interrupted, [this] { return FrameSlotReady(); },
                    [this](bool defer, bool pollDue) { Maintain(defer, pollDue); });
                if (preflight == WindowSchedule::Preflight::Idle)
                {
                    return;
                }
                if (preflight == WindowSchedule::Preflight::Ready && Plan(Clock::now()).frameDue)
                {
                    TryRenderFrame(client);
                }

                // A submission after Poll can add work. Continuous drawing normally collects
                // at the next preflight, except when a measurement awaits its last deliveries.
                bool needsPoll = !Drawable() || m_Schedule.Retrying();
#if ORIGO_VIEWER_PROFILING
                needsPoll |= m_Profiler.Collecting();
                m_Settling |= m_Profiler.Pending();
                if (m_Minimized && m_Diagnostics && profile && !m_Settling && !m_Output.IsPending())
                {
                    Emit({{"event", "profile-idle"},
                          {"pending", profile->Pending()},
                          {"workPending", m_History.PendingCount()}});
                }
#endif
                m_Schedule.SchedulePoll(Clock::now(),
                                        needsPoll && (m_Settling || m_Output.IsPending()));
            }

            bool FrameSlotReady()
            {
                const auto& point = m_FramePoints[m_FrameSlot];
                if (!point)
                {
                    return true;
                }
                const auto query = [&]
                {
                    return Take(m_Device.GetGraphicsQueue().Query(*point)) ==
                           rhi::CompletionStatus::Completed;
                };
#if ORIGO_VIEWER_PROFILING
                const bool ready = m_Timing.FrameReady(query);
#else
                const bool ready = query();
#endif
                if (!ready)
                {
                    m_Schedule.RetryFrame(Clock::now());
                }
                return ready;
            }

            void Maintain(bool defer, bool pollDue)
            {
#if ORIGO_VIEWER_PROFILING
                auto* profile = m_Profiler.Recorder();
                if (profile && !defer)
                {
                    profile->BeforeWindowPoll();
                }
                const auto pending = m_Timing.Poll(
                    [&]
                    {
                        if (!defer)
                        {
                            return Poll();
                        }
                        // Defer only scene observations. Timestamp pages have a separate budget.
                        if (profile)
                        {
                            profile->Collect({}, m_Timing.ProfileDelivery());
                        }
                        return render::SceneSettlement{};
                    });
#else
                const auto pending = defer ? render::SceneSettlement{} : Poll();
#endif
                m_Cancelling = pending.cancellationPending;
                m_Settling = defer || m_Cancelling || pending.probesPending ||
                             pending.geometryWorkPending || pending.pendingPoint.has_value();
                if (pending.diagnostic &&
                    pending.diagnostic->kind == render::SceneSessionErrorKind::Terminal)
                {
                    throw std::runtime_error("poll scene submission: " +
                                             FormatError(*pending.diagnostic));
                }
                if (pollDue && m_Output.IsPending())
                {
#if ORIGO_VIEWER_PROFILING
                    m_Timing.RetryPresentation([this] { m_Output.Settle(); });
#else
                    m_Output.Settle();
#endif
                }
#if ORIGO_VIEWER_PROFILING
                if (m_Profiler.Measuring())
                {
                    m_Profiler.Advance(m_Output.NeedsRebuild());
                    m_Timing.Enable(profile->Enabled());
                }
#endif
            }

            void TryRenderFrame(rhi::Extent2D target)
            {
                if (target != m_Presentation.conditions.surface.extent)
                {
                    m_Output.RequestRebuild();
                }
                if (m_Output.NeedsRebuild())
                {
                    m_CameraInput.Invalidate();
                    if (m_Diagnostics)
                    {
                        Emit({{"event", "window-rebuild"},
                              {"previous", m_Presentation.conditions.surface.generation},
                              {"requested", {target.width, target.height}}});
                    }
                    const auto rebuilt = m_Swapchain.Rebuild(target);
                    if (const auto* error = std::get_if<rhi::RhiError>(&rebuilt))
                    {
                        m_Presentation.Fail(rhi::FormatError(*error));
                    }
                    if (std::get<rhi::RebuildStatus>(rebuilt) == rhi::RebuildStatus::Deferred)
                    {
                        m_Schedule.RetryRebuild(Clock::now());
                        return;
                    }
                    m_Presentation.Publish(m_Swapchain.GetInfo());
                    m_Output.OnRebuilt();
                }
                const auto outputExtent = m_Presentation.conditions.surface.extent;
                // A resize can invalidate a fixed preset. Report native output until it fits.
                const auto fitSource =
                    m_Preset && render::FitScene(*m_Preset, outputExtent) ? m_Preset : std::nullopt;
                const auto sceneExtent = fitSource.value_or(outputExtent);
                auto& queue = m_Device.GetGraphicsQueue();
                render::SceneExecution* execution = nullptr;
                rendergraph::ExecutionObservation* outputExecution = nullptr;
                rendergraph::TimingRequest* timing = nullptr;
                bool recordScene = false, recordOutput = false, projectCommands = false;
#if ORIGO_VIEWER_PROFILING
                m_MeasurementSurface.generation = m_Presentation.conditions.surface.generation;
                auto* profile = m_Profiler.Recorder();
#endif
                const auto start = Clock::now();
                m_Schedule.OnFrameStarted(start);
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    bool diagnosticsPending = m_PendingProbeSequence.has_value();
#if ORIGO_VIEWER_CAPTURE
                    // Cancelling the last reader does not retire the submitted GPU copy.
                    if (m_Capture && m_Capture->LastWork())
                    {
                        diagnosticsPending |=
                            m_Capture->LastWork()->State() != capture::BatchState::Released;
                    }
#endif
#if ORIGO_VIEWER_LIVE
                    diagnosticsPending |= m_Live && m_Live->Jobs() && m_Live->Jobs()->Writing();
#endif
                    const auto role =
                        m_Profiler.BeginOperation(start, m_Presentation.conditions, sceneExtent,
                                                  m_Timing, diagnosticsPending);
                    recordScene = role == devtools::GraphRole::Scene;
                    recordOutput = role == devtools::GraphRole::Output;
                    execution = profile->Scene();
                    outputExecution = profile->Output();
                    timing = profile->Timing();
                }
#endif
#if ORIGO_VIEWER_CAPTURE
                if (m_Capture)
                {
                    m_Capture->Begin(execution, outputExecution);
                }
#endif
                ApplyEdit();
                UpdateAnimation();
                // BeginOperation can start a measurement. Drop pending one-shot work, including
                // retries and edit probes, but keep the user's continuous inspection setting.
                const bool locked = MeasurementLocked();
                if (locked)
                {
                    m_RequestProbe = false;
                    m_ProbeSection.reset();
#if ORIGO_VIEWER_CAPTURE
                    m_PendingOverride.reset();
#endif
                }
                const bool inspect = m_Inspect && !locked;
                const auto probes = m_RequestProbe ? m_Scene.GetProbeRequests(m_ProbeSection)
                                                   : std::vector<render::SceneProbeRequest>{};
                auto sceneRequest = m_Selection.MakeRequest(m_Scene, m_Camera, sceneExtent);
                const auto& view = sceneRequest.view;
                auto& request = sceneRequest.geometryWork;
                if (m_WorkEnabled)
                {
                    request = m_Work;
                }
#if ORIGO_VIEWER_CAPTURE
                const bool captureGraphs = m_Investigation && m_Investigation->BeginGraphs(locked);
                recordScene |= captureGraphs;
                recordOutput |= captureGraphs;
                std::optional<render::WorkCaptureRequest> resource;
                bool upgraded = false;
                const bool local = m_OnceAt && --m_OnceAt == 0;
                bool observe = local;
#if ORIGO_VIEWER_LIVE
                auto* jobs = m_Live && m_Live->Active() ? m_Live->Jobs() : nullptr;
                observe |= jobs && jobs->Waiting() && !locked;
#endif
                if (observe)
                {
                    const auto offer =
                        m_Capture->InspectWork(*m_Session, *execution, view, request, locked);
                    auto& once = m_Capture->StartWork(offer.target);
                    const auto resourceTarget =
                        local && m_Investigation ? m_Investigation->NextResource() : std::nullopt;
                    uint64_t nowMs = 0;
                    if (local)
                    {
                        const auto companion = resourceTarget ? capture::Companion::Required
                                                              : capture::Companion::None;
                        core::Require(once.Request({offer.target, 1, UINT64_MAX, 0, companion}) ==
                                          capture::Decision::Granted,
                                      "Work reader not admitted");
                    }
#if ORIGO_VIEWER_LIVE
                    else
                    {
                        nowMs = ObservationTime();
                        jobs->Attach(once, nowMs);
                    }
#endif
                    if (once.Seal(offer, nowMs, capture::Decision::Granted))
                    {
                        if (resourceTarget)
                        {
                            if (!m_ResourcePool)
                            {
                                m_ResourcePool.emplace(m_Device, WindowCapture::kResourceBudget);
                            }
                            resource = m_Capture->PrepareResource(*resourceTarget, *m_ResourcePool);
                        }
                        request->inspection = render::GeometryWorkInspection::Detailed;
                        upgraded = true;
                    }
                }
                std::optional<render::SceneSection> binding;
                if (captureGraphs || upgraded || m_PendingOverride)
                {
                    projectCommands = true;
                    binding = m_PendingOverride ? m_PendingOverride->binding.target
                                                : render::SceneSection{m_Scene.GetSelected().id,
                                                                       m_ProbeSection.value_or(0)};
                }
#endif
                auto result = [&]
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->SceneScope());
#endif
                    sceneRequest.probes = probes;
                    sceneRequest.includeGraphDiagnostics =
                        inspect || recordScene || projectCommands;
#if ORIGO_VIEWER_CAPTURE
                    sceneRequest.workCapture = resource;
                    sceneRequest.bindingInputs = binding;
                    sceneRequest.allowStatisticsFallback = upgraded;
#endif
                    return m_Session->SubmitView(sceneRequest, execution);
                }();
                if (const auto* error = std::get_if<render::SceneSessionError>(&result))
                {
#if ORIGO_VIEWER_PROFILING
                    m_Profiler.FinishAttempt(profiling::Presentation::NoOutput);
#endif
#if ORIGO_VIEWER_CAPTURE
                    if (m_Capture)
                    {
                        m_Capture->SubmissionFailed(*execution, error->kind);
                    }
                    if (captureGraphs)
                    {
                        m_Investigation->GraphsFailed();
                    }
#endif
                    using Kind = render::SceneSessionErrorKind;
                    if (error->kind == Kind::Retry || error->kind == Kind::CancellationPending)
                    {
                        if (!m_PublishError)
                        {
                            std::cerr << "publish scene submission: " << FormatError(*error)
                                      << '\n';
                        }
                        m_PublishError = FormatError(*error);
                        m_Cancelling = error->kind == Kind::CancellationPending;
                        m_Settling |= m_Cancelling;
                        m_Schedule.RetryFrame(Clock::now());
                        return;
                    }
                    throw std::runtime_error("publish scene submission: " + FormatError(*error));
                }
                m_PublishError.reset();
                auto frame = Take(std::move(result));
#if ORIGO_VIEWER_CAPTURE
                if (m_Capture)
                {
                    if (upgraded)
                    {
                        m_Capture->ResolveUpgrade(frame, *request);
                        upgraded = request->inspection == render::GeometryWorkInspection::Detailed;
                    }
                    const auto* row = m_Capture->Submitted(
                        frame, *execution, m_PendingOverride ? &*m_PendingOverride : nullptr);
                    // A temporary graph for command projection has no inspector or
                    // output-graph request. Keep the explicit graph pair independent.
                    if (binding && !inspect && !recordScene)
                    {
                        frame.publication.graphDiagnostics = std::monostate{};
                    }
                    m_PendingOverride.reset();
                    if (row && m_Investigation)
                    {
                        m_Investigation->Remember(*row, request, upgraded);
                    }
                }
#endif
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    profile->Submitted(frame, view, request);
                }
#endif
                m_Latest = frame.publication;
                m_WorkStatus = frame.geometryWorkStatus;
                auto* work = m_History.Track(frame, view, request);
                m_Schedule.OnSceneSubmitted();
                m_Settling = true;
                CheckSceneProducer(sceneRequest, frame);
                m_Raster = frame.raster;
                m_Mesh = frame.mesh;
                m_ColorRevision = frame.color.GetContentRevision();
                m_RequestProbe = m_Latest->probeStatus == render::SceneProbeStatus::BudgetFull;
                if (m_Latest->probeStatus == render::SceneProbeStatus::Submitted)
                {
                    m_PendingProbeSequence = m_Latest->sequence;
                    m_ProbePublication = m_Latest;
                    m_ProbeSection.reset();
                }
                if (m_Edited)
                {
                    m_LastEdit = m_Latest;
                    m_Edited = false;
                }
                if (m_Diagnostics)
                {
                    ReportPublication(m_Scene, frame, view, m_Shot, IsAnimationPlaying());
                }
                const ImDrawData* draws = nullptr;
                if (!m_Shot)
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->UiScope());
#endif
                    draws = &Draw(outputExtent);
                }
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->OutputScope());
#endif
                    m_Output.Render(*m_Session, std::move(frame), inspect || recordOutput,
                                    m_Ui ? &m_Ui->GetRenderer() : nullptr, draws, work,
                                    outputExecution, timing, fitSource);
                }
                const auto* output = m_Output.GetLastSubmission();
                const bool submittedOutput = output && output->sceneSequence == m_Latest->sequence;
#if ORIGO_VIEWER_CAPTURE
                if (captureGraphs)
                {
                    m_Investigation->Graphs(*m_Latest,
                                            submittedOutput ? m_Output.ShareGraph() : nullptr);
                }
#endif
#if ORIGO_VIEWER_PROFILING
                m_Profiler.FinishOutput(m_Output, submittedOutput ? output : nullptr, *m_Latest,
                                        draws);
#endif
                if (submittedOutput)
                {
                    core::Require(output->scene == m_Latest->sceneId &&
                                      output->revision == m_Latest->revision &&
                                      queue.Owns(output->scenePoint) &&
                                      queue.Owns(m_Latest->point) &&
                                      output->scenePoint.GetValue() == m_Latest->point.GetValue() &&
                                      output->colorRevision == m_ColorRevision,
                                  "Window output has a different scene producer");
                    m_OutputPublication = m_Latest;
                }
                if (const auto skipped = m_Output.GetAcquireStatus())
                {
                    m_CameraInput.OnAcquireSkipped(*skipped);
                    if (*skipped == rhi::AcquireStatus::OutOfDate)
                    {
                        m_Schedule.RetryRebuild(Clock::now());
                    }
                    else
                    {
                        m_Schedule.RetryFrame(Clock::now());
                    }
                    m_WithoutOutput = m_Latest;
                    if (m_Diagnostics)
                    {
                        Emit(DescribeSkippedOutput(*m_Latest, m_ColorRevision, *skipped));
                    }
                }
                // An acquire skip still leaves the scene submission graphics use in flight.
                m_FramePoints[m_FrameSlot] = submittedOutput ? output->point : m_Latest->point;
                m_FrameSlot = (m_FrameSlot + 1) % m_FramePoints.size();
            }

            [[nodiscard]] bool IsAnimationPlaying() const
            {
                return m_PlayAnimation && !m_Scene.IsAnimationSelectionPaused();
            }

            void UpdateAnimation()
            {
                if (!IsAnimationPlaying())
                {
                    m_LastAnimationTick.reset();
                    return;
                }
                const auto now = Clock::now();
                const double elapsed =
                    std::chrono::duration<double>(now - m_LastAnimationTick.value_or(now)).count();
                m_LastAnimationTick = now;
                if (const auto error = m_Scene.AdvanceAnimation(elapsed))
                {
                    throw std::runtime_error(FormatError(*error));
                }
            }

            void ApplyEdit()
            {
                if (!m_Editor.HasEdit())
                {
                    return;
                }
                const auto revision = m_Session->GetState().acceptedRevision;
                std::optional<render::SceneOverrideEdit> accepted;
                if (m_Editor.Apply(m_ProbeSection, &accepted))
                {
#if ORIGO_VIEWER_CAPTURE
                    if (m_Investigation && accepted && !MeasurementLocked())
                    {
                        m_PendingOverride = accepted;
                    }
#endif
                    m_Edited |= m_Session->GetState().acceptedRevision != revision;
                    m_RequestProbe = true;
                }
            }

            render::SceneSettlement Poll()
            {
                m_Schedule.OnPoll();
                const auto receive = [this](auto&& probe)
                {
                    if (m_Diagnostics)
                    {
                        ReportProbe(m_Scene, probe);
                    }
                    if (m_LastEdit && m_LastEdit->sequence == probe.publication.sequence)
                    {
                        if (!m_EditProbes.empty() &&
                            m_EditProbes.front().publication.sequence != probe.publication.sequence)
                        {
                            m_EditProbes.clear();
                        }
                        m_EditProbes.push_back(probe);
                    }
                    if (!m_Probes.empty() &&
                        m_Probes.front().publication.sequence != probe.publication.sequence)
                    {
                        m_Probes.clear();
                    }
                    m_Probes.push_back(std::move(probe));
                };
                const auto observe = [this]([[maybe_unused]] const render::ScenePollResult& batch)
                {
#if ORIGO_VIEWER_PROFILING
                    if (auto* recorder = m_Profiler.Recorder())
                    {
                        recorder->Collect(batch, m_Timing.ProfileDelivery());
                    }
#endif
                };
                auto pending =
                    PollObservations(*m_Session, m_Observations, &m_History, receive, observe);
                if (!pending.probesPending)
                {
                    m_PendingProbeSequence.reset();
                }
                return pending;
            }

            void Close(std::exception_ptr& failure)
            {
                const auto deadline = Clock::now() + kShutdownBudget;
                const auto pendingAtClose = m_History.PendingCount();
                std::optional<rhi::SyncPoint> pendingScenePoint;
                for (;;)
                {
                    try
                    {
                        m_Output.Settle();
                    }
                    catch (...)
                    {
                        if (!failure)
                        {
                            failure = std::current_exception();
                        }
                    }
                    try
                    {
                        if (m_Output.IsPending())
                        {
                            // An unsettled output batch can still own the Scene Color lease.
                            pendingScenePoint = Poll().pendingPoint;
                        }
                        else
                        {
                            auto closed = m_Session->Close();
                            pendingScenePoint = closed.settlement.pendingPoint;
                            static_cast<void>(Poll());
                            bool ready = closed.canDestroy;
#if ORIGO_VIEWER_PROFILING
                            // The output graph can outlive the last scene use. Keep driving
                            // Poll at the normal close cadence until both have settled.
                            if (ready && closed.status != render::SceneCloseStatus::Faulted &&
                                m_Profiler.Pending())
                            {
                                ready = false;
                            }
#endif
                            if (ready)
                            {
                                if (!failure && closed.status == render::SceneCloseStatus::Faulted)
                                {
                                    const auto reason =
                                        closed.settlement.diagnostic
                                            ? FormatError(*closed.settlement.diagnostic)
                                            : "scene session faulted";
                                    failure = std::make_exception_ptr(
                                        std::runtime_error("close scene submission: " + reason));
                                }
                                const bool terminal =
                                    closed.status == render::SceneCloseStatus::Faulted;
                                if (m_Diagnostics && m_Work)
                                {
                                    Emit({{"event", "work-settlement"},
                                          {"pendingAtClose", pendingAtClose},
                                          {"pending", m_History.PendingCount()},
                                          {"canDestroy", closed.canDestroy},
                                          {"terminal", terminal}});
                                }
                                if (!failure && !terminal && m_History.PendingCount())
                                {
                                    failure = std::make_exception_ptr(
                                        std::runtime_error("Work delivery lost on close"));
                                }
#if ORIGO_VIEWER_PROFILING
                                m_Profiler.Close();
#endif
                                m_Session.reset();
                                return;
                            }
                        }
                    }
                    catch (...)
                    {
                        if (!failure)
                        {
                            failure = std::current_exception();
                        }
                    }
                    if (Clock::now() >= deadline)
                    {
                        if (pendingScenePoint)
                        {
                            std::cerr << "Pending scene submission graphics point "
                                      << pendingScenePoint->GetValue() << '\n';
                        }
                        if (const auto& output = m_Output.GetLastSubmission();
                            output && !output->presentation && !output->presentationFailed)
                        {
                            std::cerr
                                << "Pending presentation for output submission graphics point "
                                << output->point.GetValue() << '\n';
                        }
                        ExitWithUnsettledWork("scene session or window output");
                    }
                    std::this_thread::sleep_for(kShutdownPollInterval);
                }
            }

            const ImDrawData& Draw(rhi::Extent2D extent)
            {
                m_Ui->BeginFrame(extent);
                const auto& io = ImGui::GetIO();
                constexpr float kToolMargin = 12;
                float toolsHeight = io.DisplaySize.y - 2 * kToolMargin;
#if ORIGO_VIEWER_PROFILING
                toolsHeight = m_Profiler.Draw(m_Latest->sequence, m_WorkEnabled, toolsHeight);
#endif
                ImGui::SetNextWindowPos({kToolMargin, kToolMargin});
                ImGui::SetNextWindowSize(
                    {std::min(376.0f, std::max(1.0f, io.DisplaySize.x * 0.43f)),
                     std::max(1.0f, toolsHeight)});
                if (ImGui::Begin("Origo Viewer", nullptr,
                                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                                     ImGuiWindowFlags_NoResize))
                {
                    DrawControls();
                    DrawState();
                    if (m_Inspect)
                    {
                        DrawGraphs();
                    }
                }
                const auto panelPos = ImGui::GetWindowPos();
                const auto panelSize = ImGui::GetWindowSize();
                m_PanelMin = {panelPos.x, panelPos.y};
                m_PanelMax = {panelPos.x + panelSize.x, panelPos.y + panelSize.y};
                ImGui::End();
                ImGui::Render();
                return *ImGui::GetDrawData();
            }

            void DrawControls()
            {
                const auto state = m_Session->GetState();
                ImGui::Text("%s | Scene %llu", m_Scene.GetName(),
                            static_cast<unsigned long long>(state.sceneId));
#if ORIGO_VIEWER_PROFILING
                ImGui::SameLine();
                if (ImGui::SmallButton("Profiler"))
                {
                    auto& panel = m_Profiler.Panel();
                    panel.Show(panel.Display() == devtools::ProfilerDisplay::Hidden
                                   ? devtools::ProfilerDisplay::Compact
                                   : devtools::ProfilerDisplay::Hidden);
                }
                ReportControl(m_Diagnostics, "Profiler");
#endif
#if ORIGO_VIEWER_LIVE
                if (m_Live && m_Live->Active())
                {
                    if (ImGui::SmallButton("Stop sharing"))
                    {
                        m_Live->Revoke();
                    }
                    ReportControl(m_Diagnostics, "Stop sharing");
                    ImGui::SameLine();
                    if (!InvestigationLocked() && m_Live->Jobs())
                    {
                        const auto& jobs = *m_Live->Jobs();
                        ImGui::Text("Live:%s%s (%zu pending)", jobs.CanObserve() ? " Detailed" : "",
                                    jobs.CanExport() ? " export" : "", jobs.Pending());
                    }
                    else
                    {
                        ImGui::TextUnformatted(InvestigationLocked()
                                                   ? "Live: status only"
                                                   : "Live: read-only submissions");
                    }
                    if (const auto peer = m_Live->Peer())
                    {
                        ImGui::SameLine();
                        ImGui::Text("PID %u", peer);
                    }
                }
#endif
#if ORIGO_VIEWER_CAPTURE
                const devtools::ProfileInspection* inspection = nullptr;
                bool live = false;
#if ORIGO_VIEWER_LIVE
                live = m_Live && m_Live->Active();
#endif
#if ORIGO_VIEWER_PROFILING
                inspection = m_Profiler.Inspection();
#endif
                if (m_Investigation &&
                    m_Investigation->Draw(m_OnceAt, InvestigationLocked(), live, inspection))
                {
                    return;
                }
#endif
                ImGui::TextWrapped(
                    "Viewport: left drag orbits, middle/right drag pans, wheel zooms.");
                if (ImGui::Button("Reset camera"))
                {
                    m_Camera.Reset();
                }
                ReportControl(m_Diagnostics, "Reset camera");
                if (!m_Scene.IsFixture())
                {
                    ImGui::SameLine();
                    if (m_Selection.mesh)
                    {
                        ImGui::TextUnformatted("Mesh | Base color");
                    }
                    else
                    {
                        ImGui::Checkbox("Directional light", &m_Selection.directionalLight);
                        ReportControl(m_Diagnostics, "Directional light");
                    }
                    if (ImGui::Checkbox("Animate sculpture", &m_PlayAnimation))
                    {
                        m_LastAnimationTick.reset();
                    }
                    ReportControl(m_Diagnostics, "Animate sculpture");
                    if (m_PlayAnimation && m_Scene.IsAnimationSelectionPaused())
                    {
                        ImGui::SameLine();
                        ImGui::TextUnformatted("Paused while selected");
                    }
                }
                const bool locked = MeasurementLocked();
                if (m_Editor.Draw() && !locked)
                {
                    m_ProbeSection.reset();
                    m_RequestProbe = true;
                }
                ImGui::BeginDisabled(locked);
                if (ImGui::Button("Read GPU"))
                {
                    m_RequestProbe = true;
                }
                ReportControl(m_Diagnostics, "Read GPU");
                ImGui::SameLine();
                if (ImGui::Checkbox("Inspect graphs", &m_Inspect) && m_Inspect)
                {
                    m_RequestProbe = true;
                }
                ReportControl(m_Diagnostics, "Inspect graphs");
                const auto target = m_Presentation.conditions.surface.extent;
                if (ImGui::RadioButton("Native", !m_Preset))
                {
                    m_Preset.reset();
                }
                ReportControl(m_Diagnostics, "Native");
                const auto preset = [&](const char* label, rhi::Extent2D size)
                {
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!render::FitScene(size, target));
                    if (ImGui::RadioButton(label, m_Preset == size))
                    {
                        m_Preset = size;
                    }
                    ReportControl(m_Diagnostics, label);
                    ImGui::EndDisabled();
                };
                preset("960x540", {960, 540});
                preset("800x600", {800, 600});
                if (m_Preset && !render::FitScene(*m_Preset, target))
                {
                    ImGui::TextDisabled("Using native size until the preset fits");
                }
                ImGui::EndDisabled();
                if (locked)
                {
                    ImGui::TextDisabled("Measuring: GPU probes and graph recording paused");
                }
            }

            void DrawState()
            {
                const auto state = m_Session->GetState();
                const auto published = state.publishedRevision
                                           ? std::to_string(*state.publishedRevision)
                                           : std::string("pending");
                ImGui::SeparatorText("Scene Submission");
                ImGui::Text("Accepted %llu | Published %s",
                            static_cast<unsigned long long>(state.acceptedRevision),
                            published.c_str());
                if (m_Latest)
                {
                    const auto completed =
                        Take(m_Device.GetGraphicsQueue().Query(m_Latest->point)) ==
                        rhi::CompletionStatus::Completed;
                    DrawPublication("Latest", *m_Latest);
                    ImGui::TextUnformatted(completed ? "GPU completed" : "Queued");
                    if (m_Mesh)
                    {
                        ImGui::Text("Color %llu | %u indirect draws | %llu B geometry",
                                    static_cast<unsigned long long>(m_ColorRevision),
                                    m_Mesh->indirectDraws,
                                    static_cast<unsigned long long>(m_Raster.geometryUploadBytes));
                        ImGui::Text("Capacity %u%s | GPU groups and triangles unknown",
                                    m_Mesh->capacity, m_Mesh->mayTruncate ? " (may truncate)" : "");
                    }
                    else
                    {
                        ImGui::Text("Color %llu | %llu draws | %llu triangles | %llu B geometry",
                                    static_cast<unsigned long long>(m_ColorRevision),
                                    static_cast<unsigned long long>(m_Raster.draws),
                                    static_cast<unsigned long long>(m_Raster.triangles),
                                    static_cast<unsigned long long>(m_Raster.geometryUploadBytes));
                    }
                }
                if (m_LastEdit)
                {
                    DrawPublication("Last edit", *m_LastEdit);
                }
                if (m_PublishError)
                {
                    ImGui::TextWrapped("%s", m_PublishError->c_str());
                }
                DrawGeometryWork();
                ImGui::SeparatorText("GPU readback");
                if (m_RequestProbe)
                {
                    ImGui::TextUnformatted(
                        m_Latest && m_Latest->probeStatus == render::SceneProbeStatus::BudgetFull
                            ? "Probe budget full. Readback queued for a later scene submission."
                            : "Readback requested");
                }
                if (m_PendingProbeSequence)
                {
                    ImGui::Text("Probe for scene submission #%llu in flight",
                                static_cast<unsigned long long>(*m_PendingProbeSequence));
                }
                DrawProbes("Latest", m_Probes);
                if (!m_EditProbes.empty() &&
                    (m_Probes.empty() || m_EditProbes.front().publication.sequence !=
                                             m_Probes.front().publication.sequence))
                {
                    DrawProbes("Last edit", m_EditProbes);
                }
                ImGui::SeparatorText("Output Submission");
                if (const auto& missing = m_Output.GetSceneSequenceWithoutOutput())
                {
                    ImGui::Text("Scene submission #%llu | no output submission",
                                static_cast<unsigned long long>(*missing));
                }
                if (const auto& output = m_Output.GetLastSubmission())
                {
                    ImGui::Text("Point %llu | scene #%llu | color %llu",
                                static_cast<unsigned long long>(output->point.GetValue()),
                                static_cast<unsigned long long>(output->sceneSequence),
                                static_cast<unsigned long long>(output->colorRevision));
                    ImGui::Text("%u x %u | generation %llu | %s", output->target.extent.width,
                                output->target.extent.height,
                                static_cast<unsigned long long>(output->target.generation),
                                PresentName(*output));
                }
            }

            void DrawGeometryWork()
            {
                if (!m_Latest)
                {
                    return;
                }
                ImGui::SeparatorText("Geometry Work");
                if (m_Work)
                {
                    const auto* label = InspectionName(m_Work->inspection);
                    ImGui::Checkbox(label, &m_WorkEnabled);
                    ReportControl(m_Diagnostics, label);
                    ImGui::SameLine();
                }
                ImGui::Text("Scene #%llu: %s", static_cast<unsigned long long>(m_Latest->sequence),
                            WorkStatusName(m_WorkStatus));
                const auto& latest = m_History.GetLatest();
                const auto* details = latest ? GetWorkDetails(latest->result) : nullptr;
                if (m_Followed || (details && details->statistics.effectiveCount))
                {
                    ImGui::SameLine();
                    bool follow = m_Followed.has_value();
                    if (ImGui::Checkbox("Follow item", &follow))
                    {
                        if (follow)
                        {
                            const auto index = std::min(static_cast<uint32_t>(m_ItemIndex),
                                                        details->statistics.effectiveCount - 1);
                            m_Followed.emplace(latest->result.publication.sceneId,
                                               details->list[index]);
                        }
                        else
                        {
                            m_Followed.reset();
                        }
                    }
                    ReportControl(m_Diagnostics, "Follow item");
                }
                if (m_WorkStatus == render::GeometryWorkObservationStatus::BudgetFull)
                {
                    ImGui::TextUnformatted("No readback; actual counts unknown");
                }
                else if (m_History.IsPending(m_Latest->sequence))
                {
                    ImGui::TextUnformatted("Awaiting collection");
                }
                if (!latest)
                {
                    return;
                }
                const auto& result = latest->result;
                const auto eye = glm::inverse(result.view.worldToView)[3];
                ImGui::Text("Received #%llu | C %u | eye %.2f %.2f %.2f",
                            static_cast<unsigned long long>(result.publication.sequence),
                            result.capacity, eye.x, eye.y, eye.z);
                if (latest->output.point)
                {
                    ImGui::Text("Color %llu | output point %llu",
                                static_cast<unsigned long long>(latest->output.colorRevision),
                                static_cast<unsigned long long>(latest->output.point->GetValue()));
                }
                else
                {
                    ImGui::TextUnformatted("No output for this scene");
                }
                const auto* data = details;
                if (const auto* error = std::get_if<render::GeometryWorkFailure>(&result.value))
                {
                    ImGui::TextWrapped("Rejected: %s", FormatError(error->error).c_str());
                    if (!data)
                    {
                        ImGui::TextUnformatted("No complete evidence; counts unknown");
                        return;
                    }
                    ImGui::TextUnformatted("Rejected observation evidence");
                }
                const auto& stats = data ? data->statistics
                                         : std::get<render::GeometryWorkStatistics>(result.value);
                ImGui::Text("Tested %u | passed %u | fallbacks %u", stats.testedInstances,
                            stats.passedInstances, stats.numericFallbacks);
                ImGui::Text("Requested %u | effective %u | dropped %u", stats.requestedCount,
                            stats.effectiveCount, stats.droppedCount);
                ImGui::Text("Overflow %u | invalid inputs %u | items %u", stats.overflow,
                            stats.invalidInputs, stats.invalidWorkItems);
                if (data)
                {
                    DrawChecks(result.publication, *data);
                }
            }

            void DrawChecks(const render::ScenePublishReceipt& receipt,
                            const render::GeometryWorkDetails& data)
            {
                const auto count = data.statistics.effectiveCount;
                if (data.statistics.overflow)
                {
                    ImGui::TextWrapped(
                        "Truncated: absent instances have unknown reservation decisions.");
                }
                if (m_Followed)
                {
                    const auto index = m_Followed->Find(receipt.sceneId, data);
                    const auto& key = m_Followed->key;
                    if (m_Diagnostics)
                    {
                        Emit({{"event", "follow-item"},
                              {"scene", receipt.sceneId},
                              {"sequence", receipt.sequence},
                              {"instanceSlot", key.instanceSlot},
                              {"instanceGeneration", key.instanceGeneration},
                              {"sectionIndex", key.sectionIndex},
                              {"index", index ? nlohmann::json(*index) : nlohmann::json(nullptr)}});
                    }
                    if (!index)
                    {
                        ImGui::TextWrapped("Instance %u:%u section %u is absent from this prefix.",
                                           key.instanceSlot, key.instanceGeneration,
                                           key.sectionIndex);
                        return;
                    }
                    m_ItemIndex = static_cast<int>(*index);
                }
                if (!count)
                {
                    ImGui::TextUnformatted("No effective items to consume");
                    return;
                }
                const auto last = static_cast<int>(count - 1);
                m_ItemIndex = std::min(m_ItemIndex, last);
                ImGui::BeginDisabled(m_Followed.has_value());
                ImGui::SliderInt("Item", &m_ItemIndex, 0, last, "%d", ImGuiSliderFlags_AlwaysClamp);
                ImGui::EndDisabled();
                const auto index = static_cast<size_t>(m_ItemIndex);
                const auto& item = data.list[index];
                const auto& check = data.checks[index];
                ImGui::Text("Instance %u:%u | section %u | status %u", item.instanceSlot,
                            item.instanceGeneration, item.sectionIndex,
                            static_cast<uint32_t>(check.status));
                ImGui::Text("Geometry %u:%u | map %u | material %u:%u", check.geometrySlot,
                            check.geometryGeneration, check.mapSlot, check.materialSlot,
                            check.materialGeneration);
                ImGui::Text("Triangles %u + %u | first %u, %u, %u", check.firstTriangle,
                            check.triangleCount, check.index0, check.index1, check.index2);
                const auto& local = check.localPosition;
                const auto& world = check.worldPosition;
                ImGui::Text("Local %.3f %.3f %.3f", local.x, local.y, local.z);
                ImGui::Text("World %.3f %.3f %.3f", world.x, world.y, world.z);
            }

            static void DrawPublication(const char* label,
                                        const render::ScenePublishReceipt& receipt)
            {
                const auto& counts = receipt.uploadCounts;
                ImGui::Text("%s #%llu | point %llu | uploads %llu/%llu/%llu/%llu | %llu B", label,
                            static_cast<unsigned long long>(receipt.sequence),
                            static_cast<unsigned long long>(receipt.point.GetValue()),
                            static_cast<unsigned long long>(counts[0]),
                            static_cast<unsigned long long>(counts[1]),
                            static_cast<unsigned long long>(counts[2]),
                            static_cast<unsigned long long>(counts[3]),
                            static_cast<unsigned long long>(receipt.uploadBytes));
            }

            void DrawProbes(const char* label, const std::vector<render::SceneProbeResult>& probes)
            {
                if (probes.empty())
                {
                    return;
                }
                const auto& receipt = probes.front().publication;
                ImGui::Text("%s scene submission #%llu | revision %llu", label,
                            static_cast<unsigned long long>(receipt.sequence),
                            static_cast<unsigned long long>(receipt.revision));
                for (const auto& probe : probes)
                {
                    if (const auto* value = std::get_if<render::SceneProbeValue>(&probe.value))
                    {
                        const auto point = value->transformedPoint;
                        const auto key = m_Scene.GetInstanceName(probe.request.instance);
                        ImGui::Text(
                            "%.*s/%u | %s | geometry %u:%u | material %u:%u | (%g, %g, %g, %g)",
                            static_cast<int>(key.size()), key.data(), probe.request.sectionIndex,
                            value->IsRasterEnabled() ? "raster" : "hidden",
                            value->geometry.GetSlot(), value->geometry.GetGeneration(),
                            value->material.GetSlot(), value->material.GetGeneration(), point.x,
                            point.y, point.z, point.w);
                    }
                    else
                    {
                        ImGui::TextWrapped(
                            "%s",
                            FormatError(std::get<render::SceneSessionError>(probe.value)).c_str());
                    }
                }
            }

            void DrawGraphs()
            {
                ImGui::PushID("scene-submission");
                if (ImGui::CollapsingHeader("Scene Submission Graph",
                                            ImGuiTreeNodeFlags_DefaultOpen))
                {
                    ImGui::RadioButton("Latest", &m_GraphSelection, 0);
                    ImGui::SameLine();
                    ImGui::RadioButton("Last probe", &m_GraphSelection, 1);
                    ImGui::SameLine();
                    ImGui::RadioButton("Last without output", &m_GraphSelection, 2);
                    ImGui::RadioButton("Output source", &m_GraphSelection, 3);
                    const auto& publication = m_GraphSelection == 0   ? m_Latest
                                              : m_GraphSelection == 1 ? m_ProbePublication
                                              : m_GraphSelection == 2 ? m_WithoutOutput
                                                                      : m_OutputPublication;
                    const auto* graph =
                        publication
                            ? std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                                  &publication->graphDiagnostics)
                            : nullptr;
                    if (graph && *graph)
                    {
                        const std::array labels{
                            devtools::GraphSubmissionLabel{"Scene submission sequence",
                                                           publication->sequence},
                            devtools::GraphSubmissionLabel{"Scene submission point",
                                                           publication->point.GetValue()}};
                        const auto& base = (*graph)->baseBarriers;
                        devtools::DrawGraphInspector(devtools::GraphInspection{
                            "Scene", m_Scene.GetName(), labels, (*graph)->graph, &(*graph)->run,
                            base ? &*base : nullptr});
                    }
                    else
                    {
                        devtools::DrawGraphInspector(std::nullopt);
                        if (publication)
                        {
                            if (const auto* error =
                                    std::get_if<render::SceneError>(&publication->graphDiagnostics))
                            {
                                ImGui::TextWrapped("%s", FormatError(*error).c_str());
                            }
                        }
                    }
                }
                ImGui::PopID();
                ImGui::PushID("output-submission");
                if (ImGui::CollapsingHeader("Output Submission Graph",
                                            ImGuiTreeNodeFlags_DefaultOpen))
                {
                    const auto& output = m_Output.GetLastSubmission();
                    if (output && output->graph)
                    {
                        const std::array labels{
                            devtools::GraphSubmissionLabel{"Scene submission sequence",
                                                           output->sceneSequence},
                            devtools::GraphSubmissionLabel{"Scene submission point",
                                                           output->scenePoint.GetValue()},
                            devtools::GraphSubmissionLabel{"Scene Color revision",
                                                           output->colorRevision},
                            devtools::GraphSubmissionLabel{"Output submission point",
                                                           output->point.GetValue()}};
                        devtools::DrawGraphInspector(devtools::GraphInspection{
                            "Output", "Swapchain", labels, *output->graph, &output->run,
                            &output->graph->synchronization.barriers});
                    }
                    else
                    {
                        devtools::DrawGraphInspector(std::nullopt);
                    }
                }
                ImGui::PopID();
            }

            void OnOutputSettled(const OutputSubmission& output)
            {
                m_CameraInput.OnOutputSettled(output);
                if (output.presentation == rhi::PresentStatus::OutOfDate)
                {
                    m_Schedule.RetryRebuild(Clock::now());
                }
#if ORIGO_VIEWER_PROFILING
                if (auto* recorder = m_Profiler.Recorder())
                {
                    output.ReportPresentation(*recorder);
                }
#endif
                if (m_Diagnostics)
                {
                    ReportWindowOutput(output, m_Shot.has_value());
                }
            }

            app::Window& m_Window;
            rhi::Device& m_Device;
            rhi::Swapchain& m_Swapchain;
#if ORIGO_VIEWER_CAPTURE
            uint64_t m_OnceAt;
            std::optional<rendergraph::CapturePool> m_ResourcePool;
            std::unique_ptr<WindowCapture> m_Capture;
            std::optional<render::SceneOverrideEdit> m_PendingOverride;
            std::optional<Investigation> m_Investigation;
#if ORIGO_VIEWER_LIVE
            std::optional<LiveCapture> m_Live;
#endif
#endif
            WindowOutput m_Output;
            bool m_Diagnostics;
            WindowPresentation& m_Presentation;
            std::optional<CourtyardShot> m_Shot;
            std::unique_ptr<app::ImGuiSession> m_Ui;
            ViewerScene m_Scene;
            OrbitCamera m_Camera;
            SceneEditor m_Editor;
            std::unique_ptr<render::SceneSession> m_Session;
            render::ScenePollResult m_Observations = m_Session->CreatePollBuffer();
#if ORIGO_VIEWER_PROFILING
            WindowProfile m_Profiler;
            MeasurementSurface m_MeasurementSurface;
            WindowTiming m_Timing;
#endif
            std::optional<render::GeometryWorkRequest> m_Work;
            bool m_WorkEnabled;
            render::GeometryWorkObservationStatus m_WorkStatus =
                render::GeometryWorkObservationStatus::None;
            WorkHistory m_History;
            WindowSchedule m_Schedule;
            int m_ItemIndex = 0;
            std::optional<FollowedItem> m_Followed;
            std::optional<uint32_t> m_ProbeSection;
            std::optional<rhi::Extent2D> m_Preset;
            WindowCameraInput m_CameraInput;
            glm::vec2 m_PanelMin{};
            glm::vec2 m_PanelMax{};
            unsigned m_UiButtons = 0;
            std::optional<std::string> m_PublishError;
            std::optional<render::ScenePublishReceipt> m_Latest;
            std::optional<render::ScenePublishReceipt> m_LastEdit;
            std::optional<render::ScenePublishReceipt> m_ProbePublication;
            std::optional<render::ScenePublishReceipt> m_WithoutOutput;
            std::optional<render::ScenePublishReceipt> m_OutputPublication;
            render::SceneRasterStats m_Raster{};
            uint64_t m_ColorRevision = 0;
            std::optional<uint64_t> m_PendingProbeSequence;
            std::vector<render::SceneProbeResult> m_Probes;
            std::vector<render::SceneProbeResult> m_EditProbes;
            std::array<std::optional<rhi::SyncPoint>, kFrameSlots> m_FramePoints;
            size_t m_FrameSlot = 0;
            int m_GraphSelection = 1;
            bool m_RequestProbe = true;
            bool m_Edited = false;
            bool m_Inspect = false;
            SceneSelection m_Selection;
            std::optional<render::SceneMeshReceipt> m_Mesh;
            bool m_PlayAnimation = false;
            bool m_SawMinimize = false;
            bool m_Minimized = false;
            bool m_Cancelling = false;
            bool m_Settling = false;
            std::optional<Clock::time_point> m_LastAnimationTick;
        };
    }

    app::WindowDesc DescribeViewerWindow(const ViewOptions& options)
    {
        const auto extent = options.shot ? platform::ClientExtent{kCourtyardShotExtent.width,
                                                                  kCourtyardShotExtent.height}
                                         : kInitialExtent;
        return {.id = L"OrigoViewerWindow",
                .title = L"Origo Viewer",
                .clientExtent = extent,
                .showWithoutActivation = options.diagnostics || !options.displayMeasurement.empty(),
                .preciseEventWait = true};
    }

    void RunWindow(app::Window& window, rhi::Surface& surface, rhi::Device& device,
                   const render::SceneShaderArtifacts& sceneShaders,
                   const std::filesystem::path& imguiShader, const ViewOptions& options,
                   const Json& deviceInfo, app::RunResult& result)
    {
        result.stage = "swapchain";
        const auto extent = window.GetClientExtent();
        WindowPresentation presentation{{options.pacing, options.vsync.value_or(true)},
                                        deviceInfo,
                                        result,
                                        options.diagnostics};
        auto created = rhi::Swapchain::Create(
            device, device.GetGraphicsQueue(), surface,
            {{extent.width, extent.height}, presentation.conditions.RequestedMode()});
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            presentation.Fail(rhi::FormatError(*error));
        }
        auto& swapchain = std::get<rhi::Swapchain>(created);
        try
        {
            presentation.Publish(swapchain.GetInfo());
            result.stage = "window";
            const auto imgui = options.shot ? std::vector<std::byte>{}
                                            : app::ReadImGuiShader(imguiShader, "Viewer");
            Host(window, device, swapchain, sceneShaders, imgui, options, presentation).Run();
        }
        catch (...)
        {
            if (const auto error = std::move(swapchain).Shutdown())
            {
                result.cleanupFailed = true;
                std::cerr << "Viewer swapchain cleanup: " << rhi::FormatError(*error) << '\n';
            }
            throw;
        }
        if (const auto error = std::move(swapchain).Shutdown())
        {
            result.cleanupFailed = true;
            result.stage = "swapchain shutdown";
            throw std::runtime_error(rhi::FormatError(*error));
        }
    }
}
