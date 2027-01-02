#include "Storm.h"

#include <origo/app/ExecutionRun.h>
#include <origo/app/FramePacer.h>
#include <origo/app/WindowSubmission.h>

#include <algorithm>
#include <format>
#include <imgui.h>
#include <thread>

namespace origo::foundry
{
    namespace
    {
        namespace rg = rendergraph;
        constexpr auto kDeadline = std::chrono::seconds(15);
        constexpr uint32_t kRetryMs = 5;

        Json Execution(const rg::ExecutionObservation& trace, const rhi::SyncPoint& point)
        {
            const auto& r = trace.result;
            Require(r.status == rg::ExecutionStatus::Submitted && r.point == point.GetValue() &&
                        r.key.run == trace.ids.Run() && r.key.operation == trace.operation,
                    "Missing submission");
            return {r.key.run, r.key.operation, r.key.graph, r.key.submission, r.point};
        }

        Json Source(const render::SceneViewReceipt& frame)
        {
            const auto& pub = frame.publication;
            return {pub.sceneId, pub.sequence, pub.revision, pub.point.GetValue(),
                    frame.color.GetContentRevision()};
        }

        std::optional<rhi::PresentStatus> Settle(app::WindowSubmission& output,
                                                 uint32_t* retries = nullptr)
        {
            const auto deadline = Clock::now() + kDeadline;
            while (output.IsPending())
            {
                if (auto status = output.Settle())
                    return status;
                if (retries && output.IsPending())
                    ++*retries;
                if (Clock::now() > deadline)
                    break;
                std::this_thread::yield();
            }
            return {};
        }

        void Finish(rhi::Queue& queue, std::optional<rhi::SyncPoint>& point)
        {
            constexpr auto timeout =
                std::chrono::duration_cast<std::chrono::nanoseconds>(kDeadline).count();
            if (!point)
                return;
            const auto completed = [](auto result)
            {
                const auto* status = std::get_if<rhi::CompletionStatus>(&result);
                return status && *status == rhi::CompletionStatus::Completed;
            };
            if (!queue.Owns(*point) || !completed(queue.Wait(*point, timeout)) ||
                !completed(queue.Query(*point)))
            {
                std::cerr << "Storm output not settled" << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
            point.reset();
        }

        Json Counts(const render::SceneWorkCounts& c)
        {
            return {{"allocations", c.allocations},  {"releases", c.releases},
                    {"checked", c.sectionVisits},    {"references", c.releaseReferenceVisits},
                    {"overrides", c.overrideChecks}, {"slots", c.instanceSlots},
                    {"dirty", c.dirtyInstances},     {"mapSlots", c.mapInstanceSlots},
                    {"mapSections", c.mapSections},  {"rasterSlots", c.rasterSlots},
                    {"enabled", c.enabledInstances}, {"sections", c.rasterSections},
                    {"find", c.findVisits},          {"merge", c.mergeVisits},
                    {"stats", c.statsVisits},        {"allocated", c.allocatedEntries},
                    {"retired", c.retiredEntries},   {"reclaimed", c.reclaimedEntries},
                    {"attempts", c.editAttempts},    {"failed", c.failedEdits}};
        }

        Json Inspect(const StormScene& scene)
        {
            if (!scene.selected)
                return nullptr;
            const auto& picked = *scene.selected;
            const auto id = picked.binding.instance;
            Json j = {
                {"id", picked.id},           {"picked", picked.picked},
                {"birth", picked.birth},     {"first", picked.binding.first},
                {"slot", id.GetSlot()},      {"generation", id.GetGeneration()},
                {"section", picked.section}, {"hit", {picked.hit.x, picked.hit.y, picked.hit.z}},
                {"stale", scene.stale}};
            j["candidate"] = {picked.candidate.emitter, picked.candidate.emission,
                              picked.candidate.ordinal};
            if (picked.death)
                j["death"] = *picked.death;
            if (scene.inputs)
            {
                const auto& value = *scene.inputs;
                for (int column = 0; column < 4; ++column)
                {
                    const auto v = value.objectToWorld[column];
                    j["matrix"].push_back({v.x, v.y, v.z, v.w});
                }
                j["vertex"] = {value.position.x, value.position.y, value.position.z};
                j["proof"] = {value.sequence,
                              value.revision,
                              value.mapSlot,
                              value.binding.geometry.GetSlot(),
                              value.binding.geometry.GetGeneration(),
                              value.binding.effectiveMaterial.GetSlot(),
                              value.binding.effectiveMaterial.GetGeneration(),
                              value.firstTriangle,
                              value.triangleCount};
            }
            return j;
        }
    }

