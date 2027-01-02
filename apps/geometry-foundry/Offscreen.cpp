#include "Offscreen.h"

#include "Output.h"
#include "Replay.h"
#include "SceneAdapter.h"
#include "Submission.h"
#if ORIGO_FOUNDRY_CAPTURE
#include "Archive.h"
#endif

#include <origo/app/ExecutionRun.h>
#include <glm/gtc/matrix_transform.hpp>

#include <exception>
#include <fstream>
#include <sstream>
#include <thread>

namespace origo::foundry
{
    namespace
    {
        using namespace render;
        using Clock = std::chrono::steady_clock;

        class Host
        {
        public:
            Host(const Plan& plan, rhi::Device& device, SceneSession& session,
                 SceneAdapter& adapter, Json& history)
                : m_Plan(plan), m_Device(device), m_Queue(device.GetGraphicsQueue()),
                  m_Session(session), m_Adapter(adapter), m_History(history),
                  m_Poll(session.CreatePollBuffer())
            {
                m_History["run"] = m_Ids.Run();
                m_History["scene"] = session.GetState().sceneId;
                m_History["publications"] = Json::array();
                m_History["attempts"] = Json::array();
#if ORIGO_FOUNDRY_CAPTURE
                if (plan.observe && plan.inspection == GeometryWorkInspection::Detailed)
                {
                    m_Archive.emplace(m_Ids.Run(), kBurst * kSections);
                }
#endif
            }

            enum class Color
            {
                Discard,
                Reserve,
                Output
            };

            void WarmGeometry()
            {
                const auto warm = m_Adapter.Warmup();
                Require(!m_Adapter.Apply(warm, m_Session), "Cannot prepare warm-up cube");
                View(0, warm.size(), Color::Discard, "warm");
                Require(!m_Adapter.Apply({}, m_Session), "Cannot retire warm-up cube");
                Publish(Submit(0, 0, "retire", [&](SceneExecution* execution)
                               { return m_Session.Publish({}, false, execution); }));
                Drain("warm");
            }

            void Render(const World& world, Appearance appearance, Color color,
                        const char* purpose = "view", bool allowPartial = false)
            {
                const auto desired = m_Adapter.Sample(world, appearance);
                if (const auto error = m_Adapter.Apply(desired, m_Session))
                {
                    Require(allowPartial && error->kind == SceneErrorKind::OutOfCapacity &&
                                (error->field == "instanceCapacity" || error->materialMap),
                            "Cannot edit scene");
                    Publish(Submit(world.tick, desired.size(), "intermediate",
                                   [&](SceneExecution* execution)
                                   { return m_Session.Publish({}, false, execution); }));
                    Drain("intermediate");
                    Require(!m_Adapter.Apply(desired, m_Session), "Capacity did not recover");
                }
                View(world.tick, desired.size(), color, purpose);
            }

            void Pressure(const World& world)
            {
                const auto target = m_Adapter.Sample(world);
                const auto count = m_Plan.name == "empty" ? 0u : m_Plan.PressureSlots();
                Require(target.size() == count, "Unexpected cube count");
                Require(!m_Adapter.Apply(target, m_Session), "Cannot bind cubes");
                if (m_Plan.pairBudget)
                {
                    // Deliberately leave the first readback charged. The second direct
                    // image is useful even when its observation cannot be admitted.
                    View(world.tick, count, Color::Discard, "first");
                    View(world.tick, count, Color::Output, "second");
                    Drain("pair");
                    View(world.tick, count, Color::Discard, "recovered");
                }
                else
                {
                    View(world.tick, count, Color::Output, "view");
                }
            }

