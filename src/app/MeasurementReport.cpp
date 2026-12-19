#include <origo/app/MeasurementReport.h>

#include <origo/core/Require.h>
#include <origo/profiling/MeasurementSummary.h>

#include <fstream>
#include <nlohmann/json.hpp>

namespace origo::app
{
    namespace
    {
        using Json = nlohmann::json;
        namespace p = profiling;
        using State = p::Availability;

        std::string Number(uint64_t value)
        {
            return std::to_string(value);
        }

        const char* StopName(p::StopReason reason)
        {
            switch (reason)
            {
            case p::StopReason::Complete:
                return "complete";
            case p::StopReason::Deadline:
                return "deadline";
            case p::StopReason::Stopped:
                return "stopped";
            case p::StopReason::AttemptLimit:
                return "attempt-limit";
            case p::StopReason::ConfigurationChanged:
                return "configuration-changed";
            }
            std::terminate();
        }

        const char* Status(State state)
        {
            switch (state)
            {
            case State::NotSelected:
                return "not-selected";
            case State::NotBuilt:
                return "not-built";
            case State::Unsupported:
                return "unsupported";
            case State::Rejected:
                return "rejected";
            case State::BudgetFull:
                return "budget-full";
            case State::Pending:
                return "pending-at-cutoff";
            case State::Available:
                return "available";
            case State::ReadFailed:
                return "read-failed";
            case State::InvalidIdentity:
                return "invalid-identity";
            case State::FailedValidation:
                return "failed-validation";
            case State::TimedOut:
                return "timed-out";
            case State::Cancelled:
                return "cancelled";
            }
            std::terminate();
        }

        const char* Name(p::Anchor anchor)
        {
            using enum p::Anchor;
            switch (anchor)
            {
            case Operation:
                return "operation";
            case Scene:
                return "scene-submission";
            case Output:
                return "output-submission";
            case Independent:
                return "independent-graph";
            }
            std::terminate();
        }

        const char* Name(p::Presentation value)
        {
            using enum p::Presentation;
            switch (value)
            {
            case NoOutput:
                return "no-output";
            case Offscreen:
                return "offscreen";
            case Pending:
                return "pending";
            case Presented:
                return "presented";
            case Suboptimal:
                return "suboptimal";
            case OutOfDate:
                return "out-of-date";
            case Failed:
                return "failed";
            }
            std::terminate();
        }

        const char* Name(p::AcquireSkip value)
        {
            using enum p::AcquireSkip;
            switch (value)
            {
            case None:
                return "none";
            case NotReady:
                return "not-ready";
            case Timeout:
                return "timeout";
            case OutOfDate:
                return "out-of-date";
            }
            std::terminate();
        }

        const char* Name(p::Attempt value)
        {
            using enum p::Attempt;
            switch (value)
            {
            case Started:
                return "started";
            case Recorded:
                return "recorded";
            case Rejected:
                return "rejected";
            case Cancelled:
                return "cancelled";
            case Submitted:
                return "submitted";
            case Unknown:
                return "unknown";
            }
            std::terminate();
        }

        const char* Name(p::TimingDetail value)
        {
            using enum p::TimingDetail;
            switch (value)
            {
            case Off:
                return "off";
            case Graph:
                return "graph";
            case Selected:
                return "selected";
            case All:
                return "all";
            }
            std::terminate();
        }

        Json Graph(const p::GpuRecord& graph)
        {
            const auto& id = graph.id;
            Json record{{"device", Number(id.device)},    {"queue", id.queue},
                        {"graph", Number(id.graph)},      {"submission", Number(id.submission)},
                        {"point", Number(id.point)},      {"state", Status(graph.state)},
                        {"attempt", Name(graph.attempt)}, {"requested", Name(graph.requested)},
                        {"actual", Name(graph.actual)},   {"issue", graph.issue}};
            if (graph.requested == p::TimingDetail::Selected)
            {
                record["target"] = graph.target.data();
                if (graph.targetOccurrence)
                {
                    record["targetOccurrence"] = *graph.targetOccurrence;
                }
            }
            if (graph.state != State::Available)
            {
                return record;
            }
            Json ticks = Json::array({Number(graph.graph.begin)});
            Json passes = Json::array();
            for (size_t i = 0; i < graph.count; ++i)
            {
                const auto& pass = graph.passes[i];
                passes.push_back({{"id", pass.index},
                                  {"name", pass.name.data()},
                                  {"occurrence", pass.occurrence},
                                  {"occurrenceCount", pass.occurrenceCount},
                                  {"kind", pass.kind},
                                  {"begin", ticks.size()},
                                  {"end", ticks.size() + 1},
                                  {"ns", pass.body.nanoseconds}});
                ticks.push_back(Number(pass.body.begin));
                ticks.push_back(Number(pass.body.end));
            }
            ticks.push_back(Number(graph.graph.end));
            record.update({{"page", Number(graph.page)},
                           {"generation", Number(graph.generation)},
                           {"domain", Number(graph.domain)},
                           {"collected", Number(graph.collected)},
                           {"collectedNs", Number(graph.collectedNs)},
                           {"validBits", graph.validBits},
                           {"ticksPerSecond", Number(graph.ticksPerSecond)},
                           {"nanosecondsPerTick", graph.nanosecondsPerTick},
                           {"upperBoundNs", Number(graph.upperBoundNs)},
                           {"ticks", std::move(ticks)},
                           {"ns", graph.graph.nanoseconds},
                           {"passes", std::move(passes)}});
            return record;
        }

