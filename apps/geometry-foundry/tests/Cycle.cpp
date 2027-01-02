#include "Cycle.h"

#include "Output.h"
#include "SceneAdapter.h"

#include <origo/app/ExecutionRun.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <origo/profiling/Recorder.h>
#include <thread>

namespace origo::foundry::qualification
{
    namespace
    {
        using namespace render;
        using namespace std::chrono;
        using namespace std::chrono_literals;

        constexpr uint32_t kDepth = 2;
        constexpr uint32_t kHz = 60;
        constexpr uint32_t kCycleSteps = 20;
        constexpr uint32_t kSlots = 512;
        constexpr uint32_t kMaps = kSlots * kSections;
        constexpr uint64_t kGeometryBytes = 16 * 1024;
        constexpr uint64_t kObservationBytes = 2 * (48 + 16 * kMaps + 112 * kMaps);

        int64_t Since(Clock::time_point start)
        {
            return duration_cast<nanoseconds>(Clock::now() - start).count();
        }

        struct Output
        {
            rhi::OwnedTexture texture;
            rg::ImportedResource imported{texture.GetHandle()};
        };

        rhi::SyncPoint Composite(rhi::Device& device, SceneSession& session,
                                 SceneViewReceipt& frame, Output& slot,
                                 const rhi::TextureDesc& desc)
        {
            rg::Graph graph;
            const auto texture = graph.ImportTexture(desc.debugName, slot.texture.GetHandle(), desc,
                                                     slot.imported.GetSnapshot());
            std::vector imports{rg::ImportBinding{texture.GetResourceIndex(), slot.imported}};
            std::vector<rg::PassCallback> callbacks;
            const auto composite =
                Take(session.AddCompositePass(graph, imports, callbacks, frame.color,
                                              {texture, {desc.width, desc.height}, desc.format}));
            const auto point = composite.sceneColor.state.get().GetLastUse();
            Require(point && device.GetGraphicsQueue().Owns(*point) &&
                        point->GetValue() == frame.publication.point.GetValue(),
                    "Composite producer mismatch");
            const auto plan = Take(graph.Compile({.attachmentLoadStore = true}));
            auto batch = Take(rg::RecordOffscreen(plan, device, imports, callbacks));
            const auto cancel = [&]
            {
                const auto limit = Clock::now() + kTimeout;
                while (batch.HasPendingList())
                {
                    static_cast<void>(batch.Cancel());
                    if (Clock::now() >= limit)
                        StopPending("Composite cancellation pending");
                }
            };
            if (batch.GetRecordingError())
            {
                cancel();
                throw std::runtime_error("Composite recording failed");
            }
            auto result = batch.Submit();
            cancel();
            const auto submitted = Take(std::move(result));
            if (batch.GetRunRecord().commands.size() != 1 || !submitted.readbacks.empty() ||
                !submitted.captures.empty() || !slot.imported.GetLastUse() ||
                slot.imported.GetLastUse()->GetValue() != submitted.point.GetValue())
            {
                Complete(device.GetGraphicsQueue(), submitted.point);
                throw std::runtime_error("Unexpected output work");
            }
            return submitted.point;
        }

        struct Settings
        {
            uint32_t objects;
            uint32_t moving;
            uint32_t turnover;
            uint32_t peak;
            uint32_t outside;
            uint32_t capacity;
            uint32_t sample;
            uint32_t phase;
            uint32_t track;
            uint32_t poll;
            bool cull;
            bool prepared;
            bool history;
            bool timing;
            bool counters;
            bool bookmark;
            bool material;
            bool shortMesh;
            double offset;
            double distance;
            std::string inspection;
        };

        uint32_t UInt(const Json& plan, const char* key, uint32_t limit, uint32_t minimum = 0)
        {
            const auto& value = plan.at(key);
            Require(value.is_number_unsigned() && value >= minimum && value <= limit, key);
            return value.get<uint32_t>();
        }

