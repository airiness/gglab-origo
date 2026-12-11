#include "WindowHost.h"

#include "../OrbitCamera.h"
#include "../ViewerDiagnostics.h"
#include "../ViewerError.h"
#include "../ViewerScene.h"
#include "../WindowOutput.h"

#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/devtools/GraphInspector.h>
#include <origo/devtools/ImGuiInput.h>
#include <origo/rhi/RhiError.h>

#include <algorithm>
#include <chrono>
#include <cfloat>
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

        std::string DescribeWindow(const platform::WindowError& error)
        {
            return std::format("{}: Win32 error {}", error.operation, error.nativeCode);
        }

        void Check(const std::optional<platform::WindowError>& error)
        {
            if (error)
            {
                throw std::runtime_error(DescribeWindow(*error));
            }
        }

        template <typename Value>
        Value TakeWindow(std::variant<Value, platform::WindowError> result)
        {
            if (const auto* error = std::get_if<platform::WindowError>(&result))
            {
                throw std::runtime_error(DescribeWindow(*error));
            }
            return std::get<Value>(std::move(result));
        }

        [[noreturn]] void ExitWithUnsettledWork(const char* operation)
        {
            std::cerr << "Viewer shutdown timed out: " << operation << std::endl;
            // Preserve the owners of unresolved batches and image credentials until process exit.
            std::_Exit(EXIT_FAILURE);
        }

        std::vector<std::byte> ReadOverlayShader(const std::filesystem::path& path)
        {
            auto loaded = core::ReadBinaryFile(path);
            if (const auto* error = std::get_if<core::BinaryFileError>(&loaded))
            {
                const char* message = *error == core::BinaryFileError::Open
                                          ? "cannot open Viewer overlay shader "
                                          : "cannot read Viewer overlay shader ";
                throw std::runtime_error(message + path.string());
            }
            auto& bytes = std::get<std::vector<std::byte>>(loaded);
            core::Require(!bytes.empty(), "Viewer overlay shader is empty");
            return std::move(bytes);
        }

        void UploadFont(rhi::Device& device, devtools::ImGuiRenderer& renderer)
        {
            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
            auto& fonts = *ImGui::GetIO().Fonts;
            const auto staging = renderer.AddFontUpload({graph, imports, callbacks}, fonts);
            std::vector<rg::RecordedReadback> readbacks;
            std::vector<rg::CaptureReadback> captures;
            auto batch =
                Take(rg::RecordOffscreen(Take(graph.Compile()), device, imports, callbacks));
            auto result =
                batch.GetRecordingError()
                    ? decltype(batch.Submit(readbacks, captures)){*batch.GetRecordingError()}
                    : batch.Submit(readbacks, captures);
            if (!std::holds_alternative<rhi::SyncPoint>(result))
            {
                const auto deadline = Clock::now() + kShutdownBudget;
                while (batch.HasPendingList())
                {
                    static_cast<void>(batch.Cancel());
                    if (batch.HasPendingList() && Clock::now() >= deadline)
                    {
                        ExitWithUnsettledWork("font upload cancellation");
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&result);
                throw std::runtime_error(
                    rhi::FormatError(rejected ? rejected->error : std::get<rhi::RhiError>(result)));
            }
            fonts.ClearTexData();
        }

        ImGuiKey TranslateKey(platform::Win32Key key)
        {
            // Win32 virtual-key values used by ImGui's numeric text inputs and navigation.
            switch (static_cast<uint16_t>(key))
            {
            case 0x08:
                return ImGuiKey_Backspace;
            case 0x09:
                return ImGuiKey_Tab;
            case 0x0d:
                return ImGuiKey_Enter;
            case 0x1b:
                return ImGuiKey_Escape;
            case 0x20:
                return ImGuiKey_Space;
            case 0x23:
                return ImGuiKey_End;
            case 0x24:
                return ImGuiKey_Home;
            case 0x25:
                return ImGuiKey_LeftArrow;
            case 0x26:
                return ImGuiKey_UpArrow;
            case 0x27:
                return ImGuiKey_RightArrow;
            case 0x28:
                return ImGuiKey_DownArrow;
            case 0x2e:
                return ImGuiKey_Delete;
            case 'A':
                return ImGuiKey_A;
            case 'C':
                return ImGuiKey_C;
            case 'V':
                return ImGuiKey_V;
            case 'X':
                return ImGuiKey_X;
            case 'Y':
                return ImGuiKey_Y;
            case 'Z':
                return ImGuiKey_Z;
            default:
                return ImGuiKey_None;
            }
        }

        void FeedInput(const platform::WindowEvent& event)
        {
            auto& io = ImGui::GetIO();
            if (const auto* moved = std::get_if<platform::PointerMoved>(&event))
            {
                io.AddMousePosEvent(static_cast<float>(moved->x), static_cast<float>(moved->y));
            }
            else if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event))
            {
                io.AddMousePosEvent(static_cast<float>(wheel->x), static_cast<float>(wheel->y));
                devtools::AddImGuiMouseWheelEvent(io, wheel->deltaX, wheel->deltaY);
            }
            else if (const auto* button = std::get_if<platform::PointerButtonChanged>(&event))
            {
                io.AddMousePosEvent(static_cast<float>(button->x), static_cast<float>(button->y));
                io.AddMouseButtonEvent(button->button == platform::PointerButton::Left    ? 0
                                       : button->button == platform::PointerButton::Right ? 1
                                                                                          : 2,
                                       button->pressed);
            }
            else if (const auto* focus = std::get_if<platform::FocusChanged>(&event))
            {
                io.AddFocusEvent(focus->focused);
            }
            else if (std::holds_alternative<platform::PointerLeft>(event))
            {
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            }
            else if (std::holds_alternative<platform::PointerCaptureLost>(event))
            {
                for (int index = 0; index < 3; ++index)
                {
                    io.AddMouseButtonEvent(index, false);
                }
            }
            else if (const auto* key = std::get_if<platform::KeyChanged>(&event))
            {
                switch (static_cast<uint16_t>(key->key))
                {
                case 0x10:
                    io.AddKeyEvent(ImGuiMod_Shift, key->pressed);
                    break;
                case 0x11:
                    io.AddKeyEvent(ImGuiMod_Ctrl, key->pressed);
                    break;
                case 0x12:
                    io.AddKeyEvent(ImGuiMod_Alt, key->pressed);
                    break;
                default:
                    if (const auto translated = TranslateKey(key->key); translated != ImGuiKey_None)
                    {
                        io.AddKeyEvent(translated, key->pressed);
                    }
                }
            }
            else if (const auto* text = std::get_if<platform::TextInput>(&event))
            {
                io.AddInputCharacterUTF16(text->codeUnit);
            }
        }

        const char* PresentName(const std::optional<rhi::PresentStatus> status)
        {
            if (!status)
            {
                return "pending";
            }
            switch (*status)
            {
            case rhi::PresentStatus::Presented:
                return "presented";
            case rhi::PresentStatus::Suboptimal:
                return "suboptimal";
            case rhi::PresentStatus::OutOfDate:
                return "out-of-date";
            }
            return "unknown";
        }

        ViewerScene CreateWindowScene(const WindowOptions& options)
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
            Host(platform::Win32Window& window, rhi::Device& device, rhi::Swapchain& swapchain,
                 const render::SceneShaderArtifacts& shaders, std::span<const std::byte> imgui,
                 const WindowOptions& options)
                : m_Window(window), m_Device(device), m_Swapchain(swapchain),
                  m_Output(device, swapchain), m_Diagnostics(options.diagnostics),
                  m_Shot(options.shot),
                  m_Context(m_Shot ? nullptr : ImGui::CreateContext(), ImGui::DestroyContext),
                  m_Renderer(m_Shot ? nullptr
                                    : std::make_unique<devtools::ImGuiRenderer>(device, imgui)),
                  m_Scene(CreateWindowScene(options)),
                  m_Camera(options.shot        ? OrbitCamera::ForCourtyardShot(*options.shot)
                           : options.courtyard ? OrbitCamera::ForCourtyard()
                                               : OrbitCamera{}),
                  m_Draft(m_Scene.GetSelected().GetTranslation()),
                  m_Session(
                      Take(render::SceneSession::Create(device, m_Scene.GetScene(), shaders))),
                  m_RequestProbe(!options.shot),
                  m_Inspect(options.diagnostics && options.shot.has_value()),
                  m_DirectionalLight(options.courtyard),
                  m_PlayAnimation(options.courtyard && !options.animationTime && !options.shot)
            {
                if (m_Shot)
                {
                    return;
                }
                ImGui::SetCurrentContext(m_Context.get());
                auto& io = ImGui::GetIO();
                io.IniFilename = nullptr;
                io.LogFilename = nullptr;
                io.BackendRendererName = "Origo";
                io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
                io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
                ImGui::StyleColorsDark();
            }

            void Run()
            {
                std::exception_ptr failure;
                try
                {
                    if (m_Renderer)
                    {
                        UploadFont(m_Device, *m_Renderer);
                    }
                    Check(m_Window.Show());
                    while (Pump())
                    {
                        Tick();
                        Check(m_Window.WaitForEvents(m_Minimized && !m_Settling &&
                                                             !m_Output.IsPending()
                                                         ? std::nullopt
                                                         : std::optional{16u}));
                    }
                }
                catch (...)
                {
                    failure = std::current_exception();
                }
                Close(failure);
                if (failure)
                {
                    std::rethrow_exception(failure);
                }
            }

        private:
            bool Pump()
            {
                for (const auto& event : TakeWindow(m_Window.PumpEvents()))
                {
                    if (std::holds_alternative<platform::WindowCloseRequested>(event) ||
                        std::holds_alternative<platform::WindowThreadQuit>(event))
                    {
                        return false;
                    }
                    if (std::holds_alternative<platform::WindowMinimized>(event))
                    {
                        m_Rebuild = true;
                        m_InputExtent = {};
                        m_LastAnimationTick.reset();
                    }
                    if (!m_Shot && !RouteCamera(event))
                    {
                        FeedInput(event);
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
                       !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
            }

            bool RouteCamera(const platform::WindowEvent& event)
            {
                const auto* focus = std::get_if<platform::FocusChanged>(&event);
                if ((focus && !focus->focused) ||
                    std::holds_alternative<platform::WindowMinimized>(event) ||
                    std::holds_alternative<platform::PointerCaptureLost>(event))
                {
                    m_Drag.reset();
                    m_UiButtons = 0;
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
                }
                if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event);
                    wheel && wheel->deltaY != 0 && CanStartCamera({wheel->x, wheel->y}))
                {
                    m_Camera.Zoom(wheel->deltaY);
                    return true;
                }
                return false;
            }

            void Tick()
            {
                const auto pending = Poll();
                m_Settling = pending.cancellationPending || pending.probesPending ||
                             pending.pendingPoint.has_value();
                if (pending.diagnostic &&
                    pending.diagnostic->kind == render::SceneSessionErrorKind::Terminal)
                {
                    throw std::runtime_error("poll scene submission: " +
                                             FormatError(*pending.diagnostic));
                }
                if (m_Output.IsPending())
                {
                    m_Output.Settle();
                }
                ReportOutput();
                const auto extent = TakeWindow(m_Window.GetClientExtent());
                const bool minimized = !extent.width || !extent.height;
                if (minimized != m_Minimized && m_Diagnostics)
                {
                    Emit({{"event", minimized ? "minimized" : "restored"}});
                }
                m_Minimized = minimized;
                if (minimized)
                {
                    m_LastAnimationTick.reset();
                }
                if (minimized || pending.cancellationPending || m_Output.IsPending())
                {
                    return;
                }
                const rhi::Extent2D target{extent.width, extent.height};
                const auto info = m_Swapchain.GetInfo();
                if (m_Rebuild || m_Output.NeedsRebuild() || target.width != info.extent.width ||
                    target.height != info.extent.height)
                {
                    if (Take(m_Swapchain.Rebuild(target)) == rhi::RebuildStatus::Deferred)
                    {
                        return;
                    }
                    m_Rebuild = false;
                    m_Output.OnRebuilt();
                }
                auto& queue = m_Device.GetGraphicsQueue();
                if (m_FramePoints[m_FrameSlot] && Take(queue.Query(*m_FramePoints[m_FrameSlot])) !=
                                                      rhi::CompletionStatus::Completed)
                {
                    return;
                }
                ApplyEdit();
                UpdateAnimation();
                const auto probes = m_RequestProbe ? m_Scene.GetProbeRequests(m_ProbeSection)
                                                   : std::vector<render::SceneProbeRequest>{};
                auto view = m_Camera.GetView(m_Swapchain.GetInfo().extent);
                if (m_DirectionalLight)
                {
                    view.directionalLight = kCourtyardLight;
                }
                auto result = m_Session->SubmitView(view, probes, m_Inspect);
                if (const auto* error = std::get_if<render::SceneSessionError>(&result))
                {
                    using Kind = render::SceneSessionErrorKind;
                    if (error->kind == Kind::Retry || error->kind == Kind::CancellationPending)
                    {
                        if (!m_PublishError)
                        {
                            std::cerr << "publish scene submission: " << FormatError(*error)
                                      << '\n';
                        }
                        m_PublishError = FormatError(*error);
                        return;
                    }
                    throw std::runtime_error("publish scene submission: " + FormatError(*error));
                }
                m_PublishError.reset();
                auto frame = Take(std::move(result));
                m_Latest = frame.publication;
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
                const auto* draws = m_Shot ? nullptr : &Draw(view.extent);
                m_Output.Render(*m_Session, std::move(frame), m_Inspect, m_Renderer.get(), draws);
                const auto* output = m_Output.GetLastSubmission();
                const bool submittedOutput = output && output->sceneSequence == m_Latest->sequence;
                if (submittedOutput)
                {
                    m_OutputPublication = m_Latest;
                }
                if (m_Output.GetSceneSequenceWithoutOutput() == m_Latest->sequence)
                {
                    m_WithoutOutput = m_Latest;
                    if (m_Diagnostics)
                    {
                        Emit({{"event", "window-no-output"},
                              {"sceneSubmissionSequence", m_Latest->sequence},
                              {"colorRevision", m_ColorRevision}});
                    }
                }
                // An acquire skip still leaves the scene submission graphics use in flight.
                m_FramePoints[m_FrameSlot] = submittedOutput ? output->point : m_Latest->point;
                m_FrameSlot = (m_FrameSlot + 1) % m_FramePoints.size();
                ReportOutput();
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
                auto result = m_Session->Poll();
                for (auto& probe : result.probes)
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
                }
                return std::move(result.settlement);
            }

            void Close(std::exception_ptr& failure)
            {
                const auto deadline = Clock::now() + kShutdownBudget;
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
                            if (closed.canDestroy)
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
                            output && !output->presentation)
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

            void Control(const char* name)
            {
                if (m_Diagnostics && ImGui::IsItemVisible())
                {
                    const auto low = ImGui::GetItemRectMin();
                    const auto high = ImGui::GetItemRectMax();
                    Emit({{"event", "control"},
                          {"name", name},
                          {"rect", {low.x, low.y, high.x, high.y}}});
                }
            }

            const ImDrawData& Draw(rhi::Extent2D extent)
            {
                m_InputExtent = extent;
                auto& io = ImGui::GetIO();
                io.DisplaySize = {static_cast<float>(extent.width),
                                  static_cast<float>(extent.height)};
                const auto now = Clock::now();
                io.DeltaTime =
                    std::max(0.001f, std::chrono::duration<float>(now - m_LastDraw).count());
                m_LastDraw = now;
                ImGui::NewFrame();
                ImGui::SetNextWindowPos({12, 12});
                ImGui::SetNextWindowSize(
                    {std::min(376.0f, std::max(1.0f, io.DisplaySize.x * 0.43f)),
                     std::max(1.0f, io.DisplaySize.y - 24)});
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
                ImGui::TextWrapped(
                    "Viewport: left drag orbits, middle/right drag pans, wheel zooms.");
                if (ImGui::Button("Reset camera"))
                {
                    m_Camera.Reset();
                }
                Control("Reset camera");
                if (!m_Scene.IsFixture())
                {
                    ImGui::SameLine();
                    ImGui::Checkbox("Directional light", &m_DirectionalLight);
                    Control("Directional light");
                    if (ImGui::Checkbox("Animate sculpture", &m_PlayAnimation))
                    {
                        m_LastAnimationTick.reset();
                    }
                    Control("Animate sculpture");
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
                    Control(axes[axis]);
                    ImGui::SameLine();
                }
                if (ImGui::Button("Apply"))
                {
                    m_Edit.emplace(selected.id, m_Draft);
                }
                Control("Apply");
                auto enabled = selected.rasterEnabled;
                if (ImGui::Checkbox("Raster enabled", &enabled))
                {
                    m_Edit.emplace(selected.id, enabled);
                }
                Control("Raster enabled");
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
                Control("Read GPU");
                ImGui::SameLine();
                if (ImGui::Checkbox("Inspect graphs", &m_Inspect) && m_Inspect)
                {
                    m_RequestProbe = true;
                }
                Control("Inspect graphs");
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
                Control(instance.label);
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
                        Control(std::format("Section {} {}", section, labels[i]).c_str());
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
                                PresentName(output->presentation));
                }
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
                        devtools::DrawGraphInspector(devtools::GraphInspection{
                            "Scene", m_Scene.GetName(), labels, (*graph)->graph, &(*graph)->run});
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
                            "Output", "Swapchain", labels, *output->graph, &output->run});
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
                            {"revision", receipt.revision},
                            {"point", receipt.point.GetValue()},
                            {"bytes", receipt.uploadBytes},
                            {"uploads", receipt.uploadCounts},
                            {"colorRevision", m_ColorRevision},
                            {"geometryUploads", m_Raster.geometryUploads},
                            {"geometryBytes", m_Raster.geometryUploadBytes},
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
                    const auto point = value->transformedPoint;
                    const auto rgba = value->baseColor;
                    record.update({{"geometry", ObjectId(value->geometry)},
                                   {"material", ObjectId(value->material)},
                                   {"rasterEnabled", value->IsRasterEnabled()},
                                   {"rgba", {rgba.x, rgba.y, rgba.z, rgba.w}},
                                   {"transformedPoint", {point.x, point.y, point.z, point.w}}});
                }
                else
                {
                    record["error"] = FormatError(std::get<render::SceneSessionError>(probe.value));
                }
                Emit(record);
            }

            void ReportOutput()
            {
                const auto& output = m_Output.GetLastSubmission();
                if (!m_Diagnostics || !output || !output->presentation ||
                    m_ReportedOutput == output->sceneSequence)
                {
                    return;
                }
                m_ReportedOutput = output->sceneSequence;
                std::vector<std::string> passes;
                if (output->graph)
                {
                    for (const auto pass : output->run.passes)
                    {
                        passes.push_back(output->graph->passes[pass].name);
                    }
                }
                const bool presentExport = std::ranges::any_of(
                    output->run.barriers,
                    [](const rg::RecordedBarrier& barrier)
                    {
                        return !barrier.barrier.beforePass && barrier.barrier.texture &&
                               barrier.barrier.texture->after == rhi::ImageLayout::Present;
                    });
                Json record{{"event", "window-output"},
                            {"scene", output->scene},
                            {"sceneSubmissionSequence", output->sceneSequence},
                            {"sceneSubmissionPoint", output->scenePoint.GetValue()},
                            {"colorRevision", output->colorRevision},
                            {"outputSubmissionPoint", output->point.GetValue()},
                            {"generation", output->target.generation},
                            {"extent", {output->target.extent.width, output->target.extent.height}},
                            {"draws", output->drawCount},
                            {"graph", output->graph.has_value()},
                            {"passes", passes},
                            {"presentExport", presentExport},
                            {"status", PresentName(output->presentation)}};
                if (m_Shot && output->graph)
                {
                    record["graphSnapshot"] = DescribeGraph(*output->graph, output->run);
                    record["targetFormat"] = output->target.format;
                }
                Emit(record);
            }

            struct SectionMaterial
            {
                uint32_t section;
                std::optional<render::MaterialId> material;
            };

            using Edit = std::variant<glm::vec3, bool, SectionMaterial>;

            platform::Win32Window& m_Window;
            rhi::Device& m_Device;
            rhi::Swapchain& m_Swapchain;
            WindowOutput m_Output;
            bool m_Diagnostics;
            std::optional<CourtyardShot> m_Shot;
            std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> m_Context;
            std::unique_ptr<devtools::ImGuiRenderer> m_Renderer;
            ViewerScene m_Scene;
            OrbitCamera m_Camera;
            glm::vec3 m_Draft;
            std::unique_ptr<render::SceneSession> m_Session;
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
            std::array<std::optional<rhi::SyncPoint>, 2> m_FramePoints;
            size_t m_FrameSlot = 0;
            uint64_t m_ReportedOutput = 0;
            int m_GraphSelection = 1;
            bool m_RequestProbe = true;
            bool m_Edited = false;
            bool m_Inspect = false;
            bool m_DirectionalLight = false;
            bool m_PlayAnimation = false;
            bool m_Minimized = false;
            bool m_Rebuild = false;
            bool m_Settling = false;
            Clock::time_point m_LastDraw = Clock::now();
            std::optional<Clock::time_point> m_LastAnimationTick;
        };
    }

    std::unique_ptr<platform::Win32Window> CreateViewerWindow(const WindowOptions& options)
    {
        const auto extent = options.shot ? platform::ClientExtent{kCourtyardShotExtent.width,
                                                                  kCourtyardShotExtent.height}
                                         : kInitialExtent;
        return TakeWindow(platform::Win32Window::Create(
            {L"OrigoViewerWindow", L"Origo Viewer", extent, options.diagnostics}));
    }

    void RunWindow(platform::Win32Window& window, rhi::Surface& surface, rhi::Device& device,
                   const render::SceneShaderArtifacts& sceneShaders,
                   const std::filesystem::path& imguiShader, const WindowOptions& options)
    {
        const auto extent = TakeWindow(window.GetClientExtent());
        auto swapchain = Take(rhi::Swapchain::Create(device, device.GetGraphicsQueue(), surface,
                                                     {{extent.width, extent.height}}));
        try
        {
            const auto imgui =
                options.shot ? std::vector<std::byte>{} : ReadOverlayShader(imguiShader);
            Host(window, device, swapchain, sceneShaders, imgui, options).Run();
        }
        catch (...)
        {
            if (const auto error = std::move(swapchain).Shutdown())
            {
                std::cerr << "Viewer swapchain cleanup: " << rhi::FormatError(*error) << '\n';
            }
            throw;
        }
        if (const auto error = std::move(swapchain).Shutdown())
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
    }
}
