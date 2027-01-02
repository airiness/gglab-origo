#include "MeshEvidence.h"

#include "BufferDependency.h"

#include <SceneShaders/ClearMeshGroups.h>
#include <SceneShaders/ExpandMeshGroups.h>
#include <SceneShaders/FinalizeMeshDraw.h>
#include <SceneShaders/MeshVisibility.h>
#include <SceneShaders/ResolveVisibility.h>
#include <SceneTestShaders/MeshGroupMarkers.h>

#include <algorithm>
#include <map>

namespace origo::render::test::mesh
{
    namespace
    {
        using Stage = rhi::PipelineStage;
        using Kind = rhi::DescriptorKind;
        using Mode = rg::AccessMode;
        using Use = rg::Usage;
        constexpr auto kCompute = Stage::ComputeShader;
        constexpr auto kMesh = Stage::MeshShader;
        constexpr auto kPixel = Stage::FragmentShader;
        constexpr auto kSrv = Kind::StructuredBufferSrv;
        constexpr auto kUav = Kind::StructuredBufferUav;

        struct Program
        {
            std::string_view pass;
            uint64_t program;
            uint64_t variant;
            Stage stage;
        };
        using namespace shader::ids::SceneShaders;
        constexpr Program kClear{"Clear mesh groups", ClearMeshGroups::kProgramId,
                                 ClearMeshGroups::kDefaultVariantId, kCompute};
        constexpr Program kExpand{"Expand mesh groups", ExpandMeshGroups::kProgramId,
                                  ExpandMeshGroups::kDefaultVariantId, kCompute};
        constexpr Program kFinalize{"Finalize mesh draw", FinalizeMeshDraw::kProgramId,
                                    FinalizeMeshDraw::kDefaultVariantId, kCompute};
        constexpr Program kDraw{"Mesh visibility", MeshVisibility::kProgramId,
                                MeshVisibility::kDefaultVariantId, kMesh};
        constexpr Program kResolve{"Resolve visibility", ResolveVisibility::kProgramId,
                                   ResolveVisibility::kDefaultVariantId, kPixel};
        namespace marker = shader::ids::SceneTestShaders::MeshGroupMarkers;
        constexpr Program kMark{"Mark mesh groups", marker::kProgramId, marker::kDefaultVariantId,
                                kMesh};

        struct View
        {
            std::string_view field, resource;
            uint64_t size;
            Kind kind = kSrv;
            uint32_t stride = 16;
            Mode mode = Mode::Read;
        };

        struct Writer
        {
            rg::VersionId version;
            rg::AccessLocation where;
            std::optional<rg::AccessLocation> firstReader{};
        };

        struct Checks
        {
            const SceneGraphDiagnostics& d;
            uint32_t capacity, groups;
            std::map<std::string_view, Writer> writers;
            std::map<std::string_view, rg::VersionId> frozen;

            size_t Pass(std::string_view name) const
            {
                const auto& passes = d.graph.passes;
                const auto it = std::ranges::find(passes, name, &rg::PlannedPass::name);
                Require(it != passes.end() &&
                            std::ranges::count(passes, name, &rg::PlannedPass::name) == 1,
                        std::format("Missing or repeated pass {}", name));
                return static_cast<size_t>(it - passes.begin());
            }

            size_t Access(size_t pass, std::string_view name) const
            {
                const auto& list = d.graph.passes.at(pass).accesses;
                const auto matches = [&](const auto& a)
                { return d.graph.resources.at(a.input.resource).name == name; };
                const auto it = std::ranges::find_if(list, matches);
                Require(it != list.end() && std::ranges::count_if(list, matches) == 1,
                        std::format("Missing or repeated access {}", name));
                return static_cast<size_t>(it - list.begin());
            }

