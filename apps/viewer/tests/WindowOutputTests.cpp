#include "GraphCommandTests.h"

#include <origo/viewer/OrbitCamera.h>
#include "../ViewerWork.h"
#include "../SceneShaders.h"
#include "../SceneSelection.h"
#include "../ViewerAdapters.h"
#include "../ViewerDiagnostics.h"
#include "../ViewerError.h"
#include <origo/viewer/ViewerScene.h>
#include "../WindowCameraInput.h"
#include "../WindowConditions.h"
#include "../WindowDiagnostics.h"
#include "../WindowOutput.h"
#include "../WindowSchedule.h"
#if ORIGO_VIEWER_LIVE
#include "../LiveWork.h"
#endif
#if ORIGO_VIEWER_CAPTURE
#include "../WindowCapture.h"
#include "../SceneEvidence.h"
#ifdef ORIGO_TEST_SNAPSHOT_IO
#include <origo/capture/Package.h>
#endif
#endif
#if ORIGO_VIEWER_PROFILING
#include "../ViewerProfile.h"
#include "../WindowProfile.h"
#include "../WindowTiming.h"
#include <origo/app/GraphProfile.h>
#include <nlohmann/json.hpp>
#endif

#include <origo/app/ImGuiSession.h>
#include <origo/core/Bytes.h>
#include <origo/core/Platform.h>
#include <origo/core/Require.h>
#include <origo/rhi/test/AllocationCounter.h>
#include <origo/rhi/test/TestDevice.h>

#include <glm/geometric.hpp>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace origo::viewer
{
    namespace tests
    {
        struct ViewerSceneTestAccess
        {
            static void CheckIdentityAfterReorder()
            {
                auto scene = ViewerScene::CreateProbeFixture();
                const auto [left, right] = scene.GetFixture();
                core::Require(scene.Select(right), "Could not select Right");
                std::ranges::reverse(scene.m_Instances);
                core::Require(scene.GetInstances().front().id == right &&
                                  scene.GetSelected().id == right &&
                                  scene.GetInstanceName(left) == "left" &&
                                  scene.GetInstanceName(right) == "right",
                              "reordering must preserve selection and diagnostic identity");
                const auto other = ViewerScene::CreateProbeFixture();
                core::Require(!scene.Select(other.GetFixture().right) &&
                                  scene.GetSelected().id == right &&
                                  scene.GetInstanceName({}) == "unknown",
                              "lookup must reject foreign and unknown instance IDs");
                core::Require(!scene.SetSelectedTranslation({5, 0, 0}) &&
                                  scene.FindInstance(right)->GetTranslation() ==
                                      glm::vec3(5, 0, 0) &&
                                  scene.FindInstance(left)->GetTranslation() == glm::vec3(-2, 0, 0),
                              "editing after reorder must address the selected instance");
                const auto requests = scene.GetProbeRequests();
                core::Require(requests[0].instance == left && requests[0].sectionIndex == 0 &&
                                  requests[1].instance == left && requests[1].sectionIndex == 1 &&
                                  requests[2].instance == right && requests[2].sectionIndex == 0 &&
                                  requests[3].instance == right && requests[3].sectionIndex == 1,
                              "probe identity must follow the fixed key and section sequence");
            }
        };
    }

    namespace
    {
        void CheckCourtyardAssembly()
        {
            auto scene = ViewerScene::CreateCourtyard();
            const auto instances = scene.GetInstances();
            core::Require(!scene.IsFixture() && instances.size() == 9 &&
                              scene.GetMaterials().size() == 8,
                          "Unexpected courtyard instance or palette count");
            const auto find = [&](std::string_view name) -> const SceneInstance&
            {
                const auto found = std::ranges::find(instances, name, &SceneInstance::name);
                core::Require(found != instances.end(), "Missing named courtyard instance");
                return *found;
            };
            const auto& ring = find("standing-ring");
            const auto& block = find("amber-block");
            const auto& foregroundBlock = find("echo-block");
            const auto& orb = find("porcelain-orb");
            const auto& foregroundOrb = find("echo-orb");
            const auto& ringPlinth = find("ring-plinth");
            const auto& paving = find("paving");
            const std::array versions{paving.geometry, ringPlinth.geometry, ring.geometry,
                                      block.geometry, orb.geometry};
            for (const auto version : versions)
            {
                core::Require(std::ranges::count(versions, version) == 1,
                              "Each courtyard shape needs a distinct geometry version");
            }
            core::Require(ringPlinth.geometry == find("orb-plinth").geometry &&
                              ringPlinth.geometry == find("block-plinth").geometry &&
                              block.geometry == foregroundBlock.geometry &&
                              orb.geometry == foregroundOrb.geometry,
                          "Repeated plinths, blocks, and orbs must share geometry");
            core::Require(paving.overrides.size() == 1 && ringPlinth.overrides.size() == 3 &&
                              block.overrides.size() == 6 && !block.overrides[4] &&
                              foregroundBlock.overrides[4].has_value() &&
                              foregroundOrb.overrides[0].has_value(),
                          "Courtyard section layout or material accents are missing");
            const auto shared = scene.GetScene().DestroyGeometry(block.geometry);
            core::Require(shared && shared->kind == render::SceneErrorKind::InUse,
                          "Shared mesh lost its live instance references");
            core::Require(scene.GetSelected().id == ring.id,
                          "The standing ring must be selected at startup");
            core::Require(scene.Select(block.id), "Could not select courtyard block");
            const auto probes = scene.GetProbeRequests();
            core::Require(probes.size() == 4 && probes.front().instance == block.id &&
                              probes.back().sectionIndex == 3,
                          "Default courtyard probes must respect the session budget");
            const auto accent = *foregroundBlock.overrides[4];
            core::Require(!scene.SetSelectedMaterialOverride(5, accent) &&
                              block.overrides[5] == accent && !foregroundBlock.overrides[5],
                          "Material edits must not affect instances sharing the geometry");
            const auto last = scene.GetProbeRequests(5);
            core::Require(last.size() == 1 && last.front().instance == block.id &&
                              last.front().sectionIndex == 5,
                          "A material edit must be able to probe any section of the selected mesh");
            const auto previous = block.transform;
            const glm::vec3 moved = block.GetTranslation() + glm::vec3(0.25f, 0, 0);
            core::Require(!scene.SetSelectedTranslation(moved) && block.GetTranslation() == moved &&
                              previous[0] == block.transform[0] &&
                              previous[1] == block.transform[1] &&
                              previous[2] == block.transform[2],
                          "A translation edit must preserve the sculpture's rotation and scale");
        }

        void CheckCourtyardAnimation()
        {
            auto scene = ViewerScene::CreateCourtyard();
            const auto instances = scene.GetInstances();
            const auto amber = std::ranges::find(instances, "amber-block", &SceneInstance::name);
            core::Require(amber != instances.end(), "Could not find the animated sculpture");
            const auto ring = scene.GetSelected().id;
            const auto rest = amber->transform;
            std::vector<glm::mat4> initial;
            for (const auto& instance : instances)
            {
                initial.push_back(instance.transform);
            }
            core::Require(scene.GetAnimationPhaseSeconds() == 0 &&
                              !scene.IsAnimationSelectionPaused() && !scene.SetAnimationTime(4) &&
                              scene.GetAnimationPhaseSeconds() == 4,
                          "Could not sample the quarter-turn pose");
            const auto quarterTurn = amber->transform;
            for (int i = 0; i < 3; ++i)
            {
                const auto column = rest[i];
                const glm::vec4 expected{column.z, column.y, -column.x, column.w};
                core::Require(glm::length(quarterTurn[i] - expected) < 1e-6f,
                              "The sculpture must rotate upright without changing scale");
            }
            core::Require(quarterTurn[3] == rest[3] && !scene.SetAnimationTime(20) &&
                              amber->transform == quarterTurn,
                          "A fixed pose must preserve the center and repeat every sixteen seconds");
            for (size_t i = 0; i < instances.size(); ++i)
            {
                core::Require(instances[i].id == amber->id || instances[i].transform == initial[i],
                              "The animation must not affect another instance");
            }
            core::Require(scene.Select(amber->id) && scene.IsAnimationSelectionPaused() &&
                              !scene.AdvanceAnimation(2) && scene.GetAnimationPhaseSeconds() == 4 &&
                              amber->transform == quarterTurn,
                          "Selecting the sculpture must hold its current pose");
            const glm::vec3 moved{5, 2, -1};
            core::Require(
                !scene.SetSelectedTranslation(moved) && amber->GetTranslation() == moved &&
                    amber->transform[0] == quarterTurn[0] &&
                    amber->transform[1] == quarterTurn[1] && amber->transform[2] == quarterTurn[2],
                "Manual editing must preserve the held rotation");
            core::Require(scene.Select(ring) && !scene.AdvanceAnimation(1) &&
                              scene.GetAnimationPhaseSeconds() == 5 &&
                              amber->GetTranslation() == moved &&
                              amber->transform[0] != quarterTurn[0],
                          "Animation must resume from the held phase without undoing manual edits");
            core::Require(!scene.SetAnimationTime(0) && amber->transform[0] == rest[0] &&
                              amber->GetTranslation() == moved,
                          "Returning to time zero must restore orientation only");
            auto fixture = ViewerScene::CreateRasterFixture();
            core::Require(!fixture.GetAnimationPhaseSeconds() && !fixture.AdvanceAnimation(2),
                          "The original fixture must not animate");
        }

        void CheckOutput(const WindowOutput& output, const render::ScenePublishReceipt& publication,
                         uint64_t colorRevision)
        {
            const auto& last = output.GetLastSubmission();
            core::Require(last && last->scene == publication.sceneId &&
                              last->revision == publication.revision &&
                              last->sceneSequence == publication.sequence &&
                              last->scenePoint.GetValue() == publication.point.GetValue() &&
                              last->colorRevision == colorRevision &&
                              last->point.GetValue() > publication.point.GetValue() &&
                              last->run.point &&
                              last->run.point->GetValue() == last->point.GetValue(),
                          "Output submission does not name the scene submission it consumed");
        }

        void CheckRejectedOutput(WindowOutput& output, render::SceneSession& session,
                                 render::SceneViewReceipt view, std::string_view operation,
                                 rendergraph::ExecutionObservation* execution = nullptr,
                                 rendergraph::TimingRequest* timing = nullptr)
        {
            const auto sequence = view.publication.sequence;
            try
            {
                output.Render(session, std::move(view), true, nullptr, nullptr, nullptr, execution,
                              timing);
            }
            catch (const std::runtime_error& error)
            {
                core::Require(
                    std::string_view(error.what()).starts_with(operation) && output.IsPending() &&
                        output.GetSceneSequenceWithoutOutput() == sequence,
                    "failed Output submission did not retain its image and report a missing "
                    "output");
                return;
            }
            throw std::runtime_error("expected output submission to fail");
        }
    }

    namespace
    {
        using core::Require;
        using Status = render::GeometryWorkObservationStatus;

        struct TimedView
        {
            render::ScenePublishReceipt receipt;
            render::SceneViewDesc view;
            WorkOutput output;
        };

        class ObservationSequence
        {
        public:
            explicit ObservationSequence(const render::SceneShaderArtifacts& shaders,
                                         WorkHistory::Validate validate = nullptr,
                                         std::optional<uint64_t> budget = {})
                : session(Take(render::SceneSession::Create(
                      device, scene.GetScene(), shaders, kViewerGeometryStorageBytes,
                      WorkOptions{request, budget}.Budget()))),
                  history(queue, false, validate)
            {
            }

            render::SceneSettlement Poll()
            {
                const auto observe = [this]([[maybe_unused]] const render::ScenePollResult& batch)
                {
#if ORIGO_VIEWER_PROFILING
                    if (profile)
                    {
                        profile->Collect(batch);
                    }
#endif
                };
                return PollObservations(
                    *session, observations, &history,
                    [](auto&&) { throw std::runtime_error("Unexpected probe"); }, observe);
            }

            TimedView
            Submit(CourtyardShot shot, Status status, bool skip = false,
                   [[maybe_unused]] app::FrameTime start = std::chrono::steady_clock::now())
            {
                auto view = OrbitCamera::ForCourtyardShot(shot).GetView(kCourtyardShotExtent);
                view.directionalLight = kCourtyardLight;
                const auto before = fixture.GetReadbackIds().size();
                render::SceneExecution* execution = nullptr;
                rendergraph::ExecutionObservation* outputExecution = nullptr;
                rendergraph::TimingRequest* timing = nullptr;
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    profile->Begin(timingHistory.Start(start));
                    execution = profile->Scene();
                    outputExecution = profile->Output();
                    timing = profile->Timing();
                }
#endif
#if ORIGO_VIEWER_CAPTURE
                if (capture)
                {
                    capture->Begin(execution, outputExecution);
                }
#endif
                auto frame = Take(session->SubmitView(
                    {.view = view, .includeGraphDiagnostics = true, .geometryWork = request},
                    execution));
#if ORIGO_VIEWER_CAPTURE
                if (capture)
                {
                    const auto& graph =
                        std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                            frame.publication.graphDiagnostics);
                    const auto owners = graph.use_count();
                    capture->Submitted(frame, *execution);
                    Require(owners > 0 && graph.use_count() == owners,
                            "history retained the scene graph");
                }
#endif
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    profile->Submitted(frame, view, request);
                }
#endif
                Require(frame.geometryWorkStatus == status, "Wrong admission for frozen camera");
                auto* pending = history.Track(frame, view, request);
                TimedView result{frame.publication,
                                 view,
                                 {frame.color.GetContentRevision(), frame.publication.sceneId,
                                  frame.publication.sequence}};
                if (pending)
                {
                    Script(result.receipt, fixture.GetReadbackIds().subspan(before));
                }
                else
                {
                    Require(fixture.GetReadbackIds().size() == before &&
                                !history.IsPending(result.receipt.sequence),
                            "Unobserved view created readbacks or a pending identity");
                }
                if (skip)
                {
                    fixture.SkipNextAcquire(rhi::AcquireStatus::NotReady);
                }
                output.Render(*session, std::move(frame), true, nullptr, nullptr, pending,
                              outputExecution, timing);
#if ORIGO_VIEWER_PROFILING
                if (profile)
                {
                    if (!skip)
                    {
                        const auto& source = *output.GetLastSubmission();
                        profile->Imported(source.scenePoint, source.colorRevision);
                    }
                    else
                    {
                        profile->Skipped(*output.GetAcquireStatus());
                    }
                    const auto handle = profile->Finish(skip ? profiling::Presentation::NoOutput
                                                             : profiling::Presentation::Presented);
                    if (inspection && handle.key.operation)
                    {
                        output.PublishGraphs(*inspection, handle, result.receipt, queue);
                    }
                }
#endif
                if (skip)
                {
                    Require(output.GetSceneSequenceWithoutOutput() == result.receipt.sequence &&
                                output.GetAcquireStatus() == rhi::AcquireStatus::NotReady &&
                                pending && !pending->point,
                            "Acquire skip associated B with A's output");
                }
                else
                {
                    CheckOutput(output, result.receipt, result.output.colorRevision);
                    const auto& last = *output.GetLastSubmission();
                    Require(last.presentation == rhi::PresentStatus::Presented &&
                                queue.Owns(last.point) && queue.Owns(last.scenePoint) &&
                                (!pending || (pending->point &&
                                              pending->point->GetValue() == last.point.GetValue())),
                            "Output receipt not paired to its scene");
                    result.output.point = last.point;
                }
                return result;
            }

            void CheckLatest(const TimedView& expected, uint32_t requested)
            {
                const auto& delivery = history.GetLatest().value();
                const auto& result = delivery.result;
                const auto& data = std::get<render::GeometryWorkDetails>(result.value);
                Require(MatchesWork(result, expected.receipt, expected.view, request, queue) &&
                            delivery.output.colorRevision == expected.output.colorRevision &&
                            delivery.output.point.has_value() ==
                                expected.output.point.has_value() &&
                            (!expected.output.point || delivery.output.point->GetValue() ==
                                                           expected.output.point->GetValue()) &&
                            data.statistics.observedSequence == expected.receipt.sequence &&
                            data.statistics.requestedCount == requested &&
                            data.statistics.droppedCount == requested && data.list.empty() &&
                            data.checks.empty(),
                        "Delayed observation inherited an edit, camera or output");
            }

            rhi::test::TestDevice fixture{rhi::BindlessDesc{256, 8}, true,
                                          kViewerGeometryStorageBytes};
            rhi::Device& device = fixture.GetDevice();
            rhi::Queue& queue = device.GetGraphicsQueue();
            rhi::Swapchain swapchain = fixture.MakeSwapchain(kCourtyardShotExtent);
            std::vector<uint64_t> presented;
            WindowOutput output{device, swapchain, [this](const auto& submission)
                                {
                                    Require(submission.presentation ==
                                                rhi::PresentStatus::Presented,
                                            "Expected a completed presentation");
                                    presented.push_back(submission.sceneSequence);
                                }};
            ViewerScene scene = ViewerScene::CreateCourtyard(2);
            const render::GeometryWorkRequest request{
                .inspection = render::GeometryWorkInspection::Detailed, .capacity = 0};
            std::unique_ptr<render::SceneSession> session;
            render::ScenePollResult observations = session->CreatePollBuffer();
            WorkHistory history;
            WindowCapture* capture = nullptr;
#if ORIGO_VIEWER_PROFILING
            std::unique_ptr<ViewerProfile> profile;
            std::optional<devtools::ProfileInspection> inspection;
            WindowTiming timingHistory;
#endif

            // Only delivery timing is scripted. The hardware courtyard cases check all
            // consumed triangles and material bindings against the original CPU arrays.
            void Script(const render::ScenePublishReceipt& receipt, std::span<const uint64_t> ids)
            {
                Require(ids.size() == 4, "Expected fixed work and three metadata copies");
                std::array<render::GeometryWorkItem, 25> fixed{};
                uint32_t maps = 0;
                uint32_t enabled = 0;
                uint32_t requested = 0;
                for (const auto& instance : scene.GetInstances())
                {
                    enabled += instance.rasterEnabled;
                    for (uint32_t section = 0; section < instance.overrides.size(); ++section)
                    {
                        if (instance.rasterEnabled)
                        {
                            fixed.at(maps) = {instance.id.GetSlot(), section,
                                              instance.id.GetGeneration(),
                                              instance.geometry.GetGeneration()};
                            ++requested;
                        }
                        ++maps;
                    }
                }
                fixture.SetReadbackBytes(ids[0], core::Bytes(fixed));
                fixture.SetReadbackBytes(ids[1],
                                         core::Bytes(std::array{enabled, enabled, requested, 0u}));
                fixture.SetReadbackBytes(ids[2],
                                         core::Bytes(std::array{requested, 0u, requested, 1u}));
                fixture.SetReadbackBytes(
                    ids[3],
                    core::Bytes(std::array{0u, 0u, static_cast<uint32_t>(receipt.sequence), 0u}));
            }
        };

