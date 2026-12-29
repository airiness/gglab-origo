#include <origo/rendergraph/Graph.h>

#include "ResourceRange.h"

#include <algorithm>
#include <bit>

namespace origo::rendergraph::detail
{
    namespace
    {
        using Stage = rhi::PipelineStage;
        using Code = DiagnosticCode;

        constexpr auto kGraphicsShaders =
            Stage::VertexShader | Stage::FragmentShader | Stage::MeshShader;

        struct Content
        {
            ContentSource source;
            bool defined;
        };

        struct ResourceState
        {
            size_t head = 0;
            std::optional<PassIndex> lastWriter;
            std::vector<Content> contents;
        };

        // Split only the pieces that intersect the update, independent of resource size.
        void SetContents(ResourceState& state, Content update)
        {
            std::vector<Content> next;
            for (const auto& piece : state.contents)
            {
                if (const auto overlap = Intersect(piece.source.range, update.source.range))
                {
                    for (const auto& remainder : Subtract(piece.source.range, *overlap))
                    {
                        auto surviving = piece;
                        surviving.source.range = remainder;
                        next.push_back(surviving);
                    }
                }
                else
                {
                    next.push_back(piece);
                }
            }
            next.push_back(std::move(update));
            std::ranges::sort(next, RangeLess, [](const Content& piece) -> const ResourceRange&
                              { return piece.source.range; });
            state.contents = std::move(next);
        }

        void SetBufferContents(ResourceState& state, std::span<const ResourceRange> ranges,
                               size_t version, PassIndex producer, bool defined)
        {
            std::vector<Content> next;
            auto current = state.contents.begin();
            const auto end = state.contents.end();
            for (const auto& range : ranges)
            {
                const auto bytes = std::get<rhi::BufferRange>(range);
                while (current != end && BufferRangeEnd(std::get<rhi::BufferRange>(
                                             current->source.range)) <= bytes.offsetBytes)
                {
                    next.push_back(*current++);
                }
                if (current != end)
                {
                    const auto first =
                        std::get<rhi::BufferRange>(current->source.range).offsetBytes;
                    if (first < bytes.offsetBytes)
                    {
                        auto prefix = *current;
                        prefix.source.range = rhi::BufferRange{first, bytes.offsetBytes - first};
                        next.push_back(prefix);
                    }
                }
                next.push_back({{range, version, producer, {}}, defined});
                while (current != end && BufferRangeEnd(std::get<rhi::BufferRange>(
                                             current->source.range)) <= BufferRangeEnd(bytes))
                {
                    ++current;
                }
                if (current != end)
                {
                    auto& tail = std::get<rhi::BufferRange>(current->source.range);
                    if (tail.offsetBytes < BufferRangeEnd(bytes))
                    {
                        tail = {BufferRangeEnd(bytes),
                                BufferRangeEnd(tail) - BufferRangeEnd(bytes)};
                    }
                }
            }
            next.insert(next.end(), current, end);
            state.contents = std::move(next);
        }

        bool IsShaderRead(Usage usage)
        {
            return usage == Usage::Sampled || usage == Usage::ShaderResource ||
                   usage == Usage::ConstantBuffer;
        }

        bool IsExportUsage(Usage usage)
        {
            return IsShaderRead(usage) || usage == Usage::CopySource || usage == Usage::HostRead ||
                   usage == Usage::Present;
        }

        bool IsAttachment(Usage usage)
        {
            return usage == Usage::ColorAttachment || usage == Usage::DepthAttachment;
        }