        Json Member(const p::Sample& sample)
        {
            const auto& w = sample.work;
            Json work{{"state", Status(w.state)},
                      {"collected", Number(w.collected)},
                      {"evidence", w.evidence},
                      {"collectedNs", Number(w.collectedNs)}};
            if (w.state == State::Available || w.evidence)
            {
                work.update({{"tested", w.tested},
                             {"passed", w.passed},
                             {"requested", w.requested},
                             {"effective", w.effective},
                             {"dropped", w.dropped},
                             {"invalidWorkItems", w.invalid},
                             {"invalidInputs", w.invalidInputs},
                             {"numericFallbacks", w.numericFallbacks},
                             {"overflow", w.overflow}});
            }
            Json scopes = Json::array();
            for (size_t i = 0; i < sample.scopeCount; ++i)
            {
                const auto& scope = sample.scopes[i];
                scopes.push_back({{"definition", scope.definition},
                                  {"parent", scope.parent},
                                  {"complete", scope.complete},
                                  {"validTime", scope.validTime},
                                  {"begin", Number(scope.begin)},
                                  {"end", Number(scope.end)},
                                  {"self", scope.SelfTicks() ? Json(Number(*scope.SelfTicks()))
                                                             : Json(nullptr)}});
            }
            Json counters = Json::array();
            for (size_t i = 0; i < sample.counterCount; ++i)
            {
                const auto& counter = sample.counters[i];
                const auto* value = std::get_if<uint64_t>(&counter.value);
                counters.push_back({{"definition", counter.definition},
                                    {"scope", counter.scope},
                                    {"value", value ? Json(Number(*value)) : Json(nullptr)}});
            }
            Json uploads = Json::array();
            for (auto count : sample.uploads)
            {
                uploads.push_back(Number(count));
            }
            Json member{{"run", Number(sample.key.run)},
                        {"dictionary", Number(sample.key.dictionary)},
                        {"operation", Number(sample.key.operation)},
                        {"configuration", Number(sample.configuration)},
                        {"step", Number(sample.step)},
                        {"scene", Number(sample.scene)},
                        {"sequence", Number(sample.sequence)},
                        {"revision", Number(sample.revision)},
                        {"color", Number(sample.color)},
                        {"producerPoint", Number(sample.producerPoint)},
                        {"producerColor", Number(sample.producerColor)},
                        {"worldToView", sample.worldToView},
                        {"extent", {sample.width, sample.height}},
                        {"verticalFovRadians", sample.verticalFovRadians},
                        {"nearPlaneMeters", sample.nearPlaneMeters},
                        {"sceneGraph", Graph(sample.sceneGraph)},
                        {"outputGraph", Graph(sample.outputGraph)},
                        {"attempt", Name(sample.attempt)},
                        {"acquireSkip", Name(sample.acquireSkip)},
                        {"presentation", Name(sample.presentation)},
                        {"tableBytes", Number(sample.uploadBytes)},
                        {"tableCounts", std::move(uploads)},
                        {"draws", Number(sample.draws)},
                        {"triangles", Number(sample.triangles)},
                        {"valid", sample.valid},
                        {"work", std::move(work)},
                        {"ticksPerSecond", Number(sample.ticksPerSecond)},
                        {"scopes", std::move(scopes)},
                        {"counters", std::move(counters)}};
            if (sample.workload.front())
            {
                member["workload"] = sample.Workload();
            }
            if (sample.host)
            {
                member["hostStartNs"] = Number(sample.host->startNs);
                member["hostIntervalNs"] = sample.host->intervalNs
                                               ? Json(Number(*sample.host->intervalNs))
                                               : Json(nullptr);
            }
            return member;
        }

