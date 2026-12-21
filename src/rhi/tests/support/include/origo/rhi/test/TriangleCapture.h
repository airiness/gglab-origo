#pragma once

#include <origo/rhi/Instance.h>

#include <string_view>

namespace origo::rhi::tests
{
    inline constexpr Extent2D kTriangleExtent{7, 5};
    inline const TextureDesc kTriangleColor{kTriangleExtent.width, kTriangleExtent.height,
                                            TextureFormat::Rgba8Unorm};
    inline constexpr std::array kTriangleClear{0.0f, 0.0f, 0.0f, 1.0f};

    struct TriangleCapture
    {
        Device& device;
        GraphicsPipelineHandle pipeline;
        BufferHandle readback;
        uint64_t bufferBytes;
        BufferImageLayout layout;

        void Read(SyncPoint point, const ReadbackRecord& record) const;
    };

    enum class TrianglePath
    {
        Manual,
        Graph
    };

    using TriangleWindow = int (*)(BackendKind, const std::optional<AdapterRequest>&,
                                   std::string_view, std::optional<BindlessDesc>,
                                   OwnedGraphicsPipeline (*)(Device&, TextureFormat));

    // The two executables share the shader and output format. Each records its own submission.
    int RunTriangle(int argc, char** argv, TrianglePath path,
                    void (*draw)(const TriangleCapture&, std::string_view timing),
                    TriangleWindow window = nullptr);
}
