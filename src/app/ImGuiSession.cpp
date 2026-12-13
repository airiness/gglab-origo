#include <origo/app/ImGuiSession.h>

#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/devtools/ImGuiInput.h>
#include <origo/rhi/RhiError.h>

#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <format>
#include <iostream>
#include <thread>

#include <imgui.h>

namespace origo::app
{
    namespace rg = rendergraph;
    namespace
    {
        using Clock = std::chrono::steady_clock;

        ImGuiContext* CreateContext()
        {
            core::Require(!ImGui::GetCurrentContext(), "Another ImGui session is still active");
            return ImGui::CreateContext();
        }

        ImGuiKey TranslateKey(platform::Key key)
        {
            switch (key)
            {
            case platform::Key::Backspace:
                return ImGuiKey_Backspace;
            case platform::Key::Tab:
                return ImGuiKey_Tab;
            case platform::Key::Enter:
                return ImGuiKey_Enter;
            case platform::Key::Escape:
                return ImGuiKey_Escape;
            case platform::Key::Space:
                return ImGuiKey_Space;
            case platform::Key::End:
                return ImGuiKey_End;
            case platform::Key::Home:
                return ImGuiKey_Home;
            case platform::Key::Left:
                return ImGuiKey_LeftArrow;
            case platform::Key::Up:
                return ImGuiKey_UpArrow;
            case platform::Key::Right:
                return ImGuiKey_RightArrow;
            case platform::Key::Down:
                return ImGuiKey_DownArrow;
            case platform::Key::Delete:
                return ImGuiKey_Delete;
            case platform::Key::A:
                return ImGuiKey_A;
            case platform::Key::C:
                return ImGuiKey_C;
            case platform::Key::V:
                return ImGuiKey_V;
            case platform::Key::X:
                return ImGuiKey_X;
            case platform::Key::Y:
                return ImGuiKey_Y;
            case platform::Key::Z:
                return ImGuiKey_Z;
            default:
                return ImGuiKey_None;
            }
        }

    }

    std::vector<std::byte> ReadImGuiShader(const std::filesystem::path& path,
                                           std::string_view owner)
    {
        auto loaded = core::ReadBinaryFile(path);
        if (const auto* error = std::get_if<core::BinaryFileError>(&loaded))
        {
            const auto reason = *error == core::BinaryFileError::Open ? "open" : "read";
            throw std::runtime_error(
                std::format("cannot {} {} overlay shader {}", reason, owner, path.string()));
        }
        auto& bytes = std::get<std::vector<std::byte>>(loaded);
        core::Require(!bytes.empty(), std::format("{} overlay shader is empty", owner));
        return std::move(bytes);
    }

    void FeedImGuiInput(ImGuiIO& io, const platform::WindowEvent& event)
    {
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
            switch (key->key)
            {
            case platform::Key::Shift:
                io.AddKeyEvent(ImGuiMod_Shift, key->pressed);
                break;
            case platform::Key::Control:
                io.AddKeyEvent(ImGuiMod_Ctrl, key->pressed);
                break;
            case platform::Key::Alt:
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

    ImGuiSession::ImGuiSession(rhi::Device& device, std::span<const std::byte> shader)
        : m_Context(CreateContext(), ImGui::DestroyContext), m_Device(device),
          m_Renderer(device, shader)
    {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendRendererName = "Origo";
        io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        ImGui::StyleColorsDark();
    }

    void ImGuiSession::UploadFont()
    {
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
        auto& fonts = *ImGui::GetIO().Fonts;
        const auto staging = m_Renderer.AddFontUpload({graph, imports, callbacks}, fonts);
        std::vector<rg::RecordedReadback> readbacks;
        std::vector<rg::CaptureReadback> captures;
        auto plan = graph.Compile();
        if (const auto* error = std::get_if<rg::GraphDiagnostic>(&plan))
        {
            throw std::runtime_error(
                std::format("font graph diagnostic {}", static_cast<int>(error->code)));
        }
        auto recorded =
            rg::RecordOffscreen(std::get<rg::ExecutionPlan>(plan), m_Device, imports, callbacks);
        if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
        auto& batch = std::get<rg::ExecutionBatch>(recorded);
        auto result = batch.GetRecordingError()
                          ? decltype(batch.Submit(readbacks, captures)){*batch.GetRecordingError()}
                          : batch.Submit(readbacks, captures);
        if (!std::holds_alternative<rhi::SyncPoint>(result))
        {
            constexpr auto kCancellationTimeout = std::chrono::seconds(5);
            constexpr auto kRetryInterval = std::chrono::milliseconds(5);
            const auto deadline = Clock::now() + kCancellationTimeout;
            while (batch.HasPendingList())
            {
                static_cast<void>(batch.Cancel());
                if (batch.HasPendingList() && Clock::now() >= deadline)
                {
                    std::cerr << "ImGui shutdown timed out: font upload cancellation" << std::endl;
                    std::_Exit(EXIT_FAILURE);
                }
                if (batch.HasPendingList())
                {
                    std::this_thread::sleep_for(kRetryInterval);
                }
            }
            const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&result);
            throw std::runtime_error(
                rhi::FormatError(rejected ? rejected->error : std::get<rhi::RhiError>(result)));
        }
        fonts.ClearTexData();
    }

    void ImGuiSession::BeginFrame(rhi::Extent2D extent)
    {
        auto& io = ImGui::GetIO();
        io.DisplaySize = {static_cast<float>(extent.width), static_cast<float>(extent.height)};
        const auto now = Clock::now();
        io.DeltaTime = std::max(0.001f, std::chrono::duration<float>(now - m_LastDraw).count());
        m_LastDraw = now;
        ImGui::NewFrame();
    }
}