    Storm::Storm(const Launch& config)
        : options(config), run(app::NewExecutionRun()), paused(config.paused)
    {
        std::string replaySource;
        std::string schedule;
        if (options.study)
        {
            study = std::make_unique<Study>(*this, replaySource, schedule);
        }
        else if (options.replay.empty())
        {
            if (options.frustum)
            {
                frustum = std::make_unique<Frustum>();
                live.emplace(Frustum::Start());
                paused = step = true;
            }
            else if (options.pressure)
            {
                pressure.emplace().budget = options.budget;
                if (!options.observe)
                {
                    pressure->plan.mode = Inspection::Off;
                }
                live.emplace(Pressure::TwoCubes());
                paused = step = true;
            }
            else
            {
                live.emplace(Start{60, 1024, 17, 4096});
            }
        }
        else
        {
            std::ifstream input(options.replay, std::ios::binary);
            auto recording = Load(input);
            if (!options.output.empty())
            {
                std::ostringstream copy;
                Save(copy, recording);
                replaySource = copy.str();
            }
            // A CPU recipe alone publishes zero through the final tick, inclusive.
            planned = recording.GetEnd() + 1;
            const auto path = fs::path(options.replay).concat(".views");
            if (fs::exists(path))
            {
                std::ifstream file(path);
                const auto data = Json::parse(file);
                // Numeric JSON conversions otherwise truncate fractional targets.
                Require(data.at("ticks").is_array() && data.at("extents").is_array(),
                        "Invalid view schedule");
                for (const auto& tick : data.at("ticks"))
                    Require(tick.is_number_unsigned(), "Invalid target tick");
                for (const auto& extent : data.at("extents"))
                {
                    Require(extent.is_array() && extent.size() == 2, "Invalid extent");
                    for (const auto& value : extent)
                        Require(value.is_number_unsigned() && value > 0 && value <= UINT32_MAX,
                                "Invalid viewport dimension");
                }
                targets = data.at("ticks").get<std::vector<Tick>>();
                extents = data.at("extents").get<std::vector<std::array<uint32_t, 2>>>();
                Require(targets.size() == extents.size() && !targets.empty() &&
                            std::ranges::is_sorted(targets) && targets.back() == recording.GetEnd(),
                        "Incomplete view schedule");
                std::ostringstream source;
                Save(source, recording);
                Require(data.at("recording") == source.str(),
                        "Schedule belongs to another recording");
                planned = targets.size();
                Require(!data.contains("schema") || data.at("schema") != "foundry.constant-work/1",
                        "Use --constant-work to replay this investigation");
                if (data.contains("frustum"))
                {
                    auto bodies = Frustum::Start();
                    bodies.Step();
                    std::ostringstream original;
                    Save(original, bodies.Stop());
                    Require(!data.contains("pressure") && original.str() == source.str() &&
                                targets.front() == 1,
                            "Invalid spatial recording");
                    frustum = std::make_unique<Frustum>();
                    frustum->LoadPlan(data.at("frustum"), targets.size());
                }
                else if (data.contains("pressure"))
                {
                    std::ostringstream original;
                    auto cubes = Pressure::TwoCubes();
                    cubes.Step();
                    Save(original, cubes.Stop());
                    Require(original.str() == source.str() && targets.front() == 1,
                            "Pressure requires frozen Two Cubes");
                    pressure.emplace().LoadPlan(data.at("pressure"), targets.size());
                }
                if (!options.output.empty())
                    schedule = data.dump();
            }
            Require(options.replay.extension() != ".pressure" || pressure,
                    "Missing pressure schedule");
            Require(options.replay.extension() != ".frustum" || frustum,
                    "Missing spatial schedule");
            Require(!options.hideControls || !frustum, "Frustum replay requires controls");
            replay.emplace(std::move(recording));
        }
        Require(pressure || !(options.mesh || options.offscreen),
                "Mesh and offscreen require Work Under Pressure");
        stage = std::make_unique<StormScene>(State().start.capacity, pressure.has_value() || study,
                                             frustum.get(), study ? Study::kSection : 1);
        if (!options.output.empty())
        {
            Require(fs::create_directories(options.output), "Choose a new output directory");
            for (auto* file : {&journal, &checkpoints})
                file->exceptions(std::ios::badbit | std::ios::failbit);
            journal.open(options.output / "journal.jsonl");
            checkpoints.open(options.output / "ticks.txt");
            Json header = {{"run", run},
                           {"capacity", State().start.capacity},
                           {"observe", options.observe},
                           {"mode", "live"}};
            if (study)
            {
                header["study"] = Json::parse(schedule);
            }
            if (frustum)
            {
                header["frustum"] = {{"version", 1}, {"maps", kSpatialMaps}};
            }
            if (pressure)
            {
                header["pressure"] = {{"version", 2},
                                      {"budget", pressure->budget},
                                      {"maps", kMaps},
                                      {"target", options.offscreen ? "offscreen" : "window"},
                                      {"path", options.mesh ? "mesh" : "direct"}};
            }
            if (options.hideControls)
                header["hideControls"] = true;
            if (replay)
            {
                header["mode"] = targets.empty() ? "perTick" : "scheduled";
                header["planned"] = planned;
                std::ofstream copy;
                copy.exceptions(std::ios::failbit | std::ios::badbit);
                copy.open(options.output / "recording.txt");
                copy << replaySource;
                copy.close();
                if (!schedule.empty())
                {
                    // Seal the complete input before the first view, including paused repeats.
                    header["scheduleSha256"] = Digest(std::as_writable_bytes(std::span(schedule)));
                    copy.open(options.output / "recording.txt.views", std::ios::binary);
                    copy << schedule;
                    copy.close();
                }
            }
            WriteCheckpoint(checkpoints, State(), {});
            Log(header);
        }
    }