            void Produced(std::string_view pass, std::string_view name, size_t version)
            {
                const auto p = Pass(pass), i = Access(p, name);
                const auto& a = d.graph.passes[p].accesses[i];
                Require(a.output == rg::VersionId{a.input.resource, version} &&
                            a.use == rg::AccessUse{Use::StructuredUav, kCompute} &&
                            a.mode == (version == 1 ? Mode::Write : Mode::ReadWrite),
                        "Wrong compact producer");
                writers.emplace(name, Writer{*a.output, {rg::Boundary::Pass, p, i}});
            }

            void Read(std::string_view name, size_t p, size_t i, const rg::PlannedAccess& a)
            {
                if (!writers.contains(name))
                {
                    Require(a.mode == Mode::Read && !a.output && !a.sources.empty() &&
                                frozen.emplace(name, a.input).first->second == a.input,
                            "Frozen table or geometry changed within one view");
                    return;
                }
                auto& from = writers.at(name);
                const rg::AccessLocation to{rg::Boundary::Pass, p, i};
                Require(a.input == from.version && p > from.where.index && a.sources.size() == 1 &&
                            a.sources.front().producer == from.where.index &&
                            a.sources.front().version == from.version.version &&
                            a.sources.front().range == a.ranges.front(),
                        std::format("Wrong producer or version for {}", name));
                if (a.use.usage == Use::Sampled)
                {
                    const auto& hazards = d.graph.synchronization.hazards;
                    const rg::ResourceRange image = rg::TextureRange{};
                    const auto transition = [&](const rg::RecordedBarrier& recorded)
                    {
                        const auto& b = recorded.barrier;
                        const auto linked = [&](rg::HazardKind kind)
                        {
                            return std::ranges::any_of(b.hazards,
                                                       [&](size_t index)
                                                       {
                                                           if (index >= hazards.size())
                                                           {
                                                               return false;
                                                           }
                                                           const auto& h = hazards[index];
                                                           return h.kind == kind &&
                                                                  h.resource == a.input.resource &&
                                                                  h.earlier == from.where &&
                                                                  h.later == to &&
                                                                  h.physicalRange == image;
                                                       });
                        };
                        return !recorded.capture && b.resource == a.input.resource &&
                               b.beforePass == p && b.physicalRange == image && b.texture &&
                               b.texture->before == rhi::ImageLayout::ColorAttachment &&
                               b.texture->after == rhi::ImageLayout::ShaderReadOnly &&
                               b.source == rhi::AccessScope{Stage::ColorAttachmentOutput,
                                                            rhi::Access::ColorAttachmentWrite} &&
                               b.destination == rhi::AccessScope{kPixel, rhi::Access::ShaderRead} &&
                               linked(rg::HazardKind::ReadAfterWrite) &&
                               linked(rg::HazardKind::LayoutTransition);
                    };
                    Require(std::ranges::any_of(d.run.barriers, transition),
                            "Missing visibility sampling transition");
                    return;
                }
                if (a.mode == Mode::ReadWrite)
                {
                    const rhi::AccessScope scope{kCompute, rhi::Access::ShaderReadWrite};
                    for (const auto kind :
                         {rg::HazardKind::ReadAfterWrite, rg::HazardKind::WriteAfterWrite})
                    {
                        const BufferDependency edge{
                            a.input.resource, a.ranges.front(), from.where, to, kind, scope, scope};
                        Require(edge.Find(d.graph.synchronization, d.run) != nullptr,
                                std::format("Missing initialization dependency for {}", name));
                    }
                    return;
                }
                const bool indirect = a.use.usage == Use::IndirectArgument;
                const rhi::AccessScope target =
                    indirect
                        ? rhi::AccessScope{Stage::DrawIndirect, rhi::Access::IndirectArgumentRead}
                        : rhi::AccessScope{a.use.stages, rhi::Access::ShaderRead};
                const BufferDependency edge{a.input.resource,
                                            a.ranges.front(),
                                            from.where,
                                            to,
                                            rg::HazardKind::ReadAfterWrite,
                                            {kCompute, rhi::Access::ShaderReadWrite},
                                            target};
                Require(
                    edge.Find(d.graph.synchronization, d.run, from.firstReader) != nullptr,
                    std::format("Missing visibility for {} in {}", name, d.graph.passes[p].name));
                if (!from.firstReader)
                {
                    from.firstReader = to;
                }
            }

