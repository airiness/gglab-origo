#pragma once

#include <origo/math/Math.h>
#include <origo/render/SceneResidency.h>
#include <origo/rendergraph/Execution.h>

#include <array>
#include <memory>
#include <numbers>
#include <optional>
#include <string_view>

namespace origo::render
{
    namespace detail
    {
        class SceneRaster;
        struct SceneColorStorage;
    }

    struct SceneDirectionalLight
    {
        // Finite, nonzero world-space direction from the surface toward the light.
        glm::vec3 towardLight{0, 1, 0};
        // Nonnegative linear scales; their sum must be representable as a finite float.
        float ambient = 0.25f;
        float intensity = 0.75f;
    };

    struct SceneViewDesc
    {
        glm::mat4 worldToView{1.0f};
        float verticalFovRadians = std::numbers::pi_v<float> / 2.0f;
        float nearPlaneMeters = 0.1f;
        rhi::Extent2D extent{};
        std::array<float, 4> clearColor{0, 0, 0, 1};
        // With a light, all raster-enabled geometry must have vertex normals.
        // Without a light, draw material base colors directly.
        std::optional<SceneDirectionalLight> directionalLight{};
        // Optional application pass before export. Draw one full-screen triangle into linear
        // RGBA8 with no depth or pass constants. Push one uint32_t sampled texture index at
        // byte zero for the fragment shader. Keep the pipeline alive through settlement.
        std::optional<rhi::GraphicsPipelineHandle> colorPass{};
    };

    // Total heap slots, including reserved slots and the session's resident table views.
    struct SceneDescriptorCapacityError
    {
        uint64_t required;
        uint64_t capacity;
    };

    struct SceneRasterStats
    {
        uint64_t geometryUploads;
        // Position, index and optional normal streams only. The remaining traffic is separate.
        uint64_t geometryUploadBytes;
        // Direct geometry only. Indirect commands are reported in SceneMeshReceipt.
        uint64_t draws;
        uint64_t triangles;
        uint64_t geometrySectionBytes;
        uint64_t geometryPaddingBytes;
        uint64_t geometryDirectoryBytes;
        uint64_t geometryClearBytes;
        uint64_t geometryClearDispatches;
    };

    enum class SceneOutputEncoding
    {
        Linear,
        Srgb
    };

    // Largest centered rectangle for the complete source. Neither axis may shrink.
    [[nodiscard]] std::optional<rhi::Scissor> FitScene(rhi::Extent2D source, rhi::Extent2D target);

    struct SceneOutputTarget
    {
        rendergraph::TextureVersion version;
        rhi::Extent2D extent;
        rhi::TextureFormat format;
        SceneOutputEncoding encoding = SceneOutputEncoding::Linear;
        // Omit for exact output. Supply the frozen view extent to opt into aspect-preserving
        // upscale with opaque black bars. It must match the entire leased texture.
        std::optional<rhi::Extent2D> fitSource{};
    };

    struct SceneCompositeResult
    {
        rendergraph::WriteResult<rendergraph::TextureRange> output;
        // Graph-local identity and borrowed state. Keep the SceneColor lease alive.
        rendergraph::ImportBinding sceneColor;
    };

    // Keep the lease through output recording and batch settlement. Destroy it before closing
    // the session. One lease can contribute to one output graph.
    class SceneColor
    {
    public:
        SceneColor(SceneColor&&) noexcept = default;
        SceneColor& operator=(SceneColor&&) noexcept = default;

        [[nodiscard]] uint64_t GetContentRevision() const;

    private:
        friend class SceneSession;
        friend class detail::SceneRaster;
        explicit SceneColor(std::shared_ptr<detail::SceneColorStorage> storage);

        std::shared_ptr<detail::SceneColorStorage> m_Storage;
        bool m_Staged = false;
    };
}