    void Storm::Log(const Json& item)
    {
        if (journal.is_open())
            journal << item.dump() << std::endl;
    }

    void Storm::SavePrefix(const fs::path& path) const
    {
        auto copy = *live;
        auto recording = copy.Stop();
        Require(!plan.empty() && plan.back() == recording.GetEnd(), "Unpublished tail");
        const auto views = fs::path(path).concat(".views");
        Require(!fs::exists(path) && !fs::exists(views), "Recording already exists");
        std::ostringstream stream;
        Save(stream, recording);
        std::ofstream file;
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.open(views);
        Json schedule{{"ticks", plan}, {"extents", extents}, {"recording", stream.str()}};
        if (pressure)
        {
            schedule["pressure"] = pressure->Schedule();
        }
        if (frustum)
        {
            schedule["frustum"] = frustum->Schedule();
        }
        file << schedule;
        file.close();
        file.open(path);
        file << stream.str();
        file.close();
    }

    void Storm::SaveRequested()
    {
        if (!save)
        {
            return;
        }
        save = false;
        const auto stem = (frustum    ? "frustum-"
                           : pressure ? "pressure-"
                                      : "storm-") +
                          std::to_string(run) + "-" + std::to_string(sequence);
        const auto extension = frustum ? ".frustum" : pressure ? ".pressure" : ".txt";
        auto path = stem + extension;
        for (uint32_t i = 1; fs::exists(path) || fs::exists(path + ".views"); ++i)
        {
            path = stem + "-" + std::to_string(i) + extension;
        }
        SavePrefix(path);
        notice = path;
        if (next)
        {
            next->replay = path;
        }
    }

    void Storm::Queue(const Intent& intent)
    {
        Require(live.has_value(), "Replay is read only");
        const auto serial = live->Commit(intent);
        pending = true;
        if (options.diagnostics)
            std::cout << "Storm queued event=" << serial << " tick=" << State().tick + 1
                      << std::endl;
    }

    void Storm::Advance()
    {
        const auto& world = State();
        Tick target = world.tick;
        const auto now = Clock::now();
        if (replay)
        {
            target = targets.empty() ? world.tick + (sequence ? 1 : 0)
                                     : targets.at(static_cast<size_t>(sequence));
        }
        else if (step)
        {
            ++target;
            step = false;
        }
        else if (!paused)
        {
            constexpr double kCatchUp = 4;
            const double elapsed =
                resetClock ? 0 : std::chrono::duration<double>(now - last).count();
            credit += elapsed * world.start.tickRate;
            discarded += std::max(0., credit - kCatchUp) / world.start.tickRate;
            credit = std::min(credit, kCatchUp);
            const auto ticks = static_cast<uint32_t>(credit);
            target += ticks;
            credit -= ticks;
        }
        last = now;
        resetClock = paused;
        if (paused)
            credit = 0;
        while (world.tick < target)
        {
            const auto changes = live ? live->Step() : replay->Step();
            pending = false;
            if (checkpoints.is_open())
                WriteCheckpoint(checkpoints, world, changes);
            for (const auto& death : changes.deaths)
            {
                for (auto* ref : {&stage->selected, &stage->bookmark})
                {
                    if (*ref && (*ref)->id == death.id)
                        (*ref)->death = world.tick;
                }
            }
            peak = std::max<uint64_t>(peak, world.active.size());
            const auto transient = [](const Object& o)
            { return o.lifetime || o.gravity > 0 || o.velocity.y < 0; };
            if (std::ranges::any_of(changes.candidates,
                                    [&](const Candidate& c)
                                    {
                                        const auto* o = world.Find(c.accepted);
                                        return o && transient(*o);
                                    }))
            {
                lastEmission = world.tick;
                drained.reset();
                recovery.reset();
            }
            // The baseline consists of persistent, non-descending objects.
            if (lastEmission && !drained && std::ranges::none_of(world.active, transient))
            {
                drained = world.tick;
            }
        }
    }

