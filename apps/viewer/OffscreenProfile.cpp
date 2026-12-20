#include "OffscreenProfile.h"

#include "ViewerDiagnostics.h"

#include <origo/core/Require.h>
#if ORIGO_VIEWER_PROFILING
#include <origo/profiling/Session.h>
#endif

#include <atomic>
#include <random>
#include <stdexcept>

namespace origo::viewer
{
    namespace
    {
        namespace rg = rendergraph;
        namespace prof = profiling;
        using Json = nlohmann::json;

        uint64_t NewRun()
        {
            // Reports from separate Viewer processes can be opened together. Start each
            // process in a fresh range and keep allocation monotonic across Hub re-entry.
            static std::atomic<uint64_t> next{[]
                                              {
                                                  std::random_device source;
                                                  return (static_cast<uint64_t>(source()) << 32) |
                                                         source() | uint64_t{1};
                                              }()};
            const auto id = next.fetch_add(1);
            core::Require(id != 0, "Viewer profiling run IDs exhausted");
            return id;
        }

        Json DescribeExecution(const rg::ExecutionResult& result)
        {
            const auto& key = result.key;
            Json execution{{"graph", key.graph},
                           {"submission", key.submission},
                           {"cancelled", result.status == rg::ExecutionStatus::Cancelled}};
            if (result.point)
            {
                // This standalone run creates exactly one device and uses only its graphics queue.
                execution["point"] = {
                    {"device", 1}, {"queue", "graphics"}, {"value", result.point}};
            }
            return execution;
        }

#if ORIGO_VIEWER_PROFILING
        constexpr prof::Definition<> Scope(std::string_view producer, std::string_view key,
                                           std::string_view meaning)
        {
            return {{producer, key, 1, prof::Kind::Scope, "tick", meaning, "operation",
                     "host monotonic clock", prof::Aggregation::Distribution,
                     "CPU scopes enabled"}};
        }

        constexpr auto kOperation = Scope("viewer", "operation", "Viewer attempt");
        constexpr auto kEdit = Scope("viewer", "edit", "Apply scene edit");
        constexpr auto kScene = Scope("viewer", "scene", "Publish or submit view");
        constexpr auto kOutput = Scope("viewer", "output", "Composite and read back");
        constexpr auto kPoll = Scope("viewer", "poll", "Collect scene observations");
        constexpr auto kWait = Scope("viewer", "wait", "Wait for graphics completion");
        constexpr auto kUi = Scope("viewer", "ui", "Build Viewer UI");
        constexpr auto kFreeze = Scope("render", "freeze", "Freeze accepted edits");
        constexpr auto kBuild = Scope("render", "build", "Prepare raster and assemble scene graph");
        constexpr auto kCompile = Scope("render", "compile", "Compile scene graph");
        constexpr auto kRecord = Scope("rendergraph", "record", "Record graph commands");
        constexpr auto kSubmit = Scope("rendergraph", "submit", "Submit recorded graph");

        struct Facts
        {
            const render::SceneWorkCounts& work;
            const render::ScenePublishReceipt* publication;
            const render::SceneRasterStats* raster;
            const rg::CommandCounts* graph;
            const rg::CommandCounts* output;
        };

        using WorkCounts = render::SceneWorkCounts;
        using Publication = render::ScenePublishReceipt;
        using Raster = render::SceneRasterStats;
        using Commands = rg::CommandCounts;
        using Sample = std::optional<prof::Count>;

        Sample Number(std::optional<uint64_t> value) noexcept
        {
            if (!value)
            {
                return {};
            }
            prof::Count count;
            count.Add(*value);
            return count;
        }

        Sample Number(prof::Count count) noexcept
        {
            return count;
        }

        template <auto Member> Sample Work(const Facts& facts) noexcept
        {
            return Number(facts.work.*Member);
        }

        Sample FailureKind(const Facts& facts) noexcept
        {
            const auto failure = facts.work.lastFailure;
            return failure ? Number(static_cast<uint64_t>(*failure)) : std::nullopt;
        }

        template <auto Source, auto Member> Sample Read(const Facts& facts) noexcept
        {
            const auto* source = facts.*Source;
            return source ? Number(source->*Member) : std::nullopt;
        }

        using Table = render::SceneTable;
        template <Table T> Sample Uploads(const Facts& facts) noexcept
        {
            constexpr auto index = static_cast<size_t>(T);
            static_assert(render::kSceneTables[index] == T);
            return facts.publication ? Number(facts.publication->uploadCounts[index])
                                     : std::nullopt;
        }

