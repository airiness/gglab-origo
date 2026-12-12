#pragma once

#include <origo/devtools/ImGuiRenderer.h>
#include <origo/platform/WindowEvent.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>

struct ImGuiContext;
struct ImGuiIO;

namespace origo::app
{
    [[nodiscard]] std::vector<std::byte> ReadImGuiShader(const std::filesystem::path& path,
                                                         std::string_view owner);
    void FeedImGuiInput(ImGuiIO& io, const platform::WindowEvent& event);

    // One current context for the lifetime of this session. The owner must settle every
    // batch that references its renderer before destroying the session and then the device.
    class ImGuiSession
    {
    public:
        ImGuiSession(rhi::Device& device, std::span<const std::byte> shader);
        ImGuiSession(const ImGuiSession&) = delete;
        ImGuiSession& operator=(const ImGuiSession&) = delete;

        void UploadFont();
        void BeginFrame(rhi::Extent2D extent);
        [[nodiscard]] devtools::ImGuiRenderer& GetRenderer() { return m_Renderer; }

    private:
        std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> m_Context;
        rhi::Device& m_Device;
        devtools::ImGuiRenderer m_Renderer;
        std::chrono::steady_clock::time_point m_LastDraw = std::chrono::steady_clock::now();
    };
}