        private:
            void View(Tick tick, size_t desired, Color color, const char* purpose)
            {
                const SceneViewDesc view{.worldToView =
                                             glm::translate(glm::mat4(1), glm::vec3(0, -0.26f, -2)),
                                         .extent = kExtent,
                                         .clearColor = {0, 0, 1, 1}};
                SceneViewRequest request{view};
                request.mesh = m_Plan.mesh;
                if (m_Plan.observe && (m_Adapter.Size() || m_Plan.IsPressure()))
                {
                    request.bindingInputs = m_Adapter.Selection();
                    request.geometryWork = GeometryWorkRequest{
                        m_Plan.inspection,
                        request.mesh ? request.mesh->frustumCulling : m_Plan.name == "outside",
                        m_Plan.workCapacity};
                    if (m_Plan.workCapacity)
                    {
                        request.includeGraphDiagnostics = true;
                        const auto a = m_Session.InspectGeometryWork(view, *request.geometryWork);
                        Require(a.requiredBytes && (a.admission == WorkAdmission::Available ||
                                                    a.admission == WorkAdmission::Busy),
                                "Work unavailable or exceeds the per-view budget");
                        if (m_Plan.pairBudget && m_Points.empty())
                        {
                            // This plan allows a gap. Publish the prediction before either submit.
                            const bool fits =
                                *a.requiredBytes <= a.budget.maxOutstandingBytes / 2 &&
                                a.budget.maxOutstandingGroups >= 2;
                            m_History["pairFits"] = fits;
                            std::cout << "both observations fit=" << fits << std::endl;
                        }
                        m_History["admissions"].push_back(
                            {{"after", m_Session.GetState().sequence},
                             {"capacity", a.capacity},
                             {"required", *a.requiredBytes},
                             {"budget", a.budget.maxOutstandingBytes},
                             {"maxGroups", a.budget.maxOutstandingGroups},
                             {"bytes", a.outstandingBytes},
                             {"groups", a.outstandingGroups},
                             {"busy", a.admission == WorkAdmission::Busy}});
                    }
                }
                const auto edit = m_Adapter.LastEdit();
                auto frame = Submit(tick, desired, purpose, [&](SceneExecution* execution)
                                    { return m_Session.SubmitView(request, execution); });
                Publish(frame.publication);
                auto& row = m_History["publications"].back();
                row["color"] = frame.color.GetContentRevision();
                row["draws"] = frame.raster.draws;
                row["triangles"] = frame.raster.triangles;
                row["geometryUploads"] = frame.raster.geometryUploads;
                row["streamBytes"] = frame.raster.geometryUploadBytes;
                Require(frame.mesh.has_value() == request.mesh.has_value(),
                        "Unexpected rendering path");
                if (frame.mesh)
                {
                    const auto& receipt = *frame.mesh;
                    const auto capacity =
                        request.mesh->experimentalCapacity.value_or(m_Plan.PressureMaps());
                    const auto candidates = desired * kSections;
                    Require(!frame.raster.draws && !frame.raster.triangles &&
                                receipt.capacity == capacity && receipt.frustumCulling &&
                                receipt.mayTruncate == (capacity < candidates) &&
                                receipt.indirectDraws == unsigned(capacity && candidates),
                            "Unexpected Mesh receipt");
                    row["mesh"] = {{"capacity", receipt.capacity},
                                   {"frustumCulling", receipt.frustumCulling},
                                   {"mayTruncate", receipt.mayTruncate},
                                   {"indirectDraws", receipt.indirectDraws}};
                }
                row["work"] =
                    frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted ? "pending"
                    : frame.geometryWorkStatus == GeometryWorkObservationStatus::BudgetFull
                        ? "budget-full"
                        : "not-selected";
#if ORIGO_FOUNDRY_CAPTURE
                if (m_Plan.workCapacity)
                {
                    row["execution"] = WorkPasses(frame.publication,
                                                  frame.mesh ? &m_Execution.graph.result : nullptr);
                }
                if (m_Archive)
                {
                    m_Archive->Add(m_Queue, frame, m_Execution.graph, edit);
                }
#endif
                if (color == Color::Reserve)
                {
                    m_Reserved.emplace(std::move(frame));
                }
                if (color == Color::Output)
                {
                    m_Output.emplace(std::move(frame));
                    m_OutputOperation = m_Execution.graph.operation;
                }
            }

