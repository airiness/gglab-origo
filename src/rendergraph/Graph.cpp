#include <origo/rendergraph/Graph.h>

#include "ResourceRange.h"

#include <algorithm>
#include <atomic>
#include <type_traits>

namespace origo::rendergraph
{
    namespace
    {
        std::atomic<uint64_t> g_NextGraphId{1};

        bool SameSpec(const std::variant<TextureSpec, rhi::BufferDesc>& first,
                      const std::variant<TextureSpec, rhi::BufferDesc>& second)
        {
            if (const auto* a = std::get_if<TextureSpec>(&first))
            {
                const auto* b = std::get_if<TextureSpec>(&second);
                return b && a->mipCount == b->mipCount && a->layerCount == b->layerCount &&
                       a->texture.width == b->texture.width &&
                       a->texture.height == b->texture.height &&
                       a->texture.format == b->texture.format &&
                       a->texture.usage == b->texture.usage;
            }
            const auto& a = std::get<rhi::BufferDesc>(first);
            const auto* b = std::get_if<rhi::BufferDesc>(&second);
            return b && a.sizeBytes == b->sizeBytes && a.memoryUsage == b->memoryUsage &&
                   a.usage == b->usage;
        }

        std::vector<ResourceRange> ToRanges(std::span<const BufferRange> ranges)
        {
            return {ranges.begin(), ranges.end()};
        }
    }

    Graph::Graph() : m_Id(g_NextGraphId.fetch_add(1, std::memory_order_relaxed))
    {
    }

    ResourceIndex Graph::AddResource(PlannedResource resource, ImportIdentity identity)
    {
        if (auto* texture = std::get_if<TextureSpec>(&resource.spec))
        {
            texture->texture.mipCount = texture->mipCount;
            texture->texture.layerCount = texture->layerCount;
        }
        if (resource.origin != ResourceOrigin::Transient)
        {
            if (!resource.initial.borrowedRange)
            {
                resource.initial.borrowedRange = detail::WholeRange(resource);
            }
            std::ranges::stable_sort(resource.initial.ranges, detail::RangeLess,
                                     &ImportedRange::range);
            for (ResourceIndex index = 0; index < m_Resources.size(); ++index)
            {
                const auto& prior = m_Resources[index];
                if (prior.identity != identity ||
                    prior.resource.spec.index() != resource.spec.index())
                {
                    continue;
                }
                if (!SameSpec(prior.resource.spec, resource.spec) ||
                    prior.resource.initial != resource.initial)
                {
                    RecordError(m_Error, {DiagnosticLayer::Semantic,
                                          DiagnosticCode::ConflictingImport,
                                          {},
                                          VersionId{index, 0},
                                          resource.initial.borrowedRange,
                                          {}});
                }
                return index;
            }
        }
        const auto index = m_Resources.size();
        m_Resources.push_back({std::move(resource), identity});
        return index;
    }

    TextureVersion Graph::CreateTexture(std::string name, TextureSpec spec)
    {
        const auto index =
            AddResource({std::move(name), std::move(spec), ResourceOrigin::Transient, {}}, {});
        return TextureVersion(m_Id, {index, 0});
    }

    BufferVersion Graph::CreateBuffer(std::string name, rhi::BufferDesc spec)
    {
        const auto index =
            AddResource({std::move(name), std::move(spec), ResourceOrigin::Transient, {}}, {});
        return BufferVersion(m_Id, {index, 0});
    }

    TextureVersion Graph::ImportTexture(std::string name, rhi::TextureHandle handle,
                                        TextureSpec spec, ImportSnapshot initial)
    {
        const auto index = AddResource(
            {std::move(name), std::move(spec), ResourceOrigin::Imported, std::move(initial)},
            handle);
        return TextureVersion(m_Id, {index, 0});
    }

