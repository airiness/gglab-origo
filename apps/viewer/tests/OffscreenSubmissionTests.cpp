#include "../OffscreenCheck.h"
#include "../OffscreenReceipts.h"
#include "../OffscreenSubmission.h"
#include <origo/viewer/OrbitCamera.h>
#include "../SceneShaders.h"
#include "../ViewerAdapters.h"
#include "../ViewerError.h"
#include <origo/viewer/ViewerScene.h>

#include <origo/core/Require.h>
#include <origo/render/test/SceneCancellation.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/rhi/test/TestDevice.h>

#include <nlohmann/json.hpp>

namespace
{
    using namespace origo;
    using core::Require;
    using rhi::tests::Take;
    namespace rg = rendergraph;

    // The current offscreen queue can always discard immediately. Defer only that operation;
    // keep a real graph, native reservation, external import and transient lease throughout.
    struct DeferredOutput
    {
        rg::ExecutionBatch& batch;
        rg::ImportedResource& color;
        rg::TransientPool& pool;
        rhi::test::TestDevice& device;
        bool timeout;
        size_t attempts = 0;

        ~DeferredOutput()
        {
            if (timeout)
            {
                std::cerr << "unwound pending output" << std::endl;
            }
        }

        const auto& GetRecordingError() const { return batch.GetRecordingError(); }
        bool HasPendingList() const { return batch.HasPendingList(); }
        auto Submit(std::vector<rg::RecordedReadback>& reads,
                    std::vector<rg::CaptureReadback>& captures,
                    rg::ExecutionObservation* observation)
        {
            return batch.Submit(reads, captures, observation);
        }

        std::optional<rhi::RhiError> Cancel()
        {
            Require(batch.HasPendingList() && !batch.GetRunRecord().point && !color.GetLastUse() &&
                        !color.GetSnapshot().stateRevision && device.GetSubmitAttempts() == 1 &&
                        !device.GetLastSubmittedValue() &&
                        device.GetObservationCounts().liveTextures == 2 && Take(pool.Trim()) == 0 &&
                        std::holds_alternative<rhi::RhiError>(
                            device.GetDevice().GetGraphicsQueue().Begin()),
                    "pending output lost its reservation, import or transient lease");
            ++attempts;
            if (attempts == 2)
            {
                std::cerr << "retry with protected output" << std::endl;
            }
            if (timeout || attempts == 1)
            {
                return rhi::RhiError{"deferred cancellation", "output still pending"};
            }
            return batch.Cancel();
        }
    };

    void CheckAdapterIdentity()
    {
        const rhi::AdapterUuid uuid{1};
        const rhi::AdapterLuid first{1}, second{2};
        std::vector<rhi::AdapterCandidate> candidates(2);
        candidates[0].adapter.deviceUuid = candidates[1].adapter.deviceUuid = uuid;
        candidates[0].adapter.deviceLuid = first;
        candidates[1].adapter.deviceLuid = second;
        for (bool rejected : {false, true})
        {
            if (rejected)
            {
                candidates[0].rejectionReasons.emplace_back("missing bindings");
            }
            viewer::OffscreenReceipts receipts(1);
            bool ambiguous = false;
            try
            {
                static_cast<void>(viewer::SelectViewerAdapters(candidates, uuid));
            }
            catch (const std::runtime_error& error)
            {
                ambiguous = std::string_view(error.what()).find("UUID") != std::string_view::npos;
            }
            Require(ambiguous && receipts.ids.Run() && receipts.attempts.empty(),
                    "Ambiguous UUID must be rejected before device creation");
        }
        const auto byLuid = viewer::SelectViewerAdapters(candidates, second);
        Require(byLuid.attempts.size() == 1 &&
                    byLuid.candidates[byLuid.attempts.front()].adapter.deviceLuid == second,
                "A unique LUID should disambiguate two identical UUIDs");
        candidates.erase(candidates.begin());
        Require(viewer::SelectViewerAdapters(candidates, uuid).attempts.size() == 1,
                "A unique UUID must remain selectable");
    }