        Settings Read(const Json& p)
        {
            Settings s{UInt(p, "objects", 256, 1),
                       UInt(p, "moving", 256),
                       UInt(p, "turnover", 32),
                       UInt(p, "peak", 256),
                       UInt(p, "outside", 256),
                       UInt(p, "capacity", kMaps),
                       UInt(p, "sample", 4, 1),
                       UInt(p, "phase", 3),
                       UInt(p, "track", 256),
                       UInt(p, "poll", 4, 1),
                       p.at("cull"),
                       p.at("prepared"),
                       p.at("history"),
                       p.at("timing"),
                       p.at("counters"),
                       p.at("bookmark"),
                       p.at("material"),
                       p.at("shortMesh"),
                       p.at("offset"),
                       p.at("distance"),
                       p.at("inspection")};
            Require(s.moving + s.outside + s.turnover <= s.objects &&
                        s.peak + s.objects <= kSlots && s.phase < s.sample &&
                        (s.inspection == "off" || s.inspection == "statistics" ||
                         s.inspection == "detailed"),
                    "Invalid study settings");
            return s;
        }

        // The control group stays resident. Only the extra burst dies in the warm-up.
        Changes Advance(World& world, const Settings& s, bool cycle)
        {
            std::vector<Event> events;
            const auto tick = world.tick + 1;
            auto serial = world.lastEvent;
            const auto add = [&](uint32_t emitter, EmitterAction action)
            { events.push_back({tick, ++serial, emitter, action}); };
            Payload p;
            p.origin = {s.offset, 1, 0};
            p.gravity = 0;
            p.randomYaw = false;
            p.size = 0.12;
            if (cycle)
            {
                if (tick == 1)
                {
                    p.lifetime = 6;
                    p.spread = 0.5;
                    add(1, p);
                    add(1, Burst{s.objects});
                }
                if (tick == 2)
                {
                    p.lifetime = 5;
                    p.velocity.x = 0.25;
                    add(2, p);
                    add(2, Rate{2 * kHz});
                }
                if (tick == 14)
                    add(2, Rate{0});
            }
            else if (tick == 1)
            {
                const auto emit = [&](uint32_t emitter, uint32_t count)
                {
                    if (count)
                    {
                        add(emitter, p);
                        add(emitter, Burst{count});
                    }
                };
                emit(1, s.objects - s.moving - s.outside - s.turnover);
                p.origin.x += s.distance;
                emit(2, s.outside);
                p.origin.x = s.offset;
                p.velocity.x = 0.005;
                emit(3, s.moving);
                p.lifetime = 4;
                emit(4, s.peak);
            }
            if (!cycle && s.turnover && (tick - 1) % 4 == 0)
            {
                if (tick > 1)
                    add(5, Clear{});
                p.lifetime = 0;
                p.velocity.x = 0;
                add(5, p);
                add(5, Burst{s.turnover});
            }
            return world.Step(events);
        }

        constexpr profiling::Definition<> Scope(std::string_view name)
        {
            return {{"foundry", name, 1, profiling::Kind::Scope, "tick", name, "view",
                     "host monotonic clock", profiling::Aggregation::Distribution, "instrumented"}};
        }
        constexpr auto kFreeze = Scope("freeze");
        constexpr auto kBuild = Scope("build");
        constexpr auto kCompile = Scope("compile");
        constexpr auto kRecord = Scope("record");
        constexpr auto kSubmit = Scope("submit");

        struct Unit
        {
            uint64_t sequence = 0, producer = 0, output = 0, revision = 0, upload = 0;
            uint64_t draws = 0, triangles = 0, geometryBytes = 0, edits = 0;
            size_t live = 0, births = 0, deaths = 0;
            int64_t prepareNs = 0, editNs = 0, submitNs = 0, waitNs = 0;
            uint32_t capacity = 0;
            GeometryWorkObservationStatus admission{};
            std::optional<GeometryWorkStatistics> stats;
            uint64_t checked = 0, age = 0;
            rg::ExecutionKey key{};
            rg::CommandCounts commands{};
            std::array<uint64_t, 5> cpuTicks{};
            std::optional<double> gpuNs;
            std::vector<std::pair<std::string, double>> passes;
            std::shared_ptr<const SceneBindingInputs> binding;
        };

