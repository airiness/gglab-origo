#pragma once

#include <origo/render/SceneObjectId.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <variant>

namespace origo::render
{
    struct SceneDesc
    {
        uint32_t instanceCapacity = 0;
        uint32_t geometryCapacity = 0;
        uint32_t materialCapacity = 0;
        uint32_t materialMapCapacity = 0;
    };

    struct MaterialDesc
    {
        std::array<float, 4> linearRgba{};
    };

    enum class SceneErrorKind
    {
        InvalidCapacity,
        NonFiniteColor,
        InvalidScene,
        InvalidId,
        ForeignScene,
        StaleId,
        OutOfCapacity,
        OutOfMemory
    };

    struct SceneError
    {
        SceneErrorKind kind;
        std::string_view operation;
        std::string_view field;
        std::variant<std::monostate, GeometryId, InstanceId, MaterialId> object{};
    };

    // The host serializes edits. Moving a scene transfers ownership of its object IDs.
    class RenderScene
    {
    public:
        [[nodiscard]] static std::variant<RenderScene, SceneError> Create(const SceneDesc& desc);
        ~RenderScene();
        RenderScene(RenderScene&&) noexcept;
        RenderScene& operator=(RenderScene&&) noexcept;

        RenderScene(const RenderScene&) = delete;
        RenderScene& operator=(const RenderScene&) = delete;

        [[nodiscard]] std::variant<MaterialId, SceneError> CreateMaterial(const MaterialDesc& desc);
        [[nodiscard]] std::optional<SceneError>
        SetMaterialColor(MaterialId id, const std::array<float, 4>& linearRgba);
        [[nodiscard]] std::optional<SceneError> DestroyMaterial(MaterialId id);

    private:
        struct Impl;

        explicit RenderScene(std::unique_ptr<Impl> impl);
        [[nodiscard]] std::optional<SceneError>
        ValidateMaterialId(MaterialId id, std::string_view operation) const;

        std::unique_ptr<Impl> m_Impl;
    };
}