        Json Distribution(const p::Distribution& distribution)
        {
            Json result{{"count", distribution.count}};
            if (distribution.count)
            {
                const auto rank = [&](const char* field, const p::RankedValue& point)
                {
                    result[field] = point.value;
                    result[std::string(field) + "Operation"] = Number(point.key.operation);
                };
                rank("p50", *distribution.p50);
                rank("p95", *distribution.p95);
                rank("max", *distribution.maximum);
            }
            return result;
        }

        Json Summary(const p::MeasurementSummary& review)
        {
            const auto& coverage = review.coverage;
            Json states = Json::object();
            const auto channel = [&](const char* name, const auto& counts)
            {
                for (const auto& [state, count] : counts)
                {
                    states[name][Status(state)] = count;
                }
            };
            channel("scene", review.sceneStates);
            channel("output", review.outputStates);
            channel("work", review.workStates);
            return {{"method", "nearest-rank"},
                    {"members", coverage.members},
                    {"states", std::move(states)},
                    {"zeroWorkExcluded", coverage.joint - coverage.nonzeroWork},
                    {"cpuNs", Distribution(review.cpuNs)},
                    {"sceneNs", Distribution(review.sceneNs)},
                    {"outputNs", Distribution(review.outputNs)},
                    {"effectiveItems", Distribution(review.effectiveItems)},
                    {"sceneNsPerEffectiveItem", Distribution(review.sceneNsPerEffectiveItem)},
                    {"sceneAndWork", coverage.joint},
                    {"missingRequired", coverage.missingRequired},
                    {"excluded", coverage.excluded},
                    {"pendingAtCutoff", coverage.expired},
                    {"businessValid", coverage.businessValid},
                    {"complete", coverage.complete},
                    {"stop", StopName(review.stop)},
                    {"success", review.Success()}};
        }
    }

    bool WriteMeasurementReport(const std::filesystem::path& path,
                                const profiling::MeasurementWindow& window,
                                const MeasurementSource& source)
    {
        const auto review = p::AnalyzeMeasurement(window);
        const auto& snapshot = *review.snapshot;
        const auto& plan = window.Plan();
        Json definitions = Json::array();
        for (const auto& entry : snapshot.dictionary)
        {
            const auto& m = entry.metadata;
            definitions.push_back({{"producer", m.producer},
                                   {"key", m.key},
                                   {"version", m.version},
                                   {"domain", m.domain},
                                   {"unit", m.unit},
                                   {"source", m.source},
                                   {"meaning", m.meaning},
                                   {"availability", m.availability}});
        }
        Json header{{"schema", "origo.measurement/2"},
                    {"host", source.host},
                    {"uint64", "decimal-string in members and identities"},
                    {"run", Number(snapshot.cutoff.run)},
                    {"dictionary", Number(snapshot.cutoff.generation)},
                    {"cutoff", Number(snapshot.cutoff.position)},
                    {"device", source.device},
                    {"workload", source.workload},
                    {"cpuClock", "steady"},
                    {"collectionClock", "steady-ns"},
                    {"snapshotBytes", Number(window.Report().required)},
                    {"definitions", std::move(definitions)},
                    {"mode", source.mode},
                    {"anchor", Name(plan.anchor)},
                    {"warmup", plan.warmup},
                    {"maxAttempts", plan.maxAttempts},
                    {"target", plan.members},
                    {"warmed", window.Warmed()},
                    {"attempts", window.Attempts()},
                    {"failedAttempts", window.Failures()},
                    {"failedTicks", Number(window.FailedTicks())},
                    {"requireSceneTime", plan.requireSceneTime},
                    {"requireOutputTime", plan.requireOutputTime},
                    {"requireWork", plan.requireWork},
                    {"budgetBytes", Number(source.budgetBytes)},
                    {"deadlineMs", source.deadlineMs ? Json(*source.deadlineMs) : Json(nullptr)}};
        auto temporary = path;
        temporary += ".partial";
        core::Require(!std::filesystem::exists(temporary) && !std::filesystem::exists(path),
                      "Profile output already exists");
        std::ofstream stream;
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream.open(temporary, std::ios::binary);
        stream << R"({"header":)" << header.dump() << R"(,"members":[)";
        bool first = true;
        for (const auto& sample : snapshot.members)
        {
            if (!first)
            {
                stream << ',';
            }
            stream << Member(sample).dump();
            first = false;
        }
        stream << R"(],"summary":)" << Summary(review).dump() << "}\n";
        stream.close();
        std::filesystem::rename(temporary, path);
        return review.Success();
    }
}