        Json Describe(const Unit& u)
        {
            Json row{{"seq", u.sequence},
                     {"scenePoint", u.producer},
                     {"outputPoint", u.output},
                     {"revision", u.revision},
                     {"upload", u.upload},
                     {"geometryBytes", u.geometryBytes},
                     {"draws", u.draws},
                     {"triangles", u.triangles},
                     {"live", u.live},
                     {"edits", u.edits},
                     {"births", u.births},
                     {"deaths", u.deaths},
                     {"prepareNs", u.prepareNs},
                     {"editNs", u.editNs},
                     {"submitNs", u.submitNs},
                     {"waitNs", u.waitNs},
                     {"C", u.capacity},
                     {"admission", static_cast<int>(u.admission)},
                     {"age", u.age},
                     {"checked", u.checked}};
            if (u.stats)
            {
                const auto& w = *u.stats;
                row["work"] = {w.testedInstances, w.passedInstances, w.requestedCount,
                               w.effectiveCount,  w.droppedCount,    w.numericFallbacks};
            }
            if (u.gpuNs)
            {
                row["execution"] = {u.key.run, u.key.operation, u.key.graph, u.key.submission};
                row["cpuTicks"] = u.cpuTicks;
                row["gpuNs"] = *u.gpuNs;
                row["passes"] = u.passes;
                row["dispatches"] = u.commands.dispatches;
                row["groups"] = std::get<uint64_t>(u.commands.dispatchGroups.Value());
                row["copies"] = std::get<uint64_t>(u.commands.bufferCopyBytes.Value());
            }
            return row;
        }

        struct Batch
        {
            explicit Batch(uint64_t first, size_t count) : start(first), units(count) {}
            uint64_t start;
            std::vector<Unit> units;
            size_t submitted = 0, peakGroups = 0, peakTiming = 0, peakEdits = 0;
            uint64_t peakBytes = 0, rejected = 0, delivered = 0, reused = 0;
            uint64_t bookmarks = 0, hits = 0;
            std::vector<Changes> history;
            std::vector<std::pair<ObjectId, Pose>> tracks;
            uint64_t ticketPoint = 0, ticketBytes = 0, busy = 0;
            std::vector<rg::CaptureReadback> tickets;
            std::vector<std::shared_ptr<const SceneBindingInputs>> readers;
            Unit& Find(uint64_t seq)
            {
                Require(seq > start && seq <= start + submitted, "Result outside batch");
                return units.at(seq - start - 1);
            }
        };

        void Deliver(const GeometryWorkResult& result, Batch& batch)
        {
            auto& u = batch.Find(result.publication.sequence);
            Require(!u.stats && u.producer == result.publication.point.GetValue() &&
                        u.revision == result.publication.revision &&
                        u.capacity == result.capacity &&
                        u.admission == GeometryWorkObservationStatus::Submitted,
                    "Unexpected work owner");
            const auto* details = std::get_if<GeometryWorkDetails>(&result.value);
            Require(bool(details) ==
                        (result.request.inspection == GeometryWorkInspection::Detailed),
                    "Observation failed or changed mode");
            const auto& w =
                details ? details->statistics : std::get<GeometryWorkStatistics>(result.value);
            Require(w.observedSequence == u.sequence && w.testedInstances == u.live &&
                        w.passedInstances <= w.testedInstances && w.requestedCount <= u.draws &&
                        w.effectiveCount == std::min(u.capacity, w.requestedCount) &&
                        w.droppedCount == w.requestedCount - w.effectiveCount && !w.invalidInputs &&
                        !w.invalidWorkItems && w.overflow == uint32_t(w.droppedCount != 0),
                    "Work statistics mismatch");
            if (!result.request.frustumCulling)
                Require(w.passedInstances == u.live && w.requestedCount == u.draws,
                        "Lost requests");
            if (details)
            {
                Require(details->list.size() == u.capacity &&
                            details->checks.size() == u.capacity && details->fixed.size() == kMaps,
                        "Incomplete work arrays");
                for (uint32_t i = 0; i < w.effectiveCount; ++i)
                {
                    const auto& item = details->list[i];
                    const auto& check = details->checks[i];
                    Require(check.status == GeometryWorkStatus::Success &&
                                check.instanceSlot == item.instanceSlot &&
                                check.instanceGeneration == item.instanceGeneration &&
                                check.geometryGeneration == item.geometryGeneration &&
                                check.sectionIndex == item.sectionIndex &&
                                details->fixed.at(check.mapSlot) == item,
                            "Consumer mismatch");
                    ++u.checked;
                }
            }
            u.stats = w;
            u.age = batch.submitted + batch.start - u.sequence;
            ++batch.delivered;
        }

