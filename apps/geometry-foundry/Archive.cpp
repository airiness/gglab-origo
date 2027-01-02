#include "Archive.h"

#include <origo/app/GraphCapture.h>
#include <origo/capture/Package.h>
#include <origo/core/Require.h>

#include <algorithm>
#include <bit>
#include <fstream>
#include <set>

namespace origo::foundry
{
    namespace
    {
        using namespace capture;
        using core::Require;

        template <typename T> auto Bits(const T& value)
        {
            return std::bit_cast<std::array<uint32_t, sizeof(T) / sizeof(float)>>(value);
        }

        template <typename Tag> ObjectKey Key(render::SceneObjectId<Tag> id)
        {
            return {id.GetSlot(), id.GetGeneration()};
        }

        std::optional<ObjectKey> Key(const std::optional<render::MaterialId>& id)
        {
            return id ? std::optional(Key(*id)) : std::nullopt;
        }

        SectionBinding Binding(const render::SceneSectionBinding& b)
        {
            return {Key(b.target.instance), b.target.sectionIndex,   Key(b.geometry),
                    Key(b.defaultMaterial), Key(b.overrideMaterial), Key(b.effectiveMaterial)};
        }

        SectionInputs Project(const render::SceneBindingInputs& input)
        {
            SectionInputs result{Binding(input.binding),
                                 input.mapSlot,
                                 input.firstTriangle,
                                 input.triangleCount,
                                 input.indices,
                                 Bits(input.position),
                                 Bits(input.objectToWorld),
                                 Bits(input.linearRgba),
                                 input.rasterEnabled,
                                 {}};
            if (const auto& u = input.upload)
            {
                result.upload = MapUpload{
                    u->revision, u->slot, {u->materialSlot, u->materialGeneration}, u->sizeBytes};
            }
            return result;
        }

        SnapshotReader Freeze(EvidenceIndex& index, GraphId primary, WorkRange range)
        {
            const auto held = index.Hold(primary, range);
            Require(bool(held), "Cannot retain submission");
            auto reader = index.Freeze(held.key);
            Require(index.Release(held.key) && reader, "Cannot freeze submission");
            return reader;
        }

        constexpr size_t kMaxViews = 8;
        constexpr uint32_t kSlice = 1024; // execution-snapshot item limit per package.
        constexpr size_t kMegabyte = 1024 * 1024;
    }

