#include "MeshEvidence.h"
#include <origo/core/Bytes.h>
#include <algorithm>
#include <fstream>
#include <limits>
#include <set>
#include <type_traits>

namespace origo::rendergraph::detail
{
    // Captures need opaque tokens. Use only the actual compiled pass and access.
    struct GraphTestAccess
    {
        static uint64_t Id(const Graph& graph) { return graph.m_Id; }

        // The assembled view owns these versions. Borrow the actual visibility inputs
        // before compilation instead of rebuilding a list or uploading a second command.
        static BufferVersion VisibilityInput(const Graph& graph, std::string_view name)
        {
            const auto matches = [](const auto& pass) { return pass.name == "Mesh visibility"; };
            core::Require(std::ranges::count_if(graph.m_Passes, matches) == 1,
                          "Ambiguous visibility pass");
            const auto& accesses = std::ranges::find_if(graph.m_Passes, matches)->accesses;
            const auto selected = [&](const auto& a)
            { return graph.m_Resources.at(a.access.input.resource).resource.name == name; };
            core::Require(std::ranges::count_if(accesses, selected) == 1,
                          "Ambiguous visibility input");
            const auto& input = *std::ranges::find_if(accesses, selected);
            core::Require(input.graph == graph.m_Id && input.access.mode == AccessMode::Read &&
                              input.access.ranges.size() == 1 &&
                              std::holds_alternative<rhi::BufferRange>(input.access.ranges.front()),
                          "Invalid marker input");
            return {graph.m_Id, input.access.input};
        }

        static AccessToken Token(const Graph& graph, const ExecutionPlan& plan, size_t pass,
                                 size_t index)
        {
            const auto& a = graph.m_Passes.at(pass).accesses.at(index);
            const auto& b = plan.GetPasses()[pass].accesses.at(index);
            core::Require(a.graph == graph.m_Id && a.access.input == b.input &&
                              a.access.output == b.output && a.access.ranges == b.ranges,
                          "Wrong compiled token");
            return {graph.m_Id, pass, index};
        }

        static void Reject(Graph& graph, std::string_view resource, DiagnosticCode code)
        {
            const auto it = std::ranges::find_if(graph.m_Resources, [&](const auto& r)
                                                 { return r.resource.name == resource; });
            core::Require(it != graph.m_Resources.end(), "Missing mutation target");
            const auto index = static_cast<size_t>(it - graph.m_Resources.begin());
            if (code == DiagnosticCode::MissingUsage)
            {
                auto& desc = std::get<rhi::BufferDesc>(it->resource.spec);
                const auto flag = resource == "Mesh arguments" ? rhi::BufferUsage::IndirectArgument
                                                               : rhi::BufferUsage::ShaderRead;
                desc.usage = static_cast<rhi::BufferUsage>(uint32_t(desc.usage) & ~uint32_t(flag));
            }
            else
            {
                for (auto& pass : graph.m_Passes)
                {
                    for (auto& d : pass.accesses)
                    {
                        auto& a = d.access;
                        if (a.input.resource != index)
                        {
                            continue;
                        }
                        if (code == DiagnosticCode::StaleRead && pass.name == "Mesh visibility")
                        {
                            --a.input.version;
                        }
                        if (code == DiagnosticCode::UndefinedRead && a.mode == AccessMode::Write)
                        {
                            a.coverage = WriteCoverage::PartialOrUnknown;
                        }
                    }
                }
            }
            const auto result = graph.Compile({.attachmentLoadStore = true});
            const auto* error = std::get_if<GraphDiagnostic>(&result);
            core::Require(error && error->code == code && error->requestedVersion &&
                              error->requestedVersion->resource == index,
                          std::format("Wrong graph rejection for {}, expected {}, got {}", resource,
                                      int(code), error ? int(error->code) : -1));
        }
    };
}

namespace origo::render::test::mesh
{
    struct Copies
    {
        bool diagnostics = false;
        uint64_t scene = 0, publication = 0, revision = 0, execution = 0;
        std::vector<rg::CaptureRequest> requests;
        std::vector<std::string> files;
        std::vector<rg::VersionId> versions;