        class Trial
        {
        public:
            Trial(rhi::Device& device, RenderScene& scene, SceneSession& session, const Plan& plan,
                  rhi::Extent2D extent)
                : m_Device(device), m_Queue(device.GetGraphicsQueue()), m_Scene(scene),
                  m_Session(session), m_Adapter(scene, m_Journal, plan),
                  m_Desc{extent.width, extent.height, rhi::TextureFormat::Rgba8Unorm,
                         rhi::TextureUsage::ColorAttachment, "Composite"},
                  m_Slots{
                      {{Take(device.CreateTexture(m_Desc))}, {Take(device.CreateTexture(m_Desc))}}},
                  m_Poll(session.CreatePollBuffer()), m_Timer(device, {8, 128, 1024 * 1024, 8}),
                  m_Capture(device, {1, 4096})
            {
            }

            ~Trial()
            {
                if (m_Last)
                    Complete(m_Queue, *m_Last);
                m_Timer.Stop();
            }

            int64_t ExportNs() const { return Since(m_Collected); }
            uint64_t Id() const { return m_Ids.Run(); }

            void Close()
            {
                if (m_Last)
                    Complete(m_Queue, *m_Last);
                const auto deadline = Clock::now() + kTimeout;
                for (;;)
                {
                    m_Session.PollInto(m_Poll);
                    const auto result = m_Session.Close();
                    if (result.canDestroy)
                    {
                        Require(result.status == SceneCloseStatus::Closed, "Session fault");
                        return;
                    }
                    if (Clock::now() >= deadline)
                        StopPending("Session close deadline");
                    if (result.settlement.pendingPoint)
                        Complete(m_Queue, *result.settlement.pendingPoint);
                }
            }