        enum class Measure
        {
            Items,
            Bytes,
            Gauge
        };

        struct Metric
        {
            std::string_view key;
            std::string_view source;
            std::string_view meaning;
            Sample (*read)(const Facts&) noexcept;
            Measure measure = Measure::Items;
            std::string_view producer = "render";
            uint32_t version = 1;
        };

        // Version 2 counts visits at the actual loop or RHI call, including partial work.
        constexpr uint32_t kObservedWorkVersion = 2;
        // Include reclamation by polls preceding a window operation.
        constexpr uint32_t kPollWorkVersion = 2;

        // One fixed projection per fact. Never walk geometry or graph snapshots to fill a counter.
        constexpr Metric kMetrics[]{
            {"work.instanceSlots", "work", "instance slots", Work<&WorkCounts::instanceSlots>},
            {"work.dirtyInstances", "work", "dirty instances", Work<&WorkCounts::dirtyInstances>},
            {"work.mapInstanceSlots", "work", "map instance slots",
             Work<&WorkCounts::mapInstanceSlots>},
            {"work.mapSections", "work", "map section visits", Work<&WorkCounts::mapSections>,
             Measure::Items, "render", kObservedWorkVersion},
            {"work.rasterSlots", "work", "raster slots", Work<&WorkCounts::rasterSlots>},
            {"work.enabledInstances", "work", "enabled instances",
             Work<&WorkCounts::enabledInstances>},
            {"work.rasterSections", "work", "raster section visits",
             Work<&WorkCounts::rasterSections>, Measure::Items, "render", kObservedWorkVersion},
            {"work.findVisits", "work", "find visits", Work<&WorkCounts::findVisits>},
            {"work.mergeVisits", "work", "merge visits including poll",
             Work<&WorkCounts::mergeVisits>, Measure::Items, "render", kPollWorkVersion},
            {"work.statsVisits", "work", "stats visits", Work<&WorkCounts::statsVisits>},
            {"work.sectionVisits", "work", "section visits", Work<&WorkCounts::sectionVisits>},
            {"work.overrideChecks", "work", "override checks", Work<&WorkCounts::overrideChecks>},
            {"work.allocations", "work", "allocations", Work<&WorkCounts::allocations>},
            {"work.allocatedEntries", "work", "allocated entries",
             Work<&WorkCounts::allocatedEntries>},
            {"work.resizes", "work", "resizes", Work<&WorkCounts::resizes>},
            {"work.releases", "work", "releases", Work<&WorkCounts::releases>},
            {"work.retiredEntries", "work", "retired entries", Work<&WorkCounts::retiredEntries>},
            {"work.reclaimedEntries", "work", "reclaimed entries including poll",
             Work<&WorkCounts::reclaimedEntries>, Measure::Items, "render", kPollWorkVersion},
            {"work.releaseReferenceVisits", "work", "release reference visits including poll",
             Work<&WorkCounts::releaseReferenceVisits>, Measure::Items, "render", kPollWorkVersion},
            {"work.editAttempts", "work", "edit attempts", Work<&WorkCounts::editAttempts>},
            {"work.failedEdits", "work", "failed edits", Work<&WorkCounts::failedEdits>},
            {"work.requestedEntries", "work", "requested entries",
             Work<&WorkCounts::requestedEntries>, Measure::Gauge},
            {"work.freeEntries", "work", "free entries", Work<&WorkCounts::freeEntries>,
             Measure::Gauge},
            {"work.largestFreeRange", "work", "largest free range",
             Work<&WorkCounts::largestFreeRange>, Measure::Gauge},
            {"work.failedSection", "work", "failed section", Work<&WorkCounts::failedSection>,
             Measure::Gauge},
            {"work.failureKind", "work", "scene error kind", FailureKind, Measure::Gauge},
            {"publication.uploadBytes", "publication", "upload bytes",
             Read<&Facts::publication, &Publication::uploadBytes>, Measure::Bytes},
            {"publication.instanceUploads", "publication", "instance uploads",
             Uploads<Table::Instance>},
            {"publication.geometryTableUploads", "publication", "geometry table uploads",
             Uploads<Table::Geometry>},
            {"publication.materialUploads", "publication", "material uploads",
             Uploads<Table::Material>},
            {"publication.mapUploads", "publication", "map uploads", Uploads<Table::MaterialMap>},
            {"raster.draws", "raster", "draws", Read<&Facts::raster, &Raster::draws>},
            {"raster.triangles", "raster", "triangles", Read<&Facts::raster, &Raster::triangles>},
            {"raster.geometryUploads", "raster", "geometry uploads",
             Read<&Facts::raster, &Raster::geometryUploads>},
            {"raster.geometryUploadBytes", "raster", "geometry upload bytes",
             Read<&Facts::raster, &Raster::geometryUploadBytes>, Measure::Bytes},
            {"raster.geometrySectionBytes", "raster", "geometry section bytes",
             Read<&Facts::raster, &Raster::geometrySectionBytes>, Measure::Bytes},
            {"raster.geometryPaddingBytes", "raster", "geometry padding bytes",
             Read<&Facts::raster, &Raster::geometryPaddingBytes>, Measure::Bytes},
            {"raster.geometryDirectoryBytes", "raster", "geometry directory bytes",
             Read<&Facts::raster, &Raster::geometryDirectoryBytes>, Measure::Bytes},
            {"raster.geometryClearBytes", "raster", "geometry clear bytes",
             Read<&Facts::raster, &Raster::geometryClearBytes>, Measure::Bytes},
            {"raster.geometryClearDispatches", "raster", "geometry clear dispatches",
             Read<&Facts::raster, &Raster::geometryClearDispatches>},
            {"graph.passes", "graph", "passes", Read<&Facts::graph, &Commands::passes>,
             Measure::Items, "rendergraph"},
            {"graph.draws", "graph", "draws", Read<&Facts::graph, &Commands::draws>, Measure::Items,
             "rendergraph"},
            {"graph.dispatches", "graph", "dispatches", Read<&Facts::graph, &Commands::dispatches>,
             Measure::Items, "rendergraph"},
            {"graph.barriers", "graph", "recorded barriers",
             Read<&Facts::graph, &Commands::barriers>, Measure::Items, "rendergraph",
             kObservedWorkVersion},
            {"graph.baseBarriers", "graph", "planned barriers before transient reuse",
             Read<&Facts::graph, &Commands::baseBarriers>, Measure::Items, "rendergraph"},
            {"graph.resolvedBarriers", "graph", "planned barriers after transient reuse",
             Read<&Facts::graph, &Commands::resolvedBarriers>, Measure::Items, "rendergraph"},
            {"graph.dispatchGroups", "graph", "dispatched groups",
             Read<&Facts::graph, &Commands::dispatchGroups>, Measure::Items, "rendergraph"},
            {"graph.bufferCopyBytes", "graph", "buffer copy bytes",
             Read<&Facts::graph, &Commands::bufferCopyBytes>, Measure::Bytes, "rendergraph"},
            {"output.passes", "output", "passes", Read<&Facts::output, &Commands::passes>,
             Measure::Items, "rendergraph"},
            {"output.draws", "output", "draws", Read<&Facts::output, &Commands::draws>,
             Measure::Items, "rendergraph"},
            {"output.dispatches", "output", "dispatches",
             Read<&Facts::output, &Commands::dispatches>, Measure::Items, "rendergraph"},
            {"output.barriers", "output", "recorded barriers",
             Read<&Facts::output, &Commands::barriers>, Measure::Items, "rendergraph",
             kObservedWorkVersion},
            {"output.dispatchGroups", "output", "dispatched groups",
             Read<&Facts::output, &Commands::dispatchGroups>, Measure::Items, "rendergraph"},
            {"output.bufferCopyBytes", "output", "buffer copy bytes",
             Read<&Facts::output, &Commands::bufferCopyBytes>, Measure::Bytes, "rendergraph"},
        };