#if ORIGO_VIEWER_CAPTURE
        void CheckWorkCaptureCancellation(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
            auto& session = *run.session;
            auto& gpu = run.fixture;
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            rendergraph::CapturePool pool(run.device, WindowCapture::kResourceBudget);
            const render::WorkCaptureRequest copy{render::WorkCaptureTarget::CountsAroundAppend,
                                                  pool, true};
            const render::GeometryWorkRequest detailed{
                .inspection = render::GeometryWorkInspection::Detailed};
            const auto begins = gpu.GetBeginAttempts();
            for (const auto work : {std::optional<render::GeometryWorkRequest>{},
                                    std::optional{render::GeometryWorkRequest{}}})
            {
                const auto invalid =
                    session.SubmitView({.view = view, .geometryWork = work, .workCapture = copy});
                Require(std::get<render::SceneSessionError>(invalid).kind ==
                                render::SceneSessionErrorKind::InvalidWork &&
                            gpu.GetBeginAttempts() == begins,
                        "conditional copy requires a Detailed request");
            }
            // Once the list is acquired, an error must cancel the batch. Neither a
            // second recording nor the provisional observation may be published.
            const render::SceneViewRequest request{
                .view = view, .geometryWork = detailed, .workCapture = copy};
            gpu.FailNextEnd();
            const auto failed = session.SubmitView(request);
            Require(std::get<render::SceneSessionError>(failed).kind ==
                            render::SceneSessionErrorKind::InvalidWork &&
                        gpu.GetBeginAttempts() == begins + 1 && !gpu.GetSubmitAttempts() &&
                        !session.GetState().sequence &&
                        !session.InspectGeometryWork(view, detailed).outstandingGroups,
                    "recording failure caused a fallback or leaked a Work group");
            const auto allocated = gpu.GetReadbackIds().size();
            {
                auto frame = Take(session.SubmitView(request));
                const auto reads = gpu.GetReadbackIds().subspan(allocated);
                Require(
                    frame.publication.sequence == 1 && frame.publication.uploadBytes &&
                        frame.geometryWorkStatus == Status::Submitted && reads.size() == 6 &&
                        std::holds_alternative<render::WorkCapturePair>(frame.workCapture),
                    "fresh attempt lost the frozen edits or failed to reuse the cancelled slot");
                gpu.SetReadbackBytes(reads[4], core::Bytes(std::array{0u, 0u, 1u, 0u}));
                gpu.Complete(frame.publication.point);
                const auto results = session.Poll();
                Require(results.geometryWork.size() == 1 &&
                            GetWorkDetails(results.geometryWork.front()),
                        "wrong delivery after capture cancellation");
            }
            Require(session.Close().canDestroy && !gpu.HasBackendViolations(),
                    "cancelled capture retained GPU state");
        }

        void CheckCommandSelection(const render::SceneShaderArtifacts& shaders)
        {
            using Diagnostics = render::SceneGraphDiagnostics;
            ObservationSequence run(shaders);
            auto& gpu = run.fixture;
            auto& session = *run.session;
            WindowCapture recorder(run.queue);
            run.history.SetCapture(&recorder);
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            {
                auto warm = Take(session.SubmitView({.view = view}));
                gpu.Complete(warm.publication.point);
            }
            run.Poll();
            bool rejectedIndirect = true;
            bool restoredDirect = true;
            std::shared_ptr<const Diagnostics> baseline;
            const auto sample = [&](uint32_t capacity, uint32_t section)
            {
                render::SceneExecution* execution = nullptr;
                rendergraph::ExecutionObservation* output = nullptr;
                recorder.Begin(execution, output);
                const render::GeometryWorkRequest stats{.capacity = capacity};
                const auto start = gpu.GetReadbackIds().size();
                auto frame = Take(session.SubmitView(
                    {.view = view,
                     .includeGraphDiagnostics = true,
                     .geometryWork = stats,
                     .bindingInputs =
                         render::SceneSection{run.scene.GetInstances()[1].id, section}},
                    execution));
                const auto& receipt = frame.publication;
                const auto* row = recorder.Submitted(frame, *execution);
                recorder.Skipped(receipt, rhi::AcquireStatus::NotReady);
                run.history.Track(frame, view, stats);
                const auto& data =
                    std::get<std::shared_ptr<const Diagnostics>>(receipt.graphDiagnostics);
                if (!baseline)
                {
                    baseline = data;
                }
                const auto sameAccess = [](const auto& a, const auto& b)
                { return a.input == b.input && a.output == b.output && a.mode == b.mode; };
                const auto samePass = [&](const auto& a, const auto& b)
                {
                    return a.name == b.name && a.kind == b.kind &&
                           std::ranges::equal(a.accesses, b.accesses, sameAccess);
                };
                Require(
                    data->graph.resources.size() == baseline->graph.resources.size() &&
                        std::ranges::equal(data->graph.passes, baseline->graph.passes, samePass) &&
                        std::ranges::equal(data->run.commands, baseline->run.commands,
                                           tests::SameCommand),
                    "command control changed graph topology, dispatch groups or draws");
                const auto* scene = row ? recorder.History().Scene(row->primary.id) : nullptr;
                Require(!receipt.uploadBytes && scene &&
                            scene->commands == capture::Delivery::Available && scene->work &&
                            scene->draw && scene->section &&
                            scene->work->finalize.capacity == capacity &&
                            scene->work->finalize.groups == std::array{1u, 1u, 1u} &&
                            scene->draw->instanceSlot == 1 &&
                            scene->draw->sectionIndex == section &&
                            scene->draw->vertexCount == 32 * 3 &&
                            scene->draw->firstIndex == (section == 1 ? 64u : 96u) * 3,
                        "raw Finalize capacity or equal-length cylinder cap was lost");

                const auto mutate = [&](capture::CommandKey key, const char* field,
                                        std::optional<uint32_t> replacement = {})
                {
                    auto partial = std::make_shared<Diagnostics>(*data);
                    auto& inputs = partial->run.shaderInputs;
                    const auto it = std::ranges::find(
                        inputs, key.index, &rendergraph::RecordedShaderInputs::commandIndex);
                    Require(it != inputs.end(), "missing recorded command");
                    const auto value =
                        std::ranges::find(it->fields, field, &rendergraph::RecordedPushField::name);
                    Require(value != it->fields.end(), "missing mutation target");
                    if (replacement)
                    {
                        value->value = *replacement;
                    }
                    else
                    {
                        it->fields.erase(value);
                    }
                    auto changed = receipt;
                    changed.graphDiagnostics = std::shared_ptr<const Diagnostics>{partial};
                    return ProjectScene(row->primary.id, changed, nullptr);
                };
                // A normal capacity change reaches Append as well as Finalize. Isolate
                // one raw field so a projection reading Append twice cannot pass.
                const auto finalize = scene->work->finalize.key;
                const auto projected = mutate(finalize, "capacity", capacity + 1);
                Require(projected.work && projected.work->append.capacity == capacity &&
                            projected.work->finalize.capacity == capacity + 1,
                        "Finalize was inferred from Append");
                for (const auto& missing :
                     {mutate(finalize, "capacity"), mutate(scene->draw->key, "firstIndex")})
                {
                    Require(missing.commands == capture::Delivery::Failed && !missing.work &&
                                !missing.draw && missing.section,
                            "inferred missing command data from related inputs");
                }
                auto mixed = std::make_shared<Diagnostics>(*data);
                mixed->run.commands.push_back({0, "Indirect", rendergraph::RecordedMeshDraw{}, {}});
                auto changed = receipt;
                changed.graphDiagnostics = std::shared_ptr<const Diagnostics>{mixed};
                const auto unsupported = ProjectScene(row->primary.id, changed, nullptr);
                // Finish the pending sample before reporting a projection failure.
                rejectedIndirect = rejectedIndirect &&
                                   unsupported.commands == capture::Delivery::Failed &&
                                   !unsupported.work && !unsupported.draw && unsupported.section;
                const auto recovered = ProjectScene(row->primary.id, receipt, nullptr);
                restoredDirect = restoredDirect &&
                                 recovered.commands == capture::Delivery::Available &&
                                 recovered.draw && recovered.work;
                const auto result = *scene;
                const auto reads = gpu.GetReadbackIds().subspan(start);
                Require(reads.size() == 3, "unexpected Statistics copies");
                gpu.SetReadbackBytes(
                    reads[2],
                    core::Bytes(std::array{0u, 0u, static_cast<uint32_t>(receipt.sequence), 0u}));
                gpu.Complete(receipt.point);
                run.Poll();
                Require(row->work == capture::Delivery::Available && !recorder.Rejected(),
                        "command control lost Statistics");
                return result;
            };
            const auto a = sample(8, 1);
            const auto b = sample(9, 1);
            const auto c = sample(9, 2);
            Require(a.work->finalize.key.index == b.work->finalize.key.index &&
                        a.draw->key.index == b.draw->key.index &&
                        b.draw->key.index != c.draw->key.index &&
                        b.draw->key.pass == c.draw->key.pass &&
                        b.draw->key.program == c.draw->key.program &&
                        b.draw->key.variant == c.draw->key.variant,
                    "failed to distinguish commands at equal group or vertex counts");
            Require(session.Close().canDestroy && !gpu.HasBackendViolations(),
                    "command samples did not drain");
            Require(rejectedIndirect,
                    "Direct section evidence silently dropped an indirect command");
            Require(restoredDirect, "Direct section evidence failed after rejection");
            std::cout << "Finalize capacity " << a.work->finalize.capacity << " -> "
                      << b.work->finalize.capacity << ", equal-length Draw firstIndex "
                      << b.draw->firstIndex << " -> " << c.draw->firstIndex << '\n';
        }

        size_t CountCommands(std::string_view trace, std::string_view token)
        {
            size_t count = 0;
            for (auto i = trace.find(token); i != std::string_view::npos;
                 i = trace.find(token, i + token.size()))
            {
                ++count;
            }
            return count;
        }

        enum class SharedFault
        {
            None,
            TimingRead,
            UnknownSubmission
        };

        void CheckSharedObservation(const render::SceneShaderArtifacts& shaders, SharedFault fault)
        {
            using capture::Decision;
            using capture::JobState;
            constexpr uint64_t kDetailedBytes = 3248;
            constexpr uint32_t kMarkers = 2; // Whole graph only.
            ObservationSequence run(shaders, nullptr, kDetailedBytes);
            auto& gpu = run.fixture;
            auto& session = *run.session;
            WindowCapture recorder(run.queue);
            run.history.SetCapture(&recorder);
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            {
                render::SceneExecution* warm = nullptr;
                rendergraph::ExecutionObservation* output = nullptr;
                recorder.Begin(warm, output);
                auto frame = Take(session.SubmitView({.view = view}, warm));
                const auto* row = recorder.Submitted(frame, *warm);
                recorder.Skipped(frame.publication, rhi::AcquireStatus::NotReady);
                Require(row && row->work == capture::Delivery::NotSelected && !row->counts &&
                            gpu.GetReadbackIds().empty(),
                        "unselected Work became zero or pending");
                gpu.Complete(frame.publication.point);
            }
            run.Poll();

            rendergraph::GpuTimings timings(run.device,
                                            {1, kMarkers, kMarkers * sizeof(uint64_t), 1});
            rendergraph::TimingRequest timing{timings, rendergraph::TimingMode::Graph};
            render::SceneExecution* execution = nullptr;
            rendergraph::ExecutionObservation* output = nullptr;
            recorder.Begin(execution, output);
            execution->timing = &timing;
            render::GeometryWorkRequest request{};
            const auto offer = recorder.InspectWork(session, *execution, view, request, false);
            auto& once = recorder.StartWork(offer.target);
            Require(offer.target.capacity == 25 && offer.bytes == kDetailedBytes &&
                        once.Request({offer.target, 1, kDetailedBytes}) == Decision::Granted &&
                        once.Request({offer.target, 2, kDetailedBytes, 0,
                                      capture::Companion::Required}) == Decision::Granted &&
                        once.Seal(offer, 0, Decision::Granted) && once.NeedsCompanion() &&
                        !once.RequiresCompanionForWork(),
                    "incompatible shared readers");
            request.inspection = render::GeometryWorkInspection::Detailed;
            rendergraph::CapturePool pool(run.device, WindowCapture::kResourceBudget);
            const auto before = gpu.GetObservationCounts();
            const auto dispatches = gpu.GetDispatchAttempts();
            const auto start = gpu.GetCommandTrace().size();
            const auto bytes = gpu.GetRecordedBufferCopyBytes();
            if (fault == SharedFault::UnknownSubmission)
            {
                // Also reserve a real copy pair. The backend has enqueued this list
                // and classified the fault before diagnostic construction fails.
                const auto resource =
                    recorder.PrepareResource(render::WorkCaptureTarget::CountsAroundAppend, pool);
                static thread_local bool attempted;
                attempted = false;
                gpu.FailNextSubmit(rhi::RhiErrorKind::ExecutionUnknown);
                gpu.SetAfterSubmit(
                    []
                    {
#if ORIGO_PLATFORM(WINDOWS)
                        rhi::test::AllocationCounter::FailNextAllocation();
                        try
                        {
                            const std::string diagnostic("test backend cannot confirm execution of "
                                                         "the submitted graphics list");
                            static_cast<void>(diagnostic);
                        }
                        catch (const std::bad_alloc&)
                        {
                            attempted = true;
                            throw;
                        }
#else
                        attempted = true;
                        throw std::bad_alloc{};
#endif
                    });
                const auto failed = session.SubmitView({.view = view,
                                                        .includeGraphDiagnostics = true,
                                                        .geometryWork = request,
                                                        .workCapture = resource},
                                                       execution);
                static_cast<void>(rhi::test::AllocationCounter::ClearPendingFailure());
                const auto& error = std::get<render::SceneSessionError>(failed);
                recorder.SubmissionFailed(*execution, error.kind);
                const auto close = session.Close();
                const auto* cause = std::get_if<rhi::RhiError>(&error.cause);
                Require(attempted && error.kind == render::SceneSessionErrorKind::Terminal &&
                            cause && cause->kind == rhi::RhiErrorKind::ExecutionUnknown &&
                            close.canDestroy && close.status == render::SceneCloseStatus::Faulted &&
                            gpu.RetainsNativeDevice(),
                        "diagnostic failure hid unknown execution");
                Require(gpu.GetSubmitAttempts() == before.submissions + 1 &&
                            gpu.GetLastSubmittedValue() == 2 &&
                            gpu.GetRecordedBufferCopyBytes() - bytes ==
                                kDetailedBytes + 2 * WindowCapture::kHeaderBytes &&
                            gpu.GetObservationCounts().pageCreations == before.pageCreations + 1 &&
                            session.GetState().sequence == 1 &&
                            recorder.History().Usage().records == 1 && !timings.Poll() &&
                            !timings.Pending() && !recorder.LastResource() &&
                            gpu.GetMapAttempts() == before.maps,
                        "uncertain submission published or mapped a provisional result");
                Require(!once.Bound() && once.State() == capture::BatchState::Isolated &&
                            once.Find(1)->state == JobState::Failed &&
                            once.Find(1)->work == Decision::Unknown &&
                            once.Find(2)->state == JobState::Failed &&
                            once.Find(2)->work == Decision::Unknown &&
                            once.Find(2)->companion == Decision::Unknown &&
                            !once.Retire({gpu.GetLastSubmittedValue()}, false) &&
                            !recorder.CanStartWork(),
                        "unknown submission exposed or recycled a reservation");
                std::cout
                    << "Shared Work isolated after unknown submission and diagnostic failure\n";
                return;
            }
            {
                auto frame = Take(session.SubmitView(
                    {.view = view, .includeGraphDiagnostics = true, .geometryWork = request},
                    execution));
                const auto* row = recorder.Submitted(frame, *execution);
                recorder.Skipped(frame.publication, rhi::AcquireStatus::NotReady);
                run.history.Track(frame, view, request);
                const auto trace = gpu.GetCommandTrace().substr(start);
                const auto reads = gpu.GetReadbackIds();
                const auto* graph =
                    std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                        &frame.publication.graphDiagnostics);
                Require(row && row->primary.source.markers == kMarkers && graph && *graph &&
                            (*graph)->run.point &&
                            (*graph)->run.point->GetValue() == row->primary.id.point &&
                            once.SubmitCalls() == 1 &&
                            gpu.GetSubmitAttempts() == before.submissions + 1 &&
                            gpu.GetDispatchAttempts() - dispatches == 7 && reads.size() == 6 &&
                            gpu.GetRecordedBufferCopyBytes() - bytes == kDetailedBytes &&
                            gpu.GetObservationCounts().pageCreations == before.pageCreations + 1 &&
                            trace.find("reset 0 ") != std::string::npos &&
                            trace.find("1 resolve ") != std::string::npos &&
                            CountCommands(trace, "resolve ") == 1 &&
                            CountCommands(trace, "reset ") == 1 &&
                            CountCommands(trace, "copy ") == reads.size(),
                        "shared readers changed physical work or timing coverage");
                gpu.SetReadbackBytes(reads[4], core::Bytes(std::array{0u, 0u, 2u, 0u}));
                gpu.Complete(frame.publication.point);
                const bool fail = fault == SharedFault::TimingRead;
                if (fail)
                {
                    gpu.FailNextTimestampRead();
                }
                const auto delivered = timings.Poll();
                Require(delivered && bool(delivered->error) == fail && !timings.Pending() &&
                            !timings.Poll(),
                        "wrong timing delivery");
                std::optional<double> ns;
                if (!delivered->error)
                {
                    ns = std::get<rhi::TimestampDelta>(delivered->Measure()).nanoseconds;
                }
                recorder.Timing(*delivered, ns);
                Require(once.Other(row->primary.id, ns.has_value(), 0) &&
                            !once.Retire({row->primary.id.point}, false),
                        "timing consumed unread Work");
                run.Poll();
                Require(!recorder.Rejected() && row->work == capture::Delivery::Available &&
                            row->primary.timing ==
                                (fail ? capture::Delivery::Failed : capture::Delivery::Available) &&
                            once.State() == capture::BatchState::Released && once.Items(1) &&
                            once.Find(1)->state == JobState::Complete &&
                            once.Find(2)->state == (fail ? JobState::Failed : JobState::Complete) &&
                            once.Items(2).has_value() != fail &&
                            gpu.GetObservationCounts().timestampReads ==
                                before.timestampReads + 1 &&
                            gpu.GetMapAttempts() == before.maps + reads.size(),
                        "timing failure leaked into the independent reader or lost Work");
                std::cout << "Shared Work timingFailed=" << fail
                          << " dispatches=" << gpu.GetDispatchAttempts() - dispatches
                          << " copies=" << reads.size()
                          << " bytes=" << gpu.GetRecordedBufferCopyBytes() - bytes
                          << " markers=" << row->primary.source.markers << '\n';
            }
            Require(session.Close().canDestroy && !gpu.HasBackendViolations(),
                    "shared readers did not drain");
        }

        void CheckOneShot(render::SceneShaderArtifacts shaders)
        {
            // A terminal fault cannot depend on allocating a diagnostic string.
            const capture::WorkTarget key{1, 2, 25, true};
            capture::WorkObservation lost(key);
            Require(lost.Request({key, 1, 3248, 0, capture::Companion::Required}) ==
                            capture::Decision::Granted &&
                        lost.Seal({key, capture::Decision::Granted, 3248}, 0,
                                  capture::Decision::Granted),
                    "setup for quarantine");
            rhi::test::AllocationCounter::FailUntilCleared();
            lost.Isolate();
            static_cast<void>(rhi::test::AllocationCounter::ClearPendingFailure());
            Require(lost.State() == capture::BatchState::Isolated && lost.NeedsCompanion() &&
                        !lost.Retire({5, 5, 5}, false),
                    "quarantine depended on diagnostics");

            using capture::Companion;
            using capture::Decision;
            using capture::JobState;
            using Inspection = render::GeometryWorkInspection;
            enum class Case
            {
                Business,
                Both,
                Pair,
                PairBusy,
                PairReadFailure,
                ReadFailure,
                OverLimit,
                Refused,
                Shared,
                Cancel,
                Late,
                Unloaded,
                Locked,
                Limit,
                Busy,
                Retry,
                Fail,
                ReadbackAllocation
            };
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            for (const auto mode :
                 {Case::Business, Case::Both, Case::Pair, Case::PairBusy, Case::PairReadFailure,
                  Case::ReadFailure, Case::OverLimit, Case::Refused, Case::Shared, Case::Cancel,
                  Case::Unloaded, Case::Locked, Case::Limit, Case::Busy, Case::Retry, Case::Fail,
                  Case::Late, Case::ReadbackAllocation})
            {
                const bool busy = mode == Case::Busy;
                const bool held =
                    mode == Case::Refused || mode == Case::Shared || mode == Case::PairBusy;
                const bool pair =
                    mode == Case::Pair || mode == Case::PairBusy || mode == Case::PairReadFailure;
                const bool readFailure = mode == Case::ReadFailure || mode == Case::PairReadFailure;
                const bool captured = mode == Case::Both || mode == Case::Pair || readFailure;
                const size_t headers = captured ? (pair ? 2u : 1u) : 0u;
                const bool combined = captured || held || mode == Case::OverLimit;
                const bool extra = captured || mode == Case::Shared || mode == Case::Late ||
                                   mode == Case::Cancel || mode == Case::Retry ||
                                   mode == Case::Fail;
                auto programs = shaders;
                if (mode == Case::Unloaded)
                {
                    programs.work->detailed.reset();
                }
                ObservationSequence run(programs, nullptr,
                                        busy                  ? 3248
                                        : mode == Case::Limit ? 3247
                                                              : 3296);
                auto& gpu = run.fixture;
                auto& session = *run.session;
                WindowCapture recorder(run.queue);
                run.history.SetCapture(&recorder);
                using Target = render::WorkCaptureTarget;
                auto budget = pair ? WindowCapture::kResourceBudget
                                   : rendergraph::CaptureBudget{1, WindowCapture::kHeaderBytes};
                if (mode == Case::OverLimit)
                {
                    --budget.bytes;
                }
                rendergraph::CapturePool pool(run.device, budget);
                const render::GeometryWorkRequest stats{};
                const auto detailed =
                    render::GeometryWorkRequest{.inspection = Inspection::Detailed};
                // Warm resident geometry. In the pressure case the GPU is done but
                // no Poll has taken the first Statistics group from the producer.
                {
                    render::SceneExecution* warm = nullptr;
                    rendergraph::ExecutionObservation* warmOutput = nullptr;
                    recorder.Begin(warm, warmOutput);
                    // A completed but unread capture leaves one fewer free slot than needed.
                    const render::WorkCaptureRequest previous{Target::CountsBeforeFinalize, pool};
                    auto first = Take(session.SubmitView(
                        {.view = view,
                         .geometryWork = busy || held ? std::optional{stats} : std::nullopt,
                         .workCapture = held ? std::optional{previous} : std::nullopt},
                        warm));
                    recorder.Submitted(first, *warm);
                    recorder.Skipped(first.publication, rhi::AcquireStatus::NotReady);
                    gpu.Complete(first.publication.point);
                    if (busy || held)
                    {
                        Require(!held || std::holds_alternative<rendergraph::CaptureReadback>(
                                             first.workCapture),
                                "failed to occupy capture pool");
                        run.history.Track(first, view, stats);
                        gpu.SetReadbackBytes(gpu.GetReadbackIds()[2],
                                             core::Bytes(std::array{0u, 0u, 1u, 0u}));
                    }
                    if (!busy)
                    {
                        run.Poll();
                    }
                    render::SceneExecution* execution = nullptr;
                    rendergraph::ExecutionObservation* output = nullptr;
                    recorder.Begin(execution, output);
                    auto request = stats;
                    const auto before = gpu.GetObservationCounts();
                    const auto usage = session.InspectGeometryWork(view, detailed);
                    const auto offer = recorder.InspectWork(session, *execution, view, stats,
                                                            mode == Case::Locked);
                    const auto target = offer.target;
                    const auto expected = mode == Case::Locked     ? Decision::Locked
                                          : mode == Case::Unloaded ? Decision::NotLoaded
                                          : mode == Case::Limit    ? Decision::OverLimit
                                          : busy                   ? Decision::Busy
                                                                   : Decision::Granted;
                    Require(offer.availability == expected &&
                                (mode == Case::Unloaded
                                     ? !usage.requiredBytes
                                     : usage.requiredBytes == 3248 && target.capacity == 25) &&
                                usage.outstandingGroups == (busy ? 1u : 0u) &&
                                usage.outstandingBytes == (busy ? 48u : 0u),
                            "wrong dry run");
                    auto& once = recorder.StartWork(target);
                    bool local = mode != Case::Business;
#if ORIGO_VIEWER_LIVE
                    LiveWork jobs([] {});
                    const auto nowMs = ObservationTime();
                    constexpr uint64_t kShortTimeoutMs = 1;
                    nlohmann::json reply;
                    const auto query = [&](uint64_t key)
                    {
                        Require(jobs.Request("job", std::array{key}, 0, ObservationTime(), reply) ==
                                    "ok",
                                "missing live reader");
                        return reply.at("job");
                    };
                    if (mode == Case::Retry || mode == Case::Fail)
                    {
                        local = false;
                        const std::array<uint64_t, 3> firstReader{1, LiveWork::kMaxTimeoutMs,
                                                                  offer.bytes};
                        const std::array<uint64_t, 3> earlyExpiry{2, kShortTimeoutMs, offer.bytes};
                        Require(jobs.Request("observe", firstReader, 0, nowMs, reply) == "ok" &&
                                    jobs.Request("observe", earlyExpiry, 0, nowMs, reply) == "ok",
                                "could not queue live readers");
                        jobs.Advance(nullptr, 0, true, nowMs);
                        jobs.Attach(once, nowMs);
                    }
#endif
                    if (local)
                    {
                        Require(once.Request({target, 1, 3248, mode == Case::Late ? 1u : 0u,
                                              combined ? Companion::Required : Companion::None}) ==
                                    Decision::Granted,
                                "request");
                    }
                    if (mode == Case::Shared || mode == Case::Cancel || mode == Case::Late)
                    {
                        Require(once.Request({target, 2, 3248}) == Decision::Granted,
                                "shared request");
                    }
                    if (combined)
                    {
                        Require(once.Check(once.Find(1)->demand, offer, 0) == Decision::Granted &&
                                    !once.Bound(),
                                "preflight was not provisional");
                    }
                    const bool upgrade = once.Seal(offer, 0, Decision::Granted);
                    const bool allocation = mode == Case::ReadbackAllocation;
                    Require(upgrade == (extra || combined || allocation) &&
                                once.NeedsCompanion() == combined &&
                                once.RequiresCompanionForWork() ==
                                    (combined && mode != Case::Shared) &&
                                before == gpu.GetObservationCounts(),
                            "selection changed producer cadence");
                    if (upgrade)
                    {
                        request.inspection = Inspection::Detailed;
                    }
                    const auto dispatches = gpu.GetDispatchAttempts();
                    const auto copies = gpu.GetReadbackIds().size();
                    const auto bytes = gpu.GetRecordedBufferCopyBytes();
                    const auto trace = gpu.GetCommandTrace().size();
                    const auto begins = gpu.GetBeginAttempts();
                    std::optional<render::WorkCaptureRequest> resource;
                    if (combined)
                    {
                        resource = recorder.PrepareResource(
                            pair ? Target::CountsAroundAppend : Target::BucketAfterFinalize, pool);
                    }
                    if (allocation)
                    {
                        // Keep the view constants and the first Detailed copy. Fail the
                        // compact list allocation after the reservation is already live.
                        constexpr size_t kViewBuffers = 1;
                        constexpr size_t kFixedReadbacks = 1;
                        gpu.FailNextBufferCreation(kViewBuffers + kFixedReadbacks);
                    }
                    auto frame = Take(session.SubmitView({.view = view,
                                                          .geometryWork = request,
                                                          .workCapture = resource,
                                                          .allowStatisticsFallback = upgrade},
                                                         execution));
                    Require(allocation
                                ? frame.rejectedUpgrade == render::WorkAdmission::AllocationFailed
                                : !frame.rejectedUpgrade,
                            "unexpected Work upgrade refusal");
                    if (combined && !captured)
                    {
                        const auto* error =
                            std::get_if<rendergraph::CaptureDiagnostic>(&frame.workCapture);
                        Require(error &&
                                    error->code == rendergraph::CaptureErrorCode::BudgetExceeded &&
                                    error->busy == held && error->pass && error->version &&
                                    error->request == (pair ? 1u : 0u),
                                "missing physical refusal");
                    }
                    rhi::test::AllocationCounts handoff;
                    {
                        rhi::test::AllocationCounter counter(
                            gpu, frame.publication.point.GetValue(), handoff);
                        if (upgrade)
                        {
                            recorder.ResolveUpgrade(frame, request);
                        }
                        recorder.Submitted(frame, *execution);
                    }
                    Require(!handoff.beforeEnqueue && !handoff.afterEnqueue, "handoff allocated");
                    recorder.Skipped(frame.publication, rhi::AcquireStatus::NotReady);
                    run.history.Track(frame, view, request);
                    const auto recorded = gpu.GetCommandTrace().substr(trace);
                    const auto copyCount = CountCommands(recorded, "copy ");
                    // The fixture lists allocations in creation order. A strict refusal
                    // drops the six provisional Detailed buffers before recording Statistics.
                    const auto allocated = gpu.GetReadbackIds().subspan(copies);
                    // The first allocation for a pair survives in the pool if the second
                    // reservation fails. Neither capture command may reach the GPU.
                    const size_t discarded =
                        (combined && !extra ? 6u : 0u) + (mode == Case::PairBusy) + allocation;
                    Require(allocated.size() == discarded + (extra ? 6u : 3u) + headers,
                            "wrong provisional allocations");
                    const auto reads = allocated.subspan(discarded);
                    const auto delta = gpu.GetRecordedBufferCopyBytes() - bytes;
                    std::cout << "Work case " << static_cast<int>(mode)
                              << " dispatches=" << gpu.GetDispatchAttempts() - dispatches
                              << " copies=" << copyCount << " bytes=" << delta << '\n';
                    Require(request.inspection ==
                                    (extra ? Inspection::Detailed : Inspection::Statistics) &&
                                frame.geometryWorkStatus == Status::Submitted &&
                                gpu.GetSubmitAttempts() == before.submissions + 1 &&
                                gpu.GetDispatchAttempts() - dispatches == (extra ? 7u : 3u) &&
                                gpu.GetBeginAttempts() == begins + 1 &&
                                gpu.GetWaitAttempts() == before.waits &&
                                reads.size() == (extra ? 6u : 3u) + headers &&
                                copyCount == reads.size() &&
                                delta == (extra ? 3248u : 48u) + headers * 16u &&
                                recorded.find("resolve ") == std::string::npos &&
                                gpu.GetObservationCounts().pageCreations == before.pageCreations &&
                                gpu.GetMapAttempts() == before.maps && !recorder.LastResource(),
                            "unexpected physical work");
                    // Zeroed fixture readbacks represent an empty visible set. Native
                    // window checks validate all 25 entries against the scene inputs.
                    constexpr std::array sample{17u, 13u, 4u, 1u};
                    constexpr std::array initial{1u, 2u, 3u, 4u};
                    if (pair && captured)
                    {
                        gpu.SetReadbackBytes(reads[reads.size() - headers], core::Bytes(initial));
                    }
                    if (readFailure)
                    {
                        gpu.FailReadback(reads.back(), rhi::RhiErrorKind::Backend);
                    }
                    else if (captured)
                    {
                        gpu.SetReadbackBytes(reads.back(), core::Bytes(sample));
                    }
                    gpu.SetReadbackBytes(reads[extra ? 4 : 2],
                                         core::Bytes(std::array{0u, 0u, 2u, 0u}));
                    gpu.Complete(frame.publication.point);
                    if (mode == Case::Cancel)
                    {
                        Require(once.Cancel(1), "reader cancellation");
                    }
                    if (mode == Case::Retry || mode == Case::Fail)
                    {
#if ORIGO_VIEWER_LIVE
                        // The GPU has completed. With no further frames, one reader
                        // expires before the CPU can receive the shared group.
                        jobs.Advance(&once, 0, false, nowMs + kShortTimeoutMs);
                        Require(query(1).at("phase") == "submitted" &&
                                    query(2).at("phase") == "expired" &&
                                    !once.Retire({frame.publication.point.GetValue()}, false),
                                "early release before stopped-window Poll");
#endif
                        rhi::test::AllocationCounts counts;
                        rhi::test::AllocationCounter counter(
                            gpu, frame.publication.point.GetValue(), counts);
                        counter.FailNextAllocationOfSize(25 * sizeof(render::GeometryWorkItem),
                                                         mode == Case::Retry ? 1 : 2);
                        run.Poll();
                        Require(!counter.RemainingFailures(), "receiver failure did not fire");
                    }
                    else
                    {
                        run.Poll();
                    }
                    if (busy)
                    {
                        Require(run.observations.geometryWork.size() == 2 &&
                                    run.observations.geometryWork[0].publication.sequence == 1 &&
                                    gpu.GetMapAttempts() == 6,
                                "retained Statistics was lost");
                    }
                    const auto& copy = recorder.LastResource();
                    if (mode == Case::Pair)
                    {
                        Require(copy && copy->target == Target::CountsAroundAppend && copy->after &&
                                    copy->first.words == initial && copy->after->words == sample &&
                                    copy->first.version.resource == copy->after->version.resource &&
                                    copy->first.version.version + 1 == copy->after->version.version,
                                "in-place versions or delivery order changed");
                    }
                    else
                    {
                        Require(copy.has_value() == (mode == Case::Both) &&
                                    (!copy || (copy->target == Target::BucketAfterFinalize &&
                                               copy->first.words == sample && !copy->after)),
                                "lost capture or retained partial bytes");
                    }
                    if (combined)
                    {
                        const auto reason = held                      ? Decision::Busy
                                            : mode == Case::OverLimit ? Decision::OverLimit
                                            : readFailure             ? Decision::Failed
                                                                      : Decision::Granted;
                        Require(once.Find(1)->companion == reason && !once.NeedsCompanion(),
                                "wrong capture result");
                    }
                    const auto& result = run.history.GetLatest()->result;
#if ORIGO_VIEWER_LIVE
                    if (mode == Case::Retry || mode == Case::Fail)
                    {
                        jobs.Advance(&once, 0, false, ObservationTime());
                        const auto delivered = query(1);
                        Require(delivered.at("phase") ==
                                        (mode == Case::Fail ? "failed" : "complete") &&
                                    delivered.at("submission") ==
                                        std::to_string(once.Bound().value().submission) &&
                                    delivered.contains("effective") == (mode == Case::Retry) &&
                                    query(2).at("phase") == "expired" &&
                                    !query(2).contains("effective") && !jobs.Pending() &&
                                    once.SubmitCalls() == 1,
                                "receiver retry changed the live job or duplicated the submission");
                    }
#endif
                    Require(result.publication.sequence == 2 &&
                                (std::holds_alternative<render::GeometryWorkFailure>(
                                     result.value) == (mode == Case::Fail)) &&
                                (bool(GetWorkDetails(result)) == (extra && mode != Case::Fail)) &&
                                !run.history.PendingCount() && !recorder.Rejected() &&
                                once.State() == capture::BatchState::Released &&
                                once.Bound().has_value() == extra,
                            "one-shot settlement");
                    if (mode != Case::Business)
                    {
                        const auto* job = once.Find(1);
                        Require(job &&
                                    job->state ==
                                        (mode == Case::Late                  ? JobState::Expired
                                         : mode == Case::Cancel              ? JobState::Cancelled
                                         : mode == Case::Fail || readFailure ? JobState::Failed
                                         : mode == Case::Shared || !extra ? JobState::Rejected
                                                                          : JobState::Complete) &&
                                    (extra || job->work == (allocation ? Decision::AllocationFailed
                                                                       : expected)),
                                "wrong reader state");
                    }
                    if (mode == Case::Shared || mode == Case::Cancel || mode == Case::Late)
                    {
                        Require(once.Items(2) && !once.Items(1), "lost independent reader");
                    }
                    if (mode != Case::PairBusy)
                    {
                        Require(!session.Close().canDestroy, "recycled borrowed scene color");
                    }
                }
                if (mode == Case::PairBusy)
                {
                    // The earlier ticket has gone out of scope. Both slots, including
                    // the provisional one, must be reusable without a new allocation.
                    const auto allocated = gpu.GetReadbackIds().size();
                    const render::WorkCaptureRequest retry{Target::CountsAroundAppend, pool};
                    auto next = Take(session.SubmitView(
                        {.view = view, .geometryWork = stats, .workCapture = retry}));
                    Require(std::holds_alternative<render::WorkCapturePair>(next.workCapture) &&
                                gpu.GetReadbackIds().size() == allocated + 3,
                            "a partially reserved pair kept its first slot");
                    gpu.SetReadbackBytes(gpu.GetReadbackIds().back(),
                                         core::Bytes(std::array{0u, 0u, 3u, 0u}));
                    gpu.Complete(next.publication.point);
                    const auto results = session.Poll();
                    Require(results.geometryWork.size() == 1 &&
                                std::holds_alternative<render::GeometryWorkStatistics>(
                                    results.geometryWork.front().value),
                            "pair reuse lost Statistics");
                }
                Require(session.Poll().geometryWork.empty() && session.Close().canDestroy &&
                            !gpu.HasBackendViolations(),
                        "leaked or repeated group");
            }
        }
