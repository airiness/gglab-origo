#include <origo/app/MeasurementReport.h>

#include <origo/core/Require.h>
#include <origo/profiling/MeasurementSummary.h>

#include <cmath>
#include <fstream>
#include <nlohmann/json.hpp>
#include <type_traits>
#include <variant>

namespace origo::app
{
    namespace
    {
        using Json = nlohmann::json;
        namespace p = profiling;
        using State = p::Availability;

        void CheckNumbers(const Json& value)
        {
            if (value.is_number_float())
            {
                core::Require(std::isfinite(value.get<double>()), "Non-finite measurement field");
            }
            else if (value.is_structured())
            {
                for (const auto& child : value)
                {
                    CheckNumbers(child);
                }
            }
        }

        std::string Serialize(const Json& value)
        {
            // JSON encoders can silently replace NaN or infinity with null. Check
            // every emitted field, including members excluded from distributions.
            CheckNumbers(value);
            return value.dump();
        }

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

        const char* Name(p::Kind kind)
        {
            using enum p::Kind;
            switch (kind)
            {
            case Scope:
                return "scope";
            case Count:
                return "count";
            case Gauge:
                return "gauge";
            case Flag:
                return "flag";
            }
            std::terminate();
        }

        const char* Name(p::ValueType type)
        {
            using enum p::ValueType;
            switch (type)
            {
            case Ticks:
                return "ticks";
            case Unsigned:
                return "uint64";
            case Signed:
                return "int64";
            case Real:
                return "double";
            case Boolean:
                return "bool";
            }
            std::terminate();
        }

        const char* Name(p::Aggregation aggregation)
        {
            using enum p::Aggregation;
            switch (aggregation)
            {
            case Distribution:
                return "distribution";
            case Sum:
                return "sum";
            case Last:
                return "last";
            case Peak:
                return "peak";
            case Raw:
                return "raw";
            }
            std::terminate();
        }

        const char* Name(p::TimestampStage stage)
        {
            using enum p::TimestampStage;
            switch (stage)
            {
            case Unknown:
                return "unknown";
            case AllCommands:
                return "all-commands";
            case EndOfPipe:
                return "end-of-pipe";
            }
            std::terminate();
        }

        Json Counter(const p::CounterRecord& counter)
        {
            Json record{{"definition", counter.definition}, {"scope", counter.scope}};
            std::visit(
                [&](auto value)
                {
                    using T = decltype(value);
                    if constexpr (std::is_same_v<T, p::Unavailable>)
                    {
                        record["unavailable"] =
                            value == p::Unavailable::Overflow ? "overflow" : "missing";
                    }
                    else if constexpr (std::is_same_v<T, int64_t> || std::is_same_v<T, uint64_t>)
                    {
                        record["value"] = std::to_string(value);
                    }
                    else
                    {
                        if constexpr (std::is_same_v<T, double>)
                        {
                            core::Require(std::isfinite(value), "Non-finite measurement counter");
                        }
                        record["value"] = value;
                    }
                },
                counter.value);
            return record;
        }

        Json Graph(const p::GpuRecord& graph)
        {
            const auto& id = graph.id;
            Json record{{"device", Number(id.device)},
                        {"queue", id.queue},
                        {"graph", Number(id.graph)},
                        {"submission", Number(id.submission)},
                        {"point", Number(id.point)},
                        {"state", Status(graph.state)},
                        {"attempt", Name(graph.attempt)},
                        {"requested", Name(graph.requested)},
                        {"actual", Name(graph.actual)},
                        {"issue", graph.issue},
                        {"failure", p::GpuFailureName(graph.failure)},
                        {"collected", Number(graph.collected)},
                        {"collectedNs", Number(graph.collectedNs)}};
            if (graph.barriers)
            {
                const auto& b = *graph.barriers;
                record["barriers"] = {{"base", Number(b.base)},
                                      {"resolved", Number(b.resolved)},
                                      {"recorded", Number(b.recorded)}};
            }
            if (graph.generation)
            {
                record.update({{"page", Number(graph.page)},
                               {"generation", Number(graph.generation)},
                               {"domain", Number(graph.domain)},
                               {"passCount", graph.count}});
            }
            if (graph.state == State::Available || graph.state == State::ReadFailed)
            {
                record.update({{"stage", Name(graph.stage)},
                               {"validBits", graph.validBits},
                               {"ticksPerSecond", Number(graph.ticksPerSecond)},
                               {"nanosecondsPerTick", graph.nanosecondsPerTick},
                               {"upperBoundNs", Number(graph.upperBoundNs)}});
            }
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
            record.update({{"ticks", std::move(ticks)},
                           {"ns", graph.graph.nanoseconds},
                           {"passes", std::move(passes)}});
            return record;
        }