            Json Measure(World& world, Settings s, uint32_t count, bool cycle)
            {
                Batch batch(m_Session.GetState().sequence, count);
                std::vector<Target> prepared;
                if (s.prepared)
                {
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        Advance(world, s, false);
                        prepared.push_back(Sample(world, s));
                    }
                }
                if (s.counters)
                    Require(m_Scene.BeginWorkCounts(), "Counters unavailable");
                const auto begin = Clock::now();
                for (uint32_t i = 0; i < count; ++i)
                {
                    auto& u = batch.units[i];
                    auto& slot = m_Slots[i % kDepth];
                    if (i >= kDepth)
                    {
                        const auto previous = slot.imported.GetLastUse();
                        Require(previous && m_Queue.Owns(*previous), "Lost output slot");
                        if (Take(m_Queue.Query(*previous)) != rhi::CompletionStatus::Completed)
                        {
                            const auto wait = Clock::now();
                            Complete(m_Queue, *previous);
                            u.waitNs = Since(wait);
                        }
                    }
                    if (i % s.poll == 0)
                        Poll(batch);
                    const auto prepare = Clock::now();
                    Target target;
                    if (s.prepared)
                        target = std::move(prepared[i]);
                    else
                    {
                        for (uint32_t step = 0; step < s.sample; ++step)
                        {
                            auto change = Advance(world, s, cycle);
                            u.births += change.candidates.size();
                            u.deaths += change.deaths.size();
                            if (s.history)
                                batch.history.push_back(std::move(change));
                        }
                        target = Sample(world, s);
                        if (s.track)
                        {
                            for (ObjectId id = 1; id <= s.track; ++id)
                                if (const auto* object = world.Find(id))
                                    batch.tracks.emplace_back(id, object->current);
                        }
                    }
                    u.live = target.size();
                    const auto edit = Clock::now();
                    Require(!m_Adapter.Apply(target, m_Session), "Scene edit refused");
                    u.editNs = Since(edit);
                    u.edits = m_Journal["edits"].size();
                    batch.peakEdits = std::max(batch.peakEdits, size_t(u.edits));
                    // A bounded scratch journal. Keep the most recent generation per slot
                    // across all rounds, including the last deletion publication.
                    if (cycle)
                        CheckLeases(batch);
                    m_Journal["edits"].clear();
                    u.prepareNs = Since(prepare);
                    if (cycle)
                    {
                        constexpr uint32_t capacities[] = {7, 0, 64, kMaps};
                        s.capacity = capacities[i / 5];
                    }
                    Submit(batch, u, s, slot, cycle);
                }
                const auto submitted = Since(begin);
                Complete(m_Queue, *m_Last);
                const auto completed = Since(begin);
                const auto limit = Clock::now() + kTimeout;
                do
                {
                    Poll(batch);
                    Require(Clock::now() < limit, "Observation deadline");
                } while (m_Poll.settlement.geometryWorkPending || m_Timer.Pending());
                if (cycle)
                {
                    Require(world.active.empty() && m_Adapter.Size() == 0 &&
                                world.births == world.deaths && !world.rejected,
                            "Cycle did not drain");
                    Require(batch.tickets.size() == 1 && batch.busy == 1,
                            "Capture pressure missing");
                    const auto data = Take(batch.tickets.front().Read());
                    Require(data.point.GetValue() == batch.ticketPoint && !data.bytes.empty(),
                            "Wrong capture point");
                    std::array<uint32_t, 4> counts{};
                    Require(data.bytes.size() == sizeof(counts), "Unexpected Work count layout");
                    std::memcpy(counts.data(), data.bytes.data(), sizeof(counts));
                    const auto& first = batch.units.front();
                    Require(counts[0] == first.live && counts[1] == first.live &&
                                counts[2] == first.draws && counts[3] == 0,
                            "Held readback no longer belongs to first publication");
                    batch.ticketBytes = data.bytes.size();
                    batch.tickets.clear();
                    Require(batch.readers.size() == 1 &&
                                batch.readers.front()->sequence == batch.start + 1 &&
                                batch.readers.front()->binding.target.instance.GetSceneId() ==
                                    m_Session.GetState().sceneId,
                            "Expired snapshot retargeted");
                }
                const auto collected = Since(begin);
                const auto counts =
                    s.counters ? m_Scene.EndWorkCounts() : std::optional<SceneWorkCounts>{};
                const auto available = m_Session.InspectGeometryWork(View(s), {});
                Require(!available.outstandingGroups && !available.outstandingBytes &&
                            !m_Timer.Pending() &&
                            m_Session.GetState().sequence == batch.start + count,
                        "Unsettled batch");
                m_Collected = begin + duration_cast<Clock::duration>(nanoseconds(collected));
                Json result{
                    {"first", batch.start + 1},
                    {"count", count},
                    {"t1", submitted},
                    {"t2", completed},
                    {"t3", collected},
                    {"peakGroups", batch.peakGroups},
                    {"peakBytes", batch.peakBytes},
                    {"peakTiming", batch.peakTiming},
                    {"peakEdits", batch.peakEdits},
                    {"ticketBytes", batch.ticketBytes},
                    {"heldAt", batch.ticketPoint},
                    {"busy", batch.busy},
                    {"history", batch.history.size()},
                    {"tracked", batch.tracks.size()},
                    {"bookmarks", batch.bookmarks},
                    {"hits", batch.hits},
                    {"reused", batch.reused},
                    {"births", world.births},
                    {"deaths", world.deaths},
                    {"live", world.active.size()},
                    {"missing", batch.rejected},
                    {"delivered", batch.delivered},
                    {"pending",
                     {available.outstandingGroups, available.outstandingBytes, m_Timer.Pending()}},
                    {"readers", batch.readers.size()},
                    {"trackedBytes", batch.tracks.capacity() * sizeof(batch.tracks.front())}};
                if (counts)
                {
                    const auto& c = *counts;
                    result["counts"] = {{"slots", c.instanceSlots},
                                        {"dirty", c.dirtyInstances},
                                        {"find", c.findVisits},
                                        {"stats", c.statsVisits},
                                        {"merge", c.mergeVisits},
                                        {"map", c.mapSections},
                                        {"allocated", c.allocatedEntries},
                                        {"retired", c.retiredEntries},
                                        {"reclaimed", c.reclaimedEntries},
                                        {"edits", c.editAttempts},
                                        {"failed", c.failedEdits}};
                    Require(!c.failedEdits && (!cycle || (c.allocatedEntries == c.retiredEntries &&
                                                          c.retiredEntries == c.reclaimedEntries)),
                            "Unbalanced scene mappings");
                }
                for (const auto& u : batch.units)
                {
                    Require(bool(u.stats) ==
                                    (u.admission == GeometryWorkObservationStatus::Submitted) &&
                                s.timing == bool(u.gpuNs),
                            "Missing delivery");
                    result["units"].push_back(Describe(u));
                }
                if (cycle)
                {
                    std::weak_ptr<const SceneBindingInputs> owner = batch.readers.front();
                    result["pinned"] = {owner.lock()->sequence,
                                        owner.lock()->binding.target.instance.GetSlot(),
                                        owner.lock()->binding.target.instance.GetGeneration()};
                    batch.readers.clear();
                    batch.units.clear();
                    Require(owner.expired(), "Snapshot reader still holds old binding");
                    result["released"] = true;
                }
                return result;
            }