        template <size_t I>
        constexpr auto kMetric = []
        {
            constexpr auto& spec = kMetrics[I];
            constexpr bool gauge = spec.measure == Measure::Gauge;
            return prof::Definition<uint64_t>{
                {spec.producer, spec.key, spec.version,
                 gauge ? prof::Kind::Gauge : prof::Kind::Count,
                 spec.measure == Measure::Bytes ? "B" : "items", spec.meaning, "operation",
                 spec.source, gauge ? prof::Aggregation::Last : prof::Aggregation::Sum,
                 gauge ? "failed edit with known detail" : "source available"}};
        }();

        template <size_t... I>
        auto RegisterMetrics(prof::Dictionary& dictionary, std::index_sequence<I...>)
        {
            return std::array{dictionary.Register<kMetric<I>>()...};
        }
#endif
    }

    struct OffscreenProfile::Measurements
    {
#if ORIGO_VIEWER_PROFILING
        static constexpr uint64_t kDictionaryGeneration = 1;
        static constexpr uint32_t kCounterCapacity = std::size(kMetrics);
        static constexpr uint32_t kScopeDefinitions = 12;
        // A composite operation can record and submit both a scene and an output graph.
        static constexpr uint32_t kScopeCapacity = kScopeDefinitions + 2;

        explicit Measurements(uint64_t run)
            : session(run, kDictionaryGeneration, kScopeDefinitions + kCounterCapacity,
                      kScopeCapacity, kCounterCapacity)
        {
        }

