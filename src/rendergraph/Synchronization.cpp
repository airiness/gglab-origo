#include <origo/rendergraph/Synchronization.h>

#include "ResourceRange.h"

#include <algorithm>

namespace origo::rendergraph
{
    namespace
    {
        using Access = rhi::Access;
        using Layout = rhi::ImageLayout;
        using Stage = rhi::PipelineStage;
        using Scope = rhi::AccessScope;

        constexpr Scope kNone{Stage::None, Access::None};

        bool SupportedShaderStages(Stage stage)
        {
            return rhi::IsShaderReadStages(stage);
        }

        struct Use
        {
            Scope scope;
            std::optional<Layout> layout;
        };

        struct PriorAccess
        {
            AccessLocation location;
            Scope scope;
        };

        struct State
        {
            std::optional<Layout> layout;
            std::optional<PriorAccess> writer;
            std::vector<PriorAccess> readers;
            std::vector<Scope> visible;
            std::optional<PriorAccess> last;
        };

        struct RangeState
        {
            ResourceRange range;
            State state;
        };

        // Split texture state at every access boundary before computing reader scope unions.
        void Split(std::vector<ResourceRange>& pieces, const ResourceRange& cut)
        {
            const auto count = pieces.size();
            for (size_t index = 0; index < count; ++index)
            {
                auto& piece = pieces[index];
                const auto overlap = detail::Intersect(piece, cut);
                if (overlap && *overlap != piece)
                {
                    const auto rest = detail::Subtract(piece, *overlap);
                    piece = *overlap;
                    pieces.insert(pieces.end(), rest.begin(), rest.end());
                }
            }
        }

        bool Touches(const PlannedAccess& access, const ResourceRange& range)
        {
            return std::ranges::any_of(access.ranges, [&](const ResourceRange& requested)
                                       { return detail::Intersect(range, requested).has_value(); });
        }

        bool Covers(Scope available, Scope required)
        {
            return available.access == required.access &&
                   (available.stage & required.stage) == required.stage;
        }

        bool IsWriter(Access access)
        {
            return access == Access::ColorAttachmentWrite ||
                   access == Access::DepthAttachmentReadWrite || access == Access::CopyWrite ||
                   access == Access::ShaderReadWrite;
        }

        bool CanCombine(Scope first, Scope second)
        {
            return first.access == second.access &&
                   (first.stage == second.stage ||
                    ((first.access == Access::ShaderRead || first.access == Access::ConstantRead) &&
                     SupportedShaderStages(first.stage | second.stage)));
        }

        void AddScope(std::vector<Scope>& scopes, Scope scope)
        {
            for (auto& prior : scopes)
            {
                if (CanCombine(prior, scope))
                {
                    prior.stage = prior.stage | scope.stage;
                    return;
                }
            }
            scopes.push_back(scope);
        }

        Use Translate(AccessUse use, bool texture)
        {
            switch (use.usage)
            {
            case Usage::ColorAttachment:
                return {{Stage::ColorAttachmentOutput, Access::ColorAttachmentWrite},
                        Layout::ColorAttachment};
            case Usage::DepthAttachment:
                return {{Stage::DepthTests, Access::DepthAttachmentReadWrite},
                        Layout::DepthAttachment};
            case Usage::CopySource:
                return {{Stage::Copy, Access::CopyRead},
                        texture ? std::optional{Layout::CopySource} : std::nullopt};
            case Usage::CopyDestination:
                return {{Stage::Copy, Access::CopyWrite},
                        texture ? std::optional{Layout::CopyDestination} : std::nullopt};
            case Usage::Sampled:
                return {{use.stages, Access::ShaderRead}, Layout::ShaderReadOnly};
            case Usage::ShaderResource:
                return {{use.stages, Access::ShaderRead}, {}};
            case Usage::ConstantBuffer:
                return {{use.stages, Access::ConstantRead}, {}};
            case Usage::StructuredUav:
                return {{use.stages, Access::ShaderReadWrite}, {}};
            case Usage::HostRead:
                return {{Stage::Host, Access::HostRead}, {}};
            case Usage::Present:
                return {kNone, Layout::Present};
            }
            return {kNone, {}};
        }

        bool SamePass(AccessLocation a, AccessLocation b)
        {
            return a.boundary == Boundary::Pass && b.boundary == Boundary::Pass &&
                   a.index == b.index;
        }

        std::optional<PassIndex> GetPass(AccessLocation location)
        {
            return location.boundary == Boundary::Pass ? std::optional{location.index}
                                                       : std::nullopt;
        }

