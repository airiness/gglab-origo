#include "ProfileExport.h"
#include "ViewerDiagnostics.h"
#include "ViewerProfile.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>

namespace origo::viewer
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

        Json Graph(const p::GpuRecord& graph)
        {
            const auto& id = graph.id;
            Json record{{"device", Number(id.device)}, {"queue", id.queue},
                        {"graph", Number(id.graph)},   {"submission", Number(id.submission)},
                        {"point", Number(id.point)},   {"state", Status(graph.state)},
                        {"issue", graph.issue}};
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
            return {{"run", Number(sample.key.run)},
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
                    {"presentation", "offscreen"},
                    {"tableBytes", Number(sample.uploadBytes)},
                    {"tableCounts", std::move(uploads)},
                    {"draws", Number(sample.draws)},
                    {"triangles", Number(sample.triangles)},
                    {"valid", sample.valid},
                    {"work", std::move(work)},
                    {"ticksPerSecond", Number(sample.ticksPerSecond)},
                    {"scopes", std::move(scopes)},
                    {"counters", std::move(counters)}};
        }

        Json Distribution(std::vector<double>& values)
        {
            if (values.empty())
            {
                return {{"count", 0}};
            }
            std::ranges::sort(values);
            const auto rank = [&](size_t percent)
            { return values[(values.size() * percent + 99) / 100 - 1]; };
            return {{"count", values.size()},
                    {"p50", rank(50)},
                    {"p95", rank(95)},
                    {"max", values.back()}};
        }

        Json Summary(const p::Snapshot& snapshot, const p::Coverage& coverage)
        {
            std::vector<double> scene, output, unit, work, cpu;
            Json states = Json::object();
            for (const auto& row : snapshot.members)
            {
                const auto count = [&](const char* channel, State state)
                {
                    auto& value = states[channel][Status(state)];
                    value = value.is_null() ? size_t{1} : value.get<size_t>() + 1;
                };
                count("scene", row.sceneGraph.state);
                count("output", row.outputGraph.state);
                count("work", row.work.state);
                if (!row.valid || row.work.state == State::InvalidIdentity ||
                    row.work.state == State::FailedValidation)
                {
                    continue;
                }
                if (row.scopeCount && row.ticksPerSecond)
                {
                    cpu.push_back(static_cast<double>(row.scopes[0].ElapsedTicks().value()) * 1e9 /
                                  static_cast<double>(row.ticksPerSecond));
                }
                if (row.sceneGraph.state == State::Available)
                {
                    scene.push_back(row.sceneGraph.graph.nanoseconds);
                    if (row.work.state == State::Available && row.work.effective)
                    {
                        unit.push_back(scene.back() / row.work.effective);
                    }
                }
                if (row.outputGraph.state == State::Available)
                {
                    output.push_back(row.outputGraph.graph.nanoseconds);
                }
                if (row.work.state == State::Available)
                {
                    work.push_back(row.work.effective);
                }
            }
            return {{"method", "nearest-rank"},
                    {"members", coverage.members},
                    {"states", std::move(states)},
                    {"zeroWorkExcluded", coverage.joint - coverage.nonzeroWork},
                    {"cpuNs", Distribution(cpu)},
                    {"sceneNs", Distribution(scene)},
                    {"outputNs", Distribution(output)},
                    {"effectiveItems", Distribution(work)},
                    {"sceneNsPerEffectiveItem", Distribution(unit)},
                    {"sceneAndWork", coverage.joint},
                    {"missingRequired", coverage.missingRequired},
                    {"excluded", coverage.excluded},
                    {"pendingAtCutoff", coverage.expired},
                    {"businessValid", coverage.businessValid},
                    {"complete", coverage.complete}};
        }
    }

    void ExportProfile(const profiling::MeasurementWindow& window, const BenchmarkOptions& options,
                       const nlohmann::json& device, const nlohmann::json& workload)
    {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto& snapshot = *window.Report().data;
        const auto& plan = window.Plan();
        const auto coverage = p::Summarize(snapshot, plan);
        const bool success = coverage.complete && coverage.businessValid &&
                             window.Reason() == p::StopReason::Complete;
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
        Json header{
            {"schema", "origo.measurement/1"},
            {"uint64", "decimal-string in members and identities"},
            {"run", Number(snapshot.cutoff.run)},
            {"dictionary", Number(snapshot.cutoff.generation)},
            {"cutoff", Number(snapshot.cutoff.position)},
            {"device", device},
            {"workload", workload},
            {"cpuClock", "steady"},
            {"collectionClock", "steady-ns"},
            {"snapshotBytes", Number(window.Report().required)},
            {"definitions", std::move(definitions)},
            {"mode", options.mode},
            {"anchor", "scene-submission"},
            {"target", plan.members},
            {"warmed", window.Warmed()},
            {"attempts", window.Attempts()},
            {"failedAttempts", window.Failures()},
            {"failedTicks", Number(window.FailedTicks())},
            {"requireGpu", plan.requireSceneTime},
            {"requireWork", plan.requireWork},
            {"budgetBytes", Number(options.budgetBytes.value_or(ViewerProfile::kDefaultBudget))},
            {"deadlineMs", options.deadlineMs ? Json(*options.deadlineMs) : Json(nullptr)}};
        auto temporary = options.report;
        temporary += ".partial";
        core::Require(!std::filesystem::exists(temporary) &&
                          !std::filesystem::exists(options.report),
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
        auto summary = Summary(snapshot, coverage);
        summary["stop"] = StopName(window.Reason());
        summary["success"] = success;
        stream << R"(],"summary":)" << summary.dump() << "}\n";
        stream.close();
        std::filesystem::rename(temporary, options.report);
        const auto ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        Emit({{"event", "measurement-export"},
              {"exportNs", ns},
              {"success", success},
              {"members", coverage.members}});
        core::Require(success, "Measurement incomplete or failed validation");
    }
}