#endif

        void CheckSceneMapping()
        {
            constexpr rhi::Extent2D target{1280, 720};
            const auto image = render::FitScene({800, 600}, target).value();
            const auto first = SceneCoordinates(image, {160, 0}).value();
            const auto last = SceneCoordinates(image, {1119, 719}).value();
            Require(image.x == 160 && image.y == 0 && image.width == 960 && image.height == 720 &&
                        !SceneCoordinates(image, {159, 0}) &&
                        !SceneCoordinates(image, {1120, 719}) &&
                        !SceneCoordinates(image, {640, -1}) &&
                        !SceneCoordinates(image, {640, 720}) && first.x * 800 < 1 &&
                        last.x * 800 >= 799 && first.y * 600 < 1 && last.y * 600 >= 599 &&
                        SceneCoordinates(image, {639.5f, 359.5f}) == glm::dvec2(0.5),
                    "Scene input must exclude the bars and use pixel centers");
            const auto odd = render::FitScene({960, 540}, {1281, 720}).value();
            const auto tall = render::FitScene({960, 540}, {1280, 723}).value();
            Require(odd.x == 0 && odd.width == 1280 && !SceneCoordinates(odd, {1280, 0}) &&
                        tall.y == 1 && tall.height == 720 && !SceneCoordinates(tall, {0, 0}) &&
                        !SceneCoordinates(tall, {0, 721}),
                    "Odd remainder must go to the right or bottom");
            const auto wide =
                render::FitScene({UINT32_MAX - 1, 1}, {UINT32_MAX, UINT32_MAX}).value();
            Require(wide.width == UINT32_MAX && wide.height == 1 &&
                        !render::FitScene({0, 1}, target) && !render::FitScene({1, 0}, target) &&
                        !render::FitScene({1281, 1}, target) && !render::FitScene({1, 721}, target),
                    "Invalid or overflowing scene layout");
        }

        void CheckWindowConditions()
        {
            using Mode = rhi::PresentMode;
            WindowConditions defaults{};
            core::Require(defaults.RequestedMode() == Mode::Fifo, "Viewer default must be FIFO");
            for (const bool vsync : {true, false})
            {
                const auto expected = vsync ? Mode::Fifo : Mode::Immediate;
                WindowConditions conditions{.vsyncRequested = vsync};
                rhi::SwapchainInfo info{
                    .extent = {640, 360}, .presentMode = Mode::Mailbox, .generation = 1};
                core::Require(conditions.RequestedMode() == expected &&
                                  !conditions.AcceptSurface(info) && !conditions.surface.generation,
                              "accepted the wrong initial mode");
                info.presentMode = expected;
                core::Require(conditions.AcceptSurface(info) && !conditions.AcceptSurface(info),
                              "expected exactly one publication for the initial generation");
                const auto snapshot = conditions;
                ++info.generation;
                info.extent = {800, 450};
                info.presentMode = vsync ? Mode::Immediate : Mode::Fifo;
                core::Require(!conditions.AcceptSurface(info) && conditions.surface.generation == 1,
                              "published a replacement with the wrong mode");
                info.presentMode = expected;
                core::Require(conditions.AcceptSurface(info), "replacement mode rejected");
                const auto saved = DescribeWindowConditions(snapshot);
                const auto active = DescribeWindowConditions(conditions);
                core::Require(saved.at("generation") == 1 && active.at("generation") == 2 &&
                                  saved.at("extent") != active.at("extent") &&
                                  saved.at("vsyncRequested") == (vsync ? "on" : "off") &&
                                  saved.at("presentMode") == (vsync ? "fifo" : "immediate") &&
                                  saved.at("targetHz") == 60 && active.at("targetHz") == 60,
                              "lost the original window conditions or changed pacing");
            }
        }

        void CheckWindowSchedule()
        {
            using namespace std::chrono_literals;
            const app::FrameTime start{};
            WindowSchedule fixed({}, 2);
            fixed.Reset(start);
            fixed.OnFrameStarted(start);
            fixed.OnSceneSubmitted();
            for (const auto elapsed : {3ms, 6ms, 9ms, 12ms})
            {
                const auto now = start + elapsed;
                const auto plan = fixed.Plan(now, true, {});
                Require(!plan.frameDue && !fixed.PollDue(now) && fixed.CanDeferPoll() &&
                            plan.wakeDeadline == start + 16'666'667ns,
                        "An early message consumed a deferred collection or moved the next frame");
            }
            const auto cutoff = start + 13ms;
            const auto measurement = fixed.Plan(start + 12ms, true, cutoff);
            Require(!measurement.frameDue && measurement.wakeDeadline == cutoff &&
                        fixed.Plan(cutoff, false, cutoff).wakeDeadline == cutoff,
                    "The frame limit or a minimized window hid a measurement deadline");
            const auto second = start + 17ms;
            Require(fixed.Plan(second, true, {}).frameDue && fixed.CanDeferPoll(),
                    "The second fixed shot must still see the original outstanding budget");
            fixed.OnFrameStarted(second);
            fixed.OnSceneSubmitted();
            Require(!fixed.CanDeferPoll(), "A third submission bypassed collection");
            fixed.OnPoll();
            fixed.OnSceneSubmitted();
            fixed.RetryFrame(second);
            Require(!fixed.CanDeferPoll() && !fixed.Plan(second + 2ms, true, {}).frameDue,
                    "An acquire skip bypassed collection or discarded its actual start");

            WindowSchedule free({app::FramePacing::Uncapped}, 1);
            free.OnFrameStarted(start);
            Require(free.Plan(start, true, {}).frameDue, "Uncapped added a frame delay");
            free.RetryRebuild(start);
            free.SchedulePoll(start, true);
            const auto early = free.Plan(start + 1ms, true, {});
            Require(!early.frameDue && early.wakeDeadline == start + 2ms &&
                        !free.PollDue(start + 1ms) && free.PollDue(start + 2ms),
                    "A deferred rebuild lost its earlier maintenance deadline");
            free.SchedulePoll(start + 2ms, false);
            Require(!free.Plan(start + 4ms, true, {}).frameDue &&
                        free.Plan(start + 5ms, true, {}).frameDue,
                    "Maintenance advanced or delayed the rebuild");
            for (const auto elapsed : {5ms, 7ms})
            {
                free.RetryFrame(start + elapsed);
                Require(!free.Plan(start + elapsed + 1ms, true, {}).frameDue &&
                            free.Plan(start + elapsed + 2ms, true, {}).frameDue,
                        "Slot backpressure spun or drifted after an early wake");
            }
            free.OnFrameStarted(start + 9ms);
            free.SchedulePoll(start + 9ms, true);
            const auto pending = free.Plan(start + 10ms, false, {});
            Require(!pending.frameDue && pending.wakeDeadline == start + 11ms,
                    "An unsettled presentation needs a poll without a new frame");
            free.SchedulePoll(start + 11ms, false);
            Require(!free.Plan(start + 11ms, false, {}).wakeDeadline && !free.Retrying(),
                    "An idle window kept waking");
            fixed.Reset(second + 3ms);
            Require(fixed.Plan(second + 3ms, true, {}).frameDue,
                    "Restore inherited the last frame limit");

            WindowSchedule blocked({app::FramePacing::Uncapped}, 2);
            blocked.OnSceneSubmitted();
            unsigned checks = 0, polls = 0;
            const auto prepare = [&](app::FrameTime now)
            {
                return blocked.Prepare(
                    now, true, false,
                    [&]
                    {
                        if (++checks <= 2)
                        {
                            blocked.RetryFrame(now);
                            return false;
                        }
                        return true;
                    },
                    [&](bool defer, bool)
                    {
                        Require(!defer, "A blocked slot deferred collection");
                        blocked.OnPoll();
                        ++polls;
                    });
            };
            using Preflight = WindowSchedule::Preflight;
            Require(prepare(start) == Preflight::Maintained &&
                        prepare(start + 1ms) == Preflight::Idle &&
                        prepare(start + 2ms) == Preflight::Maintained &&
                        prepare(start + 3ms) == Preflight::Idle &&
                        prepare(start + 4ms) == Preflight::Ready && checks == 3 && polls == 3,
                    "Early wakes changed slot checks or collection during backpressure");
        }

        void CheckPresentOnClose(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            auto frame = Take(run.session->SubmitView({.view = view, .geometryWork = run.request}));
            const auto receipt = frame.publication;
            run.Script(receipt, run.fixture.GetReadbackIds());
            auto* pending = run.history.Track(frame, view, run.request);
            run.fixture.RejectNextPresent();
            run.output.Render(*run.session, std::move(frame), true, nullptr, nullptr, pending);
            Require(run.output.IsPending() && run.presented.empty() && pending && pending->point,
                    "Rejected Present lost output or reported it too early");
            const auto point = *pending->point;
            run.output.Settle();
            run.output.Settle();
            run.fixture.Complete(point);
            Require(!run.output.IsPending() && run.presented == std::vector{receipt.sequence} &&
                        !run.session->Close().canDestroy,
                    "Close did not report the retry exactly once");
            run.Poll();
            Require(run.history.GetLatest()->output.point->GetValue() == point.GetValue() &&
                        !run.history.PendingCount() && run.session->Close().canDestroy &&
                        !run.fixture.HasBackendViolations(),
                    "Retried output lost the Detailed delivery");
        }

#if ORIGO_VIEWER_PROFILING
        void CheckFailedPresentRetry(const render::SceneShaderArtifacts& shaders, bool retry)
        {
            ObservationSequence run(shaders);
            ViewerProfile profile(run.device, run.scene.GetScene(), "graph");
            size_t reports = 0;
            WindowOutput output(run.device, run.swapchain,
                                [&](const OutputSubmission& submission)
                                {
                                    ++reports;
                                    Require(submission.presentationFailed &&
                                                !submission.presentation,
                                            "Failed presentation reported as displayed");
                                    submission.ReportPresentation(profile);
                                });
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            profile.Begin();
            auto frame = Take(run.session->SubmitView({.view = view}, profile.Scene()));
            profile.Submitted(frame, view, {});
            if (retry)
            {
                run.fixture.RejectNextPresent();
            }
            else
            {
                run.fixture.FailNextPresent();
            }
            bool failed = false;
            profiling::Handle handle;
            try
            {
                output.Render(*run.session, std::move(frame), false, nullptr, nullptr, nullptr,
                              profile.Output(), profile.Timing());
                const auto& submitted = *output.GetLastSubmission();
                profile.Imported(submitted.scenePoint, submitted.colorRevision);
                handle = profile.Finish(profiling::Presentation::Pending);
                profile.Select("off");
                run.fixture.Complete(submitted.point);
                profile.CollectGpu();
                Require(retry && !reports && output.IsPending() &&
                            profile.Records().Find(handle)->Pending(),
                        "Refusal ended a retryable presentation");
                run.fixture.FailNextPresent();
                output.Settle();
            }
            catch (const std::runtime_error& error)
            {
                failed =
                    std::string_view(error.what()).find("fake present") != std::string_view::npos;
                if (!retry)
                {
                    handle = profile.Finish(profiling::Presentation::Failed);
                }
            }
            const auto& submitted = *output.GetLastSubmission();
            if (!retry)
            {
                profile.Select("off");
                run.fixture.Complete(submitted.point);
                profile.CollectGpu();
            }
            const auto* row = profile.Records().Find(handle);
            Require(row && row->producerPoint == submitted.scenePoint.GetValue() &&
                        row->producerColor == submitted.colorRevision && !profile.HasPending(),
                    "Failed Present lost the verified producer");
            output.Settle();
            Require(run.session->Close().canDestroy && !run.fixture.HasBackendViolations(),
                    "Present failure leaked an image or scene");
            Require(failed && reports == 1 && !output.IsPending() && !profile.Pending() &&
                        row->presentation == profiling::Presentation::Failed && !row->Eligible() &&
                        row->outputGraph.id.point == submitted.point.GetValue(),
                    "Failed presentation retry left the original measurement unsettled");
        }

        void CheckObservationPolicy(const render::SceneShaderArtifacts& shaders)
        {
            enum class Recording
            {
                Absent,
                Off,
                On,
                Stopped
            };
            for (const auto mode :
                 {Recording::Absent, Recording::Off, Recording::On, Recording::Stopped})
            {
                ObservationSequence run(shaders);
                if (mode != Recording::Absent)
                {
                    run.profile = std::make_unique<ViewerProfile>(
                        run.device, run.scene.GetScene(), mode == Recording::Off ? "off" : "all");
                }
                bool consistent = true;
                for (const size_t failures : {1u, 2u})
                {
                    if (mode == Recording::Stopped)
                    {
                        run.profile->Select("all");
                    }
                    const auto frame = run.Submit(CourtyardShot::Overview, Status::Submitted);
                    if (mode == Recording::Stopped)
                    {
                        run.profile->Select("off");
                    }
                    run.fixture.Complete(*frame.output.point);
                    rhi::test::AllocationCounts counts;
                    const auto result = [&]
                    {
                        rhi::test::AllocationCounter counter(
                            run.fixture, frame.output.point->GetValue(), counts);
                        counter.FailNextAllocationOfSize(
                            sizeof(render::GeometryWorkItem) * kCourtyardMapCapacity, failures);
                        const auto settlement = run.Poll();
                        consistent &= !counter.RemainingFailures();
                        return settlement;
                    }();
                    const auto& latest = run.history.GetLatest();
                    consistent &=
                        !result.diagnostic && !result.geometryWorkPending &&
                        !run.history.PendingCount() && latest &&
                        latest->result.publication.sequence == frame.receipt.sequence &&
                        (failures == 1 ? std::holds_alternative<render::GeometryWorkDetails>(
                                             latest->result.value)
                                       : std::holds_alternative<render::GeometryWorkFailure>(
                                             latest->result.value)) &&
                        (!run.profile || !run.profile->Pending());
                    if (result.geometryWorkPending)
                    {
                        run.Poll();
                    }
                }
                Require(run.session->Close().canDestroy && !run.fixture.HasBackendViolations(),
                        "Observation settlement leaked pending work");
                Require(consistent, "Recording changed the Detailed allocation retry policy");
            }
        }