        private:
            Target Sample(const World& world, const Settings& s)
            {
                return m_Adapter.Sample(
                    world,
                    {s.shortMesh ? 1u : 0u, s.material ? std::optional<size_t>{1} : std::nullopt});
            }

            SceneViewDesc View(const Settings& s) const
            {
                return {.worldToView = glm::translate(glm::mat4(1), glm::vec3(-s.offset, -1, -2)),
                        .extent = {m_Desc.width, m_Desc.height}};
            }

            void CheckLeases(Batch& batch)
            {
                for (const auto& edit : m_Journal["edits"])
                {
                    const auto& id = edit.at("id");
                    auto& slot = m_Generations.at(id.at(1).get<size_t>());
                    Require(id.at(0) == m_Session.GetState().sceneId, "Cross-scene edit");
                    if (edit.at("action") == "create")
                    {
                        Require(!slot.second && id.at(2) > slot.first, "Stale instance generation");
                        batch.reused += slot.first != 0;
                        slot = {id.at(2).get<uint32_t>(), true};
                    }
                    else
                    {
                        Require(slot.second && id.at(2) == slot.first, "Wrong instance owner");
                        if (edit.at("action") == "remove")
                            slot.second = false;
                    }
                }
            }

            void Poll(Batch& batch)
            {
                m_Session.PollInto(m_Poll);
                Require(!m_Poll.settlement.diagnostic && !m_Poll.settlement.cancellationPending,
                        "Failed collection");
                for (const auto& result : m_Poll.geometryWork)
                {
                    Require(result.publication.sceneId == m_Session.GetState().sceneId &&
                                m_Queue.Owns(result.publication.point),
                            "Foreign scene result");
                    Deliver(result, batch);
                    const auto& u = batch.Find(result.publication.sequence);
                    if (u.stats->droppedCount && u.binding)
                    {
                        ++batch.hits;
                        if (batch.bookmarks == 0)
                        {
                            ++batch.bookmarks;
                            batch.readers.push_back(u.binding);
                        }
                    }
                }
                while (auto result = m_Timer.Poll())
                {
                    Require(result->point && result->key.run == Id() && !result->error,
                            "Missing GPU timing");
                    auto& u = batch.Find(result->key.operation);
                    Require(u.key == result->key && !u.gpuNs &&
                                result->point->GetValue() == u.producer,
                            "Foreign GPU timing");
                    std::vector<rhi::TimestampDelta> bodies(result->plan.passes.size());
                    u.gpuNs = Take(result->MeasureAll(bodies)).nanoseconds;
                    for (size_t i = 0; i < bodies.size(); ++i)
                        u.passes.emplace_back(result->plan.passes[i].name, bodies[i].nanoseconds);
                }
            }

