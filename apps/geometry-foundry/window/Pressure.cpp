#include "Storm.h"

#include <algorithm>
#include <bit>

namespace origo::foundry
{
    namespace
    {
        template <typename T> auto Words(const T& value)
        {
            return std::bit_cast<std::array<uint32_t, sizeof(T) / sizeof(float)>>(value);
        }

        Json Encode(const WorkPlan& p)
        {
            Json result{{"capacity", p.capacity}, {"mode", p.mode},     {"uneven", p.uneven},
                        {"defer", p.defer},       {"object", p.object}, {"section", p.section},
                        {"follow", p.follow}};
            if (p.rejected)
            {
                result["rejected"] = *p.rejected;
            }
            return result;
        }

        uint64_t Number(const Json& row, const char* field, uint64_t limit)
        {
            const auto& n = row.at(field);
            Require(n.is_number_unsigned() && n <= limit, "Invalid Work plan field");
            return n.get<uint64_t>();
        }

        template <typename Tag> Json Key(render::SceneObjectId<Tag> id)
        {
            return {id.GetSlot(), id.GetGeneration()};
        }

    }

    Json SectionProof(const render::SceneBindingInputs& v)
    {
        const auto& binding = v.binding;
        return {
            {"sequence", v.sequence},
            {"revision", v.revision},
            {"instance", Key(binding.target.instance)},
            {"section", binding.target.sectionIndex},
            {"geometry", Key(binding.geometry)},
            {"material", Key(binding.effectiveMaterial)},
            {"default", Key(binding.defaultMaterial)},
            {"override", binding.overrideMaterial ? Key(*binding.overrideMaterial) : Json(nullptr)},
            {"map", v.mapSlot},
            {"range", {v.firstTriangle, v.triangleCount}},
            {"indices", v.indices},
            {"vertex", Words(v.position)},
            {"matrix", Words(v.objectToWorld)},
            {"color", Words(v.linearRgba)}};
    }

    static Json Items(const std::vector<render::GeometryWorkItem>& items)
    {
        auto rows = Json::array();
        for (const auto& item : items)
        {
            rows.push_back({item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                            item.geometryGeneration});
        }
        return rows;
    }

    Json WorkEvidence(const render::GeometryWorkResult& work, const WorkSample& sample)
    {
        const auto& p = work.publication;
        Json result{
            {"publication", {p.sceneId, p.sequence, p.revision, p.point.GetValue()}},
            {"mapCapacity", work.materialMapCapacity},
            {"capacity", work.capacity},
            {"culling", work.request.frustumCulling},
            {"detailed", work.request.inspection == render::GeometryWorkInspection::Detailed}};
        if (!sample.stats)
        {
            result["failure"] = sample.error;
            return result;
        }
        const auto& s = *sample.stats;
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
        if (sample.details)
        {
            const auto& data = *sample.details;
            result["fixed"] = Items(data.fixed);
            result["list"] = Items(data.list);
            auto& checks = result["checks"] = Json::array();
            for (const auto& c : data.checks)
            {
                checks.push_back({{"instance", {c.instanceSlot, c.instanceGeneration}},
                                  {"geometry", {c.geometrySlot, c.geometryGeneration}},
                                  {"section", c.sectionIndex},
                                  {"map", c.mapSlot},
                                  {"material", {c.materialSlot, c.materialGeneration}},
                                  {"range", {c.firstTriangle, c.triangleCount}},
                                  {"indices", {c.index0, c.index1, c.index2}},
                                  {"status", c.status},
                                  {"local", Words(c.localPosition)},
                                  {"world", Words(c.worldPosition)}});
            }
        }
        return result;
    }
    LiveRecording Pressure::TwoCubes()
    {
        LiveRecording cubes({120, 2, 0, 2});
        for (double x : {-0.625, 0.625})
        {
            Payload cube;
            cube.gravity = 0;
            cube.origin = {x, .26, 0};
            cubes.Commit({0, cube});
            cubes.Commit({0, Burst{1}});
        }
        return cubes;
    }

    Json Pressure::Schedule() const
    {
        auto list = Json::array();
        for (const auto& frame : frames)
        {
            list.push_back(Encode(frame));
        }
        return {{"version", 1}, {"budget", budget}, {"frames", std::move(list)}};
    }

