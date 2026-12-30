#include "Storm.h"

#include <algorithm>
#include <bit>

namespace origo::foundry
{
    namespace
    {
        constexpr uint32_t kShower = 32;
        constexpr Tick kContact = 35;

        // Use the same emitter and tick integrator as free recording. Subsequent
        // births are separate targets, after the preceding removal has settled.
        Recording Rain(bool shower, std::vector<Tick>& targets)
        {
            const uint32_t moving = shower ? kShower : 1;
            LiveRecording live({60, moving + 1, 0, moving + 1});
            Payload cube;
            cube.origin = {-1, 2, -4};
            cube.randomYaw = false;
            cube.size = 1;
            cube.radius = .5;
            cube.gravity = 0;
            live.Commit({0, cube});
            live.Commit({0, Burst{1}});
            for (unsigned wave = 0; wave < (shower ? 2u : 1u); ++wave)
            {
                auto b = cube;
                b.gravity = 9.81;
                b.velocity = {12, 0, 0};
                for (uint32_t i = 0; i < moving; ++i)
                {
                    b.origin.x = 1 + static_cast<double>(i) / moving;
                    if (shower)
                        b.origin.y = 2 - .25 * (i % 5);
                    live.Commit({0, b});
                    live.Commit({0, Burst{1}});
                }
                const Tick start = live.GetWorld().tick;
                targets.insert(targets.end(), {start + 1, start + 25, start + kContact});
                for (Tick i = 0; i < kContact; ++i)
                    live.Step();
            }
            cube.origin.x = 1;
            live.Commit({0, cube});
            live.Commit({0, Burst{1}});
            live.Step();
            targets.push_back(live.GetWorld().tick);
            return live.Stop();
        }

        template <typename T> auto Words(const T& v)
        {
            return std::bit_cast<std::array<uint32_t, sizeof(T) / 4>>(v);
        }

        Json Execution(const rendergraph::ExecutionObservation& receipt, uint64_t point)
        {
            const auto& r = receipt.result;
            Require(r.status == rendergraph::ExecutionStatus::Submitted && r.point == point &&
                        r.key.operation == receipt.operation,
                    "Wrong execution receipt");
            return {{"operation", r.key.operation},
                    {"graph", r.key.graph},
                    {"submission", r.key.submission},
                    {"point", point}};
        }

        std::string Read(const fs::path& path)
        {
            std::ifstream f(path, std::ios::binary);
            Require(f.good(), "Missing investigation file");
            return {std::istreambuf_iterator<char>(f), {}};
        }
    }

    Study::Study(Storm& storm, std::string& source, std::string& schedule)
        : m_Ids(storm.run), m_Observe(storm.options.observe)
    {
        auto& options = storm.options;
        auto recording = Rain(options.rain, storm.targets);
        m_Maps = recording.GetStart().capacity * kFaces;
        storm.planned = storm.targets.size();
        std::ostringstream stream;
        Save(stream, recording);
        source = stream.str();
        if (!options.replay.empty())
        {
            std::ifstream f(options.replay);
            auto input = Load(f);
            std::ostringstream candidate;
            Save(candidate, input);
            Require(candidate.str() == source, "Wrong Constant Effective Work events");
            const auto companion = fs::path(options.replay).concat(".views");
            if (fs::exists(companion))
            {
                const auto original = Json::parse(Read(companion));
                Require((original.at("schema") == "foundry.constant-work/1" ||
                         original.at("schema") == "foundry.constant-work/2") &&
                            original.at("recording") == source &&
                            original.at("ticks").dump() == Json(storm.targets).dump() &&
                            original.at("rain") == options.rain &&
                            original.at("maps").dump() == std::to_string(m_Maps) &&
                            original.at("section").dump() == std::to_string(kSection),
                        "Incompatible investigation schedule");
            }
            recording = std::move(input);
        }
        storm.replay.emplace(std::move(recording));
        if (options.rain)
            options.budget =
                std::max<uint64_t>(options.budget, 2 * (48 + 16 * m_Maps + 112 * kMaps));
        const uint64_t bytes = 48 + 16 * m_Maps + 112 * options.capacity;
        Require(!m_Observe || options.allowGap || 2 * bytes <= options.budget,
                "Detailed pair exceeds budget before Poll. Raise --work-budget or use --allow-gap");
        if (options.output.empty())
            options.output = fs::path("Foundry") / ("work-" + std::to_string(storm.run));
        bool capture = false;
#if ORIGO_FOUNDRY_CAPTURE
        if (m_Observe)
        {
            m_Archive.emplace(storm.run, options.capacity, options.afterRemoval ? 2 : 1);
            capture = true;
        }
#endif
        Require(!options.share || capture, "Sharing needs Capture and observations");
        schedule = Json{
            {"schema", "foundry.constant-work/2"},
            {"ticks", storm.targets},
            {"rain", options.rain},
            {"maps", m_Maps},
            {"capacity", options.capacity},
            {"bytes", options.budget},
            {"allowGap", options.allowGap},
            {"collectAfterRemoval", options.afterRemoval},
            {"observe", m_Observe},
            {"capture", capture},
            {"section", kSection},
            {"recording",
             source}}.dump();
    }

