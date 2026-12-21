#pragma once

#include <origo/core/Require.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <chrono>
#include <filesystem>

namespace origo::checks
{
    namespace rg = rendergraph;
    using core::Require;
    using rhi::tests::Check;
    using rhi::tests::Take;
    using Color = rg::WriteResult<rg::TextureRange>;
    using Pixel = std::array<uint8_t, 4>;

    inline constexpr rhi::BindlessDesc kBindings{128, 4};
    inline constexpr auto kFormat = rhi::TextureFormat::Rgba8Unorm;
    inline constexpr int kNoAdapter = 77;
    inline constexpr uint64_t kWaitNs = 5'000'000'000;
    inline constexpr auto kRetryDelay = std::chrono::milliseconds(5);

    // A rejected return can require both another cancellation and another present.
    struct SettlementDeadline
    {
        const rhi::RhiError* cause = nullptr;
        std::chrono::steady_clock::time_point end =
            std::chrono::steady_clock::now() + std::chrono::nanoseconds(kWaitNs);
        void Retry(std::string_view operation, const rhi::RhiError& error) const;
    };

    template <typename Fn> void MustReject(std::string_view reason, Fn check)
    {
        try
        {
            check();
        }
        catch (const std::runtime_error& error)
        {
            if (reason != error.what())
            {
                throw;
            }
            return;
        }
        throw std::runtime_error("Accepted invalid evidence: " + std::string(reason));
    }

    struct Options
    {
        rhi::BackendKind backend;
        std::optional<rhi::AdapterRequest> adapter;
        std::string_view desktop;
        bool window = false;
    };
    Options Parse(std::span<char*> args);
    std::optional<rhi::Device> OpenDevice(rhi::Instance& instance, const Options& options);
    std::vector<std::byte> ReadShader(const std::filesystem::path& path);
    void Wait(rhi::Device& device, rhi::SyncPoint point);

    struct Frame
    {
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
        rg::TextureVersion Import(rhi::TextureHandle handle, const rhi::TextureDesc& desc,
                                  rg::ImportedResource& state);
        rg::ExecutionPlan Compile();
        rg::ExecutionBatch Record(rhi::Device& device, const rg::ExecutionPlan& plan,
                                  const rg::RecordingOptions& options = {});
    };

    // The image is external to both graphs. Capture the last writer before the reader submits.
    struct Source
    {
        rhi::SyncPoint point;
        uint64_t revision;
    };
    struct Background
    {
        Background(rhi::Device& device, rhi::Extent2D extent, std::span<const std::byte> shader,
                   rhi::TextureFormat output = kFormat);
        Color Produce(Frame& frame, bool quadrants);
        Color Composite(Frame& frame, rg::TextureVersion target);
        Source Published() const;
        Source Imported(const Frame& frame, const rg::ExecutionPlan& plan) const;
        rhi::Extent2D extent;
        rhi::TextureDesc desc;
        rhi::OwnedTexture owner;
        rg::ImportedResource state;
        rhi::OwnedGraphicsPipeline quadrants, composite;
    };

    struct Snapshot
    {
        rg::GraphSnapshot graph;
        rg::GraphRunRecord run;
        Source input;
    };
    void VerifyOutput(rhi::Device& device, const Snapshot& snapshot, Source producer,
                      rhi::SyncPoint output);
    [[noreturn]] void CancelOffscreen(rg::ExecutionBatch& batch, const rhi::RhiError& cause);
    rg::SubmittedGraph Submit(rg::ExecutionBatch& batch,
                              rg::ExecutionObservation* observation = nullptr);
    std::vector<std::byte> ReadPixels(rhi::Device& device, rg::SubmittedGraph& submitted,
                                      rhi::Extent2D extent);
    void CheckPixels(std::span<const std::byte> pixels, rhi::Extent2D extent, bool quadrants);
}
