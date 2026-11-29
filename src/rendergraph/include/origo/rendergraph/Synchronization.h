#pragma once

#include <origo/rendergraph/Capture.h>

namespace origo::rendergraph
{
    enum class Boundary
    {
        Import,
        Pass,
        Export,
        Capture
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
        std::optional<rhi::AccessScope> last;
        GpuAccessHistory gpu;
    };

    struct CaptureBarriers
    {
        std::vector<PlannedBarrier> beforeCopy;
        std::vector<PlannedBarrier> afterCopy;
    };

    struct SynchronizationPlan
    {
        std::vector<GpuHazard> hazards;
        std::vector<PlannedBarrier> barriers;
        // Same order as the logical plan's resources. Textures have disjoint range states.
        std::vector<std::vector<FinalAccess>> finalAccess;
        // Same order as the resolved captures.
        std::vector<CaptureBarriers> captures;
    };

    [[nodiscard]] std::variant<SynchronizationPlan, GraphDiagnostic>
    PlanSynchronization(const ExecutionPlan& plan,
                        std::span<const std::vector<FinalAccess>> transientAccess = {},
                        std::span<const PlannedCapture> captures = {});
    struct ResourceLifetime
    {
        PassIndex first;
        PassIndex last;
    };

    struct GraphSnapshot
    {
        uint32_t schemaVersion = 2;
        std::vector<PlannedResource> resources;
        std::vector<PlannedPass> passes;
        std::vector<PlannedAccess> exports;
        std::vector<std::vector<ContentSource>> finalContents;
        std::vector<std::optional<ResourceLifetime>> lifetimes;
        SynchronizationPlan synchronization;
    };

    [[nodiscard]] std::variant<GraphSnapshot, GraphDiagnostic>
    SnapshotGraph(const ExecutionPlan& plan);

    [[nodiscard]] std::string DumpSynchronization(const SynchronizationPlan& plan);
}
