#include "WindowHost.h"

#include "../ViewerDiagnostics.h"
#include "../ViewerError.h"
#include "../ViewerScene.h"
#include "../WindowOutput.h"

#include <origo/devtools/GraphInspector.h>
#include <origo/devtools/ImGuiInput.h>

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cstdlib>
#include <fstream>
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

        std::vector<char> ReadShader(const std::filesystem::path& path)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
            {
                throw std::runtime_error("cannot open Viewer overlay shader " + path.string());
            }
            std::vector<char> bytes(std::istreambuf_iterator<char>{file}, {});
            Require(!bytes.empty(), "Viewer overlay shader is empty");
            return bytes;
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
                    Describe(rejected ? rejected->error : std::get<rhi::RhiError>(result)));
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

        class Host
        {
        public:
            Host(platform::Win32Window& window, rhi::Device& device, rhi::Swapchain& swapchain,
                 const render::SceneShaderArtifacts& shaders, std::span<const std::byte> imgui,
                 bool diagnostics)
                : m_Window(window), m_Device(device), m_Swapchain(swapchain),
                  m_Output(device, swapchain), m_Diagnostics(diagnostics),
                  m_Context(ImGui::CreateContext(), ImGui::DestroyContext),
                  m_Renderer(device, imgui), m_Scene(ViewerScene::Create()),
                  m_Draft(m_Scene.GetSelected().translation),
                  m_Session(Take(render::SceneSession::Create(device, m_Scene.GetScene(), shaders)))
            {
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
                    UploadFont(m_Device, m_Renderer);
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
                    }
                    FeedInput(event);
                }
                return true;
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
                                             Describe(*pending.diagnostic));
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
                const auto probes = m_Scene.GetProbeRequests();
                const auto requests = m_RequestProbe
                                          ? std::span<const render::SceneProbeRequest>(probes)
                                          : std::span<const render::SceneProbeRequest>{};
                auto result = m_Session->Publish(requests, m_Inspect);
                if (const auto* error = std::get_if<render::SceneSessionError>(&result))
                {
                    using Kind = render::SceneSessionErrorKind;
                    if (error->kind == Kind::Retry || error->kind == Kind::CancellationPending)
                    {
                        if (!m_PublishError)
                        {
                            std::cerr << "publish scene submission: " << Describe(*error) << '\n';
                        }
                        m_PublishError = Describe(*error);
                        return;
                    }
                    throw std::runtime_error("publish scene submission: " + Describe(*error));
                }
                m_PublishError.reset();
                m_Latest = Take(std::move(result));
                m_RequestProbe = m_Latest->probeStatus == render::SceneProbeStatus::BudgetFull;
                if (m_Latest->probeStatus == render::SceneProbeStatus::Submitted)
                {
                    m_RequestedSequence = m_Latest->sequence;
                    m_ProbePublication = m_Latest;
                }
                if (m_Edited)
                {
                    m_LastEdit = m_Latest;
                    m_Edited = false;
                }
                if (m_Diagnostics)
                {
                    ReportPublication();
                }
                const auto& draws = Draw(m_Swapchain.GetInfo().extent);
                m_Output.Render(*m_Latest, m_Inspect, &m_Renderer, &draws);
                const auto& output = m_Output.GetLastSubmission();
                if (m_Output.GetSceneSequenceWithoutOutput() == m_Latest->sequence)
                {
                    m_WithoutOutput = m_Latest;
                    if (m_Diagnostics)
                    {
                        Emit({{"event", "window-no-output"},
                              {"sceneSubmissionSequence", m_Latest->sequence}});
                    }
                }
                // An acquire skip still leaves the scene submission graphics use in flight.
                m_FramePoints[m_FrameSlot] = output && output->sceneSequence == m_Latest->sequence
                                                 ? output->point
                                                 : m_Latest->point;
                m_FrameSlot = (m_FrameSlot + 1) % m_FramePoints.size();
                ReportOutput();
            }

            void ApplyEdit()
            {
                if (!m_Edit)
                {
                    return;
                }
                const auto [key, translation] = *m_Edit;
                m_Edit.reset();
                m_Scene.Select(key);
                const auto previous = m_Scene.GetSelected().translation;
                if (const auto error = m_Scene.SetSelectedTranslation(translation))
                {
                    m_EditError = Describe(*error);
                    return;
                }
                m_EditError.reset();
                m_Edited |= previous != translation;
                m_RequestProbe = true;
                if (m_Diagnostics)
                {
                    Emit({{"event", "edit"},
                          {"key", m_Scene.GetSelected().name},
                          {"instance", ObjectId(m_Scene.GetSelected().id)},
                          {"translation", {translation.x, translation.y, translation.z}}});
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
                        auto closed = m_Session->Close();
                        pendingScenePoint = closed.settlement.pendingPoint;
                        static_cast<void>(Poll());
                        if (closed.canDestroy && !m_Output.IsPending())
                        {
                            if (!failure && closed.status == render::SceneCloseStatus::Faulted)
                            {
                                const auto reason = closed.settlement.diagnostic
                                                        ? Describe(*closed.settlement.diagnostic)
                                                        : "scene session faulted";
                                failure = std::make_exception_ptr(
                                    std::runtime_error("close scene submission: " + reason));
                            }
                            m_Session.reset();
                            return;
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
                    {std::max(1.0f, io.DisplaySize.x - 24), std::max(1.0f, io.DisplaySize.y - 24)});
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
                ImGui::End();
                ImGui::Render();
                return *ImGui::GetDrawData();
            }

            void DrawControls()
            {
                const auto state = m_Session->GetState();
                ImGui::Text("two-instances | Scene %llu",
                            static_cast<unsigned long long>(state.sceneId));
                for (const auto& instance : m_Scene.GetInstances())
                {
                    const auto* label = instance.key == InstanceKey::Left ? "Left" : "Right";
                    if (ImGui::Selectable(label, m_Scene.GetSelected().id == instance.id,
                                          ImGuiSelectableFlags_None, {100, 0}))
                    {
                        m_Scene.Select(instance.key);
                        m_Draft = instance.translation;
                        m_EditError.reset();
                    }
                    Control(label);
                    ImGui::SameLine();
                }
                const auto& selected = m_Scene.GetSelected();
                ImGui::Text("Slot %u | Generation %u", selected.id.GetSlot(),
                            selected.id.GetGeneration());
                ImGui::Text("Accepted translation  (%.3f, %.3f, %.3f)", selected.translation.x,
                            selected.translation.y, selected.translation.z);
                const std::array axes{"X", "Y", "Z"};
                for (int axis = 0; axis < 3; ++axis)
                {
                    ImGui::SetNextItemWidth(86);
                    ImGui::InputFloat(axes[axis], &m_Draft[axis], 0, 0, "%.3f",
                                      ImGuiInputTextFlags_AutoSelectAll);
                    Control(axes[axis]);
                    ImGui::SameLine();
                }
                if (ImGui::Button("Apply"))
                {
                    m_Edit.emplace(selected.key, m_Draft);
                }
                Control("Apply");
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
                    ImGui::Text("Point %llu | source scene submission #%llu | %u x %u | generation "
                                "%llu | %s",
                                static_cast<unsigned long long>(output->point.GetValue()),
                                static_cast<unsigned long long>(output->sceneSequence),
                                output->target.extent.width, output->target.extent.height,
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
                            Describe(std::get<render::SceneSessionError>(probe.value)).c_str());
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
                    const auto& publication = m_GraphSelection == 0   ? m_Latest
                                              : m_GraphSelection == 1 ? m_ProbePublication
                                                                      : m_WithoutOutput;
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
                            "Scene", "two-instances", labels, (*graph)->graph, &(*graph)->run});
                    }
                    else
                    {
                        devtools::DrawGraphInspector(std::nullopt);
                        if (publication)
                        {
                            if (const auto* error =
                                    std::get_if<render::SceneError>(&publication->graphDiagnostics))
                            {
                                ImGui::TextWrapped("%s", Describe(*error).c_str());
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

            void ReportPublication() const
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
                Emit({{"event", "window-publication"},
                      {"scene", receipt.sceneId},
                      {"sequence", receipt.sequence},
                      {"revision", receipt.revision},
                      {"point", receipt.point.GetValue()},
                      {"bytes", receipt.uploadBytes},
                      {"uploads", receipt.uploadCounts},
                      {"graph", graph && *graph},
                      {"hostRead", hostRead},
                      {"probeStatus", static_cast<int>(receipt.probeStatus)}});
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
                    record["error"] = Describe(std::get<render::SceneSessionError>(probe.value));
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
                Emit({{"event", "window-output"},
                      {"scene", output->scene},
                      {"sceneSubmissionSequence", output->sceneSequence},
                      {"sceneSubmissionPoint", output->scenePoint.GetValue()},
                      {"outputSubmissionPoint", output->point.GetValue()},
                      {"generation", output->target.generation},
                      {"extent", {output->target.extent.width, output->target.extent.height}},
                      {"draws", output->drawCount},
                      {"graph", output->graph.has_value()},
                      {"passes", passes},
                      {"presentExport", presentExport},
                      {"status", PresentName(output->presentation)}});
            }

            platform::Win32Window& m_Window;
            rhi::Device& m_Device;
            rhi::Swapchain& m_Swapchain;
            WindowOutput m_Output;
            bool m_Diagnostics;
            std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> m_Context;
            devtools::ImGuiRenderer m_Renderer;
            ViewerScene m_Scene;
            glm::vec3 m_Draft;
            std::unique_ptr<render::SceneSession> m_Session;
            std::optional<std::pair<InstanceKey, glm::vec3>> m_Edit;
            std::optional<std::string> m_EditError;
            std::optional<std::string> m_PublishError;
            std::optional<render::ScenePublishReceipt> m_Latest;
            std::optional<render::ScenePublishReceipt> m_LastEdit;
            std::optional<render::ScenePublishReceipt> m_ProbePublication;
            std::optional<render::ScenePublishReceipt> m_WithoutOutput;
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
            bool m_Minimized = false;
            bool m_Rebuild = false;
            bool m_Settling = false;
            Clock::time_point m_LastDraw = Clock::now();
        };
    }

    std::unique_ptr<platform::Win32Window> CreateViewerWindow(bool background)
    {
        return TakeWindow(platform::Win32Window::Create(
            {L"OrigoViewerWindow", L"Origo Viewer", kInitialExtent, background}));
    }

    void RunWindow(platform::Win32Window& window, rhi::Surface& surface, rhi::Device& device,
                   const render::SceneShaderArtifacts& sceneShaders,
                   const std::filesystem::path& imguiShader, bool diagnostics)
    {
        const auto extent = TakeWindow(window.GetClientExtent());
        auto swapchain = Take(rhi::Swapchain::Create(device, device.GetGraphicsQueue(), surface,
                                                     {{extent.width, extent.height}}));
        try
        {
            const auto imgui = ReadShader(imguiShader);
            Host(window, device, swapchain, sceneShaders, std::as_bytes(std::span(imgui)),
                 diagnostics)
                .Run();
        }
        catch (...)
        {
            if (const auto error = std::move(swapchain).Shutdown())
            {
                std::cerr << "Viewer swapchain cleanup: " << Describe(*error) << '\n';
            }
            throw;
        }
        if (const auto error = std::move(swapchain).Shutdown())
        {
            throw std::runtime_error(Describe(*error));
        }
    }
}