        std::optional<State> StartState(const PlannedResource& resource, ResourceIndex index,
                                        const ResourceRange& range)
        {
            const bool texture = std::holds_alternative<TextureSpec>(resource.spec);
            State state;
            if (texture)
            {
                state.layout = Layout::Undefined;
            }
            for (const auto& initial : resource.initial.ranges)
            {
                const Scope scope{initial.stages, initial.access};
                if (texture)
                {
                    if (!detail::Contains(initial.range, range))
                    {
                        continue;
                    }
                    if ((initial.contentRevision && !initial.layout) ||
                        ((initial.layout.value_or(Layout::Undefined) == Layout::Undefined) !=
                         (scope.stage == Stage::None && scope.access == Access::None)))
                    {
                        return {};
                    }
                    state.layout = initial.layout.value_or(Layout::Undefined);
                }
                else if (initial.contentRevision && scope.stage == Stage::None &&
                         std::get<rhi::BufferDesc>(resource.spec).memoryUsage ==
                             rhi::MemoryUsage::GpuOnly)
                {
                    return {};
                }
                if ((scope.access == Access::ShaderRead || scope.access == Access::ConstantRead) &&
                    !SupportedShaderStages(scope.stage))
                {
                    return {};
                }
                if (scope.stage == Stage::None && scope.access == Access::None)
                {
                    continue;
                }
                if (state.last &&
                    !(Covers(state.last->scope, scope) && Covers(scope, state.last->scope)))
                {
                    return {};
                }
                const PriorAccess previous{{Boundary::Import, index}, scope};
                state.last = previous;
                if (IsWriter(initial.access))
                {
                    state.writer = previous;
                }
                else if (state.readers.empty())
                {
                    state.readers.push_back(previous);
                    state.visible.push_back(scope);
                }
            }
            return state;
        }

        State StartTransient(const FinalAccess& initial, ResourceIndex index)
        {
            State state;
            state.layout = initial.layout;
            for (const auto scope : initial.scopes)
            {
                const PriorAccess previous{{Boundary::Import, index}, scope};
                state.last = previous;
                if (IsWriter(scope.access))
                {
                    state.writer = previous;
                }
                else
                {
                    state.readers.push_back(previous);
                    AddScope(state.visible, scope);
                }
            }
            return state;
        }

        Scope ReadGroup(const ExecutionPlan& plan, const PlannedAccess& access,
                        AccessLocation location, Use use, const ResourceRange& range)
        {
            if (location.boundary != Boundary::Pass)
            {
                return use.scope;
            }
            const auto passes = plan.GetPasses();
            for (PassIndex pass = location.index; pass < passes.size(); ++pass)
            {
                const auto& accesses = passes[pass].accesses;
                const size_t start = pass == location.index ? location.access + 1 : 0;
                for (size_t index = start; index < accesses.size(); ++index)
                {
                    const auto& next = accesses[index];
                    if (next.input.resource != access.input.resource || !Touches(next, range))
                    {
                        continue;
                    }
                    const auto nextUse = Translate(next.use, use.layout.has_value());
                    if (next.mode != AccessMode::Read || nextUse.layout != use.layout)
                    {
                        return use.scope;
                    }
                    if (CanCombine(use.scope, nextUse.scope))
                    {
                        use.scope.stage = use.scope.stage | nextUse.scope.stage;
                    }
                }
            }
            return use.scope;
        }

        class Planner
        {
        public:
            Planner(const ExecutionPlan& logical,
                    std::span<const std::vector<FinalAccess>> transientAccess,
                    std::span<const PlannedCapture> captures)
                : m_Logical(logical), m_TransientAccess(transientAccess), m_Captures(captures)
            {
            }

            std::variant<SynchronizationPlan, GraphDiagnostic> Build()
            {
                if (auto error = Initialize())
                {
                    return *error;
                }

                const auto passes = m_Logical.GetPasses();
                m_Result.captures.resize(m_Captures.size());
                for (PassIndex pass = 0; pass < passes.size(); ++pass)
                {
                    if (auto error = Observe(pass, CapturePosition::Before))
                    {
                        return *error;
                    }
                    for (size_t access = 0; access < passes[pass].accesses.size(); ++access)
                    {
                        if (auto error = Visit(passes[pass].accesses[access],
                                               {Boundary::Pass, pass, access}))
                        {
                            return *error;
                        }
                    }
                    if (auto error = Observe(pass, CapturePosition::After))
                    {
                        return *error;
                    }
                }
                const auto exports = m_Logical.GetExports();
                for (size_t index = 0; index < exports.size(); ++index)
                {
                    if (auto error = Visit(exports[index], {Boundary::Export, index}))
                    {
                        return *error;
                    }
                }
                for (const auto& ranges : m_State)
                {
                    auto& final = m_Result.finalAccess.emplace_back();
                    for (const auto& [range, state] : ranges)
                    {
                        auto& access = final.emplace_back(FinalAccess{range, state.layout, {}});
                        if (!state.readers.empty())
                        {
                            for (const auto& reader : state.readers)
                            {
                                AddScope(access.scopes, reader.scope);
                            }
                        }
                        else if (state.last)
                        {
                            AddScope(access.scopes, state.last->scope);
                        }
                    }
                }
                return std::move(m_Result);
            }