#endif

        enum class Delivery
        {
            Valid,
            Orphan,
            WrongCamera,
            Rejected,
            ObserverRejected,
            ProbeRejected
        };

        void RejectFirst(const render::GeometryWorkResult& work)
        {
            Require(work.publication.sequence != 1, "Rejected first observation");
        }

        void CheckIndependentDelivery(const render::SceneShaderArtifacts& shaders, Delivery fault,
                                      bool closing)
        {
            ObservationSequence run(shaders, fault == Delivery::Rejected ? RejectFirst : nullptr);
#if ORIGO_VIEWER_PROFILING
            ViewerProfile profile(run.device, run.scene.GetScene(), "graph");
#endif
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            const auto& selected = run.scene.GetSelected();
            const auto material = run.scene.GetMaterials().front().id;
            Require(!run.scene.SetSelectedMaterialOverride(0, material), "Probe setup failed");
            const std::array queries{render::SceneProbeRequest{selected.id, 0}};
            for (const bool first : {true, false})
            {
                const auto before = run.fixture.GetReadbackIds().size();
                render::SceneExecution* execution = nullptr;
#if ORIGO_VIEWER_PROFILING
                profile.Begin();
                execution = profile.Scene();
#endif
                auto frame =
                    Take(run.session->SubmitView({.view = view,
                                                  .probes = std::span{queries}.first(first ? 1 : 0),
                                                  .geometryWork = run.request},
                                                 execution));
#if ORIGO_VIEWER_PROFILING
                profile.Submitted(frame, view, run.request);
                static_cast<void>(profile.Finish());
#endif
                auto ids = run.fixture.GetReadbackIds().subspan(before);
                if (first)
                {
                    // Independent probe wire image for the first publication.
                    const auto& receipt = frame.publication;
                    const std::array<uint32_t, 32> probe{1,
                                                         static_cast<uint32_t>(receipt.revision),
                                                         0,
                                                         1,
                                                         0,
                                                         selected.id.GetSlot(),
                                                         selected.id.GetGeneration(),
                                                         selected.geometry.GetSlot(),
                                                         selected.geometry.GetGeneration(),
                                                         material.GetSlot(),
                                                         material.GetGeneration(),
                                                         1};
                    run.fixture.SetReadbackBytes(ids.front(), core::Bytes(probe));
                    ids = ids.subspan(1);
                }
                run.Script(frame.publication, ids);
                if (!first)
                {
                    frame.publication.observationDiagnostic =
                        render::SceneError{render::SceneErrorKind::InvalidScene,
                                           "route scene observations", "unclaimedReadback"};
                    bool reported = false;
                    try
                    {
                        run.history.Track(frame, view, run.request);
                    }
                    catch (const std::runtime_error& e)
                    {
                        reported = std::string_view(e.what()).find("unclaimedReadback") !=
                                   std::string_view::npos;
                    }
                    Require(reported && run.history.IsPending(frame.publication.sequence),
                            "Batch diagnostic discarded an accepted work observation");
                    run.fixture.Complete(frame.publication.point);
                }
                else if (fault != Delivery::Orphan)
                {
                    auto registered = view;
                    if (fault == Delivery::WrongCamera)
                    {
                        registered.nearPlaneMeters *= 2;
                    }
                    run.history.Track(frame, registered, run.request);
                }
                if (first)
                {
                    Require(run.Poll().probesPending && !run.fixture.GetMapAttempts(),
                            "Early Poll consumed an incomplete group");
                }
            }
            Require(!closing || !run.session->Close().canDestroy,
                    "Close skipped the two observations");
            if (closing)
            {
                const auto pending = run.history.PendingCount();
                rhi::test::AllocationCounts counts;
                const auto retry = [&]
                {
                    rhi::test::AllocationCounter counter(
                        run.fixture, run.fixture.GetLastSubmittedValue(), counts);
                    counter.FailNextAllocationOfSize(sizeof(render::GeometryWorkItem) *
                                                     kCourtyardMapCapacity);
                    // The unbuffered Render API still retries the whole batch.
                    return run.session->Poll().settlement;
                }();
                Require(retry.diagnostic &&
                            retry.diagnostic->kind == render::SceneSessionErrorKind::Retry &&
                            retry.probesPending && retry.geometryWorkPending &&
                            run.history.PendingCount() == pending && !run.fixture.GetMapAttempts(),
                        "Retry consumed or abandoned a pending observation");
            }
            bool rejected = false;
            size_t probes = 0;
            try
            {
                const auto observe = [&]([[maybe_unused]] const render::ScenePollResult& batch)
                {
#if ORIGO_VIEWER_PROFILING
                    profile.Collect(batch);
#endif
                    Require(fault != Delivery::ObserverRejected, "Rejected observation batch");
                };
                PollObservations(
                    *run.session, run.observations, &run.history,
                    [&](const auto& probe)
                    {
                        Require(probe.publication.sequence == 1 &&
                                    probe.request.instance == selected.id &&
                                    Take(probe.value).material == material,
                                "Incorrect independent probe");
                        ++probes;
                        Require(fault != Delivery::ProbeRejected, "Rejected probe");
                    },
                    observe);
            }
            catch (const std::runtime_error& e)
            {
                std::cout << e.what() << '\n';
                const std::string_view message(e.what());
                rejected =
                    (fault == Delivery::Orphan &&
                     message == "Unmatched geometry work observation #1") ||
                    (fault == Delivery::WrongCamera &&
                     message == "Mismatched geometry work contents #1") ||
                    (fault == Delivery::Rejected && message == "Rejected first observation") ||
                    (fault == Delivery::ObserverRejected &&
                     message == "Rejected observation batch") ||
                    (fault == Delivery::ProbeRejected && message == "Rejected probe");
                Require(rejected, "Incorrect delivery exception");
            }
            const auto again = run.session->Poll();
#if ORIGO_VIEWER_PROFILING
            const auto& records = profile.Records();
            Require(records.Size() == 2 && !records.Pending() && !records.Rejected(),
                    "A consumer exception interrupted profile settlement");
            for (size_t i = 0; i < records.Size(); ++i)
            {
                const auto* sample = records.Find(records.At(i));
                Require(sample->sequence == i + 1 &&
                            sample->work.state == profiling::Availability::Available &&
                            sample->sceneGraph.state == profiling::Availability::Available,
                        "An independent consumer lost the original publication");
            }
#endif
            std::cout << "Mixed case=" << int(fault) << " closing=" << closing
                      << " maps=" << run.fixture.GetMapAttempts() << " probes=" << probes
                      << " latest=" << run.history.GetLatest().value().result.publication.sequence
                      << " pending=" << run.history.PendingCount()
                      << " nextProbes=" << again.probes.size() << std::endl;
            Require(rejected == (fault != Delivery::Valid) && probes == 1 &&
                        !run.history.PendingCount() && run.fixture.GetMapAttempts() == 9 &&
                        !again.settlement.probesPending && !again.settlement.geometryWorkPending &&
                        run.session->GetState().sequence == 2 && run.history.GetLatest() &&
                        again.probes.empty() && again.geometryWork.empty() &&
                        run.history.GetLatest()->result.publication.sequence == 2 &&
                        run.session->Close().canDestroy && !run.fixture.HasBackendViolations(),
                    "A batch error or unmatched group discarded the next valid observation");
        }

#if ORIGO_VIEWER_CAPTURE
        enum class SnapshotOrder
        {
            TimingFirst,
            WorkFirst,
            WorkBeforeEviction
        };

        using SnapshotPair = std::array<capture::SnapshotReader, 2>;

#if ORIGO_VIEWER_LIVE && ORIGO_VIEWER_CAPTURE_IO
        void CheckLiveSnapshots(WindowCapture& capture, capture::GraphId id)
        {
            LiveWork jobs([] {}, false, kCourtyardMapCapacity);
            constexpr uint64_t kTimeoutMs = 100;
            uint64_t now = ObservationTime();
            uint64_t policy = 0;
            const auto call = [&](std::string_view verb, std::initializer_list<uint64_t> args)
            {
                nlohmann::json reply;
                Require(jobs.Request(verb, args, policy, now, reply) == "ok", "snapshot request");
                return reply.at("job");
            };
            const auto advance = [&] { jobs.Advance(nullptr, policy, false, now, &capture); };
            const auto used = [&] { return capture.History().Retained(); };
            const auto freeze = [&](uint64_t key)
            { return call("freeze", {key, kTimeoutMs, id.operation, id.submission}); };
            freeze(1);
            call("cancel", {1, 1});
            advance();
            Require(call("job", {1}).at("phase") == "cancelled" && !used().readers,
                    "cancelled freeze retained a reader");
            freeze(2);
            now += kTimeoutMs;
            advance();
            Require(call("job", {2}).at("phase") == "expired" && !used().readers,
                    "late freeze retained a reader");
            freeze(3);
            advance();
            const auto frozen = call("job", {3});
            const auto expiry = now + LiveWork::kRetentionMs;
            Require(frozen.at("cutoff") == std::to_string(capture.History().Head().position) &&
                        frozen.at("point") == std::to_string(id.point) && !used().holds &&
                        used().readers == 1 && used().versions == 1 && jobs.DeadlineMs() == expiry,
                    "wrong frozen version, deadline or Hold lifetime");
            call("export", {4, kTimeoutMs, 3});
            call("cancel", {4, 4});
            advance();
            Require(call("job", {4}).at("phase") == "cancelled" && !jobs.Writing(),
                    "cancelled export started writing");
            freeze(5);
            call("export", {6, kTimeoutMs, 3});
            ++policy;
            advance();
            ++policy;
            advance();
            Require(call("job", {5}).at("decision") == "locked" &&
                        call("job", {6}).at("decision") == "locked" && !jobs.Writing() &&
                        freeze(3) == frozen && used().readers == 1,
                    "measurement replayed a request or replaced the old snapshot");
            now = expiry;
            call("export", {7, kTimeoutMs, 3});
            advance();
            Require(call("job", {7}).at("phase") == "expired" && !used().activeBytes &&
                        !jobs.DeadlineMs(),
                    "old version survived expiry");
            freeze(3);
            advance();
            Require(call("job", {3}).at("id") != frozen.at("id") && used().readers == 1,
                    "recycled a frozen identity");
            jobs.Revoke();
            advance();
            Require(!used().activeBytes && !jobs.Writing(), "revocation retained a version");
        }

        void CheckLiveWriter(WindowCapture& capture, capture::GraphId id)
        {
            using capture::Decision;
            std::binary_semaphore done{0};
            std::atomic<bool> cancel{false};
            LiveSnapshots snapshots(kCourtyardMapCapacity, [&] { done.release(); });
            LiveSnapshots::Reference snapshot;
            const auto now = ObservationTime();
            const auto expiry = now + LiveWork::kRetentionMs;
            constexpr uint64_t kFrozen = 1;
            Require(snapshots.Freeze(capture, id.operation, id.submission, kFrozen, expiry,
                                     snapshot) == Decision::Granted,
                    "missing writer input");
            // The first deadline is already due when the writer receives the immutable reader.
            // The remaining writes receive a cancellation before the worker can stage anything.
            for (size_t i = 0; i < LiveSnapshots::kAttempts; ++i)
            {
                cancel.store(i != 0);
                const auto job = kFrozen + i + 1;
                Require(snapshots.Start(kFrozen, job, i ? expiry : now, cancel, snapshot) ==
                                Decision::Granted &&
                            snapshots.Start(kFrozen, job + 1, expiry, cancel, snapshot) !=
                                Decision::Granted &&
                            snapshots.Writing() && done.try_acquire_for(std::chrono::seconds{2}),
                        "writer failed to serialize transfers");
                Require(snapshots.Poll() == (i ? Decision::Cancelled : Decision::Expired) &&
                            !snapshots.Writing() && capture.History().Retained().readers == 1,
                        "writer lost cancellation or kept its reader");
            }
            Require(snapshots.Start(kFrozen, kFrozen + LiveSnapshots::kAttempts + 1, expiry, cancel,
                                    snapshot) == Decision::OverLimit &&
                        !snapshots.Expire(expiry) && !capture.History().Retained().activeBytes,
                    "export budget or last reader was not settled");
        }
#endif

        SnapshotPair CheckSnapshotOrder(const render::SceneShaderArtifacts& shaders,
                                        SnapshotOrder order)
        {
            ObservationSequence run(shaders);
            constexpr uint32_t kOneVisible = 1;
            WindowCapture capture(run.queue, kOneVisible);
            run.capture = &capture;
            run.history.SetCapture(&capture);
            run.output.SetCapture(&capture);
#if ORIGO_VIEWER_PROFILING
            run.profile = std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "graph",
                                                          0, ViewerProfile::kDefaultBudget,
                                                          kOneVisible, &capture);
#endif
            const auto sync = [&]
            {
#if ORIGO_VIEWER_PROFILING
                capture.SyncProfile(run.profile->Records());
#endif
            };
            const auto gpu = [&]
            {
#if ORIGO_VIEWER_PROFILING
                run.profile->CollectGpu();
#endif
                sync();
            };
            const auto work = [&]
            {
                run.session->PollInto(run.observations);
                Require(run.observations.geometryWork.size() == 1,
                        "expected one ready Work result");
#if ORIGO_VIEWER_PROFILING
                run.profile->Receive(run.observations);
#endif
                DispatchObservations(std::move(run.observations), &run.history,
                                     [](auto&&) { throw std::runtime_error("unexpected probe"); });
                sync();
            };
            const auto a = run.Submit(CourtyardShot::Overview, Status::Submitted, true);
            sync();
            const auto& history = capture.History();
            std::array<capture::IndexedEvidence, 1> rows{};
            Require(history.Browse({history.Head()}, rows).written == 1,
                    "missing skipped execution");
            const auto id = rows[0].submission.primary.id;
#if ORIGO_VIEWER_LIVE && ORIGO_VIEWER_CAPTURE_IO
            if (order == SnapshotOrder::TimingFirst)
            {
                CheckLiveSnapshots(capture, id);
                CheckLiveWriter(capture, id);
            }
#endif
            const auto held = capture.Hold(id, {0, 8});
            Require(held && id.point == a.receipt.point.GetValue(), "wrong retained submission");
            run.fixture.Complete(a.receipt.point);
            if (order == SnapshotOrder::WorkFirst)
            {
                work();
            }
            else
            {
                gpu();
            }
            auto first = capture.Freeze(held.key);
            Require(first && first->row.submission.skipped == capture::AcquireSkip::NotReady &&
                        !first->row.submission.output,
                    "first snapshot invented an output");
            const auto initial = first->row.submission;
            if (order == SnapshotOrder::WorkBeforeEviction)
            {
                work();
            }
            const auto b = run.Submit(CourtyardShot::Reverse, Status::Submitted);
            sync();
            Require(!history.Find(id) && history.Tracked(id), "Hold pinned the live slot");
            if (order == SnapshotOrder::TimingFirst)
            {
                work();
            }
            if (order == SnapshotOrder::WorkFirst)
            {
                gpu();
            }
            auto second = capture.Freeze(held.key);
            Require(second && first->cutoff < second->cutoff && initial == first->row.submission &&
                        initial.counts.has_value() == (order == SnapshotOrder::WorkFirst) &&
                        second->row.submission.primary.id == id && !second->row.submission.output &&
                        second->row.submission.skipped == capture::AcquireSkip::NotReady &&
                        second->row.submission.counts == capture::WorkCounts{25, 0} &&
                        second->row.payload == capture::PayloadState::Available &&
                        second->items.empty() && capture.Release(held.key) && !history.Tracked(id),
                    "late delivery crossed versions");
#if ORIGO_VIEWER_PROFILING
            Require(initial.primary.nanoseconds.has_value() ==
                            (order != SnapshotOrder::WorkFirst) &&
                        second->row.submission.primary.nanoseconds && first->row.profile &&
                        second->row.profile == first->row.profile &&
                        second->profileCutoff >= first->profileCutoff,
                    "missing held timing or summary");
#else
            Require(!initial.primary.nanoseconds && !second->row.submission.primary.nanoseconds &&
                        !first->row.profile && !second->row.profile,
                    "invented a profile");
#endif
            run.fixture.Complete(*b.output.point);
            run.Poll();
            sync();
            size_t settled = 0;
            capture.Drain([&](const auto&) { ++settled; });
            Require(settled == 2 && !capture.Rejected() && run.session->Close().canDestroy &&
                        !run.fixture.HasBackendViolations(),
                    "snapshot changed settlement");
            return {std::move(first), std::move(second)};
        }

        void CheckSnapshots(const render::SceneShaderArtifacts& shaders,
                            [[maybe_unused]] const char* destination)
        {
            for (auto order : {SnapshotOrder::TimingFirst, SnapshotOrder::WorkFirst,
                               SnapshotOrder::WorkBeforeEviction})
            {
                auto pair = CheckSnapshotOrder(shaders, order);
                Require(pair[0]->row.submission.primary.id == pair[1]->row.submission.primary.id,
                        "snapshot depended on a closed host");
#ifdef ORIGO_TEST_SNAPSHOT_IO
                if (destination)
                {
                    const std::filesystem::path root(destination);
                    const auto scenario = order == SnapshotOrder::TimingFirst ? "timing"
                                          : order == SnapshotOrder::WorkFirst ? "work"
                                                                              : "early";
                    for (size_t i = 0; i < pair.size(); ++i)
                    {
                        const auto directory = root / (std::string(scenario) + (i ? "-b" : "-a"));
                        const auto staged =
                            capture::StagedPackage::StageSnapshot(*pair[i], directory);
                        staged.Publish();
                    }
                }
#endif
            }
        }

        void CheckSubmissionEvidence(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
            WindowCapture evidence(run.queue);
            run.capture = &evidence;
            run.history.SetCapture(&evidence);
            run.output.SetCapture(&evidence);
#if ORIGO_VIEWER_PROFILING
            // Evict A before its final timing delivery. That delivery retires its history slot.
            constexpr uint32_t kVisible = 1;
            run.profile =
                std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "graph", 0,
                                                ViewerProfile::kDefaultBudget, kVisible, &evidence);
#endif
            const auto a = run.Submit(CourtyardShot::Overview, Status::Submitted);
#if ORIGO_VIEWER_PROFILING
            auto& source = run.profile->Records();
            evidence.SyncProfile(source);
            const auto sampleA = *source.Find(source.At(0));
#endif
            const auto b = run.Submit(CourtyardShot::Reverse, Status::Submitted, true);
            Require(a.receipt.revision == b.receipt.revision &&
                        a.view.worldToView != b.view.worldToView,
                    "expected two different views");
            run.fixture.Complete(a.receipt.point);
            const auto blocked = run.session->SubmitView({.view = b.view});
            const auto* retry = std::get_if<render::SceneSessionError>(&blocked);
            Require(retry && retry->kind == render::SceneSessionErrorKind::Retry,
                    "color reused while output was reading it");
            run.fixture.Complete(*a.output.point);
#if ORIGO_VIEWER_PROFILING
            evidence.SyncProfile(source);
            run.profile->Select("off");
#endif
            // C starts after recording stops while both earlier Work groups remain outstanding.
            constexpr size_t kAmber = 4;
            Require(run.scene.Select(run.scene.GetInstances()[kAmber].id) &&
                        !run.scene.SetSelectedRasterEnabled(false),
                    "edit C");
            auto view =
                OrbitCamera::ForCourtyardShot(CourtyardShot::Reverse).GetView(kCourtyardShotExtent);
            render::SceneExecution* scene = nullptr;
            rendergraph::ExecutionObservation* output = nullptr;
            evidence.Begin(scene, output);
            auto frame =
                Take(run.session->SubmitView({.view = view, .geometryWork = run.request}, scene));
            Require(frame.geometryWorkStatus == Status::BudgetFull &&
                        frame.publication.revision > b.receipt.revision &&
                        frame.color.GetContentRevision() != a.output.colorRevision &&
                        evidence.History().Usage().records == 2,
                    "expected edited C");
            evidence.Submitted(frame, *scene);
            WindowOutput finalOutput(run.device, run.swapchain);
            finalOutput.SetCapture(&evidence);
            run.fixture.FailNextPresent();
            bool failed = false;
            try
            {
                finalOutput.Render(*run.session, std::move(frame), false, nullptr, nullptr, nullptr,
                                   output);
            }
            catch (const std::runtime_error& error)
            {
                failed =
                    std::string_view(error.what()).find("fake present") != std::string_view::npos;
            }
            Require(failed && finalOutput.GetLastSubmission(), "expected submitted output C");
            const auto& c = *finalOutput.GetLastSubmission();
            run.fixture.Complete(c.point);
            run.session->PollInto(run.observations);
            auto& work = run.observations.geometryWork;
            Require(work.size() == 2, "expected two delayed results");
            if (work.front().publication.sequence == a.receipt.sequence)
            {
                std::swap(work.front(), work.back());
            }
#if ORIGO_VIEWER_PROFILING
            run.profile->Collect(run.observations);
#endif
            DispatchObservations(std::move(run.observations), &run.history,
                                 [](auto&&) { throw std::runtime_error("unexpected probe"); });
            std::vector<WindowCapture::Record> rows;
            evidence.Drain([&](const auto& row) { rows.push_back(row); });
            Require(rows.size() == 3 && !evidence.Rejected() && run.session->Close().canDestroy &&
                        !run.history.PendingCount() && !run.fixture.HasBackendViolations(),
                    "lost or duplicated submission evidence");
            std::array<capture::IndexedEvidence, 3> indexed{};
            const auto& index = evidence.History();
#if ORIGO_VIEWER_PROFILING
            const auto delivered = index.Head();
            evidence.SyncProfile(source);
            evidence.SyncProfile(source);
            Require(delivered == index.Head() && !index.Usage().profileGaps && !evidence.Rejected(),
                    "source replay duplicated deliveries");
#endif
            const auto page = index.Browse({index.Head()}, indexed);
            Require(page.written == rows.size() && !page.more && !index.Usage().rejected,
                    "draining in-flight records lost the rolling history");
            for (size_t i = 0; i < rows.size(); ++i)
            {
                Require(indexed[i].submission == rows[i],
                        "indexed submission differs from original");
            }
            const auto& first = rows[0];
            const auto& skipped = rows[1];
            const auto& last = rows[2];
            Require(index.ReadWork(first.primary.id, 0, {}) == 0 &&
                        index.ReadWork(skipped.primary.id, 0, {}) == 0 &&
                        !index.ReadWork(last.primary.id, 0, {}),
                    "empty Work confused with missing Work");
            Require(first.publication == capture::Publication{a.receipt.sceneId, a.receipt.sequence,
                                                              a.receipt.revision} &&
                        skipped.publication == capture::Publication{b.receipt.sceneId,
                                                                    b.receipt.sequence,
                                                                    b.receipt.revision} &&
                        last.publication && last.publication->revision > b.receipt.revision &&
                        first.primary.id.run == skipped.primary.id.run &&
                        last.primary.id.run == first.primary.id.run &&
                        first.primary.id.operation < skipped.primary.id.operation &&
                        skipped.primary.id.operation < last.primary.id.operation &&
                        first.primary.id.point == a.receipt.point.GetValue() && first.output &&
                        first.output->id.point == a.output.point->GetValue() &&
                        first.presentation == capture::Presentation::Presented && first.counts &&
                        first.counts->requested == 25 &&
                        skipped.primary.id.point == b.receipt.point.GetValue() &&
                        skipped.colorRevision == b.output.colorRevision && !skipped.output &&
                        skipped.skipped == capture::AcquireSkip::NotReady && skipped.counts &&
                        skipped.counts->requested == 25 && last.output &&
                        last.output->id.point == c.point.GetValue() &&
                        last.presentation == capture::Presentation::Failed && !last.counts &&
                        last.work == capture::Delivery::BudgetFull && !last.primary.nanoseconds,
                    "submission cross-linked a different view, Work or presentation");