    BufferVersion Graph::ImportBuffer(std::string name, rhi::BufferHandle handle,
                                      rhi::BufferDesc spec, ImportSnapshot initial)
    {
        const auto index = AddResource(
            {std::move(name), std::move(spec), ResourceOrigin::Imported, std::move(initial)},
            handle);
        return BufferVersion(m_Id, {index, 0});
    }

    TextureVersion Graph::ImportAcquiredTexture(std::string name, TextureSpec spec,
                                                ImportSnapshot initial)
    {
        const auto index = AddResource(
            {std::move(name), std::move(spec), ResourceOrigin::Acquired, std::move(initial)},
            AcquiredSlot{});
        return TextureVersion(m_Id, {index, 0});
    }

    PassHandle Graph::AddPass(std::string name, PassKind kind)
    {
        const auto index = m_Passes.size();
        m_Passes.push_back({std::move(name), kind, {}, {}, {}});
        return PassHandle(m_Id, index);
    }

    PlannedAccess Graph::MakeAccess(VersionId input, AccessUse use, AccessMode mode,
                                    WriteCoverage coverage, std::vector<ResourceRange> ranges)
    {
        std::ranges::sort(ranges, detail::RangeLess);
        PlannedAccess result{input, {}, use, mode, coverage, {}, {}, std::move(ranges), {}};
        if (mode != AccessMode::Read)
        {
            result.output = VersionId{input.resource, input.version + 1};
        }
        return result;
    }

    bool Graph::OwnsPass(PassHandle pass) const
    {
        return pass.m_Graph == m_Id && pass.m_Index < m_Passes.size();
    }

    void Graph::RecordError(std::optional<GraphDiagnostic>& target, GraphDiagnostic error)
    {
        if (!target)
        {
            target = std::move(error);
        }
    }

    AccessToken Graph::AddAccess(PassHandle pass, uint64_t graph, PlannedAccess access)
    {
        if (!OwnsPass(pass))
        {
            const auto range =
                access.ranges.empty() ? std::nullopt : std::optional{access.ranges.front()};
            RecordError(m_Error, {DiagnosticLayer::Semantic,
                                  DiagnosticCode::ForeignPass,
                                  pass.m_Index,
                                  access.input,
                                  range,
                                  {}});
            return AccessToken(pass.m_Graph, pass.m_Index, 0);
        }
        auto& accesses = m_Passes[pass.m_Index].accesses;
        const auto index = accesses.size();
        accesses.push_back({graph, std::move(access)});
        return AccessToken(m_Id, pass.m_Index, index);
    }

    WriteResult<BufferRange> Graph::Write(PassHandle pass, BufferVersion input, AccessUse use,
                                          std::span<const BufferRange> ranges,
                                          WriteCoverage coverage)
    {
        return AddWrite(pass, input, use, AccessMode::Write, coverage, ToRanges(ranges));
    }

    WriteResult<TextureRange> Graph::UseAttachment(PassHandle pass, TextureVersion input,
                                                   TextureRange range, AttachmentOps attachment)
    {
        const auto usage =
            range.aspect == TextureAspect::Depth ? Usage::DepthAttachment : Usage::ColorAttachment;
        // Only Load consumes the input version. Blending after Clear reads this pass's color.
        const auto mode =
            attachment.load == AttachmentLoad::Load ? AccessMode::ReadWrite : AccessMode::Write;
        const auto coverage = attachment.load == AttachmentLoad::Clear
                                  ? WriteCoverage::FullOverwrite
                                  : WriteCoverage::PartialOrUnknown;
        auto access = MakeAccess(input.m_Id, {usage}, mode, coverage, {range});
        access.attachment = attachment;
        const TextureVersion output(input.m_Graph, *access.output);
        return {output, AddAccess(pass, input.m_Graph, std::move(access))};
    }