        void Select(const rg::Graph& graph, const rg::ExecutionPlan& plan, uint32_t capacity,
                    bool draw, bool marked)
        {
            execution = rg::detail::GraphTestAccess::Id(graph);
            const auto add = [&](std::string_view pass, std::string_view name, const char* file,
                                 bool before = false)
            {
                const auto passes = plan.GetPasses();
                const auto p = std::ranges::find(passes, pass, &rg::PlannedPass::name);
                Require(p != passes.end(), "Missing capture pass");
                const auto matches = [&](const auto& a)
                { return plan.GetResources()[a.input.resource].name == name; };
                const auto it = std::ranges::find_if(p->accesses, matches);
                Require(it != p->accesses.end() &&
                            std::ranges::count_if(p->accesses, matches) == 1 &&
                            it->ranges.size() == 1,
                        std::format("Missing capture access {}", name));
                const auto token = rg::detail::GraphTestAccess::Token(
                    graph, plan, static_cast<size_t>(p - passes.begin()),
                    static_cast<size_t>(it - p->accesses.begin()));
                requests.push_back({token,
                                    before ? rg::PassBoundary::Before : rg::PassBoundary::After,
                                    it->ranges.front()});
                files.emplace_back(file);
                versions.push_back(before ? it->input : it->output.value());
            };
            add("Append work", "Work counts", "counts.bin");
            add("Finalize work", "Work bucket", "bucket.bin");
            add("Append work", "Compact work", capacity ? "items.bin" : "storage.bin");
            if (diagnostics)
            {
                add("Append work", "Work diagnostics", "diagnostics.bin");
            }
            add("Mesh visibility", "Visibility", "visibility.rgba");
            add("Resolve visibility", "Geometry Color", "color.rgba");
            if (!draw)
            {
                return;
            }
            add("Expand mesh groups", "Mesh groups", "groups.bin");
            add("Finalize mesh draw", "Mesh draw header", "header.bin");
            add("Finalize mesh draw", "Mesh arguments", "arguments.bin");
            add("Resolve visibility", "instances", "instances.bin", true);
            add("Resolve visibility", "geometries", "geometries.bin", true);
            add("Resolve visibility", "materials", "materials.bin", true);
            add("Resolve visibility", "material maps", "materialMaps.bin", true);
            add("Resolve visibility", "Scene geometry", "geometryData.bin", true);
            if (marked)
            {
                add("Mark mesh groups", "Group markers", "markers.rgba");
            }
        }

        void Read(detail::SceneSubmission& frame, const fs::path& directory, bool scripted) const
        {
            auto& tickets = frame.data->captures;
            Require(tickets.size() == requests.size(), "Missing capture");
            std::set<size_t> seen;
            std::ofstream sources;
            if (!scripted)
            {
                sources.exceptions(std::ios::badbit | std::ios::failbit);
                sources.open(directory / "sources.tsv");
                sources << "file\tresource\tversion\toffset\tsize\tpass\tboundary\tpoint\tscene\tpu"
                           "blication\trevision\texecution\n";
            }
            for (auto& ticket : tickets)
            {
                const auto& info = ticket.GetCapture();
                const auto i = info.requests.at(0);
                Require(info.requests.size() == 1 && seen.insert(i).second &&
                            info.version == versions.at(i) && info.range == requests[i].range &&
                            info.position == requests[i].position &&
                            ticket.GetPoint().value().GetValue() == frame.point.GetValue(),
                        "Stale capture or duplicate");
                if (scripted)
                {
                    ticket.Discard();
                    continue;
                }
                const auto data = Take(ticket.Read());
                const auto* range = std::get_if<rhi::BufferRange>(&info.range);
                const auto size = range ? range->sizeBytes : kSide * kSide * 4;
                Require(data.bytes.size() == size &&
                            data.point.GetValue() == frame.point.GetValue(),
                        "Capture byte count or point");
                Save(directory / files[i], data.bytes);
                sources << files[i] << '\t' << info.version.resource << '\t' << info.version.version
                        << '\t' << (range ? range->offsetBytes : 0) << '\t' << size << '\t'
                        << info.pass << '\t' << int(info.position) << '\t' << data.point.GetValue()
                        << '\t' << scene << '\t' << publication << '\t' << revision << '\t'
                        << execution << '\n';
            }
            if (!scripted)
            {
                sources.close();
            }
        }
    };

    detail::SceneGpuView View(detail::SceneGpu& gpu, rhi::Device& device, const SceneViewDesc& desc,
                              uint32_t capacity, SceneDesc limits = kScene)
    {
        detail::SceneGpuView view{desc};
        auto programs = gpu.GetWorkPrograms(GeometryWorkInspection::Statistics);
        const auto info = device.GetBindlessInfo().value();
        const auto plan =
            Take(programs.Plan({.capacity = capacity}, limits,
                               {.maxStorageRangeBytes = info.maxStorageRangeBytes,
                                .storageOffsetAlignmentBytes = info.storageOffsetAlignmentBytes,
                                .maxDispatchGroupsX = device.GetMaxDispatchGroups()[0]},
                               device.GetMaxBufferSize()));
        view.work.emplace(std::move(programs), plan);
        view.work->plan.mesh = true;
        return view;
    }
}