        bool SupportsUsage(const PlannedResource& resource, Usage usage)
        {
            if (resource.origin == ResourceOrigin::Acquired && usage != Usage::ColorAttachment &&
                usage != Usage::Present)
            {
                return false;
            }
            if (const auto* texture = std::get_if<rhi::TextureDesc>(&resource.spec))
            {
                using Flag = rhi::TextureUsage;
                switch (usage)
                {
                case Usage::ColorAttachment:
                    return core::HasAnyFlags(texture->usage, Flag::ColorAttachment);
                case Usage::DepthAttachment:
                    return core::HasAnyFlags(texture->usage, Flag::DepthAttachment);
                case Usage::Sampled:
                    return core::HasAnyFlags(texture->usage, Flag::Sampled);
                case Usage::CopySource:
                    return core::HasAnyFlags(texture->usage, Flag::CopySource);
                case Usage::CopyDestination:
                    return core::HasAnyFlags(texture->usage, Flag::CopyDestination);
                case Usage::Present:
                    return resource.origin == ResourceOrigin::Acquired;
                default:
                    return false;
                }
            }

            const auto& buffer = std::get<rhi::BufferDesc>(resource.spec);
            using Flag = rhi::BufferUsage;
            switch (usage)
            {
            case Usage::IndirectArgument:
                return core::HasAnyFlags(buffer.usage, Flag::IndirectArgument);
            case Usage::ShaderResource:
                return core::HasAnyFlags(buffer.usage, Flag::ShaderRead);
            case Usage::ConstantBuffer:
                return core::HasAnyFlags(buffer.usage, Flag::ConstantBuffer);
            case Usage::StructuredUav:
                return core::HasAnyFlags(buffer.usage, Flag::ShaderReadWrite);
            case Usage::CopySource:
                return core::HasAnyFlags(buffer.usage, Flag::CopySource);
            case Usage::CopyDestination:
                return core::HasAnyFlags(buffer.usage, Flag::CopyDestination);
            case Usage::HostRead:
                return buffer.memoryUsage == rhi::MemoryUsage::Readback;
            default:
                return false;
            }
        }

        bool SupportsBufferMemory(ResourceOrigin origin, rhi::MemoryUsage memory, Usage usage)
        {
            if (origin == ResourceOrigin::Transient)
            {
                return memory == rhi::MemoryUsage::GpuOnly;
            }
            switch (memory)
            {
            case rhi::MemoryUsage::GpuOnly:
                return true;
            case rhi::MemoryUsage::Upload:
                return usage == Usage::CopySource;
            case rhi::MemoryUsage::Dynamic:
                return usage == Usage::CopySource || usage == Usage::ShaderResource ||
                       usage == Usage::ConstantBuffer;
            case rhi::MemoryUsage::Readback:
                return usage == Usage::CopyDestination || usage == Usage::HostRead;
            }
            return false;
        }

        bool MatchesPass(const PlannedAccess& access, PassKind kind)
        {
            switch (access.use.usage)
            {
            case Usage::ColorAttachment:
            case Usage::DepthAttachment:
                return kind == PassKind::Graphics && access.attachment.has_value();
            case Usage::IndirectArgument:
                return kind == PassKind::Graphics && access.mode == AccessMode::Read;
            case Usage::CopySource:
                return kind == PassKind::Copy && access.mode == AccessMode::Read;
            case Usage::CopyDestination:
                return kind == PassKind::Copy && access.mode == AccessMode::Write;
            case Usage::StructuredUav:
                return kind == PassKind::Compute && access.mode != AccessMode::Read;
            default:
                return kind != PassKind::Copy && IsShaderRead(access.use.usage) &&
                       access.mode == AccessMode::Read;
            }
        }

        bool SupportsStages(AccessUse use, std::optional<PassKind> kind)
        {
            if (use.usage == Usage::StructuredUav)
            {
                return use.stages == Stage::ComputeShader;
            }
            if (!IsShaderRead(use.usage))
            {
                return use.stages == Stage::None;
            }

            if (!rhi::IsShaderReadStages(use.stages))
            {
                return false;
            }
            if (!kind)
            {
                return true;
            }
            const auto mask = *kind == PassKind::Compute ? Stage::ComputeShader : kGraphicsShaders;
            return (use.stages & mask) == use.stages;
        }

        std::optional<ResourceRange> FindOverlap(const PlannedAccess& first,
                                                 const PlannedAccess& second)
        {
            if (first.input.resource != second.input.resource)
            {
                return {};
            }
            for (const auto& a : first.ranges)
            {
                for (const auto& b : second.ranges)
                {
                    if (auto overlap = Intersect(a, b))
                    {
                        return overlap;
                    }
                }
            }
            return {};
        }

        bool IsCopy(Usage usage)
        {
            return usage == Usage::CopySource || usage == Usage::CopyDestination;
        }

        bool IsBufferBinding(Usage usage)
        {
            return usage == Usage::StructuredUav || usage == Usage::ShaderResource ||
                   usage == Usage::ConstantBuffer;
        }
    }

    class GraphCompiler
    {
    public:
        GraphCompiler(const Graph& graph, ExecutionCapabilities capabilities)
            : m_Graph(graph), m_Capabilities(capabilities)
        {
        }

