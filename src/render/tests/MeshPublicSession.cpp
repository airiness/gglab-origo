#include "MeshEvidence.h"

#include <origo/core/Bytes.h>

#include <fstream>
#include <sstream>

namespace origo::render::test::mesh
{
    namespace
    {
        // The publication and the consumer graph have separate execution identities.
        void WriteExecutionKey(std::ostream& out, const rg::ExecutionResult& execution,
                               uint64_t point, bool observe)
        {
            if (!observe)
            {
                Require(execution.status == rg::ExecutionStatus::None,
                        "Unexpected graph observation");
                out << "\t-\t-\t-\t-";
                return;
            }
            const auto& key = execution.key;
            Require(key.run && key.operation && key.graph && key.submission &&
                        execution.status == rg::ExecutionStatus::Submitted &&
                        execution.point == point,
                    "Invalid public execution receipt");
            out << '\t' << key.run << '\t' << key.operation << '\t' << key.graph << '\t'
                << key.submission;
        }

        // This is the one CPU section frozen by SubmitView, not a readback of scene tables.
        void SaveSection(const fs::path& path, const ScenePublishReceipt& pub)
        {
            const auto& sample =
                std::get<std::shared_ptr<const SceneBindingInputs>>(pub.bindingInputs);
            Require(sample != nullptr, "Missing public section sample");
            const auto& inputs = *sample;
            const auto& b = inputs.binding;
            Require(inputs.sequence == pub.sequence && inputs.revision == pub.revision &&
                        b.target.instance.GetSceneId() == pub.sceneId &&
                        b.geometry.GetSceneId() == pub.sceneId &&
                        b.effectiveMaterial.GetSceneId() == pub.sceneId,
                    "Foreign section sample");
            if (path.empty())
            {
                return;
            }
            std::ofstream out(path / "binding.tsv");
            out.exceptions(std::ios::badbit | std::ios::failbit);
            out << "scene\tsequence\trevision\tinstance\tinstanceGeneration\tsection"
                   "\tgeometry\tgeometryGeneration\tdefault\tdefaultGeneration"
                   "\toverride\toverrideGeneration\tmaterial\tmaterialGeneration"
                   "\tmapSlot\tfirst\tcount\ti0\ti1\ti2\tenabled\tr\tg\tb\ta\n";
            const auto id = [&](auto handle)
            { out << '\t' << handle.GetSlot() << '\t' << handle.GetGeneration(); };
            out << pub.sceneId << '\t' << inputs.sequence << '\t' << inputs.revision;
            id(b.target.instance);
            out << '\t' << b.target.sectionIndex;
            id(b.geometry);
            id(b.defaultMaterial);
            if (b.overrideMaterial)
            {
                id(*b.overrideMaterial);
            }
            else
            {
                out << "\t-\t-";
            }
            id(b.effectiveMaterial);
            const auto& color = inputs.linearRgba;
            out << '\t' << inputs.mapSlot << '\t' << inputs.firstTriangle << '\t'
                << inputs.triangleCount;
            for (const auto i : inputs.indices)
            {
                out << '\t' << i;
            }
            out << '\t' << inputs.rasterEnabled << '\t' << color.r << '\t' << color.g << '\t'
                << color.b << '\t' << color.a << '\n';
            out.close();
            Save(path / "objectToWorld.bin", core::Bytes(inputs.objectToWorld));
        }