        public:
            void CompleteSource() { Drain("source"); }

            void Output()
            {
                if (m_Plan.output && m_Output)
                {
                    rg::ExecutionObservation observation{m_Ids, m_OutputOperation};
                    auto& output = m_History["output"];
                    Pixels pixels;
                    [[maybe_unused]] const auto point =
                        ReadOutput(m_Device, m_Session, *m_Output,
                                   m_Plan.observe ? &observation : nullptr, output, pixels);
#if ORIGO_FOUNDRY_CAPTURE
                    if (m_Archive)
                    {
                        m_Archive->Bind(m_Queue, point, observation, m_Output->publication.sequence,
                                        output.at("producer"), output.at("color"));
                    }
#endif
                    SaveOutput(m_Plan.destination, pixels, output);
                }
            }

            void Close()
            {
                // ReadOutput has either cancelled the list or settled the borrowed source.
                m_Reserved.reset();
                m_Output.reset();
                const auto deadline = Clock::now() + kTimeout;
                std::exception_ptr collectionError;
                for (;;)
                {
                    const auto result = m_Session.Close();
                    if (result.canDestroy)
                    {
                        const bool closed = result.status == SceneCloseStatus::Closed;
                        m_History["closed"] = closed;
                        if (!closed || collectionError)
                        {
                            MissingWork(closed ? "collection-failed" : "terminal");
                            if (collectionError)
                            {
                                std::rethrow_exception(collectionError);
                            }
                            throw std::runtime_error("Session fault");
                        }
                        break;
                    }
                    if (Clock::now() >= deadline)
                    {
                        MissingWork("close-deadline");
                        std::ofstream(m_Plan.destination / "partial.json") << m_History.dump();
                        StopPending("Session close pending");
                    }
                    if (result.settlement.pendingPoint)
                    {
                        constexpr uint64_t kPollNs = 1'000'000;
                        static_cast<void>(m_Queue.Wait(*result.settlement.pendingPoint, kPollNs));
                    }
                    try
                    {
                        Collect();
                    }
                    catch (...)
                    {
                        collectionError = std::current_exception();
                    }
                }
                RecordDrain("finish", false);
                for (const auto& point : m_Points)
                {
                    Require(Take(m_Queue.Query(point)) == rhi::CompletionStatus::Completed,
                            "Missing scene completion");
                    m_History["completed"].push_back(point.GetValue());
                }
#if ORIGO_FOUNDRY_CAPTURE
                if (m_Archive)
                {
                    m_Archive->Save(m_Plan.destination);
                }
#endif
            }

        private:
            void MissingWork(const char* reason)
            {
                for (auto& row : m_History["publications"])
                {
                    if (row.value("work", "") == "pending")
                    {
                        row["work"] = "unavailable";
                        row["reason"] = reason;
                    }
                }
            }