    void Graph::ReadPublished(PassHandle pass, const PublishedSet& set,
                              const PublishedBindings& bindings, rhi::PipelineStage stages)
    {
        if (!OwnsPass(pass))
        {
            RecordError(m_Error, {DiagnosticLayer::Semantic,
                                  DiagnosticCode::ForeignPass,
                                  pass.m_Index,
                                  set.table.m_Id,
                                  {},
                                  {}});
            return;
        }
        auto& declaration = m_Passes[pass.m_Index];
        auto& error = declaration.error;
        if (set.table.m_Graph != m_Id || bindings.table.m_Graph != m_Id)
        {
            RecordError(error, {DiagnosticLayer::Semantic,
                                DiagnosticCode::ForeignVersion,
                                pass.m_Index,
                                set.table.m_Id,
                                {},
                                {}});
            return;
        }
        if (set.table != bindings.table || set.revision != bindings.setRevision)
        {
            RecordError(error, {DiagnosticLayer::Semantic,
                                DiagnosticCode::PublishedSetMismatch,
                                pass.m_Index,
                                bindings.table.m_Id,
                                {},
                                {}});
            return;
        }
        for (const auto& view : bindings.views)
        {
            if (std::ranges::find(set.members, view, &PublishedMember::view) == set.members.end())
            {
                RecordError(error, {DiagnosticLayer::Semantic,
                                    DiagnosticCode::PublishedViewMissing,
                                    pass.m_Index,
                                    bindings.table.m_Id,
                                    {},
                                    {}});
                return;
            }
        }
        declaration.publishedSets.push_back({set.table.m_Id, set.revision});
        for (const auto& member : set.members)
        {
            std::visit(
                [&](const auto& version)
                {
                    constexpr auto usage =
                        std::is_same_v<std::decay_t<decltype(version)>, TextureVersion>
                            ? Usage::Sampled
                            : Usage::ShaderResource;
                    auto access = MakeAccess(version.m_Id, {usage, stages}, AccessMode::Read,
                                             WriteCoverage::PartialOrUnknown, {member.range});
                    access.published = PublishedAccess{set.revision, member.view};
                    static_cast<void>(AddAccess(pass, version.m_Graph, std::move(access)));
                },
                member.version);
        }
    }

    void Graph::AddExport(uint64_t graph, VersionId input, AccessUse use,
                          std::vector<ResourceRange> ranges)
    {
        m_Exports.push_back(
            {graph, MakeAccess(input, use, AccessMode::Read, WriteCoverage::PartialOrUnknown,
                               std::move(ranges))});
    }

    void Graph::Export(BufferVersion input, AccessUse use, std::span<const BufferRange> ranges)
    {
        AddExport(input.m_Graph, input.m_Id, use, ToRanges(ranges));
    }

    std::optional<GraphDiagnostic> Graph::ValidateAccessToken(PassHandle pass,
                                                              AccessToken token) const
    {
        if (!OwnsPass(pass))
        {
            return GraphDiagnostic{
                DiagnosticLayer::Semantic, DiagnosticCode::ForeignPass, pass.m_Index, {}, {}, {}};
        }
        if (token.m_Graph != m_Id || token.m_Pass >= m_Passes.size() ||
            token.m_Access >= m_Passes[token.m_Pass].accesses.size())
        {
            return GraphDiagnostic{DiagnosticLayer::Semantic,
                                   DiagnosticCode::ForeignAccessToken,
                                   pass.m_Index,
                                   {},
                                   {},
                                   {}};
        }
        if (token.m_Pass != pass.m_Index)
        {
            const auto& access = m_Passes[token.m_Pass].accesses[token.m_Access].access;
            const auto range =
                access.ranges.empty() ? std::nullopt : std::optional{access.ranges.front()};
            return GraphDiagnostic{DiagnosticLayer::Semantic,
                                   DiagnosticCode::ForeignAccessToken,
                                   pass.m_Index,
                                   access.input,
                                   range,
                                   token.m_Pass};
        }
        return {};
    }
}