    void Storm::Collect(render::SceneSession& session, bool closing)
    {
        const bool measured = journal.is_open() && stage->scene.BeginWorkCounts();
        const auto result = session.Poll();
        if (study && !study->sealed)
            Log({{"poll", sequence},
                 {"deliveries", result.geometryWork.size()},
                 {"closing", closing}});
        if (measured)
        {
            const auto counts = stage->scene.EndWorkCounts();
            if (counts && counts->reclaimedEntries)
                Log({{"after", sequence}, {"reclaimed", counts->reclaimedEntries}});
        }
        for (const auto& work : result.geometryWork)
        {
            const auto& publication = work.publication;
            Require(publication.sceneId == session.GetState().sceneId &&
                        publication.sequence > workSequence && publication.sequence <= sequence,
                    "Wrong observation owner");
            workSequence = publication.sequence;
            if (study)
            {
                study->Deliver(*this, work, closing);
                continue;
            }
            if (frustum)
            {
                frustum->Deliver(*this, work, closing);
                continue;
            }
            if (pressure)
            {
                pressure->Deliver(*this, work, closing);
                continue;
            }
            const auto* details = std::get_if<render::GeometryWorkDetails>(&work.value);
            consumed = 0;
            if (!details)
            {
                ++absentWork;
                Log({{"failedWork", workSequence}});
                continue;
            }
            const auto& stats = details->statistics;
            Require(stats.observedSequence == workSequence, "Wrong work sequence");
            Json items = Json::array();
            for (uint32_t i = 0; i < stats.effectiveCount; ++i)
            {
                const auto& c = details->checks.at(i);
                if (c.status == render::GeometryWorkStatus::Success)
                    ++consumed;
                if (journal.is_open())
                    items.push_back({c.instanceSlot, c.instanceGeneration, c.sectionIndex,
                                     c.mapSlot, c.geometrySlot, c.geometryGeneration,
                                     c.materialSlot, c.materialGeneration, c.firstTriangle,
                                     c.triangleCount, static_cast<uint32_t>(c.status),
                                     c.worldPosition.x, c.worldPosition.y, c.worldPosition.z});
            }
            Log({{"work", workSequence},
                 {"point", publication.point.GetValue()},
                 {"closing", closing},
                 {"tested", stats.testedInstances},
                 {"passed", stats.passedInstances},
                 {"requested", stats.requestedCount},
                 {"effective", stats.effectiveCount},
                 {"consumed", consumed},
                 {"capacity", work.capacity},
                 {"dropped", stats.droppedCount},
                 {"overflow", stats.overflow},
                 {"fallbacks", stats.numericFallbacks},
                 {"invalid", stats.invalidInputs + stats.invalidWorkItems},
                 {"items", std::move(items)}});
            if (closing)
                std::cout << "Storm closing work=" << workSequence << " consumed=" << consumed
                          << std::endl;
        }
    }