    void CheckMeshRejections(const std::filesystem::path& directory)
    {
        using namespace viewer;
        rhi::test::TestDevice fixture{ViewerBindings(false), false, kViewerGeometryStorageBytes};
        auto& device = fixture.GetDevice();
        const auto shot = CourtyardShot::Overview;
        auto scene = ViewerScene::CreateCourtyardForShot(shot);
        const auto create = [&](const render::SceneShaderArtifacts& artifacts)
        {
            return render::SceneSession::Create(device, scene.GetScene(), artifacts,
                                                kViewerGeometryStorageBytes);
        };
        const auto rejected = [&](const auto& result, std::string_view field)
        {
            const auto* error = std::get_if<render::SceneSessionError>(&result);
            const auto* cause = error ? std::get_if<render::SceneError>(&error->cause) : nullptr;
            Require(cause && error->kind == render::SceneSessionErrorKind::InvalidWork &&
                        cause->kind == render::SceneErrorKind::InvalidScene &&
                        cause->field == field &&
                        FormatError(*error).find(field) != std::string::npos &&
                        !fixture.GetSubmitAttempts(),
                    "Mesh rejection lost its cause or submitted a fallback");
        };
        const auto shaders = SceneShaders::Load(directory, true, {}, true);
        auto incomplete = shaders.GetArtifacts();
        incomplete.mesh->visibility = {};
        rejected(create(incomplete), "meshShaders");
        rejected(create(shaders.GetArtifacts()), "meshShaderEnabled");

        // A Direct session with the compact generator must not accept a Mesh request.
        const auto direct =
            SceneShaders::Load(directory, true, render::GeometryWorkInspection::Statistics);
        auto session = viewer::Take(create(direct.GetArtifacts()));
        const auto camera = OrbitCamera::ForCourtyardShot(shot);
        const SceneSelection mesh{false, render::SceneMeshRequest{}};
        rejected(session->SubmitView(mesh.MakeRequest(scene, camera, kCourtyardShotExtent)),
                 "meshShaders");
        bool restored = false;
        {
            const auto request = SceneSelection{}.MakeRequest(scene, camera, kCourtyardShotExtent);
            const auto frame = viewer::Take(session->SubmitView(request));
            fixture.Complete(frame.publication.point);
            restored = !frame.mesh && frame.publication.sequence == 1 &&
                       frame.raster.draws == kCourtyardMapCapacity &&
                       frame.geometryWorkStatus == render::GeometryWorkObservationStatus::None;
        }
        Require(session->Close().canDestroy && restored && fixture.GetSubmitAttempts() == 1 &&
                    !fixture.HasBackendViolations(),
                "Direct did not recover after a rejected Mesh request");
    }

    enum class SubmitFailure
    {
        Rejected,
        ExecutionUnknown
    };