        private:
            std::optional<GraphDiagnostic> Observe(PassIndex pass, CapturePosition position)
            {
                constexpr Scope copyRead{Stage::Copy, Access::CopyRead};
                for (size_t index = 0; index < m_Captures.size(); ++index)
                {
                    const auto& capture = m_Captures[index];
                    if (capture.pass != pass || capture.position != position)
                    {
                        continue;
                    }
                    const auto resource = capture.version.resource;
                    auto& barriers = m_Result.captures[index];
                    const AccessLocation observation{Boundary::Capture, index};
                    for (const auto& [range, state] : m_State[resource])
                    {
                        if (!detail::Intersect(range, capture.range))
                        {
                            continue;
                        }

                        std::vector<Scope> sources;
                        if (!state.layout && state.writer)
                        {
                            AddScope(sources, state.writer->scope);
                        }
                        for (const auto& reader : state.readers)
                        {
                            AddScope(sources, reader.scope);
                        }
                        if (sources.empty() && state.last)
                        {
                            AddScope(sources, state.last->scope);
                        }

                        auto restore = sources;
                        for (const auto scope : state.visible)
                        {
                            AddScope(restore, scope);
                        }
                        if (state.layout)
                        {
                            if (*state.layout == Layout::CopySource)
                            {
                                continue;
                            }
                            if (*state.layout == Layout::Undefined || sources.size() != 1 ||
                                restore.size() != 1)
                            {
                                return GraphDiagnostic{DiagnosticLayer::Capability,
                                                       DiagnosticCode::UnsupportedSynchronization,
                                                       pass,
                                                       capture.version,
                                                       capture.range,
                                                       {}};
                            }
                        }

                        // Fold the observation into the existing scopes before resuming the graph.
                        // This retains the graph's layout and visibility contract at its exports.
                        std::vector<size_t> hazards;
                        if (state.writer)
                        {
                            hazards.push_back(m_Result.hazards.size());
                            m_Result.hazards.push_back({HazardKind::ReadAfterWrite, resource,
                                                        state.writer->location, observation,
                                                        range});
                        }
                        if (state.layout)
                        {
                            hazards.push_back(m_Result.hazards.size());
                            m_Result.hazards.push_back({HazardKind::LayoutTransition, resource,
                                                        state.last->location, observation, range});
                        }
                        for (const auto scope : sources)
                        {
                            PlannedBarrier barrier{resource, pass, range,  scope,
                                                   copyRead, {},   hazards};
                            if (state.layout)
                            {
                                barrier.texture = rhi::TextureTransition{
                                    *state.layout, Layout::CopySource, scope, copyRead};
                            }
                            barriers.beforeCopy.push_back(std::move(barrier));
                        }
                        for (const auto scope : restore)
                        {
                            PlannedBarrier barrier{resource, pass, range, copyRead, scope, {}, {}};
                            if (state.layout)
                            {
                                barrier.texture = rhi::TextureTransition{
                                    Layout::CopySource, *state.layout, copyRead, scope};
                            }
                            barriers.afterCopy.push_back(std::move(barrier));
                        }
                    }
                }
                return {};
            }