        std::variant<ExecutionPlan, GraphDiagnostic> Compile()
        {
            if (m_Graph.m_Error)
            {
                return *m_Graph.m_Error;
            }
            if (auto error = InitializeResources())
            {
                return *error;
            }

            m_Plan.m_Passes.reserve(m_Graph.m_Passes.size());
            for (PassIndex pass = 0; pass < m_Graph.m_Passes.size(); ++pass)
            {
                if (auto error = CompilePass(pass))
                {
                    return *error;
                }
            }
            if (auto error = CompileExports())
            {
                return *error;
            }
            if (auto error = ValidateCapabilities())
            {
                return *error;
            }
            m_Plan.m_GraphId = m_Graph.m_Id;
            for (const auto& state : m_State)
            {
                auto& contents = m_Plan.m_FinalContents.emplace_back();
                for (const auto& piece : state.contents)
                {
                    if (piece.defined)
                    {
                        contents.push_back(piece.source);
                    }
                }
            }
            return std::move(m_Plan);
        }

    private:
        std::optional<GraphDiagnostic> InitializeResources()
        {
            m_Plan.m_Resources.reserve(m_Graph.m_Resources.size());
            m_Plan.m_ImportHandles.resize(m_Graph.m_Resources.size());
            m_State.resize(m_Graph.m_Resources.size());
            for (ResourceIndex index = 0; index < m_Graph.m_Resources.size(); ++index)
            {
                const auto& declaration = m_Graph.m_Resources[index];
                const auto& resource = declaration.resource;
                const auto whole = WholeRange(resource);
                const auto* texture = std::get_if<rhi::TextureDesc>(&resource.spec);
                const auto error = [&](Code code, ResourceRange range)
                {
                    return GraphDiagnostic{DiagnosticLayer::Semantic, code, {}, VersionId{index, 0},
                                           std::move(range),          {}};
                };
                if (!Contains(whole, whole) ||
                    (texture && (!texture->width || !texture->height ||
                                 texture->mipCount > static_cast<uint32_t>(std::bit_width(std::max(
                                                         texture->width, texture->height))))))
                {
                    return error(Code::InvalidResource, whole);
                }
                if (declaration.identity == Graph::ImportIdentity{rhi::TextureHandle{}} ||
                    declaration.identity == Graph::ImportIdentity{rhi::BufferHandle{}})
                {
                    return error(Code::InvalidImport, whole);
                }
                if (const auto* textureHandle =
                        std::get_if<rhi::TextureHandle>(&declaration.identity))
                {
                    m_Plan.m_ImportHandles[index] = *textureHandle;
                }
                else if (const auto* bufferHandle =
                             std::get_if<rhi::BufferHandle>(&declaration.identity))
                {
                    m_Plan.m_ImportHandles[index] = *bufferHandle;
                }

                auto& state = m_State[index];
                state.contents.push_back({{whole, 0, {}, {}}, false});
                const auto& initial = resource.initial;
                if (initial.borrowedRange && !Contains(whole, *initial.borrowedRange))
                {
                    return error(Code::InvalidImport, *initial.borrowedRange);
                }
                const auto& borrowed = initial.borrowedRange.value_or(whole);
                std::vector<ResourceRange> initialRanges;
                for (const auto& entry : initial.ranges)
                {
                    if (!Contains(borrowed, entry.range) || (!texture && entry.layout) ||
                        (texture && entry.contentRevision &&
                         entry.layout.value_or(rhi::ImageLayout::Undefined) ==
                             rhi::ImageLayout::Undefined))
                    {
                        return error(Code::InvalidImport, entry.range);
                    }
                    for (const auto& prior : initialRanges)
                    {
                        if (auto overlap = Intersect(prior, entry.range))
                        {
                            return error(Code::InvalidImport, *overlap);
                        }
                    }
                    initialRanges.push_back(entry.range);
                    if (entry.contentRevision)
                    {
                        SetContents(state, {{entry.range, 0, {}, entry.contentRevision}, true});
                    }
                }
                m_Plan.m_Resources.push_back(resource);
            }
            return {};
        }

        GraphDiagnostic Error(Code code, std::optional<PassIndex> pass, const PlannedAccess& access,
                              std::optional<ResourceRange> range = {},
                              std::optional<PassIndex> producer = {},
                              DiagnosticLayer layer = DiagnosticLayer::Semantic) const
        {
            if (!range && !access.ranges.empty())
            {
                range = access.ranges.front();
            }
            return {layer, code, pass, access.input, range, producer};
        }