namespace origo::render::detail
{
    struct SceneGpuTestAccess
    {
        static void BuildMarked(SceneGpu::Work& work, uint32_t capacity, uint32_t groups,
                                rhi::MeshPipelineHandle pipeline)
        {
            std::unique_ptr<SceneGpu::FrameGraph> frame;
            test::mesh::Take(work.Assemble(frame));
            auto& graph = frame->graph;
            const auto input = [&](std::string_view name)
            { return rendergraph::detail::GraphTestAccess::VisibilityInput(graph, name); };
            test::mesh::AddMarkers(graph, frame->passes,
                                   {input("Mesh arguments"), input("Compact work"),
                                    input("Work bucket"), input("Mesh groups"),
                                    input("Mesh draw header")},
                                   capacity, groups, pipeline);
            test::mesh::Take(work.Compile(std::move(frame)));
        }

        static void Reject(SceneGpu::Work& work, std::string_view resource,
                           rendergraph::DiagnosticCode code)
        {
            std::unique_ptr<SceneGpu::FrameGraph> frame;
            test::mesh::Take(work.Assemble(frame));
            rendergraph::detail::GraphTestAccess::Reject(frame->graph, resource, code);
            frame.reset();
            core::Require(!work.Cancel(), "Could not cancel graph fault");
        }

        static std::unique_ptr<SceneGpu> Create(RenderScene& scene, rhi::Device& device,
                                                const SceneShaderArtifacts& shaders)
        {
            // Only imported resources need extra copy usage. Keep normal publication and residency.
            using enum rhi::BufferUsage;
            auto gpu = test::mesh::Take(SceneGpu::Create(scene, device, shaders,
                                                         ShaderRead | ShaderReadWrite | CopySource,
                                                         test::mesh::kBytes));
            rhi::BufferDesc desc{test::mesh::kBytes, rhi::MemoryUsage::GpuOnly,
                                 ShaderRead | ShaderReadWrite | CopyDestination | CopySource,
                                 "Scene geometry"};
            gpu->m_Geometry->m_Buffer = std::make_unique<SceneGeometry::Buffer>(
                desc, test::mesh::Take(device.CreateBuffer(desc)));
            return gpu;
        }

        static void Record(SceneGpu::Work& work, rendergraph::CapturePool& pool,
                           test::mesh::Copies& copies, uint32_t capacity, uint32_t groups,
                           bool marked)
        {
            copies.scene = work.m_Gpu.m_Scene.id;
            copies.publication = work.m_Sequence;
            copies.revision = work.m_Revision;
            copies.Select(work.m_Graph->graph, *work.m_Plan, capacity, groups != 0, marked);
            test::mesh::Take(work.Record(&pool, copies.requests, nullptr, nullptr, true));
            // Real views, access indices and visible ranges are known before enqueue.
            const auto& batch = *work.m_Batch;
            test::mesh::CheckBindings(
                {rendergraph::SnapshotGraph(*work.m_Plan, batch.GetSynchronization()),
                 batch.GetRunRecord()},
                capacity, groups, false, marked);
        }
    };
}

namespace origo::render::test::mesh
{
    void CheckGraphFaults(rhi::Device& device, const SceneShaderArtifacts& shaders)
    {
        Cubes cubes;
        auto gpu = Take(detail::SceneGpu::Create(cubes.scene, device, shaders, kBytes));
        const auto reject = [&](std::string_view resource, rg::DiagnosticCode code)
        {
            auto work = Take(gpu->PrepareSceneSubmission({}, View(*gpu, device, cubes.view, 12)));
            detail::SceneGpuTestAccess::Reject(*work, resource, code);
            std::cout << "graph rejected " << resource << " code=" << int(code) << '\n';
        };
        for (const auto* resource : {"Compact work", "Work counts", "Work bucket", "Mesh groups",
                                     "Mesh group counter", "Mesh draw header", "Mesh arguments"})
        {
            reject(resource, rg::DiagnosticCode::MissingUsage);
        }
        for (const auto* resource : {"Compact work", "Mesh groups"})
        {
            reject(resource, rg::DiagnosticCode::StaleRead);
            reject(resource, rg::DiagnosticCode::UndefinedRead);
        }
        auto restored = Take(gpu->PrepareSceneSubmission({}, View(*gpu, device, cubes.view, 12)));
        Take(restored->Build());
        Require(!restored->Cancel() && !gpu->Close(), "Could not recover after graph faults");
    }