            void Submit(Batch& batch, Unit& u, const Settings& s, Output& slot, bool cycle)
            {
                SceneViewRequest request{View(s)};
                u.capacity = s.capacity;
                if (s.inspection != "off")
                    request.geometryWork = GeometryWorkRequest{
                        s.inspection == "statistics" ? GeometryWorkInspection::Statistics
                                                     : GeometryWorkInspection::Detailed,
                        s.cull, s.capacity};
                const bool capture = cycle && batch.submitted < 2;
                if (capture)
                    request.workCapture =
                        WorkCaptureRequest{WorkCaptureTarget::CountsBeforeFinalize, m_Capture};
                if ((cycle && !batch.submitted) || (!cycle && s.bookmark))
                    request.bindingInputs = m_Adapter.Selection();
                rg::TimingRequest timer{m_Timer, rg::TimingMode::All};
                SceneExecution execution{{m_Ids, batch.start + batch.submitted + 1}};
                if (s.timing)
                {
                    execution.graph.cpu =
                        m_Recorder.Begin(execution.graph.operation, {true, false});
                    execution.freeze = m_Freeze;
                    execution.build = m_Build;
                    execution.compile = m_Compile;
                    execution.graph.recordScope = m_Record;
                    execution.graph.submitScope = m_Submit;
                    execution.timing = &timer;
                    execution.graph.commands = &u.commands;
                }
                const auto start = Clock::now();
                auto receipt = Take(m_Session.SubmitView(request, s.timing ? &execution : nullptr));
                u.submitNs = Since(start);
                if (s.timing)
                {
                    const auto block = m_Recorder.Finish().value();
                    Require(!block.diagnostics.droppedScopes && !block.diagnostics.invalidTimes &&
                                !block.diagnostics.invalidDefinitions &&
                                !block.diagnostics.invalidNesting &&
                                block.scopes.size() == u.cpuTicks.size(),
                            "Incomplete CPU profile");
                    for (const auto& scope : block.scopes)
                        u.cpuTicks.at(scope.definition) = scope.ElapsedTicks().value();
                }
                const auto& pub = receipt.publication;
                m_Last = pub.point;
                m_Adapter.Commit(pub, m_Session.GetState());
                Require(pub.sequence == batch.start + batch.submitted + 1 &&
                            m_Queue.Owns(pub.point) && !pub.observationDiagnostic,
                        "Invalid publication");
                u.sequence = pub.sequence;
                u.producer = pub.point.GetValue();
                u.revision = pub.revision;
                u.upload = pub.uploadBytes;
                u.geometryBytes = receipt.raster.geometryUploadBytes;
                u.draws = receipt.raster.draws;
                u.triangles = receipt.raster.triangles;
                u.admission = receipt.geometryWorkStatus;
                if (request.bindingInputs)
                {
                    u.binding =
                        std::get<std::shared_ptr<const SceneBindingInputs>>(pub.bindingInputs);
                    Require(u.binding && u.binding->sequence == pub.sequence &&
                                u.binding->binding.target == *request.bindingInputs,
                            "Invalid bookmark");
                }
                if (capture)
                {
                    if (!batch.submitted)
                    {
                        batch.tickets.push_back(
                            std::get<rg::CaptureReadback>(std::move(receipt.workCapture)));
                        batch.ticketPoint = u.producer;
                    }
                    else
                    {
                        const auto& status = std::get<rg::CaptureDiagnostic>(receipt.workCapture);
                        Require(status.code == rg::CaptureErrorCode::BudgetExceeded && status.busy,
                                "Expected an occupied capture slot");
                        ++batch.busy;
                    }
                }
                if (request.geometryWork)
                {
                    Require(u.admission != GeometryWorkObservationStatus::None,
                            "Missing work admission");
                    batch.rejected += u.admission == GeometryWorkObservationStatus::BudgetFull;
                    const auto state =
                        m_Session.InspectGeometryWork(request.view, *request.geometryWork);
                    batch.peakBytes = std::max(batch.peakBytes, state.outstandingBytes);
                    batch.peakGroups = std::max(batch.peakGroups, state.outstandingGroups);
                }
                if (s.timing)
                {
                    u.key = execution.graph.result.key;
                    Require(timer.decision.actual == rg::TimingMode::All &&
                                u.key.operation == pub.sequence,
                            "Missing timing coverage");
                    batch.peakTiming = std::max(batch.peakTiming, m_Timer.Pending());
                }
                m_Last = Composite(m_Device, m_Session, receipt, slot, m_Desc);
                u.output = m_Last->GetValue();
                Require(u.output > u.producer, "Output before scene");
                ++batch.submitted;
            }

            profiling::Dictionary m_Dictionary{5};
            profiling::ScopeId m_Freeze = m_Dictionary.Register<kFreeze>();
            profiling::ScopeId m_Build = m_Dictionary.Register<kBuild>();
            profiling::ScopeId m_Compile = m_Dictionary.Register<kCompile>();
            profiling::ScopeId m_Record = m_Dictionary.Register<kRecord>();
            profiling::ScopeId m_Submit = m_Dictionary.Register<kSubmit>();
            profiling::Recorder m_Recorder{m_Dictionary, 16, 0};
            rhi::Device& m_Device;
            rhi::Queue& m_Queue;
            RenderScene& m_Scene;
            SceneSession& m_Session;
            Clock::time_point m_Collected{};
            Json m_Journal;
            SceneAdapter m_Adapter;
            rhi::TextureDesc m_Desc;
            std::array<Output, kDepth> m_Slots;
            ScenePollResult m_Poll;
            rg::ExecutionIds m_Ids{app::NewExecutionRun()};
            rg::GpuTimings m_Timer;
            rg::CapturePool m_Capture;
            std::optional<rhi::SyncPoint> m_Last;
            std::array<std::pair<uint32_t, bool>, kSlots> m_Generations{};
        };