        prof::Session session;
        render::RenderScene* pollScene = nullptr;

        void DiscardPollWork() noexcept
        {
            if (pollScene)
            {
                static_cast<void>(pollScene->EndWorkCounts());
                pollScene = nullptr;
            }
        }

        ~Measurements() { DiscardPollWork(); }

        rg::CommandCounts graphCommands;
        rg::CommandCounts outputCommands;
        prof::Dictionary& definitions = session.Definitions();
        prof::ScopeId freeze = definitions.Register<kFreeze>();
        prof::ScopeId build = definitions.Register<kBuild>();
        prof::ScopeId compile = definitions.Register<kCompile>();
        prof::ScopeId record = definitions.Register<kRecord>();
        prof::ScopeId submit = definitions.Register<kSubmit>();
        std::array<prof::CounterId<uint64_t>, std::size(kMetrics)> metrics =
            RegisterMetrics(definitions, std::make_index_sequence<std::size(kMetrics)>{});

        void Project(prof::Context context, const Facts& facts) const noexcept
        {
            for (size_t i = 0; i < metrics.size(); ++i)
            {
                if (const auto value = kMetrics[i].read(facts))
                {
                    ORIGO_PROFILE_COUNTER(context, metrics[i], *value);
                }
            }
        }

        Json Describe(const prof::OperationBlock& result)
        {
            const auto& block = result.records;
            const auto& diagnostics = block.diagnostics;
            core::Require(!diagnostics.invalidDefinitions && !diagnostics.invalidTimes &&
                              !diagnostics.invalidNesting && !diagnostics.droppedScopes &&
                              !diagnostics.droppedCounters,
                          "incomplete CPU profile");
            Json scopes = Json::array();
            Json counters = Json::object();
            for (const auto& scope : block.scopes)
            {
                const auto& def = session.Resolve(result.key, scope.definition)->metadata;
                scopes.push_back({{"name", def.key},
                                  {"parent", scope.parent},
                                  {"begin", scope.begin},
                                  {"end", scope.end},
                                  {"self", scope.SelfTicks().value()}});
            }
            for (const auto& counter : block.counters)
            {
                const auto& def = session.Resolve(result.key, counter.definition)->metadata;
                const auto* value = std::get_if<uint64_t>(&counter.value);
                counters[std::string(def.key)] = value ? Json(*value) : Json("overflow");
            }
            return {{"dictionary", result.key.dictionary},
                    {"operation", result.key.operation},
                    {"ticksPerSecond", block.ticksPerSecond},
                    {"clockReads", diagnostics.clockReads},
                    {"scopes", std::move(scopes)},
                    {"counters", std::move(counters)}};
        }
#endif
    };

    OffscreenProfile::OffscreenProfile(std::string_view mode)
        : m_Reader(mode == "reader" || mode == "both"), m_Ids(mode == "off" ? 0 : NewRun())
    {
        if (mode == "reader" || mode == "off")
        {
            return;
        }
#if ORIGO_VIEWER_PROFILING
        core::Require(mode == "cpu" || mode == "counters" || mode == "profile" || mode == "both",
                      "invalid offscreen profiling mode");
        m_Measurements = std::make_unique<Measurements>(m_Ids.Run());
        auto& definitions = m_Measurements->definitions;
        operationScope = definitions.Register<kOperation>();
        sceneScope = definitions.Register<kScene>();
        outputScope = definitions.Register<kOutput>();
        editScope = definitions.Register<kEdit>();
        waitScope = definitions.Register<kWait>();
        pollScope = definitions.Register<kPoll>();
        uiScope = definitions.Register<kUi>();
        core::Require(!definitions.Rejected(), "invalid CPU metric catalog");
        m_Measurements->session.Select({mode != "counters", mode != "cpu"});
#else
        throw std::runtime_error("Viewer built without CPU profiling");
#endif
    }

    OffscreenProfile::~OffscreenProfile() = default;