            void Check(Program program, std::initializer_list<View> expected)
            {
                const auto p = Pass(program.pass);
                const auto& accesses = d.graph.passes[p].accesses;
                const auto& commands = d.run.commands;
                const auto cmd = std::ranges::find(commands, p, &rg::RecordedCommand::pass);
                Require(cmd != commands.end() &&
                            std::ranges::count(commands, p, &rg::RecordedCommand::pass) == 1,
                        "Expected one command per mesh stage");
                const auto ci = static_cast<size_t>(cmd - commands.begin());
                const auto& inputs = d.run.shaderInputs;
                const auto in =
                    std::ranges::find(inputs, ci, &rg::RecordedShaderInputs::commandIndex);
                Require(in != inputs.end() &&
                            std::ranges::count(inputs, ci,
                                               &rg::RecordedShaderInputs::commandIndex) == 1 &&
                            in->programId == program.program && in->variantId == program.variant,
                        "Missing or mismatched recorded mesh inputs");
                const auto field = [&](std::string_view key) -> const auto&
                {
                    const auto it =
                        std::ranges::find(in->fields, key, &rg::RecordedPushField::name);
                    Require(it != in->fields.end() &&
                                std::ranges::count(in->fields, key, &rg::RecordedPushField::name) ==
                                    1,
                            std::format("Missing or repeated field {}", key));
                    return it->value;
                };
                const bool clear = program.program == kClear.program;
                Require(in->fields.size() == expected.size() + (clear ? 1 : 2) &&
                            std::get<uint32_t>(field("groupCapacity")) == groups &&
                            (clear || std::get<uint32_t>(field("capacity")) == capacity),
                        "Wrong field count or mesh capacity");
                std::vector<size_t> tokens;
                const bool marking = program.program == kMark.program;
                if (!clear && !marking)
                {
                    for (const auto* name :
                         {"Scene View", "instances", "geometries", "materials", "material maps"})
                    {
                        const auto i = Access(p, name);
                        const auto& a = accesses[i];
                        const auto bytes =
                            std::get<rhi::BufferDesc>(d.graph.resources.at(a.input.resource).spec)
                                .sizeBytes;
                        const bool root = tokens.empty();
                        Require(
                            a.use == rg::AccessUse{root ? Use::ConstantBuffer : Use::ShaderResource,
                                                   program.stage} &&
                                a.ranges.size() == 1 &&
                                a.ranges.front() == rg::ResourceRange{rhi::BufferRange{0, bytes}} &&
                                (!root || bytes >= 144),
                            "Wrong scene root or table range");
                        Read(name, p, i, a);
                        tokens.push_back(i);
                    }
                }
                for (const auto& v : expected)
                {
                    const auto& recorded = std::get<rg::RecordedView>(field(v.field));
                    const auto i = Access(p, v.resource);
                    const auto& a = accesses[i];
                    const bool texture = v.kind == Kind::SampledTexture;
                    const auto usage = texture          ? Use::Sampled
                                       : v.kind == kUav ? Use::StructuredUav
                                                        : Use::ShaderResource;
                    const auto range = texture ? rg::ResourceRange{rg::TextureRange{}}
                                               : rg::ResourceRange{rhi::BufferRange{0, v.size}};
                    Require(recorded.access == i && recorded.kind == v.kind &&
                                recorded.bytes == rhi::BufferRange{0, v.size} &&
                                recorded.strideBytes == v.stride && a.mode == v.mode &&
                                a.use == rg::AccessUse{usage, program.stage} &&
                                a.ranges.size() == 1 && a.ranges.front() == range,
                            std::format("Wrong actual binding {}.{}", program.pass, v.field));
                    tokens.push_back(i);
                    if (v.mode != Mode::Write)
                    {
                        Read(v.resource, p, i, a);
                    }
                    if (v.mode != Mode::Read)
                    {
                        Require(a.output == rg::VersionId{a.input.resource,
                                                          v.mode == Mode::Write ? 1u : 2u} &&
                                    (v.mode != Mode::Write ||
                                     a.coverage == rg::WriteCoverage::FullOverwrite),
                                "Wrong UAV version or partial initialization");
                        writers.insert_or_assign(v.resource,
                                                 Writer{*a.output, {rg::Boundary::Pass, p, i}});
                    }
                    else
                    {
                        Require(!a.output, "Writable mesh input");
                    }
                }
                if (program.stage == kMesh)
                {
                    const auto& draw = std::get<rg::RecordedMeshDraw>(cmd->arguments);
                    const auto i = Access(p, "Mesh arguments");
                    const auto& a = accesses[i];
                    Require(draw.argumentAccess == i && draw.bytes == rhi::BufferRange{0, 12} &&
                                a.use == rg::AccessUse{Use::IndirectArgument} &&
                                a.mode == Mode::Read && a.ranges.size() == 1 &&
                                a.ranges[0] == rg::ResourceRange{draw.bytes} && !a.output,
                            "Wrong indirect argument token or record");
                    Read("Mesh arguments", p, i, a);
                    tokens.push_back(i);
                    const auto* target = marking ? "Group markers" : "Visibility";
                    const auto color = Access(p, target);
                    const auto& write = accesses[color];
                    Require(write.use.usage == Use::ColorAttachment && write.mode == Mode::Write &&
                                write.output == rg::VersionId{write.input.resource, 1},
                            "Wrong visibility target");
                    writers.emplace(target, Writer{*write.output, {rg::Boundary::Pass, p, color}});
                    tokens.push_back(color);
                }
                else if (program.stage == kPixel)
                {
                    const auto i =
                        Access(p, d.run.captures.empty() ? "Scene Color" : "Geometry Color");
                    Require(accesses[i].use.usage == Use::ColorAttachment && accesses[i].output &&
                                std::get<rhi::DrawArguments>(cmd->arguments).vertexCount == 3,
                            "Wrong resolve target");
                    tokens.push_back(i);
                }
                else
                {
                    Require(std::get<std::array<uint32_t, 3>>(cmd->arguments) ==
                                std::array{1u, 1u, 1u},
                            "Wrong dispatch");
                }
                Require(std::ranges::is_permutation(tokens, cmd->accesses),
                        "Unresolved or repeated command token");
            }
        };
    }