    void Pressure::LoadPlan(const Json& data, size_t count)
    {
        budget = Number(data, "budget", kFullBudget);
        Require(Number(data, "version", 1) == 1 &&
                    (budget == kPairBudget || budget == kFullBudget) &&
                    data.at("frames").is_array() && data.at("frames").size() == count,
                "Invalid pressure schedule");
        for (const auto& row : data.at("frames"))
        {
            WorkPlan p;
            p.capacity = static_cast<uint32_t>(Number(row, "capacity", kMaps));
            p.mode = static_cast<Inspection>(Number(row, "mode", 2));
            p.uneven = row.at("uneven").get<bool>();
            p.defer = row.at("defer").get<bool>();
            p.object = Number(row, "object", 2);
            p.section = static_cast<uint32_t>(Number(row, "section", kFaces - 1));
            p.follow = Number(row, "follow", frames.size() + 1);
            if (row.contains("rejected"))
            {
                const auto& n = row.at("rejected");
                Require(n.is_number_integer() && n >= INT_MIN && n <= INT_MAX &&
                            (n < 0 || n > kMaps) &&
                            p.capacity == (frames.empty() ? plan : frames.back()).capacity,
                        "Invalid capacity rejection");
                p.rejected = n.get<int>();
            }
            const bool choosing = p.follow == frames.size() + 1;
            Require(p.object && (choosing ? (p.object == 1 || !p.uneven || p.section < kFaces - 1)
                                          : !frames.empty() && p.follow == frames.back().follow &&
                                                p.object == frames.back().object &&
                                                p.section == frames.back().section),
                    "Invalid section history");
            Require(!p.defer || p.mode == Inspection::Detailed, "Only Detailed supports pairs");
            if (!frames.empty() && frames.back().defer)
            {
                auto second = frames.back();
                second.defer = false;
                Require(p == second, "Work pair changed before Poll");
            }
            Require(row == Encode(p), "Unexpected Work plan fields");
            frames.push_back(p);
        }
    }

    void Pressure::Prepare(Storm& storm, render::SceneSession& session,
                           render::SceneViewRequest& request, Json& edits)
    {
        if (storm.live)
        {
            frames.push_back(plan);
        }
        auto& stage = *storm.stage;
        stage.BindSecond(plan.uneven, storm.sequence + 1, edits);
        const auto& target = stage.active.at(plan.object);
        if (plan.follow >= target.first)
        {
            request.bindingInputs = render::SceneSection{target.instance, plan.section};
        }
        // Rendering keeps its selected capacity even if inspection is disabled or busy.
        if (storm.options.mesh)
        {
            request.mesh = render::SceneMeshRequest{false};
            if (plan.capacity < kMaps)
                request.mesh->experimentalCapacity = plan.capacity;
        }
        required = outstanding = 0;
        if (!storm.options.observe || plan.mode == Inspection::Off)
        {
            return;
        }
        const auto inspection = plan.mode == Inspection::Detailed
                                    ? render::GeometryWorkInspection::Detailed
                                    : render::GeometryWorkInspection::Statistics;
        request.geometryWork = render::GeometryWorkRequest{inspection, false, plan.capacity};
        const auto available = session.InspectGeometryWork(request.view, *request.geometryWork);
        Require(available.requiredBytes &&
                    (available.admission == render::WorkAdmission::Available ||
                     available.admission == render::WorkAdmission::Busy),
                "Work plan unavailable");
        required = *available.requiredBytes;
        outstanding = available.outstandingBytes;
    }

