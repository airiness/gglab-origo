#include "WindowHost.h"

#include "OrbitCamera.h"
#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#include "ViewerScene.h"
#include "WindowDiagnostics.h"
#include "WindowOutput.h"
#include "WindowSchedule.h"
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
#include <iostream>
#include <cstdlib>
#include <thread>

#include <imgui.h>

namespace origo::viewer
{
    namespace
    {
        namespace rg = rendergraph;
        using Clock = std::chrono::steady_clock;
        using Json = nlohmann::json;
        constexpr platform::ClientExtent kInitialExtent{1000, 780};
        constexpr auto kShutdownBudget = std::chrono::seconds(5);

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

        class Host
        {
        public:
            Host(app::Window& window, rhi::Device& device, rhi::Swapchain& swapchain,
                 const render::SceneShaderArtifacts& shaders, std::span<const std::byte> imgui,
                 const ViewOptions& options, [[maybe_unused]] const Json& deviceInfo)
                : m_Window(window), m_Device(device), m_Swapchain(swapchain),
                  m_Output(device, swapchain, [this](const auto& output) { ReportOutput(output); }),
                  m_Diagnostics(options.diagnostics),
                  m_Conditions{options.pacing, swapchain.GetInfo()}, m_Shot(options.shot),
                  m_Ui(m_Shot ? nullptr : std::make_unique<app::ImGuiSession>(device, imgui)),
                  m_Scene(CreateWindowScene(options)),
                  m_Camera(options.shot        ? OrbitCamera::ForCourtyardShot(*options.shot)
                           : options.courtyard ? OrbitCamera::ForCourtyard()
                                               : OrbitCamera{}),
                  m_Draft(m_Scene.GetSelected().GetTranslation()),
                  m_Session(Take(render::SceneSession::Create(device, m_Scene.GetScene(), shaders,
                                                              kViewerGeometryStorageBytes,
                                                              options.work.Budget()))),
#if ORIGO_VIEWER_PROFILING
                  m_Profiler(device, m_Scene.GetScene(), options, deviceInfo, m_Conditions),
#endif
                  m_Work(options.work.request), m_WorkEnabled(m_Work.has_value()),
                  m_History(device.GetGraphicsQueue(), m_Diagnostics),
                  m_Schedule(m_Conditions.pacing, options.work.pollInterval.value_or(1)),
                  m_RequestProbe(!options.shot),
                  m_Inspect(options.diagnostics && options.shot.has_value()),
                  m_DirectionalLight(options.courtyard),
                  m_PlayAnimation(options.courtyard && !options.animationTime && !options.shot)
            {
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
                    ReportConditions();
                    m_Window.Show();
                    m_Schedule.Reset(Clock::now());
                    while (Pump())
                    {
                        Tick();
#if ORIGO_VIEWER_PROFILING
                        if (m_Profiler.DisplayDone())
                        {
                            break;
                        }
#endif
                        const auto next = Plan(Clock::now());
                        const auto timeout =
                            app::EventWaitTimeoutMs(Clock::now(), next.wakeDeadline);
                        if (timeout == 0)
                        {
                            continue;
                        }
#if ORIGO_VIEWER_PROFILING
                        m_Timing.WaitForEvents([&] { m_Window.WaitForEvents(timeout); });
#else
                        m_Window.WaitForEvents(timeout);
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
                Close(failure);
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
                        m_InputExtent = {};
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
                const bool inside = point.x >= 0 && point.y >= 0 &&
                                    point.x < static_cast<float>(m_InputExtent.width) &&
                                    point.y < static_cast<float>(m_InputExtent.height);
                const bool overPanel = point.x >= m_PanelMin.x && point.x < m_PanelMax.x &&
                                       point.y >= m_PanelMin.y && point.y < m_PanelMax.y;
                // Route using the event position, not the previous ImGui frame's hover state.
                return inside && !overPanel && !m_UiButtons &&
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
                     (m_Drag || m_UiButtons)))
                {
                    m_Drag.reset();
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
                    if (m_Drag)
                    {
                        if (!button->pressed && button->button == *m_Drag)
                        {
                            m_Drag.reset();
                        }
                        return true;
                    }
                    const glm::vec2 point{button->x, button->y};
                    if (button->pressed && CanStartCamera(point))
                    {
                        m_Drag = button->button;
                        m_DragPoint = point;
#if ORIGO_VIEWER_PROFILING
                        m_Profiler.Panel().CancelInput();
#endif
                        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                        return true;
                    }
                    m_UiButtons = button->pressed ? m_UiButtons | mask : m_UiButtons & ~mask;
                }
                if (const auto* moved = std::get_if<platform::PointerMoved>(&event);
                    moved && m_Drag)
                {
                    const glm::vec2 point{moved->x, moved->y};
                    const auto delta = point - m_DragPoint;
                    m_DragPoint = point;
                    if (*m_Drag == platform::PointerButton::Left)
                    {
                        m_Camera.Orbit(delta);
                    }
                    else
                    {
                        m_Camera.Pan(delta, m_InputExtent.height);
                    }
                    return true;
                }
                if (m_Drag && std::holds_alternative<platform::PointerScrolled>(event))
                {
                    return true;
                }
                if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event);
                    wheel && wheel->deltaY != 0 && CanStartCamera({wheel->x, wheel->y}))
                {
                    m_Camera.Zoom(wheel->deltaY);
                    return true;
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
                return m_Schedule.Plan(now, Drawable(), cutoff);
            }