    void CheckSubmitFailure(const std::filesystem::path& directory, SubmitFailure mode)
    {
        using namespace viewer;
        rhi::test::TestDevice gpu{rhi::BindlessDesc{256, 8}, false, kViewerGeometryStorageBytes};
        const auto shaders = SceneShaders::Load(directory, true);
        auto scene = ViewerScene::CreateCourtyardForShot(CourtyardShot::Reverse);
        auto session = viewer::Take(render::SceneSession::Create(gpu.GetDevice(), scene.GetScene(),
                                                                 shaders.GetArtifacts(),
                                                                 kViewerGeometryStorageBytes));
        auto view =
            OrbitCamera::ForCourtyardShot(CourtyardShot::Reverse).GetView(kCourtyardShotExtent);
        view.directionalLight = kCourtyardLight;
        OffscreenReceipts receipts(2);
        const auto publish = [&](uint64_t step)
        {
            const auto frame = SubmitOffscreenView(*session, gpu.GetDevice().GetGraphicsQueue(),
                                                   {.view = view}, nullptr, &receipts, step);
            Require(frame.publication.sequence == step, "A rejected graph advanced the scene");
            gpu.Complete(frame.publication.point);
        };
        publish(1);
        if (mode == SubmitFailure::ExecutionUnknown)
        {
            gpu.FailNextSubmit(rhi::RhiErrorKind::ExecutionUnknown);
            bool failed = false;
            try
            {
                publish(2);
            }
            catch (const std::runtime_error&)
            {
                failed = true;
            }
            const auto closed = session->Close();
            receipts.Write();
            const auto& last = receipts.attempts.back();
            Require(failed && closed.status == render::SceneCloseStatus::Faulted &&
                        closed.canDestroy && receipts.attempts.size() == 2 &&
                        gpu.GetSubmitAttempts() == 2 &&
                        last.error == render::SceneSessionErrorKind::Terminal && !last.settled &&
                        !last.recordingOutOfDescriptors && !last.sequence &&
                        last.primary.status == rg::ExecutionStatus::Failed &&
                        last.primary.key.submission && !last.primary.point,
                    "Unknown execution must retain its submit attempt and never retry");
            session.reset();
            const auto shutdown = std::move(gpu.GetDevice()).Shutdown();
            Require(shutdown && shutdown->kind == rhi::RhiErrorKind::ExecutionUnknown &&
                        !gpu.HasBackendViolations(),
                    "Unknown submission lost its terminal fault");
            return;
        }
        gpu.RejectNextSubmit();
        publish(2);
        Require(receipts.attempts.size() == 3 && gpu.GetSubmitAttempts() == 3,
                "Wrong attempt count");
        const auto& first = receipts.attempts[0];
        const auto& rejected = receipts.attempts[1];
        const auto& accepted = receipts.attempts[2];
        Require(first.sequence == 1 && rejected.step == 2 && accepted.step == 2 &&
                    rejected.operation != accepted.operation && rejected.settled &&
                    rejected.error == render::SceneSessionErrorKind::Retry &&
                    rejected.primary.status == rg::ExecutionStatus::NotEnqueued &&
                    rejected.primary.key.run == receipts.ids.Run() &&
                    rejected.primary.key.operation == rejected.operation &&
                    rejected.primary.key.graph && rejected.primary.key.submission &&
                    !rejected.primary.point && !rejected.sequence && !rejected.output.point &&
                    accepted.primary.status == rg::ExecutionStatus::Submitted &&
                    accepted.primary.key.graph != rejected.primary.key.graph &&
                    first.revision == accepted.revision && accepted.sequence == 2 &&
                    accepted.point == first.point + 1,
                "A retry must keep its logical input and use a fresh execution");
        Require(session->Close().canDestroy && !gpu.HasBackendViolations(), "Unsettled retry");
        receipts.Write();
    }