            template <typename Action>
            auto Submit(Tick tick, size_t desired, const char* purpose, Action action)
            {
                return SubmitTarget(
                    [&]
                    {
                        const auto before = m_Session.GetState();
                        m_Execution.graph.operation = m_Ids.Next();
                        auto& attempt = m_History["attempts"].emplace_back(
                            Json{{"tick", tick},
                                 {"purpose", purpose},
                                 {"desired", desired},
                                 {"accepted", m_Adapter.Size()},
                                 {"revision", before.acceptedRevision},
                                 {"after", before.sequence},
                                 {"operation", m_Execution.graph.operation}});
                        auto result = action(m_Plan.observe ? &m_Execution : nullptr);
                        if (auto* error = std::get_if<SceneSessionError>(&result))
                        {
                            const auto after = m_Session.GetState();
                            using enum SceneSessionErrorKind;
                            attempt["result"] = error->kind == Retry ? "retry"
                                                : error->kind == CancellationPending
                                                    ? "cancellation-pending"
                                                : error->kind == Terminal ? "terminal"
                                                                          : "invalid";
                            if (const auto* scene = std::get_if<SceneError>(&error->cause))
                            {
                                attempt["reason"] = scene->field;
                            }
                            if (const auto* native = std::get_if<rhi::RhiError>(&error->cause))
                            {
                                attempt["reason"] = rhi::FormatError(*native);
                            }
                            if (m_Plan.observe)
                            {
                                const auto& graph = m_Execution.graph.result;
                                attempt["execution"] = {{"status", ExecutionName(graph.status)},
                                                        {"graph", graph.key.graph},
                                                        {"submission", graph.key.submission},
                                                        {"point", graph.point}};
                            }
                            std::cerr << attempt.dump() << '\n';
                            Require(after.sequence == before.sequence &&
                                        after.acceptedRevision == before.acceptedRevision &&
                                        after.publishedRevision == before.publishedRevision,
                                    "Rejected submission changed state");
                        }
                        return result;
                    },
                    [&](const SceneSessionError& error)
                    {
                        Drain("recovery", error.kind == SceneSessionErrorKind::CancellationPending);
                        const auto* scene = std::get_if<SceneError>(&error.cause);
                        if (m_Reserved && scene && scene->field == "colorSlots")
                        {
                            const auto& pub = m_Reserved->publication;
                            m_History["attempts"].back()["released"] = {
                                {"source", pub.sequence},
                                {"producer", pub.point.GetValue()},
                                {"color", m_Reserved->color.GetContentRevision()}};
                            m_Reserved.reset();
                        }
                    });
            }

            void Publish(const ScenePublishReceipt& pub)
            {
                m_Adapter.Commit(pub, m_Session.GetState());
                Require(m_Queue.Owns(pub.point), "Foreign queue");
                m_Points.push_back(pub.point);
                auto& attempt = m_History["attempts"].back();
                attempt["result"] = "submitted";
                attempt["sequence"] = pub.sequence;
                m_History["publications"].push_back({{"sequence", pub.sequence},
                                                     {"revision", pub.revision},
                                                     {"point", pub.point.GetValue()},
                                                     {"bytes", pub.uploadBytes},
                                                     {"counts", pub.uploadCounts},
                                                     {"throughEdit", m_History["edits"].size()},
                                                     {"size", m_Adapter.Size()}});
                if (m_Plan.observe)
                {
                    const auto& graph = m_Execution.graph.result;
                    Require(graph.status == rg::ExecutionStatus::Submitted &&
                                graph.point == pub.point.GetValue() &&
                                graph.key.operation == m_Execution.graph.operation,
                            "Mismatched graph receipt");
                    m_History["publications"].back()["graph"] = {graph.key.graph,
                                                                 graph.key.submission};
                }
            }

            void RecordDrain(const char* reason, bool cancelled)
            {
                m_History["drained"].push_back(
                    {{"reason", reason},
                     {"sequence", m_Session.GetState().sequence},
                     {"point", m_Points.empty() ? 0 : m_Points.back().GetValue()},
                     {"throughEdit", m_History["edits"].size()},
                     {"afterAttempt", m_History["attempts"].size()},
                     {"cancelled", cancelled}});
            }

            void Collect()
            {
                m_Session.PollInto(m_Poll);
                for (const auto& work : m_Poll.geometryWork)
                {
                    const auto& pub = work.publication;
                    auto& row = m_History["publications"].at(pub.sequence - 1);
                    Require(m_Queue.Owns(pub.point) && row.at("point") == pub.point.GetValue() &&
                                row.at("revision") == pub.revision &&
                                m_History.at("scene") == pub.sceneId && row.at("work") == "pending",
                            "Mismatched or repeated delivery");
                    row["deliveredAfter"] = m_Session.GetState().sequence;
                    row["worldToClip"] = Bits(work.worldToClip);
                    row["worldToView"] = Bits(work.view.worldToView);
                    row["work"] = std::holds_alternative<GeometryWorkFailure>(work.value)
                                      ? "failed"
                                      : "available";
                    if (row["work"] == "failed")
                    {
                        row["reason"] = "work-readback";
                    }
#if ORIGO_FOUNDRY_CAPTURE
                    if (m_Plan.workCapacity)
                    {
                        row["result"] = WorkEvidence(work);
                        row["result"]["run"] = m_Ids.Run();
                    }
                    if (m_Archive)
                    {
                        m_Archive->Deliver(work);
                    }
#endif
                }
            }

