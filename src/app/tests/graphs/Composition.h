#pragma once
#include "GraphChecks.h"
#include <origo/core/Platform.h>
#include <origo/devtools/ImGuiRenderer.h>
#include <imgui.h>

namespace origo::rhi::test
{
    class TestDevice;
}
namespace origo::checks
{
    struct Composition
    {
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context{
            ImGui::CreateContext(), ImGui::DestroyContext};
        devtools::ImGuiRenderer renderer;
        std::optional<Snapshot> previous;
        Composition(rhi::Device& device, std::span<const std::byte> shader,
                    rhi::test::TestDevice* fixture = nullptr);
        std::optional<devtools::ImGuiDrawPass> Panel(Frame& frame, Color base,
                                                     rhi::TextureFormat format, rhi::Extent2D size,
                                                     bool visible);
        void Retain(rhi::Device& device, Snapshot snap, rg::ExecutionBatch& batch, Source source,
                    rhi::SyncPoint point, size_t draws);
    };
#if ORIGO_PLATFORM(WINDOWS)
    void CheckWindowSettlement(std::span<const std::byte> shader, std::span<const std::byte> imgui);
    int RunWindow(const Options& options, std::span<const std::byte> shader,
                  std::span<const std::byte> imgui);
#endif
}