        std::optional<GraphDiagnostic> ValidateRanges(const Graph::AccessDeclaration& declaration,
                                                      std::optional<PassIndex> pass) const
        {
            const auto& access = declaration.access;
            if (declaration.graph != m_Graph.m_Id || access.input.resource >= m_State.size())
            {
                return Error(Code::ForeignVersion, pass, access);
            }
            const auto& resource = m_Plan.m_Resources[access.input.resource];
            const auto whole = WholeRange(resource);
            if (access.ranges.empty())
            {
                return Error(Code::InvalidRange, pass, access);
            }
            for (size_t i = 0; i < access.ranges.size(); ++i)
            {
                const auto& range = access.ranges[i];
                if (!Contains(whole, range))
                {
                    return Error(Code::InvalidRange, pass, access, range);
                }
                const auto& borrowed = resource.initial.borrowedRange;
                if (borrowed && !Contains(*borrowed, range))
                {
                    return Error(Code::RangeOutsideBorrow, pass, access, range);
                }
                // Multi-range accesses are sorted, disjoint buffer intervals.
                if (i != 0)
                {
                    if (auto overlap = Intersect(access.ranges[i - 1], range))
                    {
                        return Error(Code::InvalidRange, pass, access, overlap);
                    }
                }
            }
            return {};
        }

        std::optional<GraphDiagnostic> ReadContents(PlannedAccess& access,
                                                    std::optional<PassIndex> pass) const
        {
            const auto& state = m_State[access.input.resource];
            // ReadWrite has already checked the write chain and still reads the pass entry.
            if (!access.output && access.input.version > state.head)
            {
                return Error(Code::InvalidVersion, pass, access);
            }
            auto first = state.contents.begin();
            for (const auto& range : access.ranges)
            {
                // Texel rows are ordered and disjoint. Reuse the cursor across rows.
                const auto* bytes = std::get_if<rhi::BufferRange>(&range);
                if (bytes)
                {
                    while (first != state.contents.end() &&
                           BufferRangeEnd(std::get<rhi::BufferRange>(first->source.range)) <=
                               bytes->offsetBytes)
                    {
                        ++first;
                    }
                }
                for (auto current = first; current != state.contents.end(); ++current)
                {
                    const auto& piece = *current;
                    if (bytes && std::get<rhi::BufferRange>(piece.source.range).offsetBytes >=
                                     BufferRangeEnd(*bytes))
                    {
                        break;
                    }
                    const auto overlap = Intersect(range, piece.source.range);
                    if (!overlap)
                    {
                        continue;
                    }
                    // A revision at or before the requested version still occupies this storage.
                    if (piece.source.version > access.input.version)
                    {
                        return Error(Code::StaleRead, pass, access, overlap, piece.source.producer);
                    }
                    if (!piece.defined)
                    {
                        return Error(Code::UndefinedRead, pass, access, overlap,
                                     piece.source.producer);
                    }
                    auto source = piece.source;
                    source.range = *overlap;
                    access.sources.push_back(source);
                }
            }
            return {};
        }

        std::optional<GraphDiagnostic> CompilePass(PassIndex pass)
        {
            const auto& declaration = m_Graph.m_Passes[pass];
            if (declaration.error)
            {
                return declaration.error;
            }
            PlannedPass result{declaration.name, declaration.kind, {}, declaration.publishedSets};
            result.accesses.reserve(declaration.accesses.size());
            for (const auto& recorded : declaration.accesses)
            {
                if (auto error = ValidateRanges(recorded, pass))
                {
                    return error;
                }
                const auto& access = recorded.access;
                for (const auto& prior : result.accesses)
                {
                    if (prior.mode != AccessMode::Read || access.mode != AccessMode::Read)
                    {
                        if (const auto overlap = FindOverlap(prior, access))
                        {
                            return Error(Code::OverlappingAccess, pass, access, overlap, pass);
                        }
                    }
                }
                result.accesses.push_back(access);
            }
            for (const auto& set : result.publishedSets)
            {
                const auto namesTable = [&](const PlannedAccess& access)
                {
                    return access.mode == AccessMode::Read && !access.published &&
                           access.use.usage == Usage::ShaderResource && access.input == set.table;
                };
                if (std::ranges::none_of(result.accesses, namesTable))
                {
                    return GraphDiagnostic{DiagnosticLayer::Semantic,
                                           Code::PublishedSetMismatch,
                                           pass,
                                           set.table,
                                           {},
                                           {}};
                }
            }

            // All reads see the pass entrance; writes advance one chain even within a pass.
            for (auto current = result.accesses.begin(); current != result.accesses.end();
                 ++current)
            {
                if (current->output)
                {
                    const auto& state = m_State[current->input.resource];
                    size_t head = state.head;
                    auto lastWriter = state.lastWriter;
                    for (auto prior = current; prior != result.accesses.begin();)
                    {
                        --prior;
                        if (prior->output && prior->input.resource == current->input.resource)
                        {
                            head = prior->output->version;
                            lastWriter = pass;
                            break;
                        }
                    }
                    if (current->input.version != head)
                    {
                        const auto code = current->input.version < head ? Code::OldWriteVersion
                                                                        : Code::InvalidVersion;
                        return Error(code, pass, *current, {}, lastWriter);
                    }
                }
                if (current->mode != AccessMode::Write)
                {
                    if (auto error = ReadContents(*current, pass))
                    {
                        return error;
                    }
                }
            }
            for (const auto& access : result.accesses)
            {
                if (access.output)
                {
                    auto& state = m_State[access.input.resource];
                    const bool keep = !access.attachment ||
                                      access.attachment->store == rhi::AttachmentStoreOp::Store;
                    const bool defined = keep && (access.mode == AccessMode::ReadWrite ||
                                                  access.coverage == WriteCoverage::FullOverwrite);
                    state.head = access.output->version;
                    state.lastWriter = pass;
                    if (std::holds_alternative<rhi::BufferRange>(access.ranges.front()))
                    {
                        SetBufferContents(state, access.ranges, state.head, pass, defined);
                    }
                    else
                    {
                        SetContents(state,
                                    {{access.ranges.front(), state.head, pass, {}}, defined});
                    }
                }
            }
            m_Plan.m_Passes.push_back(std::move(result));
            return {};
        }