            void Drain(const char* reason, bool cancelled = false)
            {
                // Poll also advances cancellation when there is no point to wait for.
                if (!m_Points.empty())
                {
                    Complete(m_Queue, m_Points.back());
                }
                const auto deadline = Clock::now() + kTimeout;
                for (;;)
                {
                    Collect();
                    const auto& settlement = m_Poll.settlement;
                    if (settlement.diagnostic &&
                        settlement.diagnostic->kind == SceneSessionErrorKind::Terminal)
                    {
                        throw std::runtime_error("Terminal scene settlement");
                    }
                    if (!settlement.cancellationPending && !settlement.geometryWorkPending &&
                        !settlement.pendingPoint && !settlement.diagnostic)
                    {
                        RecordDrain(reason, cancelled);
                        return;
                    }
                    Require(Clock::now() < deadline, "Settlement deadline");
                    std::this_thread::yield();
                }
            }

            const Plan& m_Plan;
            rhi::Device& m_Device;
            rhi::Queue& m_Queue;
            SceneSession& m_Session;
            SceneAdapter& m_Adapter;
            Json& m_History;
            ScenePollResult m_Poll;
            rg::ExecutionIds m_Ids{app::NewExecutionRun()};
            SceneExecution m_Execution{{m_Ids, 0}};
            std::vector<rhi::SyncPoint> m_Points;
            uint64_t m_OutputOperation = 0;
            std::optional<SceneViewReceipt> m_Output;
            std::optional<SceneViewReceipt> m_Reserved;
#if ORIGO_FOUNDRY_CAPTURE
            std::optional<Archive> m_Archive;
#endif
        };

        constexpr Tick kBirth = 121;
        constexpr Tick kReplacement = kBirth + 1;
        constexpr Tick kFirstSample = 119;
        constexpr Tick kLastSample = 124;

        void Advance(Replay& replay, Tick target, Json& history)
        {
            const auto& world = replay.GetWorld();
            while (world.tick < target)
            {
                const auto changes = replay.Step();
                for (const auto& c : changes.candidates)
                {
                    history["births"].push_back(
                        {world.tick, c.accepted, c.key.emitter, c.key.emission, c.key.ordinal});
                }
                for (const auto& d : changes.deaths)
                {
                    history["deaths"].push_back(
                        {world.tick, d.id, d.reason == DeathReason::Contact ? "contact" : "other",
                         d.position.y});
                }
            }
        }

        void Run(Host& host, Replay& replay, const Plan& plan, Json& history)
        {
            using enum Host::Color;
            const auto& world = replay.GetWorld();
            if (plan.IsPressure())
            {
                Advance(replay, 1, history);
                host.Pressure(world);
            }
            else if (plan.name == "bindings")
            {
                Advance(replay, kBirth, history);
                Require(world.active.size() == 1, "Expected one live object at tick 121");
                for (auto appearance : {Appearance{0, 1}, Appearance{1}, Appearance{1},
                                        Appearance{1, 0}, Appearance{1}})
                {
                    host.Render(world, appearance, Discard);
                }
                host.Render(world, {1, 1}, Output);
            }
            else if (plan.name == "odd" || plan.name == "even")
            {
                host.WarmGeometry();
                const Tick first = kFirstSample + (plan.name == "even");
                for (Tick tick = first; tick <= kLastSample; tick += 2)
                {
                    Advance(replay, tick, history);
                    host.Render(world, {}, tick == first + 2 ? Output : Discard);
                }
                Advance(replay, kLastSample, history);
            }
            else
            {
                // Keep a fallback and A for deferred output. Under color pressure retire
                // the fallback first. A remains a valid source even after slot reuse.
                const bool deferred = plan.name == "slot";
                host.Render(world, {}, deferred ? Reserve : Discard, "warm");
                Advance(replay, kBirth, history);
                host.Render(world, {}, deferred ? Output : Discard);
                host.CompleteSource();
                Advance(replay, kReplacement, history);
                host.Render(world, {}, deferred ? Discard : Output, "view",
                            plan.name != "expanded");
            }
            history["end"] = {world.tick, world.births, world.deaths, world.rejected,
                              world.active.size()};
            host.Output();
        }
    }