#if ORIGO_VIEWER_PROFILING
            Require(first.primary.nanoseconds && first.output->nanoseconds &&
                        skipped.primary.nanoseconds && !run.profile->Pending(),
                    "stopping the profiler dropped late timings");
            Require(!indexed[0].profile && indexed[1].profile && !indexed[2].profile,
                    "profile eviction destroyed or misattributed evidence");
            // Read two publications under a single cutoff, then overflow the change ring.
            const auto old = source.Head();
            const auto runId = old.run;
            const auto generation = old.generation + 1;
            constexpr profiling::HistoryBudget budget{5, 2, 0, 2, 1024 * 1024, 0, 1024};
            profiling::History replacement(runId, generation, budget);
            evidence.SyncProfile(replacement);
            Require(evidence.LastProfileGap().after == old &&
                        evidence.LastProfileGap().through == replacement.Head() &&
                        !index.Find(skipped.primary.id)->profile,
                    "generation change retained stale links");
            auto publish = [&](profiling::Sample sample)
            {
                sample.key.dictionary = generation;
                Require(replacement.Append(sample).has_value(), "source publication failed");
            };
            publish(sampleA);
            publish(*source.Find(source.At(0)));
            evidence.SyncProfile(replacement);
            const auto projected = replacement.Head();
            const auto one = index.Find(first.primary.id)->profile;
            const auto two = index.Find(skipped.primary.id)->profile;
            Require(one && two && !one->recovered && !two->recovered && one->position == 1 &&
                        two->position == 2 && one->generation == generation &&
                        two->generation == generation && one->draws == sampleA.draws &&
                        one->triangles == sampleA.triangles,
                    "page cutoff used as publication position");
            profiling::Sample attempt{};
            attempt.key = {runId, generation, last.primary.id.operation};
            for (size_t i = 0; i < 3; ++i)
            {
                ++attempt.key.operation;
                publish(attempt);
            }
            evidence.SyncProfile(replacement);
            const auto recovered = index.Head();
            evidence.SyncProfile(replacement);
            const auto link = index.Find(first.primary.id)->profile;
            Require(index.Head() == recovered && link && link->recovered &&
                        link->position == replacement.Head().position &&
                        index.Find(first.primary.id)->submission == first &&
                        index.Usage().profileGaps == 2 && !evidence.Rejected() &&
                        evidence.LastProfileGap().after == projected &&
                        evidence.LastProfileGap().through == replacement.Head(),
                    "missing recovery cutoff or lost capture delivery");
            profiling::History foreign(runId + 1, generation, budget);
            evidence.SyncProfile(foreign);
            Require(index.Head() == recovered && evidence.Rejected() == 1,
                    "foreign source accepted");
            ++attempt.key.operation;
            publish(attempt);
            evidence.SyncProfile(replacement);
            Require(index.Usage().profileGaps == 2 && !index.Find(first.primary.id)->profile &&
                        index.Find(skipped.primary.id)->profile && evidence.Rejected() == 1,
                    "source did not resume from the recovery cutoff");
            profiling::History conflict(runId, generation + 1, budget);
            auto incompatible = sampleA;
            ++incompatible.sceneGraph.id.submission;
            incompatible.key.dictionary = generation + 1;
            Require(conflict.Append(incompatible).has_value(), "failed to construct conflict");
            evidence.SyncProfile(conflict);
            Require(evidence.Rejected() == 2 && !index.Find(first.primary.id)->profile &&
                        index.Find(first.primary.id)->submission == first &&
                        evidence.LastProfileGap().through == conflict.Head(),
                    "conflicting submission acquired a link or overwrote capture");
#else
            Require(!indexed[0].profile && !indexed[1].profile && !indexed[2].profile &&
                        !first.primary.nanoseconds && !first.output->nanoseconds &&
                        !skipped.primary.nanoseconds,
                    "invented timing without profiling");
#endif
        }
#endif

        void CheckDeferredObservations(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
#if ORIGO_VIEWER_PROFILING
            // Only one visible operation. C must evict B before its work arrives.
            run.profile = std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "graph",
                                                          0, ViewerProfile::kDefaultBudget, 1);
            auto& records = run.profile->Records();
            auto& selection =
                run.inspection.emplace(records, devtools::GraphBudget{3, 8 * 1024 * 1024});
#endif
            const auto a = run.Submit(CourtyardShot::Overview, Status::Submitted);
#if ORIGO_VIEWER_PROFILING
            Require(selection.Freeze().Accepted(), "Failed to retain A");
            const auto first = selection.Snapshot();
            selection.Live();
#endif
            const auto b = run.Submit(CourtyardShot::Reverse, Status::Submitted, true);
            CheckOutput(run.output, a.receipt, a.output.colorRevision);
            Require(a.receipt.sceneId == b.receipt.sceneId &&
                        a.receipt.revision == b.receipt.revision &&
                        a.receipt.sequence + 1 == b.receipt.sequence &&
                        a.output.point->GetValue() < b.receipt.point.GetValue() &&
                        a.view.worldToView != b.view.worldToView && run.history.PendingCount() == 2,
                    "Two cameras must share one revision but have distinct submissions");
            run.fixture.Complete(*a.output.point);
#if ORIGO_VIEWER_PROFILING
            run.profile->CollectGpu();
            const auto held = records.At(0);
            Require(selection.Hold(held).Accepted() && selection.Freeze().Accepted() &&
                        selection.Selected().scene.recorded &&
                        selection.Selected().output.state == devtools::GraphRetention::NoSubmission,
                    "Acquire skip borrowed A's graph");
            const auto early = selection.Snapshot();
#endif
            constexpr size_t kAmber = 4;
            Require(run.scene.Select(run.scene.GetInstances()[kAmber].id) &&
                        !run.scene.SetSelectedRasterEnabled(false),
                    "Hide six Amber sections");
            const auto c = run.Submit(CourtyardShot::Reverse, Status::BudgetFull);
#if ORIGO_VIEWER_PROFILING
            const auto& reader = std::as_const(selection);
            const auto head = records.Head();
            const auto trace = run.fixture.GetCommandTrace();
            const auto attempts = run.fixture.GetSubmitAttempts();
            const auto waits = run.fixture.GetWaitAttempts();
            std::array<profiling::Change, 8> changes{};
            const auto delta = reader.Read(early.View().cutoff, changes);
            const auto original = first.View();
            Require(
                records.Size() == 1 && records.At(0) != held && records.Find(held) &&
                    delta.page.written && !delta.page.gap &&
                    reader.Preview(records.At(0)).sample->sequence == c.receipt.sequence &&
                    reader.Selected().handle == held && original.output.recorded &&
                    original.output.recorded->point->GetValue() == a.output.point->GetValue() &&
                    original.scene.recorded->point->GetValue() == a.receipt.point.GetValue() &&
                    early.View().scene.recorded->point->GetValue() == b.receipt.point.GetValue() &&
                    reader.Preview(records.At(0)).output.state == devtools::GraphRetention::Busy &&
                    records.Head() == head && run.fixture.GetCommandTrace() == trace &&
                    run.fixture.GetSubmitAttempts() == attempts &&
                    run.fixture.GetWaitAttempts() == waits,
                "Reader changed the producer or lost an evicted execution");
#endif
            Require(c.receipt.revision > b.receipt.revision &&
                        c.receipt.sequence == b.receipt.sequence + 1 &&
                        c.output.colorRevision != a.output.colorRevision &&
                        !run.history.GetLatest() && run.history.PendingCount() == 2 &&
                        !run.fixture.GetMapAttempts(),
                    "C must publish the edit without inventing actual work counts");
            run.fixture.Complete(b.receipt.point);
            const auto delivered = run.Poll();
            run.CheckLatest(b, 25);
#if ORIGO_VIEWER_PROFILING
            Require(selection.Selected().sample->Pending() && selection.ResumeHold().Accepted(),
                    "Late delivery rewrote the frozen view");
            const auto& earlier = *early.View().sample;
            const auto& late = *selection.Selected().sample;
            Require(earlier.work.state == profiling::Availability::Pending &&
                        earlier.acquireSkip == profiling::AcquireSkip::NotReady &&
                        earlier.sceneGraph.state == profiling::Availability::Pending &&
                        late.sceneGraph.state == profiling::Availability::Available &&
                        late.work.state == profiling::Availability::Available &&
                        late.work.requested == 25 && late.revision == b.receipt.revision &&
                        late.revision != c.receipt.revision &&
                        records.Find(records.At(0))->work.state ==
                            profiling::Availability::BudgetFull,
                    "An edited camera replaced frozen work");
            selection.Live();
            Require(!records.Find(held) &&
                        selection.Selected().sample->sequence == c.receipt.sequence,
                    "Leaving Hold retained an evicted sample");
#endif
            Require(!run.history.PendingCount() && !delivered.geometryWorkPending &&
                        run.fixture.GetMapAttempts() == 8 &&
                        !MatchesWork(run.history.GetLatest()->result, b.receipt, a.view,
                                     run.request, run.queue),
                    "Delayed Poll lost a group or ignored camera identity");
            CheckOutput(run.output, c.receipt, c.output.colorRevision);
            const auto d = run.Submit(CourtyardShot::Reverse, Status::Submitted);
            Require(d.receipt.revision == c.receipt.revision &&
                        d.receipt.sequence == c.receipt.sequence + 1 &&
                        !run.history.IsPending(c.receipt.sequence) &&
                        run.history.IsPending(d.receipt.sequence),
                    "D must not replace the missing C observation");
            const auto closing = run.session->Close();
            Require(!closing.canDestroy && closing.settlement.pendingPoint &&
                        Take(run.queue.Wait(*closing.settlement.pendingPoint, 0)) ==
                            rhi::CompletionStatus::Timeout &&
                        run.Poll().geometryWorkPending,
                    "A timeout discarded D");
            run.fixture.Complete(*d.output.point);
            const auto completed = run.session->Close();
            Require(!completed.canDestroy && !completed.settlement.pendingPoint &&
                        completed.settlement.geometryWorkPending,
                    "Close consumed D instead of Poll");
            Require(!run.Poll().geometryWorkPending && !run.history.PendingCount() &&
                        run.session->Close().canDestroy && run.fixture.GetMapAttempts() == 12 &&
                        !run.fixture.HasBackendViolations(),
                    "Close failed to settle the final observation exactly once");
            run.CheckLatest(d, 19);
            std::cout << "Frozen sequence A presented, B NotReady, C edited/BudgetFull, Poll A+B, "
                         "D delivered on close\n";
        }