    void Storm::Draw(app::Window& window, rhi::Device& device, rhi::Swapchain& chain,
                     app::ImGuiSession& ui, render::SceneSession& session)
    {
        app::WindowSubmission output(device, chain, "Geometry Storm");
        auto& queue = device.GetGraphicsQueue();
        app::FramePacer pacer({});
        while (true)
        {
            bool close = false;
            // A drag and release can arrive in one pump, before ImGui starts another frame.
            const auto moved = [&](int x, int y)
            {
                constexpr int kClickRadius = 5;
                if (press && (!InViewport({x, y}) || std::abs(press->x - x) > kClickRadius ||
                              std::abs(press->y - y) > kClickRadius))
                    press.reset();
            };
            for (const auto& event : window.PumpEvents())
            {
                if (!options.hideControls)
                    app::FeedImGuiInput(ImGui::GetIO(), event);
                if (const auto* key = std::get_if<platform::KeyChanged>(&event);
                    study && paused && key && key->pressed && key->key == platform::Key::Enter)
                    step = true;
                if (std::holds_alternative<platform::WindowCloseRequested>(event) ||
                    std::holds_alternative<platform::WindowThreadQuit>(event))
                    close = true;
                if (const auto* button = std::get_if<platform::PointerButtonChanged>(&event);
                    button && button->button == platform::PointerButton::Left)
                {
                    const glm::ivec2 point{button->x, button->y};
                    if (button->pressed)
                    {
                        press.reset();
                        if (live && !pressure && !frustum && InViewport(point))
                        {
                            press = point;
                        }
                    }
                    else
                    {
                        moved(button->x, button->y);
                        if (press)
                            clicks.push_back({*press, point});
                        press.reset();
                    }
                }
                if (const auto* move = std::get_if<platform::PointerMoved>(&event))
                    moved(move->x, move->y);
                // Win32 also reports capture loss after a normal release. Cancel only
                // an unfinished press here. Focus and resize invalidate queued clicks too.
                if (std::holds_alternative<platform::PointerCaptureLost>(event) ||
                    std::holds_alternative<platform::PointerLeft>(event))
                    press.reset();
                if (std::holds_alternative<platform::FocusChanged>(event))
                {
                    press.reset();
                    clicks.clear();
                }
                if (std::holds_alternative<platform::WindowMinimized>(event))
                    output.RequestRebuild();
            }
            if (close)
            {
                next.reset();
            }
            if (close || next || (end && options.exitAtEnd))
            {
                std::cout << "Storm close paused=" << paused
                          << " selected=" << (stage->selected ? stage->selected->id : 0)
                          << " last=" << sequence << " collected=" << workSequence
                          << " outputPending=" << outputPoint.has_value() << std::endl;
                Finish(queue, outputPoint);
                return;
            }
            // Pause on the already presented image. A step consumes exactly one
            // target and never inserts a collection inside the budget pair.
            if (study && paused && sequence && !end && !step && !output.NeedsRebuild())
            {
                window.WaitForEvents();
                continue;
            }
            if (end && !frustum && !study)
            {
                Finish(queue, outputPoint);
                Collect(session, false);
                window.WaitForEvents();
                continue;
            }
            const auto size = window.GetClientExtent();
            const auto info = chain.GetInfo();
            if (size.width != info.extent.width || size.height != info.extent.height)
                output.RequestRebuild();
            if (output.NeedsRebuild())
            {
                press.reset();
                clicks.clear();
                resetClock = true;
                Finish(queue, outputPoint);
                if (!size.width || !size.height)
                {
                    window.WaitForEvents();
                    continue;
                }
                if (Check(chain.Rebuild({size.width, size.height})) == rhi::RebuildStatus::Deferred)
                {
                    window.WaitForEvents(kRetryMs);
                    continue;
                }
                output.OnRebuilt();
                pacer.Reset(Clock::now());
                continue;
            }
            const auto now = Clock::now();
            const auto timing = pacer.Plan(now, {.wantsFrame = true});
            if (!timing.frameDue)
            {
                window.WaitForEventsWithTimeout(app::EventWaitTimeout(now, timing.wakeDeadline));
                continue;
            }
            pacer.OnFrameStarted(now);
            if (WindowFrame(device, session, output, info, options.hideControls ? nullptr : &ui))
                window.WaitForEvents(100);
        }
    }

    bool Storm::WindowFrame(rhi::Device& device, render::SceneSession& session,
                            app::WindowSubmission& output, const rhi::SwapchainInfo& info,
                            app::ImGuiSession* ui)
    {
        Finish(device.GetGraphicsQueue(), outputPoint);
        // Both capacities use the same pair. The optional late-collection
        // plan moves the pair to the crossing and the removal, without
        // ever retaining a color, skipping completion, or waiting on Work.
        if (end || (study ? sequence != (options.afterRemoval ? 2u : 1u)
                          : !pressure || !pressure->Deferred()))
        {
            if (!study || !study->sealed)
                Collect(session, false);
            if (study && end)
                study->Seal(*this);
        }
        if (auto skipped = output.Acquire())
        {
            if (pressure && journal.is_open())
                Log({{"acquire", static_cast<int>(*skipped)},
                     {"after", sequence},
                     {"generation", info.generation}});
            return false;
        }

        return DrawFrame(device, session, &output, &info, ui);
    }