    void OffscreenProfile::Begin([[maybe_unused]] render::RenderScene& scene)
    {
        if (!m_Reader && !m_Measurements)
        {
            return;
        }
        const auto attempt = m_Ids.Next();
        m_Scene.emplace(render::SceneExecution{{m_Ids, attempt}});
        m_Output.emplace(rg::ExecutionObservation{m_Ids, attempt});
#if ORIGO_VIEWER_PROFILING
        if (m_Measurements)
        {
            const auto& ids = *m_Measurements;
            cpu = m_Measurements->session.Begin(attempt);
            m_Scene->freeze = ids.freeze;
            m_Scene->build = ids.build;
            m_Scene->compile = ids.compile;
            for (auto* graph : {&m_Scene->graph, &*m_Output})
            {
                graph->cpu = cpu;
                graph->recordScope = ids.record;
                graph->submitScope = ids.submit;
            }
            if (cpu.CountersEnabled())
            {
                if (ids.pollScene)
                {
                    core::Require(ids.pollScene == &scene, "Poll counts belong to another scene");
                    m_Measurements->pollScene = nullptr;
                }
                else
                {
                    core::Require(scene.BeginWorkCounts(), "scene counts already active");
                }
                m_Scene->graph.commands = &m_Measurements->graphCommands;
                m_Output->commands = &m_Measurements->outputCommands;
            }
        }
#endif
    }

#if ORIGO_VIEWER_PROFILING
    void OffscreenProfile::SelectCpu(profiling::Sampling sampling)
    {
        m_Measurements->DiscardPollWork();
        m_Measurements->session.Select(sampling);
    }

    void OffscreenProfile::CountPollWork(render::RenderScene& scene)
    {
        auto& pending = m_Measurements->pollScene;
        if (!pending)
        {
            core::Require(scene.BeginWorkCounts(), "scene counts already active");
            pending = &scene;
        }
        core::Require(pending == &scene, "Poll counts belong to another scene");
    }

    std::span<const profiling::Entry> OffscreenProfile::Definitions() const
    {
        return m_Measurements->definitions.Entries();
    }

    profiling::OperationBlock
    OffscreenProfile::EndBlock(render::RenderScene& scene,
                               const render::ScenePublishReceipt* publication,
                               const render::SceneRasterStats* raster)
    {
        const auto& graph = m_Scene->graph;
        if (cpu.CountersEnabled())
        {
            const auto work = scene.EndWorkCounts().value();
            m_Measurements->Project(
                cpu, {work, publication, raster, graph.result.key.graph ? graph.commands : nullptr,
                      m_Output->result.key.graph ? m_Output->commands : nullptr});
        }

        return m_Measurements->session.Finish().value();
    }
#endif

    void OffscreenProfile::Finish([[maybe_unused]] render::RenderScene& scene,
                                  std::string_view step,
                                  const render::ScenePublishReceipt* publication,
                                  const render::SceneRasterStats* raster,
                                  const render::SceneViewDesc* view, uint64_t colorRevision,
                                  uint64_t imageHash)
    {
        Json item{{"event", "offscreen-attempt"}, {"step", step}};
        if (publication)
        {
            item["publication"] = {
                {"scene", publication->sceneId},        {"sequence", publication->sequence},
                {"revision", publication->revision},    {"point", publication->point.GetValue()},
                {"uploads", publication->uploadCounts}, {"bytes", publication->uploadBytes}};
        }
        if (raster && view)
        {
            item["view"] = DescribeView(*view);
            item["draws"] = raster->draws;
            item["colorRevision"] = colorRevision;
        }
        if (imageHash)
        {
            item["imageHash"] = imageHash;
        }
        if (m_Scene)
        {
            const auto& graph = m_Scene->graph;
            const auto links =
                [&](const rg::ExecutionResult& execution, const rg::ExecutionResult& output)
            {
                Json ids{{"run", m_Ids.Run()}, {"operation", graph.operation}};
                if (execution.key.graph)
                {
                    ids["execution"] = DescribeExecution(execution);
                }
                if (output.key.graph)
                {
                    ids["output"] = DescribeExecution(output);
                    ids["output"]["producerPoint"] = publication->point.GetValue();
                    ids["output"]["colorRevision"] = colorRevision;
                }
                return ids;
            };
            if (m_Reader)
            {
                // Publish a value snapshot before the writer consumes its operation block.
                item["reader"] = links(graph.result, m_Output->result);
            }
#if ORIGO_VIEWER_PROFILING
            if (m_Measurements)
            {
                auto profile = m_Measurements->Describe(EndBlock(scene, publication, raster));
                profile["links"] = links(graph.result, m_Output->result);
                item["profile"] = std::move(profile);
            }
#endif
        }
        Emit(item);
    }
}