    Json Pressure::Record(Storm& storm, const render::SceneViewReceipt& frame)
    {
        const auto& pub = frame.publication;
        const auto& active = storm.stage->active;
        const auto& target = active.at(plan.object);
        WorkSample sample{plan,     pub.sequence, pub.point.GetValue(),    pub.revision,
                          required, outstanding,  frame.geometryWorkStatus};
        if (plan.follow >= target.first)
        {
            const auto& v =
                *std::get<std::shared_ptr<const render::SceneBindingInputs>>(pub.bindingInputs);
            Require(v.sequence == pub.sequence && v.revision == pub.revision &&
                        v.binding.target == render::SceneSection{target.instance, plan.section} &&
                        v.binding.geometry == target.geometry,
                    "Wrong pressure section");
            sample.inputs = v;
        }
        // Coalesce idle repeats in the panel only. Keep the journal and all pending
        // references intact, including both sides of a deferred poll.
        if (history.size() >= 2)
        {
            const auto& last = history.back();
            const auto& previous = history[history.size() - 2];
            if (last.plan == plan && previous.plan == plan && !plan.defer &&
                last.status == sample.status && previous.status == last.status &&
                (last.delivered || last.status == render::GeometryWorkObservationStatus::None) &&
                last.error.empty() && previous.error.empty() && last.outstanding == 0 &&
                previous.outstanding == 0)
            {
                history.pop_back();
            }
        }
        constexpr size_t kHistory = 64;
        if (history.size() == kHistory)
        {
            Require(history.front().delivered ||
                        history.front().status != render::GeometryWorkObservationStatus::Submitted,
                    "Pending history overflow");
            history.pop_front();
        }
        if (plan.defer)
        {
            lastPair = pub.sequence;
        }
        if (frame.geometryWorkStatus == render::GeometryWorkObservationStatus::BudgetFull)
        {
            lastGap = pub.sequence;
        }
        history.push_back(std::move(sample));
        if (!storm.journal.is_open())
        {
            return nullptr;
        }
        Json bindings = Json::array();
        for (const auto& [object, binding] : active)
        {
            bindings.push_back({{"object", object},
                                {"first", binding.first},
                                {"instance", Key(binding.instance)},
                                {"geometry", Key(binding.geometry)},
                                {"matrix", Words(binding.transform)}});
        }
        const auto& inputs = history.back().inputs;
        return {{"plan", Encode(plan)},
                {"required", required},
                {"outstanding", outstanding},
                {"camera", Words(storm.view.worldToView)},
                {"projection",
                 Words(std::array{storm.view.verticalFovRadians, storm.view.nearPlaneMeters})},
                {"clear", Words(storm.view.clearColor)},
                {"bindings", std::move(bindings)},
                {"proof", inputs ? SectionProof(*inputs) : Json(nullptr)}};
    }

    void Pressure::Deliver(Storm& storm, const render::GeometryWorkResult& work, bool closing)
    {
        const auto& pub = work.publication;
        const auto it = std::ranges::find(history, pub.sequence, &WorkSample::sequence);
        Require(it != history.end() && !it->delivered && it->revision == pub.revision &&
                    it->point == pub.point.GetValue() &&
                    it->status == render::GeometryWorkObservationStatus::Submitted &&
                    work.capacity == it->plan.capacity && work.materialMapCapacity == kMaps &&
                    !work.request.frustumCulling &&
                    (work.request.inspection == render::GeometryWorkInspection::Detailed) ==
                        (it->plan.mode == Inspection::Detailed),
                "Wrong Work delivery");
        it->delivered = storm.sequence;
        if (const auto* detail = std::get_if<render::GeometryWorkDetails>(&work.value))
        {
            it->details = *detail;
            it->stats = detail->statistics;
            if (it->inputs)
            {
                const auto& b = it->inputs->binding;
                const render::GeometryWorkItem wanted{
                    b.target.instance.GetSlot(), b.target.sectionIndex,
                    b.target.instance.GetGeneration(), b.geometry.GetGeneration()};
                for (uint32_t i = 0; i < detail->statistics.effectiveCount; ++i)
                {
                    if (detail->list.at(i) == wanted)
                    {
                        Require(!it->selected, "Duplicate selected section");
                        it->selected = i;
                    }
                }
            }
        }
        else if (const auto* stats = std::get_if<render::GeometryWorkStatistics>(&work.value))
        {
            it->stats = *stats;
        }
        else
        {
            ++storm.absentWork;
            const auto& failure = std::get<render::GeometryWorkFailure>(work.value);
            it->error =
                "Read failed / error " + std::to_string(static_cast<int>(failure.error.kind));
        }
        if (it->stats)
        {
            Require(it->stats->observedSequence == it->sequence, "Work sequence mismatch");
        }
        if (storm.journal.is_open())
        {
            auto result = WorkEvidence(work, *it);
            result["run"] = storm.run;
            storm.Log({{"work", it->sequence},
                       {"selected", it->selected ? Json(*it->selected) : Json(nullptr)},
                       {"after", storm.sequence},
                       {"closing", closing},
                       {"result", std::move(result)}});
        }
    }
}