            std::optional<GraphDiagnostic> Initialize()
            {
                const auto resources = m_Logical.GetResources();
                std::vector<std::vector<ResourceRange>> partitions;
                partitions.reserve(resources.size());
                for (const auto& resource : resources)
                {
                    auto& pieces = partitions.emplace_back();
                    pieces.push_back(detail::WholeRange(resource));
                    if (std::holds_alternative<TextureSpec>(resource.spec))
                    {
                        for (const auto& initial : resource.initial.ranges)
                        {
                            Split(pieces, initial.range);
                        }
                    }
                }
                const auto partitionAccess = [&](const PlannedAccess& access)
                {
                    for (const auto& range : access.ranges)
                    {
                        if (std::holds_alternative<TextureRange>(range))
                        {
                            Split(partitions[access.input.resource], range);
                        }
                    }
                };
                for (const auto& pass : m_Logical.GetPasses())
                {
                    for (const auto& access : pass.accesses)
                    {
                        partitionAccess(access);
                    }
                }
                for (const auto& access : m_Logical.GetExports())
                {
                    partitionAccess(access);
                }

                for (const auto& capture : m_Captures)
                {
                    const auto resource = capture.version.resource;
                    if (resource >= resources.size() ||
                        capture.pass >= m_Logical.GetPasses().size() ||
                        !detail::Contains(detail::WholeRange(resources[resource]), capture.range))
                    {
                        return GraphDiagnostic{DiagnosticLayer::Capability,
                                               DiagnosticCode::UnsupportedSynchronization,
                                               capture.pass,
                                               capture.version,
                                               capture.range,
                                               {}};
                    }
                    if (std::holds_alternative<TextureRange>(capture.range))
                    {
                        Split(partitions[resource], capture.range);
                    }
                }

                m_State.resize(resources.size());
                for (ResourceIndex index = 0; index < resources.size(); ++index)
                {
                    const auto& resource = resources[index];
                    auto& pieces = partitions[index];
                    const auto pooled = index < m_TransientAccess.size() &&
                                                resource.origin == ResourceOrigin::Transient
                                            ? std::span<const FinalAccess>{m_TransientAccess[index]}
                                            : std::span<const FinalAccess>{};
                    if (std::holds_alternative<TextureSpec>(resource.spec))
                    {
                        for (const auto& prior : pooled)
                        {
                            Split(pieces, prior.range);
                        }
                    }
                    std::ranges::sort(pieces, detail::RangeLess);
                    for (const auto& range : pieces)
                    {
                        const auto prior =
                            std::ranges::find_if(pooled, [&](const FinalAccess& access)
                                                 { return detail::Contains(access.range, range); });
                        auto state = prior == pooled.end()
                                         ? StartState(resource, index, range)
                                         : std::optional{StartTransient(*prior, index)};
                        if (!state)
                        {
                            return GraphDiagnostic{DiagnosticLayer::Capability,
                                                   DiagnosticCode::UnsupportedSynchronization,
                                                   {},
                                                   VersionId{index, 0},
                                                   range,
                                                   {}};
                        }
                        m_State[index].push_back({range, std::move(*state)});
                    }
                }
                return {};
            }

            std::optional<GraphDiagnostic> Visit(const PlannedAccess& access,
                                                 AccessLocation location)
            {
                for (auto& [range, state] : m_State[access.input.resource])
                {
                    if (Touches(access, range))
                    {
                        if (auto error = VisitRange(access, location, range, state))
                        {
                            return error;
                        }
                    }
                }
                return {};
            }