    void Study::Prepare(Storm& storm, render::SceneSession& session,
                        render::SceneViewRequest& request)
    {
        auto& view = request.view;
        view.worldToView = glm::mat4{1};
        view.worldToView[0][0] = static_cast<float>(view.extent.width) / view.extent.height;
        view.verticalFovRadians = glm::radians(90.f);
        view.nearPlaneMeters = 1;
        view.directionalLight.reset();
        const auto& active = storm.stage->active;
        // Follow the original slot, never an ordinal in the live population.
        if (!m_Original)
            m_Original = active.at(2).instance;
        Require(m_Original->GetSceneId() == session.GetState().sceneId, "Changed study scene");
        const auto owner = std::ranges::find_if(
            active, [&](const auto& entry)
            { return entry.second.instance.GetSlot() == m_Original->GetSlot(); });
        // The resident is only context when the slot is vacant.
        m_Focus.object = owner == active.end() ? active.begin()->first : owner->first;
        m_Focus.section = kSection;
        m_Focus.capacity = storm.options.capacity;
        if (!m_Observe)
            return;
        request.bindingInputs = render::SceneSection{active.at(m_Focus.object).instance, kSection};
        request.geometryWork = render::GeometryWorkRequest{render::GeometryWorkInspection::Detailed,
                                                           true, storm.options.capacity};
#if ORIGO_FOUNDRY_CAPTURE
        request.includeGraphDiagnostics = true;
#endif
        const auto admission = session.InspectGeometryWork(view, *request.geometryWork);
        Require(admission.requiredBytes.has_value(), "Detailed unavailable");
        m_Bytes = *admission.requiredBytes;
        m_Outstanding = admission.outstandingBytes;
    }

    render::SceneExecution* Study::Primary()
    {
        if (!m_Observe)
            return nullptr;
        m_Primary.graph.operation = m_Ids.Next();
        return &m_Primary;
    }

    rendergraph::ExecutionObservation* Study::Output()
    {
        m_Output.operation = m_Primary.graph.operation;
        return m_Observe ? &m_Output : nullptr;
    }

    Json Study::Record(Storm& storm, const rhi::Queue& queue, const render::SceneViewReceipt& frame)
    {
        const auto& pub = frame.publication;
        auto& sample = m_History.emplace_back(
            WorkSample{m_Focus, pub.sequence, pub.point.GetValue(), pub.revision, m_Bytes,
                       m_Outstanding, frame.geometryWorkStatus});
        Json row{{"object", m_Focus.object},
                 {"tick", storm.State().tick},
                 {"live", storm.State().active.size()},
                 {"required", m_Bytes},
                 {"outstanding", m_Outstanding},
                 {"objects", Json::array()},
                 {"slotOwner", nullptr}};
        const auto instance = storm.stage->active.at(m_Focus.object).instance;
        Require(instance.GetSceneId() == pub.sceneId && m_Original->GetSceneId() == pub.sceneId,
                "Mismatched study slot");
        if (instance.GetSlot() == m_Original->GetSlot())
        {
            row["slotOwner"] = {{"object", m_Focus.object},
                                {"instance", {instance.GetSlot(), instance.GetGeneration()}}};
            if (!m_Successor && instance.GetGeneration() > m_Original->GetGeneration())
                m_Successor = m_Rows.size();
        }
        for (const auto& [id, binding] : storm.stage->active)
        {
            const auto& object = *storm.State().Find(id);
            row["objects"].push_back(
                {{"id", id},
                 {"birth", object.birth},
                 {"candidate", {object.key.emitter, object.key.emission, object.key.ordinal}},
                 {"instance", {binding.instance.GetSlot(), binding.instance.GetGeneration()}},
                 {"geometry", {binding.geometry.GetSlot(), binding.geometry.GetGeneration()}},
                 {"first", binding.first},
                 {"transform", Words(binding.transform)}});
        }
        if (m_Observe)
        {
            row["primary"] = Execution(m_Primary.graph, sample.point);
            const auto& inputs =
                *std::get<std::shared_ptr<const render::SceneBindingInputs>>(pub.bindingInputs);
            Require(inputs.sequence == pub.sequence && inputs.revision == pub.revision &&
                        inputs.binding.target.instance ==
                            storm.stage->active.at(m_Focus.object).instance &&
                        inputs.binding.target.sectionIndex == kSection,
                    "Wrong original binding");
            sample.inputs = inputs;
            row["binding"] = SectionProof(inputs);
#if ORIGO_FOUNDRY_CAPTURE
            m_Archive->Add(queue, frame, m_Primary.graph, {});
            row["execution"] = WorkPasses(pub);
#else
            (void)queue;
#endif
        }
        m_Rows.push_back(row);
        return row;
    }

