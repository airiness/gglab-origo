#pragma once

#include <origo/math/Math.h>
#include <origo/render/SceneBinding.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace origo::render
{
    class SceneSession;

    namespace detail
    {
        class SceneGpu;
        struct RenderSceneTestAccess;
    }

    struct SceneDesc
    {
        uint32_t instanceCapacity = 0;
        uint32_t geometryCapacity = 0;
        uint32_t materialCapacity = 0;
        uint32_t materialMapCapacity = 0;
    };

    struct MaterialDesc
    {
        glm::vec4 linearRgba{0.0f};
    };

    struct GeometrySection
    {
        uint32_t firstTriangle = 0;
        uint32_t triangleCount = 0;
        MaterialId defaultMaterial;

        bool operator==(const GeometrySection&) const = default;
    };

    struct GeometryDesc
    {
        uint32_t vertexCount = 0;
        uint32_t triangleCount = 0;
        glm::vec3 boundsMin{0.0f};
        glm::vec3 boundsMax{0.0f};
        std::span<const GeometrySection> sections{};
    };

    struct GeometryDataView
    {
        std::span<const glm::vec3> positions{};
        // Each triangle is three indices into positions and normals.
        std::span<const uint32_t> triangleIndices{};
        // Empty, or one normal per position.
        std::span<const glm::vec3> normals{};
    };

    struct MaterialOverride
    {
        uint32_t sectionIndex = 0;
        MaterialId material;
    };

    struct InstanceDesc
    {
        GeometryId geometry;
        glm::mat4 objectToWorld{1.0f};
        bool rasterEnabled = true;
        std::span<const MaterialOverride> materialOverrides{};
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
        OutOfMemory,
        InvalidGeometry,
        InvalidTransform,
        InvalidSection,
        DuplicateOverride,
        InUse,
        ExecutionUnknown
    };

    struct MaterialMapCapacityError
    {
        uint32_t requestedEntries;
        uint32_t capacity;
        uint32_t largestFreeRange;
    };

    struct SceneError
    {
        SceneErrorKind kind;
        std::string_view operation;
        std::string_view field;
        std::variant<std::monostate, GeometryId, InstanceId, MaterialId> object{};
        std::optional<uint32_t> sectionIndex{};
        std::optional<MaterialMapCapacityError> materialMap{};
    };

    // Work performed while a host-selected batch is open, including failed edits and
    // reclamation during publication or collection. No additional scene scans are made.
    struct SceneWorkCounts
    {
        uint64_t findVisits = 0;
        uint64_t mergeVisits = 0;
        uint64_t statsVisits = 0;
        uint64_t allocations = 0;
        uint64_t resizes = 0;
        uint64_t releases = 0;
        uint64_t allocatedEntries = 0;
        uint64_t retiredEntries = 0;
        uint64_t reclaimedEntries = 0;
        uint64_t releaseReferenceVisits = 0;
        uint64_t sectionVisits = 0;
        uint64_t overrideChecks = 0;
        uint64_t editAttempts = 0;
        uint64_t failedEdits = 0;
        std::optional<SceneErrorKind> lastFailure;
        std::optional<uint32_t> failedSection;
        std::optional<uint32_t> requestedEntries;
        std::optional<uint32_t> freeEntries;
        std::optional<uint32_t> largestFreeRange;
        uint64_t instanceSlots = 0;
        uint64_t dirtyInstances = 0;
        uint64_t mapInstanceSlots = 0;
        uint64_t mapSections = 0;
        uint64_t rasterSlots = 0;
        uint64_t enabledInstances = 0;
        uint64_t rasterSections = 0;

        bool operator==(const SceneWorkCounts&) const = default;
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

        // A nested begin fails without resetting the active batch. End consumes the summary.
        // Without instrumentation Begin returns false and End returns no summary.
        [[nodiscard]] bool BeginWorkCounts() noexcept;
        [[nodiscard]] std::optional<SceneWorkCounts> EndWorkCounts() noexcept;

        [[nodiscard]] std::variant<MaterialId, SceneError> CreateMaterial(const MaterialDesc& desc);
        [[nodiscard]] std::optional<SceneError> SetMaterialColor(MaterialId id,
                                                                 const glm::vec4& linearRgba);
        [[nodiscard]] std::optional<SceneError> DestroyMaterial(MaterialId id);

        // The single-argument overload creates geometry metadata for scene probes.
        // Both overloads copy their input spans during the call.
        [[nodiscard]] std::variant<GeometryId, SceneError> CreateGeometry(const GeometryDesc& desc);
        [[nodiscard]] std::variant<GeometryId, SceneError> CreateGeometry(const GeometryDesc& desc,
                                                                          GeometryDataView data);
        [[nodiscard]] std::optional<SceneError> DestroyGeometry(GeometryId id);

        [[nodiscard]] std::variant<InstanceId, SceneError> CreateInstance(const InstanceDesc& desc);
        [[nodiscard]] std::optional<SceneError> DestroyInstance(InstanceId id);
        [[nodiscard]] std::optional<SceneError> SetTransform(InstanceId id,
                                                             const glm::mat4& objectToWorld);
        [[nodiscard]] std::optional<SceneError> SetRasterEnabled(InstanceId id, bool enabled);
        // An empty material restores the geometry's default for the section.
        // If requested, the edit is empty on rejection or an unchanged override.
        [[nodiscard]] std::optional<SceneError>
        SetMaterialOverride(InstanceId id, uint32_t sectionIndex,
                            std::optional<MaterialId> material,
                            std::optional<SceneOverrideEdit>* acceptedEdit = nullptr);
        // The overrides address the new geometry and replace the previous overrides.
        [[nodiscard]] std::optional<SceneError>
        SetInstanceGeometry(InstanceId id, GeometryId geometry,
                            std::span<const MaterialOverride> overrides = {});

    private:
        std::variant<InstanceId, SceneError> InsertInstance(const InstanceDesc& desc);
        std::optional<SceneError> RemoveInstance(InstanceId id);
        std::optional<SceneError> ReplaceGeometry(InstanceId id, GeometryId geometry,
                                                  std::span<const MaterialOverride> overrides);

        friend class SceneSession;
        friend class detail::SceneGpu;
        friend struct detail::RenderSceneTestAccess;
        struct Impl;

        explicit RenderScene(std::unique_ptr<Impl> impl);
        [[nodiscard]] std::variant<GeometryId, SceneError>
        CreateGeometryInternal(const GeometryDesc& desc, const GeometryDataView* data);

        std::unique_ptr<Impl> m_Impl;
    };
}
