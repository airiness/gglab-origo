#include <origo/core/CheckedArithmetic.h>
#include <origo/rendergraph/Capture.h>
#include <origo/rendergraph/Synchronization.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace origo::rendergraph::detail
{
    struct GraphTestAccess
    {
        static TextureVersion ImportTexture(Graph& graph, uint64_t id, std::string name,
                                            rhi::TextureDesc spec, ImportSnapshot initial)
        {
            const auto index = graph.AddResource(
                {std::move(name), std::move(spec), ResourceOrigin::Imported, std::move(initial)},
                Graph::SyntheticIdentity{id});
            return {graph.m_Id, {index, 0}};
        }

        static BufferVersion ImportBuffer(Graph& graph, uint64_t id, std::string name,
                                          rhi::BufferDesc spec, ImportSnapshot initial)
        {
            const auto index = graph.AddResource(
                {std::move(name), std::move(spec), ResourceOrigin::Imported, std::move(initial)},
                Graph::SyntheticIdentity{id});
            return BufferVersionFor(graph, index);
        }

    private:
        static BufferVersion BufferVersionFor(Graph& graph, ResourceIndex index)
        {
            return {graph.m_Id, {index, 0}};
        }
    };
}

namespace
{
    using namespace origo::rendergraph;
    namespace rhi = origo::rhi;

    using Code = DiagnosticCode;
    using Layer = DiagnosticLayer;
    using Stage = rhi::PipelineStage;
    using Coverage = WriteCoverage;

    constexpr auto kFull = Coverage::FullOverwrite;
    constexpr AccessUse kCopySource{Usage::CopySource};
    constexpr AccessUse kCopyDestination{Usage::CopyDestination};
    constexpr AccessUse kSample{Usage::Sampled, Stage::FragmentShader};
    constexpr AccessUse kComputeRead{Usage::ShaderResource, Stage::ComputeShader};
    constexpr AccessUse kVertexRead{Usage::ShaderResource, Stage::VertexShader};
    constexpr AccessUse kUav{Usage::StructuredUav, Stage::ComputeShader};
    constexpr TextureRange kMip0{};
    constexpr TextureRange kMip1{.firstMip = 1};
    constexpr rhi::BufferRange kWholeBuffer{0, 48};
    constexpr rhi::BufferRange kFirstPart{0, 16};
    constexpr rhi::BufferRange kRest{16, 32};
    constexpr auto kBufferUsage = rhi::BufferUsage::CopySource | rhi::BufferUsage::CopyDestination |
                                  rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ShaderReadWrite;
    constexpr auto kMaxBytes = std::numeric_limits<uint64_t>::max();

    static_assert(origo::core::ContainsByteRange(0, 0, 0));
    static_assert(origo::core::ContainsByteRange(kMaxBytes, kMaxBytes, 0));
    static_assert(!origo::core::ContainsByteRange(0, 1, 0));
    static_assert(origo::core::ContainsByteRange(kMaxBytes, kMaxBytes - 1, 1));
    static_assert(!origo::core::ContainsByteRange(kMaxBytes, kMaxBytes - 1, 2));
    static_assert(!origo::core::ContainsByteRange(16, kMaxBytes, 1));

    void Check(bool condition, std::string_view message,
               std::source_location where = std::source_location::current())
    {
        if (!condition)
        {
            throw std::runtime_error(std::to_string(where.line()) + " " + std::string(message));
        }
    }

    ExecutionPlan ExpectPlan(std::variant<ExecutionPlan, GraphDiagnostic> result,
                             std::source_location where = std::source_location::current())
    {
        const auto* error = std::get_if<GraphDiagnostic>(&result);
        if (error)
        {
            throw std::runtime_error(std::to_string(where.line()) + " unexpected diagnostic " +
                                     std::to_string(static_cast<int>(error->code)));
        }
        return std::get<ExecutionPlan>(std::move(result));
    }

    template <typename T>
    void ExpectError(const std::variant<T, GraphDiagnostic>& result,
                     const GraphDiagnostic& expected,
                     std::source_location where = std::source_location::current())
    {
        const auto* error = std::get_if<GraphDiagnostic>(&result);
        Check(error != nullptr, "expected a diagnostic", where);
        Check(error->code == expected.code, "diagnostic code", where);
        Check(error->layer == expected.layer, "diagnostic layer", where);
        Check(error->pass == expected.pass, "diagnostic pass", where);
        Check(error->requestedVersion == expected.requestedVersion, "diagnostic version", where);
        Check(error->range == expected.range, "diagnostic range", where);
        Check(error->producer == expected.producer, "diagnostic producer", where);
    }

    rhi::TextureDesc Color(uint32_t mips = 1, uint32_t layers = 1)
    {
        return {.width = 16,
                .height = 16,
                .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                         rhi::TextureUsage::CopySource,
                .mipCount = mips,
                .layerCount = layers};
    }

    rhi::BufferDesc Buffer()
    {
        return {.sizeBytes = kWholeBuffer.sizeBytes, .usage = kBufferUsage};
    }

    ImportSnapshot Defined(rhi::BufferRange range, uint64_t revision = 0)
    {
        return {.stateRevision = 2, .ranges = {{range, revision}}};
    }

    BufferVersion Import(Graph& graph, uint64_t id, ImportSnapshot initial)
    {
        return detail::GraphTestAccess::ImportBuffer(graph, id, "Buffer", Buffer(),
                                                     std::move(initial));
    }

    void TestDump()
    {
        Graph empty;
        Check(DumpGraph(ExpectPlan(empty.Compile())).empty(), "empty graph");
        const auto build = []
        {
            Graph graph;
            const auto target = graph.CreateTexture("Color", Color());
            const auto pass = graph.AddPass("Clear", PassKind::Graphics);
            const auto clear = graph.UseAttachment(pass, target, kMip0, {});
            Check(!graph.ValidateAccessToken(pass, clear.token), "own token");
            graph.Export(clear.version, kCopySource, kMip0);
            auto plan = ExpectPlan(graph.Compile());
            static_cast<void>(graph.AddPass("Later", PassKind::Copy));
            Check(plan.GetPasses().size() == 1, "plan must own its data");
            return plan;
        };
        const auto dump = DumpGraph(build());
        Check(dump == DumpGraph(build()), "deterministic output across graph identities");
        Check(dump == "r0 \"Color\" texture transient\n"
                      "p0 \"Clear\" graphics\n"
                      "  write color-attachment r0.v0 -> r0.v1 color mip[0,1) layer[0,1)\n"
                      "export copy-source r0.v1 color mip[0,1) layer[0,1)\n"
                      "    color mip[0,1) layer[0,1) <- r0.v1 p0\n",
              "text dump fields and order");
    }