        std::vector<std::byte> Consume(rhi::Device& device, SceneSession& session,
                                       SceneViewReceipt& frame, rg::ExecutionObservation& output,
                                       bool observe, rhi::test::TestDevice* script,
                                       const fs::path& path, std::ostream& out)
        {
            constexpr rhi::TextureDesc target{kSide, kSide, rhi::TextureFormat::Rgba8Unorm,
                                              rhi::TextureUsage::ColorAttachment};
            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
            const auto texture = graph.CreateTexture("Linear output", target);
            const auto [write, source] = Take(session.AddCompositePass(
                graph, imports, callbacks, frame.color, {texture, {kSide, kSide}, target.format}));
            const auto producer = source.state.get().GetLastUse();
            auto& queue = device.GetGraphicsQueue();
            const auto& pub = frame.publication;
            const auto plan = Take(graph.Compile());
            const auto& initial = plan.GetResources()[source.resource].initial;
            const rg::ResourceRange full = rg::TextureRange{};
            const auto revision = frame.color.GetContentRevision();
            Require(producer && queue.Owns(*producer) &&
                        producer->GetValue() == pub.point.GetValue() &&
                        initial == source.state.get().GetSnapshot() && initial.ranges.size() == 1 &&
                        initial.borrowedRange == full && initial.ranges.front().range == full &&
                        initial.ranges.front().contentRevision == revision && revision &&
                        initial.ranges.front().layout == rhi::ImageLayout::ShaderReadOnly,
                    "Wrong public color producer");

            // Only sample the host's output. Never request a capture from the public session.
            const std::array requests{
                rg::CaptureRequest{write.token, rg::PassBoundary::After, rg::TextureRange{}}};
            rg::TransientPool transient(device);
            rg::CapturePool pool(device, {1, 1024 * 1024});
            auto* trace = observe ? &output : nullptr;
            auto batch = Take(rg::RecordOffscreen(plan, device, imports, callbacks,
                                                  {.transients = &transient,
                                                   .capturePool = &pool,
                                                   .captures = requests,
                                                   .observation = trace,
                                                   .captureShaderInputs = observe}));
            if (const auto error = batch.GetRecordingError())
            {
                static_cast<void>(batch.Cancel());
                throw std::runtime_error(rhi::FormatError(*error));
            }
            auto result = batch.Submit(trace);
            if (!std::holds_alternative<rg::SubmittedGraph>(result) && batch.HasPendingList())
            {
                static_cast<void>(batch.Cancel());
            }
            auto submitted = Take(std::move(result));
            const auto point = submitted.point;
            Complete(device, point, script);
            const auto& run = batch.GetRunRecord();
            Require(queue.Owns(point) && point.GetValue() > producer->GetValue() && run.point &&
                        run.point->GetValue() == point.GetValue() && run.commands.size() == 1 &&
                        run.commands.front().accesses.size() == 2 && submitted.captures.size() == 1,
                    "Missing public output submission");
            const auto& command = run.commands.front();
            const auto& accesses = plan.GetPasses()[command.pass].accesses;
            const auto& attachment = accesses.at(command.accesses[0]);
            const auto& input = accesses.at(command.accesses[1]);
            const auto last = source.state.get().GetLastUse();
            Require(attachment.output &&
                        attachment.output->resource == texture.GetResourceIndex() &&
                        input.input.resource == source.resource &&
                        input.use.usage == rg::Usage::Sampled && input.sources.size() == 1 &&
                        input.sources[0].range == full &&
                        input.sources[0].importedRevision == revision && last &&
                        queue.Owns(*last) && last->GetValue() == point.GetValue(),
                    "Public lease not consumed");
            out << '\t' << revision << '\t' << producer->GetValue() << '\t' << point.GetValue()
                << '\t' << input.input.resource << '\t' << input.input.version << '\t'
                << *input.sources[0].importedRevision << '\t' << attachment.output->resource << '\t'
                << attachment.output->version;
            WriteExecutionKey(out, output.result, point.GetValue(), observe);
            // Composite has no named input layout. Its dependency comes from the recorded
            // command and import above. Never report pipeline constants as observed inputs.
            Require(run.inputStatus == (observe ? rg::ShaderInputStatus::Available
                                                : rg::ShaderInputStatus::NotRequested) &&
                        run.shaderInputs.empty(),
                    "Unexpected composite input record");
            auto& ticket = submitted.captures.front();
            Require(ticket.GetPoint() && ticket.GetPoint()->GetValue() == point.GetValue(),
                    "Foreign output ticket");
            if (script)
            {
                ticket.Discard();
                return {};
            }
            auto data = Take(ticket.Read());
            Require(data.point.GetValue() == point.GetValue() && data.extent &&
                        data.extent->width == kSide && data.extent->height == kSide &&
                        data.bytes.size() == kSide * kSide * 4,
                    "Wrong public readback");
            Save(path / "lease.rgba", data.bytes);
            return std::move(data.bytes);
        }
    }

