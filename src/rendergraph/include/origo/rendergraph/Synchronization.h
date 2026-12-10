#pragma once

#include <origo/rendergraph/Graph.h>

namespace origo::rendergraph
{
    enum class Boundary
    {
        Import,
        Pass,
        Export,
        Observation,
        ObservationRestore
    };

    struct AccessLocation
    {
        Boundary boundary;
        size_t index;      // Resource, pass, export, or observation index.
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

    struct TextureBarrierLayouts
    {
        rhi::ImageLayout before;
        rhi::ImageLayout after;
    };

    struct PlannedBarrier
    {
        ResourceIndex resource;
        std::optional<PassIndex> beforePass; // Empty for graph exports.
        ResourceRange physicalRange;
        rhi::AccessScope source;
        rhi::AccessScope destination;
        // Present for texture barriers, including same-layout dependencies.
        std::optional<TextureBarrierLayouts> texture;
        std::vector<size_t> hazards;
    };

    struct FinalAccess
    {
        ResourceRange range;
        std::optional<rhi::ImageLayout> layout;
        std::optional<rhi::AccessScope> last;
        GpuAccessHistory gpu;
    };

    // A temporary copy read at a pass boundary that preserves the graph's access state.
    struct CopyObservation
    {
        PassIndex pass;
        PassBoundary position;
        VersionId version;
        ResourceRange range;
    };

    struct ObservationBarriers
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
        // Same order as the requested copy observations.
        std::vector<ObservationBarriers> observations;
    };

    // Optional prior states use the logical plan's resource indices. Transient texture ranges
    // carry an image layout, and transient buffer ranges omit it.
    // Observations at the same pass boundary are processed in input order.
    [[nodiscard]] std::variant<SynchronizationPlan, GraphDiagnostic>
    PlanSynchronization(const ExecutionPlan& plan,
                        std::span<const std::vector<FinalAccess>> transientAccess = {},
                        std::span<const CopyObservation> observations = {});
    struct ResourceLifetime
    {
        PassIndex first;
        PassIndex last;
    };

    struct GraphSnapshot
    {
        uint32_t schemaVersion = 3;
        std::vector<PlannedResource> resources;
        std::vector<PlannedPass> passes;
        std::vector<PlannedAccess> exports;
        std::vector<std::vector<ContentSource>> finalContents;
        std::vector<std::optional<ResourceLifetime>> lifetimes;
        SynchronizationPlan synchronization;
    };

    [[nodiscard]] std::variant<GraphSnapshot, GraphDiagnostic>
    SnapshotGraph(const ExecutionPlan& plan);
    // Uses the synchronization resolved for this recording, including prior transient uses.
    [[nodiscard]] GraphSnapshot SnapshotGraph(const ExecutionPlan& plan,
                                              SynchronizationPlan synchronization);

    [[nodiscard]] std::string DumpSynchronization(const SynchronizationPlan& plan);
}