    void CheckRecordingRetry(const std::filesystem::path& directory)
    {
        using namespace viewer;
        // Null descriptor, four resident tables, four clears, four scatter pairs,
        // one storage clear and the geometry view shared by the courtyard draws.
        constexpr uint32_t kExactCapacity = 1 + 4 + 4 + 4 * 2 + 1 + 1;
        rhi::test::TestDevice gpu{rhi::BindlessDesc{kExactCapacity, 8}, false,
                                  kViewerGeometryStorageBytes};
        auto& device = gpu.GetDevice();
        const auto shaders = SceneShaders::Load(directory, true);
        auto scene = ViewerScene::CreateCourtyardForShot(CourtyardShot::Reverse);
        auto session = viewer::Take(render::SceneSession::Create(
            device, scene.GetScene(), shaders.GetArtifacts(), kViewerGeometryStorageBytes));
        auto view =
            OrbitCamera::ForCourtyardShot(CourtyardShot::Reverse).GetView(kCourtyardShotExtent);
        view.directionalLight = kCourtyardLight;
        constexpr uint64_t kBytes = 16;
        auto buffer = Take(
            device.CreateBuffer({kBytes, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead}));
        std::optional occupied{Take(device.CreateRawBufferSrv(buffer.GetHandle(), {0, kBytes}))};
        render::test::CancelControl cancel;
        cancel.allow = true;
        cancel.beforeCancel = [&] { occupied.reset(); };
        OffscreenReceipts receipts(1);
        // Release the published color before closing its session.
        {
            const auto frame = SubmitOffscreenView(*session, device.GetGraphicsQueue(),
                                                   {.view = view}, nullptr, &receipts, 1);
            gpu.Complete(frame.publication.point);
        }
        Require(session->Close().canDestroy && !gpu.HasBackendViolations(), "Unsettled recording");
        receipts.Write();
        Require(cancel.attempts == 1 && receipts.attempts.size() == 2 &&
                    gpu.GetBeginAttempts() == 2 && gpu.GetSubmitAttempts() == 1,
                "Descriptor pressure must reject exactly one recording");
        const auto& failed = receipts.attempts.front();
        const auto& retry = receipts.attempts.back();
        Require(failed.error == render::SceneSessionErrorKind::Retry && failed.settled &&
                    failed.recordingOutOfDescriptors &&
                    failed.primary.status == rg::ExecutionStatus::Failed &&
                    failed.primary.key.run == receipts.ids.Run() &&
                    failed.primary.key.operation == failed.operation && failed.primary.key.graph &&
                    !failed.primary.key.submission && !failed.primary.point && !failed.sequence &&
                    failed.operation != retry.operation && failed.step == retry.step &&
                    retry.sequence == 1 && retry.primary.status == rg::ExecutionStatus::Submitted,
                "Recording retry changed or duplicated the publication");
    }

#if ORIGO_VIEWER_PROFILING
    enum class Cancellation
    {
        Immediate,
        DuringClose,
        DeviceLost
    };

    void CheckMeasurementFailure(const std::filesystem::path& directory, Cancellation mode)
    {
        using namespace viewer;
        rhi::test::TestDevice gpu{rhi::BindlessDesc{256, 8}, false, kViewerGeometryStorageBytes};
        const auto shaders = SceneShaders::Load(directory, true);
        constexpr size_t kWarmupSubmissions = 2;
        gpu.RejectSubmitAfter(kWarmupSubmissions);
        render::test::CancelControl cancel;
        cancel.beforeCancel = [&]
        {
            cancel.allow = mode == Cancellation::Immediate || cancel.attempts == 2;
            if (cancel.allow && mode == Cancellation::DeviceLost)
            {
                gpu.FailNextReset(rhi::RhiErrorKind::DeviceLost);
            }
        };
        OffscreenReceipts receipts(3);
        bool failed = false;
        try
        {
            BenchmarkCourtyard(gpu.GetDevice(), shaders.GetArtifacts(), CourtyardShot::Overview,
                               {1, 2, kCourtyardShotExtent, "all", directory}, {}, {}, {},
                               &receipts);
        }
        catch (const std::runtime_error& error)
        {
            std::cerr << error.what() << '\n';
            failed = true;
        }
        receipts.Write();
        Require(failed && receipts.attempts.size() == 2 &&
                    gpu.GetSubmitAttempts() == kWarmupSubmissions + 1 &&
                    cancel.attempts == (mode == Cancellation::Immediate ? 1u : 2u) &&
                    !gpu.HasBackendViolations(),
                "A rejected measurement must stop without replacement");
        const auto& warmup = receipts.attempts.front();
        const auto& rejected = receipts.attempts.back();
        Require(
            warmup.warmup && warmup.sequence == 1 && warmup.primary.point && warmup.output.point &&
                !rejected.warmup && rejected.step == 1 && !rejected.sequence &&
                rejected.primary.status == rg::ExecutionStatus::NotEnqueued &&
                !rejected.primary.point && rejected.output.status == rg::ExecutionStatus::None &&
                rejected.settled == (mode != Cancellation::DeviceLost),
            "Wrong measurement cancellation or submitted prefix");
        const auto shutdown = std::move(gpu.GetDevice()).Shutdown();
        Require(mode == Cancellation::DeviceLost
                    ? shutdown && shutdown->kind == rhi::RhiErrorKind::DeviceLost
                    : !shutdown,
                "Unexpected device status after cancelling a measurement");
    }
#endif