        Json Span(const p::HostSpan& span)
        {
            return {{"calls", Number(span.calls)}, {"ns", Number(span.nanoseconds)}};
        }

        Json Member(const p::Sample& sample)
        {
            const auto& w = sample.work;
            Json work{
                {"state", Status(w.state)},
                {"detailed", sample.detailed},
                {"frustumCulling", sample.frustumCulling},
                {"capacity", sample.workCapacity ? Json(*sample.workCapacity) : Json(nullptr)},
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
                counters.push_back(Counter(sample.counters[i]));
            }
            Json uploads = Json::array();
            for (auto count : sample.uploads)
            {
                uploads.push_back(Number(count));
            }
            const auto& d = sample.diagnostics;
            Json member{
                {"run", Number(sample.key.run)},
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
                {"reuseWaitPoint", Number(sample.reuseWaitPoint)},
                {"sampling",
                 {{"scopes", sample.sampling.scopes}, {"counters", sample.sampling.counters}}},
                {"diagnostics",
                 {{"clockReads", Number(d.clockReads)},
                  {"droppedScopes", Number(d.droppedScopes)},
                  {"droppedCounters", Number(d.droppedCounters)},
                  {"invalidDefinitions", Number(d.invalidDefinitions)},
                  {"invalidTimes", Number(d.invalidTimes)},
                  {"invalidNesting", d.invalidNesting}}},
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
                const auto& host = *sample.host;
                member["hostStartNs"] = Number(host.startNs);
                member["hostIntervalNs"] =
                    host.intervalNs ? Json(Number(*host.intervalNs)) : Json(nullptr);
                member["hostTiming"] = {{"poll", Span(host.poll)},
                                        {"profileDelivery", Span(host.profileDelivery)},
                                        {"presentRetry", Span(host.presentRetry)},
                                        {"frameCheck", Span(host.frameCheck)},
                                        {"frameNotReady", Number(host.frameNotReady)},
                                        {"eventWait", Span(host.eventWait)}};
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

    std::string_view MeasurementMode(p::TimingDetail timing)
    {
        return timing == p::TimingDetail::Off ? "cpu" : Name(timing);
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
                                   {"kind", Name(m.kind)},
                                   {"type", Name(entry.type)},
                                   {"aggregation", Name(m.aggregation)},
                                   {"domain", m.domain},
                                   {"unit", m.unit},
                                   {"source", m.source},
                                   {"meaning", m.meaning},
                                   {"availability", m.availability}});
        }
        Json header{{"schema", "origo.measurement/3"},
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
        try
        {
            stream << R"({"header":)" << Serialize(header) << R"(,"members":[)";
            bool first = true;
            for (const auto& sample : snapshot.members)
            {
                if (!first)
                {
                    stream << ',';
                }
                stream << Serialize(Member(sample));
                first = false;
            }
            stream << R"(],"summary":)" << Serialize(Summary(review)) << "}\n";
            stream.close();
            std::filesystem::rename(temporary, path);
        }
        catch (...)
        {
            // Only clean up the file opened by this attempt. Close before removal
            // on Windows, preserving the original serialization or I/O failure.
            stream.exceptions(std::ios::goodbit);
            if (stream.is_open())
            {
                stream.close();
            }
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            throw;
        }
        return review.Success();
    }
}