    void SaveBindings(const fs::path& path, const SceneGraphDiagnostics& d)
    {
        std::ofstream declarations(path / "graph.tsv");
        declarations.exceptions(std::ios::badbit | std::ios::failbit);
        declarations
            << "pass\tname\taccess\tresource\tinput\toutput\tbuffer\toffset\tsize\tpoint\n";
        for (size_t p = 0; p < d.graph.passes.size(); ++p)
        {
            const auto& pass = d.graph.passes[p];
            for (size_t i = 0; i < pass.accesses.size(); ++i)
            {
                const auto& a = pass.accesses[i];
                const auto& resource = d.graph.resources.at(a.input.resource);
                for (const auto& range : a.ranges)
                {
                    const auto* bytes = std::get_if<rhi::BufferRange>(&range);
                    declarations << p << '\t' << pass.name << '\t' << i << '\t' << a.input.resource
                                 << '\t' << a.input.version << '\t'
                                 << (a.output ? std::to_string(a.output->version) : "-") << '\t'
                                 << resource.name << '\t' << (bytes ? bytes->offsetBytes : 0)
                                 << '\t' << (bytes ? bytes->sizeBytes : kSide * kSide * 4) << '\t'
                                 << d.run.point.value().GetValue() << '\n';
                }
            }
        }
        declarations.close();
        std::ofstream out(path / "bindings.tsv");
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << "command\tpass\tprogram\tvariant\tfield\tvalue_or_"
               "access\tresource\tinput\toutput\tname\tkind\toffset\tsize\tstride\tmode\tusage\tsta"
               "ge\n";
        for (const auto& input : d.run.shaderInputs)
        {
            const auto& cmd = d.run.commands.at(input.commandIndex);
            const auto& pass = d.graph.passes.at(cmd.pass);
            const auto prefix = std::format("{}\t{}\t{}\t{}\t", input.commandIndex, cmd.pass,
                                            input.programId, input.variantId);
            const auto record = [&](std::string_view name, size_t index, int kind,
                                    rhi::BufferRange range, uint32_t stride)
            {
                const auto& a = pass.accesses.at(index);
                out << prefix << name << '\t' << index << '\t' << a.input.resource << '\t'
                    << a.input.version << '\t'
                    << (a.output ? std::to_string(a.output->version) : "-") << '\t'
                    << d.graph.resources.at(a.input.resource).name << '\t' << kind << '\t'
                    << range.offsetBytes << '\t' << range.sizeBytes << '\t' << stride << '\t'
                    << int(a.mode) << '\t' << int(a.use.usage) << '\t' << int(a.use.stages) << '\n';
            };
            for (const auto& field : input.fields)
            {
                if (const auto* v = std::get_if<rg::RecordedView>(&field.value))
                {
                    record(field.name, v->access, int(v->kind), v->bytes, v->strideBytes);
                }
                else
                {
                    out << prefix << field.name << '\t' << std::get<uint32_t>(field.value) << '\n';
                }
            }
            if (const auto* draw = std::get_if<rg::RecordedMeshDraw>(&cmd.arguments))
            {
                record("indirect", draw->argumentAccess, -1, draw->bytes, 0);
            }
            for (const auto index : cmd.accesses)
            {
                const auto& range = pass.accesses.at(index).ranges.front();
                const auto* bytes = std::get_if<rhi::BufferRange>(&range);
                record("access", index, -1, bytes ? *bytes : rhi::BufferRange{}, 0);
            }
        }
        out.close();
        std::ofstream sync(path / "sync.txt");
        sync.exceptions(std::ios::badbit | std::ios::failbit);
        sync << rg::DumpSynchronization(d.graph.synchronization);
        sync.close();
    }