    void CheckBindings(const SceneGraphDiagnostics& d, uint32_t capacity, uint32_t groups,
                       bool submitted, bool marked)
    {
        Require(d.run.point.has_value() == submitted &&
                    d.run.inputStatus == rg::ShaderInputStatus::Available,
                "Missing submitted inputs");
        Checks checks{d, capacity, groups, {}, {}};
        const auto draw = checks.Pass(kDraw.pass);
        const auto resolve = checks.Pass(kResolve.pass);
        const auto draws = std::ranges::count_if(
            d.run.commands, [](const auto& c)
            { return std::holds_alternative<rg::RecordedMeshDraw>(c.arguments); });
        Require(draws == (groups ? 1 : 0) + int(marked) &&
                    std::ranges::count(d.graph.passes, kMark.pass, &rg::PlannedPass::name) ==
                        int(marked) &&
                    (!marked || groups),
                "Unexpected indirect command count or marker pass");
        if (!groups)
        {
            Require(std::ranges::none_of(d.run.commands,
                                         [&](const auto& c)
                                         {
                                             return c.pass == draw || c.pass == resolve ||
                                                    std::holds_alternative<rg::RecordedMeshDraw>(
                                                        c.arguments);
                                         }) &&
                        std::ranges::none_of(d.graph.passes,
                                             [](const auto& p)
                                             {
                                                 return p.name == kExpand.pass ||
                                                        p.name == kFinalize.pass ||
                                                        p.name == kClear.pass;
                                             }),
                    "Static empty must clear without expansion or drawing");
            return;
        }
        checks.Produced("Append work", "Compact work", 2);
        checks.Produced("Append work", "Work counts", 2);
        checks.Produced("Finalize work", "Work bucket", 1);
        const auto finalize = checks.Pass("Finalize work");
        const auto counts = checks.Access(finalize, "Work counts");
        checks.Read("Work counts", finalize, counts, d.graph.passes[finalize].accesses[counts]);
        const auto bytes = uint64_t{groups} * 16;
        const View geometry{"geometryData", "Scene geometry", kBytes, Kind::RawBufferSrv, 0};
        const View items{"items", "Compact work", uint64_t{capacity} * 16};
        const View bucket{"bucket", "Work bucket", 16};
        const View table{"groups", "Mesh groups", bytes};
        const View header{"header", "Mesh draw header", 16};
        checks.Check(kClear, {{"groups", "Mesh groups", bytes, kUav, 16, Mode::Write},
                              {"counter", "Mesh group counter", 16, kUav, 16, Mode::Write}});
        checks.Check(kExpand, {geometry,
                               items,
                               bucket,
                               {"groups", "Mesh groups", bytes, kUav, 16, Mode::ReadWrite},
                               {"counter", "Mesh group counter", 16, kUav, 16, Mode::ReadWrite}});
        checks.Check(kFinalize, {{"counts", "Work counts", 16},
                                 bucket,
                                 {"counter", "Mesh group counter", 16},
                                 {"header", "Mesh draw header", 16, kUav, 16, Mode::Write},
                                 {"arguments", "Mesh arguments", 12, kUav, 4, Mode::Write}});
        checks.Check(kDraw, {geometry, items, bucket, table, header});
        checks.Check(kResolve, {geometry,
                                items,
                                bucket,
                                table,
                                header,
                                {"visibility", "Visibility", 0, Kind::SampledTexture, 0}});
        if (marked)
        {
            checks.Check(kMark, {items, bucket, table, header});
        }
    }