    void TestTextureVersions()
    {
        constexpr ExecutionCapabilities subresources{.textureSubresources = true};
        {
            Graph graph;
            const auto unused = graph.CreateTexture("Oversized mip chain",
                                                    {.width = 4, .height = 1, .mipCount = 4});
            static_cast<void>(unused);
            ExpectError(graph.Compile(subresources), {Layer::Semantic,
                                                      Code::InvalidResource,
                                                      {},
                                                      VersionId{0, 0},
                                                      TextureRange{.mipCount = 4},
                                                      {}});
        }
        for (const auto requested : {kMip0, kMip1})
        {
            Graph graph;
            const auto texture = graph.CreateTexture("Texture", Color(2));
            const auto clear = graph.AddPass("Clear", PassKind::Graphics);
            const auto t1 = graph.UseAttachment(clear, texture, kMip0, {}).version;
            const auto sample = graph.AddPass("Sample", PassKind::Graphics);
            static_cast<void>(graph.Read(sample, t1, kSample, requested));
            const auto target = graph.CreateTexture("Sample output", Color());
            static_cast<void>(graph.UseAttachment(sample, target, kMip0, {}));
            if (requested == kMip0)
            {
                const auto plan = ExpectPlan(graph.Compile(subresources));
                const auto& source = plan.GetPasses()[1].accesses[0].sources[0];
                Check(source.range == ResourceRange{kMip0} && source.producer == 0 &&
                          source.version == 1,
                      "only generated mip has pass provenance");
                ExpectError(graph.Compile(), {Layer::Capability,
                                              Code::UnsupportedSubresources,
                                              0,
                                              VersionId{0, 0},
                                              kMip0,
                                              {}});
            }
            else
            {
                ExpectError(graph.Compile(),
                            {Layer::Semantic, Code::UndefinedRead, 1, VersionId{0, 1}, kMip1, {}});
            }
        }

        for (bool overwriteRequestedMip : {false, true})
        {
            Graph graph;
            const auto texture = graph.CreateTexture("Texture", Color(2));
            const auto clear = graph.AddPass("Clear", PassKind::Graphics);
            const auto t1 = graph.UseAttachment(clear, texture, kMip0, {}).version;
            const auto nextMip = graph.AddPass("NextMip", PassKind::Graphics);
            // Declaration order should not affect the pass-entrance read.
            const auto t2 = graph.UseAttachment(nextMip, t1, kMip1, {}).version;
            static_cast<void>(graph.Read(nextMip, t1, kSample, kMip0));
            const auto later = graph.AddPass("Later", PassKind::Graphics);
            const auto target = graph.CreateTexture("Sample output", Color());
            static_cast<void>(graph.UseAttachment(later, target, kMip0, {}));
            const auto range = overwriteRequestedMip ? kMip1 : kMip0;
            static_cast<void>(graph.Read(later, t1, kSample, range));
            if (overwriteRequestedMip)
            {
                ExpectError(graph.Compile(subresources),
                            {Layer::Semantic, Code::StaleRead, 2, VersionId{0, 1}, kMip1, 1});
            }
            else
            {
                static_cast<void>(graph.Read(later, t2, kSample, kMip1));
                const auto plan = ExpectPlan(graph.Compile(subresources));
                Check(plan.GetPasses()[2].accesses[1].sources[0].producer == 0 &&
                          plan.GetPasses()[2].accesses[2].sources[0].producer == 1,
                      "older version remains readable only where untouched");
            }
        }

        for (bool writeFirst : {false, true})
        {
            Graph graph;
            const auto texture = graph.CreateTexture("Texture", Color());
            const auto clear = graph.AddPass("Clear", PassKind::Graphics);
            const auto t1 = graph.UseAttachment(clear, texture, kMip0, {}).version;
            const auto alias = graph.AddPass("Aliased", PassKind::Graphics);
            if (writeFirst)
            {
                static_cast<void>(graph.UseAttachment(alias, t1, kMip0, {}));
            }
            static_cast<void>(graph.Read(alias, t1, kSample, kMip0));
            if (!writeFirst)
            {
                static_cast<void>(graph.UseAttachment(alias, t1, kMip0, {}));
            }
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::OverlappingAccess, 1, VersionId{0, 1}, kMip0, 1});
        }
    }

    void TestBufferContents()
    {
        {
            Graph graph;
            const auto buffer = graph.CreateBuffer("Scratch", Buffer());
            const auto update = graph.AddPass("Update", PassKind::Compute);
            static_cast<void>(graph.ReadWrite(update, buffer, kUav, kWholeBuffer));
            ExpectError(
                graph.Compile(),
                {Layer::Semantic, Code::UndefinedRead, 0, VersionId{0, 0}, kWholeBuffer, {}});
        }
        {
            Graph graph;
            const auto buffer = graph.CreateBuffer("Scratch", Buffer());
            const auto clear = graph.AddPass("Clear", PassKind::Compute);
            const auto initialized = graph.Write(clear, buffer, kUav, kWholeBuffer, kFull);
            const auto update = graph.AddPass("Update", PassKind::Compute);
            const auto partial = graph.Write(update, initialized.version, kUav, kWholeBuffer,
                                             Coverage::PartialOrUnknown);
            const auto copy = graph.AddPass("Copy", PassKind::Copy);
            static_cast<void>(graph.Read(copy, partial.version, kCopySource, kWholeBuffer));
            ExpectError(graph.Compile(), {Layer::Semantic, Code::UndefinedRead, 2, VersionId{0, 2},
                                          kWholeBuffer, 1});
        }

        for (bool fillRest : {false, true})
        {
            Graph graph;
            const auto buffer = Import(graph, 7, Defined(kFirstPart));
            const auto alias = Import(graph, 7, Defined(kFirstPart));
            Check(buffer == alias, "same imported identity shares a chain");
            auto input = alias;
            if (fillRest)
            {
                const auto pass = graph.AddPass("Fill", PassKind::Compute);
                input = graph.Write(pass, buffer, kUav, kRest, kFull).version;
            }
            const auto read = graph.AddPass("Read", PassKind::Compute);
            const rhi::BufferRange request{8, 16};
            static_cast<void>(graph.Read(read, input, kComputeRead, request));
            if (fillRest)
            {
                const auto plan = ExpectPlan(graph.Compile());
                const auto& sources = plan.GetPasses().back().accesses[0].sources;
                Check(plan.GetResources().size() == 1 && sources.size() == 2 &&
                          sources[0].range == ResourceRange{rhi::BufferRange{8, 8}} &&
                          sources[0].importedRevision == 0 &&
                          sources[1].range == ResourceRange{rhi::BufferRange{16, 8}} &&
                          sources[1].producer == 0,
                      "merged content preserves per-range sources, including import revision zero");
            }
            else
            {
                ExpectError(graph.Compile(), {Layer::Semantic,
                                              Code::UndefinedRead,
                                              0,
                                              VersionId{0, 0},
                                              rhi::BufferRange{16, 8},
                                              {}});
            }
        }

        for (bool readModified : {false, true})
        {
            Graph graph;
            const auto buffer = Import(graph, 5, Defined(kWholeBuffer));
            const auto write = graph.AddPass("Write", PassKind::Compute);
            const auto v1 =
                graph.Write(write, buffer, kUav, kFirstPart, Coverage::PartialOrUnknown).version;
            const auto read = graph.AddPass("Read", PassKind::Compute);
            static_cast<void>(
                graph.Read(read, v1, kComputeRead, readModified ? kFirstPart : kRest));
            if (readModified)
            {
                ExpectError(graph.Compile(), {Layer::Semantic, Code::UndefinedRead, 1,
                                              VersionId{0, 1}, kFirstPart, 0});
            }
            else
            {
                const auto plan = ExpectPlan(graph.Compile());
                Check(plan.GetPasses()[1].accesses[0].sources[0].importedRevision == 0,
                      "partial write preserves validity outside its declaration");
            }
        }

        for (bool initialized : {false, true})
        {
            Graph graph;
            const auto buffer = Import(graph, 6, Defined(initialized ? kWholeBuffer : kFirstPart));
            const auto update = graph.AddPass("Update", PassKind::Compute);
            const auto v1 = graph.ReadWrite(update, buffer, kUav, kRest).version;
            const auto read = graph.AddPass("Read", PassKind::Compute);
            static_cast<void>(graph.Read(read, v1, kComputeRead, kWholeBuffer));
            if (initialized)
            {
                const auto plan = ExpectPlan(graph.Compile());
                Check(plan.GetPasses()[0].accesses[0].sources[0].range == ResourceRange{kRest},
                      "read-write preserves the initialized bytes it does not modify");
            }
            else
            {
                ExpectError(graph.Compile(),
                            {Layer::Semantic, Code::UndefinedRead, 0, VersionId{0, 0}, kRest, {}});
            }
        }
    }

    void TestDisjointWritesInOnePass()
    {
        constexpr ExecutionCapabilities capabilities{.sharedBufferUavBindings = true};
        constexpr uint64_t kInputRevision = 41;
        for (const bool writeFirst : {true, false})
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kWholeBuffer, kInputRevision));
            const auto update = graph.AddPass("Update disjoint ranges", PassKind::Compute);
            const auto first = writeFirst ? graph.Write(update, buffer, kUav, kFirstPart, kFull)
                                          : graph.ReadWrite(update, buffer, kUav, kRest);
            const auto second = writeFirst
                                    ? graph.ReadWrite(update, first.version, kUav, kRest)
                                    : graph.Write(update, first.version, kUav, kFirstPart, kFull);
            const auto consume = graph.AddPass("Read both results", PassKind::Compute);
            static_cast<void>(graph.Read(consume, second.version, kComputeRead, kWholeBuffer));

            const auto plan = ExpectPlan(graph.Compile(capabilities));
            const auto& writes = plan.GetPasses()[0].accesses;
            Check(writes[0].output == VersionId{0, 1} && writes[1].input == VersionId{0, 1} &&
                      writes[1].output == VersionId{0, 2},
                  "both writes must advance the same version chain");
            const auto& sources = writes[writeFirst ? 1 : 0].sources;
            Check(sources.size() == 1 && sources[0].range == ResourceRange{kRest} &&
                      sources[0].version == 0 && !sources[0].producer &&
                      sources[0].importedRevision == kInputRevision,
                  "ReadWrite must consume the contents at pass entry");
            const auto& results = plan.GetPasses()[1].accesses[0].sources;
            Check(results.size() == 2 && results[0].range == ResourceRange{kFirstPart} &&
                      results[0].version == (writeFirst ? 1u : 2u) && results[0].producer == 0 &&
                      results[1].range == ResourceRange{kRest} &&
                      results[1].version == (writeFirst ? 2u : 1u) && results[1].producer == 0,
                  "the later pass must see the new version for each range");
        }

        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kWholeBuffer));
            const auto pass = graph.AddPass("Stale write input", PassKind::Compute);
            static_cast<void>(graph.Write(pass, buffer, kUav, kFirstPart, kFull));
            static_cast<void>(graph.ReadWrite(pass, buffer, kUav, kRest));
            ExpectError(graph.Compile(capabilities),
                        {Layer::Semantic, Code::OldWriteVersion, 0, VersionId{0, 0}, kRest, 0});
        }
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kWholeBuffer));
            const auto pass = graph.AddPass("Overlapping writes", PassKind::Compute);
            const auto first = graph.Write(pass, buffer, kUav, kFirstPart, kFull);
            static_cast<void>(graph.ReadWrite(pass, first.version, kUav, rhi::BufferRange{8, 16}));
            ExpectError(graph.Compile(capabilities), {Layer::Semantic, Code::OverlappingAccess, 0,
                                                      VersionId{0, 1}, rhi::BufferRange{8, 8}, 0});
        }
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kFirstPart));
            const auto pass = graph.AddPass("Undefined ReadWrite input", PassKind::Compute);
            const auto first = graph.Write(pass, buffer, kUav, kFirstPart, kFull);
            static_cast<void>(graph.ReadWrite(pass, first.version, kUav, kRest));
            ExpectError(graph.Compile(capabilities),
                        {Layer::Semantic, Code::UndefinedRead, 0, VersionId{0, 1}, kRest, {}});
        }
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kWholeBuffer));
            const auto pass = graph.AddPass("Read disjoint from write", PassKind::Compute);
            const auto first = graph.Write(pass, buffer, kUav, kFirstPart, kFull);
            static_cast<void>(graph.Read(pass, buffer, kComputeRead, kRest));
            static_cast<void>(ExpectPlan(graph.Compile(capabilities)));
            static_cast<void>(graph.Read(pass, first.version, kComputeRead, kRest));
            ExpectError(graph.Compile(capabilities),
                        {Layer::Semantic, Code::InvalidVersion, 0, VersionId{0, 1}, kRest, {}});
        }
    }

    void TestCapabilityBoundaries()
    {
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kWholeBuffer));
            const auto copy = graph.AddPass("Copy", PassKind::Copy);
            static_cast<void>(graph.Read(copy, buffer, kCopySource, kFirstPart));
            static_cast<void>(graph.Write(copy, buffer, kCopyDestination, kRest, kFull));
            ExpectError(graph.Compile(),
                        {Layer::Capability, Code::UnsupportedCopy, 0, VersionId{0, 0}, kRest, {}});
            static_cast<void>(ExpectPlan(graph.Compile({.bufferSelfCopy = true})));
        }
        for (const auto secondary :
             {Usage::ShaderResource, Usage::ConstantBuffer, Usage::StructuredUav})
        {
            Graph graph;
            auto spec = Buffer();
            spec.usage = spec.usage | rhi::BufferUsage::ConstantBuffer;
            const auto buffer = detail::GraphTestAccess::ImportBuffer(graph, 4, "Buffer", spec,
                                                                      Defined(kWholeBuffer));
            const auto pass = graph.AddPass("Dispatch", PassKind::Compute);
            const auto v1 = graph.Write(pass, buffer, kUav, kFirstPart, kFull).version;
            if (secondary == Usage::StructuredUav)
            {
                static_cast<void>(graph.Write(pass, v1, kUav, kRest, kFull));
            }
            else
            {
                static_cast<void>(
                    graph.Read(pass, buffer, {secondary, Stage::ComputeShader}, kRest));
            }
            const size_t inputVersion = secondary == Usage::StructuredUav ? 1 : 0;
            ExpectError(graph.Compile(), {Layer::Capability,
                                          Code::UnsupportedUavBindings,
                                          0,
                                          VersionId{0, inputVersion},
                                          kRest,
                                          {}});
            static_cast<void>(ExpectPlan(graph.Compile({.sharedBufferUavBindings = true})));
        }
        {
            Graph graph;
            auto spec = Buffer();
            spec.usage = rhi::BufferUsage::CopySource;
            const auto buffer = detail::GraphTestAccess::ImportBuffer(graph, 4, "Buffer", spec,
                                                                      Defined(kFirstPart));
            const auto pass = graph.AddPass("Read", PassKind::Compute);
            static_cast<void>(graph.Read(pass, buffer, kComputeRead, kFirstPart));
            ExpectError(
                graph.Compile(),
                {Layer::Capability, Code::MissingUsage, 0, VersionId{0, 0}, kFirstPart, {}});
        }
        {
            Graph graph;
            const auto buffer =
                graph.CreateBuffer("Readback", {.sizeBytes = 48,
                                                .memoryUsage = rhi::MemoryUsage::Readback,
                                                .usage = rhi::BufferUsage::CopyDestination});
            const auto pass = graph.AddPass("Copy", PassKind::Copy);
            static_cast<void>(graph.Write(pass, buffer, kCopyDestination, kFirstPart, kFull));
            ExpectError(graph.Compile(), {Layer::Capability,
                                          Code::UnsupportedMemoryUsage,
                                          0,
                                          VersionId{0, 0},
                                          kFirstPart,
                                          {}});
        }
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kFirstPart));
            const auto pass = graph.AddPass("Read", PassKind::Compute);
            static_cast<void>(graph.Read(pass, buffer, kVertexRead, kFirstPart));
            ExpectError(
                graph.Compile(),
                {Layer::Capability, Code::UnsupportedStages, 0, VersionId{0, 0}, kFirstPart, {}});
            const auto later = graph.AddPass("Later", PassKind::Compute);
            static_cast<void>(graph.Read(later, buffer, kComputeRead, kRest));
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::UndefinedRead, 1, VersionId{0, 0}, kRest, {}});
        }
        for (const auto kind : {PassKind::Graphics, PassKind::Compute})
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kFirstPart));
            const auto pass = graph.AddPass("Read", kind);
            if (kind == PassKind::Graphics)
            {
                const auto color = graph.CreateTexture("Color", Color());
                static_cast<void>(graph.UseAttachment(pass, color, kMip0, {}));
            }
            static_cast<void>(graph.Read(
                pass, buffer, {Usage::ShaderResource, Stage::VertexShader | Stage::ComputeShader},
                kFirstPart));
            ExpectError(
                graph.Compile(),
                {Layer::Capability, Code::UnsupportedStages, 0, VersionId{0, 0}, kFirstPart, {}});
        }
    }

    void TestExportUsages()
    {
        for (const auto use : {kCopyDestination, kUav})
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kWholeBuffer));
            graph.Export(buffer, use, kWholeBuffer);
            ExpectError(
                graph.Compile(),
                {Layer::Capability, Code::InvalidAccess, {}, VersionId{0, 0}, kWholeBuffer, {}});
        }
        for (const auto use : {kCopyDestination, AccessUse{Usage::ColorAttachment}})
        {
            Graph graph;
            auto spec = Color();
            spec.usage = spec.usage | rhi::TextureUsage::CopyDestination;
            const auto color = graph.CreateTexture("Color", spec);
            const auto clear = graph.AddPass("Clear", PassKind::Graphics);
            const auto initialized = graph.UseAttachment(clear, color, kMip0, {}).version;
            graph.Export(initialized, use, kMip0);
            ExpectError(graph.Compile(),
                        {Layer::Capability, Code::InvalidAccess, {}, VersionId{0, 1}, kMip0, {}});
        }
        {
            Graph graph;
            const auto depth =
                graph.CreateTexture("Depth", {.width = 16,
                                              .height = 16,
                                              .format = rhi::TextureFormat::D32Float,
                                              .usage = rhi::TextureUsage::DepthAttachment});
            constexpr TextureRange range{TextureAspect::Depth};
            const auto color = graph.CreateTexture("Color", Color());
            const auto clear = graph.AddPass("Clear color and depth", PassKind::Graphics);
            static_cast<void>(graph.UseAttachment(clear, color, kMip0, {}));
            const auto initialized = graph.UseAttachment(clear, depth, range, {}).version;
            graph.Export(initialized, {Usage::DepthAttachment}, range);
            ExpectError(graph.Compile(),
                        {Layer::Capability, Code::InvalidAccess, {}, VersionId{0, 1}, range, {}});
        }
        constexpr auto vertexCompute = Stage::VertexShader | Stage::ComputeShader;
        constexpr auto fragmentCompute = Stage::FragmentShader | Stage::ComputeShader;
        using Scope = rhi::AccessScope;
        using Access = rhi::Access;
        for (const auto& [use, destination] :
             {std::pair{kCopySource, Scope{Stage::Copy, Access::CopyRead}},
              std::pair{kComputeRead, Scope{Stage::ComputeShader, Access::ShaderRead}},
              std::pair{AccessUse{Usage::ConstantBuffer, Stage::VertexShader},
                        Scope{Stage::VertexShader, Access::ConstantRead}},
              std::pair{AccessUse{Usage::ShaderResource, vertexCompute},
                        Scope{vertexCompute, Access::ShaderRead}},
              std::pair{AccessUse{Usage::ConstantBuffer, fragmentCompute},
                        Scope{fragmentCompute, Access::ConstantRead}}})
        {
            Graph graph;
            auto spec = Buffer();
            spec.usage = spec.usage | rhi::BufferUsage::ConstantBuffer;
            const auto buffer = graph.CreateBuffer("Buffer", spec);
            const auto initialize = graph.AddPass("Initialize", PassKind::Compute);
            const auto written = graph.Write(initialize, buffer, kUav, kWholeBuffer, kFull).version;
            graph.Export(written, use, kWholeBuffer);
            const auto plan = ExpectPlan(graph.Compile());
            const auto& exported = plan.GetExports()[0];
            Check(exported.use == use && exported.mode == AccessMode::Read &&
                      exported.sources.size() == 1 && exported.sources.front().producer == 0,
                  "read-only exports must preserve the declared usage and source");
            const auto sync = std::get<SynchronizationPlan>(PlanSynchronization(plan));
            Check(sync.barriers.size() == 1 && !sync.barriers.front().beforePass &&
                      sync.barriers.front().destination == destination,
                  "buffer export barrier must use the declared read scope");
        }
        {
            Graph graph;
            const auto color = graph.CreateTexture("Color", Color());
            const auto clear = graph.AddPass("Clear", PassKind::Graphics);
            const auto initialized = graph.UseAttachment(clear, color, kMip0, {}).version;
            constexpr auto stages = vertexCompute | Stage::FragmentShader;
            graph.Export(initialized, {Usage::Sampled, stages}, kMip0);
            const auto sync =
                std::get<SynchronizationPlan>(PlanSynchronization(ExpectPlan(graph.Compile())));
            Check(sync.barriers.size() == 2, "expected a clear barrier and one export barrier");
            const auto& barrier = sync.barriers.back();
            Check(!barrier.beforePass && barrier.texture &&
                      barrier.texture->after == rhi::ImageLayout::ShaderReadOnly &&
                      barrier.destination == Scope{stages, Access::ShaderRead},
                  "sampled export must transition once and cover all declared shader stages");
        }
        for (const auto stages : {Stage::None, Stage::VertexShader | Stage::Copy})
        {
            Graph graph;
            const auto buffer = Import(graph, 4, Defined(kWholeBuffer));
            graph.Export(buffer, {Usage::ShaderResource, stages}, kWholeBuffer);
            ExpectError(graph.Compile(), {Layer::Capability,
                                          Code::UnsupportedStages,
                                          {},
                                          VersionId{0, 0},
                                          kWholeBuffer,
                                          {}});
        }
    }

    void TestIdentityAndRanges()
    {
        {
            Graph graph;
            const auto buffer = graph.CreateBuffer("Buffer", Buffer());
            const auto first = graph.AddPass("First", PassKind::Compute);
            const auto write = graph.Write(first, buffer, kUav, kFirstPart, kFull);
            const auto second = graph.AddPass("Second", PassKind::Compute);
            const auto tokenError = graph.ValidateAccessToken(second, write.token);
            Check(tokenError == GraphDiagnostic{Layer::Semantic, Code::ForeignAccessToken, 1,
                                                VersionId{0, 0}, kFirstPart, 0},
                  "access credential cannot be used from another pass");
            static_cast<void>(graph.Write(second, buffer, kUav, kRest, kFull));
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::OldWriteVersion, 1, VersionId{0, 0}, kRest, 0});
        }
        {
            Graph graph;
            Graph other;
            const auto buffer = graph.CreateBuffer("SameName", Buffer());
            const auto local = other.CreateBuffer("SameName", Buffer());
            const auto pass = other.AddPass("Read", PassKind::Compute);
            Check(buffer != local, "debug name and numeric index do not establish identity");
            static_cast<void>(other.Read(pass, buffer, kComputeRead, kFirstPart));
            ExpectError(
                other.Compile(),
                {Layer::Semantic, Code::ForeignVersion, 0, VersionId{0, 0}, kFirstPart, {}});
            static_cast<void>(graph.Read(pass, buffer, kComputeRead, kFirstPart));
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::ForeignPass, 0, VersionId{0, 0}, kFirstPart, {}});
        }
        {
            Graph owner;
            Graph other;
            const auto target = owner.CreateTexture("Target", Color());
            const auto otherTarget = other.CreateTexture("Other target", Color());
            const auto pass = owner.AddPass("Clear", PassKind::Graphics);
            const auto valid = owner.UseAttachment(pass, target, {}, {});
            const auto rejected = other.UseAttachment(pass, otherTarget, {}, {});
            Check(rejected.token != valid.token && owner.ValidateAccessToken(pass, rejected.token),
                  "a rejected declaration cannot name access zero in the pass owner's graph");
            const std::array requests{
                CaptureRequest{rejected.token, PassBoundary::After, TextureRange{}}};
            const auto captures = PlanCaptures(ExpectPlan(owner.Compile()), requests);
            Check(std::get<CaptureDiagnostic>(captures).code == CaptureErrorCode::InvalidAccess,
                  "a rejected declaration cannot capture the other graph's attachment");
        }
        for (const auto range : {rhi::BufferRange{0, 0}, rhi::BufferRange{kMaxBytes, 0},
                                 rhi::BufferRange{kMaxBytes - 1, 4}})
        {
            Graph graph;
            const auto buffer = graph.CreateBuffer(
                "Buffer", {.sizeBytes = kMaxBytes, .usage = rhi::BufferUsage::CopyDestination});
            const auto pass = graph.AddPass("Write", PassKind::Copy);
            static_cast<void>(graph.Write(pass, buffer, kCopyDestination, range, kFull));
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::InvalidRange, 0, VersionId{0, 0}, range, {}});
        }
        {
            Graph graph;
            const auto texture = graph.CreateTexture("Color", Color());
            const auto pass = graph.AddPass("Clear", PassKind::Graphics);
            const TextureRange depth{TextureAspect::Depth};
            static_cast<void>(graph.UseAttachment(pass, texture, depth, {}));
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::InvalidRange, 0, VersionId{0, 0}, depth, {}});
        }
        {
            Graph graph;
            const auto buffer = Import(graph, 9, Defined(kFirstPart));
            const auto changed = Import(graph, 9, Defined(kFirstPart, 1));
            Check(buffer == changed, "conflicting import still names the same resource");
            ExpectError(
                graph.Compile(),
                {Layer::Semantic, Code::ConflictingImport, {}, VersionId{0, 0}, kWholeBuffer, {}});
        }
        {
            Graph graph;
            auto initial = Defined(kFirstPart);
            initial.borrowedRange = kFirstPart;
            const auto buffer = Import(graph, 8, initial);
            const auto pass = graph.AddPass("Read", PassKind::Compute);
            static_cast<void>(graph.Read(pass, buffer, kComputeRead, kRest));
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::RangeOutsideBorrow, 0, VersionId{0, 0}, kRest, {}});
        }
        {
            Graph graph;
            auto initial = Defined(kRest);
            initial.borrowedRange = kRest;
            const auto buffer = Import(graph, 8, initial);
            const auto pass = graph.AddPass("Read", PassKind::Compute);
            static_cast<void>(graph.Read(pass, buffer, kComputeRead, {32, 16}));
            ExpectPlan(graph.Compile());
            static_cast<void>(graph.Read(pass, buffer, kComputeRead, kFirstPart));
            ExpectError(
                graph.Compile(),
                {Layer::Semantic, Code::RangeOutsideBorrow, 0, VersionId{0, 0}, kFirstPart, {}});
        }
    }

    void TestAttachments()
    {
        constexpr ExecutionCapabilities attachments{.attachmentLoadStore = true};
        {
            Graph graph;
            const auto target = graph.CreateTexture("Color", Color());
            const auto pass = graph.AddPass("Blend", PassKind::Graphics);
            static_cast<void>(
                graph.UseAttachment(pass, target, kMip0, {.load = rhi::AttachmentLoadOp::Load}));
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::UndefinedRead, 0, VersionId{0, 0}, kMip0, {}});
        }
        for (bool discard : {false, true})
        {
            Graph graph;
            const auto target = graph.CreateTexture("Color", Color());
            const auto depth =
                graph.CreateTexture("Depth", {.width = 16,
                                              .height = 16,
                                              .format = rhi::TextureFormat::D32Float,
                                              .usage = rhi::TextureUsage::DepthAttachment});
            const auto clear = graph.AddPass("Clear", PassKind::Graphics);
            const auto color1 = graph.UseAttachment(clear, target, kMip0, {}).version;
            constexpr TextureRange depthRange{TextureAspect::Depth};
            const auto depth1 = graph.UseAttachment(clear, depth, depthRange, {}).version;
            const auto blend = graph.AddPass("Blend", PassKind::Graphics);
            const auto store =
                discard ? rhi::AttachmentStoreOp::Discard : rhi::AttachmentStoreOp::Store;
            const auto color2 =
                graph
                    .UseAttachment(blend, color1, kMip0,
                                   {.load = rhi::AttachmentLoadOp::Load, .store = store})
                    .version;
            static_cast<void>(graph.UseAttachment(blend, depth1, depthRange,
                                                  {.load = rhi::AttachmentLoadOp::Load}));
            const auto read = graph.AddPass("Sample", PassKind::Graphics);
            static_cast<void>(graph.Read(read, color2, kSample, kMip0));
            const auto output = graph.CreateTexture("Sample output", Color());
            static_cast<void>(graph.UseAttachment(read, output, kMip0, {}));
            if (discard)
            {
                ExpectError(graph.Compile(attachments),
                            {Layer::Semantic, Code::UndefinedRead, 2, VersionId{0, 2}, kMip0, 1});
            }
            else
            {
                ExpectError(graph.Compile(), {Layer::Capability,
                                              Code::UnsupportedAttachmentOps,
                                              1,
                                              VersionId{0, 1},
                                              kMip0,
                                              {}});
                const auto plan = ExpectPlan(graph.Compile(attachments));
                Check(plan.GetPasses()[1].accesses[1].sources[0].range == ResourceRange{depthRange},
                      "depth clear defines its own aspect");
                const auto snapshot = std::get<GraphSnapshot>(SnapshotGraph(plan));
                const auto& sync = snapshot.synchronization;
                const auto barrier = std::ranges::find_if(
                    sync.barriers, [](const PlannedBarrier& barrier)
                    { return barrier.resource == 0 && barrier.beforePass == 1; });
                Check(barrier != sync.barriers.end() && barrier->texture &&
                          barrier->texture->before == rhi::ImageLayout::ColorAttachment &&
                          barrier->texture->after == rhi::ImageLayout::ColorAttachment &&
                          barrier->source.access == rhi::Access::ColorAttachmentWrite &&
                          barrier->destination.access == rhi::Access::ColorAttachmentReadWrite,
                      "loading color must use a same-layout write-to-read/write barrier");
                const auto hasReason = [&](HazardKind kind)
                {
                    return std::ranges::any_of(barrier->hazards, [&](size_t index)
                                               { return sync.hazards[index].kind == kind; });
                };
                Check(hasReason(HazardKind::ReadAfterWrite) &&
                          hasReason(HazardKind::WriteAfterWrite),
                      "the color barrier must expose the two hazards in the snapshot");
            }
        }
    }

    void TestAttachmentConfiguration()
    {
        constexpr TextureRange depthRange{TextureAspect::Depth};
        const auto depthSpec = [](rhi::Extent2D extent)
        {
            return rhi::TextureDesc{.width = extent.width,
                                    .height = extent.height,
                                    .format = rhi::TextureFormat::D32Float,
                                    .usage = rhi::TextureUsage::DepthAttachment};
        };
        {
            Graph graph;
            const auto pass = graph.AddPass("Depth only", PassKind::Graphics);
            const auto depth = graph.CreateTexture("Depth", depthSpec({16, 16}));
            static_cast<void>(graph.UseAttachment(pass, depth, depthRange, {}));
            ExpectError(graph.Compile(),
                        {Layer::Capability, Code::UnsupportedAttachmentCount, 0, {}, {}, {}});
        }
        {
            Graph graph;
            const auto pass = graph.AddPass("Two color targets", PassKind::Graphics);
            const auto first = graph.CreateTexture("First color", Color());
            const auto second = graph.CreateTexture("Second color", Color());
            static_cast<void>(graph.UseAttachment(pass, first, kMip0, {}));
            static_cast<void>(graph.UseAttachment(pass, second, kMip0, {}));
            ExpectError(graph.Compile(), {Layer::Capability,
                                          Code::UnsupportedAttachmentCount,
                                          0,
                                          VersionId{1, 0},
                                          kMip0,
                                          {}});
        }
        {
            Graph graph;
            const auto pass = graph.AddPass("Two depth targets", PassKind::Graphics);
            const auto color = graph.CreateTexture("Color", Color());
            const auto first = graph.CreateTexture("First depth", depthSpec({16, 16}));
            const auto second = graph.CreateTexture("Second depth", depthSpec({16, 16}));
            static_cast<void>(graph.UseAttachment(pass, color, kMip0, {}));
            static_cast<void>(graph.UseAttachment(pass, first, depthRange, {}));
            static_cast<void>(graph.UseAttachment(pass, second, depthRange, {}));
            ExpectError(graph.Compile(), {Layer::Capability,
                                          Code::UnsupportedAttachmentCount,
                                          0,
                                          VersionId{2, 0},
                                          depthRange,
                                          {}});
        }
        for (const auto extent : {rhi::Extent2D{16, 16}, {7, 8}, {8, 7}, {8, 8}})
        {
            Graph graph;
            const auto pass = graph.AddPass("Selected mips", PassKind::Graphics);
            const auto color = graph.CreateTexture("Color", Color(2));
            const auto depth = graph.CreateTexture("Depth", depthSpec(extent));
            static_cast<void>(graph.UseAttachment(pass, depth, depthRange, {}));
            static_cast<void>(graph.UseAttachment(pass, color, kMip1, {}));
            auto compiled = graph.Compile({.textureSubresources = true});
            if (extent == rhi::Extent2D{8, 8})
            {
                const auto plan = ExpectPlan(std::move(compiled));
                Check(plan.GetPasses()[0].accesses.size() == 2,
                      "matching selected mips compile across different base extents");
            }
            else
            {
                ExpectError(compiled, {Layer::Capability,
                                       Code::AttachmentExtentMismatch,
                                       0,
                                       VersionId{1, 0},
                                       depthRange,
                                       {}});
            }
        }
    }

    void TestImportedTextureLayout()
    {
        using Layout = rhi::ImageLayout;
        for (const auto layout : {std::optional<Layout>{}, std::optional{Layout::Undefined},
                                  std::optional{Layout::CopySource}})
        {
            Graph graph;
            const auto texture = detail::GraphTestAccess::ImportTexture(
                graph, 1, "Imported texture", Color(),
                {.ranges = {{.range = kMip0,
                             .contentRevision = 7,
                             .layout = layout,
                             .lastAccess = {Stage::Copy, rhi::Access::CopyRead}}}});
            const auto pass = graph.AddPass("Read", PassKind::Copy);
            static_cast<void>(graph.Read(pass, texture, kCopySource, kMip0));
            auto compiled = graph.Compile();
            if (layout == Layout::CopySource)
            {
                const auto plan = ExpectPlan(std::move(compiled));
                Check(plan.GetPasses()[0].accesses[0].sources[0].importedRevision == 7,
                      "a defined layout preserves the imported content revision");
            }
            else
            {
                ExpectError(compiled,
                            {Layer::Semantic, Code::InvalidImport, {}, VersionId{0, 0}, kMip0, {}});
            }
        }
        Graph fresh;
        static_cast<void>(detail::GraphTestAccess::ImportTexture(fresh, 1, "Fresh texture", Color(),
                                                                 {.ranges = {{.range = kMip0}}}));
        static_cast<void>(ExpectPlan(fresh.Compile()));
    }

    void TestPublishedSet()
    {
        enum class Binding
        {
            Match,
            DifferentTable,
            DifferentSet,
            MissingView,
            UndeclaredTable
        };
        for (const auto kind : {Binding::Match, Binding::DifferentTable, Binding::DifferentSet,
                                Binding::MissingView, Binding::UndeclaredTable})
        {
            Graph graph;
            const auto table = Import(graph, 1, Defined(kWholeBuffer, 10));
            const auto other = Import(graph, 2, Defined(kWholeBuffer, 20));
            const auto member = Import(graph, 3, Defined(kFirstPart, 30));
            const auto pass = graph.AddPass("Consume", PassKind::Compute);
            const bool wrongTable = kind == Binding::DifferentTable;
            const auto bindingTable = wrongTable ? other : table;
            if (kind != Binding::UndeclaredTable)
            {
                static_cast<void>(graph.Read(pass, bindingTable, kComputeRead, kWholeBuffer));
            }
            const PublishedView view{2, 1};
            const std::array members{PublishedMember{member, kFirstPart, view}};
            const std::array views{kind == Binding::MissingView ? PublishedView{2, 5} : view};
            const uint64_t bindingRevision = kind == Binding::DifferentSet ? 2 : 1;
            graph.ReadPublished(pass, {table, 1, members}, {bindingTable, bindingRevision, views},
                                Stage::ComputeShader);
            if (kind == Binding::Match)
            {
                const auto plan = ExpectPlan(graph.Compile());
                const auto& access = plan.GetPasses()[0].accesses[1];
                Check(access.published && access.published->view == view &&
                          access.sources[0].importedRevision == 30,
                      "published snapshot expands to a concrete member read");
            }
            else
            {
                const auto code = kind == Binding::MissingView ? Code::PublishedViewMissing
                                                               : Code::PublishedSetMismatch;
                ExpectError(graph.Compile(), {Layer::Semantic,
                                              code,
                                              0,
                                              VersionId{wrongTable ? size_t{1} : size_t{0}, 0},
                                              {},
                                              {}});
            }
        }
    }

    void TestForeignPublishedTable()
    {
        for (bool foreignBinding : {false, true})
        {
            Graph graph;
            Graph other;
            const auto local = graph.CreateBuffer("Local table", Buffer());
            static_cast<void>(other.CreateBuffer("Other buffer", Buffer()));
            const auto foreign = other.CreateBuffer("Foreign table", Buffer());
            const auto pass = graph.AddPass("Consume", PassKind::Compute);
            graph.ReadPublished(pass, {foreignBinding ? local : foreign, 1, {}},
                                {foreignBinding ? foreign : local, 1, {}}, Stage::ComputeShader);
            ExpectError(graph.Compile(),
                        {Layer::Semantic, Code::ForeignVersion, 0, VersionId{1, 0}, {}, {}});
        }
    }

    void TestMultiRangeAndAcquired()
    {
        Graph graph;
        const auto buffer =
            detail::GraphTestAccess::ImportBuffer(graph, 1, "Readback",
                                                  {.sizeBytes = 48,
                                                   .memoryUsage = rhi::MemoryUsage::Readback,
                                                   .usage = rhi::BufferUsage::CopyDestination},
                                                  {});
        const auto pass = graph.AddPass("Copy", PassKind::Copy);
        const std::array rows{rhi::BufferRange{24, 8}, rhi::BufferRange{8, 8}};
        const auto output = graph.Write(pass, buffer, kCopyDestination, rows, kFull).version;
        graph.Export(output, {Usage::HostRead}, rows);
        const auto plan = ExpectPlan(graph.Compile());
        const auto& exported = plan.GetExports()[0];
        Check(exported.sources[0].range == ResourceRange{rhi::BufferRange{8, 8}} &&
                  exported.sources[1].range == ResourceRange{rhi::BufferRange{24, 8}},
              "row ranges stay exact and deterministically sorted");
        graph.Export(output, {Usage::HostRead}, rhi::BufferRange{8, 24});
        ExpectError(graph.Compile(), {Layer::Semantic,
                                      Code::UndefinedRead,
                                      {},
                                      VersionId{0, 1},
                                      rhi::BufferRange{16, 8},
                                      {}});

        Graph window;
        const auto image = window.ImportAcquiredTexture("Window", Color(), {});
        const auto clear = window.AddPass("Clear", PassKind::Graphics);
        const auto color = window.UseAttachment(clear, image, kMip0, {}).version;
        window.Export(color, {Usage::Present}, kMip0);
        const auto windowPlan = ExpectPlan(window.Compile());
        Check(windowPlan.GetResources()[0].origin == ResourceOrigin::Acquired,
              "swapchain is a distinct logical slot");
    }

    void TestPartitionBoundaries()
    {
        Graph graph;
        const auto buffer = Import(graph, 1, Defined(kWholeBuffer, 12));
        const auto first = graph.AddPass("First", PassKind::Compute);
        const std::array firstRanges{rhi::BufferRange{2, 5}, rhi::BufferRange{10, 4}};
        const auto v1 = graph.Write(first, buffer, kUav, firstRanges, kFull).version;
        const auto second = graph.AddPass("Second", PassKind::Compute);
        const auto v2 = graph.Write(second, v1, kUav, rhi::BufferRange{4, 8}, kFull).version;
        const auto last = graph.AddPass("Read", PassKind::Compute);
        static_cast<void>(graph.Read(last, v2, kComputeRead, kWholeBuffer));
        const auto plan = ExpectPlan(graph.Compile());
        const auto& sources = plan.GetPasses().back().accesses[0].sources;
        const std::array ranges{rhi::BufferRange{0, 2}, rhi::BufferRange{2, 2},
                                rhi::BufferRange{4, 8}, rhi::BufferRange{12, 2},
                                rhi::BufferRange{14, 34}};
        const std::array<size_t, 5> versions{0, 1, 2, 1, 0};
        Check(sources.size() == ranges.size(), "crossing a partition preserves both tails");
        for (size_t index = 0; index < ranges.size(); ++index)
        {
            Check(sources[index].range == ResourceRange{ranges[index]} &&
                      sources[index].version == versions[index],
                  "buffer partitions remain sorted and preserve per-byte versions");
        }

        Graph layered;
        const auto texture = layered.CreateTexture("Layered", Color(2, 2));
        const auto clear = layered.AddPass("Clear", PassKind::Graphics);
        const TextureRange layer1Mip1{.firstMip = 1, .firstLayer = 1};
        const auto selected = layered.UseAttachment(clear, texture, layer1Mip1, {}).version;
        const auto copy = layered.AddPass("Copy", PassKind::Copy);
        static_cast<void>(layered.Read(copy, selected, kCopySource, layer1Mip1));
        const ExecutionCapabilities subresources{.textureSubresources = true};
        static_cast<void>(ExpectPlan(layered.Compile(subresources)));
        static_cast<void>(layered.Read(copy, selected, kCopySource, kMip1));
        ExpectError(layered.Compile(subresources),
                    {Layer::Semantic, Code::UndefinedRead, 1, VersionId{0, 1}, kMip1, {}});
    }

    void TestCapturePlanning()
    {
        Graph graph;
        const auto target = graph.CreateTexture("Color", Color());
        const auto draw = graph.AddPass("Draw", PassKind::Graphics);
        const auto color = graph.UseAttachment(draw, target, kMip0, {});
        const auto sample = graph.AddPass("Draw", PassKind::Graphics);
        const auto read = graph.Read(sample, color.version, kSample, kMip0);
        const auto sampleTarget = graph.CreateTexture("Sample output", Color());
        static_cast<void>(graph.UseAttachment(sample, sampleTarget, kMip0, {}));
        graph.Export(color.version, kCopySource, kMip0);
        const auto plan = ExpectPlan(graph.Compile());
        const auto snapshot = std::get<GraphSnapshot>(SnapshotGraph(plan));
        Check(snapshot.schemaVersion == 3 && snapshot.lifetimes[0]->first == 0 &&
                  snapshot.lifetimes[0]->last == 1 && snapshot.finalContents[0][0].version == 1 &&
                  snapshot.synchronization.finalAccess[0][0].layout == rhi::ImageLayout::CopySource,
              "structured snapshot carries planned lifetimes, terminal content and layout");

        const std::array requests{CaptureRequest{read, PassBoundary::Before, kMip0},
                                  CaptureRequest{color.token, PassBoundary::After, kMip0},
                                  CaptureRequest{read, PassBoundary::Before, kMip0}};
        const auto resolved = std::get<std::vector<PlannedCapture>>(PlanCaptures(plan, requests));
        Check(
            resolved.size() == 2 && resolved[0].pass == 0 && resolved[1].pass == 1 &&
                resolved[1].contents.front().producer == 0 &&
                resolved[1].requests == std::vector<size_t>{0, 2},
            "typed access tokens disambiguate equal pass names and deduplicate only equal copies");

        Graph unsupported;
        const auto clear = unsupported.AddPass("Unsupported", PassKind::Graphics);
        const auto depth = unsupported.CreateTexture(
            "Depth", {16, 16, rhi::TextureFormat::D32Float, rhi::TextureUsage::DepthAttachment});
        const TextureRange depthRange{TextureAspect::Depth};
        const auto written = unsupported.UseAttachment(clear, depth, depthRange, {});
        const auto acquired = unsupported.ImportAcquiredTexture("Window", Color(), {});
        const auto window = unsupported.UseAttachment(clear, acquired, kMip0, {});
        const auto unsupportedPlan = ExpectPlan(unsupported.Compile());
        for (const auto request : {CaptureRequest{written.token, PassBoundary::After, depthRange},
                                   CaptureRequest{window.token, PassBoundary::After, kMip0}})
        {
            const auto error =
                std::get<CaptureDiagnostic>(PlanCaptures(unsupportedPlan, std::span{&request, 1}));
            Check(error.code == CaptureErrorCode::UnsupportedTarget && error.pass == 0 &&
                      error.range == request.range,
                  "unsupported capture targets carry a structured diagnostic");
        }

        for (const auto second : {kRest, rhi::BufferRange{17, 31}})
        {
            Graph external;
            auto spec = Buffer();
            spec.usage = rhi::BufferUsage::ShaderReadWrite;
            const auto imported =
                detail::GraphTestAccess::ImportBuffer(external, 1, "Imported", spec, {});
            const auto compute = external.AddPass("Write", PassKind::Compute);
            const std::array ranges{second, kFirstPart};
            const auto output = external.Write(compute, imported, kUav, ranges, kFull);
            const auto externalPlan = ExpectPlan(external.Compile());
            const auto request = CaptureRequest{output.token, PassBoundary::After, kWholeBuffer};
            const auto error =
                std::get<CaptureDiagnostic>(PlanCaptures(externalPlan, std::span{&request, 1}));
            if (second == kRest)
            {
                Check(
                    error.code == CaptureErrorCode::MissingCopySource,
                    "adjacent ranges cover the capture but cannot add usage to an imported buffer");
            }
            else
            {
                Check(error.code == CaptureErrorCode::InvalidRange,
                      "a capture cannot span an undeclared gap");
            }
            Check(std::get<CaptureDiagnostic>(PlanCaptures(externalPlan, requests)).code ==
                      CaptureErrorCode::InvalidAccess,
                  "a foreign graph's token cannot resolve a capture");
        }
    }

    void TestSynchronizationDump()
    {
        const rhi::AccessScope source{Stage::None, static_cast<rhi::Access>(-1)};
        const rhi::AccessScope destination{Stage::ColorAttachmentOutput,
                                           rhi::Access::ColorAttachmentReadWrite};
        const TextureBarrierLayouts layouts{static_cast<rhi::ImageLayout>(-1),
                                            rhi::ImageLayout::ColorAttachment};
        const SynchronizationPlan plan{
            .hazards = {{static_cast<HazardKind>(-1),
                         0,
                         {static_cast<Boundary>(-1), 3},
                         {Boundary::Pass, 1, 2},
                         kMip0}},
            .barriers = {{0, 1, kMip0, source, destination, layouts, {0}}}};
        const auto dump = DumpSynchronization(plan);
        Check(dump.starts_with("h0 unknown r0") &&
                  dump.find("unknown 3 -> pass 1.2") != std::string::npos &&
                  dump.find("unknown -> ColorAttachment unknown@None -> "
                            "ColorAttachmentReadWrite@ColorAttachmentOutput h0") !=
                      std::string::npos,
              "synchronization dump uses stable names for known and unknown enum values");
    }

    void TestSynchronizationInputs()
    {
        using Layout = rhi::ImageLayout;
        using Scope = rhi::AccessScope;
        constexpr Scope kCopyWrite{Stage::Copy, rhi::Access::CopyWrite};
        constexpr Scope kNoAccess{Stage::None, rhi::Access::None};
        Graph graph;
        static_cast<void>(graph.CreateTexture("Texture", Color(2, 2)));
        static_cast<void>(graph.CreateBuffer("Buffer", Buffer()));
        const auto plan = ExpectPlan(graph.Compile({.textureSubresources = true}));
        const std::array<std::vector<FinalAccess>, 3> oversized{};
        ExpectError(
            PlanSynchronization(plan, oversized),
            {Layer::Capability, Code::UnsupportedSynchronization, {}, VersionId{2, 0}, {}, {}});

        const auto rejectPrior = [&](ResourceIndex index, FinalAccess prior)
        {
            std::array<std::vector<FinalAccess>, 2> pooled;
            pooled[index].push_back(prior);
            ExpectError(PlanSynchronization(plan, pooled), {Layer::Capability,
                                                            Code::UnsupportedSynchronization,
                                                            {},
                                                            VersionId{index, 0},
                                                            prior.range,
                                                            {}});
        };
        rejectPrior(0, {TextureRange{.firstMip = 2}, Layout::Undefined, {}, {}});
        rejectPrior(0, {TextureRange{.firstLayer = 2}, Layout::Undefined, {}, {}});
        rejectPrior(0, {kFirstPart, Layout::Undefined, {}, {}});
        rejectPrior(1, {rhi::BufferRange{kWholeBuffer.sizeBytes - 1, 2}, {}, {}, {}});
        rejectPrior(0, {kMip0, {}, {}, {}});
        rejectPrior(1, {kWholeBuffer, Layout::CopyDestination, {}, {}});
        rejectPrior(1, {kWholeBuffer, {}, kNoAccess, {.writer = kCopyWrite}});
        rejectPrior(1, {kWholeBuffer, {}, kCopyWrite, {}});

        const auto importedPlan = [](GpuAccessHistory history)
        {
            Graph imported;
            auto initial = Defined(kWholeBuffer);
            initial.ranges.front().gpu = std::move(history);
            const auto buffer = detail::GraphTestAccess::ImportBuffer(
                imported, 1, "Dynamic",
                {kWholeBuffer.sizeBytes, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ShaderRead},
                std::move(initial));
            const auto read = imported.AddPass("Read CPU-published data", PassKind::Compute);
            static_cast<void>(imported.Read(read, buffer, kComputeRead, kWholeBuffer));
            return ExpectPlan(imported.Compile());
        };
        for (const auto& history :
             {GpuAccessHistory{.writer = kCopyWrite}, GpuAccessHistory{.transition = kCopyWrite},
              GpuAccessHistory{.visible = {kCopyWrite}}, GpuAccessHistory{.readers = {kCopyWrite}}})
        {
            ExpectError(PlanSynchronization(importedPlan(history)),
                        {Layer::Capability,
                         Code::UnsupportedSynchronization,
                         {},
                         VersionId{0, 0},
                         kWholeBuffer,
                         {}});
        }
        Check(std::holds_alternative<SynchronizationPlan>(PlanSynchronization(importedPlan({}))),
              "CPU-published contents may carry an empty GPU history");
    }

    void TestImportedWriterHistory()
    {
        constexpr rhi::AccessScope kWriter{Stage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope kReader{Stage::ComputeShader, rhi::Access::ShaderRead};
        const auto planRead = [&](std::optional<GpuAccessHistory> history)
        {
            Graph graph;
            const auto buffer =
                Import(graph, 1, {.ranges = {{kWholeBuffer, 1, {}, kWriter, std::move(history)}}});
            const auto pass = graph.AddPass("Consume copied data", PassKind::Compute);
            static_cast<void>(graph.Read(pass, buffer, kComputeRead, kWholeBuffer));
            return PlanSynchronization(ExpectPlan(graph.Compile()));
        };
        for (const auto& history : {GpuAccessHistory{}, GpuAccessHistory{.visible = {kReader}},
                                    GpuAccessHistory{.transition = kWriter}})
        {
            ExpectError(planRead(history), {Layer::Capability,
                                            Code::UnsupportedSynchronization,
                                            {},
                                            VersionId{0, 0},
                                            kWholeBuffer,
                                            {}});
        }
        for (const auto& history : {std::optional<GpuAccessHistory>{},
                                    std::optional{GpuAccessHistory{.writer = kWriter}}})
        {
            const auto sync = std::get<SynchronizationPlan>(planRead(history));
            Check(sync.barriers.size() == 1 && sync.barriers.front().source == kWriter &&
                      sync.barriers.front().destination == kReader,
                  "inferred and explicit imported writers must both synchronize the first read");
        }
    }

    void TestObservationSynchronization()
    {
        Graph graph;
        const auto texture = graph.CreateTexture("Observed", Color());
        const auto clear = graph.AddPass("Clear", PassKind::Graphics);
        const auto color = graph.UseAttachment(clear, texture, kMip0, {}).version;
        const auto copy = graph.AddPass("Copy", PassKind::Copy);
        static_cast<void>(graph.Read(copy, color, kCopySource, kMip0));
        const auto preview = graph.CreateTexture("Preview", Color());
        const auto vertex = graph.AddPass("Vertex", PassKind::Graphics);
        static_cast<void>(graph.Read(vertex, color, {Usage::Sampled, Stage::VertexShader}, kMip0));
        const auto firstPreview = graph.UseAttachment(vertex, preview, kMip0, {}).version;
        const auto fragment = graph.AddPass("Fragment", PassKind::Graphics);
        static_cast<void>(graph.Read(fragment, color, kSample, kMip0));
        static_cast<void>(graph.UseAttachment(fragment, firstPreview, kMip0, {}));
        const auto overwrite = graph.AddPass("Overwrite", PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(overwrite, color, kMip0, {}));

        constexpr PassIndex copyIndex = 1;
        constexpr PassIndex vertexIndex = 2;
        constexpr PassIndex fragmentIndex = 3;
        constexpr PassIndex overwriteIndex = 4;
        const VersionId version{color.GetResourceIndex(), 1};
        const std::array observations{
            CopyObservation{fragmentIndex, PassBoundary::Before, version, kMip0},
            CopyObservation{vertexIndex, PassBoundary::Before, version, kMip0}};
        const auto plan = ExpectPlan(graph.Compile());
        const auto sync =
            std::get<SynchronizationPlan>(PlanSynchronization(plan, {}, observations));
        const auto barrierAt = [&](PassIndex pass) -> const PlannedBarrier&
        {
            const auto barrier = std::ranges::find_if(
                sync.barriers, [&](const PlannedBarrier& entry)
                { return entry.resource == version.resource && entry.beforePass == pass; });
            Check(barrier != sync.barriers.end(), "expected a texture barrier before the pass");
            return *barrier;
        };
        const auto links = [&](const PlannedBarrier& barrier, HazardKind kind,
                               AccessLocation earlier, AccessLocation later)
        {
            return std::ranges::any_of(barrier.hazards,
                                       [&](size_t index)
                                       {
                                           const auto& hazard = sync.hazards.at(index);
                                           return hazard.kind == kind &&
                                                  hazard.earlier == earlier &&
                                                  hazard.later == later;
                                       });
        };
        constexpr AccessLocation copyObservation{Boundary::Observation, 1};
        constexpr AccessLocation sampleObservation{Boundary::Observation, 0};
        constexpr AccessLocation restore{Boundary::ObservationRestore, 0};
        Check(sync.observations[1].beforeCopy.empty() && sync.observations[1].afterCopy.empty() &&
                  links(barrierAt(copyIndex), HazardKind::ReadAfterWrite, {Boundary::Pass, 0},
                        copyObservation) &&
                  links(barrierAt(vertexIndex), HazardKind::WriteAfterRead, copyObservation,
                        {Boundary::Pass, vertexIndex}),
              "a copy-source observation must be tracked through the next layout transition");

        const auto& before = sync.observations[0].beforeCopy.at(0);
        const auto& after = sync.observations[0].afterCopy.at(0);
        constexpr auto shaderStages = Stage::VertexShader | Stage::FragmentShader;
        Check(
            barrierAt(vertexIndex).destination.stage == shaderStages &&
                before.source.stage == shaderStages && after.destination.stage == shaderStages &&
                links(before, HazardKind::ReadAfterWrite, {Boundary::Pass, 0}, sampleObservation) &&
                links(after, HazardKind::LayoutTransition, sampleObservation, restore) &&
                links(barrierAt(overwriteIndex), HazardKind::Visibility, restore,
                      {Boundary::Pass, overwriteIndex}),
            "the observation must cover the earlier destination and record the restore chain");

        constexpr PassIndex clearIndex = 0;
        const CopyObservation beforeClear{clearIndex, PassBoundary::Before, version, kMip0};
        const std::array invalid{observations.front(), beforeClear, beforeClear};
        const auto error = std::get<GraphDiagnostic>(PlanSynchronization(plan, {}, invalid));
        Check(error.code == Code::UnsupportedSynchronization && error.pass == clearIndex &&
                  error.observationIndex == 1,
              "an observation failure must retain its original index and same-boundary order");
    }

    void TestSynchronization()
    {
        Graph graph;
        const auto buffer = graph.CreateBuffer("Buffer", Buffer());
        const auto first = graph.AddPass("First", PassKind::Copy);
        const auto v1 = graph.Write(first, buffer, kCopyDestination, kFirstPart, kFull).version;
        const auto second = graph.AddPass("Second", PassKind::Copy);
        static_cast<void>(graph.Write(second, v1, kCopyDestination, kRest, kFull));
        const auto plan = ExpectPlan(graph.Compile());
        Check(plan.GetPasses()[1].accesses.front().sources.empty(),
              "disjoint writes have no content dependency");
        auto sync = std::get<SynchronizationPlan>(PlanSynchronization(plan));
        Check(sync.hazards.size() == 1 && sync.hazards[0].kind == HazardKind::WriteAfterWrite &&
                  sync.hazards[0].physicalRange == ResourceRange{kWholeBuffer} &&
                  sync.barriers.size() == 1 && sync.barriers[0].beforePass == 1,
              "whole-buffer ordering is separate from the logical ranges");

        const auto reused =
            std::get<SynchronizationPlan>(PlanSynchronization(plan, sync.finalAccess));
        constexpr rhi::AccessScope kCopyWrite{Stage::Copy, rhi::Access::CopyWrite};
        Check(reused.barriers.size() == 2 && reused.barriers.front().beforePass == 0 &&
                  reused.barriers.front().source == kCopyWrite && !reused.barriers.front().texture,
              "pooled buffer state must restore the previous writer without an image layout");

        Graph stages;
        const auto texture = stages.CreateTexture("Color", Color());
        const auto clear = stages.AddPass("Clear", PassKind::Graphics);
        const auto color = stages.UseAttachment(clear, texture, kMip0, {}).version;
        const auto output = stages.CreateTexture("Sample output", Color());
        const auto vertex = stages.AddPass("Vertex", PassKind::Graphics);
        static_cast<void>(stages.Read(vertex, color, {Usage::Sampled, Stage::VertexShader}, kMip0));
        const auto vertexOutput = stages.UseAttachment(vertex, output, kMip0, {}).version;
        const auto fragment = stages.AddPass("Fragment", PassKind::Graphics);
        static_cast<void>(stages.Read(fragment, color, kSample, kMip0));
        static_cast<void>(stages.UseAttachment(fragment, vertexOutput, kMip0, {}));
        const auto compute = stages.AddPass("Compute", PassKind::Compute);
        static_cast<void>(
            stages.Read(compute, color, {Usage::Sampled, Stage::ComputeShader}, kMip0));
        const auto overwrite = stages.AddPass("Overwrite", PassKind::Graphics);
        static_cast<void>(stages.UseAttachment(overwrite, color, kMip0, {}));
        sync = std::get<SynchronizationPlan>(PlanSynchronization(ExpectPlan(stages.Compile())));
        constexpr auto readers = Stage::VertexShader | Stage::FragmentShader | Stage::ComputeShader;
        const auto textureBarrier = [&](PassIndex pass)
        {
            return std::ranges::find_if(
                sync.barriers, [&](const PlannedBarrier& barrier)
                { return barrier.resource == 0 && barrier.beforePass == pass; });
        };
        const auto transition = textureBarrier(1);
        const auto rewrite = textureBarrier(4);
        Check(std::ranges::count(sync.barriers, ResourceIndex{0}, &PlannedBarrier::resource) == 3 &&
                  transition != sync.barriers.end() && transition->destination.stage == readers &&
                  rewrite != sync.barriers.end() && rewrite->source.stage == readers,
              "one texture transition covers every compatible reader on each side");

        constexpr ExecutionCapabilities subresources{.textureSubresources = true};
        constexpr TextureRange lastSubresource{.firstMip = 1, .firstLayer = 1};
        Graph firstUse;
        const auto twoMips = firstUse.CreateTexture("Reusable", Color(2, 2));
        const auto write = firstUse.AddPass("Initialize one subresource", PassKind::Graphics);
        const auto written = firstUse.UseAttachment(write, twoMips, lastSubresource, {});
        firstUse.Export(written.version, kCopySource, lastSubresource);
        const auto firstSync = std::get<SynchronizationPlan>(
            PlanSynchronization(ExpectPlan(firstUse.Compile(subresources))));

        Graph reuse;
        const auto pooled = reuse.CreateTexture("Reusable", Color(2, 2));
        const auto mip0 = reuse.AddPass("Write a fresh subresource", PassKind::Graphics);
        const auto partial = reuse.UseAttachment(mip0, pooled, kMip0, {});
        const auto mip1 = reuse.AddPass("Replace the used subresource", PassKind::Graphics);
        static_cast<void>(reuse.UseAttachment(mip1, partial.version, lastSubresource, {}));
        sync = std::get<SynchronizationPlan>(
            PlanSynchronization(ExpectPlan(reuse.Compile(subresources)), firstSync.finalAccess));
        Check(sync.barriers.size() == 2 && sync.barriers[0].physicalRange == ResourceRange{kMip0} &&
                  sync.barriers[0].texture->before == rhi::ImageLayout::Undefined &&
                  sync.barriers[1].physicalRange == ResourceRange{lastSubresource} &&
                  sync.barriers[1].texture->before == rhi::ImageLayout::CopySource &&
                  sync.barriers[1].source.access == rhi::Access::CopyRead,
              "pooled subresources inherit their own layouts and access scopes");
    }
    void TestMeshDependencies()
    {
        using Access = rhi::Access;
        constexpr rhi::BufferRange record{20, sizeof(rhi::MeshIndirectRecord)};
        constexpr AccessUse mesh{Usage::ShaderResource, Stage::MeshShader};
        constexpr AccessUse argument{Usage::IndirectArgument};
        struct Case
        {
            bool list = true, args = true;
            bool oldList = false, oldArgs = false;
            rhi::BufferRange items{0, 16};
            rhi::BufferRange bytes{20, sizeof(rhi::MeshIndirectRecord)};
            bool indirect = true;
            PassKind kind = PassKind::Graphics;
            Stage stage = Stage::None;
        };
        const auto build = [](Case test)
        {
            Graph graph;
            const auto list = graph.CreateBuffer("List", Buffer());
            auto spec = Buffer();
            if (test.indirect)
            {
                spec.usage = spec.usage | rhi::BufferUsage::IndirectArgument;
            }
            const auto args = graph.CreateBuffer("Args", spec);
            const auto compute = graph.AddPass("Generate", PassKind::Compute);
            const auto work = graph.Write(compute, list, kUav, kFirstPart, kFull);
            const auto words = graph.Write(compute, args, kUav, kWholeBuffer, kFull);
            const auto consume = graph.AddPass("Consume", test.kind);
            if (test.list)
            {
                static_cast<void>(graph.Read(consume, test.oldList ? list : work.version,
                                             AccessUse{Usage::ShaderResource, Stage::MeshShader},
                                             test.items));
            }
            if (test.args)
            {
                static_cast<void>(graph.Read(consume, test.oldArgs ? args : words.version,
                                             {Usage::IndirectArgument, test.stage}, test.bytes));
            }
            if (test.kind == PassKind::Graphics)
            {
                static_cast<void>(
                    graph.UseAttachment(consume, graph.CreateTexture("Target", Color()), {}, {}));
            }
            return graph.Compile();
        };
        const auto reject = [&](Case test, Code expected, ResourceIndex resource)
        {
            const auto result = build(test);
            const auto* error = std::get_if<GraphDiagnostic>(&result);
            Check(error && error->code == expected && error->pass == 1 && error->requestedVersion &&
                      error->requestedVersion->resource == resource,
                  "wrong mesh dependency diagnostic");
        };
        reject({.oldList = true}, Code::StaleRead, 0);
        reject({.oldArgs = true}, Code::StaleRead, 1);
        reject({.items = {0, 20}}, Code::UndefinedRead, 0);
        reject({.bytes = {21, 12}}, Code::InvalidRange, 1);
        reject({.bytes = {20, 8}}, Code::InvalidRange, 1);
        reject({.bytes = {16, 16}}, Code::InvalidRange, 1);
        reject({.bytes = {40, 12}}, Code::InvalidRange, 1);
        reject({.indirect = false}, Code::MissingUsage, 1);
        reject({.list = false, .kind = PassKind::Compute}, Code::InvalidAccess, 1);
        reject({.stage = Stage::MeshShader}, Code::UnsupportedStages, 1);

        // An omitted edge or a different aligned record can be a valid graph for another
        // workload. Match both producer versions, byte ranges and hazards for this workload.
        const auto matches = [&](Case test)
        {
            const auto plan = ExpectPlan(build(test));
            const auto sync = std::get<SynchronizationPlan>(PlanSynchronization(plan));
            const auto& reads = plan.GetPasses()[1].accesses;
            const auto dependency = [&](size_t index, AccessUse usage, rhi::BufferRange bytes,
                                        rhi::AccessScope destination)
            {
                const auto& read = reads.at(index);
                if (read.input != VersionId{index, 1} || read.use != usage ||
                    read.sources.size() != 1 || read.sources.front().producer != 0 ||
                    read.sources.front().version != 1 ||
                    read.sources.front().range != ResourceRange{bytes})
                {
                    return false;
                }
                return std::ranges::any_of(
                    sync.barriers,
                    [&](const PlannedBarrier& barrier)
                    {
                        return barrier.resource == index && barrier.beforePass == 1 &&
                               barrier.physicalRange == ResourceRange{kWholeBuffer} &&
                               barrier.source == rhi::AccessScope{Stage::ComputeShader,
                                                                  Access::ShaderReadWrite} &&
                               barrier.destination == destination &&
                               std::ranges::any_of(
                                   barrier.hazards,
                                   [&](size_t id)
                                   {
                                       const auto& hazard = sync.hazards.at(id);
                                       return hazard.kind == HazardKind::ReadAfterWrite &&
                                              hazard.resource == index &&
                                              hazard.earlier ==
                                                  AccessLocation{Boundary::Pass, 0, index} &&
                                              hazard.later ==
                                                  AccessLocation{Boundary::Pass, 1, index};
                                   });
                    });
            };
            return reads.size() == 3 &&
                   dependency(0, mesh, kFirstPart, {Stage::MeshShader, Access::ShaderRead}) &&
                   dependency(1, argument, record,
                              {Stage::DrawIndirect, Access::IndirectArgumentRead}) &&
                   DumpGraph(plan).find("indirect-argument") != std::string::npos &&
                   DumpSynchronization(sync).find("ShaderRead@Mesh") != std::string::npos &&
                   DumpSynchronization(sync).find("IndirectArgumentRead@DrawIndirect") !=
                       std::string::npos;
        };
        Check(!matches({.list = false}) && !matches({.args = false}) &&
                  !matches({.items = {0, 12}}) && !matches({.bytes = {16, 12}}),
              "missing or shifted mesh read escaped both dependency checks");
        Check(matches({}), "both mesh reads must be visible before the draw");
    }

}

int main()
{
    try
    {
        TestMeshDependencies();
        TestDump();
        TestTextureVersions();
        TestBufferContents();
        TestDisjointWritesInOnePass();
        TestCapabilityBoundaries();
        TestExportUsages();
        TestIdentityAndRanges();
        TestAttachments();
        TestAttachmentConfiguration();
        TestImportedTextureLayout();
        TestPublishedSet();
        TestForeignPublishedTable();
        TestMultiRangeAndAcquired();
        TestPartitionBoundaries();
        TestSynchronizationDump();
        TestSynchronizationInputs();
        TestImportedWriterHistory();
        TestObservationSynchronization();
        TestSynchronization();
        TestCapturePlanning();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