    // Enumerate actual commands independently of optional named shader inputs. The recorder
    // appends a RecordedMeshDraw only after the corresponding RHI call succeeds.
    void SaveDraws(const fs::path& directory, const SceneGraphDiagnostics& diagnostics,
                   const Copies& copies)
    {
        std::ofstream out(directory / "draws.tsv");
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << "command\tpass\taccess\tresource\tversion\toffset\tsize\tallocation\tpoint\tscene\t"
               "publication\trevision\texecution\n";
        const auto& run = diagnostics.run;
        for (size_t i = 0; i < run.commands.size(); ++i)
        {
            const auto& cmd = run.commands[i];
            const auto* draw = std::get_if<rg::RecordedMeshDraw>(&cmd.arguments);
            if (!draw)
            {
                continue;
            }
            const auto& pass = diagnostics.graph.passes.at(cmd.pass);
            const auto source = pass.accesses.at(draw->argumentAccess).input;
            const auto resource = &rg::TransientAllocation::resource;
            Require(std::ranges::count(run.allocations, source.resource, resource) == 1,
                    "Missing or ambiguous argument allocation");
            const auto& buffer = *std::ranges::find(run.allocations, source.resource, resource);
            Require(buffer.name == "Mesh arguments" && buffer.allocation > 0 &&
                        buffer.allocation < std::numeric_limits<uint64_t>::max() &&
                        std::get<rhi::BufferDesc>(buffer.spec).sizeBytes ==
                            sizeof(rhi::MeshIndirectRecord),
                    "Wrong indirect allocation");
            out << i << '\t' << cmd.pass << '\t' << draw->argumentAccess << '\t' << source.resource
                << '\t' << source.version << '\t' << draw->bytes.offsetBytes << '\t'
                << draw->bytes.sizeBytes << '\t' << buffer.allocation << '\t'
                << run.point.value().GetValue() << '\t' << copies.scene << '\t'
                << copies.publication << '\t' << copies.revision << '\t' << copies.execution
                << '\n';
        }
        out.close();
    }

    void SavePublicGraph(const fs::path& directory, const SceneGraphDiagnostics& diagnostics,
                         const ScenePublishReceipt& publication, uint64_t execution)
    {
        SaveBindings(directory, diagnostics);
        Copies identity;
        identity.scene = publication.sceneId;
        identity.publication = publication.sequence;
        identity.revision = publication.revision;
        identity.execution = execution;
        SaveDraws(directory, diagnostics, identity);
    }

    template <typename Fixture>
    void SaveFrame(const fs::path& directory, const Fixture& sample,
                   const detail::SceneSubmission& frame, uint64_t execution, bool scripted)
    {
        std::ofstream out(directory / "frame.tsv");
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << "scene\tpublication\trevision\tpoint\tcapacity\tindirect\tdirect\texecution\n"
            << sample.a.GetSceneId() << '\t' << frame.sequence << '\t' << frame.revision << '\t'
            << frame.point.GetValue() << '\t' << (frame.mesh ? frame.mesh->capacity : 0) << '\t'
            << (frame.mesh ? frame.mesh->indirectDraws : 0) << '\t' << frame.raster.draws << '\t'
            << execution << '\n';
        out.close();
        if (scripted)
        {
            return;
        }
        std::ofstream keys(directory / "births.tsv");
        keys.exceptions(std::ios::badbit | std::ios::failbit);
        const auto key = [&](const char* name, const auto id)
        { keys << name << '\t' << id.GetSlot() << '\t' << id.GetGeneration() << '\n'; };
        key("red", sample.red);
        key("green", sample.green);
        if constexpr (std::is_same_v<Fixture, Cubes>)
        {
            key("cube", sample.geometry);
            key("A", sample.a);
            key("B", sample.b);
        }
        else
        {
            key("grid", sample.geometry);
            if (sample.alternate)
            {
                key("alternate", *sample.alternate);
                Save(directory / "worldToView.bin", core::Bytes(sample.view.worldToView));
            }
            key("A", sample.a);
        }
        keys.close();
        Save(directory / "worldToClip.bin", core::Bytes(frame.data->worldToClip));
    }