        std::optional<GraphDiagnostic> CompileExports()
        {
            for (const auto& declaration : m_Graph.m_Exports)
            {
                if (auto error = ValidateRanges(declaration, {}))
                {
                    return error;
                }
                auto access = declaration.access;
                for (const auto& prior : m_Plan.m_Exports)
                {
                    if (prior.use != access.use)
                    {
                        if (const auto overlap = FindOverlap(prior, access))
                        {
                            return Error(Code::ConflictingExport, {}, access, overlap);
                        }
                    }
                }
                if (auto error = ReadContents(access, {}))
                {
                    return error;
                }
                m_Plan.m_Exports.push_back(std::move(access));
            }
            return {};
        }

        std::optional<GraphDiagnostic> ValidateCapability(const PlannedAccess& access,
                                                          std::optional<PassIndex> pass) const
        {
            const auto error = [&](Code code)
            { return Error(code, pass, access, {}, {}, DiagnosticLayer::Capability); };
            const auto kind = pass ? std::optional{m_Plan.m_Passes[*pass].kind} : std::nullopt;
            const auto& resource = m_Plan.m_Resources[access.input.resource];
            const auto usage = access.use.usage;
            const bool validUse = kind ? MatchesPass(access, *kind) : IsExportUsage(usage);
            if (!validUse)
            {
                return error(Code::InvalidAccess);
            }
            if (!SupportsUsage(resource, usage))
            {
                return error(Code::MissingUsage);
            }
            if (!SupportsStages(access.use, kind))
            {
                return error(Code::UnsupportedStages);
            }
            if (const auto* texture = std::get_if<rhi::TextureDesc>(&resource.spec))
            {
                const auto& range = std::get<TextureRange>(access.ranges.front());
                if ((!m_Capabilities.textureSubresources &&
                     (texture->mipCount != 1 || texture->layerCount != 1)) ||
                    ((access.attachment || (kind && IsCopy(usage))) &&
                     (range.mipCount != 1 || range.layerCount != 1)) ||
                    (usage == Usage::Sampled && (texture->layerCount != 1 || range.mipCount != 1)))
                {
                    return error(Code::UnsupportedSubresources);
                }
                if (IsCopy(usage) && (resource.origin == ResourceOrigin::Acquired ||
                                      texture->format != rhi::TextureFormat::Rgba8Unorm))
                {
                    return error(Code::UnsupportedCopy);
                }
            }
            else if (!SupportsBufferMemory(resource.origin,
                                           std::get<rhi::BufferDesc>(resource.spec).memoryUsage,
                                           usage))
            {
                return error(Code::UnsupportedMemoryUsage);
            }
            if (usage == Usage::IndirectArgument)
            {
                const auto bytes = std::get<rhi::BufferRange>(access.ranges.front());
                if (access.ranges.size() != 1 || bytes.offsetBytes % sizeof(uint32_t) != 0 ||
                    bytes.sizeBytes != sizeof(rhi::MeshIndirectRecord))
                {
                    return error(Code::InvalidRange);
                }
            }
            if (access.attachment && !m_Capabilities.attachmentLoadStore &&
                (access.attachment->load != rhi::AttachmentLoadOp::Clear ||
                 access.attachment->store != rhi::AttachmentStoreOp::Store))
            {
                return error(Code::UnsupportedAttachmentOps);
            }
            return {};
        }

