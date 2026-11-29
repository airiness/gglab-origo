#pragma once

#include <origo/rendergraph/Graph.h>

namespace origo::rendergraph
{
    enum class Boundary
    {
        Import,
        Pass,
        Export
    };

    struct AccessLocation
    {
        Boundary boundary;
        size_t index;      // Resource, pass, or export index.
        size_t access = 0; // Pass-local access index.
        bool operator==(const AccessLocation&) const = default;
    };

    enum class HazardKind
    {
        ReadAfterWrite,
        WriteAfterRead,
        WriteAfterWrite,
        LayoutTransition,
        Visibility
    };

    struct GpuHazard
    {
        HazardKind kind;
        ResourceIndex resource;
        AccessLocation earlier;
        AccessLocation later;
        ResourceRange physicalRange;
    };

    struct PlannedBarrier
    {
        ResourceIndex resource;
        std::optional<PassIndex> beforePass; // Empty for graph exports.
        ResourceRange physicalRange;
        rhi::AccessScope source;
        rhi::AccessScope destination;
        std::optional<rhi::TextureTransition> texture;
        std::vector<size_t> hazards;
    };

    struct FinalAccess
    {
        ResourceRange range;
        std::optional<rhi::ImageLayout> layout;
        std::vector<rhi::AccessScope> scopes;
    };

    struct SynchronizationPlan
    {
        std::vector<GpuHazard> hazards;
        std::vector<PlannedBarrier> barriers;
        // Same order as the logical plan's resources. Textures have disjoint range states.
        std::vector<std::vector<FinalAccess>> finalAccess;
    };

    [[nodiscard]] std::variant<SynchronizationPlan, GraphDiagnostic>
    PlanSynchronization(const ExecutionPlan& plan,
                        std::span<const std::vector<FinalAccess>> transientAccess = {});
    [[nodiscard]] std::string DumpSynchronization(const SynchronizationPlan& plan);
}
