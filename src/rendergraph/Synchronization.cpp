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

        std::optional<State> StartState(const PlannedResource& resource, ResourceIndex index)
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
                    if (initial.range != detail::WholeRange(resource) ||
                        (initial.contentRevision && !initial.layout) ||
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
                        AccessLocation location, Use use)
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
                    if (next.input.resource != access.input.resource)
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
                    std::span<const std::optional<FinalAccess>> transientAccess)
                : m_Logical(logical), m_TransientAccess(transientAccess)
            {
            }

            std::variant<SynchronizationPlan, GraphDiagnostic> Build()
            {
                const auto resources = m_Logical.GetResources();
                for (ResourceIndex index = 0; index < resources.size(); ++index)
                {
                    if (index < m_TransientAccess.size() && m_TransientAccess[index] &&
                        resources[index].origin == ResourceOrigin::Transient)
                    {
                        m_State.push_back(StartTransient(*m_TransientAccess[index], index));
                        continue;
                    }
                    if (auto initial = StartState(resources[index], index))
                    {
                        m_State.push_back(std::move(*initial));
                    }
                    else
                    {
                        return GraphDiagnostic{DiagnosticLayer::Capability,
                                               DiagnosticCode::UnsupportedSynchronization,
                                               {},
                                               VersionId{index, 0},
                                               detail::WholeRange(resources[index]),
                                               {}};
                    }
                }

                const auto passes = m_Logical.GetPasses();
                for (PassIndex pass = 0; pass < passes.size(); ++pass)
                {
                    for (size_t access = 0; access < passes[pass].accesses.size(); ++access)
                    {
                        if (auto error = Visit(passes[pass].accesses[access],
                                               {Boundary::Pass, pass, access}))
                        {
                            return *error;
                        }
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
                for (const auto& state : m_State)
                {
                    FinalAccess final{state.layout, {}};
                    if (!state.readers.empty())
                    {
                        for (const auto& reader : state.readers)
                        {
                            AddScope(final.scopes, reader.scope);
                        }
                    }
                    else if (state.last)
                    {
                        AddScope(final.scopes, state.last->scope);
                    }
                    m_Result.finalAccess.push_back(std::move(final));
                }
                return std::move(m_Result);
            }

        private:
            std::optional<GraphDiagnostic> Visit(const PlannedAccess& access,
                                                 AccessLocation location)
            {
                const auto index = access.input.resource;
                const auto& resource = m_Logical.GetResources()[index];
                const auto range = detail::WholeRange(resource);
                auto& state = m_State[index];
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
                if (const auto* texture = std::get_if<TextureSpec>(&resource.spec);
                    texture && (texture->mipCount != 1 || texture->layerCount != 1 ||
                                resource.origin == ResourceOrigin::Acquired))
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
                    !writes ? ReadGroup(m_Logical, access, location, use) : use.scope;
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
            std::span<const std::optional<FinalAccess>> m_TransientAccess;
            std::vector<State> m_State;
            SynchronizationPlan m_Result;
        };
    }

    std::variant<SynchronizationPlan, GraphDiagnostic>
    PlanSynchronization(const ExecutionPlan& plan,
                        std::span<const std::optional<FinalAccess>> transientAccess)
    {
        return Planner(plan, transientAccess).Build();
    }
}