        void Execute(Trial& trial, Settings s, const Json& plan, std::ofstream& file,
                     Clock::time_point launched)
        {
            const auto rounds = UInt(plan, "rounds", 1000000);
            const auto duration = seconds(UInt(plan, "seconds", 86400));
            const bool cycle = rounds != 0;
            Require(cycle || !duration.count(), "Missing cycle count");
            const auto begin = Clock::now();
            file << Json{{"run", trial.Id()},
                         {"startupNs", Since(launched)},
                         {"depth", kDepth},
                         {"ticksPerSecond", profiling::Clock::Steady().ticksPerSecond},
                         {"slots", kSlots},
                         {"maps", kMaps},
                         {"geometryLimit", kGeometryBytes},
                         {"workLimit", kObservationBytes}}
                        .dump()
                 << std::endl;
            if (cycle)
            {
                Require(!s.prepared && s.sample == 1 && s.history && s.counters &&
                            s.inspection == "detailed" && !s.cull,
                        "Invalid cycle conditions");
                for (uint32_t i = 0; i < rounds || Clock::now() - begin < duration; ++i)
                {
                    const auto start = Clock::now();
                    // Repeat the same four cases on the same device, scene and slot pools.
                    s.objects = i % 2 == 0 ? 10 : 32;
                    s.poll = i % 4 < 2 ? 1 : 4;
                    s.shortMesh = i % 4 == 1;
                    World world({kHz, kSlots, 17, kSlots});
                    auto row = trial.Measure(world, s, kCycleSteps, true);
                    // Measure returned JSON only after the batch and all ticket owners are gone.
                    row["round"] = i;
                    row["elapsedNs"] = Since(begin);
                    row["poll"] = s.poll;
                    row["peakBurst"] = s.objects;
                    row["shortMesh"] = s.shortMesh;
                    file << row.dump() << std::endl;
                    if (duration.count())
                        std::this_thread::sleep_until(start +
                                                      milliseconds(1000 * kCycleSteps / kHz));
                }
            }
            else
            {
                World world({kHz, kSlots, 17, kSlots});
                for (uint32_t i = 0; i < s.phase; ++i)
                    Advance(world, s, false);
                const auto warm = UInt(plan, "warm", 10000, 8);
                const auto n = UInt(plan, "n", 10000, 1);
                const auto pre = trial.Measure(world, s, warm, false);
                file << pre.dump() << std::endl;
                const auto measured = trial.Measure(world, s, n, false);
                file << measured.dump() << std::endl;
                file << Json{{"exportNs", trial.ExportNs()}}.dump() << std::endl;
            }
            trial.Close();
            file << Json{{"closed", true}, {"elapsedNs", Since(begin)}}.dump() << std::endl;
        }
    }

    void Run(rhi::Device& device, const SceneShaderArtifacts& shaders, const Json& plan,
             const fs::path& path, Clock::time_point launched)
    {
        auto scene = Take(RenderScene::Create({kSlots, 2, 2, kMaps}));
        const bool cycle = UInt(plan, "rounds", 1000000) != 0;
        const auto settings = Read(plan);
        const Plan inputs{cycle || settings.shortMesh ? "uneven" : "study", {}, {}, true, 2, true};
        auto session = Take(SceneSession::Create(device, scene, shaders, kGeometryBytes,
                                                 {kObservationBytes, kDepth}));
        Trial trial(device, scene, *session, inputs,
                    {UInt(plan, "width", 4096, 64), UInt(plan, "height", 4096, 64)});
        std::ofstream file(path / "batches.jsonl");
        file.exceptions(std::ios::failbit | std::ios::badbit);
        try
        {
            Execute(trial, settings, plan, file, launched);
        }
        catch (...)
        {
            trial.Close();
            throw;
        }
    }
}