            void ReportConditions() const
            {
                if (m_Diagnostics)
                {
                    auto record = m_Conditions.Describe();
                    record["event"] = "window-conditions";
                    Emit(record);
                }
            }

            void Tick()
            {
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
                m_Profiler.Prepare(m_Conditions, m_WorkEnabled,
                                   m_MeasurementSurface.Changed(client, m_Conditions.surface,
                                                                m_Output.NeedsRebuild()));
                const auto* profile = m_Profiler.Recorder();
                m_Timing.Enable(profile && profile->Enabled());
#endif
                const auto now = Clock::now();
                const auto before = Plan(now);
                const bool pollDue = m_Schedule.PollDue(now);
                if (!before.frameDue && !pollDue && !interrupted)
                {
                    return;
                }

                // A slot can complete between Poll and Query. Establish readiness first so
                // this poll can reclaim its timing pages and work before the next submission.
                const bool ready = before.frameDue && FrameSlotReady();
                Maintain(!interrupted && ready && m_Schedule.CanDeferPoll(), pollDue);
                if (ready && Plan(Clock::now()).frameDue)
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
                const auto info = m_Swapchain.GetInfo();
                if (target != info.extent)
                {
                    m_Output.RequestRebuild();
                }
                if (m_Output.NeedsRebuild())
                {
                    if (Take(m_Swapchain.Rebuild(target)) == rhi::RebuildStatus::Deferred)
                    {
                        m_Schedule.RetryRebuild(Clock::now());
                        return;
                    }
                    m_Output.OnRebuilt();
                    m_Conditions.surface = m_Swapchain.GetInfo();
                    ReportConditions();
                }
                auto& queue = m_Device.GetGraphicsQueue();
                render::SceneExecution* execution = nullptr;
                rendergraph::ExecutionObservation* outputExecution = nullptr;
                rendergraph::TimingRequest* timing = nullptr;
                bool recordScene = false, recordOutput = false;
#if ORIGO_VIEWER_PROFILING
                m_MeasurementSurface.generation = m_Swapchain.GetInfo().generation;
                auto* profile = m_Profiler.Recorder();
#endif
                const auto start = Clock::now();
                m_Schedule.OnFrameStarted(start);
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    profile->Begin(m_Timing.Start(start));
                    execution = profile->Scene();
                    outputExecution = profile->Output();
                    timing = profile->Timing();
                    if (execution)
                    {
                        const auto role = m_Profiler.BeginGraph();
                        recordScene = role == devtools::GraphRole::Scene;
                        recordOutput = role == devtools::GraphRole::Output;
                    }
                }
#endif
                ApplyEdit();
                UpdateAnimation();
                const auto probes = m_RequestProbe ? m_Scene.GetProbeRequests(m_ProbeSection)
                                                   : std::vector<render::SceneProbeRequest>{};
                auto view = m_Camera.GetView(m_Swapchain.GetInfo().extent);
                if (m_DirectionalLight)
                {
                    view.directionalLight = kCourtyardLight;
                }
                const auto request = m_WorkEnabled ? m_Work : std::nullopt;
                auto result = [&]
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->SceneScope());
#endif
                    return m_Session->SubmitView(
                        {.view = view,
                         .probes = probes,
                         .includeGraphDiagnostics = m_Inspect || recordScene,
                         .geometryWork = request},
                        execution);
                }();
                if (const auto* error = std::get_if<render::SceneSessionError>(&result))
                {
#if ORIGO_VIEWER_PROFILING
                    m_Profiler.FinishAttempt(profiling::Presentation::NoOutput);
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
                m_Raster = frame.raster;
                m_ColorRevision = frame.color.GetContentRevision();
                m_RequestProbe = m_Latest->probeStatus == render::SceneProbeStatus::BudgetFull;
                if (m_Latest->probeStatus == render::SceneProbeStatus::Submitted)
                {
                    m_RequestedSequence = m_Latest->sequence;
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
                    ReportPublication(view);
                }
                const ImDrawData* draws = nullptr;
                if (!m_Shot)
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->UiScope());
#endif
                    draws = &Draw(view.extent);
                }
                {
#if ORIGO_VIEWER_PROFILING
                    ORIGO_PROFILE_SCOPE(profile ? profile->Cpu() : profiling::Context{},
                                        profile->OutputScope());
#endif
                    m_Output.Render(*m_Session, std::move(frame), m_Inspect || recordOutput,
                                    m_Ui ? &m_Ui->GetRenderer() : nullptr, draws, work,
                                    outputExecution, timing);
                }
                const auto* output = m_Output.GetLastSubmission();
                const bool submittedOutput = output && output->sceneSequence == m_Latest->sequence;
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
                if (m_Output.GetSceneSequenceWithoutOutput() == m_Latest->sequence)
                {
                    if (m_Output.GetAcquireStatus() == rhi::AcquireStatus::OutOfDate)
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
                        Emit({{"event", "window-no-output"},
                              {"scene", m_Latest->sceneId},
                              {"revision", m_Latest->revision},
                              {"sceneSubmissionPoint", m_Latest->point.GetValue()},
                              {"sceneSubmissionSequence", m_Latest->sequence},
                              {"colorRevision", m_ColorRevision}});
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
                if (!m_Edit)
                {
                    return;
                }
                const auto [id, edit] = *m_Edit;
                m_Edit.reset();
                core::Require(m_Scene.Select(id), "Cannot edit an unknown Viewer instance");
                const auto revision = m_Session->GetState().acceptedRevision;
                std::optional<render::SceneError> error;
                if (const auto* translation = std::get_if<glm::vec3>(&edit))
                {
                    error = m_Scene.SetSelectedTranslation(*translation);
                }
                else if (const auto* enabled = std::get_if<bool>(&edit))
                {
                    error = m_Scene.SetSelectedRasterEnabled(*enabled);
                }
                else
                {
                    const auto& [section, material] = std::get<SectionMaterial>(edit);
                    error = m_Scene.SetSelectedMaterialOverride(section, material);
                }
                if (error)
                {
                    m_EditError = FormatError(*error);
                    return;
                }
                m_EditError.reset();
                m_Edited |= m_Session->GetState().acceptedRevision != revision;
                m_RequestProbe = true;
                if (const auto* material = std::get_if<SectionMaterial>(&edit))
                {
                    m_ProbeSection = material->section;
                }
                else
                {
                    m_ProbeSection.reset();
                }
                if (const auto* p = std::get_if<glm::vec3>(&edit); m_Diagnostics && p)
                {
                    const auto& selected = m_Scene.GetSelected();
                    Emit({{"event", "edit"},
                          {"key", selected.name},
                          {"instance", ObjectId(selected.id)},
                          {"translation", {p->x, p->y, p->z}}});
                }
            }

            render::SceneSettlement Poll()
            {
                m_Schedule.OnPoll();
                const auto receive = [this](auto&& probe)
                {
                    if (m_Diagnostics)
                    {
                        ReportProbe(probe);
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
                return PollObservations(*m_Session, m_Observations, &m_History, receive, observe);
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
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }

            const ImDrawData& Draw(rhi::Extent2D extent)
            {
                m_InputExtent = extent;
                m_Ui->BeginFrame(extent);
                const auto& io = ImGui::GetIO();
                float toolsHeight = io.DisplaySize.y - 24;
#if ORIGO_VIEWER_PROFILING
                m_Profiler.Draw(m_Latest->sequence, m_WorkEnabled);
                toolsHeight -= m_Profiler.Panel().BottomHeight();
                if (m_Profiler.MeasuringDisplay())
                {
                    toolsHeight = DisplayMeasurement::kToolHeight;
                }
#endif
                ImGui::SetNextWindowPos({12, 12});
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
                    ImGui::Checkbox("Directional light", &m_DirectionalLight);
                    ReportControl(m_Diagnostics, "Directional light");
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
                if (m_Scene.IsFixture())
                {
                    for (const auto& instance : m_Scene.GetInstances())
                    {
                        DrawInstanceChoice(instance, {100, 0});
                        ImGui::SameLine();
                    }
                    ImGui::NewLine();
                }
                else if (ImGui::BeginListBox(
                             "##instances",
                             {-FLT_MIN, 5.5f * ImGui::GetTextLineHeightWithSpacing()}))
                {
                    for (const auto& instance : m_Scene.GetInstances())
                    {
                        DrawInstanceChoice(instance, {});
                    }
                    ImGui::EndListBox();
                }
                const auto& selected = m_Scene.GetSelected();
                ImGui::Text("Slot %u | Generation %u", selected.id.GetSlot(),
                            selected.id.GetGeneration());
                const auto translation = selected.GetTranslation();
                ImGui::Text("Accepted translation  (%.3f, %.3f, %.3f)", translation.x,
                            translation.y, translation.z);
                const std::array axes{"X", "Y", "Z"};
                for (int axis = 0; axis < 3; ++axis)
                {
                    ImGui::SetNextItemWidth(65);
                    ImGui::InputFloat(axes[axis], &m_Draft[axis], 0, 0, "%.3f",
                                      ImGuiInputTextFlags_AutoSelectAll);
                    ReportControl(m_Diagnostics, axes[axis]);
                    ImGui::SameLine();
                }
                if (ImGui::Button("Apply"))
                {
                    m_Edit.emplace(selected.id, m_Draft);
                }
                ReportControl(m_Diagnostics, "Apply");
                auto enabled = selected.rasterEnabled;
                if (ImGui::Checkbox("Raster enabled", &enabled))
                {
                    m_Edit.emplace(selected.id, enabled);
                }
                ReportControl(m_Diagnostics, "Raster enabled");
                for (uint32_t section = 0; section < selected.overrides.size(); ++section)
                {
                    DrawMaterial(selected, section);
                }
                if (m_EditError)
                {
                    ImGui::TextWrapped("%s", m_EditError->c_str());
                }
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
            }

            void DrawInstanceChoice(const SceneInstance& instance, ImVec2 size)
            {
                if (ImGui::Selectable(instance.label, m_Scene.GetSelected().id == instance.id,
                                      ImGuiSelectableFlags_None, size))
                {
                    core::Require(m_Scene.Select(instance.id),
                                  "Cannot select an unknown Viewer instance");
                    m_Draft = instance.GetTranslation();
                    m_EditError.reset();
                    if (!m_Scene.IsFixture())
                    {
                        m_ProbeSection.reset();
                        m_RequestProbe = true;
                    }
                }
                ReportControl(m_Diagnostics, instance.label);
            }

            void DrawMaterial(const SceneInstance& selected, uint32_t section)
            {
                const auto materials = m_Scene.GetMaterials();
                const auto current = selected.overrides[section];
                if (!m_Scene.IsFixture())
                {
                    const auto material = std::ranges::find(
                        materials, current.value_or(render::MaterialId{}), &SceneMaterial::id);
                    const auto label = std::format("Section {}", section);
                    ImGui::SetNextItemWidth(130);
                    if (ImGui::BeginCombo(label.c_str(), material == materials.end()
                                                             ? "Default"
                                                             : material->label))
                    {
                        if (ImGui::Selectable("Default", !current))
                        {
                            m_Edit.emplace(selected.id, SectionMaterial{section, std::nullopt});
                        }
                        for (const auto& choice : materials)
                        {
                            if (ImGui::Selectable(choice.label, current == choice.id))
                            {
                                m_Edit.emplace(selected.id, SectionMaterial{section, choice.id});
                            }
                        }
                        ImGui::EndCombo();
                    }
                    return;
                }
                ImGui::PushID(static_cast<int>(section));
                ImGui::Text("Section %u", section);
                const std::array<std::optional<render::MaterialId>, 3> choices{
                    std::nullopt, materials[0].id, materials[1].id};
                const std::array labels{"Default", "Red", "Green"};
                for (size_t i = 0; i < choices.size(); ++i)
                {
                    ImGui::SameLine();
                    if (ImGui::RadioButton(labels[i], current == choices[i]))
                    {
                        m_Edit.emplace(selected.id, SectionMaterial{section, choices[i]});
                    }
                    if (m_Diagnostics)
                    {
                        ReportControl(m_Diagnostics,
                                      std::format("Section {} {}", section, labels[i]).c_str());
                    }
                }
                ImGui::PopID();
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
                    ImGui::Text("Color %llu | %llu draws | %llu triangles | %llu B geometry",
                                static_cast<unsigned long long>(m_ColorRevision),
                                static_cast<unsigned long long>(m_Raster.draws),
                                static_cast<unsigned long long>(m_Raster.triangles),
                                static_cast<unsigned long long>(m_Raster.geometryUploadBytes));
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
                if (m_RequestedSequence &&
                    (m_Probes.empty() ||
                     m_Probes.front().publication.sequence != *m_RequestedSequence))
                {
                    ImGui::Text("Probe for scene submission #%llu in flight",
                                static_cast<unsigned long long>(*m_RequestedSequence));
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

            void ReportPublication(const render::SceneViewDesc& view) const
            {
                const auto& receipt = *m_Latest;
                const auto* graph =
                    std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                        &receipt.graphDiagnostics);
                const bool hostRead =
                    graph && *graph &&
                    std::ranges::any_of(
                        (*graph)->run.barriers,
                        [](const rg::RecordedBarrier& recorded)
                        {
                            const auto& barrier = recorded.barrier;
                            return !barrier.beforePass &&
                                   barrier.source == rhi::AccessScope{rhi::PipelineStage::Copy,
                                                                      rhi::Access::CopyWrite} &&
                                   barrier.destination == rhi::AccessScope{rhi::PipelineStage::Host,
                                                                           rhi::Access::HostRead};
                        });
                const auto phase = m_Scene.GetAnimationPhaseSeconds();
                Json record{{"event", "window-publication"},
                            {"scene", receipt.sceneId},
                            {"preset", m_Scene.GetName()},
                            {"sequence", receipt.sequence},
                            {"geometryWorkStatus", WorkStatusName(m_WorkStatus)},
                            {"revision", receipt.revision},
                            {"point", receipt.point.GetValue()},
                            {"bytes", receipt.uploadBytes},
                            {"uploads", receipt.uploadCounts},
                            {"colorRevision", m_ColorRevision},
                            {"geometryUploads", m_Raster.geometryUploads},
                            {"geometryBytes", m_Raster.geometryUploadBytes},
                            {"geometryClearBytes", m_Raster.geometryClearBytes},
                            {"geometryDirectoryBytes", m_Raster.geometryDirectoryBytes},
                            {"geometrySectionBytes", m_Raster.geometrySectionBytes},
                            {"geometryPaddingBytes", m_Raster.geometryPaddingBytes},
                            {"geometryClearDispatches", m_Raster.geometryClearDispatches},
                            {"animationPhaseSeconds", phase ? Json(*phase) : Json(nullptr)},
                            {"animationPlaying", IsAnimationPlaying()},
                            {"rasterDraws", m_Raster.draws},
                            {"triangles", m_Raster.triangles},
                            {"graph", graph && *graph},
                            {"hostRead", hostRead},
                            {"probeStatus", static_cast<int>(receipt.probeStatus)}};
                record.update(DescribeView(view));
                if (m_Shot)
                {
                    record["shot"] = GetShotName(*m_Shot);
                    if (graph && *graph)
                    {
                        record["graphSnapshot"] = DescribeGraph((*graph)->graph, (*graph)->run);
                    }
                }
                Emit(record);
            }

            void ReportProbe(const render::SceneProbeResult& probe) const
            {
                const auto& receipt = probe.publication;
                Json record{{"event", "window-probe"},
                            {"sequence", receipt.sequence},
                            {"revision", receipt.revision},
                            {"point", receipt.point.GetValue()},
                            {"key", m_Scene.GetInstanceName(probe.request.instance)},
                            {"section", probe.request.sectionIndex},
                            {"instance", ObjectId(probe.request.instance)}};
                if (const auto* value = std::get_if<render::SceneProbeValue>(&probe.value))
                {
                    record.update(DescribeProbeValue(*value));
                }
                else
                {
                    record["error"] = FormatError(std::get<render::SceneSessionError>(probe.value));
                }
                Emit(record);
            }

            void ReportOutput(const OutputSubmission& output)
            {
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

            struct SectionMaterial
            {
                uint32_t section;
                std::optional<render::MaterialId> material;
            };

            using Edit = std::variant<glm::vec3, bool, SectionMaterial>;

            app::Window& m_Window;
            rhi::Device& m_Device;
            rhi::Swapchain& m_Swapchain;
            WindowOutput m_Output;
            bool m_Diagnostics;
            WindowConditions m_Conditions;
            std::optional<CourtyardShot> m_Shot;
            std::unique_ptr<app::ImGuiSession> m_Ui;
            ViewerScene m_Scene;
            OrbitCamera m_Camera;
            glm::vec3 m_Draft;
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
            std::optional<std::pair<render::InstanceId, Edit>> m_Edit;
            std::optional<uint32_t> m_ProbeSection;
            rhi::Extent2D m_InputExtent{};
            glm::vec2 m_PanelMin{};
            glm::vec2 m_PanelMax{};
            glm::vec2 m_DragPoint{};
            std::optional<platform::PointerButton> m_Drag;
            unsigned m_UiButtons = 0;
            std::optional<std::string> m_EditError;
            std::optional<std::string> m_PublishError;
            std::optional<render::ScenePublishReceipt> m_Latest;
            std::optional<render::ScenePublishReceipt> m_LastEdit;
            std::optional<render::ScenePublishReceipt> m_ProbePublication;
            std::optional<render::ScenePublishReceipt> m_WithoutOutput;
            std::optional<render::ScenePublishReceipt> m_OutputPublication;
            render::SceneRasterStats m_Raster{};
            uint64_t m_ColorRevision = 0;
            std::optional<uint64_t> m_RequestedSequence;
            std::vector<render::SceneProbeResult> m_Probes;
            std::vector<render::SceneProbeResult> m_EditProbes;
            std::array<std::optional<rhi::SyncPoint>, kFrameSlots> m_FramePoints;
            size_t m_FrameSlot = 0;
            int m_GraphSelection = 1;
            bool m_RequestProbe = true;
            bool m_Edited = false;
            bool m_Inspect = false;
            bool m_DirectionalLight = false;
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
        auto swapchain = Take(rhi::Swapchain::Create(device, device.GetGraphicsQueue(), surface,
                                                     {{extent.width, extent.height}}));
        try
        {
            result.stage = "window";
            const auto imgui = options.shot ? std::vector<std::byte>{}
                                            : app::ReadImGuiShader(imguiShader, "Viewer");
            Host(window, device, swapchain, sceneShaders, imgui, options, deviceInfo).Run();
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
