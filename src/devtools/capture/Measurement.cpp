#include "Archive.h"

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <tuple>

namespace origo::capture::detail
{
    namespace
    {
        constexpr char kSchema[] = "origo.measurement/3";
        constexpr std::size_t kMaxMembers = 4096;
        // Fixed record capacities of the v3 producer, independent of the archive byte limit.
        constexpr std::size_t kMaxScopes = 24;
        constexpr std::size_t kMaxCounters = 64;
        constexpr std::size_t kMaxPasses = 32;
        constexpr auto kNoScope = std::numeric_limits<std::uint32_t>::max();
        using Members = std::map<std::uint64_t, const Json*>;
        using Fields = std::initializer_list<const char*>;

        const std::string& Text(const Json& field)
        {
            const auto& text = field.get_ref<const std::string&>();
            Check(text.find_first_not_of(" \t\n\r\v\f") != std::string::npos,
                  "Empty measurement text");
            return text;
        }

        template <typename T = std::uint64_t> T Decimal(const Json& field)
        {
            const auto& text = field.get_ref<const std::string&>();
            const auto end = text.data() + text.size();
            T value{};
            const auto result = std::from_chars(text.data(), end, value);
            Check(result.ec == std::errc{} && result.ptr == end &&
                      (text.size() == 1 || text.front() != '0') && !text.starts_with("-0"),
                  "Invalid or noncanonical measurement decimal");
            return value;
        }

        std::uint64_t Unsigned(const Json& field)
        {
            Check(field.is_number_unsigned(), "Expected an unsigned measurement integer");
            return field.get<std::uint64_t>();
        }

        std::uint64_t Uint32(const Json& field)
        {
            const auto value = Unsigned(field);
            Check(value <= std::numeric_limits<std::uint32_t>::max(),
                  "Measurement integer exceeds uint32");
            return value;
        }

        bool OneOf(std::string_view value, std::initializer_list<std::string_view> choices)
        {
            return std::find(choices.begin(), choices.end(), value) != choices.end();
        }

        void CheckPresence(const Json& object, Fields fields, bool expected)
        {
            for (const auto* field : fields)
            {
                Check(object.contains(field) == expected,
                      "Missing or unexpected measurement field");
            }
        }

        void CheckDecimals(const Json& object, Fields fields)
        {
            for (const auto* field : fields)
            {
                Decimal(object.at(field));
            }
        }

        bool IsState(std::string_view state)
        {
            return OneOf(state,
                         {"not-selected", "not-built", "unsupported", "rejected", "budget-full",
                          "pending-at-cutoff", "available", "read-failed", "invalid-identity",
                          "failed-validation", "timed-out", "cancelled"});
        }

        void CheckPlan(const Json& header, const Json& summary, std::size_t count)
        {
            Check(header.at("schema") == kSchema,
                  "Unsupported measurement schema: packages require origo.measurement/3");
            Check(header.at("uint64") == "decimal-string in members and identities" &&
                      !header.contains("requireGpu") && header.at("cpuClock") == "steady" &&
                      header.at("collectionClock") == "steady-ns",
                  "Wrong measurement encoding or clock domain");
            const auto bytes = Decimal(header.at("snapshotBytes"));
            Check(Decimal(header.at("run")) && Decimal(header.at("dictionary")) &&
                      Decimal(header.at("cutoff")) >= count && bytes &&
                      bytes <= Decimal(header.at("budgetBytes")),
                  "Invalid measurement identity, cutoff or budget");
            const auto& mode = Text(header.at("mode"));
            Check(
                OneOf(mode, {"cpu", "graph", "selected", "all"}) &&
                    OneOf(Text(header.at("anchor")), {"operation", "scene-submission",
                                                      "output-submission", "independent-graph"}) &&
                    header.at("requireSceneTime").is_boolean() &&
                    header.at("requireOutputTime").is_boolean() &&
                    header.at("requireWork").is_boolean() &&
                    (mode != "cpu" || (header.at("requireSceneTime") == false &&
                                       header.at("requireOutputTime") == false)),
                "Invalid measurement mode, anchor or requirements");
            const auto target = Unsigned(header.at("target"));
            const auto warmup = Unsigned(header.at("warmup"));
            const auto warmed = Unsigned(header.at("warmed"));
            const auto limit = Unsigned(header.at("maxAttempts"));
            const auto attempts = Unsigned(header.at("attempts"));
            const auto failed = Unsigned(header.at("failedAttempts"));
            Check(target && count <= target && Unsigned(summary.at("members")) == count &&
                      target <= limit && warmup <= limit - target && warmed <= warmup &&
                      (!count || warmed == warmup) && attempts <= limit && warmed <= attempts &&
                      count <= attempts - warmed && failed == attempts - warmed - count &&
                      (!Decimal(header.at("failedTicks")) || failed),
                  "Invalid measurement membership or attempts");
            const auto& stop = Text(summary.at("stop"));
            const auto& deadline = header.at("deadlineMs");
            Check(OneOf(stop, {"complete", "deadline", "stopped", "attempt-limit",
                               "configuration-changed"}) &&
                      (deadline.is_null() ? stop != "deadline" : Uint32(deadline) > 0) &&
                      (stop != "complete" || count == target) &&
                      (stop != "attempt-limit" || attempts == limit),
                  "Invalid measurement stop reason");
        }

