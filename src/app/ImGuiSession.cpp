#include <origo/app/ImGuiSession.h>

#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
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