    void ReplayOffscreen(const Plan& plan, rhi::Device& device, const SceneShaderArtifacts& shaders)
    {
        std::ifstream recording(plan.recipe, std::ios::binary);
        recording.exceptions(std::ios::badbit | std::ios::failbit);
        std::ostringstream bytes;
        bytes << recording.rdbuf();
        std::istringstream input(bytes.str());
        Replay replay(Load(input));
        Json history{{"plan", plan.name},
                     {"capture", plan.observe},
                     {"groups", plan.workGroups},
                     {"output", nullptr}};
        if (plan.mesh)
        {
            const auto capacity = plan.mesh->experimentalCapacity;
            history["mesh"] = {
                {"schemaVersion", 1},
                {"frustumCulling", plan.mesh->frustumCulling},
                {"experimentalCapacity", capacity ? Json(*capacity) : Json(nullptr)}};
        }
        const bool slot = plan.name == "slot" || plan.name == "mapping" || plan.name == "expanded";
        const auto smallCapacity = plan.IsPressure() ? plan.PressureSlots() : 1u;
        Require(slot || plan.IsPressure() || plan.name == "odd" || plan.name == "even" ||
                    plan.name == "bindings",
                "Unknown plan");
        Require(replay.GetWorld().start.tickRate == 120 &&
                    replay.GetWorld().start.capacity == (slot ? kBurst : smallCapacity),
                "Wrong recording for plan");
        Require(fs::create_directories(plan.destination), "Use a fresh output directory");
        std::ofstream copy(plan.destination / "recipe.txt", std::ios::binary);
        copy.exceptions(std::ios::badbit | std::ios::failbit);
        copy << bytes.str();
        copy.close();
        const uint32_t instances = slot ? kBurst + (plan.name != "slot") : smallCapacity;
        const uint32_t maps = slot ? kBurst + (plan.name == "expanded") : smallCapacity;
        const SceneDesc desc{instances, 2, 2,
                             plan.IsPressure() ? plan.PressureMaps() : maps * kSections};
        history["capacity"] = {desc.instanceCapacity, desc.materialMapCapacity};
        auto scene = Take(RenderScene::Create(desc));
        SceneAdapter adapter(scene, history, plan);
        // Two cubes including directory and section records, plus Detailed readbacks.
        constexpr uint64_t kGeometryBytes = 16 * 1024;
        constexpr uint64_t kWorkBytes = 16 * 1024 * 1024;
        auto session =
            Take(SceneSession::Create(device, scene, shaders, kGeometryBytes,
                                      {plan.pairBudget.value_or(kWorkBytes), plan.workGroups}));
        Host host(plan, device, *session, adapter, history);
        std::exception_ptr failure;
        try
        {
            Run(host, replay, plan, history);
        }
        catch (...)
        {
            failure = std::current_exception();
        }
        try
        {
            host.Close();
        }
        catch (const std::exception& error)
        {
            history["closeError"] = error.what();
            if (!failure)
            {
                failure = std::current_exception();
            }
        }
        if (failure)
        {
            std::ofstream(plan.destination / "partial.json") << history.dump();
            std::rethrow_exception(failure);
        }
        std::ofstream file(plan.destination / "replay.json");
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file << history.dump() << '\n';
        file.close();
    }
}
