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
            std::optional<PriorAccess> transition;
            std::vector<PriorAccess> readers;
            std::vector<Scope> visible;
            std::optional<PriorAccess> last;
            // Sequential texture barriers must cover the previous barrier's full destination stage mask.
            std::optional<PriorAccess> lastTextureBarrier;
            std::optional<size_t> copySourceBarrier;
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
                   access == Access::ColorAttachmentReadWrite ||
                   access == Access::DepthAttachmentReadWrite || access == Access::CopyWrite ||
                   access == Access::ShaderReadWrite;
        }

        bool CanCombine(Scope first, Scope second)
        {
            return first.access == second.access &&
                   (first.stage == second.stage ||
                    ((first.access == Access::ShaderRead || first.access == Access::ConstantRead) &&
                     rhi::IsShaderReadStages(first.stage | second.stage)));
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

        Use Translate(const PlannedAccess& access, bool texture)
        {
            const auto use = access.use;
            switch (use.usage)
            {
            case Usage::ColorAttachment:
                // The barrier orders entry to the rendering interval, including its load op.
                return {{Stage::ColorAttachmentOutput, access.mode == AccessMode::ReadWrite
                                                           ? Access::ColorAttachmentReadWrite
                                                           : Access::ColorAttachmentWrite},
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
            case Usage::IndirectArgument:
                return {{Stage::DrawIndirect, Access::IndirectArgumentRead}, {}};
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

        bool DescribesLastAccess(const GpuAccessHistory& history, Scope last, bool texture)
        {
            if (history.transition && !texture)
            {
                return false;
            }
            if (last == kNone)
            {
                return history == GpuAccessHistory{};
            }
            if (history.transition == last)
            {
                return true;
            }
            if (IsWriter(last.access))
            {
                return history.writer == last;
            }
            return std::ranges::any_of(history.readers,
                                       [&](Scope reader) { return Covers(reader, last); });
        }

        State RestoreState(const FinalAccess& access, ResourceIndex index)
        {
            const AccessLocation location{Boundary::Import, index};
            const auto previous = [=](std::optional<Scope> scope) -> std::optional<PriorAccess>
            { return scope ? std::optional{PriorAccess{location, *scope}} : std::nullopt; };
            State state;
            state.layout = access.layout;
            state.last = previous(access.last);
            state.writer = previous(access.gpu.writer);
            state.transition = previous(access.gpu.transition);
            state.visible = access.gpu.visible;
            for (const auto scope : access.gpu.readers)
            {
                state.readers.push_back({location, scope});
            }
            return state;
        }

        std::optional<State> StartState(const PlannedResource& resource, ResourceIndex index,
                                        const ResourceRange& range)
        {
            const bool texture = std::holds_alternative<rhi::TextureDesc>(resource.spec);
            State state;
            if (texture)
            {
                state.layout = Layout::Undefined;
            }
            std::optional<GpuAccessHistory> history;
            for (const auto& initial : resource.initial.ranges)
            {
                const auto scope = initial.lastAccess;
                if (texture)
                {
                    if (!detail::Contains(initial.range, range))
                    {
                        continue;
                    }
                    if ((initial.layout.value_or(Layout::Undefined) == Layout::Undefined) !=
                        (scope == kNone))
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
                    !rhi::IsShaderReadStages(scope.stage))
                {
                    return {};
                }
                if (initial.gpu && !DescribesLastAccess(*initial.gpu, scope, texture))
                {
                    return {};
                }
                if (scope == kNone)
                {
                    continue;
                }
                if (state.last &&
                    !(Covers(state.last->scope, scope) && Covers(scope, state.last->scope)))
                {
                    return {};
                }
                if (initial.gpu)
                {
                    if (state.last && history != initial.gpu)
                    {
                        return {};
                    }
                    history = initial.gpu;
                    state = RestoreState({range, state.layout, scope, *history}, index);
                    continue;
                }
                if (history)
                {
                    return {};
                }
                const PriorAccess previous{{Boundary::Import, index}, scope};
                state.last = previous;
                if (IsWriter(scope.access))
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
                    const auto nextUse = Translate(next, use.layout.has_value());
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
            for (const auto& next : plan.GetExports())
            {
                if (next.input.resource == access.input.resource && Touches(next, range))
                {
                    const auto nextUse = Translate(next, use.layout.has_value());
                    if (nextUse.layout == use.layout && CanCombine(use.scope, nextUse.scope))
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
                    std::span<const CopyObservation> observations)
                : m_Logical(logical), m_TransientAccess(transientAccess),
                  m_Observations(observations)
            {
            }

            std::variant<SynchronizationPlan, GraphDiagnostic> Build()
            {
                if (auto error = Initialize())
                {
                    return *error;
                }

                const auto passes = m_Logical.GetPasses();
                m_Result.observations.resize(m_Observations.size());
                for (PassIndex pass = 0; pass < passes.size(); ++pass)
                {
                    if (auto error = Observe(pass, PassBoundary::Before))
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
                    if (auto error = Observe(pass, PassBoundary::After))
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
                        const auto scope = [](const std::optional<PriorAccess>& access)
                        { return access ? std::optional{access->scope} : std::nullopt; };
                        auto& access = final.emplace_back(FinalAccess{
                            range,
                            state.layout,
                            scope(state.last),
                            {scope(state.writer), scope(state.transition), state.visible, {}}});
                        for (const auto& reader : state.readers)
                        {
                            AddScope(access.gpu.readers, reader.scope);
                        }
                    }
                }
                return std::move(m_Result);
            }

        private:
            struct PassObservations
            {
                std::vector<size_t> before;
                std::vector<size_t> after;
            };

            GraphDiagnostic ObservationError(size_t index) const
            {
                const auto& observation = m_Observations[index];
                return {.layer = DiagnosticLayer::Capability,
                        .code = DiagnosticCode::UnsupportedSynchronization,
                        .pass = observation.pass,
                        .requestedVersion = observation.version,
                        .range = observation.range,
                        .observationIndex = index};
            }

            std::optional<GraphDiagnostic> Observe(PassIndex pass, PassBoundary position)
            {
                if (m_ObservationsByPass.empty())
                {
                    return {};
                }
                const auto& boundary = m_ObservationsByPass[pass];
                const auto& indices =
                    position == PassBoundary::Before ? boundary.before : boundary.after;
                constexpr Scope copyRead{Stage::Copy, Access::CopyRead};
                for (const auto index : indices)
                {
                    const auto& observation = m_Observations[index];
                    const auto resource = observation.version.resource;
                    auto& barriers = m_Result.observations[index];
                    const AccessLocation location{Boundary::Observation, index};
                    for (auto& [range, state] : m_State[resource])
                    {
                        if (!detail::Intersect(range, observation.range))
                        {
                            continue;
                        }

                        const auto previous = state.last
                                                  ? state.last->location
                                                  : AccessLocation{Boundary::Import, resource};
                        const auto addHazard =
                            [&](HazardKind kind, AccessLocation earlier, AccessLocation later)
                        {
                            const auto hazard = m_Result.hazards.size();
                            m_Result.hazards.push_back({kind, resource, earlier, later, range});
                            return hazard;
                        };
                        std::vector<size_t> hazards;
                        if (state.writer)
                        {
                            hazards.push_back(addHazard(HazardKind::ReadAfterWrite,
                                                        state.writer->location, location));
                        }
                        if (state.layout == Layout::CopySource)
                        {
                            // Reuse copy visibility and retain the reader for the next transition.
                            const auto visibleFrom =
                                state.lastTextureBarrier
                                    ? state.lastTextureBarrier->location
                                    : AccessLocation{Boundary::Import, resource};
                            const auto readHazard =
                                hazards.empty()
                                    ? addHazard(HazardKind::Visibility, visibleFrom, location)
                                    : hazards.front();
                            if (state.copySourceBarrier)
                            {
                                m_Result.barriers[*state.copySourceBarrier].hazards.push_back(
                                    readHazard);
                            }
                            const PriorAccess reader{location, copyRead};
                            state.readers.push_back(reader);
                            state.last = reader;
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
                        if (state.lastTextureBarrier && !sources.empty())
                        {
                            sources.front().stage =
                                sources.front().stage | state.lastTextureBarrier->scope.stage;
                        }

                        auto restore = sources;
                        for (const auto scope : state.visible)
                        {
                            AddScope(restore, scope);
                        }
                        if (state.layout && (*state.layout == Layout::Undefined ||
                                             sources.size() != 1 || restore.size() != 1))
                        {
                            return ObservationError(index);
                        }

                        // Fold the observation into the existing scopes before resuming the graph.
                        // This retains the graph's layout and visibility contract at its exports.
                        if (state.lastTextureBarrier &&
                            state.lastTextureBarrier->location.boundary ==
                                Boundary::ObservationRestore)
                        {
                            hazards.push_back(addHazard(HazardKind::Visibility,
                                                        state.lastTextureBarrier->location,
                                                        location));
                        }
                        if (state.layout)
                        {
                            hazards.push_back(
                                addHazard(HazardKind::LayoutTransition, previous, location));
                        }
                        for (const auto scope : sources)
                        {
                            PlannedBarrier barrier{resource, pass, range,  scope,
                                                   copyRead, {},   hazards};
                            if (state.layout)
                            {
                                barrier.texture =
                                    TextureBarrierLayouts{*state.layout, Layout::CopySource};
                            }
                            barriers.beforeCopy.push_back(std::move(barrier));
                        }
                        if (restore.empty())
                        {
                            continue;
                        }
                        const AccessLocation restored{Boundary::ObservationRestore, index};
                        const auto restoreHazard = addHazard(
                            state.layout ? HazardKind::LayoutTransition : HazardKind::Visibility,
                            location, restored);
                        for (const auto scope : restore)
                        {
                            PlannedBarrier barrier{resource, pass, range,          copyRead,
                                                   scope,    {},   {restoreHazard}};
                            if (state.layout)
                            {
                                barrier.texture =
                                    TextureBarrierLayouts{Layout::CopySource, *state.layout};
                                state.lastTextureBarrier = PriorAccess{restored, scope};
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
                const auto invalidInitialAccess =
                    [](ResourceIndex resource, std::optional<ResourceRange> range)
                {
                    return GraphDiagnostic{DiagnosticLayer::Capability,
                                           DiagnosticCode::UnsupportedSynchronization,
                                           {},
                                           VersionId{resource, 0},
                                           range,
                                           {}};
                };
                if (m_TransientAccess.size() > resources.size())
                {
                    return invalidInitialAccess(resources.size(), {});
                }
                std::vector<std::vector<ResourceRange>> partitions;
                partitions.reserve(resources.size());
                for (const auto& resource : resources)
                {
                    auto& pieces = partitions.emplace_back();
                    pieces.push_back(detail::WholeRange(resource));
                    if (std::holds_alternative<rhi::TextureDesc>(resource.spec))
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

                if (!m_Observations.empty())
                {
                    m_ObservationsByPass.resize(m_Logical.GetPasses().size());
                }
                for (size_t index = 0; index < m_Observations.size(); ++index)
                {
                    const auto& observation = m_Observations[index];
                    const auto resource = observation.version.resource;
                    if (resource >= resources.size() ||
                        observation.pass >= m_ObservationsByPass.size() ||
                        !detail::Contains(detail::WholeRange(resources[resource]),
                                          observation.range))
                    {
                        return ObservationError(index);
                    }
                    auto& boundary = m_ObservationsByPass[observation.pass];
                    if (observation.position == PassBoundary::Before)
                    {
                        boundary.before.push_back(index);
                    }
                    else if (observation.position == PassBoundary::After)
                    {
                        boundary.after.push_back(index);
                    }
                    if (std::holds_alternative<TextureRange>(observation.range))
                    {
                        Split(partitions[resource], observation.range);
                    }
                }

                m_State.resize(resources.size());
                for (ResourceIndex index = 0; index < resources.size(); ++index)
                {
                    const auto& resource = resources[index];
                    const auto whole = detail::WholeRange(resource);
                    const bool texture = std::holds_alternative<rhi::TextureDesc>(resource.spec);
                    auto& pieces = partitions[index];
                    const auto pooled = index < m_TransientAccess.size() &&
                                                resource.origin == ResourceOrigin::Transient
                                            ? std::span<const FinalAccess>{m_TransientAccess[index]}
                                            : std::span<const FinalAccess>{};
                    for (const auto& prior : pooled)
                    {
                        if (!detail::Contains(whole, prior.range) ||
                            prior.layout.has_value() != texture ||
                            !DescribesLastAccess(prior.gpu, prior.last.value_or(kNone), texture))
                        {
                            return invalidInitialAccess(index, prior.range);
                        }
                        if (texture)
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
                                         : std::optional{RestoreState(*prior, index)};
                        if (!state)
                        {
                            return invalidInitialAccess(index, range);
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
                const auto use = Translate(access, state.layout.has_value());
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
                if ((use.scope.access == Access::ShaderRead ||
                     use.scope.access == Access::ConstantRead) &&
                    !rhi::IsShaderReadStages(use.scope.stage))
                {
                    return error();
                }
                const auto* buffer =
                    std::get_if<rhi::BufferDesc>(&m_Logical.GetResources()[index].spec);
                const bool hostVisible =
                    buffer && (buffer->memoryUsage == rhi::MemoryUsage::Upload ||
                               buffer->memoryUsage == rhi::MemoryUsage::Dynamic);
                const auto visible =
                    hostVisible || std::ranges::any_of(state.visible, [&](Scope scope)
                                                       { return Covers(scope, use.scope); });
                const auto missingVisibility = [&]
                {
                    auto diagnostic = error();
                    diagnostic.code = DiagnosticCode::MissingVisibility;
                    auto missing = use.scope;
                    for (const auto scope : state.visible)
                    {
                        if (!transition && scope.access == missing.access)
                        {
                            missing.stage =
                                static_cast<Stage>(static_cast<uint32_t>(missing.stage) &
                                                   ~static_cast<uint32_t>(scope.stage));
                        }
                    }
                    diagnostic.missingScope = missing;
                    return diagnostic;
                };
                const bool importedReaders =
                    std::ranges::any_of(state.readers, [](const PriorAccess& reader)
                                        { return reader.location.boundary == Boundary::Import; });
                const bool importedTransition =
                    state.transition && state.transition->location.boundary == Boundary::Import;
                if (!writes && !transition && !visible && use.scope.access != Access::None &&
                    (importedReaders || importedTransition))
                {
                    return missingVisibility();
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
                if (writes || transition)
                {
                    for (const auto& reader : state.readers)
                    {
                        if ((writes || reader.location.boundary == Boundary::Observation) &&
                            !SamePass(reader.location, location))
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
                    const auto& producer = state.transition ? state.transition : state.writer;
                    if (producer && !SamePass(producer->location, location) &&
                        (!use.layout || sources.empty()))
                    {
                        AddScope(sources, producer->scope);
                    }
                    if (transition && sources.empty())
                    {
                        AddScope(sources, state.last ? state.last->scope : kNone);
                    }
                }
                else if ((state.writer || state.transition) && !visible &&
                         use.scope.access != Access::None)
                {
                    // An earlier texture transition gives visibility only to its destination.
                    // A new read scope cannot use the original writer's scope in the new layout.
                    if (use.layout && state.transition)
                    {
                        return missingVisibility();
                    }
                    if (state.writer && !SamePass(state.writer->location, location))
                    {
                        AddScope(sources, state.writer->scope);
                        addHazard(HazardKind::Visibility, state.writer->location);
                    }
                }

                if (use.layout && sources.size() > 1)
                {
                    return error();
                }
                if (use.layout && !sources.empty() && state.lastTextureBarrier &&
                    state.lastTextureBarrier->location.boundary == Boundary::ObservationRestore)
                {
                    const auto& prior = *state.lastTextureBarrier;
                    sources.front().stage = sources.front().stage | prior.scope.stage;
                    addHazard(HazardKind::Visibility, prior.location);
                }
                const Scope destination =
                    !writes ? ReadGroup(m_Logical, access, location, use, range) : use.scope;
                for (const Scope source : sources)
                {
                    PlannedBarrier barrier{
                        index, GetPass(location), range, source, destination, {}, hazards};
                    if (use.layout)
                    {
                        barrier.texture = TextureBarrierLayouts{*state.layout, *use.layout};
                        state.lastTextureBarrier = PriorAccess{location, destination};
                        state.copySourceBarrier = use.layout == Layout::CopySource
                                                      ? std::optional{m_Result.barriers.size()}
                                                      : std::nullopt;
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

                if (transition)
                {
                    state.transition = PriorAccess{location, destination};
                    state.last = state.transition;
                }
                if (!exporting)
                {
                    const PriorAccess current{location, use.scope};
                    state.last = current;
                    if (writes)
                    {
                        state.writer = current;
                        state.transition.reset();
                    }
                    else
                    {
                        state.readers.push_back(current);
                    }
                }
                return {};
            }

            const ExecutionPlan& m_Logical;
            std::span<const std::vector<FinalAccess>> m_TransientAccess;
            std::vector<std::vector<RangeState>> m_State;
            std::span<const CopyObservation> m_Observations;
            std::vector<PassObservations> m_ObservationsByPass;
            SynchronizationPlan m_Result;
        };
    }

    std::variant<SynchronizationPlan, GraphDiagnostic>
    PlanSynchronization(const ExecutionPlan& plan,
                        std::span<const std::vector<FinalAccess>> transientAccess,
                        std::span<const CopyObservation> observations)
    {
        return Planner(plan, transientAccess, observations).Build();
    }

    std::variant<GraphSnapshot, GraphDiagnostic> SnapshotGraph(const ExecutionPlan& plan)
    {
        auto sync = PlanSynchronization(plan);
        if (const auto* error = std::get_if<GraphDiagnostic>(&sync))
        {
            return *error;
        }
        return SnapshotGraph(plan, std::get<SynchronizationPlan>(std::move(sync)));
    }

    GraphSnapshot SnapshotGraph(const ExecutionPlan& plan, SynchronizationPlan synchronization)
    {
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
                               .synchronization = std::move(synchronization)};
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