    template <typename Fixture, typename Sequence>
    void CaptureFrames(rhi::Device& device, const SceneShaderArtifacts& shaders,
                       const fs::path& probes, const fs::path& output,
                       rhi::test::TestDevice* script, std::optional<rhi::MeshPipelineHandle> marker,
                       Fixture& sample, std::string_view label, Sequence run)
    {
        const bool persist = !output.empty();
        auto gpu = detail::SceneGpuTestAccess::Create(sample.scene, device, shaders);
        const auto linear = LinearColor(device, probes);
        rg::CapturePool pool(device, {32, 4 * 1024 * 1024});
        uint64_t sequence = 0;
        const auto frame = [&](const char* name, uint32_t capacity = Fixture::kSections,
                               bool observe = true, bool direct = false, bool enabled = true)
        {
            std::cout << label << name << '\n';
            const auto directory = output / name;
            Require(!persist || fs::create_directory(directory), "Reused frame directory");
            const bool draw = enabled && capacity && !direct;
            const bool marked = marker && draw;
            const auto groups = draw ? Fixture::kGroups : 0u;
            auto view = direct ? detail::SceneGpuView{sample.view}
                               : View(*gpu, device, sample.view, capacity, sample.limits);
            if (observe && !direct)
            {
                view.desc.colorPass = linear.GetHandle();
            }
            auto work = Take(gpu->PrepareSceneSubmission({}, std::move(view)));
            Copies copies;
            if constexpr (std::is_same_v<Fixture, MixedSections>)
            {
                copies.diagnostics = sample.alternate.has_value();
            }
            const bool capture = observe && !direct;
            try
            {
                if (marked)
                {
                    detail::SceneGpuTestAccess::BuildMarked(*work, capacity, groups, *marker);
                }
                else
                {
                    Take(work->Build());
                }
                if (capture)
                {
                    detail::SceneGpuTestAccess::Record(*work, pool, copies, capacity, groups,
                                                       marked);
                }
                else
                {
                    Take(work->Record());
                }
            }
            catch (...)
            {
                static_cast<void>(work->Cancel());
                throw;
            }
            auto submission = work->Submit(capture);
            if (!std::holds_alternative<detail::SceneSubmission>(submission))
            {
                static_cast<void>(work->Cancel());
            }
            auto receipt = Take(std::move(submission));
            Complete(device, receipt.point, script);
            Require(receipt.sequence == ++sequence && receipt.mesh.has_value() != direct &&
                        receipt.color &&
                        (direct ? receipt.raster.draws == Fixture::kSections
                                : (receipt.mesh->indirectDraws == uint32_t(draw) &&
                                   !receipt.raster.draws)),
                    "Unexpected publication or execution path");
            std::cout << "publication=" << sequence << " revision=" << receipt.revision
                      << " point=" << receipt.point.GetValue() << '\n';
            std::cout << "scene=" << sample.a.GetSceneId() << " execution=" << copies.execution
                      << " capacity=" << (receipt.mesh ? receipt.mesh->capacity : 0) << '\n';
            if (capture)
            {
                const auto& diagnostics = *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                    receipt.graphDiagnostics);
                Require(diagnostics.run.point.value().GetValue() == receipt.point.GetValue(),
                        "Mismatched submission");
                if (persist)
                {
                    SaveBindings(directory, diagnostics);
                    SaveDraws(directory, diagnostics, copies);
                }
                CheckBindings(diagnostics, capacity, groups, true, marked);
                copies.Read(receipt, directory, script != nullptr);
            }
            else
            {
                Require(receipt.data->captures.empty() && receipt.graphDiagnostics.index() == 0,
                        "Unexpected capture or diagnostics");
            }
            if (persist)
            {
                SaveFrame(directory, sample, receipt, copies.execution, script != nullptr);
            }
            auto pixels = ReadColor(device, *receipt.color, shaders.composite, script, directory);
            Take(gpu->CollectCompleted());
            return pixels;
        };
        run(frame);
        Require(!gpu->Close(), "Capture session still busy");
    }

    void RunEvidence(rhi::Device& device, const SceneShaderArtifacts& shaders,
                     const fs::path& probes, const fs::path& output, rhi::test::TestDevice* script,
                     std::optional<rhi::MeshPipelineHandle> marker)
    {
        Cubes cubes;
        Require(!marker || output.empty() || fs::create_directory(output),
                "Reused marker directory");
        const auto run = [&](const auto& frame)
        {
            const auto reference = frame("direct", 12, false, true);
            if (marker)
            {
                Require(frame("full") == reference, "Marker changed the visibility result");
                frame("half", 6);
                frame("cut", 8);
                frame("zero", 0);
                Require(frame("restored") == reference, "Marker capacity recovery mismatch");
                cubes.Place(7, 8);
                frame("empty", 6);
                Require(!cubes.scene.SetRasterEnabled(cubes.a, false) &&
                            !cubes.scene.SetRasterEnabled(cubes.b, false),
                        "Marker disable failed");
                frame("disabled", 12, true, false, false);
                return;
            }
            for (const auto* name : {"full", "unobserved"})
            {
                Require(frame(name, 12, std::string_view(name) == "full") == reference,
                        "Mesh differs from Direct");
            }
            frame("half", 6);
            frame("cut", 8);
            frame("zero", 0);
            Require(frame("restored") == reference, "Capacity recovery mismatch");
            cubes.Place(-0.625f, 8);
            frame("left", 6);
            cubes.Place(7, 0.625f);
            frame("right", 6);
            cubes.Place(7, 8);
            frame("empty", 6);
            Require(!cubes.scene.SetRasterEnabled(cubes.a, false) &&
                        !cubes.scene.SetRasterEnabled(cubes.b, false),
                    "Disable failed");
            frame("disabled", 12, true, false, false);
            Require(!cubes.scene.SetRasterEnabled(cubes.a, true) &&
                        !cubes.scene.SetRasterEnabled(cubes.b, true),
                    "Enable failed");
            cubes.Place(-0.625f, 0.625f);
            Require(frame("reenabled") == reference &&
                        frame("direct-after", 12, false, true) == reference,
                    "Scene recovery mismatch");
            // One SceneGpu, revision and camera across both right-only sweeps.
            cubes.Place(7, 0.625f);
            const auto full = frame("right-full");
            const auto limited = frame("right-limited", 2);
            Require(frame("right-restored") == full && frame("right-off", 12, false) == full &&
                        frame("right-off-limited", 2, false) == limited &&
                        frame("right-off-restored", 12, false) == full,
                    "Right view changed with observation or did not recover");
            Require(!cubes.scene.SetMaterialColor(cubes.green, {0, 1, 1, 1}), "Cannot recolor");
            const auto edited = frame("right-cyan");
            Require(script || edited != full, "Same-generation material edit was not visible");
            Require(!cubes.scene.SetMaterialColor(cubes.green, {0, 1, 0, 1}), "Cannot restore");
            Require(frame("right-green") == full, "Material did not recover");
        };
        CaptureFrames(device, shaders, probes, output, script, marker, cubes,
                      marker ? "marker frame " : "frame ", run);
    }

    void RunMixed(rhi::Device& device, const SceneShaderArtifacts& shaders, const fs::path& probes,
                  const fs::path& output, rhi::test::TestDevice* script,
                  rhi::MeshPipelineHandle marker)
    {
        for (const bool isolated : {false, true})
        {
            fs::path root;
            if (!output.empty())
            {
                root = output / "mixed";
                if (isolated)
                {
                    root /= "markers";
                }
                Require(fs::create_directory(root), "Reused mixed directory");
            }
            MixedSections sample;
            const auto run = [&](const auto& frame)
            {
                constexpr auto all = MixedSections::kSections;
                const auto direct = frame("direct", all, false, true);
                Require(frame("full") == direct, "Mixed visibility differs from Direct");
                const auto two = frame("two", 2);
                const auto one = frame("one", 1);
                const auto zero = frame("zero", 0);
                Require(script || (direct != two && two != one && one != zero),
                        "Missing mixed capacity transition");
                Require(frame("restored") == direct, "Mixed recovery mismatch");
                if (!isolated)
                {
                    Require(frame("off", all, false) == direct &&
                                frame("off-two", 2, false) == two &&
                                frame("off-restored", all, false) == direct,
                            "Mixed result changed with observation");
                }
                glm::mat4 outside(1);
                outside[3].x = 8;
                Require(!sample.scene.SetTransform(sample.a, outside), "Cannot move grid");
                Require(frame("empty") == zero, "Culled mixed geometry was drawn");
                Require(!sample.scene.SetRasterEnabled(sample.a, false), "Cannot disable grid");
                Require(frame("disabled", all, true, false, false) == zero,
                        "Disabled grid was drawn");
            };
            CaptureFrames(device, shaders, probes, root, script,
                          isolated ? std::optional{marker} : std::nullopt, sample,
                          isolated ? "mixed marker frame " : "mixed frame ", run);
        }
    }

    void RunDynamic(rhi::Device& device, const SceneShaderArtifacts& shaders,
                    const fs::path& probes, const fs::path& output, rhi::test::TestDevice* script,
                    rhi::MeshPipelineHandle marker)
    {
        enum class Path
        {
            Ordinary,
            Marked,
            Public
        };
        for (const auto route : {Path::Ordinary, Path::Marked, Path::Public})
        {
            const bool isolated = route == Path::Marked;
            const bool external = route == Path::Public;
            fs::path root;
            if (!output.empty())
            {
                root = output / (external ? "public-dynamic" : "dynamic");
                if (isolated)
                {
                    root /= "markers";
                }
                Require(fs::create_directory(root), "Reused dynamic directory");
            }
            MixedSections sample(true);
            const auto run = [&](const auto& frame)
            {
                constexpr auto all = MixedSections::kSections;
                // Make both blocks resident through ordinary draws before the rebind.
                const auto warm = frame("warm", all, false, true);
                const auto bind = [&](GeometryId id)
                { Require(!sample.scene.SetInstanceGeometry(sample.a, id), "Grid rebind failed"); };
                bind(sample.geometry);
                const auto direct = frame("direct", all, false, true);
                Require(direct == warm && frame("full") == direct, "Grid Direct mismatch");
                const auto two = frame("two", 2);
                const auto one = frame("one", 1);
                const auto zero = frame("zero", 0);
                Require(script || (two != direct && one != two && zero != one),
                        "Grid capacity prefix mismatch");
                Require(frame("restored") == direct && frame("repeat") == direct,
                        "No-edit recovery changed output");
                const auto edits = [&](bool capture)
                {
                    bind(sample.alternate.value());
                    Require(frame(capture ? "swap" : "off-swap", all, capture) == direct,
                            "Same-color rebind changed output");
                    Require(!sample.scene.SetMaterialOverride(sample.a, 1, sample.red),
                            "Grid override failed");
                    const auto red = frame(capture ? "red" : "off-red", all, capture);
                    Require(!sample.scene.SetMaterialOverride(sample.a, 1, std::nullopt) &&
                                frame(capture ? "default" : "off-default", all, capture) == direct,
                            "Grid override recovery failed");
                    Require(!sample.scene.SetMaterialColor(sample.green, {0, 1, 1, 1}),
                            "Grid color edit failed");
                    const auto cyan = frame(capture ? "cyan" : "off-cyan", all, capture);
                    Require(script || (red != direct && cyan != red && cyan != direct),
                            "Missing grid material change");
                    Require(!sample.scene.SetMaterialColor(sample.green, {0, 1, 0, 1}) &&
                                frame(capture ? "green" : "off-green", all, capture) == direct,
                            "Grid color recovery failed");
                    bind(sample.geometry);
                    Require(frame(capture ? "original" : "off-original", all, capture) == direct,
                            "Grid binding recovery failed");
                    return std::pair{red, cyan};
                };
                const auto colors = edits(true);
                auto& viewX = sample.view.worldToView[3].x;
                viewX = 0.25f;
                const auto moved = frame("moved");
                Require(script || (moved != direct && moved != zero), "Grid camera did not move");
                viewX = 0;
                Require(frame("centered") == direct, "Grid camera recovery failed");
                viewX = 8;
                Require(frame("outside") == zero, "Grid was not clipped");
                // The valid affine shear is below the conservative test's input range.
                // All vertices have z=0, so their actual positions are unchanged.
                glm::mat4 pose(1);
                pose[2][0] = 0x1p-100f;
                Require(!sample.scene.SetTransform(sample.a, pose) && frame("fallback") == zero,
                        "Grid fallback failed");
                Require(!sample.scene.SetTransform(sample.a, glm::mat4(1)) &&
                            frame("rejected") == zero,
                        "Grid culling recovery failed");
                viewX = 0;
                Require(frame("home") == direct, "Grid camera return failed");
                if (!isolated)
                {
                    Require(frame("off-full", all, false) == direct &&
                                frame("off-two", 2, false) == two &&
                                frame("off-one", 1, false) == one &&
                                frame("off-zero", 0, false) == zero &&
                                frame("off-restored", all, false) == direct &&
                                edits(false) == colors,
                            "Grid changed without observation");
                }
                Require(frame("direct-after", all, false, true) == direct, "Final Direct mismatch");
            };
            if (external)
            {
                auto session = Take(SceneSession::Create(device, sample.scene, shaders, kBytes));
                rg::ExecutionIds ids(sample.a.GetSceneId());
                try
                {
                    run(
                        [&](const char* name, uint32_t capacity = MixedSections::kSections,
                            bool observe = true, bool direct = false)
                        {
                            return SubmitPublicFrame(device, *session, ids, sample, script, root,
                                                     name, capacity, observe, direct);
                        });
                    Require(session->Close().canDestroy, "Public grid session busy");
                }
                catch (...)
                {
                    if (auto point = session->Close().settlement.pendingPoint)
                    {
                        Complete(device, *point, script);
                    }
                    static_cast<void>(session->Close());
                    throw;
                }
                continue;
            }
            CaptureFrames(device, shaders, probes, root, script,
                          isolated ? std::optional{marker} : std::nullopt, sample,
                          isolated ? "dynamic marker frame " : "dynamic frame ", run);
        }
    }
}