    void CheckBindingFaults(const SceneGraphDiagnostics& snapshot)
    {
        CheckBindings(snapshot, 12, 12);
        const Checks find{snapshot, 12, 12, {}, {}};
        const auto p = find.Pass(kDraw.pass);
        const auto& commands = snapshot.run.commands;
        const auto ci = static_cast<size_t>(
            std::ranges::find(commands, p, &rg::RecordedCommand::pass) - commands.begin());
        const auto view = [&](SceneGraphDiagnostics& d, std::string_view name) -> rg::RecordedView&
        {
            auto& fields =
                std::ranges::find(d.run.shaderInputs, ci, &rg::RecordedShaderInputs::commandIndex)
                    ->fields;
            return std::get<rg::RecordedView>(
                std::ranges::find(fields, name, &rg::RecordedPushField::name)->value);
        };
        const auto reject = [&](std::string_view label, auto mutate)
        {
            auto copy = snapshot;
            mutate(copy);
            try
            {
                CheckBindings(copy, 12, 12);
            }
            catch (const std::runtime_error& e)
            {
                std::cout << "rejected " << label << " (" << e.what() << ")\n";
                return;
            }
            throw std::runtime_error(std::format("Accepted mutation {}", label));
        };
        // Both legal views leave the entire declared graph and recorded command token set unchanged.
        reject("short final group", [&](auto& d) { view(d, "groups").bytes.sizeBytes -= 16; });
        for (const auto* name : {"Mesh groups", "Mesh group counter"})
        {
            const auto clear = find.Pass(kClear.pass);
            const auto resource =
                snapshot.graph.passes[clear].accesses[find.Access(clear, name)].input.resource;
            reject(std::format("missing initialization {}", name),
                   [&](auto& d)
                   {
                       std::erase_if(d.run.barriers,
                                     [&](const auto& b)
                                     {
                                         return b.barrier.resource == resource &&
                                                b.barrier.beforePass == find.Pass(kExpand.pass);
                                     });
                   });
        }
        reject("equal size bucket/header",
               [&](auto& d) { std::swap(view(d, "bucket"), view(d, "header")); });
        reject("wrong stride", [&](auto& d) { view(d, "items").strideBytes = 8; });
        reject("wrong argument token",
               [&](auto& d)
               {
                   std::get<rg::RecordedMeshDraw>(d.run.commands[ci].arguments).argumentAccess =
                       view(d, "header").access;
               });
        for (auto pass : {kExpand.pass, kFinalize.pass, kDraw.pass, kResolve.pass})
        {
            const auto index = find.Pass(pass);
            const auto& accesses = snapshot.graph.passes[index].accesses;
            for (size_t i = 0; i < accesses.size(); ++i)
            {
                const auto& access = accesses[i];
                if (access.mode != Mode::Read)
                {
                    continue;
                }
                const auto& name = snapshot.graph.resources[access.input.resource].name;
                reject(std::format("{} missing {}", pass, name),
                       [&](auto& d)
                       {
                           auto& cmd = *std::ranges::find(d.run.commands, index,
                                                          &rg::RecordedCommand::pass);
                           std::erase(cmd.accesses, i);
                       });
                if (!access.input.version || name == "Scene geometry")
                {
                    continue;
                }
                reject(std::format("{} stale {}", pass, name),
                       [&](auto& d) { --d.graph.passes[index].accesses[i].input.version; });
                reject(std::format("{} missing source {}", pass, name),
                       [&](auto& d) { d.graph.passes[index].accesses[i].sources.clear(); });
            }
        }
        for (const auto* name : {"Compact work", "Work bucket", "Mesh groups", "Mesh draw header",
                                 "Mesh arguments", "Visibility"})
        {
            const auto resource =
                snapshot.graph.passes[p].accesses[find.Access(p, name)].input.resource;
            reject(std::format("missing barrier {}", name),
                   [&](auto& d)
                   {
                       std::erase_if(d.run.barriers,
                                     [&](const auto& b) { return b.barrier.resource == resource; });
                   });
        }
        const auto transition = [&](SceneGraphDiagnostics& d) -> rg::PlannedBarrier&
        {
            const auto resource =
                d.graph.passes[p].accesses[find.Access(p, "Visibility")].input.resource;
            const auto it =
                std::ranges::find_if(d.run.barriers,
                                     [&](const auto& b)
                                     {
                                         return !b.capture && b.barrier.resource == resource &&
                                                b.barrier.beforePass == find.Pass(kResolve.pass);
                                     });
            Require(it != d.run.barriers.end(), "Missing transition for mutation");
            return it->barrier;
        };
        reject("visibility source", [&](auto& d) { transition(d).source = {}; });
        reject("visibility read", [&](auto& d) { transition(d).destination.access = {}; });
        reject("visibility layout", [&](auto& d) { transition(d).texture->after = {}; });
        reject("visibility mip", [&](auto& d)
               { ++std::get<rg::TextureRange>(transition(d).physicalRange).firstMip; });
        for (auto kind : {rg::HazardKind::ReadAfterWrite, rg::HazardKind::LayoutTransition})
        {
            reject("visibility hazard",
                   [&](auto& d)
                   {
                       std::erase_if(
                           transition(d).hazards, [&](size_t id)
                           { return d.graph.synchronization.hazards.at(id).kind == kind; });
                   });
        }
        CheckBindings(snapshot, 12, 12);
    }
}