    void CheckCancellation(bool timeout, bool loseDevice)
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        const rhi::TextureDesc desc{4, 4};
        auto texture = Take(device.CreateTexture(desc));
        rg::ImportedResource color(texture.GetHandle());
        rg::TransientPool pool(device);
        rg::Graph graph;
        const auto target =
            graph.ImportTexture("Output", texture.GetHandle(), desc, color.GetSnapshot());
        const auto scratch = graph.CreateTexture("Scratch", desc);
        const auto first = graph.AddPass("Clear scratch", rg::PassKind::Graphics);
        const auto second = graph.AddPass("Clear output", rg::PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(first, scratch, {}, {}));
        static_cast<void>(graph.UseAttachment(second, target, {}, {}));
        const std::array imports{rg::ImportBinding{target.GetResourceIndex(), color}};
        auto plan = std::get<rg::ExecutionPlan>(graph.Compile());
        auto batch = Take(rg::RecordOffscreen(plan, device, imports, {}, &pool));
        DeferredOutput output{batch, color, pool, fixture, timeout};
        fixture.RejectNextSubmit();
        if (loseDevice)
        {
            fixture.FailNextReset(rhi::RhiErrorKind::DeviceLost);
        }
        std::vector<rg::RecordedReadback> reads;
        std::vector<rg::CaptureReadback> captures;
        std::string diagnostic;
        try
        {
            static_cast<void>(viewer::SubmitOutput(output, reads, captures));
        }
        catch (const std::runtime_error& error)
        {
            diagnostic = error.what();
        }
        Require(!timeout && !batch.HasPendingList() && output.attempts == 2 &&
                    !batch.GetRunRecord().point && !color.GetLastUse() &&
                    !color.GetSnapshot().stateRevision && reads.empty() && captures.empty() &&
                    fixture.GetSubmitAttempts() == 1 && !fixture.GetLastSubmittedValue() &&
                    !fixture.HasBackendViolations(),
                "cancelled output published work or released a live resource");
        if (loseDevice)
        {
            Require(diagnostic.starts_with("cancel output submission: device lost: fake reset:") &&
                        std::holds_alternative<rhi::RhiError>(pool.Trim()),
                    "the terminal reset fault must take precedence and quarantine the pool");
        }
        else
        {
            Require(diagnostic == "submit output submission: fake submit: not enqueued" &&
                        Take(pool.Trim()) == 1,
                    "ordinary cancellation lost the original rejection or its storage");
        }
        std::cout << diagnostic << '\n';
    }
}

int main(int argc, char** argv)
try
{
    if (argc == 3 && std::string_view(argv[1]) == "--retry")
    {
        CheckMeshRejections(argv[2]);
        CheckSubmitFailure(argv[2], SubmitFailure::Rejected);
        CheckSubmitFailure(argv[2], SubmitFailure::ExecutionUnknown);
        CheckRecordingRetry(argv[2]);
#if ORIGO_VIEWER_PROFILING
        CheckMeasurementFailure(argv[2], Cancellation::Immediate);
        CheckMeasurementFailure(argv[2], Cancellation::DuringClose);
        CheckMeasurementFailure(argv[2], Cancellation::DeviceLost);
#endif
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--timeout")
    {
        CheckCancellation(true, false);
        return 2;
    }
    origo::core::Require(argc == 1, "expected no arguments or --timeout");
    CheckAdapterIdentity();
    CheckCancellation(false, false);
    CheckCancellation(false, true);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << std::endl;
    return 2;
}