    std::vector<std::byte> SubmitPublicFrame(rhi::Device& device, SceneSession& session,
                                             rg::ExecutionIds& ids, const MixedSections& sample,
                                             rhi::test::TestDevice* script, const fs::path& root,
                                             std::string_view name, uint32_t capacity, bool observe,
                                             bool direct)
    {
        const auto path = root.empty() ? fs::path{} : root / name;
        Require(path.empty() || fs::create_directory(path), "Reused public frame directory");
        SceneViewRequest request{.view = sample.view, .includeGraphDiagnostics = observe};
        if (!direct)
        {
            request.mesh.emplace().experimentalCapacity = capacity;
        }
        if (observe)
        {
            // The leading section distinguishes the swapped triplet. The middle one owns the edits.
            const bool first = name == "full" || name == "swap" || name == "original";
            request.bindingInputs = SceneSection{sample.a, first ? 0u : 1u};
        }
        SceneExecution execution{{ids, ids.Next()}};
        auto frame = Take(session.SubmitView(request, observe ? &execution : nullptr));
        const auto& pub = frame.publication;
        Complete(device, pub.point, script);
        Require(pub.sceneId == sample.a.GetSceneId() && device.GetGraphicsQueue().Owns(pub.point) &&
                    !pub.observationDiagnostic &&
                    frame.geometryWorkStatus == GeometryWorkObservationStatus::None &&
                    frame.workCapture.index() == 0 && frame.mesh.has_value() != direct &&
                    frame.raster.draws == (direct ? MixedSections::kSections : 0) &&
                    frame.raster.triangles == (direct ? 36u : 0u),
                "Wrong public grid receipt");
        if (frame.mesh)
        {
            const auto& mesh = *frame.mesh;
            Require(mesh.capacity == capacity && mesh.frustumCulling &&
                        mesh.mayTruncate == (capacity < MixedSections::kSections) &&
                        mesh.indirectDraws == uint32_t(capacity != 0),
                    "Public mesh command mismatch");
        }
        if (observe)
        {
            const auto& record =
                std::get<std::shared_ptr<const SceneGraphDiagnostics>>(pub.graphDiagnostics);
            Require(record != nullptr, "Missing public graph");
            const auto& diagnostics = *record;
            Require(diagnostics.run.point &&
                        diagnostics.run.point->GetValue() == pub.point.GetValue() &&
                        diagnostics.run.captures.empty(),
                    "Public graph mismatch");
            SaveSection(path, pub);
            CheckBindings(diagnostics, capacity, capacity ? MixedSections::kGroups : 0);
            if (!path.empty())
            {
                SavePublicGraph(path, diagnostics, pub, execution.graph.result.key.graph);
            }
        }
        else
        {
            Require(pub.graphDiagnostics.index() == 0 && pub.bindingInputs.index() == 0,
                    "Unexpected public diagnostics");
        }
        std::ostringstream row;
        row << pub.sceneId << '\t' << pub.sequence << '\t' << pub.revision << '\t'
            << pub.point.GetValue() << '\t' << (frame.mesh ? "mesh" : "direct") << '\t'
            << frame.raster.draws << '\t' << frame.raster.triangles;
        if (frame.mesh)
        {
            row << '\t' << frame.mesh->capacity << '\t' << frame.mesh->frustumCulling << '\t'
                << frame.mesh->mayTruncate << '\t' << frame.mesh->indirectDraws;
        }
        else
        {
            row << "\t-\t-\t-\t-";
        }
        row << '\t' << observe;
        WriteExecutionKey(row, execution.graph.result, pub.point.GetValue(), observe);
        rg::ExecutionObservation output{ids, ids.Next()};
        auto pixels = Consume(device, session, frame, output, observe, script, path, row);
        if (!path.empty())
        {
            Save(path / "worldToView.bin", core::Bytes(request.view.worldToView));
            std::ofstream out(path / "receipt.tsv");
            out.exceptions(std::ios::badbit | std::ios::failbit);
            out << "scene\tsequence\trevision\tpoint\tpath\tdirect\ttriangles"
                   "\tcapacity\tculling\tmayTruncate\tindirect\tobserved"
                   "\trun\toperation\tgraph\tsubmission\tcontentRevision\tproducer\toutputPoint"
                   "\tsource\tsourceVersion\timportRevision\ttarget\ttargetVersion"
                   "\toutputRun\toutputOperation\toutputGraph\toutputSubmission\n"
                << row.str() << '\n';
            out.close();
        }
        std::cout << "session frame " << name << " " << row.str() << '\n';
        static_cast<void>(session.Poll());
        return pixels;
    }
}