    Json ReadFinding(const fs::path& root, const Json& grant)
    {
        const auto& selection = grant.at("selection");
        const auto dir = root / "reports" /
                         ("origo-report-" + selection.at("primary").at("run").get<std::string>() +
                          "-" + selection.at("revision").get<std::string>());
        const auto path = dir / "report.json";
        Require(fs::is_directory(fs::symlink_status(dir.parent_path())) &&
                    fs::is_directory(fs::symlink_status(dir)) &&
                    fs::is_regular_file(fs::symlink_status(path)) && fs::hard_link_count(path) == 1,
                "Missing or linked report");
        constexpr size_t kReportBytes = 16 * 1024;
        const auto size = fs::file_size(path);
        Require(size && size <= kReportBytes, "Invalid report size");
        std::string bytes(static_cast<size_t>(size), '\0');
        std::ifstream input(path, std::ios::binary);
        Require(input.read(bytes.data(), static_cast<std::streamsize>(size)) &&
                    input.peek() == std::char_traits<char>::eof() && bytes.find('\0') == bytes.npos,
                "Invalid report file");
        std::vector<std::set<std::string>> keys;
        const auto doc = Json::parse(
            bytes,
            [&](int depth, Json::parse_event_t event, Json& node)
            {
                // The deepest field is selection.section.instance.generation.
                Require(depth <= 4, "Invalid report depth");
                if (event == Json::parse_event_t::object_start)
                    keys.emplace_back();
                else if (event == Json::parse_event_t::object_end)
                    keys.pop_back();
                else if (event == Json::parse_event_t::key)
                    Require(keys.back().insert(node.get<std::string>()).second, "Duplicate field");
                return true;
            });
        Require(doc.size() == 8 && doc.at("schema") == "origo.investigation/1" &&
                    doc.at("selection").dump() == selection.dump(),
                "Wrong report selection");

        // ReadPackage verifies the execution bytes, format and evidence references.
        // The manifest digest was pinned when this exact selection was frozen.
        const auto package = capture::ReadPackage(dir / "evidence");
        const auto& evidence = package.evidence.at(0);
        const auto& snapshot = std::get<capture::ArchivedExecution>(evidence.description);
        const Json source{{"packageId", package.id},
                          {"profile", package.profile},
                          {"manifestSha256", package.manifestSha256},
                          {"evidenceId", evidence.id},
                          {"cutoff", std::to_string(package.cutoff.value)},
                          {"cutoffDomain", package.cutoff.domain}};
        Require(doc.at("source").dump() == source.dump() &&
                    source.at("manifestSha256") == grant.at("manifestSha256") &&
                    source.at("cutoff") == grant.at("cutoff") && snapshot.scene &&
                    snapshot.scene->section && snapshot.row.submission.output &&
                    (selection.at("revision") == "1" ||
                     snapshot.row.submission.work == Delivery::Available),
                "Report does not match the frozen execution");
        constexpr size_t kFieldBytes = 1024;
        for (const auto* name : {"author", "ruleVersion", "finding", "limits", "nextExperiment"})
        {
            const auto value = doc.at(name).get<std::string>();
            Require(
                value.size() <= kFieldBytes && value.find_first_not_of(' ') != value.npos &&
                    std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; }),
                "Invalid report text");
        }
        return doc;
    }

    namespace
    {
        Json MeshReads(const rg::GraphSnapshot& graph, rg::ResourceIndex slot,
                       const rg::ContentSource& source)
        {
            Json reads = Json::array();
            for (size_t pass = 0; pass < graph.passes.size(); ++pass)
            {
                const auto& accesses = graph.passes[pass].accesses;
                for (size_t index = 0; index < accesses.size(); ++index)
                {
                    const auto& access = accesses[index];
                    if (access.input.resource != slot || access.mode != rg::AccessMode::Read)
                    {
                        continue;
                    }
                    Require(access.input.version == source.version && access.ranges.size() == 1 &&
                                access.ranges.front() == source.range &&
                                access.sources.size() == 1 &&
                                access.sources.front().producer == source.producer &&
                                access.sources.front().version == source.version &&
                                access.sources.front().range == source.range &&
                                !access.sources.front().importedRevision,
                            "Invalid Mesh graph read");
                    Json read{{"pass", pass}};
                    if (access.use == rg::AccessUse{rg::Usage::IndirectArgument})
                    {
                        read["usage"] = "indirect-argument";
                        read["access"] = index;
                    }
                    else
                    {
                        constexpr rg::AccessUse mesh{rg::Usage::ShaderResource,
                                                     rhi::PipelineStage::MeshShader};
                        constexpr rg::AccessUse fragment{rg::Usage::ShaderResource,
                                                         rhi::PipelineStage::FragmentShader};
                        Require(access.use == mesh || access.use == fragment,
                                "Invalid Mesh graph usage");
                        read["usage"] = access.use == mesh ? "mesh-srv" : "fragment-srv";
                    }
                    reads.push_back(std::move(read));
                }
            }
            return reads;
        }

        // Walk the graph independently of the command stream. The resource table position
        // identifies a slot even if both command projections name the same wrong buffer.
        Json MeshResources(const rg::GraphSnapshot& graph, const Json& origin, uint64_t point)
        {
            Json names = Json::array();
            Json buffers = Json::object();
            for (size_t slot = 0; slot < graph.resources.size(); ++slot)
            {
                const auto& resource = graph.resources[slot];
                names.push_back(resource.name);
                const bool indirect = resource.name == "Mesh arguments";
                if (!indirect && resource.name != "Mesh draw header")
                {
                    continue;
                }
                const auto& desc = std::get<rhi::BufferDesc>(resource.spec);
                const auto usage =
                    rhi::BufferUsage::ShaderReadWrite |
                    (indirect ? rhi::BufferUsage::IndirectArgument : rhi::BufferUsage::ShaderRead);
                const auto& contents = graph.finalContents.at(slot);
                Require(!buffers.contains(resource.name) &&
                            resource.origin == rg::ResourceOrigin::Transient &&
                            desc.memoryUsage == rhi::MemoryUsage::GpuOnly && desc.usage == usage &&
                            contents.size() == 1 && contents.front().producer &&
                            !contents.front().importedRevision,
                        "Invalid Mesh graph buffer");
                const auto& source = contents.front();
                const auto range = std::get<rhi::BufferRange>(source.range);
                buffers[resource.name] = {{"resource", slot},
                                          {"sizeBytes", desc.sizeBytes},
                                          {"usage", indirect ? "uav-indirect" : "uav-srv"},
                                          {"producer", *source.producer},
                                          {"version", source.version},
                                          {"range", {range.offsetBytes, range.sizeBytes}},
                                          {"reads", MeshReads(graph, slot, source)}};
            }
            return {{"origin", origin},
                    {"point", point},
                    {"names", std::move(names)},
                    {"buffers", std::move(buffers)}};
        }

        Json MeshArguments(const rg::GraphSnapshot& graph, const rg::RecordedCommand& command,
                           const rg::RecordedMeshDraw& draw)
        {
            const auto& pass = graph.passes.at(command.pass);
            const auto& input = pass.accesses.at(draw.argumentAccess);
            const auto& resource = graph.resources.at(input.input.resource);
            const auto& buffer = std::get<rhi::BufferDesc>(resource.spec);
            constexpr rhi::BufferRange kRecord{0, sizeof(rhi::MeshIndirectRecord)};
            const std::vector<rg::ResourceRange> ranges{kRecord};
            constexpr auto usage =
                rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::IndirectArgument;
            Require(buffer.usage == usage && pass.name == "Mesh visibility" &&
                        resource.name == "Mesh arguments" &&
                        buffer.memoryUsage == rhi::MemoryUsage::GpuOnly &&
                        buffer.sizeBytes == kRecord.sizeBytes && draw.bytes == kRecord &&
                        std::ranges::count(command.accesses, draw.argumentAccess) == 1 &&
                        input.use == rg::AccessUse{rg::Usage::IndirectArgument} &&
                        input.mode == rg::AccessMode::Read && !input.output &&
                        input.ranges == ranges && input.sources.size() == 1,
                    "Invalid Mesh argument access");
            const auto& source = input.sources.front();
            Require(source.producer && !source.importedRevision &&
                        source.version == input.input.version && source.range == ranges.front(),
                    "Invalid Mesh argument origin");
            const auto& writer = graph.passes.at(*source.producer);
            Require(writer.name == "Finalize mesh draw" && *source.producer < command.pass &&
                        writer.kind == rg::PassKind::Compute &&
                        std::ranges::count_if(
                            writer.accesses,
                            [&](const auto& access)
                            {
                                return access.output == input.input && access.ranges == ranges &&
                                       access.mode == rg::AccessMode::Write &&
                                       access.coverage == rg::WriteCoverage::FullOverwrite &&
                                       access.use ==
                                           rg::AccessUse{rg::Usage::StructuredUav,
                                                         rhi::PipelineStage::ComputeShader};
                            }) == 1,
                    "Mesh arguments were not produced by the finalizer");
            return {{"kind", "mesh-indirect"},
                    {"name", command.name},
                    {"access", draw.argumentAccess},
                    {"resource", input.input.resource},
                    {"version", input.input.version},
                    {"producer", *source.producer},
                    {"offsetBytes", draw.bytes.offsetBytes},
                    {"sizeBytes", draw.bytes.sizeBytes}};
        }
    }

    Json WorkPasses(const render::ScenePublishReceipt& pub, const rg::ExecutionResult* mesh)
    {
        const auto* proof = std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
            &pub.graphDiagnostics);
        if (!proof || !*proof || !(**proof).run.point)
        {
            return nullptr;
        }
        const auto& [graph, run, barriers] = **proof;
        Require(graph.schemaVersion == 3 && run.schemaVersion == 5 &&
                    run.point->GetValue() == pub.point.GetValue(),
                "Unsupported or mismatched Work diagnostics");
        Json passes = Json::array();
        size_t next = 0;
        for (auto id : run.passes)
        {
            const auto& pass = graph.passes.at(id);
            const bool graphics = pass.kind == rg::PassKind::Graphics;
            const bool copy = pass.kind == rg::PassKind::Copy;
            Json commands = Json::array();
            while (next < run.commands.size() && run.commands[next].pass == id)
            {
                const auto& command = run.commands[next++];
                if (const auto* groups = std::get_if<std::array<uint32_t, 3>>(&command.arguments))
                {
                    Require(pass.kind == rg::PassKind::Compute, "Unexpected Work dispatch");
                    if (mesh)
                    {
                        commands.push_back(
                            {{"kind", "dispatch"}, {"name", command.name}, {"groups", *groups}});
                    }
                    else
                    {
                        commands.push_back({command.name, *groups});
                    }
                }
                else if (const auto* draw = std::get_if<rg::RecordedMeshDraw>(&command.arguments))
                {
                    Require(graphics && mesh, "Unexpected Mesh command");
                    commands.push_back(MeshArguments(graph, command, *draw));
                }
                else if (mesh)
                {
                    Require(graphics, "Unexpected graphics command");
                    const auto& args = std::get<rhi::DrawArguments>(command.arguments);
                    commands.push_back({{"kind", "draw"},
                                        {"name", command.name},
                                        {"vertices", {args.firstVertex, args.vertexCount}},
                                        {"instances", {args.firstInstance, args.instanceCount}}});
                }
            }
            if (mesh)
            {
                Json row{{"index", id},
                         {"name", pass.name},
                         {"kind", graphics ? "graphics"
                                  : copy   ? "copy"
                                           : "compute"},
                         {"commands", std::move(commands)}};
                if (pass.name == "Finalize mesh draw")
                {
                    for (const auto& access : pass.accesses)
                    {
                        if (access.output &&
                            graph.resources.at(access.output->resource).name == "Mesh arguments")
                        {
                            row["arguments"] = {access.output->resource, access.output->version};
                        }
                    }
                }
                passes.push_back(std::move(row));
            }
            else if (!graphics)
            {
                passes.push_back({{"index", id},
                                  {"name", pass.name},
                                  {"copy", copy},
                                  {"dispatches", std::move(commands)}});
            }
        }
        Require(next == run.commands.size(), "Unmatched Work commands");
        Json result{{"point", run.point->GetValue()}, {"passes", std::move(passes)}};
        if (mesh)
        {
            Require(mesh->status == rg::ExecutionStatus::Submitted &&
                        mesh->point == run.point->GetValue(),
                    "Unmatched Mesh submission");
            const auto& key = mesh->key;
            result["schemaVersion"] = 2;
            result["origin"] = {{"execution", {key.run, key.operation, key.graph, key.submission}},
                                {"publication", {pub.sceneId, pub.sequence, pub.revision}}};
            result["meshResources"] = MeshResources(graph, result.at("origin"), mesh->point);
        }
        return result;
    }

    // The snapshot carries one selected check. Keep the original, unsorted
    // decoder arrays too, including the fixed reference on the zero-capacity path.
    Json WorkEvidence(const render::GeometryWorkResult& work)
    {
        const auto& pub = work.publication;
        Json result{
            {"publication", {pub.sceneId, pub.sequence, pub.revision, pub.point.GetValue()}},
            {"detailed", work.request.inspection == render::GeometryWorkInspection::Detailed},
            {"culling", work.request.frustumCulling},
            {"mapCapacity", work.materialMapCapacity},
            {"capacity", work.capacity}};
        auto* statistics = std::get_if<render::GeometryWorkStatistics>(&work.value);
        if (const auto* data = std::get_if<render::GeometryWorkDetails>(&work.value))
        {
            statistics = &data->statistics;
            const auto items = [](const auto& values)
            {
                Json rows = Json::array();
                for (const auto& item : values)
                {
                    rows.push_back({item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                                    item.geometryGeneration});
                }
                return rows;
            };
            result["fixed"] = items(data->fixed);
            result["list"] = items(data->list);
            auto& checks = result["checks"] = Json::array();
            for (const auto& c : data->checks)
            {
                checks.push_back({{"instance", {c.instanceSlot, c.instanceGeneration}},
                                  {"geometry", {c.geometrySlot, c.geometryGeneration}},
                                  {"section", c.sectionIndex},
                                  {"map", c.mapSlot},
                                  {"material", {c.materialSlot, c.materialGeneration}},
                                  {"range", {c.firstTriangle, c.triangleCount}},
                                  {"indices", {c.index0, c.index1, c.index2}},
                                  {"status", c.status},
                                  {"local", Bits(c.localPosition)},
                                  {"world", Bits(c.worldPosition)}});
            }
        }
        if (statistics)
        {
            const auto& s = *statistics;
            result["statistics"] = {{"sequence", s.observedSequence},
                                    {"tested", s.testedInstances},
                                    {"passed", s.passedInstances},
                                    {"requested", s.requestedCount},
                                    {"effective", s.effectiveCount},
                                    {"dropped", s.droppedCount},
                                    {"overflow", s.overflow},
                                    {"invalidInputs", s.invalidInputs},
                                    {"numericFallbacks", s.numericFallbacks},
                                    {"invalidWorkItems", s.invalidWorkItems}};
        }
        return result;
    }

    Archive::Archive(uint64_t run, size_t items, uint64_t earlySequence)
        : m_Index(run,
                  {kMaxViews, 4 * kMaxViews, 64 * 1024, kMaxViews, items,
                   kMaxViews * items * sizeof(WorkItem), kMaxViews * sizeof(SceneEvidence)},
                  {1, 2, 2, kSlice, kMegabyte}),
          m_EarlySequence(earlySequence)
    {
    }

    void Archive::Add(const rhi::Queue& queue, const render::SceneViewReceipt& frame,
                      const rg::ExecutionObservation& observation,
                      const std::optional<render::SceneOverrideEdit>& edit)
    {
        const auto& pub = frame.publication;
        const auto primary = app::CaptureGraph(queue, pub.point, observation, nullptr).value();
        Submission row{primary, frame.color.GetContentRevision(),
                       Publication{pub.sceneId, pub.sequence, pub.revision}};
        if (frame.geometryWorkStatus == render::GeometryWorkObservationStatus::Submitted)
        {
            row.work = Delivery::Pending;
        }
        else if (frame.geometryWorkStatus == render::GeometryWorkObservationStatus::BudgetFull)
        {
            row.work = Delivery::BudgetFull;
        }
        SceneEvidence scene{primary.id, *row.publication, pub.uploadCounts, pub.uploadBytes};
        if (auto* sample =
                std::get_if<std::shared_ptr<const render::SceneBindingInputs>>(&pub.bindingInputs))
        {
            const auto& input = **sample;
            Require(input.sequence == pub.sequence && input.revision == pub.revision &&
                        input.binding.target.instance.GetSceneId() == pub.sceneId,
                    "Wrong binding origin");
            scene.inputs = Delivery::Available;
            scene.section = Project(input);
            if (edit)
            {
                scene.edit = OverrideEdit{edit->revision, Key(edit->previousOverride),
                                          Binding(edit->binding)};
            }
        }
        else if (std::holds_alternative<render::SceneErrorKind>(pub.bindingInputs))
        {
            scene.inputs = Delivery::Failed;
        }
        Require(m_Index.Append(row, &scene) && m_Views.emplace(pub.sequence, row).second,
                "Cannot index view");
        if (!m_Early && row.work == Delivery::Pending &&
            (!m_EarlySequence || pub.sequence == m_EarlySequence))
        {
            m_Early = Freeze(m_Index, primary.id, {});
        }
    }

    void Archive::Deliver(const render::GeometryWorkResult& work)
    {
        const auto& pub = work.publication;
        auto& row = m_Views.at(pub.sequence);
        const auto* data = std::get_if<render::GeometryWorkDetails>(&work.value);
        const Publication origin{pub.sceneId, pub.sequence, pub.revision};
        if (!data)
        {
            Require(row.DeliverWork(origin, pub.point.GetValue(), {}) && m_Index.Update(row),
                    "Wrong failure origin");
            return;
        }
        const auto& s = data->statistics;
        Require(s.observedSequence == pub.sequence &&
                    row.DeliverWork(origin, pub.point.GetValue(),
                                    WorkCounts{s.requestedCount, s.effectiveCount}),
                "Wrong Work origin");
        SceneResults results;
        results.counts =
            Words{s.testedInstances, s.passedInstances, s.requestedCount, s.invalidInputs};
        std::vector<WorkItem> list;
        const auto* scene = m_Index.Scene(row.primary.id);
        for (uint32_t i = 0; i < s.effectiveCount; ++i)
        {
            const auto& item = data->list.at(i);
            list.push_back({item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                            item.geometryGeneration});
            const auto& check = data->checks.at(i);
            if (scene && scene->section &&
                check.instanceSlot == scene->section->binding.instance.slot &&
                check.sectionIndex == scene->section->binding.section)
            {
                Require(!results.check && check.status == render::GeometryWorkStatus::Success,
                        "Invalid consumption");
                results.check = SectionCheck{i,
                                             {check.instanceSlot, check.instanceGeneration},
                                             {check.geometrySlot, check.geometryGeneration},
                                             {check.materialSlot, check.materialGeneration},
                                             check.sectionIndex,
                                             check.mapSlot,
                                             check.firstTriangle,
                                             check.triangleCount,
                                             {check.index0, check.index1, check.index2},
                                             Bits(check.localPosition),
                                             Bits(check.worldPosition)};
            }
        }
        Require(m_Index.Update(row, list, &results), "Cannot deliver Work");
    }

    void Archive::Bind(const rhi::Queue& queue, rhi::SyncPoint point,
                       const rg::ExecutionObservation& output, uint64_t sequence, uint64_t producer,
                       uint64_t color, bool window)
    {
        auto& row = m_Views.at(sequence);
        const auto graph = app::CaptureGraph(queue, point, output, nullptr).value();
        Require(row.BindOutput(graph, producer, color, window) && m_Index.Update(row),
                "Wrong output producer");
    }

    void Archive::Present(uint64_t sequence, capture::Presentation result)
    {
        auto& row = m_Views.at(sequence);
        Require(row.output && row.Present(row.output->id, result) && m_Index.Update(row),
                "Missing presentation receipt");
    }

    void Archive::Save(const fs::path& directory)
    {
        if (m_Early)
        {
            StagedPackage::StageSnapshot(*m_Early, directory / "early").Publish();
        }
        for (const auto& [sequence, row] : m_Views)
        {
            const uint32_t count = row.counts ? row.counts->effective : 0;
            uint32_t first = 0;
            do
            {
                const auto reader =
                    Freeze(m_Index, row.primary.id, {first, std::min(kSlice, count - first)});
                const auto suffix = first ? "-" + std::to_string(first) : "";
                StagedPackage::StageSnapshot(
                    *reader, directory / ("view-" + std::to_string(sequence) + suffix))
                    .Publish();
                first += kSlice;
            } while (first < count);
        }
    }
}