        std::optional<GraphDiagnostic> ValidateCapabilities() const
        {
            for (PassIndex pass = 0; pass < m_Plan.m_Passes.size(); ++pass)
            {
                const auto& planned = m_Plan.m_Passes[pass];
                const auto& accesses = planned.accesses;
                for (auto current = accesses.begin(); current != accesses.end(); ++current)
                {
                    if (auto error = ValidateCapability(*current, pass))
                    {
                        return error;
                    }
                    if (std::holds_alternative<rhi::BufferRange>(current->ranges.front()))
                    {
                        if (auto error =
                                ValidateBufferBindings(pass, {accesses.begin(), current}, *current))
                        {
                            return error;
                        }
                    }
                }
                if (planned.kind == PassKind::Graphics)
                {
                    if (auto error = ValidateAttachments(pass, accesses))
                    {
                        return error;
                    }
                }
            }
            for (const auto& access : m_Plan.m_Exports)
            {
                if (auto error = ValidateCapability(access, {}))
                {
                    return error;
                }
            }
            return {};
        }

        std::optional<GraphDiagnostic>
        ValidateAttachments(PassIndex pass, std::span<const PlannedAccess> accesses) const
        {
            const PlannedAccess* color = nullptr;
            const PlannedAccess* depth = nullptr;
            for (const auto& access : accesses)
            {
                if (!access.attachment)
                {
                    continue;
                }
                auto& slot = access.use.usage == Usage::DepthAttachment ? depth : color;
                if (slot)
                {
                    return Error(Code::UnsupportedAttachmentCount, pass, access, {}, {},
                                 DiagnosticLayer::Capability);
                }
                slot = &access;
            }
            if (!color)
            {
                return GraphDiagnostic{DiagnosticLayer::Capability,
                                       Code::UnsupportedAttachmentCount,
                                       pass,
                                       {},
                                       {},
                                       {}};
            }

            const auto extent = [&](const PlannedAccess& access)
            {
                const auto& spec =
                    std::get<rhi::TextureDesc>(m_Plan.m_Resources[access.input.resource].spec);
                return rhi::GetMipExtent(spec,
                                         std::get<TextureRange>(access.ranges.front()).firstMip);
            };
            if (depth && extent(*depth) != extent(*color))
            {
                return Error(Code::AttachmentExtentMismatch, pass, *depth, {}, {},
                             DiagnosticLayer::Capability);
            }
            return {};
        }

        std::optional<GraphDiagnostic> ValidateBufferBindings(PassIndex pass,
                                                              std::span<const PlannedAccess> prior,
                                                              const PlannedAccess& access) const
        {
            for (const auto& other : prior)
            {
                if (other.input.resource != access.input.resource)
                {
                    continue;
                }
                const auto a = other.use.usage;
                const auto b = access.use.usage;
                // Declarations have no command pairing yet. Enforce these RHI restrictions
                // conservatively over the pass's recorded uses of the same underlying buffer.
                if (!m_Capabilities.bufferSelfCopy && IsCopy(a) && IsCopy(b) && a != b)
                {
                    return Error(Code::UnsupportedCopy, pass, access, {}, {},
                                 DiagnosticLayer::Capability);
                }
                if (!m_Capabilities.sharedBufferUavBindings &&
                    (a == Usage::StructuredUav || b == Usage::StructuredUav) &&
                    IsBufferBinding(a) && IsBufferBinding(b))
                {
                    return Error(Code::UnsupportedUavBindings, pass, access, {}, {},
                                 DiagnosticLayer::Capability);
                }
            }
            return {};
        }

        const Graph& m_Graph;
        ExecutionCapabilities m_Capabilities;
        ExecutionPlan m_Plan;
        std::vector<ResourceState> m_State;
    };
}

namespace origo::rendergraph
{
    std::variant<ExecutionPlan, GraphDiagnostic>
    Graph::Compile(ExecutionCapabilities capabilities) const
    {
        return detail::GraphCompiler(*this, capabilities).Compile();
    }
}
