#pragma once

#include <origo/math/Math.h>
#include <origo/rendergraph/Execution.h>

#include <array>
#include <memory>
#include <numbers>

namespace origo::render
{
    namespace detail
    {
        class SceneRaster;
        struct SceneColorStorage;
    }

    struct SceneViewDesc
    {
        glm::mat4 worldToView{1.0f};
        float verticalFovRadians = std::numbers::pi_v<float> / 2.0f;
        float nearPlaneMeters = 0.1f;
        rhi::Extent2D extent{};
        std::array<float, 4> clearColor{0, 0, 0, 1};
    };

    struct SceneRasterStats
    {
        uint64_t geometryUploads;
        uint64_t geometryUploadBytes;
        uint64_t draws;
        uint64_t triangles;
    };

    enum class SceneOutputEncoding
    {
        Linear,
        Srgb
    };

    struct SceneOutputTarget
    {
        rendergraph::TextureVersion version;
        rhi::Extent2D extent;
        rhi::TextureFormat format;
        SceneOutputEncoding encoding = SceneOutputEncoding::Linear;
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