    void Storm::WritePressure(rhi::Device& device, render::SceneSession& session,
                              render::SceneViewReceipt& frame, rg::ExecutionObservation& trace,
                              rhi::Extent2D size)
    {
        // Only explicit file replay reads back the composed image. A window never borrows it.
        const rhi::TextureDesc desc{
            size.width, size.height, rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySource, "Pressure replay"};
        auto image = Check(device.CreateTexture(desc));
        rg::ImportedResource target(image.GetHandle());
        rg::Graph graph;
        auto version =
            graph.ImportTexture(desc.debugName, image.GetHandle(), desc, target.GetSnapshot());
        std::vector<rg::ImportBinding> imports{{version.GetResourceIndex(), target}};
        std::vector<rg::PassCallback> callbacks;
        const auto [color, source] = Check(session.AddCompositePass(
            graph, imports, callbacks, frame.color,
            {version, size, desc.format, render::SceneOutputEncoding::Srgb}));
        auto& queue = device.GetGraphicsQueue();
        const auto producer = source.state.get().GetLastUse();
        const auto compiled = Check(graph.Compile({.attachmentLoadStore = true}));
        const auto& ranges = compiled.GetResources()[source.resource].initial.ranges;
        Require(producer && queue.Owns(*producer) &&
                    producer->GetValue() == frame.publication.point.GetValue() &&
                    ranges.size() == 1 &&
                    ranges.front().contentRevision == frame.color.GetContentRevision(),
                "Wrong replay color");
        const auto footprint = Check(device.GetCopyFootprint(desc));
        rg::CapturePool pool(device, {1, footprint.sizeBytes});
        const std::array requests{
            rg::CaptureRequest{color.token, rg::PassBoundary::After, rg::TextureRange{}}};
        auto batch = Check(rg::RecordOffscreen(compiled, device, imports, callbacks, nullptr, pool,
                                               requests, &trace));
        const auto cancel = [&]
        {
            const auto deadline = Clock::now() + kDeadline;
            while (auto error = batch.Cancel())
            {
                if (!batch.HasPendingList())
                    throw std::runtime_error(rhi::FormatError(*error));
                if (Clock::now() > deadline)
                    std::_Exit(EXIT_FAILURE);
                std::this_thread::yield();
            }
        };
        if (const auto error = batch.GetRecordingError())
        {
            cancel();
            throw std::runtime_error(rhi::FormatError(*error));
        }
        auto result = batch.Submit(&trace);
        if (batch.HasPendingList())
            cancel();
        auto submitted = Check(std::move(result));
        std::optional ready{submitted.point};
        Finish(queue, ready);
        Require(submitted.captures.size() == 1, "Missing replay output");
        auto pixels = Check(submitted.captures.front().Read());
        Require(queue.Owns(pixels.point) && pixels.point.GetValue() == submitted.point.GetValue() &&
                    pixels.extent && pixels.extent->width == size.width &&
                    pixels.extent->height == size.height &&
                    pixels.bytes.size() == 4ull * size.width * size.height,
                "Wrong replay image");
        const auto name = std::format("color-{}.rgba", sequence);
        std::ofstream file;
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.open(options.output / name, std::ios::binary);
        file.write(reinterpret_cast<const char*>(pixels.bytes.data()), pixels.bytes.size());
        file.close();
        Log({{"output", sequence},
             {"producer", producer->GetValue()},
             {"point", submitted.point.GetValue()},
             {"execution", Execution(trace, submitted.point)},
             {"source", Source(frame)},
             {"present", nullptr},
             {"ui", 0},
             {"file", name},
             {"sha256", Digest(pixels.bytes)}});
    }

    void Storm::ReplayPressure(rhi::Device& device, render::SceneSession& session)
    {
        while (!end)
        {
            if (!pressure->Deferred())
                Collect(session, false);
            DrawFrame(device, session, nullptr, nullptr, nullptr);
        }
    }