            std::optional<GraphDiagnostic> VisitRange(const PlannedAccess& access,
                                                      AccessLocation location,
                                                      const ResourceRange& range, State& state)
            {
                const auto index = access.input.resource;
                const auto& resource = m_Logical.GetResources()[index];
                const auto use = Translate(access.use, state.layout.has_value());
                const bool exporting = location.boundary == Boundary::Export;
                const bool writes = !exporting && access.mode != AccessMode::Read;
                const bool reads = access.mode != AccessMode::Write;
                const bool transition = state.layout != use.layout;
                const AccessLocation initial{Boundary::Import, index};
                const auto error = [&]
                {
                    return GraphDiagnostic{DiagnosticLayer::Capability,
                                           DiagnosticCode::UnsupportedSynchronization,
                                           GetPass(location),
                                           access.input,
                                           range,
                                           state.last ? GetPass(state.last->location)
                                                      : std::nullopt};
                };
                if (resource.origin == ResourceOrigin::Acquired)
                {
                    return error();
                }
                if ((use.scope.access == Access::ShaderRead ||
                     use.scope.access == Access::ConstantRead) &&
                    !SupportedShaderStages(use.scope.stage))
                {
                    return error();
                }
                if (!writes && !state.writer && !state.readers.empty() &&
                    state.readers.front().location.boundary == Boundary::Import &&
                    !std::ranges::any_of(state.visible,
                                         [&](Scope scope) { return Covers(scope, use.scope); }))
                {
                    return error();
                }

                std::vector<size_t> hazards;
                const auto addHazard = [&](HazardKind kind, AccessLocation earlier)
                {
                    hazards.push_back(m_Result.hazards.size());
                    m_Result.hazards.push_back({kind, index, earlier, location, range});
                };
                if (state.writer && !SamePass(state.writer->location, location))
                {
                    if (reads)
                    {
                        addHazard(HazardKind::ReadAfterWrite, state.writer->location);
                    }
                    if (writes)
                    {
                        addHazard(HazardKind::WriteAfterWrite, state.writer->location);
                    }
                }
                if (writes)
                {
                    for (const auto& reader : state.readers)
                    {
                        if (!SamePass(reader.location, location))
                        {
                            addHazard(HazardKind::WriteAfterRead, reader.location);
                        }
                    }
                }
                if (transition)
                {
                    addHazard(HazardKind::LayoutTransition,
                              state.last ? state.last->location : initial);
                }

                std::vector<Scope> sources;
                if (transition || writes)
                {
                    for (const auto& reader : state.readers)
                    {
                        if (!SamePass(reader.location, location))
                        {
                            AddScope(sources, reader.scope);
                        }
                    }
                    if (state.writer && !SamePass(state.writer->location, location) &&
                        (!use.layout || state.readers.empty()))
                    {
                        AddScope(sources, state.writer->scope);
                    }
                    if (transition && sources.empty())
                    {
                        AddScope(sources, state.last ? state.last->scope : kNone);
                    }
                }
                else if (state.writer && !SamePass(state.writer->location, location) &&
                         !std::ranges::any_of(state.visible, [&](Scope scope)
                                              { return Covers(scope, use.scope); }))
                {
                    // An earlier texture transition gives visibility only to its destination.
                    // A new read scope cannot use the original writer's scope in the new layout.
                    if (use.layout && !state.readers.empty())
                    {
                        return error();
                    }
                    AddScope(sources, state.writer->scope);
                    addHazard(HazardKind::Visibility, state.writer->location);
                }

                if (use.layout && sources.size() > 1)
                {
                    return error();
                }
                const Scope destination =
                    !writes ? ReadGroup(m_Logical, access, location, use, range) : use.scope;
                for (const Scope source : sources)
                {
                    PlannedBarrier barrier{
                        index, GetPass(location), range, source, destination, {}, hazards};
                    if (use.layout)
                    {
                        barrier.texture =
                            rhi::TextureTransition{*state.layout, *use.layout, source, destination};
                    }
                    m_Result.barriers.push_back(std::move(barrier));
                }

                if (transition || writes)
                {
                    state.readers.clear();
                    state.visible.clear();
                }
                state.layout = use.layout;
                if (!sources.empty() && !writes)
                {
                    AddScope(state.visible, destination);
                }

                if (!exporting)
                {
                    const PriorAccess current{location, use.scope};
                    state.last = current;
                    if (writes)
                    {
                        state.writer = current;
                    }
                    else
                    {
                        state.readers.push_back(current);
                    }
                }
                else if (transition)
                {
                    // The export transition is the last layout operation; it does not add a reader.
                    state.last = PriorAccess{location, destination};
                }
                return {};
            }

            const ExecutionPlan& m_Logical;
            std::span<const std::vector<FinalAccess>> m_TransientAccess;
            std::vector<std::vector<RangeState>> m_State;
            std::span<const PlannedCapture> m_Captures;
            SynchronizationPlan m_Result;
        };
    }

    std::variant<SynchronizationPlan, GraphDiagnostic>
    PlanSynchronization(const ExecutionPlan& plan,
                        std::span<const std::vector<FinalAccess>> transientAccess,
                        std::span<const PlannedCapture> captures)
    {
        return Planner(plan, transientAccess, captures).Build();
    }

    std::variant<GraphSnapshot, GraphDiagnostic> SnapshotGraph(const ExecutionPlan& plan)
    {
        auto sync = PlanSynchronization(plan);
        if (const auto* error = std::get_if<GraphDiagnostic>(&sync))
        {
            return *error;
        }
        const auto resources = plan.GetResources();
        const auto passes = plan.GetPasses();
        const auto exports = plan.GetExports();
        const auto contents = plan.GetFinalContents();
        GraphSnapshot snapshot{.resources = {resources.begin(), resources.end()},
                               .passes = {passes.begin(), passes.end()},
                               .exports = {exports.begin(), exports.end()},
                               .finalContents = {contents.begin(), contents.end()},
                               .lifetimes =
                                   std::vector<std::optional<ResourceLifetime>>(resources.size()),
                               .synchronization = std::get<SynchronizationPlan>(std::move(sync))};
        for (size_t pass = 0; pass < passes.size(); ++pass)
        {
            for (const auto& access : passes[pass].accesses)
            {
                auto& lifetime = snapshot.lifetimes[access.input.resource];
                if (!lifetime)
                {
                    lifetime = ResourceLifetime{pass, pass};
                }
                lifetime->last = pass;
            }
        }
        return snapshot;
    }
}
