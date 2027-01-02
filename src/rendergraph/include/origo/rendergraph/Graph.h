#pragma once

#include <origo/rhi/Buffer.h>
#include <origo/rhi/CommandList.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace origo::rendergraph
{
    namespace detail
    {
        class GraphCompiler;
        struct CapturePlanner;
        class Recorder;
        struct GraphTestAccess;
    }

    using PassIndex = size_t;
    using ResourceIndex = size_t;

    enum class PassBoundary
    {
        Before,
        After
    };

    enum class TextureAspect
    {
        Color,
        Depth
    };

    struct TextureRange
    {
        TextureAspect aspect = TextureAspect::Color;
        uint32_t firstMip = 0;
        uint32_t mipCount = 1;
        uint32_t firstLayer = 0;
        uint32_t layerCount = 1;
        bool operator==(const TextureRange&) const = default;
    };

    using ResourceRange = std::variant<TextureRange, rhi::BufferRange>;

    struct VersionId
    {
        ResourceIndex resource;
        size_t version;
        bool operator==(const VersionId&) const = default;
    };

    template <typename Range> class ResourceVersion
    {
    public:
        bool operator==(const ResourceVersion&) const = default;
        // Plan-local slot shared by every version of this resource.
        [[nodiscard]] ResourceIndex GetResourceIndex() const { return m_Id.resource; }

    private:
        friend class Graph;
        friend struct detail::GraphTestAccess;
        ResourceVersion(uint64_t graph, VersionId id) : m_Graph(graph), m_Id(id) {}

        uint64_t m_Graph;
        VersionId m_Id;
    };

    using TextureVersion = ResourceVersion<TextureRange>;
    using BufferVersion = ResourceVersion<rhi::BufferRange>;

    class PassHandle
    {
    public:
        bool operator==(const PassHandle&) const = default;

    private:
        friend class Graph;
        friend class detail::Recorder;
        PassHandle(uint64_t graph, PassIndex index) : m_Graph(graph), m_Index(index) {}

        uint64_t m_Graph;
        PassIndex m_Index;
    };

    class AccessToken
    {
    public:
        bool operator==(const AccessToken&) const = default;

    private:
        friend class Graph;
        friend class ExecutionPlan;
        friend struct detail::GraphTestAccess;
        friend class detail::Recorder;
        friend struct detail::CapturePlanner;
        AccessToken(uint64_t graph, PassIndex pass, size_t access)
            : m_Graph(graph), m_Pass(pass), m_Access(access)
        {
        }

        uint64_t m_Graph;
        PassIndex m_Pass;
        size_t m_Access;
    };

    template <typename Range> struct WriteResult
    {
        ResourceVersion<Range> version;
        AccessToken token;
    };

    enum class PassKind
    {
        Graphics,
        Compute,
        Copy
    };

    enum class Usage
    {
        ColorAttachment,
        DepthAttachment,
        Sampled,
        ShaderResource,
        ConstantBuffer,
        StructuredUav,
        CopySource,
        CopyDestination,
        HostRead,
        Present,
        // One 4-byte aligned MeshIndirectRecord. The draw takes its offset from this read.
        IndirectArgument
    };

    struct AccessUse
    {
        Usage usage;
        // Leave empty for non-shader uses. Shader uses declare their stages explicitly.
        rhi::PipelineStage stages = rhi::PipelineStage::None;
        bool operator==(const AccessUse&) const = default;
    };

    enum class AccessMode
    {
        Read,
        Write,
        ReadWrite
    };

    enum class WriteCoverage
    {
        FullOverwrite,
        PartialOrUnknown
    };

    struct AttachmentOps
    {
        rhi::AttachmentLoadOp load = rhi::AttachmentLoadOp::Clear;
        rhi::AttachmentStoreOp store = rhi::AttachmentStoreOp::Store;
        std::array<float, 4> clearColor{};
        float clearDepth = rhi::kReverseZClearDepth;
    };

    enum class ResourceOrigin
    {
        Transient,
        Imported,
        Acquired
    };

    struct GpuAccessHistory
    {
        std::optional<rhi::AccessScope> writer;
        std::optional<rhi::AccessScope> transition;
        std::vector<rhi::AccessScope> visible;
        std::vector<rhi::AccessScope> readers;
        bool operator==(const GpuAccessHistory&) const = default;
    };

    struct ImportedRange
    {
        ResourceRange range;
        std::optional<uint64_t> contentRevision;
        std::optional<rhi::ImageLayout> layout;
        rhi::AccessScope lastAccess{rhi::PipelineStage::None, rhi::Access::None};
        // An explicit history must account for the last access as a writer, transition or reader.
        // Visibility alone does not record an access. Omit gpu to infer history from the last use.
        std::optional<GpuAccessHistory> gpu;
        bool operator==(const ImportedRange&) const = default;
    };

    struct ImportSnapshot
    {
        uint64_t stateRevision = 0;
        std::optional<ResourceRange> borrowedRange;
        // Disjoint ranges. A range without a content revision has undefined contents.
        std::vector<ImportedRange> ranges;
        bool operator==(const ImportSnapshot&) const = default;
    };

    struct PublishedView
    {
        uint64_t viewId;
        std::optional<uint64_t> samplerId;
        bool operator==(const PublishedView&) const = default;
    };

    struct PublishedMember
    {
        std::variant<TextureVersion, BufferVersion> version;
        ResourceRange range;
        PublishedView view;
    };

    struct PublishedSet
    {
        BufferVersion table;
        uint64_t revision;
        std::span<const PublishedMember> members;
    };

    struct PublishedBindings
    {
        BufferVersion table;
        uint64_t setRevision;
        std::span<const PublishedView> views;
    };

    enum class DiagnosticLayer
    {
        Semantic,
        Capability
    };

    enum class DiagnosticCode
    {
        ForeignPass,
        ForeignVersion,
        ForeignAccessToken,
        InvalidResource,
        InvalidImport,
        ConflictingImport,
        InvalidRange,
        RangeOutsideBorrow,
        InvalidVersion,
        OldWriteVersion,
        StaleRead,
        UndefinedRead,
        OverlappingAccess,
        ConflictingExport,
        PublishedSetMismatch,
        PublishedViewMissing,
        InvalidAccess,
        MissingUsage,
        UnsupportedMemoryUsage,
        UnsupportedStages,
        UnsupportedSubresources,
        UnsupportedAttachmentOps,
        UnsupportedCopy,
        UnsupportedUavBindings,
        UnsupportedSynchronization,
        MissingVisibility,
        UnsupportedAttachmentCount,
        AttachmentExtentMismatch
    };

    struct GraphDiagnostic
    {
        DiagnosticLayer layer;
        DiagnosticCode code;
        std::optional<PassIndex> pass;
        std::optional<VersionId> requestedVersion;
        std::optional<ResourceRange> range;
        std::optional<PassIndex> producer;
        std::optional<rhi::AccessScope> missingScope;
        // Index in the input to PlanSynchronization for errors caused by a copy observation.
        std::optional<size_t> observationIndex;
        bool operator==(const GraphDiagnostic&) const = default;
    };

    struct ExecutionCapabilities
    {
        bool textureSubresources = false;
        bool attachmentLoadStore = false;
        bool bufferSelfCopy = false;
        bool sharedBufferUavBindings = false;
    };

    struct PlannedResource
    {
        std::string name;
        std::variant<rhi::TextureDesc, rhi::BufferDesc> spec;
        ResourceOrigin origin;
        ImportSnapshot initial;
    };

    struct ContentSource
    {
        ResourceRange range;
        size_t version;
        std::optional<PassIndex> producer;
        std::optional<uint64_t> importedRevision;
    };

    struct PublishedAccess
    {
        uint64_t setRevision;
        PublishedView view;
    };

    struct PublishedSetUse
    {
        VersionId table;
        uint64_t revision;
    };

    struct PlannedAccess
    {
        VersionId input;
        std::optional<VersionId> output;
        AccessUse use;
        AccessMode mode;
        WriteCoverage coverage;
        std::optional<AttachmentOps> attachment;
        std::optional<PublishedAccess> published;
        std::vector<ResourceRange> ranges;
        std::vector<ContentSource> sources;
    };

    struct PlannedPass
    {
        std::string name;
        PassKind kind;
        // Position is the pass-local index of its AccessToken.
        std::vector<PlannedAccess> accesses;
        std::vector<PublishedSetUse> publishedSets;
    };

    class ExecutionPlan
    {
    public:
        [[nodiscard]] std::span<const PlannedResource> GetResources() const { return m_Resources; }
        [[nodiscard]] std::span<const PlannedPass> GetPasses() const { return m_Passes; }
        [[nodiscard]] std::span<const PlannedAccess> GetExports() const { return m_Exports; }
        [[nodiscard]] std::span<const std::vector<ContentSource>> GetFinalContents() const
        {
            return m_FinalContents;
        }

    private:
        friend class detail::GraphCompiler;
        friend class detail::Recorder;
        friend struct detail::CapturePlanner;
        ExecutionPlan() = default;
        [[nodiscard]] const PlannedAccess* FindAccess(AccessToken token) const;

        using ImportHandle = std::variant<std::monostate, rhi::TextureHandle, rhi::BufferHandle>;

        uint64_t m_GraphId;
        std::vector<PlannedResource> m_Resources;
        // Indexed by resource slot. A handle preserves identity without owning the resource.
        std::vector<ImportHandle> m_ImportHandles;
        std::vector<PlannedPass> m_Passes;
        std::vector<PlannedAccess> m_Exports;
        std::vector<std::vector<ContentSource>> m_FinalContents;
    };

    class Graph
    {
    public:
        Graph();
        Graph(const Graph&) = delete;
        Graph& operator=(const Graph&) = delete;

        [[nodiscard]] TextureVersion CreateTexture(std::string name, rhi::TextureDesc spec);
        [[nodiscard]] BufferVersion CreateBuffer(std::string name, rhi::BufferDesc spec);
        [[nodiscard]] TextureVersion ImportTexture(std::string name, rhi::TextureHandle handle,
                                                   rhi::TextureDesc spec, ImportSnapshot initial);
        [[nodiscard]] BufferVersion ImportBuffer(std::string name, rhi::BufferHandle handle,
                                                 rhi::BufferDesc spec, ImportSnapshot initial);
        // Declares the swapchain slot for this graph. Acquisition is bound when recording.
        [[nodiscard]] TextureVersion ImportAcquiredTexture(std::string name, rhi::TextureDesc spec,
                                                           ImportSnapshot initial);
        [[nodiscard]] PassHandle AddPass(std::string name, PassKind kind);

        template <typename Range>
        [[nodiscard]] AccessToken Read(PassHandle pass, ResourceVersion<Range> input, AccessUse use,
                                       Range range)
        {
            return AddAccess(pass, input.m_Graph,
                             MakeAccess(input.m_Id, use, AccessMode::Read,
                                        WriteCoverage::PartialOrUnknown, {range}));
        }

        template <typename Range>
        [[nodiscard]] WriteResult<Range> Write(PassHandle pass, ResourceVersion<Range> input,
                                               AccessUse use, Range range, WriteCoverage coverage)
        {
            return AddWrite(pass, input, use, AccessMode::Write, coverage, {range});
        }

        // Disjoint buffer ranges can share one version, for example the texel rows of a readback.
        [[nodiscard]] WriteResult<rhi::BufferRange> Write(PassHandle pass, BufferVersion input,
                                                          AccessUse use,
                                                          std::span<const rhi::BufferRange> ranges,
                                                          WriteCoverage coverage);

        template <typename Range>
        [[nodiscard]] WriteResult<Range> ReadWrite(PassHandle pass, ResourceVersion<Range> input,
                                                   AccessUse use, Range range)
        {
            return AddWrite(pass, input, use, AccessMode::ReadWrite,
                            WriteCoverage::PartialOrUnknown, {range});
        }

        [[nodiscard]] WriteResult<TextureRange> UseAttachment(PassHandle pass, TextureVersion input,
                                                              TextureRange range,
                                                              AttachmentOps attachment);
        void ReadPublished(PassHandle pass, const PublishedSet& set,
                           const PublishedBindings& bindings, rhi::PipelineStage stages);

        // Export prepares a version for Sampled, ShaderResource, ConstantBuffer, CopySource,
        // HostRead or Present.
        template <typename Range>
        void Export(ResourceVersion<Range> input, AccessUse use, Range range)
        {
            AddExport(input.m_Graph, input.m_Id, use, {range});
        }

        void Export(BufferVersion input, AccessUse use, std::span<const rhi::BufferRange> ranges);
        [[nodiscard]] std::optional<GraphDiagnostic> ValidateAccessToken(PassHandle pass,
                                                                         AccessToken token) const;
        [[nodiscard]] std::variant<ExecutionPlan, GraphDiagnostic>
        Compile(ExecutionCapabilities capabilities = {}) const;

    private:
        friend class detail::GraphCompiler;
        friend struct detail::GraphTestAccess;

        struct AcquiredSlot
        {
            bool operator==(const AcquiredSlot&) const = default;
        };

        struct SyntheticIdentity
        {
            uint64_t value;
            bool operator==(const SyntheticIdentity&) const = default;
        };

        using ImportIdentity = std::variant<std::monostate, rhi::TextureHandle, rhi::BufferHandle,
                                            AcquiredSlot, SyntheticIdentity>;

        struct ResourceDeclaration
        {
            PlannedResource resource;
            ImportIdentity identity;
        };

        struct AccessDeclaration
        {
            uint64_t graph;
            PlannedAccess access;
        };

        struct PassDeclaration
        {
            std::string name;
            PassKind kind;
            std::vector<AccessDeclaration> accesses;
            std::vector<PublishedSetUse> publishedSets;
            std::optional<GraphDiagnostic> error;
        };

        [[nodiscard]] ResourceIndex AddResource(PlannedResource resource, ImportIdentity identity);
        [[nodiscard]] static PlannedAccess MakeAccess(VersionId input, AccessUse use,
                                                      AccessMode mode, WriteCoverage coverage,
                                                      std::vector<ResourceRange> ranges);
        [[nodiscard]] AccessToken AddAccess(PassHandle pass, uint64_t graph, PlannedAccess access);
        void AddExport(uint64_t graph, VersionId input, AccessUse use,
                       std::vector<ResourceRange> ranges);
        [[nodiscard]] bool OwnsPass(PassHandle pass) const;
        void RecordError(std::optional<GraphDiagnostic>& target, GraphDiagnostic error);

        template <typename Range>
        WriteResult<Range> AddWrite(PassHandle pass, ResourceVersion<Range> input, AccessUse use,
                                    AccessMode mode, WriteCoverage coverage,
                                    std::vector<ResourceRange> ranges)
        {
            auto access = MakeAccess(input.m_Id, use, mode, coverage, std::move(ranges));
            const auto output = *access.output;
            return {ResourceVersion<Range>(input.m_Graph, output),
                    AddAccess(pass, input.m_Graph, std::move(access))};
        }

        uint64_t m_Id;
        std::vector<ResourceDeclaration> m_Resources;
        std::vector<PassDeclaration> m_Passes;
        std::vector<AccessDeclaration> m_Exports;
        std::optional<GraphDiagnostic> m_Error;
    };

    [[nodiscard]] std::string DumpGraph(const ExecutionPlan& plan);
}