    bool Storm::DrawFrame(rhi::Device& device, render::SceneSession& session,
                          app::WindowSubmission* output, const rhi::SwapchainInfo* swap,
                          app::ImGuiSession* ui)
    {
        auto& queue = device.GetGraphicsQueue();
        const auto& world = State();
        const auto size =
            swap ? swap->extent : rhi::Extent2D{extents.at(sequence)[0], extents.at(sequence)[1]};
        std::optional<render::SceneViewReceipt> frame;
        std::optional<devtools::ImGuiDrawPass> overlay;
        std::vector<rg::ImportBinding> imports;
        std::vector<rg::PassCallback> callbacks;
        try
        {
            const std::array extent{size.width, size.height};
            if (!end && !study && !targets.empty())
                Require(extents.at(sequence) == extent, "Replay viewport differs");
            if (ui)
                Frame(*ui, swap->extent);
            else
                SetView(size);
            // A scene color lease is single-use. Once settled, show the investigation
            // independently of the measured scene and its observation schedule.
            if ((frustum && !frustum->publish) || (study && end))
            {
                rg::Graph graph;
                const auto target = graph.ImportAcquiredTexture(
                    "Investigation",
                    {size.width, size.height, swap->format, rhi::TextureUsage::ColorAttachment},
                    {});
                const auto clear =
                    graph.AddPass("Investigation background", rg::PassKind::Graphics);
                const auto background =
                    graph.UseAttachment(clear, target, {}, {.clearColor = {.012f, .02f, .04f, 1}});
                overlay = ui->GetRenderer().AddDrawPass(
                    {graph, imports, callbacks}, background.version, swap->format, swap->extent,
                    *ImGui::GetDrawData(), "Investigation controls");
                Require(overlay.has_value(), "Missing investigation");
                graph.Export(overlay->output.version, {rg::Usage::Present}, rg::TextureRange{});
                auto compiled = Check(graph.Compile({.attachmentLoadStore = true}));
                outputPoint = output->Submit(compiled, imports, callbacks);
                Require(Settle(*output).has_value(), "Missing investigation output");
                SaveRequested();
                return !next && !ImGui::IsAnyItemActive();
            }
            if (study)
                step = false;
            Advance();
            Json edits = Json::array();
            const auto before = Clock::now();
            const bool counted = journal.is_open() && stage->scene.BeginWorkCounts();
            if (!frustum)
            {
                stage->Apply(world, sequence + 1, edits);
            }
            const auto edited = Clock::now();
            render::SceneViewRequest request{view};
            if (study)
            {
                study->Prepare(*this, session, request);
            }
            else if (frustum)
            {
                frustum->Prepare(*this, request, edits);
            }
            else if (pressure)
            {
                pressure->Prepare(*this, session, request, edits);
            }
            else if (options.observe && !world.active.empty())
            {
                request.geometryWork =
                    render::GeometryWorkRequest{render::GeometryWorkInspection::Detailed, false};
            }
            if (!pressure && !frustum && !study)
            {
                request.bindingInputs = stage->Inspect();
            }
            std::optional<render::SceneExecution> primary;
            std::optional<rg::ExecutionObservation> destination;
            if (pressure && journal.is_open())
            {
                const auto operation = ids.Next();
                primary.emplace(render::SceneExecution{{ids, operation}});
                destination.emplace(ids, operation);
            }
            auto submitted = session.SubmitView(request, study     ? study->Primary()
                                                         : primary ? &*primary
                                                                   : nullptr);
            const auto counts = counted ? stage->scene.EndWorkCounts() : std::nullopt;
            const auto micros =
                std::chrono::duration<double, std::micro>(Clock::now() - before).count();
            frame.emplace(Check(std::move(submitted)));
            const auto& pub = frame->publication;
            Require(pub.sequence == sequence + 1 &&
                        pub.revision == session.GetState().publishedRevision &&
                        queue.Owns(pub.point),
                    "Publication mismatch");
            sequence = pub.sequence;
            if (request.geometryWork &&
                frame->geometryWorkStatus != render::GeometryWorkObservationStatus::Submitted)
                ++absentWork;
            if (live)
            {
                plan.push_back(world.tick);
                extents.push_back(extent);
            }
            if (drained && !recovery)
                recovery = sequence;
            Json pressureView;
            if (study)
            {
                pressureView = study->Record(*this, queue, *frame);
            }
            else if (frustum)
            {
                pressureView = frustum->Record(*this, *frame);
            }
            else if (pressure)
            {
                pressureView = pressure->Record(*this, *frame);
            }
            else
            {
                stage->Published(pub);
            }
            Require(frame->mesh.has_value() == options.mesh, "Unexpected render path");
            if (frame->mesh)
            {
                const auto& mesh = *frame->mesh;
                Require(mesh.capacity == pressure->plan.capacity && !mesh.frustumCulling &&
                            mesh.indirectDraws == (mesh.capacity ? 1u : 0u) &&
                            !frame->raster.draws && !frame->raster.triangles &&
                            !view.directionalLight,
                        "Wrong Mesh receipt");
                indirectDraws = mesh.indirectDraws;
            }
            drawn = frame->raster.draws;
            uploaded = pub.uploadBytes;
            const bool terminalPressure =
                pressure && replay && sequence == planned && !options.exitAtEnd;
            if (journal.is_open())
            {
                Json row = {
                    {"sequence", sequence},
                    {"scene", pub.sceneId},
                    {"revision", pub.revision},
                    {"tick", world.tick},
                    {"peak", peak},
                    {"live", world.active.size()},
                    {"draws", drawn},
                    {"point", pub.point.GetValue()},
                    {"upload", uploaded},
                    {"tables", pub.uploadCounts},
                    {"editUs", std::chrono::duration<double, std::micro>(edited - before).count()},
                    {"prepareUs", micros},
                    {"edits", std::move(edits)},
                    {"pick", Inspect(*stage)},
                    {"extent", {size.width, size.height}},
                    {"workStatus", static_cast<int>(frame->geometryWorkStatus)}};
                if (study)
                    row["study"] = std::move(pressureView);
                if (frustum)
                {
                    row["frustum"] = std::move(pressureView);
                }
                if (pressure)
                {
                    row["pressure"] = std::move(pressureView);
                    row["execution"] = Execution(primary->graph, pub.point);
                    row["color"] = frame->color.GetContentRevision();
                    row["triangles"] = frame->raster.triangles;
                    row["lit"] = request.view.directionalLight.has_value();
                    if (frame->mesh)
                    {
                        const auto& mesh = *frame->mesh;
                        row["mesh"] = {
                            {"capacity", mesh.capacity},
                            {"cull", mesh.frustumCulling},
                            {"mayTruncate", mesh.mayTruncate},
                            {"indirectDraws", mesh.indirectDraws},
                            {"experimental", request.mesh->experimentalCapacity.has_value()}};
                    }
                    if (terminalPressure)
                    {
                        row["terminalPanel"] = true;
                    }
                }
                if (counted && counts)
                    row["counts"] = Counts(*counts);
                if (lastEmission)
                    row["lastEmission"] = *lastEmission;
                if (drained)
                    row["drained"] = *drained;
                if (recovery)
                    row["recovery"] = *recovery;
                if (stage->bookmark)
                    row["bookmark"] = stage->bookmark->id;
                Log(row);
            }
            if (terminalPressure)
            {
                // Compose the final overlay with the final color, exactly once.
                // An unobserved publication has nothing to wait for here.
                if (frame->geometryWorkStatus == render::GeometryWorkObservationStatus::Submitted)
                {
                    std::optional ready{pub.point};
                    Finish(queue, ready);
                    Collect(session, false);
                    Require(workSequence == sequence, "Missing final Work delivery");
                }
                pressure->pinned.reset();
                end = true;
                Frame(*ui, swap->extent);
            }
            if (!output)
            {
                WritePressure(device, session, *frame, *destination, size);
                end = sequence == planned && replay->IsComplete();
                return false;
            }
            rg::Graph graph;
            auto target = graph.ImportAcquiredTexture(
                "Storm window",
                {size.width, size.height, swap->format, rhi::TextureUsage::ColorAttachment}, {});
            auto [color, source] = Check(session.AddCompositePass(
                graph, imports, callbacks, frame->color,
                {target, swap->extent, swap->format, render::SceneOutputEncoding::Srgb}));
            const auto producer = source.state.get().GetLastUse();
            Require(producer && queue.Owns(*producer) &&
                        producer->GetValue() == pub.point.GetValue(),
                    "Wrong scene producer");
            if (!options.hideControls)
            {
                overlay = ui->GetRenderer().AddDrawPass({graph, imports, callbacks}, color.version,
                                                        swap->format, swap->extent,
                                                        *ImGui::GetDrawData(), "Storm controls");
                Require(overlay.has_value(), "Missing controls");
            }
            graph.Export(overlay ? overlay->output.version : color.version, {rg::Usage::Present},
                         rg::TextureRange{});
            auto compiled = Check(graph.Compile({.attachmentLoadStore = true}));
            const auto& ranges = compiled.GetResources()[source.resource].initial.ranges;
            Require(ranges.size() == 1 &&
                        ranges[0].contentRevision == frame->color.GetContentRevision(),
                    "Wrong color revision");
            outputPoint = output->Submit(compiled, imports, callbacks, nullptr, nullptr,
                                         study         ? study->Output()
                                         : destination ? &*destination
                                                       : nullptr);
            if (study)
                study->Bind(*this, queue, *frame);
            uint32_t retries = 0;
            const auto status = Settle(*output, destination ? &retries : nullptr);
            Require(status.has_value(), "Missing presentation result");
            if (study)
                study->Present(sequence, *status);
            Json result = {{"output", sequence},
                           {"producer", producer->GetValue()},
                           {"point", outputPoint->GetValue()},
                           {"ui", overlay ? overlay->drawCount : 0},
                           {"present", static_cast<int>(*status)},
                           {"generation", swap->generation}};
            if (destination)
            {
                result["execution"] = Execution(*destination, *outputPoint);
                result["source"] = Source(*frame);
                result["retries"] = retries;
            }
            Log(result);
            if (options.diagnostics)
            {
                std::cout << "Storm frame=" << sequence << " tick=" << world.tick
                          << " paused=" << paused << " live=" << world.active.size()
                          << " picked=" << (stage->selected ? stage->selected->id : 0)
                          << " stale=" << stage->stale << " scene=" << pub.sceneId
                          << " producer=" << pub.point.GetValue()
                          << " generation=" << swap->generation
                          << " work=" << static_cast<int>(frame->geometryWorkStatus)
                          << " ui=" << (overlay ? overlay->drawCount : 0)
                          << " output=" << outputPoint->GetValue() << std::endl;
            }
            SaveRequested();
            if (replay && replay->IsComplete() && sequence == planned)
            {
                end = true;
                std::cout << "Storm replay end " << sequence << std::endl;
            }
        }
        catch (...)
        {
            // All graph inputs and both leases remain in scope through cancellation.
            try
            {
                if (output)
                    Settle(*output);
                Finish(queue, outputPoint);
            }
            catch (...)
            {
                if (outputPoint)
                    std::_Exit(EXIT_FAILURE);
            }
            if (output && output->IsPending())
                std::_Exit(EXIT_FAILURE);
            throw;
        }
        return false;
    }
}