    void Study::Bind(Storm& storm, const rhi::Queue& queue, const render::SceneViewReceipt& frame)
    {
        if (!m_Observe)
            return;
        const auto producer = frame.publication.point.GetValue();
        const auto color = frame.color.GetContentRevision();
        auto& row = m_Rows.back();
        row["output"] = Execution(m_Output, storm.outputPoint->GetValue());
        storm.Log({{"linked", storm.sequence},
                   {"graph", row["output"]},
                   {"color", color},
                   {"producer", producer}});
#if ORIGO_FOUNDRY_CAPTURE
        m_Archive->Bind(queue, *storm.outputPoint, m_Output, storm.sequence, producer, color, true);
#else
        (void)queue;
#endif
    }

    void Study::Present(uint64_t sequence, rhi::PresentStatus status)
    {
#if ORIGO_FOUNDRY_CAPTURE
        using capture::Presentation;
        if (m_Archive)
            m_Archive->Present(
                sequence, status == rhi::PresentStatus::Presented    ? Presentation::Presented
                          : status == rhi::PresentStatus::Suboptimal ? Presentation::Suboptimal
                                                                     : Presentation::OutOfDate);
#else
        (void)sequence;
        (void)status;
#endif
    }

    void Study::Deliver(Storm& storm, const render::GeometryWorkResult& work, bool closing)
    {
        const auto& pub = work.publication;
        auto& sample = m_History.at(pub.sequence - 1);
        Require(!sample.delivered && sample.point == pub.point.GetValue() &&
                    sample.revision == pub.revision &&
                    sample.status == render::GeometryWorkObservationStatus::Submitted &&
                    work.materialMapCapacity == m_Maps && work.capacity == sample.plan.capacity &&
                    work.request.frustumCulling &&
                    work.request.inspection == render::GeometryWorkInspection::Detailed,
                "Mismatched delayed observation");
#if ORIGO_FOUNDRY_CAPTURE
        m_Archive->Deliver(work);
#endif
        sample.delivered = storm.sequence;
        if (const auto* detail = std::get_if<render::GeometryWorkDetails>(&work.value))
        {
            sample.stats = detail->statistics;
            sample.details = *detail;
            const auto& input = sample.inputs->binding;
            const render::GeometryWorkItem wanted{input.target.instance.GetSlot(), kSection,
                                                  input.target.instance.GetGeneration(),
                                                  input.geometry.GetGeneration()};
            for (uint32_t i = 0; i < sample.stats->effectiveCount; ++i)
                if (detail->list.at(i) == wanted)
                    sample.selected = i;
        }
        else
        {
            ++storm.absentWork;
            sample.error = "Detailed delivery failed";
        }
        auto result = WorkEvidence(work, sample);
        result["run"] = storm.run;
        result["clip"] = Words(work.worldToClip);
        result["view"] = Words(work.view.worldToView);
        storm.Log({{"work", sample.sequence},
                   {"after", storm.sequence},
                   {"closing", closing},
                   {"selected", sample.selected ? Json(*sample.selected) : Json(nullptr)},
                   {"result", result}});
    }