#if ORIGO_VIEWER_PROFILING
        void CheckMeasurementReaders()
        {
            // Use the window writer's dictionary and the default measurement size.
            namespace p = profiling;
            constexpr size_t kMembers = 300;
            constexpr size_t kStorageBytes = 16 * 1024 * 1024;
            OffscreenProfile writer("profile");
            const auto dictionary = writer.Definitions();
            const auto bytes =
                sizeof(p::Snapshot) + dictionary.size_bytes() + kMembers * sizeof(p::Sample);
            for (size_t copies : {1u, 2u})
            {
                for (size_t shortfall : {0u, 1u})
                {
                    const auto limit = copies * bytes - shortfall;
                    p::HistoryBudget budget{kMembers,
                                            0,
                                            0,
                                            kMembers,
                                            kStorageBytes,
                                            limit,
                                            kMembers * p::Sample::kMaxRecords};
                    p::History history(writer.Run(), 1, budget, dictionary);
                    std::array<p::Handle, kMembers> handles{};
                    for (size_t i = 0; i < kMembers; ++i)
                    {
                        p::Sample sample;
                        sample.key = {writer.Run(), 1, i + 1};
                        sample.attempt = p::Attempt::Submitted;
                        sample.sequence = i + 1;
                        handles[i] = history.Append(sample).value();
                    }
                    auto first = history.Freeze(handles);
                    Require(first.required == bytes, "incorrect measurement charge");
                    if (limit < bytes)
                    {
                        Require(!first.data && first.refusal == p::Refusal::TooLarge &&
                                    history.SnapshotBytesAvailable() == limit,
                                "a single reader exceeded its budget");
                        continue;
                    }
                    auto shared = first.data;
                    Require(shared && shared->members.size() == kMembers &&
                                history.SnapshotBytesAvailable() == limit - bytes,
                            "sharing duplicated the measurement");
                    first.data.reset();
                    auto second = history.Freeze(handles);
                    if (limit < 2 * bytes)
                    {
                        Require(!second.data && second.refusal == p::Refusal::Busy &&
                                    history.SnapshotBytesAvailable() == limit - bytes,
                                "a shared measurement lost its reservation");
                    }
                    else
                    {
                        Require(second.data && second.data != shared &&
                                    second.data->members.size() == kMembers &&
                                    !history.SnapshotBytesAvailable(),
                                "two freezes must charge two measurements");
                    }
                    second.data.reset();
                    Require(history.SnapshotBytesAvailable() == limit - bytes &&
                                shared->members.back().sequence == kMembers,
                            "independent release changed the shared result");
                    shared.reset();
                    Require(history.SnapshotBytesAvailable() == limit, "measurement charge leaked");
                }
            }
            std::cout << "Frozen measurement bytes " << bytes << " shared, " << 2 * bytes
                      << " independent\n";
        }

        void CheckProfileBudgets()
        {
            constexpr auto recording = app::ProfileRecordingBudget(2, 2, 2);
            static_assert(recording.definitions == 6 && recording.scopes == 6 &&
                          recording.counters == 2);
            constexpr size_t kGroups = 3;
            constexpr size_t kMembers = 5;
            constexpr size_t kBytes = 1'000'001;
            const auto budget = app::ProfileHistoryBudget(kGroups, 1, kMembers, kBytes);
            Require(budget.history == kGroups && budget.pending == 1 &&
                        budget.pins == kMembers + 1 && budget.changes == kGroups * 6 &&
                        budget.historyRecords == kGroups * profiling::Sample::kMaxRecords &&
                        budget.snapshotBytes == kBytes / 2 &&
                        budget.storageBytes + budget.snapshotBytes == kBytes,
                    "Host retention did not cover a full turnover, measurement and Hold");
            for (const auto [groups, members] :
                 {std::pair{kGroups, SIZE_MAX}, std::pair{SIZE_MAX, kMembers}})
            {
                bool rejected = false;
                try
                {
                    static_cast<void>(app::ProfileHistoryBudget(groups, 1, members, kBytes));
                }
                catch (const std::runtime_error&)
                {
                    rejected = true;
                }
                Require(rejected, "Host retention budget wrapped");
            }
            constexpr auto timing = app::GraphTimingBudget(4);
            static_assert(timing.pages == 4 && timing.pendingGroups == timing.pages &&
                          timing.markersPerPage == 2 * (1 + profiling::kMaxTimedPasses) &&
                          timing.resultBytes ==
                              timing.pages * timing.markersPerPage * sizeof(uint64_t));
        }

        void CheckHostTiming(const render::SceneShaderArtifacts& shaders)
        {
            struct FakeClock
            {
                uint64_t now = 1000;
                size_t reads = 0;
                static uint64_t Read(void* state) noexcept
                {
                    auto& clock = *static_cast<FakeClock*>(state);
                    ++clock.reads;
                    return clock.now;
                }
            } clock;
            ObservationSequence run(shaders);
            run.profile = std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "cpu");
            auto& records = run.profile->Records();
            auto& timing = run.timingHistory;
            timing = WindowTiming({&clock, FakeClock::Read, 1'000'000'000});
            const auto now = [&] { return app::FrameTime{std::chrono::nanoseconds{clock.now}}; };
            auto surface = run.swapchain.GetInfo();
            MeasurementSurface displayed{surface.generation};
            auto resized = surface.extent;
            ++resized.width;
            Require(!displayed.Changed(surface.extent, surface, false) &&
                        displayed.Changed(resized, surface, false) &&
                        displayed.Changed(surface.extent, surface, true),
                    "Start admitted a resize or pending rebuild");
            ++surface.generation;
            Require(displayed.Changed(surface.extent, surface, false),
                    "Same-size replacement crossed the measurement boundary");

            timing.Poll([&] { timing.Enable(true); });
            Require(clock.reads == 0, "Off span read an end clock after recording started");
            timing.Poll(
                [&]
                {
                    timing.Enable(false);
                    timing.Enable(true);
                });
            Require(clock.reads == 1 && !timing.Start(now())->poll.calls,
                    "An old span leaked across a configuration change");
            timing.Enable(false);
            clock.reads = 0;
            timing.Enable(run.profile->Enabled());
            const auto first = run.Submit(CourtyardShot::Overview, Status::Submitted, false, now());
            const auto selected = records.At(0);
            const auto& start = records.Find(selected)->host.value();
            Require(start.startNs == clock.now && !start.intervalNs && records.Hold(selected),
                    "First operation invented a host interval or lost its Hold");
            constexpr auto members = ViewerProfile::kWindowMembers;
            Require(records.PinsAvailable() == members, "Wrong window retention budget");
            {
                profiling::MeasurementWindow window(records, {members, 0, members, 10});
                Require(!records.PinsAvailable(), "Window failed to reserve all members");
            }
            records.Release(selected);
            const auto attempts = run.fixture.GetSubmitAttempts();
            const auto waits = run.fixture.GetWaitAttempts();
            WindowSchedule schedule({app::FramePacing::Uncapped}, 1);
            constexpr uint64_t kRetryNs = 2'000'000;
            clock.now += 10;
            for (int tick = 0; tick < 3; ++tick)
            {
                timing.WaitForEvents([&] { clock.now += kRetryNs; });
                if (tick == 2)
                {
                    run.fixture.Complete(*first.output.point);
                }
                const auto preflight = schedule.Prepare(
                    now(), true, false,
                    [&]
                    {
                        const bool ready = timing.FrameReady(
                            [&]
                            {
                                clock.now += 2;
                                return Take(run.queue.Query(*first.output.point)) ==
                                       rhi::CompletionStatus::Completed;
                            });
                        if (!ready)
                        {
                            schedule.RetryFrame(now());
                        }
                        return ready;
                    },
                    [&](bool defer, bool)
                    {
                        Require(!defer, "Interactive slot check deferred collection");
                        run.profile->BeforeWindowPoll();
                        static_cast<void>(timing.Poll(
                            [&]
                            {
                                clock.now += 3;
                                return run.Poll();
                            }));
                        if (tick == 0)
                        {
                            timing.RetryPresentation([&] { clock.now += 5; });
                        }
                    });
                if (preflight != WindowSchedule::Preflight::Ready)
                {
                    Require(preflight == WindowSchedule::Preflight::Maintained &&
                                records.Size() == 1 && run.fixture.GetSubmitAttempts() == attempts,
                            "A blocked frame slot created a submission");
                    continue;
                }
                schedule.OnFrameStarted(now());
                const auto next =
                    run.Submit(CourtyardShot::Reverse, Status::Submitted, false, now());
                run.fixture.Complete(*next.output.point);
                static_cast<void>(run.Poll());
            }
            Require(records.Size() == 2 && !records.Pending() && run.presented.size() == 2 &&
                        run.fixture.GetSubmitAttempts() == attempts + 2 &&
                        run.fixture.GetWaitAttempts() == waits,
                    "Expected one more scene and output without a queue wait");
            const auto& row = *records.Find(records.At(1));
            const auto& host = row.host.value();
            constexpr auto kElapsedNs = 10 + 3 * (kRetryNs + 2 + 3) + 5;
            Require(row.sequence == first.receipt.sequence + 1 && row.step == 2 &&
                        host.startNs == start.startNs + kElapsedNs &&
                        host.intervalNs == kElapsedNs && host.poll.calls == 3 &&
                        host.poll.nanoseconds == 9 && host.presentRetry.calls == 1 &&
                        host.presentRetry.nanoseconds == 5 && host.frameCheck.calls == 3 &&
                        host.frameCheck.nanoseconds == 6 && host.frameNotReady == 2 &&
                        host.eventWait.calls == 3 && host.eventWait.nanoseconds == 3 * kRetryNs,
                    "Host time lost a retry, counted a query as a wait or moved the start");

            const auto actualStart = now();
            clock.now += 7;
            const auto immediate = timing.Start(actualStart);
            Require(immediate && immediate->startNs == host.startNs && immediate->intervalNs == 0 &&
                        !immediate->eventWait.calls && !immediate->eventWait.nanoseconds,
                    "An immediate frame re-read its start or invented a window wait");
            Require(run.session->Close().canDestroy, "Host timing left a submission outstanding");
            const auto visits = [&](const profiling::Sample& sample)
            {
                for (const auto& counter : std::span(sample.counters).first(sample.counterCount))
                {
                    const auto& definition = records.Definitions()[counter.definition].metadata;
                    if (definition.key == "work.releaseReferenceVisits")
                    {
                        return std::get<uint64_t>(counter.value);
                    }
                }
                throw std::runtime_error("Missing reference visits");
            };
            // The first publication replaces nothing. The second retires the first use
            // during Poll and replaces its publication during Submit.
            Require(visits(*records.Find(selected)) == 0 && visits(row) == 2 * kCourtyardInstances,
                    "Repeated blocked polls lost or repeated the previous submission's releases");
            run.profile->BeforeWindowPoll();
            run.profile->Select("off");
            run.profile->BeforeWindowPoll();
            Require(run.scene.GetScene().BeginWorkCounts() && run.scene.GetScene().EndWorkCounts(),
                    "Stopping between poll and submission left scene counters active");
            timing.Enable(run.profile->Enabled());
            const auto reads = clock.reads;
            size_t polls = 0, retries = 0, checks = 0, events = 0;
            timing.Poll([&] { ++polls; });
            timing.RetryPresentation([&] { ++retries; });
            timing.WaitForEvents([&] { ++events; });
            const bool ready = timing.FrameReady([&] { return ++checks == 1; });
            Require(ready && !timing.Start(now()) && reads == clock.reads && checks == 1 &&
                        polls == 1 && retries == 1 && events == 1,
                    "Disabled measurement read a clock or changed business calls");
            timing.Enable(true);
            const auto resumed = timing.Start(now());
            Require(resumed && !resumed->intervalNs && !resumed->frameCheck.calls &&
                        !resumed->poll.calls && !resumed->eventWait.calls &&
                        !resumed->presentRetry.calls,
                    "Host time crossed a disabled interval");
        }

        void CheckTimingDelivery(const render::SceneShaderArtifacts& shaders)
        {
            namespace p = profiling;
            namespace rg = rendergraph;
            ObservationSequence run(shaders);
            const auto frame = run.Submit(CourtyardShot::Overview, Status::Submitted);
            run.fixture.Complete(*frame.output.point);
            run.Poll();
            constexpr size_t kBytes = 1024 * 1024;
            p::History history(1, 1, {1, 1, 1, 4, kBytes, kBytes, 16});
            p::Sample sample;
            sample.key = {1, 1, 1};
            auto& graph = sample.sceneGraph;
            graph.id = {2, 3, frame.receipt.point.GetValue(), 1, 1};
            // Controlled producers may use role-local graph and submission numbers.
            sample.outputGraph.id = {2, 3, frame.output.point->GetValue(), 1, 1};
            graph.state = p::Availability::Pending;
            graph.requested = graph.actual = p::TimingDetail::All;
            graph.domain = graph.page = graph.generation = graph.count = 1;
            rg::GpuTimingResult result;
            result.key = {1, 1, 2, 3};
            result.point = frame.receipt.point;
            result.recording = {1, 1, 1, 4};
            result.clock = {rhi::TimestampStage::EndOfPipe, 8, 2, 1'000'000'000, 1};
            result.upperBoundNs = 100;
            result.plan.decision = {rg::TimingMode::All, rg::TimingMode::All};
            result.plan.graph = {0, 3};
            result.plan.passes.push_back({0, "body", 0, rg::PassKind::Graphics, {1, 2}, 1});
            result.ticks = {250, 251, 6, 5};
            const auto deliver = [&]() -> const p::GpuRecord&
            {
                const auto handle = history.Append(sample).value();
                Require(app::DeliverTiming(history, handle, run.queue, result, 1, 100) &&
                            !history.Pending(),
                        "Failed to settle a timing");
                return history.Find(handle)->sceneGraph;
            };
            const auto& invalid = deliver();
            Require(invalid.state == p::Availability::ReadFailed &&
                        invalid.failure == p::GpuFailure::DecodeInvalidRange &&
                        !invalid.graph.nanoseconds && !invalid.passes.front().body.nanoseconds,
                    "Out-of-graph body reached history as a measurement");
            ++sample.key.operation;
            ++result.key.operation;
            result.ticks[2] = 5;
            const auto& valid = deliver();
            Require(valid.state == p::Availability::Available &&
                        valid.stage == p::TimestampStage::EndOfPipe &&
                        valid.graph.nanoseconds == 11,
                    "Lost the recorded clock stage");
            ++sample.key.operation;
            ++result.key.operation;
            result.plan.decision.requested = rg::TimingMode::Selected;
            const auto& wrong = deliver();
            Require(wrong.state == p::Availability::InvalidIdentity &&
                        wrong.failure == p::GpuFailure::None && !wrong.graph.nanoseconds,
                    "Delivered a timing for another admission decision");
            ++sample.key.operation;
            ++result.key.operation;
            graph.requested = p::TimingDetail::Selected;
            graph.actual = p::TimingDetail::Graph;
            graph.count = 0;
            graph.issue = static_cast<uint32_t>(rg::TimingIssue::MissingPass);
            result.plan.decision = {rg::TimingMode::Selected, rg::TimingMode::Graph,
                                    rg::TimingIssue::MissingPass};
            result.plan.passes.clear();
            result.plan.graph.end = 1;
            result.recording.count = 2;
            result.ticks.clear();
            result.error = rhi::RhiErrorKind::Backend;
            const auto& failed = deliver();
            Require(failed.state == p::Availability::ReadFailed && failed.issue == graph.issue &&
                        failed.failure == p::GpuFailure::ReadBackend &&
                        run.session->Close().canDestroy,
                    "Read failure overwrote the fallback decision");
        }

        void CheckReaderIsolation(const render::SceneShaderArtifacts& shaders)
        {
            const auto exercise = [&](bool read)
            {
                ObservationSequence run(shaders);
                run.profile =
                    std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "all");
                if (read)
                {
                    run.inspection.emplace(run.profile->Records(),
                                           devtools::GraphBudget{2, 1024 * 1024});
                }
                devtools::FrozenProfile copy;
                std::vector<rhi::test::ObservationCounts> counts;
                size_t polls = 0;
                for (size_t i = 0; i <= kFrameSlots; ++i)
                {
                    const auto frame = run.Submit(CourtyardShot::Overview, Status::Submitted);
                    counts.push_back(run.fixture.GetObservationCounts());
                    if (read)
                    {
                        auto& host = *run.inspection;
                        if (!i)
                        {
                            Require(host.Hold(host.Selected().handle).Accepted() &&
                                        host.Freeze().Accepted(),
                                    "Failed to arm readers");
                            copy = host.Snapshot();
                        }
                        const auto& reader = std::as_const(host);
                        std::array<profiling::Change, 3> changes{};
                        const auto delta = reader.Read(copy.View().cutoff, changes);
                        Require(reader.Selected().sample->Pending() && !delta.page.stale &&
                                    reader.Preview(reader.Records().At(i)).sample->sequence ==
                                        frame.receipt.sequence &&
                                    run.fixture.GetObservationCounts() == counts.back(),
                                "Reading a selection polled or touched GPU resources");
                    }
                    run.fixture.Complete(*frame.output.point);
                    static_cast<void>(run.Poll());
                    ++polls;
                    const auto& records = run.profile->Records();
                    const auto& sample = *records.Find(records.At(i));
                    Require(!records.Pending() &&
                                sample.sceneGraph.state == profiling::Availability::Available &&
                                sample.outputGraph.state == profiling::Availability::Available &&
                                sample.work.state == profiling::Availability::Available,
                            "Graph retention blocked reuse or lost a timing");
                    counts.push_back(run.fixture.GetObservationCounts());
                }
                Require(run.session->Close().canDestroy && !run.fixture.HasBackendViolations(),
                        "A reader delayed retirement");
                run.inspection.reset();
                run.profile.reset();
                run.session.reset();
                counts.push_back(run.fixture.GetObservationCounts());
                Require(!counts.back().livePages && counts.back().pageCreations &&
                            counts.back().timestampReads &&
                            (!read || (copy.View().scene.plan && copy.View().output.recorded &&
                                       copy.View().sample->Pending())),
                        "A snapshot retained GPU pages or lost CPU evidence");
                std::cout << "Inspection readers=" << read << " polls=" << polls
                          << " queries=" << counts.back().queries
                          << " pages=" << counts.back().pageCreations
                          << " reads=" << counts.back().timestampReads
                          << " maps=" << counts.back().maps
                          << " submits=" << counts.back().submissions << '\n';
                return std::pair{counts, run.fixture.GetCommandTrace()};
            };
            const auto baseline = exercise(false);
            Require(exercise(true) == baseline,
                    "Readers changed timing traffic or resource lifetime");
        }

        void CheckSlotTimingReuse(const render::SceneShaderArtifacts& shaders)
        {
            using State = profiling::Availability;
            ObservationSequence run(shaders);
            run.profile =
                std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "graph");
            const auto first = run.Submit(CourtyardShot::Overview, Status::Submitted);
            const auto second = run.Submit(CourtyardShot::Reverse, Status::Submitted);
            const auto& records = run.profile->Records();

            // Only the scene page has returned. The other three pages are still occupied.
            run.fixture.Complete(first.receipt.point);
            static_cast<void>(run.Poll());
            const auto& oldest = *records.Find(records.At(0));
            Require(oldest.sceneGraph.state == State::Available &&
                        oldest.outputGraph.state == State::Pending,
                    "Expected separate scene and output completion");

            // Complete the output at the slot check. Polling before that check would
            // leave only one free page for the two timing requests on the next frame.
            WindowSchedule schedule({app::FramePacing::Uncapped}, 1);
            unsigned queries = 0, polls = 0;
            const auto preflight = schedule.Prepare(
                app::FrameTime{}, true, false,
                [&]
                {
                    ++queries;
                    run.fixture.Complete(*first.output.point);
                    return Take(run.queue.Query(*first.output.point)) ==
                           rhi::CompletionStatus::Completed;
                },
                [&](bool defer, bool)
                {
                    if (!defer)
                    {
                        ++polls;
                        static_cast<void>(run.Poll());
                    }
                });
            Require(preflight == WindowSchedule::Preflight::Ready && queries == 1 && polls == 1 &&
                        oldest.outputGraph.state == State::Available,
                    "Slot preflight failed to reclaim the completed output timing page");
            const auto next = run.Submit(CourtyardShot::Overview, Status::Submitted);
            const auto& reused = *records.Find(records.At(2));
            Require(reused.sceneGraph.state == State::Pending &&
                        reused.outputGraph.state == State::Pending &&
                        second.output.point->GetValue() < next.receipt.point.GetValue(),
                    "Slot reuse lost timing coverage");
            run.fixture.Complete(*next.output.point);
            static_cast<void>(run.Poll());
            Require(!records.Pending() && reused.outputGraph.state == State::Available &&
                        run.session->Close().canDestroy,
                    "Reused timing pages did not settle");
        }

        void CheckIndependentBudgets(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
            run.profile = std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "all");
            // Deliver work but withhold the GPU poll, keeping both pairs of pages occupied.
            for (size_t i = 0; i < kFrameSlots; ++i)
            {
                const auto frame = run.Submit(CourtyardShot::Overview, Status::Submitted);
                run.fixture.Complete(*frame.output.point);
                auto batch = run.session->Poll();
                run.profile->Receive(batch);
                DispatchObservations(std::move(batch), &run.history,
                                     [](auto&&) { throw std::runtime_error("Unexpected probe"); });
            }
            const auto next = run.Submit(CourtyardShot::Reverse, Status::Submitted);
            run.fixture.Complete(*next.output.point);
            static_cast<void>(run.Poll());
            const auto& records = run.profile->Records();
            const auto& last = *records.Find(records.At(kFrameSlots));
            using State = profiling::Availability;
            Require(!records.Pending() && last.sceneGraph.state == State::BudgetFull &&
                        last.outputGraph.state == State::BudgetFull &&
                        last.work.state == State::Available && last.work.requested == 25 &&
                        records.Find(records.At(0))->sceneGraph.state == State::Available &&
                        run.session->Close().canDestroy,
                    "Timing exhaustion blocked work or displaced a previous result");
        }

        void CheckMeasurementProbe(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
            ViewerProfile profile(run.device, run.scene.GetScene(), "off");
            const nlohmann::json device;
            ViewerMeasurement measurement(device, {}, true, false);
            WindowConditions conditions{};
            conditions.surface.extent = kCourtyardShotExtent;
            measurement.Prepare(profile, run.queue, conditions, false, false);
            const auto view = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview)
                                  .GetView(kCourtyardShotExtent);
            const auto probes = run.scene.GetProbeRequests();
            const auto version = profile.Version();

            // Locate Start with the same panel layout, then drive the Viewer with diagnostics off.
            std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(
                ImGui::CreateContext(), ImGui::DestroyContext);
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = {1000, 780};
            io.Fonts->Build();
            const auto draw = [&](uint64_t sequence, devtools::PanelLayout* layout = nullptr)
            {
                ImGui::NewFrame();
                ImGui::SetNextWindowPos({0, 0});
                ImGui::SetNextWindowSize(io.DisplaySize);
                ImGui::Begin("Measurement");
                if (layout)
                {
                    const devtools::MeasurementLimits limits{.history = profile.Records(),
                                                             .maxMembers =
                                                                 ViewerProfile::kWindowMembers,
                                                             .gpu = true};
                    (void)devtools::MeasurementPanel{}.Draw({limits, nullptr, nullptr, 0, 0, {}},
                                                            layout);
                }
                else
                {
                    measurement.Draw(profile, sequence);
                }
                const float bottom = ImGui::GetCursorPosY();
                ImGui::End();
                ImGui::Render();
                return bottom;
            };
            devtools::PanelLayout layout;
            const float initial = draw(0, &layout);
            const auto start = std::ranges::find_if(layout, [](const auto& item)
                                                    { return item.name == "Start measurement"; });
            Require(start != layout.end(), "Missing measurement control");
            const auto [x0, y0, x1, y1] = start->rect;
            const auto request = [&](uint64_t sequence)
            {
                // A refusal appears above the controls and moves the button down.
                const float offset = draw(sequence) - initial;
                io.AddMousePosEvent((x0 + x1) / 2, (y0 + y1) / 2 + offset);
                draw(sequence);
                io.AddMouseButtonEvent(0, true);
                draw(sequence);
                io.AddMouseButtonEvent(0, false);
                draw(sequence);
                measurement.Prepare(profile, run.queue, conditions, false, false);
                return offset;
            };
            const auto begin = [&](const render::SceneSettlement& pending)
            {
                measurement.StartIfRequested(profile, conditions, conditions.surface.extent,
                                             std::chrono::steady_clock::now(),
                                             pending.probesPending);
            };
            const auto submitted =
                Take(run.session->SubmitView({.view = view, .probes = probes})).publication;
            request(submitted.sequence);
            const auto pending = run.Poll();
            begin(pending);
            const bool refused = !measurement.Active() && profile.Version() == version;
            run.fixture.Complete(submitted.point);
            const auto delivered = run.session->Poll();
            Require(run.session->Close().canDestroy, "Probe session did not close");
            Require(pending.probesPending, "Expected a probe in flight");
            Require(refused, "Measurement started before the probe settled");
            Require(!delivered.settlement.probesPending && delivered.probes.size() == probes.size(),
                    "Rejected measurement lost the existing probe");
            begin(delivered.settlement);
            Require(!measurement.Active(), "Rejected Start replayed after probe completion");
            Require(request(submitted.sequence) > 0, "Probe refusal was not displayed");
            conditions.surface.extent = {1280, 720};
            for (const auto size : {rhi::Extent2D{960, 540}, rhi::Extent2D{800, 600}})
            {
                Require(measurement.Starting(), "Missing scaled measurement request");
                measurement.StartIfRequested(profile, conditions, size,
                                             std::chrono::steady_clock::now(), false);
                Require(!measurement.Starting() && !measurement.Active() &&
                            profile.Version() == version,
                        "A scaled measurement reserved records or changed recording");
                begin(delivered.settlement);
                Require(!measurement.Active(), "A rejected request started on return to native");
                Require(request(submitted.sequence) > 0,
                        "Scaled measurement refusal was not displayed");
            }
            begin(delivered.settlement);
            Require(measurement.Active(), "A fresh Start failed after return to native");
            measurement.Close(profile);
        }

        void CheckProfileSwitches(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
            run.profile = std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "off");
            auto& records = run.profile->Records();
            const auto unobserved = run.Submit(CourtyardShot::Overview, Status::Submitted);
            run.profile->Select("all");
            run.fixture.Complete(*unobserved.output.point);
            static_cast<void>(run.Poll());
            Require(!records.Size(), "Enabling after submission invented an attempt");
            const auto observed = run.Submit(CourtyardShot::Reverse, Status::Submitted);
            const auto handle = records.At(0);
            run.profile->Select("off");
            run.fixture.Complete(*observed.output.point);
            static_cast<void>(run.Poll());
            const auto snapshot = records.Freeze(std::span{&handle, 1});
            const auto& entry = snapshot.data->members.front();
            Require(!records.Pending() && entry.configuration == 2 && entry.sampling.scopes &&
                        entry.sampling.counters &&
                        entry.sceneGraph.requested == profiling::TimingDetail::All &&
                        entry.outputGraph.actual == profiling::TimingDetail::All &&
                        entry.sequence == observed.receipt.sequence && entry.work.requested == 25 &&
                        entry.sceneGraph.state == profiling::Availability::Available &&
                        entry.outputGraph.state == profiling::Availability::Available &&
                        entry.outputGraph.count && entry.sceneGraph.count && entry.scopeCount &&
                        entry.counterCount,
                    "Stopping discarded an admitted profile");
            // Use a real pass name, then change the caller's buffer before submission.
            ViewerRecording target{{false, false}, rendergraph::TimingMode::Selected};
            target.scene = entry.sceneGraph.passes.front().name;
            target.sceneOccurrence = entry.sceneGraph.passes.front().occurrence;
            run.profile->Configure(target);
            target.scene.fill(0);
            const auto selected = run.Submit(CourtyardShot::Overview, Status::Submitted);
            run.fixture.Complete(*selected.output.point);
            static_cast<void>(run.Poll());
            const auto& gpu = *records.Find(records.At(1));
            Require(gpu.configuration == 4 &&
                        gpu.sceneGraph.state == profiling::Availability::Available &&
                        gpu.sceneGraph.requested == profiling::TimingDetail::Selected &&
                        gpu.sceneGraph.actual == profiling::TimingDetail::Selected &&
                        gpu.sceneGraph.target == entry.sceneGraph.passes.front().name &&
                        gpu.outputGraph.requested == profiling::TimingDetail::Off &&
                        gpu.sceneGraph.count == 1 && gpu.sceneGraph.targetOccurrence == 0 &&
                        gpu.outputGraph.state == profiling::Availability::NotSelected &&
                        !gpu.scopeCount && !gpu.counterCount && !records.Pending(),
                    "GPU-only pass selection lost its target or enabled CPU recording");
            {
                devtools::ProfileInspection reader(records, {1, 1024 * 1024});
                const auto counts = run.fixture.GetObservationCounts();
                const auto copies = run.fixture.GetReadbackIds().size();
                const auto attempts = run.fixture.GetBeginAttempts();
                const auto version = run.profile->Version();
                for (size_t i = 0; i < 20; ++i)
                {
                    Require(reader.Hold(records.At(i % 2)).Accepted() &&
                                reader.Selected().scene.state ==
                                    devtools::GraphRetention::NotRequested &&
                                reader.Selected().output.state ==
                                    devtools::GraphRetention::NotRequested &&
                                !reader.BeginGraph(),
                            "History requested a graph");
                }
                Require(run.fixture.GetObservationCounts() == counts &&
                            run.fixture.GetReadbackIds().size() == copies &&
                            run.fixture.GetBeginAttempts() == attempts &&
                            run.profile->Version() == version,
                        "Selection changed observation or submission work");
            }
            for (const bool scopes : {true, false})
            {
                run.profile->Configure({{scopes, !scopes}});
                const auto sample = run.Submit(CourtyardShot::Overview, Status::Submitted);
                run.fixture.Complete(*sample.output.point);
                static_cast<void>(run.Poll());
                const auto& cpu = *records.Find(records.At(records.Size() - 1));
                Require((cpu.scopeCount != 0) == scopes && (cpu.counterCount != 0) != scopes &&
                            cpu.sampling.scopes == scopes && cpu.sampling.counters != scopes &&
                            cpu.sceneGraph.state == profiling::Availability::NotSelected,
                        "CPU switches were coupled");
            }
            run.profile.reset();
            run.profile = std::make_unique<ViewerProfile>(run.device, run.scene.GetScene(), "cpu");
            const auto next = run.Submit(CourtyardShot::Reverse, Status::Submitted);
            run.fixture.Complete(*next.output.point);
            static_cast<void>(run.Poll());
            auto& current = run.profile->Records();
            Require(!current.Find(handle) && current.Head().run != entry.key.run &&
                        current.Find(current.At(0))->sceneGraph.state ==
                            profiling::Availability::NotSelected &&
                        run.session->Close().canDestroy,
                    "A new run accepted an old key");
        }
#endif

        void CheckForeignDelivery(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
            const auto frame = run.Submit(CourtyardShot::Overview, Status::Submitted);
            run.fixture.Complete(*frame.output.point);
            auto batch = run.session->Poll();
            auto& work = batch.geometryWork.at(0);
            auto& receipt = work.publication;
            const auto reject = [&]
            {
                Require(run.history.Settle(batch.geometryWork, batch.settlement) &&
                            run.history.IsPending(frame.receipt.sequence) &&
                            !run.history.GetLatest(),
                        "A foreign observation claimed a pending submission");
                receipt = frame.receipt;
            };
            ++receipt.sceneId;
            reject();
            ++receipt.sequence;
            reject();
            receipt.point = *frame.output.point;
            reject();
            Require(!run.history.Settle(batch.geometryWork, batch.settlement) &&
                        !run.history.PendingCount() && run.session->Close().canDestroy,
                    "The genuine work observation could not settle");
            run.CheckLatest(frame, kCourtyardMapCapacity);
        }

        void CheckFollowedItem()
        {
            render::GeometryWorkDetails data;
            data.list = {{3, 0, 2, 1}, {2, 1, 1, 1}};
            data.statistics.effectiveCount = 2;
            const FollowedItem target{1, data.list.front()};
            std::swap(data.list[0], data.list[1]);
            Require(target.Find(1, data) == 1 && !target.Find(2, data),
                    "Tracking must survive Append reordering, not a scene change");
            data.statistics.effectiveCount = 1;
            Require(!target.Find(1, data), "An old tail was presented as a current item");
            data.statistics.effectiveCount = 2;
            ++data.list[1].instanceGeneration;
            Require(!target.Find(1, data), "Tracking silently switched to a reused slot");
        }

        void CheckTerminalObservation(const render::SceneShaderArtifacts& shaders)
        {
            ObservationSequence run(shaders);
#if ORIGO_VIEWER_CAPTURE
            WindowCapture recorder(run.queue);
            run.capture = &recorder;
            run.history.SetCapture(&recorder);
            run.output.SetCapture(&recorder);
#endif
#if ORIGO_VIEWER_PROFILING
            run.profile = std::make_unique<ViewerProfile>(
                run.device, run.scene.GetScene(), "all", ViewerProfile::kWindowMembers,
                ViewerProfile::kDefaultBudget, ViewerProfile::kHistoryGroups, run.capture);
#endif
            const auto frame = run.Submit(CourtyardShot::Overview, Status::Submitted);
#if ORIGO_VIEWER_CAPTURE
            const auto& history = recorder.History();
            std::array<capture::IndexedEvidence, 1> rows{};
            Require(history.Browse({history.Head()}, rows).written == 1, "Missing submission");
            const auto id = rows.front().submission.primary.id;
            const auto hold = recorder.Hold(id);
            const auto early = recorder.Freeze(hold.key);
            Require(hold && early && early->row.submission.output &&
                        early->row.submission.work == capture::Delivery::Pending &&
                        id.point == frame.receipt.point.GetValue(),
                    "Missing pending Work before device loss");
#endif
            run.fixture.FailReadback(run.fixture.GetReadbackIds().front(),
                                     rhi::RhiErrorKind::DeviceLost);
            run.fixture.Complete(*frame.output.point);
            const auto fault = run.Poll();
            const auto closed = run.session->Close();
#if ORIGO_VIEWER_PROFILING
            const auto& records = run.profile->Records();
            const auto& item = *records.Find(records.At(0));
            Require(!records.Pending() && item.work.state == profiling::Availability::ReadFailed &&
                        item.sceneGraph.state == profiling::Availability::ReadFailed &&
                        item.sceneGraph.failure == profiling::GpuFailure::ReadDeviceLost &&
                        !item.sceneGraph.issue && item.sceneGraph.generation &&
                        item.sceneGraph.stage == profiling::TimestampStage::AllCommands &&
                        item.attempt == profiling::Attempt::Submitted &&
                        item.outputGraph.id.point == frame.output.point->GetValue(),
                    "Terminal observation failure revoked a queued submission");
#endif
#if ORIGO_VIEWER_CAPTURE
            const auto late = recorder.Freeze(hold.key);
            const auto* live = history.Find(id);
            Require(live && late && early->cutoff < late->cutoff &&
                        early->row.submission == rows.front().submission &&
                        late->row.submission == live->submission &&
                        live->submission.work == capture::Delivery::Failed &&
                        !live->submission.counts && live->submission.primary.id == id &&
                        live->submission.output &&
                        live->submission.output->id == early->row.submission.output->id &&
                        live->submission.output->id.point == frame.output.point->GetValue(),
                    "Terminal settlement lost a submission or changed an earlier snapshot");
            const auto cutoff = history.Head();
            run.Poll();
            size_t drained = 0;
            recorder.Drain(
                [&](const auto& row)
                {
                    Require(!row.Pending() && row == late->row.submission,
                            "Closing reported an undeliverable observation");
                    ++drained;
                },
                true);
            Require(drained == 1 && history.Head() == cutoff && !recorder.Rejected() &&
                        recorder.Release(hold.key),
                    "Repeated terminal settlement changed the history");
#endif
            Require(fault.diagnostic &&
                        fault.diagnostic->kind == render::SceneSessionErrorKind::Terminal &&
                        !run.history.PendingCount() && !run.history.GetLatest() &&
                        closed.status == render::SceneCloseStatus::Faulted && closed.canDestroy &&
                        !run.fixture.HasBackendViolations(),
                    "Device loss must abort rather than deliver the observation");
        }

