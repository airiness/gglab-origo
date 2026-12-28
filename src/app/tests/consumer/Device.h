#pragma once

#include <origo/core/Require.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/Instance.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <source_location>

namespace consumer
{
    namespace rg = origo::rendergraph;
    namespace rhi = origo::rhi;
    using origo::core::Require;

    template <typename T, typename... Errors>
    T Take(std::variant<T, Errors...> result,
           std::source_location call = std::source_location::current())
    {
        if (result.index())
        {
            if constexpr ((std::is_same_v<Errors, rhi::RhiError> || ...))
            {
                if (const auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    throw std::runtime_error(rhi::FormatError(*error));
                }
            }
            throw std::runtime_error(std::string(call.function_name()) + " line " +
                                     std::to_string(call.line()) + " failed with result index " +
                                     std::to_string(result.index()));
        }
        return std::get<0>(std::move(result));
    }

    // A failed test must not unwind through a borrowed resource still owned by the GPU.
    inline constexpr auto kTimeout = std::chrono::seconds(10);
    [[noreturn]] inline void StopPending(const char* message)
    {
        std::cerr << message << '\n';
        std::_Exit(EXIT_FAILURE);
    }

    void Run(rhi::Device& device, bool pressure);
    void Cancel(rg::ExecutionBatch& batch);
    void Complete(rhi::Queue& queue, rhi::SyncPoint point);
    rg::SubmittedGraph Submit(rg::ExecutionBatch& batch,
                              rg::ExecutionObservation* observation = nullptr);

    inline constexpr rhi::Extent2D kExtent{64, 64};
    using Pixel = std::array<uint8_t, 4>;

    // The business result uses a normal copy pass, even with every observer removed.
    struct Readback
    {
        explicit Readback(rhi::Device& device);
        rg::TextureVersion Import();
        void Copy(rg::TextureVersion source);
        void Check(const rg::SubmittedGraph& submitted, bool scene);

        rhi::Device& device;
        const rhi::TextureDesc desc{
            kExtent.width, kExtent.height, rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySource, "Host color"};
        rhi::OwnedTexture color;
        rg::ImportedResource state;
        rhi::CopyFootprint footprint;
        rhi::OwnedBuffer buffer;
        rg::ImportedResource host;
        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
    };
}