    void Study::Seal(Storm& storm)
    {
        if (sealed)
            return;
        Require(storm.sequence == storm.planned, "Incomplete study");
        m_Cursor = m_History.size() - 1;
#if ORIGO_FOUNDRY_CAPTURE
        if (m_Archive)
        {
            const auto root = storm.options.output;
            m_Archive->Save(root);
            const auto freeze = [&](size_t index, const char* name, const char* revision)
            {
                const auto view = root / ("view-" + std::to_string(index + 1));
                auto manifest = Read(view / "manifest.json");
                const auto doc = Json::parse(Read(view / "execution.json"));
                const auto& binding = doc.at("scene").at("section").at("binding");
                Json selection{{"schema", "origo.selection/1"},
                               {"revision", revision},
                               {"focus", "primary"},
                               {"primary", doc.at("primary").at("id")},
                               {"output", doc.at("output").at("id")},
                               {"publication", doc.at("publication")},
                               {"section",
                                {{"instance", binding.at("instance")},
                                 {"geometry", binding.at("geometry")},
                                 {"section", binding.at("section")}}}};
                Require(doc.at("cutoff") == std::to_string(m_Archive->Cutoff()) &&
                            doc.at("primary").at("id").at("run") == std::to_string(storm.run) &&
                            doc.at("publication").at("sequence") == std::to_string(index + 1) &&
                            doc.at("primary").at("id").at("point") ==
                                std::to_string(m_History[index].point),
                        "Mismatched frozen bookmark");
                std::ofstream file;
                file.exceptions(std::ios::badbit | std::ios::failbit);
                file.open(root / name);
                file << selection.dump();
                file.close();
                return Json{
                    {"selection", selection},
                    {"cutoff", Json::parse(manifest).at("cutoff")},
                    {"manifestSha256", Digest(std::as_writable_bytes(std::span(manifest)))}};
            };
            fs::create_directory(root / "reports");
            m_Grant = freeze(1, "bookmark.json", "1");
            storm.Log({{"bookmark", m_Grant}});
            if (!storm.options.rain && std::ranges::all_of(m_History, [](const WorkSample& sample)
                                                           { return sample.stats.has_value(); }))
            {
                m_First = freeze(0, "first.json", "2");
                storm.Log({{"firstView", m_First}});
            }
            if (storm.options.share)
                Share(storm);
        }
#endif
        sealed = true;
        std::cout << "Investigation " << storm.options.output << " run=" << storm.run << " complete"
                  << std::endl;
    }

#if ORIGO_FOUNDRY_CAPTURE
    void Study::OpenReport(Storm& storm, bool first)
    {
        try
        {
            const auto& options = storm.options;
            const auto doc = ReadFinding(options.output, first ? m_First : m_Grant);
            const auto describe = [](const Json& data)
            {
                return data.at("finding").get<std::string>() +
                       " / Limits: " + data.at("limits").get<std::string>();
            };
            std::string notice = "Agent finding: " + describe(doc);
            const auto& prior = options.previous;
            if (first && prior.contains("first"))
            {
                // Only a locally opened report crosses the Run boundary. Never carry
                // a live endpoint or silently follow the new Run with an old client.
                const auto previous =
                    ReadFinding(prior.at("path").get<std::string>(), prior.at("first"));
                Require(previous.dump() == prior.at("report").dump(), "Previous report changed");
                notice = "Earlier: " + describe(previous) + " / Current: " + describe(doc);
            }
            if (first)
                m_OpenedFirst = doc;
            storm.notice = std::move(notice);
            m_Cursor = first ? 0 : 1;
            std::cout << "Report opened run=" << storm.run << " view=" << m_Cursor + 1 << std::endl;
        }
        catch (const std::exception&)
        {
            storm.notice = "Missing or incompatible report. Selection unchanged.";
            std::cout << "Report rejected run=" << storm.run << " unchanged view=" << m_Cursor + 1
                      << std::endl;
        }
    }

    void Study::Share(Storm& storm, bool first)
    {
        m_Pipe.reset();
        m_SharingFirst = first;
        m_Pipe = std::make_unique<StudyPipe>(backend, storm.run, first ? m_First : m_Grant,
                                             storm.options.restricted);
        std::cout << "Foundry endpoint=" << m_Pipe->Endpoint() << std::endl;
    }
#endif
}