#if ORIGO_VIEWER_CAPTURE
        void CheckTerminalWorkBatch(const render::SceneShaderArtifacts& shaders)
        {
            using capture::Decision;
            using capture::Delivery;
            ObservationSequence run(shaders, RejectFirst);
            rendergraph::CapturePool pool(run.device, WindowCapture::kResourceBudget);
            WindowCapture recorder(run.queue);
            run.capture = &recorder;
            run.history.SetCapture(&recorder);
            run.output.SetCapture(&recorder);
            auto& gpu = run.fixture;
            const auto first = run.Submit(CourtyardShot::Overview, Status::Submitted, true);
            gpu.Complete(first.receipt.point);

            // Leave the first group for the same Poll that loses the device reading the second.
            render::SceneExecution* execution = nullptr;
            rendergraph::ExecutionObservation* output = nullptr;
            recorder.Begin(execution, output);
            render::GeometryWorkRequest request{};
            const auto offer =
                recorder.InspectWork(*run.session, *execution, first.view, request, false);
            auto& once = recorder.StartWork(offer.target);
            Require(once.Request({offer.target, 1, offer.bytes, 0, capture::Companion::Required}) ==
                            Decision::Granted &&
                        once.Seal(offer, 0, Decision::Granted),
                    "Missing combined observation");
            request.inspection = render::GeometryWorkInspection::Detailed;
            const auto resource =
                recorder.PrepareResource(render::WorkCaptureTarget::CountsAroundAppend, pool);
            const auto before = gpu.GetReadbackIds().size();
            {
                auto frame = Take(run.session->SubmitView(
                    {.view = first.view, .geometryWork = request, .workCapture = resource},
                    execution));
                recorder.ResolveUpgrade(frame, request);
                Require(recorder.Submitted(frame, *execution) && once.Bound(),
                        "Missing submitted Work");
                recorder.Skipped(frame.publication, rhi::AcquireStatus::NotReady);
                run.history.Track(frame, first.view, request);
                // Detailed reads diagnostics first, before validating any of the arrays.
                constexpr size_t kDiagnostics = 4;
                Require(gpu.GetReadbackIds().size() > before + kDiagnostics,
                        "Missing Detailed diagnostics readback");
                gpu.FailReadback(gpu.GetReadbackIds()[before + kDiagnostics],
                                 rhi::RhiErrorKind::DeviceLost);
                gpu.Complete(frame.publication.point);
            }
            const auto id = *once.Bound();
            const auto hold = recorder.Hold(id);
            const auto early = recorder.Freeze(hold.key);
            Require(hold && early && early->scene && early->scene->resource == Delivery::Pending,
                    "Missing pending companion");
            bool rejected = false;
            try
            {
                run.Poll();
            }
            catch (const std::runtime_error& error)
            {
                rejected = std::string_view(error.what()) == "Rejected first observation";
            }
            const auto closed = run.session->Close();
            const auto late = recorder.Freeze(hold.key);
            const auto* scene = recorder.History().Scene(id);
            Require(rejected && !run.history.PendingCount() && late && late->scene && scene &&
                        early->scene->resource == Delivery::Pending &&
                        scene->resource == Delivery::Failed &&
                        late->scene->resource == Delivery::Failed &&
                        late->row.submission.work == Delivery::Failed &&
                        once.State() == capture::BatchState::Isolated &&
                        !once.Retire({id.point}, false) && !recorder.LastResource() &&
                        !recorder.CanStartWork() && recorder.Release(hold.key),
                    "Terminal Work left pending evidence or recycled the companion");
            size_t drained = 0;
            recorder.Drain(
                [&](const auto& row)
                {
                    if (row.primary.id.point == first.receipt.point.GetValue())
                    {
                        Require(row.work == Delivery::Available &&
                                    row.counts == capture::WorkCounts{25, 0},
                                "Terminal settlement lost the delivered prefix");
                    }
                    else
                    {
                        Require(row == late->row.submission, "Wrong failed observation");
                    }
                    ++drained;
                });
            Require(drained == 2 && !recorder.Rejected() && closed.canDestroy &&
                        closed.status == render::SceneCloseStatus::Faulted &&
                        !gpu.HasBackendViolations(),
                    "Terminal batch failed to drain");
        }
#endif
    }

    void RecordCourtyard(const std::filesystem::path& directory, const SceneSelection& selection,
                         bool interactive = false)
    {
        constexpr rhi::MeshShaderLimits limits{
            {128, 128, 128}, 128, 256, 256, 32768, 16384, {65535, 65535, 65535}, 1u << 22};
        const bool mesh = selection.mesh.has_value();
        const auto shaders = SceneShaders::Load(directory, true, {}, mesh);
        rhi::test::TestDevice gpu(ViewerBindings(mesh), true, kViewerGeometryStorageBytes, limits);
        auto& device = gpu.GetDevice();
        auto chain = gpu.MakeSwapchain(kCourtyardShotExtent);
        constexpr auto shot = CourtyardShot::Overview;
        auto scene = interactive ? ViewerScene::CreateCourtyard()
                                 : ViewerScene::CreateCourtyardForShot(shot);
        auto session = Take(render::SceneSession::Create(
            device, scene.GetScene(), shaders.GetArtifacts(), kViewerGeometryStorageBytes));
        WindowOutput output(device, chain,
                            [](const auto& result) { ReportWindowOutput(result, true); });
        auto camera = OrbitCamera::ForCourtyardShot(shot);
        const auto draw = [&](bool skip = false, bool playing = false)
        {
            auto request = selection.MakeRequest(scene, camera, kCourtyardShotExtent);
            request.includeGraphDiagnostics = true;
            auto frame = Take(session->SubmitView(request));
            CheckSceneProducer(request, frame);
            ReportPublication(scene, frame, request.view,
                              interactive ? std::nullopt : std::optional{shot}, playing);
            const auto receipt = frame.publication;
            if (interactive)
            {
                // Interactive diagnostics omit snapshots. Keep this separate from the host record.
                const auto& graph = *std::get<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    receipt.graphDiagnostics);
                Emit({{"event", "recorded-scene"},
                      {"graph", DescribeGraph(graph.graph, graph.run)}});
            }
            const auto revision = frame.color.GetContentRevision();
            if (skip)
            {
                gpu.SkipNextAcquire(rhi::AcquireStatus::NotReady);
            }
            output.Render(*session, std::move(frame), true);
            if (skip)
            {
                core::Require(output.GetSceneSequenceWithoutOutput() == receipt.sequence,
                              "Missing skipped acquisition");
                Emit(DescribeSkippedOutput(receipt, revision, rhi::AcquireStatus::NotReady));
                gpu.Complete(receipt.point);
            }
            else
            {
                CheckOutput(output, receipt, revision);
                gpu.Complete(output.GetLastSubmission()->point);
            }
        };
        if (interactive)
        {
            const auto ring = scene.GetSelected().id;
            const auto instances = scene.GetInstances();
            const auto amber = std::ranges::find(instances, "amber-block", &SceneInstance::name);
            core::Require(amber != instances.end(), "Missing sculpture");
            const auto home = amber->GetTranslation();
            draw();
            camera.Orbit({24, 16});
            draw();
            camera.Reset();
            draw();
            core::Require(scene.Select(amber->id), "Select sculpture");
            draw();
            core::Require(!scene.SetSelectedTranslation({5, home.y, home.z}), "Move sculpture");
            draw(true);
            draw();
            core::Require(scene.Select(ring) && !scene.AdvanceAnimation(2), "Rotate sculpture");
            draw(false, true);
            core::Require(scene.Select(amber->id) && !scene.AdvanceAnimation(1), "Pause sculpture");
            draw();
            core::Require(!scene.SetSelectedTranslation(home), "Restore position");
            draw();
            core::Require(!scene.SetAnimationTime(0), "Restore phase");
            draw();
            draw();
        }
        else
        {
            draw();
            draw(true);
            draw();
        }
        core::Require(session->Close().canDestroy && !gpu.HasBackendViolations() &&
                          gpu.GetReadbackIds().empty(),
                      "Unobserved window failed to settle or read back work");
    }

    void CheckOverlaySettlement(const render::SceneShaderArtifacts& shaders,
                                const std::vector<std::byte>& imgui)
    {
        namespace rg = rendergraph;
        constexpr rhi::Extent2D kExtent{64, 64};
        rhi::test::TestDevice gpu(rhi::BindlessDesc{256, 8}, true, kViewerGeometryStorageBytes);
        auto& device = gpu.GetDevice();
        auto chain = gpu.MakeSwapchain(kExtent);
        app::ImGuiSession ui(device, imgui);
        ui.UploadFont();
        auto scene = ViewerScene::CreateRasterFixture();
        auto session = Take(render::SceneSession::Create(device, scene.GetScene(), shaders,
                                                         kViewerGeometryStorageBytes, {96, 2}));
        const render::SceneViewDesc view{.extent = kExtent};
        const auto draw = [&]
        {
            ui.BeginFrame(kExtent);
            ImGui::GetForegroundDrawList()->AddRectFilled({1, 1}, {20, 20}, IM_COL32_WHITE);
            ImGui::Render();
            return ImGui::GetDrawData();
        };
        // One page with just the graph begin and end markers.
        rg::GpuTimings pool(device, {1, 2, 2 * sizeof(uint64_t), 1});
        rg::TimingRequest timing{pool, rg::TimingMode::Graph};
        rg::ExecutionIds ids{1};
        rg::ExecutionObservation trace{ids, ids.Next()};
        size_t reports = 0;
        WindowOutput output(device, chain, [&](const auto&) { ++reports; });
        try
        {
            // Occupy the other color slot. Both producers complete before the rejection.
            const auto held = Take(session->SubmitView({.view = view}));
            auto frame = Take(session->SubmitView({.view = view}));
            const auto producer = frame.publication.point;
            gpu.Complete(producer);
            Require(Take(device.GetGraphicsQueue().Query(producer)) ==
                        rhi::CompletionStatus::Completed,
                    "Producer still pending");
            const auto buffers = gpu.GetObservationCounts().liveBuffers;
            const auto writes = gpu.GetWriteAttempts();
            const auto draws = gpu.GetRecordedDraws().size();
            const auto submits = gpu.GetSubmitAttempts();
            gpu.RejectNextSubmit();
            try
            {
                output.Render(*session, std::move(frame), false, &ui.GetRenderer(), draw(), nullptr,
                              &trace, &timing);
            }
            catch (const std::runtime_error& e)
            {
                Require(std::string_view(e.what()).starts_with("submit output submission"),
                        "Expected a rejected output");
            }
            Require(trace.result.status == rg::ExecutionStatus::NotEnqueued &&
                        !trace.result.point && pool.Pending() == 1 && output.IsPending() &&
                        gpu.GetObservationCounts().liveBuffers == buffers + 1,
                    "Rejected output lost the UI lease or timing page");
            gpu.RejectNextSubmit();
            output.Settle();
            Require(gpu.GetWriteAttempts() == writes + 1 &&
                        gpu.GetRecordedDraws().size() == draws + 2 &&
                        gpu.GetSubmitAttempts() == submits + 2 && !gpu.GetPresentAttempts(),
                    "Unconfirmed return retried a draw or presented an image");
            // The scene can write its own buffers before discovering the occupied color slots.
            const auto blocked = session->SubmitView({.view = view});
            const auto resumeWrites = gpu.GetWriteAttempts();
            const auto* retry = std::get_if<render::SceneSessionError>(&blocked);
            Require(retry && retry->kind == render::SceneSessionErrorKind::Retry &&
                        std::get<render::SceneError>(retry->cause).field == "colorSlots" &&
                        output.IsPending() && pool.Pending() == 1 &&
                        gpu.GetObservationCounts().liveBuffers == buffers + 1 &&
                        gpu.GetLastSubmittedValue() == producer.GetValue(),
                    "Unconfirmed return released a recording input");
            gpu.RejectNextPresent();
            output.Settle();
            Require(output.IsPending() && !pool.Pending() && !pool.Poll() &&
                        gpu.GetObservationCounts().liveBuffers == buffers &&
                        gpu.GetLastSubmittedValue() == producer.GetValue() + 1,
                    "Confirmed cancellation did not release the batch");
            output.Settle();
            Require(!output.IsPending() && !output.GetLastSubmission() && !reports &&
                        gpu.GetSubmitAttempts() == submits + 3 && gpu.GetPresentAttempts() == 2 &&
                        gpu.GetWriteAttempts() == resumeWrites &&
                        gpu.GetRecordedDraws().size() == draws + 2,
                    "Return retried a draw or published an output");

            auto next = Take(session->SubmitView({.view = view}));
            const auto scenePoint = next.publication.point;
            gpu.Complete(scenePoint);
            Require(Take(device.GetGraphicsQueue().Query(scenePoint)) ==
                        rhi::CompletionStatus::Completed,
                    "Next producer still pending");
            const auto beforeBuffers = gpu.GetObservationCounts().liveBuffers;
            const auto before = gpu.GetWriteAttempts();
            const auto beforeDraws = gpu.GetRecordedDraws().size();
            gpu.RejectNextPresent();
            output.Render(*session, std::move(next), false, &ui.GetRenderer(), draw());
            const auto* last = output.GetLastSubmission();
            Require(last && last->point.GetValue() == scenePoint.GetValue() + 1 &&
                        output.IsPending() && !last->presentation && !reports &&
                        last->drawCount == 1,
                    "Present retry lost the submitted overlay");
            const auto pending = gpu.GetObservationCounts().liveBuffers;
            Require(pending == beforeBuffers + 1,
                    "Submitted output lost its in-flight vertex buffer");
            output.Settle();
            Require(!output.IsPending() && last == output.GetLastSubmission() &&
                        last->presentation == rhi::PresentStatus::Presented && reports == 1 &&
                        gpu.GetWriteAttempts() == before + 1 &&
                        gpu.GetRecordedDraws().size() == beforeDraws + 2 &&
                        gpu.GetLastSubmittedValue() == last->point.GetValue() &&
                        gpu.GetObservationCounts().liveBuffers == pending,
                    "Present retried the output or freed in-flight vertices");
            gpu.Complete(last->point);
            Require(Take(device.GetGraphicsQueue().Query(last->point)) ==
                            rhi::CompletionStatus::Completed &&
                        gpu.GetObservationCounts().liveBuffers + 1 == pending,
                    "Completed output retained its vertex buffer");
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << std::endl;
            std::_Exit(EXIT_FAILURE);
        }
        Require(session->Close().canDestroy && !gpu.HasBackendViolations(),
                "Overlay output did not retire safely");
    }

    void CheckResolutionChanges(const render::SceneShaderArtifacts& shaders)
    {
        namespace rg = rendergraph;
        constexpr rhi::Extent2D target{1280, 720};
        constexpr rhi::Extent2D small{960, 540};
        rhi::test::TestDevice fixture(rhi::BindlessDesc{256, 8}, true, kViewerGeometryStorageBytes);
        auto& device = fixture.GetDevice();
        auto swapchain = fixture.MakeSwapchain(target);
        const auto info = swapchain.GetInfo();
        WindowCameraInput input;
        WindowOutput output(device, swapchain,
                            [&](const auto& current) { input.OnOutputSettled(current); });
        auto scene = ViewerScene::CreateRasterFixture();
        auto session = Take(render::SceneSession::Create(device, scene.GetScene(), shaders,
                                                         kViewerGeometryStorageBytes));
        try
        {
            // An acquired image can disagree with an otherwise valid compiled graph.
            {
                auto frame = Take(session->SubmitView({.view = {.extent = small}}));
                rg::Graph graph;
                std::vector<rg::ImportBinding> imports;
                std::vector<rg::PassCallback> callbacks;
                constexpr rhi::Extent2D wrong{1281, 720};
                const auto version = graph.ImportAcquiredTexture(
                    "Window",
                    {wrong.width, wrong.height, info.format, rhi::TextureUsage::ColorAttachment},
                    {});
                const auto composite = Take(session->AddCompositePass(
                    graph, imports, callbacks, frame.color,
                    {version, wrong, info.format, render::SceneOutputEncoding::Srgb, small}));
                graph.Export(composite.output.version, {rg::Usage::Present}, rg::TextureRange{});
                const auto plan = Take(graph.Compile({.attachmentLoadStore = true}));
                app::WindowSubmission submission(device, swapchain, "Viewer");
                core::Require(!submission.Acquire(), "Missing image");
                const auto attempts = fixture.GetSubmitAttempts();
                bool rejected = false;
                try
                {
                    static_cast<void>(submission.Submit(plan, imports, callbacks));
                }
                catch (const std::runtime_error& error)
                {
                    rejected = std::string_view(error.what()).find("compiled window target") !=
                               std::string_view::npos;
                }
                core::Require(rejected && submission.IsPending() &&
                                  fixture.GetSubmitAttempts() == attempts && !submission.Settle() &&
                                  !submission.IsPending() &&
                                  fixture.GetSubmitAttempts() == attempts + 1,
                              "A mismatched image must only enqueue a return");
                fixture.Complete(frame.publication.point);
            }

            // Equal-sized views of an unchanged scene are still different submissions.
            {
                auto old = Take(session->SubmitView({.view = {.extent = target}}));
                fixture.Complete(old.publication.point);
                auto current = Take(session->SubmitView({.view = {.extent = target}}));
                const auto point = current.publication.point;
                const auto attempts = fixture.GetSubmitAttempts();
                current.color = std::move(old.color);
                bool rejected = false;
                try
                {
                    output.Render(*session, std::move(current), true);
                }
                catch (const std::runtime_error& error)
                {
                    rejected = std::string_view(error.what()).starts_with("Output source point");
                }
                core::Require(rejected && !output.IsPending() && !output.GetLastSubmission() &&
                                  attempts == fixture.GetSubmitAttempts(),
                              "A previous color impersonated the current publication");
                fixture.Complete(point);
            }

            uint64_t last = 0;
            for (auto size : {target, small, target})
            {
                auto frame = Take(session->SubmitView({.view = {.extent = size}}));
                const auto publication = frame.publication;
                const auto color = frame.color.GetContentRevision();
                if (size == small)
                {
                    fixture.RejectNextPresent();
                }
                output.Render(*session, std::move(frame), true, nullptr, nullptr, nullptr, nullptr,
                              nullptr, size);
                const auto attempts = fixture.GetSubmitAttempts();
                if (size == small)
                {
                    core::Require(output.IsPending(), "Missing present retry");
                    output.Settle();
                }
                CheckOutput(output, publication, color);
                const auto& current = *output.GetLastSubmission();
                core::Require(!output.IsPending() && !output.NeedsRebuild() &&
                                  current.presentation == rhi::PresentStatus::Presented &&
                                  current.target.generation == info.generation &&
                                  current.target.extent == target && current.sceneExtent == size &&
                                  current.scenePoint.GetValue() > last &&
                                  current.run.commands.size() == 1 &&
                                  current.run.commands[0].accesses.size() == 2 &&
                                  fixture.GetSubmitAttempts() == attempts,
                              "A size change lost the source or replayed the submission");
                last = current.point.GetValue();
                fixture.Complete(current.point);
            }
            // Keep the client size unchanged. Events can arrive before the scheduled rebuild.
            constexpr rhi::Extent2D boxed{800, 600};
            constexpr glm::vec2 center{640, 360};
            OrbitCamera camera;
            const auto view = [&] { return camera.GetView(boxed); };
            const auto renderFrame = [&]
            {
                auto frame = Take(session->SubmitView({.view = view()}));
                const auto scenePoint = frame.publication.point;
                output.Render(*session, std::move(frame), false, nullptr, nullptr, nullptr, nullptr,
                              nullptr, boxed);
                if (const auto skipped = output.GetAcquireStatus())
                {
                    input.OnAcquireSkipped(*skipped);
                    fixture.Complete(scenePoint);
                }
                else
                {
                    fixture.Complete(output.GetLastSubmission()->point);
                }
            };
            const auto startDrag = [&]
            {
                core::Require(!input.BeginDrag(platform::PointerButton::Left, {159, 360}) &&
                                  input.BeginDrag(platform::PointerButton::Left, center),
                              "Restored input did not match the displayed content");
            };
            const auto checkInput = [&](bool usable)
            {
                auto expected = camera;
                constexpr glm::vec2 delta{20, 10};
                const auto before = view().worldToView;
                core::Require(input.Move(camera, center + delta) == usable &&
                                  (view().worldToView != before) == usable,
                              "A skipped output left the wrong camera drag state");
                input.EndDrag();
                const auto moved = view().worldToView;
                core::Require(input.Zoom(camera, center, 1) == usable &&
                                  (view().worldToView != moved) == usable,
                              "A skipped output left the wrong wheel mapping");
                if (usable)
                {
                    expected.Orbit(delta);
                    expected.Zoom(1);
                    // Pan against the displayed box, not the smaller scene texture.
                    core::Require(input.BeginDrag(platform::PointerButton::Middle, center) &&
                                      input.Move(camera, center + delta) &&
                                      input.Move(camera, center + delta),
                                  "Cannot pan the displayed scene");
                    input.EndDrag();
                    expected.Pan(delta, target.height);
                }
                core::Require(
                    view().worldToView == expected.GetView(boxed).worldToView,
                    "Window input changed axes, used the wrong height or replayed a delta");
            };
            renderFrame();
            for (const auto status : {rhi::AcquireStatus::Timeout, rhi::AcquireStatus::NotReady})
            {
                startDrag();
                fixture.SkipNextAcquire(status);
                renderFrame();
                core::Require(output.GetAcquireStatus() == status && !output.NeedsRebuild() &&
                                  swapchain.GetInfo().generation == info.generation,
                              "A transient skip requested a rebuild");
                checkInput(true);
            }
            auto generation = info.generation;
            for (const bool acquire : {true, false})
            {
                startDrag();
                if (acquire)
                {
                    fixture.SkipNextAcquire(rhi::AcquireStatus::OutOfDate);
                }
                else
                {
                    fixture.InvalidateNextPresent();
                }
                renderFrame();
                core::Require(output.NeedsRebuild() && !output.IsPending() &&
                                  (acquire
                                       ? output.GetAcquireStatus() == rhi::AcquireStatus::OutOfDate
                                       : output.GetLastSubmission()->presentation ==
                                             rhi::PresentStatus::OutOfDate),
                              "Outdated image did not request a rebuild");
                checkInput(false);
                core::Require(Take(swapchain.Rebuild({})) == rhi::RebuildStatus::Deferred &&
                                  swapchain.GetInfo().generation == generation,
                              "A deferred rebuild replaced the image");
                checkInput(false);
                core::Require(Take(swapchain.Rebuild(target)) == rhi::RebuildStatus::Rebuilt,
                              "Failed to rebuild an outdated surface");
                output.OnRebuilt();
                ++generation;
                checkInput(false);
                renderFrame();
                core::Require(
                    !output.NeedsRebuild() && swapchain.GetInfo().generation == generation &&
                        output.GetLastSubmission()->presentation == rhi::PresentStatus::Presented,
                    "Input recovery did not settle in one generation");
                startDrag();
                checkInput(true);
            }
            core::Require(session->Close().canDestroy && !fixture.HasBackendViolations(),
                          "Scaled outputs did not settle");
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << std::endl;
            std::_Exit(EXIT_FAILURE);
        }
    }

    void CheckWindowSettlement(const render::SceneShaderArtifacts& shaders)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{256, 8}, true, kViewerGeometryStorageBytes);
        auto& device = fixture.GetDevice();
        auto swapchain = fixture.MakeSwapchain({32, 16});
        WindowOutput output(device, swapchain);
        auto scene = ViewerScene::CreateRasterFixture();
        auto session = Take(render::SceneSession::Create(device, scene.GetScene(), shaders,
                                                         kViewerGeometryStorageBytes, {96, 2}));
        try
        {
            const auto probes = scene.GetProbeRequests();
            render::SceneViewDesc view{.extent = {32, 16}};
            const auto script = [&](const render::ScenePublishReceipt& receipt)
            {
                const auto ids = fixture.GetReadbackIds().last(3);
                fixture.SetReadbackBytes(ids[0], core::Bytes(std::array{2u, 2u, 4u, 0u}));
                fixture.SetReadbackBytes(ids[1], core::Bytes(std::array{4u, 0u, 4u, 1u}));
                fixture.SetReadbackBytes(
                    ids[2],
                    core::Bytes(std::array{0u, 0u, static_cast<uint32_t>(receipt.sequence), 0u}));
            };
            const render::GeometryWorkRequest work{.capacity = 0};
#if ORIGO_VIEWER_PROFILING
            ViewerProfile profile(device, scene.GetScene(), "all");
            auto& history = profile.Records();
            devtools::ProfileInspection inspection(history, {5, 8 * 1024 * 1024});
#endif
            const auto start = [&]() -> render::SceneExecution*
            {
#if ORIGO_VIEWER_PROFILING
                profile.Begin();
                return profile.Scene();
#else
                return nullptr;
#endif
            };
            const auto show = [&](render::SceneViewReceipt& frame)
            {
#if ORIGO_VIEWER_PROFILING
                profile.Submitted(frame, view, work);
                const auto publication = frame.publication;
                output.Render(*session, std::move(frame), true, nullptr, nullptr, nullptr,
                              profile.Output(), profile.Timing());
                const auto* last = output.GetLastSubmission();
                if (!output.GetAcquireStatus())
                {
                    profile.Imported(last->scenePoint, last->colorRevision);
                }
                else
                {
                    profile.Skipped(*output.GetAcquireStatus());
                }
                const auto status = output.GetAcquireStatus() ? profiling::Presentation::NoOutput
                                    : last->presentation
                                        ? ViewerProfile::Describe(*last->presentation)
                                        : profiling::Presentation::Pending;
                const auto handle = profile.Finish(status);
                output.PublishGraphs(inspection, handle, publication, device.GetGraphicsQueue());
#else
                output.Render(*session, std::move(frame), true);
#endif
            };
            auto frameA = Take(session->SubmitView({.view = view,
                                                    .probes = std::span(probes).first(1),
                                                    .includeGraphDiagnostics = true,
                                                    .geometryWork = work},
                                                   start()));
            const auto a = frameA.publication;
            const auto viewA = view;
            script(a);
            const auto aColor = frameA.color.GetContentRevision();
            show(frameA);
            CheckOutput(output, a, aColor);
            const auto aOutputPoint = output.GetLastSubmission()->point;
            core::Require(output.GetLastSubmission()->presentation == rhi::PresentStatus::Presented,
                          "A did not present");

            view.worldToView[3].x = 1;
            auto frameB = Take(session->SubmitView(
                {.view = view, .includeGraphDiagnostics = true, .geometryWork = work}, start()));
            const auto b = frameB.publication;
            const auto bColor = frameB.color.GetContentRevision();
            script(b);
            fixture.SkipNextAcquire(rhi::AcquireStatus::NotReady);
            show(frameB);
            CheckOutput(output, a, aColor);
            const auto* bGraph = std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                &b.graphDiagnostics);
            core::Require(
                a.revision == b.revision && a.sequence < b.sequence && bGraph && *bGraph &&
                    (*bGraph)->run.point &&
                    (*bGraph)->run.point->GetValue() == b.point.GetValue() &&
                    output.GetSceneSequenceWithoutOutput() == b.sequence &&
                    output.GetAcquireStatus() == rhi::AcquireStatus::NotReady,
                "B must retain its own scene submission while the last output submission still "
                "names A");
            const auto skipped = DescribeSkippedOutput(b, bColor, *output.GetAcquireStatus());
            core::Require(skipped["acquireSkip"] == "not-ready" &&
                              skipped["sceneSubmissionSequence"] == b.sequence &&
                              skipped["sceneSubmissionPoint"] == b.point.GetValue() &&
                              skipped["colorRevision"] == bColor &&
                              !skipped.contains("outputSubmissionPoint"),
                          "Skipped output diagnostics lost the scene identity or acquire reason");
            core::Require(session->Poll().probes.empty() && fixture.GetMapAttempts() == 0,
                          "A's readback mapped before its completion point");

            // Completing the producer alone must not release the color still read by A's output.
            fixture.Complete(a.point);
            const auto blocked = session->SubmitView({.view = view});
            const auto* retry = std::get_if<render::SceneSessionError>(&blocked);
            core::Require(retry && retry->kind == render::SceneSessionErrorKind::Retry,
                          "A's color was not protected by the in-flight output point");
            fixture.Complete(aOutputPoint);