        void CheckWindowConditions(const Json& workload, bool window)
        {
            const bool recorded = workload.contains("framePacing");
            CheckPresence(workload, {"generation", "targetHz", "presentMode"}, recorded);
            if (!recorded)
            {
                Check(!workload.contains("vsyncRequested"), "Missing presentation conditions");
                return;
            }
            const auto& rate = workload.at("targetHz");
            const auto& pacing = workload.at("framePacing");
            Check(
                window && Unsigned(workload.at("generation")) &&
                    ((pacing == "uncapped" && rate.is_null()) ||
                     (pacing == "fixed-rate" && Unsigned(rate) && Unsigned(rate) <= 1'000'000'000)),
                "Invalid measurement window conditions");
            const auto& mode = workload.at("presentMode");
            // Older v3 FIFO recordings did not include the VSync request.
            Check((mode == "fifo" && (!workload.contains("vsyncRequested") ||
                                      workload.at("vsyncRequested") == "on")) ||
                      (mode == "immediate" && workload.at("vsyncRequested") == "off"),
                  "Invalid presentation mode");
        }

        void CheckExtent(const Json& extent, bool required)
        {
            Check(extent.is_array() && extent.size() == 2, "Invalid measurement extent");
            for (const auto& axis : extent)
            {
                Check(Uint32(axis) || !required, "Empty measurement extent");
            }
        }

        unsigned ViewerMapCapacity(const Json& workload)
        {
            const bool fixture =
                workload.at("event") == "viewer-window" && workload.at("scene") == "raster-fixture";
            return fixture ? kRasterFixtureMaps : kCourtyardMaps;
        }

        void CheckSource(const Json& header, const Members& members)
        {
            const auto& device = header.at("device");
            const auto& workload = header.at("workload");
            const auto& event = workload.at("event");
            if (header.at("host") == "fixture")
            {
                Check(device.size() == 1 && device.at("backend") == "controlled" &&
                          workload.size() == 1 && event == "controlled",
                      "Wrong controlled measurement source");
                return;
            }
            const bool window = event == "viewer-window";
            Check(header.at("host") == "viewer" && (window || event == "courtyard-benchmark"),
                  "Unknown measurement source");
            const auto& adapter = device.at("adapter");
            const bool vulkan = device.at("backend") == "vulkan";
            Check(device.at("event") == "device" && (vulkan || device.at("backend") == "d3d12") &&
                      device.at("binding") == (vulkan ? "VulkanMutableV1" : "D3d12DirectV1"),
                  "Invalid viewer device");
            Text(device.at("configuration"));
            Text(device.at("profile"));
            Text(adapter.at("name"));
            Text(adapter.at(adapter.contains("uuid") ? "uuid" : "luid"));
            Text(adapter.at("details").at(vulkan ? "driverVersionRaw" : "driverVersion"));
            CheckExtent(workload.at("extent"), true);
            CheckWindowConditions(workload, window);
            const auto& capacity = workload.at("capacity");
            if (!capacity.is_null())
            {
                Check(Uint32(capacity) <= ViewerMapCapacity(workload),
                      "Viewer list capacity exceeds the material map");
            }
            const auto& inspection = Text(workload.at("inspection"));
            Check(OneOf(inspection, {"None", "Statistics", "Detailed"}) &&
                      (inspection != "None" ||
                       (capacity.is_null() && header.at("requireWork") == false)),
                  "Invalid viewer work request");
            if (window)
            {
                const auto first = Decimal(workload.at("firstMember"));
                const auto warmup = Decimal(workload.at("firstWarmup"));
                Check(!workload.contains("frames") && !workload.contains("composites") &&
                          !header.at("deadlineMs").is_null() &&
                          header.at("anchor") != "independent-graph" &&
                          OneOf(Text(workload.at("scene")), {"courtyard", "raster-fixture"}) &&
                          first == (members.empty() ? 0 : members.begin()->first) &&
                          (warmup != 0) == (Unsigned(header.at("warmed")) != 0) &&
                          (!first || warmup < first) &&
                          (Decimal(workload.at("workBudgetBytes")) ||
                           header.at("requireWork") == false),
                      "Invalid viewer window boundary or plan");
                // A scene anchor consumes every publication, including each warm-up.
                // An operation can fail before submission and an output can skip a scene.
                const auto start = Decimal(workload.at("startSequence"));
                const bool continuous = header.at("anchor") == "scene-submission";
                const auto warmed = continuous ? Unsigned(header.at("warmed")) : 0;
                Check(warmed <= std::numeric_limits<std::uint64_t>::max() - start,
                      "Viewer warm-up exceeds the publication sequence range");
                std::uint64_t scene = 0;
                auto previous = start + warmed;
                for (const auto& [operation, row] : members)
                {
                    if (!Decimal(row->at("sceneGraph").at("point")))
                    {
                        continue;
                    }
                    const auto current = Decimal(row->at("scene"));
                    const auto sequence = Decimal(row->at("sequence"));
                    Check(current && (!scene || current == scene) && sequence > previous &&
                              (!continuous || sequence - previous == 1),
                          "Invalid viewer window publication sequence");
                    scene = current;
                    previous = sequence;
                }
                return;
            }
            const bool timed = header.at("mode") != "cpu";
            Check(!workload.contains("firstMember") &&
                      Unsigned(workload.at("schemaVersion")) == 1 &&
                      header.at("anchor") == "scene-submission" &&
                      header.at("mode") != "selected" && header.at("requireSceneTime") == timed &&
                      header.at("requireOutputTime") == timed &&
                      header.at("requireWork") == (inspection != "None") &&
                      Unsigned(workload.at("frames")) == Unsigned(header.at("target")) &&
                      Unsigned(workload.at("warmup")) == Unsigned(header.at("warmup")) &&
                      Unsigned(workload.at("composites")) == members.size(),
                  "Invalid courtyard plan");
            for (const auto* key :
                 {"firstSequence", "lastSequence", "firstScenePoint", "lastOutputPoint", "draws",
                  "triangles", "tableBytes", "observations", "budgetFull", "reuseWaits",
                  "submittedNs", "completedNs", "collectedNs", "outputSlots", "workBudgetBytes",
                  "workBudgetGroups", "workPollInterval"})
            {
                Unsigned(workload.at(key));
            }
            Check(workload.at("compactShaders").is_boolean() &&
                      workload.at("detailedShaders").is_boolean() &&
                      OneOf(Text(workload.at("shot")), {"overview", "reverse", "reverse-edited"}),
                  "Invalid courtyard workload");
        }

        void CheckDictionary(const Json& definitions, bool viewer)
        {
            Check(definitions.is_array() && (!viewer || !definitions.empty()),
                  "Invalid measurement dictionary");
            std::set<std::tuple<std::string_view, std::string_view, std::uint64_t>> identities;
            for (const auto& entry : definitions)
            {
                const auto version = Uint32(entry.at("version"));
                Check(version &&
                          identities
                              .emplace(Text(entry.at("producer")), Text(entry.at("key")), version)
                              .second,
                      "Duplicate or unversioned measurement definition");
                for (const auto* field : {"domain", "unit", "source", "meaning", "availability"})
                {
                    Text(entry.at(field));
                }
                const auto& kind = Text(entry.at("kind"));
                const auto& type = Text(entry.at("type"));
                const auto& aggregation = Text(entry.at("aggregation"));
                Check((kind == "scope" && type == "ticks" && aggregation == "distribution") ||
                          (kind == "count" && type == "uint64" && aggregation == "sum") ||
                          (kind == "gauge" && OneOf(type, {"uint64", "int64", "double"}) &&
                           OneOf(aggregation, {"last", "peak", "distribution"})) ||
                          (kind == "flag" && type == "bool" && aggregation == "raw"),
                      "Invalid measurement definition type");
                Check(!viewer || (entry.at("domain") == "operation" &&
                                  (type == "ticks" || type == "uint64") &&
                                  (kind != "gauge" || aggregation == "last")),
                      "Invalid viewer dictionary type");
            }
        }

        void CheckCounter(const Json& item, const Json& type)
        {
            if (item.contains("unavailable"))
            {
                Check(!item.contains("value") &&
                          OneOf(Text(item.at("unavailable")), {"missing", "overflow"}),
                      "Invalid unavailable counter");
                return;
            }
            const auto& value = item.at("value");
            if (type == "uint64")
            {
                Decimal(value);
            }
            else if (type == "int64")
            {
                Decimal<std::int64_t>(value);
            }
            else
            {
                Check(type == "double" ? value.is_number() : value.is_boolean(),
                      "Wrong counter value type");
            }
        }

        void CheckCpu(const Json& member, const Json& definitions, bool viewer)
        {
            const auto& scopes = member.at("scopes");
            const auto& counters = member.at("counters");
            const auto& sampling = member.at("sampling");
            const bool timed = sampling.at("scopes").get<bool>();
            const bool counted = sampling.at("counters").get<bool>();
            Check(scopes.is_array() && scopes.size() <= kMaxScopes && (timed || scopes.empty()) &&
                      counters.is_array() && counters.size() <= kMaxCounters &&
                      (counted || counters.empty()) &&
                      (Decimal(member.at("ticksPerSecond")) || !timed) &&
                      (!viewer || (timed && counted)),
                  "Invalid measurement CPU sampling");
            const auto& diagnostics = member.at("diagnostics");
            CheckDecimals(diagnostics, {"clockReads", "droppedScopes", "droppedCounters",
                                        "invalidDefinitions", "invalidTimes"});
            Check(diagnostics.at("invalidNesting").is_boolean(), "Invalid CPU nesting diagnostic");
            std::size_t active = kNoScope;
            for (std::size_t i = 0; i < scopes.size(); ++i)
            {
                const auto& scope = scopes.at(i);
                const auto& definition = definitions.at(Uint32(scope.at("definition")));
                const auto parent = Uint32(scope.at("parent"));
                while (active != kNoScope && active != parent)
                {
                    active = Uint32(scopes.at(active).at("parent"));
                }
                Check(parent == active && definition.at("type") == "ticks",
                      "Invalid CPU scope reference");
                active = i;
                CheckDecimals(scope, {"begin", "end"});
                const bool valid = scope.at("validTime").get<bool>();
                const bool complete = scope.at("complete").get<bool>();
                if (complete && valid)
                {
                    Decimal(scope.at("self"));
                }
                else
                {
                    Check(scope.at("self").is_null() && member.at("valid") == false,
                          "Invented CPU duration");
                }
            }
            for (const auto& counter : counters)
            {
                const auto& type = definitions.at(Uint32(counter.at("definition"))).at("type");
                const auto scope = Uint32(counter.at("scope"));
                Check(type != "ticks" && (scope == kNoScope || scope < scopes.size()),
                      "Invalid counter reference");
                CheckCounter(counter, type);
            }
        }

        void CheckDelivery(const Json& record, std::uint64_t step, bool delivered)
        {
            const auto collected = Decimal(record.at("collected"));
            const auto ns = Decimal(record.at("collectedNs"));
            Check(delivered ? collected >= step && ns : !collected && !ns,
                  "Invalid measurement collection boundary");
        }

        void CheckWork(const Json& work, std::uint64_t step)
        {
            const auto& state = Text(work.at("state"));
            const bool evidence = work.at("evidence").get<bool>();
            Check(IsState(state) && (!evidence || state == "failed-validation") &&
                      work.at("detailed").is_boolean() && work.at("frustumCulling").is_boolean(),
                  "Invalid work state or request");
            if (!work.at("capacity").is_null())
            {
                Uint32(work.at("capacity"));
            }
            CheckDelivery(work, step,
                          OneOf(state, {"available", "invalid-identity", "read-failed",
                                        "failed-validation"}));
            for (const auto* key :
                 {"tested", "passed", "requested", "effective", "dropped", "invalidWorkItems",
                  "invalidInputs", "numericFallbacks", "overflow"})
            {
                if (state == "available" || evidence)
                {
                    Uint32(work.at(key));
                }
                else
                {
                    Check(!work.contains(key), "Invented work counts");
                }
            }
        }

        void CheckViewerCounts(const Json& work, const Json& workload)
        {
            const auto passed = Uint32(work.at("passed"));
            const auto requested = Uint32(work.at("requested"));
            Check(requested <= ViewerMapCapacity(workload),
                  "Viewer work request exceeds the material map");
            // With no explicit limit the full material map fits.
            const auto& capacity = workload.at("capacity");
            const auto effective =
                capacity.is_null() ? requested : std::min(requested, Uint32(capacity));
            Check(passed <= Uint32(work.at("tested")) && passed <= requested &&
                      (passed == 0) == (requested == 0) &&
                      Uint32(work.at("numericFallbacks")) <= passed &&
                      !Uint32(work.at("invalidInputs")) && !Uint32(work.at("invalidWorkItems")) &&
                      Uint32(work.at("effective")) == effective &&
                      Uint32(work.at("dropped")) == requested - effective &&
                      Uint32(work.at("overflow")) == (requested != effective ? 1u : 0u),
                  "Inconsistent Viewer work counts");
        }

        struct QueryPage
        {
            std::uint64_t generation = 0;
            std::uint64_t collected = 0;
        };

        struct Queue
        {
            std::uint64_t point = 0;
            std::uint64_t domain = 0;
            std::map<std::uint64_t, QueryPage> pages;
        };

        struct Executions
        {
            // Viewer uses one ID allocator; controlled graphs can reuse IDs across roles and kinds.
            enum class Scope
            {
                Native,
                SceneGraph,
                SceneSubmission,
                OutputGraph,
                OutputSubmission
            };
            std::set<std::pair<Scope, std::uint64_t>> ids;
            std::map<std::pair<std::uint64_t, std::uint64_t>, Queue> queues;
        };

        void CheckPasses(const Json& graph)
        {
            const auto& ticks = graph.at("ticks");
            const auto& passes = graph.at("passes");
            const bool selected = graph.at("actual") == "selected";
            Check(graph.at("ns").is_number() && ticks.is_array() && passes.is_array() &&
                      passes.size() == Unsigned(graph.at("passCount")) &&
                      ticks.size() == 2 + 2 * passes.size() &&
                      (!selected || !graph.contains("targetOccurrence") || passes.size() == 1),
                  "Invalid GPU timing arrays");
            for (const auto& tick : ticks)
            {
                Decimal(tick);
            }
            std::map<std::string_view, std::size_t> occurrences;
            for (std::size_t i = 0; i < passes.size(); ++i)
            {
                const auto& pass = passes.at(i);
                const auto& name = Text(pass.at("name"));
                const auto id = Unsigned(pass.at("id"));
                const auto occurrence = Unsigned(pass.at("occurrence"));
                Check(Unsigned(pass.at("begin")) == 2 * i + 1 &&
                          Unsigned(pass.at("end")) == 2 * i + 2 && Unsigned(pass.at("kind")) <= 2 &&
                          pass.at("ns").is_number() &&
                          occurrence < Unsigned(pass.at("occurrenceCount")),
                      "Invalid GPU pass reference");
                Check(selected ? (graph.at("target") == name &&
                                  (!i || id > Unsigned(passes.at(i - 1).at("id"))))
                               : id == i,
                      "Invalid GPU pass identity");
                Check(occurrence == (graph.contains("targetOccurrence")
                                         ? Unsigned(graph.at("targetOccurrence"))
                                         : occurrences[name]++),
                      "Invalid GPU pass occurrence");
            }
        }

        void CheckTiming(const Json& graph, Queue* queue, std::uint64_t step, const Json& backend)
        {
            const auto& state = Text(graph.at("state"));
            const auto& failure = Text(graph.at("failure"));
            const bool clock = state == "available" || state == "read-failed";
            Check(state == "read-failed"
                      ? OneOf(failure, {"read-backend", "read-invalid-usage", "read-device-lost",
                                        "read-execution-unknown", "read-out-of-descriptors",
                                        "decode-invalid-clock", "decode-mismatched-recording",
                                        "decode-invalid-range", "decode-ambiguous-wrap",
                                        "decode-name-too-long"})
                      : failure == "none",
                  "Invalid GPU failure reason");
            CheckDelivery(graph, step, clock || state == "invalid-identity");
            const auto& mode = graph.at("actual");
            CheckPresence(graph, {"page", "generation", "domain", "passCount"}, mode != "off");
            if (mode != "off")
            {
                const auto domain = Decimal(graph.at("domain"));
                const auto page = Decimal(graph.at("page"));
                const auto generation = Decimal(graph.at("generation"));
                const auto count = Unsigned(graph.at("passCount"));
                Check(queue && domain && page && (!queue->domain || queue->domain == domain) &&
                          count <= kMaxPasses && (mode != "graph" || !count) &&
                          (mode != "selected" || count),
                      "Invalid GPU page reservation");
                queue->domain = domain;
                auto& previous = queue->pages[page];
                Check(generation > previous.generation &&
                          (!previous.generation ||
                           (previous.collected && previous.collected <= step)),
                      "Reused or outstanding GPU page generation");
                previous = {generation, Decimal(graph.at("collected"))};
            }
            CheckPresence(
                graph,
                {"stage", "validBits", "ticksPerSecond", "nanosecondsPerTick", "upperBoundNs"},
                clock);
            if (clock)
            {
                const auto& stage = Text(graph.at("stage"));
                const auto bits = Uint32(graph.at("validBits"));
                CheckDecimals(graph, {"ticksPerSecond", "upperBoundNs"});
                Check(graph.at("nanosecondsPerTick").is_number() &&
                          OneOf(stage, {"unknown", "all-commands", "end-of-pipe"}) &&
                          (failure == "decode-invalid-clock" ||
                           (bits && bits <= 64 && stage != "unknown" &&
                            (backend != "vulkan" || stage == "all-commands") &&
                            (backend != "d3d12" || stage == "end-of-pipe"))),
                      "Invalid GPU clock");
            }
            CheckPresence(graph, {"ticks", "passes", "ns"}, state == "available");
            if (state == "available")
            {
                CheckPasses(graph);
            }
        }

        void CheckAttempt(const Json& record, bool submitted)
        {
            const auto& attempt = Text(record.at("attempt"));
            Check(OneOf(attempt,
                        {"started", "recorded", "rejected", "cancelled", "submitted", "unknown"}) &&
                      (attempt == "submitted") == submitted,
                  "Invalid submission attempt");
        }

        std::uint64_t CheckGraph(const Json& graph, const Json& header, bool output,
                                 std::uint64_t step, Executions& executions)
        {
            const auto point = Decimal(graph.at("point"));
            const auto device = Decimal(graph.at("device"));
            const auto queue = Uint32(graph.at("queue"));
            const auto graphId = Decimal(graph.at("graph"));
            const auto submission = Decimal(graph.at("submission"));
            CheckAttempt(graph, point != 0);
            const auto& state = Text(graph.at("state"));
            const auto& requested = Text(graph.at("requested"));
            const auto& actual = Text(graph.at("actual"));
            const auto issue = Unsigned(graph.at("issue"));
            // TimingIssue is an admission code, not a later delivery failure.
            constexpr std::array refusals = {"not-selected", "unsupported", "rejected", "rejected",
                                             "budget-full",  "rejected",    "rejected", "rejected"};
            constexpr auto missingPass = 2;
            constexpr auto limit = 3;
            Check(IsState(state) && OneOf(requested, {"off", "graph", "selected", "all"}) &&
                      OneOf(actual, {"off", "graph", "selected", "all"}) && issue < refusals.size(),
                  "Invalid GPU request or state");
            if (requested == "selected")
            {
                Text(graph.at("target"));
                if (graph.contains("targetOccurrence"))
                {
                    Unsigned(graph.at("targetOccurrence"));
                }
            }
            else
            {
                CheckPresence(graph, {"target", "targetOccurrence"}, false);
            }
            Queue* timeline = nullptr;
            if (point)
            {
                const bool viewer = header.at("host") == "viewer";
                using enum Executions::Scope;
                const auto graphScope = viewer ? Native : (output ? OutputGraph : SceneGraph);
                const auto submissionScope =
                    viewer ? Native : (output ? OutputSubmission : SceneSubmission);
                Check(device && queue && graphId && submission &&
                          executions.ids.emplace(graphScope, graphId).second &&
                          executions.ids.emplace(submissionScope, submission).second,
                      "Missing or duplicate graph execution");
                timeline = &executions.queues[{device, queue}];
                Check(point > timeline->point, "Reused or stale queue point");
                timeline->point = point;
                const auto& mode = Text(header.at("mode"));
                Check((requested == (mode == "cpu" ? "off" : std::string_view(mode)) ||
                       (requested == "off" && (!viewer || mode == "selected"))) &&
                          (!viewer || (device == 1 && queue == 1 && graph.contains("barriers") &&
                                       (requested != "off" ||
                                        header.at(output ? "requireOutputTime"
                                                         : "requireSceneTime") == false))),
                      "Graph disagrees with measurement plan");
                Check((issue == 0) == (actual == requested) &&
                          (issue != missingPass || requested == "selected"),
                      "Invalid timing admission");
                if (actual == "off")
                {
                    Check(state == refusals[issue], "Invalid timing refusal");
                }
                else
                {
                    Check((actual == requested ||
                           (!viewer && actual == "graph" && OneOf(requested, {"selected", "all"}) &&
                            (issue == missingPass || issue == limit))) &&
                              OneOf(state, {"available", "read-failed", "invalid-identity",
                                            "pending-at-cutoff", "cancelled", "timed-out"}),
                          "Invalid timed graph state");
                }
                if (graph.contains("barriers"))
                {
                    CheckDecimals(graph.at("barriers"), {"base", "resolved", "recorded"});
                }
            }
            else
            {
                Check(!device && !queue && !issue && actual == "off" &&
                          !graph.contains("barriers") &&
                          !OneOf(state, {"pending-at-cutoff", "available"}),
                      "Unsubmitted graph has a queue or timing");
            }
            CheckTiming(graph, timeline, step, header.at("device").at("backend"));
            return point;
        }

        void CheckMemberFields(const Json& member)
        {
            CheckDecimals(member, {"scene", "sequence", "revision", "color", "draws", "triangles",
                                   "tableBytes", "reuseWaitPoint"});
            CheckExtent(member.at("extent"), false);
            const auto& counts = member.at("tableCounts");
            const auto& view = member.at("worldToView");
            Check(member.at("valid").is_boolean() && counts.is_array() && counts.size() == 4 &&
                      view.is_array() && view.size() == 16 &&
                      member.at("verticalFovRadians").is_number() &&
                      member.at("nearPlaneMeters").is_number(),
                  "Invalid measurement member fields");
            for (const auto& count : counts)
            {
                Decimal(count);
            }
            for (const auto& value : view)
            {
                Check(value.is_number(), "Invalid camera matrix");
            }
            if (member.contains("workload"))
            {
                Text(member.at("workload"));
            }
            CheckPresence(member, {"hostIntervalNs", "hostTiming"}, member.contains("hostStartNs"));
            if (member.contains("hostStartNs"))
            {
                const auto start = Decimal(member.at("hostStartNs"));
                const auto& interval = member.at("hostIntervalNs");
                Check(interval.is_null() || Decimal(interval) <= start, "Invalid host interval");
                const auto& timing = member.at("hostTiming");
                Decimal(timing.at("frameNotReady"));
                for (const auto* key :
                     {"poll", "profileDelivery", "frameCheck", "presentRetry", "eventWait"})
                {
                    CheckDecimals(timing.at(key), {"calls", "ns"});
                }
            }
        }

        void CheckMember(const Json& member, const Json& header, std::uint64_t step,
                         Executions& executions)
        {
            const bool viewer = header.at("host") == "viewer";
            CheckMemberFields(member);
            CheckCpu(member, header.at("definitions"), viewer);
            const auto& scene = member.at("sceneGraph");
            const auto& output = member.at("outputGraph");
            const auto primary = CheckGraph(scene, header, false, step, executions);
            const auto presented = CheckGraph(output, header, true, step, executions);
            CheckAttempt(member, primary || presented);
            const auto& anchor = header.at("anchor");
            Check(anchor == "operation" ||
                      (anchor == "scene-submission" && primary && member.at("sequence") != "0") ||
                      (anchor == "output-submission" && presented) ||
                      (anchor == "independent-graph" && primary && member.at("scene") == "0"),
                  "Member does not match measurement anchor");
            const auto& presentation = Text(member.at("presentation"));
            const auto& skip = Text(member.at("acquireSkip"));
            Check(OneOf(presentation, {"no-output", "offscreen", "pending", "presented",
                                       "suboptimal", "out-of-date", "failed"}) &&
                      (presentation != "no-output") == (presented != 0) &&
                      OneOf(skip, {"none", "not-ready", "timeout", "out-of-date"}) &&
                      (!presented || skip == "none"),
                  "Invalid acquisition or presentation");
            const auto producer = Decimal(member.at("producerPoint"));
            const auto color = Decimal(member.at("producerColor"));
            if (primary && presented && (presentation != "failed" || producer))
            {
                Check(producer == primary && primary < presented &&
                          member.at("color") == member.at("producerColor") &&
                          scene.at("device") == output.at("device") &&
                          scene.at("queue") == output.at("queue"),
                      "Wrong output producer");
            }
            else
            {
                Check(!producer && !color, "Invented output producer");
            }
            const auto& work = member.at("work");
            CheckWork(work, step);
            Check(primary || work.at("state") != "pending-at-cutoff",
                  "Pending work without a submission");
            if (viewer)
            {
                const auto& workload = header.at("workload");
                const bool window = workload.at("event") == "viewer-window";
                Check(member.contains("hostStartNs") == window &&
                          (presentation == "offscreen") != window &&
                          (window ? member.at("reuseWaitPoint") == "0"
                                  : member.at("configuration") == "1"),
                      "Wrong viewer member source");
                if (!primary)
                {
                    Check(member.at("valid") == false && !presented && skip == "none" &&
                              member.at("scene") == "0" && member.at("sequence") == "0" &&
                              member.at("revision") == "0" && member.at("color") == "0" &&
                              work.at("state") == "not-selected" && work.at("capacity").is_null() &&
                              work.at("detailed") == false && work.at("frustumCulling") == false,
                          "Viewer operation without a scene submission has publication evidence");
                    return;
                }
                const auto& inspection = workload.at("inspection");
                Check(member.at("scene") != "0" && member.at("sequence") != "0" &&
                          member.at("color") != "0" &&
                          member.at("extent") == workload.at("extent") &&
                          work.at("detailed") == (inspection == "Detailed") &&
                          work.at("frustumCulling") == (inspection != "None") &&
                          (work.at("state") == "not-selected") == (inspection == "None") &&
                          ((!window && work.at("capacity").is_null()) ||
                           work.at("capacity") == workload.at("capacity")),
                      "Wrong viewer publication or work request");
                if (work.at("state") == "available")
                {
                    CheckViewerCounts(work, workload);
                }
            }
        }

        std::string MemberSetDigest(const Json& header, const Members& members)
        {
            Executions executions;
            std::string keys;
            std::uint64_t previousStep = 0;
            std::uint64_t configuration = 0;
            for (const auto& [operation, row] : members)
            {
                const auto& member = *row;
                const auto step = Decimal(member.at("step"));
                const auto current = Decimal(member.at("configuration"));
                Check(member.at("run") == header.at("run") &&
                          member.at("dictionary") == header.at("dictionary") &&
                          executions.ids.emplace(Executions::Scope::Native, operation).second &&
                          step > previousStep && current &&
                          (!configuration || current == configuration),
                      "Invalid measurement member identity or configuration");
                previousStep = step;
                configuration = current;
                CheckMember(member, header, step, executions);
                // The profile binds this encoding. Keep unsubmitted IDs as recorded, including zero.
                for (const auto* key : {"run", "dictionary", "operation", "step"})
                {
                    keys += Text(member.at(key));
                    keys += ',';
                }
                for (const auto* key : {"sceneGraph", "outputGraph"})
                {
                    const auto& graph = member.at(key);
                    keys += Text(graph.at("graph"));
                    keys += ',';
                    keys += Text(graph.at("submission"));
                    keys += ',';
                }
                keys.back() = '\n';
            }
            return Sha256(keys);
        }

        // Validate summary shape and links only. The independent reader recomputes the statistics.
        void CheckSummary(const Json& summary, const Members& members)
        {
            const auto& states = summary.at("states");
            Check(summary.at("method") == "nearest-rank" &&
                      summary.at("businessValid").is_boolean() &&
                      summary.at("complete").is_boolean() && summary.at("success").is_boolean() &&
                      states.is_object() && states.size() == (members.empty() ? 0 : 3),
                  "Invalid measurement summary");
            for (const auto& [channel, bucket] : states.items())
            {
                Check(OneOf(channel, {"scene", "output", "work"}) && bucket.is_object() &&
                          !bucket.empty(),
                      "Invalid state bucket");
                for (const auto& [state, count] : bucket.items())
                {
                    Check(IsState(state) && Unsigned(count) && Unsigned(count) <= members.size(),
                          "Invalid state count");
                }
            }
            for (const auto* key : {"zeroWorkExcluded", "sceneAndWork", "missingRequired",
                                    "excluded", "pendingAtCutoff"})
            {
                Check(Unsigned(summary.at(key)) <= members.size(),
                      "Invalid measurement coverage count");
            }
            for (const auto* key :
                 {"cpuNs", "sceneNs", "outputNs", "effectiveItems", "sceneNsPerEffectiveItem"})
            {
                const auto& distribution = summary.at(key);
                const auto count = Unsigned(distribution.at("count"));
                Check(count <= members.size() && distribution.size() == (count ? 7 : 1),
                      "Invalid measurement distribution");
                if (count)
                {
                    for (const auto* rank : {"p50", "p95", "max"})
                    {
                        Check(distribution.at(rank).is_number() &&
                                  members.contains(
                                      Decimal(distribution.at(std::string(rank) + "Operation"))),
                              "Invalid ranked member reference");
                    }
                }
            }
        }
    }

    std::vector<Artifact> LoadMeasurement(const std::filesystem::path& source)
    {
        Check(source.extension() == ".json" && source.stem().extension() != ".partial",
              "Expected a published .json measurement report");
        std::vector<Artifact> files;
        files.push_back(
            {"report", "measurement.json", kSchema, ReadFileBytes(source, FileRole::Measurement)});
        return files;
    }

    Json DescribeMeasurement(Package& package)
    {
        const auto report = Parse(package.artifacts.at(0).bytes);
        const auto& header = report.at("header");
        const auto& rows = report.at("members");
        const auto& summary = report.at("summary");
        Check(rows.is_array() && rows.size() <= kMaxMembers,
              "Invalid or excessive measurement members");
        CheckPlan(header, summary, rows.size());
        Members members;
        for (const auto& row : rows)
        {
            const auto operation = Decimal(row.at("operation"));
            Check(operation && members.emplace(operation, &row).second,
                  "Missing or duplicate measurement operation");
        }
        CheckSource(header, members);
        CheckDictionary(header.at("definitions"), header.at("host") == "viewer");
        CheckSummary(summary, members);
        const auto digest = MemberSetDigest(header, members);
        package.run = {"native", Text(header.at("run"))};
        package.cutoff = {"history-position", Decimal(header.at("cutoff"))};
        package.evidence.push_back(
            {"window",
             "measurement.window/1",
             "report",
             {Execution::Complete, Acquisition::Available, Coverage::Complete,
              Verification::Unverified},
             FrozenMeasurement{Text(header.at("dictionary")), Text(header.at("host")),
                               Text(header.at("mode")), Text(header.at("anchor")),
                               Unsigned(header.at("target")), members.size(), digest,
                               Text(summary.at("stop"))}});
        const auto& item = package.evidence.back();
        return {{"cutoffDomain", package.cutoff.domain},
                {"evidence", Json::array({{{"id", item.id},
                                           {"target", item.target},
                                           {"artifact", item.artifact},
                                           {"dictionary", header.at("dictionary")},
                                           {"host", header.at("host")},
                                           {"mode", header.at("mode")},
                                           {"anchor", header.at("anchor")},
                                           {"targetMembers", header.at("target")},
                                           {"members", members.size()},
                                           {"memberSetSha256", digest},
                                           {"stop", summary.at("stop")}}})}};
    }
}