#if ORIGO_VIEWER_PROFILING
            profile.CollectGpu();
#endif
            auto frameC = Take(session->SubmitView(
                {.view = view, .includeGraphDiagnostics = true, .geometryWork = work}, start()));
            core::Require(frameC.geometryWorkStatus ==
                              render::GeometryWorkObservationStatus::BudgetFull,
                          "Uncollected A and B must retain both statistics groups");
            const auto c = frameC.publication;
            const auto cColor = frameC.color.GetContentRevision();
            core::Require(c.revision == b.revision && cColor != aColor,
                          "C must write a new color while keeping the scene revision");
            fixture.RejectNextPresent();
            rhi::test::AllocationCounts counts;
            {
                rhi::test::AllocationCounter counter(fixture, c.point.GetValue() + 1, counts);
                show(frameC);
            }
            std::cout << "Viewer Output Submission allocations before enqueue: "
                      << counts.beforeEnqueue
                      << ", after enqueue before Present: " << counts.afterEnqueue
                      << ", from Present entry: " << counts.afterPresentEntry << '\n';
            CheckOutput(output, c, cColor);
            core::Require(counts.beforeEnqueue > 0 && counts.afterEnqueue == 0 &&
                              output.GetLastSubmission()->graph &&
                              !output.GetLastSubmission()->graph->synchronization.barriers.empty(),
                          "Viewer must hand off the image and recorded graph without allocating");
            core::Require(output.IsPending() && !output.GetLastSubmission()->presentation,
                          "Rejected present did not retain C's submitted output submission");
            const auto cPoint = output.GetLastSubmission()->point;
            const auto cSubmits = fixture.GetSubmitAttempts();
            const auto cPresents = fixture.GetPresentAttempts();
            fixture.RejectNextPresent();
            output.Settle();
            core::Require(output.IsPending() && !output.GetLastSubmission()->presentation &&
                              fixture.GetPresentAttempts() == cPresents + 1 &&
                              fixture.GetSubmitAttempts() == cSubmits,
                          "a second rejection must retain C without submitting again");
            fixture.InvalidateNextPresent();
            output.Settle();
            CheckOutput(output, c, cColor);
            core::Require(!output.IsPending() && output.NeedsRebuild() &&
                              fixture.GetPresentAttempts() == cPresents + 2 &&
                              fixture.GetSubmitAttempts() == cSubmits &&
                              output.GetLastSubmission()->point.GetValue() == cPoint.GetValue() &&
                              output.GetLastSubmission()->presentation ==
                                  rhi::PresentStatus::OutOfDate,
                          "Out-of-date present erased C or failed to request a rebuild");

            fixture.Complete(b.point);
            const auto delivered = session->Poll();
#if ORIGO_VIEWER_PROFILING
            const auto& submitted = *output.GetLastSubmission();
            profile.SettlePresentation(c.sceneId, c.sequence, submitted.point,
                                       submitted.presentation);
            profile.Select("off");
            profile.Receive(delivered);
#endif
            core::Require(delivered.geometryWork.size() == 2 && fixture.GetMapAttempts() == 7,
                          "Missing statistics from skipped acquisition");
            for (const auto& result : delivered.geometryWork)
            {
                const bool first = result.publication.sequence == a.sequence;
                const auto& original = first ? a : b;
                auto& queue = device.GetGraphicsQueue();
                core::Require(
                    MatchesWork(result, original, first ? viewA : view, work, queue) &&
                        !MatchesWork(result, original, first ? view : viewA, work, queue) &&
                        !MatchesWork(result, c, view, work, queue) &&
                        std::get<render::GeometryWorkStatistics>(result.value).observedSequence ==
                            original.sequence &&
                        output.GetLastSubmission()->sceneSequence == c.sequence,
                    "Late statistics matched the wrong camera or output");
            }
            core::Require(
                delivered.geometryWork[0].publication.sequence !=
                        delivered.geometryWork[1].publication.sequence &&
                    session->Poll().geometryWork.empty() && delivered.probes.size() == 1 &&
                    delivered.probes.front().publication.sequence == a.sequence &&
                    delivered.probes.front().publication.revision == a.revision &&
                    delivered.probes.front().publication.point.GetValue() == a.point.GetValue() &&
                    delivered.probes.front().request.instance == probes.front().instance,
                "A's delayed readback lost its original identity after B and C");

            fixture.Complete(output.GetLastSubmission()->point);
#if ORIGO_VIEWER_PROFILING
            profile.CollectGpu();
            using State = profiling::Availability;
            const auto& first = *history.Find(history.At(0));
            const auto& second = *history.Find(history.At(1));
            const auto& third = *history.Find(history.At(2));
            const auto retainedA = inspection.Preview(history.At(0));
            const auto retainedB = inspection.Preview(history.At(1));
            const auto retainedC = inspection.Selected();
            core::Require(
                retainedA.output.recorded && retainedB.scene.recorded &&
                    retainedC.output.recorded && retainedA.scene.baseBarriers &&
                    retainedA.output.baseBarriers && first.sceneGraph.barriers &&
                    first.outputGraph.barriers &&
                    first.sceneGraph.barriers->base == retainedA.scene.baseBarriers->size() &&
                    first.sceneGraph.barriers->resolved ==
                        retainedA.scene.plan->synchronization.barriers.size() &&
                    first.sceneGraph.barriers->recorded ==
                        retainedA.scene.recorded->barriers.size() +
                            retainedA.scene.recorded->captures.size() &&
                    first.outputGraph.barriers->base == retainedA.output.baseBarriers->size() &&
                    retainedA.output.recorded->point->GetValue() == aOutputPoint.GetValue() &&
                    retainedB.scene.recorded->point->GetValue() == b.point.GetValue() &&
                    retainedB.output.state == devtools::GraphRetention::NoSubmission &&
                    retainedC.output.recorded->point->GetValue() == submitted.point.GetValue() &&
                    retainedC.sample->presentation == profiling::Presentation::OutOfDate,
                "Same-revision graph lookup confused a camera or presentation retry");
            core::Require(
                !history.Pending() && history.Size() == 3 && !history.Rejected() &&
                    first.sceneGraph.state == State::Available &&
                    first.outputGraph.state == State::Available &&
                    first.presentation == profiling::Presentation::Presented &&
                    first.producerPoint == a.point.GetValue() && first.color == aColor &&
                    second.sceneGraph.id.point == b.point.GetValue() &&
                    second.sceneGraph.state == State::Available &&
                    second.presentation == profiling::Presentation::NoOutput &&
                    second.acquireSkip == profiling::AcquireSkip::NotReady &&
                    second.worldToView != first.worldToView && !second.producerPoint &&
                    !second.outputGraph.id.graph && first.work.state == State::Available &&
                    second.work.state == State::Available && second.work.collected > second.step &&
                    third.work.state == State::BudgetFull &&
                    third.outputGraph.id.point == submitted.point.GetValue() &&
                    third.producerPoint == c.point.GetValue() && third.producerColor == cColor &&
                    third.color == cColor && third.sceneGraph.state == State::Available &&
                    third.outputGraph.state == State::Available &&
                    third.presentation == profiling::Presentation::OutOfDate &&
                    third.sceneGraph.id.submission != third.outputGraph.id.submission,
                "Delayed deliveries or presentation retries changed submission identity");
#endif
            core::Require(Take(swapchain.Rebuild({48, 20})) == rhi::RebuildStatus::Rebuilt,
                          "Could not rebuild after out-of-date present");
            output.OnRebuilt();
            view.extent = {48, 20};
            rendergraph::ExecutionObservation* execution = nullptr;
            rendergraph::TimingRequest* timing = nullptr;
#if ORIGO_VIEWER_PROFILING
            profile.Select("all");
            core::Require(inspection.Hold(history.At(0)).Accepted(), "Original graph selection");
            for (const auto role : {devtools::GraphRole::Scene, devtools::GraphRole::Output})
            {
                inspection.RequestGraph(role);
                core::Require(!BeginProfileGraph(inspection, false) &&
                                  inspection.Request().stage ==
                                      devtools::GraphRequest::Stage::Cancelled &&
                                  !BeginProfileGraph(inspection, true) &&
                                  inspection.Selected().handle == history.At(0),
                              "Measurement admitted or deferred a queued graph request");
            }
            inspection.RequestGraph(devtools::GraphRole::Output);
            core::Require(BeginProfileGraph(inspection, true) == devtools::GraphRole::Output,
                          "Output request changed graph role");
#endif
            auto d =
                Take(session->SubmitView({.view = view, .includeGraphDiagnostics = true}, start()));
#if ORIGO_VIEWER_PROFILING
            profile.Submitted(d, view, {});
            execution = profile.Output();
            timing = profile.Timing();
#endif
            fixture.RejectNextSubmit();
            CheckRejectedOutput(output, *session, std::move(d), "submit output submission",
                                execution, timing);
#if ORIGO_VIEWER_PROFILING
            const auto rejected = profile.Finish(profiling::Presentation::Failed);
            inspection.FinishGraph(rejected);
            core::Require(
                inspection.Selected().handle == history.At(0) &&
                    inspection.Request().result == devtools::GraphRetention::NoSubmission &&
                    inspection.Request().key.origin == rejected.key && !inspection.BeginGraph(),
                "Output cancellation lost the original selection or retried the request");
#endif
            const auto submits = fixture.GetSubmitAttempts();
            const auto presents = fixture.GetPresentAttempts();
            const auto beforeReturn = fixture.GetLastSubmittedValue();
            fixture.RejectNextSubmit();
            output.Settle();
            core::Require(output.IsPending() && fixture.GetPresentAttempts() == presents &&
                              fixture.GetSubmitAttempts() == submits + 1 &&
                              fixture.GetLastSubmittedValue() == beforeReturn,
                          "A rejected cancellation lost the original batch");
            fixture.RejectNextPresent();
            output.Settle();
            core::Require(output.IsPending() && fixture.GetSubmitAttempts() == submits + 2 &&
                              fixture.GetLastSubmittedValue() == beforeReturn + 1 &&
                              fixture.GetPresentAttempts() == presents + 1,
                          "A rejected return presentation lost the cleanup point");
            CheckOutput(output, c, cColor);
            output.Settle();
            core::Require(!output.IsPending() && fixture.GetSubmitAttempts() == submits + 2 &&
                              fixture.GetPresentAttempts() == presents + 2 &&
                              output.GetLastSubmission()->point.GetValue() == cPoint.GetValue(),
                          "Retry resubmitted the return or replaced C's output");
            CheckOutput(output, c, cColor);
            auto e = Take(session->SubmitView({.view = view, .includeGraphDiagnostics = true}));
            const auto ePoint = e.publication.point;
            fixture.FailNextBegin();
            CheckRejectedOutput(output, *session, std::move(e), "record output submission");
            output.Settle();
            core::Require(!output.IsPending(),
                          "A preflight failure did not return the raw acquisition");
            CheckOutput(output, c, cColor);
            fixture.Complete(ePoint);
#if ORIGO_VIEWER_PROFILING
            profile.CollectGpu();
            const auto& cancelled = *history.Find(rejected);
            core::Require(cancelled.sceneGraph.state == State::Available &&
                              cancelled.outputGraph.attempt == profiling::Attempt::Rejected &&
                              cancelled.outputGraph.state == State::Rejected &&
                              !cancelled.outputGraph.id.point && !cancelled.outputGraph.count &&
                              cancelled.presentation == profiling::Presentation::NoOutput &&
                              !cancelled.Eligible() && !history.Pending(),
                          "Returning a cancelled image invented an output measurement");
#endif
            auto frameF =
                Take(session->SubmitView({.view = view, .includeGraphDiagnostics = true}));
            const auto f = frameF.publication;
            const auto fColor = frameF.color.GetContentRevision();
            output.Render(*session, std::move(frameF), true);
            CheckOutput(output, f, fColor);
            core::Require(output.GetLastSubmission()->target.extent.width == 48 &&
                              output.GetLastSubmission()->target.extent.height == 20,
                          "The next Output submission did not use the rebuilt extent");
            fixture.Complete(output.GetLastSubmission()->point);
            core::Require(session->Close().canDestroy && !fixture.HasBackendViolations(),
                          "Fake backend observed unsettled work");
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << std::endl;
            // A failed assertion may leave the scripted GPU or image settlement held.
            std::_Exit(EXIT_FAILURE);
        }
    }
}

int main(int argc, char** argv)
try
{
#ifdef ORIGO_TEST_SNAPSHOT_IO
    if (argc == 4 && std::string_view(argv[2]) == "--snapshots")
    {
        const auto fixtures = origo::viewer::SceneShaders::Load(
            argv[1], true, origo::render::GeometryWorkInspection::Detailed);
        origo::viewer::CheckSnapshots(fixtures.GetArtifacts(), argv[3]);
        return 0;
    }
#endif
    if (argc == 3 && std::string_view(argv[1]) == "--record-dynamics")
    {
        using namespace origo;
        viewer::RecordCourtyard(argv[2], {false, {}}, true);
        viewer::RecordCourtyard(argv[2], {false, render::SceneMeshRequest{}}, true);
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--record-courtyard")
    {
        using namespace origo;
        viewer::RecordCourtyard(argv[2], {});
        viewer::RecordCourtyard(argv[2], {false, render::SceneMeshRequest{}});
        viewer::RecordCourtyard(argv[2], {false, render::SceneMeshRequest{true, 0}});
        return 0;
    }
    origo::core::Require(argc == 2, "expected the scene shader directory");
    if (std::string_view(argv[1]) == "--graph-commands")
    {
        origo::viewer::tests::CheckGraphCommands();
        return 0;
    }
    if (std::string_view(argv[1]) == "--instance-identity")
    {
        origo::viewer::tests::ViewerSceneTestAccess::CheckIdentityAfterReorder();
        return 0;
    }
    if (std::string_view(argv[1]) == "--courtyard-assembly")
    {
        origo::viewer::CheckCourtyardAssembly();
        return 0;
    }
    if (std::string_view(argv[1]) == "--courtyard-animation")
    {
        origo::viewer::CheckCourtyardAnimation();
        return 0;
    }
    const auto shaders = origo::viewer::SceneShaders::Load(
        argv[1], true, origo::render::GeometryWorkInspection::Detailed);
    origo::viewer::CheckSceneMapping();
    origo::viewer::CheckWindowConditions();
    origo::viewer::CheckWindowSchedule();
    origo::viewer::CheckResolutionChanges(shaders.GetArtifacts());
    origo::viewer::CheckWindowSettlement(shaders.GetArtifacts());
    origo::viewer::CheckOverlaySettlement(
        shaders.GetArtifacts(),
        origo::app::ReadImGuiShader(
            std::filesystem::path(argv[1]).parent_path() / "DevtoolsOverlay/ImGui.orsc", "Viewer"));
    origo::viewer::CheckDeferredObservations(shaders.GetArtifacts());
#if ORIGO_VIEWER_CAPTURE
    origo::viewer::CheckWorkCaptureCancellation(shaders.GetArtifacts());
    origo::viewer::CheckCommandSelection(shaders.GetArtifacts());
    using origo::viewer::SharedFault;
    for (auto fault : {SharedFault::None, SharedFault::TimingRead, SharedFault::UnknownSubmission})
    {
        origo::viewer::CheckSharedObservation(shaders.GetArtifacts(), fault);
    }
    origo::viewer::CheckOneShot(shaders.GetArtifacts());
    origo::viewer::CheckSubmissionEvidence(shaders.GetArtifacts());
    origo::viewer::CheckSnapshots(shaders.GetArtifacts(), nullptr);
#endif
#if ORIGO_VIEWER_PROFILING
    origo::viewer::CheckMeasurementProbe(shaders.GetArtifacts());
    origo::viewer::CheckProfileSwitches(shaders.GetArtifacts());
    origo::viewer::CheckObservationPolicy(shaders.GetArtifacts());
    origo::viewer::CheckFailedPresentRetry(shaders.GetArtifacts(), false);
    origo::viewer::CheckFailedPresentRetry(shaders.GetArtifacts(), true);
    origo::viewer::CheckProfileBudgets();
    origo::viewer::CheckMeasurementReaders();
    origo::viewer::CheckHostTiming(shaders.GetArtifacts());
    origo::viewer::CheckReaderIsolation(shaders.GetArtifacts());
    origo::viewer::CheckTimingDelivery(shaders.GetArtifacts());
    origo::viewer::CheckSlotTimingReuse(shaders.GetArtifacts());
    origo::viewer::CheckIndependentBudgets(shaders.GetArtifacts());
#endif
    origo::viewer::CheckPresentOnClose(shaders.GetArtifacts());
    using origo::viewer::Delivery;
    origo::viewer::CheckFollowedItem();
    origo::viewer::CheckForeignDelivery(shaders.GetArtifacts());
    for (auto fault : {Delivery::Valid, Delivery::Orphan, Delivery::WrongCamera, Delivery::Rejected,
                       Delivery::ObserverRejected, Delivery::ProbeRejected})
    {
        for (bool closing : {false, true})
        {
            origo::viewer::CheckIndependentDelivery(shaders.GetArtifacts(), fault, closing);
        }
    }
    origo::viewer::CheckTerminalObservation(shaders.GetArtifacts());
#if ORIGO_VIEWER_CAPTURE
    origo::viewer::CheckTerminalWorkBatch(shaders.GetArtifacts());
#endif
    std::cout << "Viewer scene and output submissions settled independently\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
