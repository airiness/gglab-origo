#include <origo/render/SceneSession.h>

#include "DetailedBudgetTests.h"
#include "DetailedObservationTests.h"
#include "SceneGpu.h"
#include "SceneObservationTests.h"
#include "WorkReadbackIds.h"
#include "consumer/GeometryFixture.h"

#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/WorkBudget.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>

namespace origo::render::detail
{
    struct RenderSceneTestAccess
    {
        static uint64_t GetDirtyRevision(const RenderScene& scene, InstanceId instance)
        {
            return scene.m_Impl->instances[instance.GetSlot()].dirtyRevision;
        }
    };
}

namespace
{
    using namespace origo;
    using namespace origo::render;
    using namespace origo::render::detail;

    template <typename Value, typename Error> Value Take(std::variant<Value, Error> result)
    {
        core::Require(std::holds_alternative<Value>(result), "Expected operation to succeed");
        return std::get<Value>(std::move(result));
    }

    std::vector<std::byte> Load(const std::filesystem::path& path)
    {
        auto loaded = core::ReadBinaryFile(path);
        const auto* error = std::get_if<core::BinaryFileError>(&loaded);
        core::Require(!error || *error != core::BinaryFileError::Read,
                      "Could not read scene shader container");
        auto* bytes = std::get_if<std::vector<std::byte>>(&loaded);
        core::Require(bytes && !bytes->empty(), "Could not open scene shader container");
        return std::move(*bytes);
    }

    GeometryId CreateGeometry(RenderScene& scene, MaterialId material)
    {
        const std::array sections{GeometrySection{0, 1, material}};
        return Take(scene.CreateGeometry({3, 1, {}, {1, 1, 0}, sections}));
    }

    glm::mat4 Translate(float x)
    {
        auto transform = glm::mat4(1.0f);
        transform[3][0] = x;
        return transform;
    }

    struct CancelControl
    {
        CancelControl()
        {
            core::Require(!active, "Only one cancellation script may be active per thread");
            active = this;
        }

        ~CancelControl()
        {
            if (active == this)
            {
                active = nullptr;
            }
        }

        CancelControl(const CancelControl&) = delete;
        CancelControl& operator=(const CancelControl&) = delete;

        inline static thread_local CancelControl* active = nullptr;
        bool allow = false;
        size_t attempts = 0;
        const rendergraph::ExecutionBatch* original = nullptr;
    };

    struct Fixture
    {
        explicit Fixture(const SceneShaderArtifacts& shaders, bool includeGraphDiagnostics = false)
            : session(Take(SceneSession::Create(device.GetDevice(), scene, shaders))),
              first(Take(session->Publish(std::span(&request, 1), includeGraphDiagnostics)))
        {
            core::Require(first.probeStatus == SceneProbeStatus::Submitted && first.sequence == 1,
                          "A must enter the queue with a probe");
            core::Require(!scene.SetTransform(instance, Translate(7)), "Could not stage B's edit");
            device.RejectNextSubmit();
            const auto outcome = session->Publish({}, includeGraphDiagnostics);
            const auto* error = std::get_if<SceneSessionError>(&outcome);
            core::Require(error && error->kind == SceneSessionErrorKind::CancellationPending &&
                              cancel.attempts == 1,
                          "B must be rejected and retain its pending cancellation");
        }

        void CompleteProbe() { CompleteProbe(first, 4); }

        void CompleteProbe(const ScenePublishReceipt& publication, float x)
        {
            SceneAbi::ProbeResult data{};
            data.valid = 1;
            data.revisionLow = static_cast<uint32_t>(publication.revision);
            data.serialLow = static_cast<uint32_t>(publication.sequence);
            data.instanceSlot = instance.GetSlot();
            data.instanceGeneration = instance.GetGeneration();
            data.geometrySlot = geometry.GetSlot();
            data.geometryGeneration = geometry.GetGeneration();
            data.materialSlot = material.GetSlot();
            data.materialGeneration = material.GetGeneration();
            data.flags = SceneAbi::kRasterEnabled;
            data.baseColor = {{0.25f, 0.5f, 0.75f, 1.0f}};
            data.transformedPoint = {{x, 2, 3, 1}};
            device.SetNextReadbackBytes(core::Bytes(data));
            device.Complete(publication.point);
        }

        void CheckReadback(const ScenePollResult& polled) const
        {
            core::Require(polled.probes.size() == 1 && device.GetMapAttempts() == 1,
                          "A must be delivered exactly once after actual completion");
            const auto& result = polled.probes.front();
            const auto* value = std::get_if<SceneProbeValue>(&result.value);
            core::Require(
                result.publication.sceneId == instance.GetSceneId() &&
                    result.publication.revision == first.revision &&
                    result.publication.sequence == first.sequence &&
                    result.publication.point.GetValue() == first.point.GetValue() &&
                    result.request.instance == instance && result.request.sectionIndex == 0 &&
                    value && value->geometry == geometry && value->material == material &&
                    value->instanceFlags == SceneAbi::kRasterEnabled &&
                    value->baseColor == glm::vec4(0.25f, 0.5f, 0.75f, 1.0f) &&
                    value->transformedPoint == glm::vec4(4, 2, 3, 1),
                "A must keep its original publication, IDs and GPU values after B's edit");
        }

        void CheckPublication() const
        {
            const auto state = session->GetState();
            core::Require(
                state.sequence == first.sequence && state.publishedRevision == first.revision &&
                    state.acceptedRevision > first.revision &&
                    RenderSceneTestAccess::GetDirtyRevision(scene, instance) ==
                        state.acceptedRevision &&
                    device.GetSubmitAttempts() == 2 &&
                    device.GetLastSubmittedValue() == first.point.GetValue() &&
                    !device.HasBackendViolations(),
                "B must keep its edit and dirty state without publishing or reusing storage");
        }

        rhi::test::TestDevice device{rhi::BindlessDesc{64, 8}};
        RenderScene scene = Take(RenderScene::Create({1, 1, 1, 1}));
        MaterialId material = Take(scene.CreateMaterial({{0.25f, 0.5f, 0.75f, 1.0f}}));
        GeometryId geometry = CreateGeometry(scene, material);
        InstanceId instance = Take(scene.CreateInstance({geometry, Translate(3)}));
        SceneProbeRequest request{instance, 0};
        std::unique_ptr<SceneSession> session;
        ScenePublishReceipt first;
        CancelControl cancel;
    };

    void CheckStorageLimits(const SceneShaderArtifacts& shaders)
    {
        rhi::test::TestDevice backend(rhi::BindlessDesc{64, 8}, false, 4096);
        auto& device = backend.GetDevice();
        auto scene = Take(RenderScene::Create({1, 2, 1, 6}));
        const auto reject = [&](RenderScene& input, uint64_t bytes, std::string_view field)
        {
            const auto result = SceneSession::Create(device, input, shaders, bytes);
            const auto* error = std::get_if<SceneSessionError>(&result);
            const auto* sceneError = error ? std::get_if<SceneError>(&error->cause) : nullptr;
            core::Require(sceneError && sceneError->field == field &&
                              backend.GetBufferCreationAttempts() == 0 &&
                              backend.GetBeginAttempts() == 0,
                          "Invalid geometry storage must fail before allocation or recording");
        };
        reject(scene, 0, "geometryStorageBytes");
        reject(scene, 48, "geometryStorageBytes");
        reject(scene, 4095, "geometryStorageBytes");
        reject(scene, 4112, "maxStorageRangeBytes");
        backend.LimitBufferSize(3072);
        reject(scene, 4096, "maxBufferSize");
        backend.LimitDispatchGroups({1, 2, 3});
        auto largeTable = Take(RenderScene::Create({1, 2, 1, 65}));
        reject(largeTable, 2064, "maxDispatchGroupsX");
        core::Require(device.GetMaxBufferSize() == 3072 &&
                          device.GetMaxDispatchGroups() == std::array{1u, 2u, 3u},
                      "Public limits must reflect the recording device");
        const auto color = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto cube = test::Cube();
        const auto faces = test::Faces(color);
        const auto geometry =
            Take(scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), faces},
                                      {cube.positions, cube.triangleIndices, cube.normals}));
        static_cast<void>(Take(scene.CreateInstance({geometry})));
        const auto session = Take(SceneSession::Create(device, scene, shaders, 2064));
        const auto first = Take(session->Publish());
        backend.Complete(first.point);
        {
            CancelControl pending;
            backend.RejectNextSubmit();
            const auto rejected = session->SubmitView({.view = {.extent = {16, 16}}});
            const auto* cause = std::get_if<SceneSessionError>(&rejected);
            core::Require(
                cause && cause->kind == SceneSessionErrorKind::CancellationPending &&
                    pending.attempts == 1 && session->GetState().sequence == first.sequence,
                "A rejected initialization must retain its reservation until cancellation");
            pending.allow = true;
            core::Require(!session->Poll().settlement.cancellationPending && pending.attempts == 2,
                          "Pending geometry initialization did not cancel");
        }
        {
            const auto frame = Take(session->SubmitView({.view = {.extent = {16, 16}}}));
            core::Require(frame.raster.geometryClearBytes == 2064 &&
                              frame.raster.geometryClearDispatches == 3 &&
                              frame.raster.geometryUploads == 1 &&
                              frame.raster.geometryDirectoryBytes == 32 &&
                              frame.publication.sequence == first.sequence + 1 &&
                              frame.publication.revision == first.revision &&
                              !frame.publication.uploadBytes,
                          "Confirmed cancellation must restore the full initialization");
            backend.Complete(frame.publication.point);
        }
        core::Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                      "Split geometry clear did not settle");
    }

    void CheckPublicationDescriptors(const SceneShaderArtifacts& shaders)
    {
        // Metadata-only sessions still need the null slot and all four permanent SRVs.
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{4, 8});
            auto scene = Take(RenderScene::Create({1, 1, 1, 1}));
            const auto created = SceneSession::Create(backend.GetDevice(), scene, shaders);
            const auto& error = std::get<SceneSessionError>(created);
            const auto& demand = std::get<SceneDescriptorCapacityError>(error.cause);
            core::Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                              demand.required == 5 && demand.capacity == 4 &&
                              !backend.GetBufferCreationAttempts(),
                          "Permanent table views cannot fit this heap");
        }

        // The initial publication fits exactly until a metadata probe adds one output UAV.
        rhi::test::TestDevice backend(rhi::BindlessDesc{17, 8});
        auto scene = Take(RenderScene::Create({1, 1, 1, 1}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto instance = Take(scene.CreateInstance({CreateGeometry(scene, material)}));
        const auto session = Take(SceneSession::Create(backend.GetDevice(), scene, shaders));
        const std::array probes{SceneProbeRequest{instance, 0}};
        const auto rejected = session->Publish(probes);
        const auto& error = std::get<SceneSessionError>(rejected);
        const auto& demand = std::get<SceneDescriptorCapacityError>(error.cause);
        core::Require(error.kind == SceneSessionErrorKind::InvalidWork && demand.required == 18 &&
                          demand.capacity == 17 && !backend.GetBeginAttempts() &&
                          !session->GetState().publishedRevision &&
                          !session->Poll().settlement.probesPending,
                      "Metadata probes must participate in the same preflight");
        const auto published = Take(session->Publish());
        core::Require(published.sequence == 1 &&
                          published.uploadCounts == std::array<uint64_t, 4>{1, 1, 1, 1},
                      "Discarding a rejected probe must retain all edits");
        backend.Complete(published.point);
        core::Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                      "Metadata descriptor boundary case did not settle");
    }

    void CheckDescriptorCapacity(const SceneShaderArtifacts& shaders)
    {
        // One null, four resident tables, four clears, four scatter pairs, one storage clear
        // and one raw geometry view shared by all draws in this pass.
        constexpr uint32_t required = 19;
        for (const auto capacity : {required - 1, required})
        {
            rhi::test::TestDevice backend(rhi::BindlessDesc{capacity, 8});
            auto& device = backend.GetDevice();
            auto scene = Take(RenderScene::Create({1, 1, 1, 6}));
            const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
            const auto cube = test::Cube();
            const auto faces = test::Faces(material);
            const auto mesh =
                Take(scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), faces},
                                          {cube.positions, cube.triangleIndices, cube.normals}));
            static_cast<void>(Take(scene.CreateInstance({mesh})));
            auto session = Take(SceneSession::Create(device, scene, shaders, 1024));
            constexpr SceneViewDesc view{.extent = {16, 16}};
            if (capacity < required)
            {
                const auto rejected = session->SubmitView({.view = view});
                const auto& error = std::get<SceneSessionError>(rejected);
                const auto& demand = std::get<SceneDescriptorCapacityError>(error.cause);
                core::Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                                  demand.required == required && demand.capacity == capacity &&
                                  !session->GetState().publishedRevision &&
                                  !backend.GetBeginAttempts(),
                              "One missing slot must reject the view before recording");
                const auto metadata = Take(session->Publish());
                backend.Complete(metadata.point);
                const auto frame = Take(session->SubmitView({.view = view}));
                core::Require(
                    frame.publication.sequence == 2 && !frame.publication.uploadBytes &&
                        frame.raster.geometryUploads == 1 &&
                        frame.raster.geometryClearDispatches == 1,
                    "Rejected views must release the reservation without marking it initialized");
                backend.Complete(frame.publication.point);
            }
            else
            {
                {
                    auto buffer = Take(device.CreateBuffer(
                        {16, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead}));
                    const auto occupied =
                        Take(device.CreateRawBufferSrv(buffer.GetHandle(), {0, 16}));
                    const auto rejected = session->SubmitView({.view = view});
                    const auto& error = std::get<SceneSessionError>(rejected);
                    core::Require(error.kind == SceneSessionErrorKind::Retry &&
                                      std::get<rhi::RhiError>(error.cause).kind ==
                                          rhi::RhiErrorKind::OutOfDescriptors &&
                                      !session->GetState().publishedRevision,
                                  "A slot held by another owner is retryable");
                }
                const auto frame = Take(session->SubmitView({.view = view}));
                core::Require(frame.publication.sequence == 1 && frame.raster.draws == 6 &&
                                  frame.raster.geometryClearDispatches == 1 &&
                                  frame.raster.geometryUploads == 1,
                              "After release the exact-fit retry must initialize and publish once");
                backend.Complete(frame.publication.point);
            }
            core::Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                          "Descriptor boundary case did not settle");
        }
    }

    void CheckPermanentGeometryFailure(const SceneShaderArtifacts& shaders, bool limitDescriptors)
    {
        // With one group per dispatch, clearing 16 KiB alone needs 16 distinct UAVs.
        rhi::test::TestDevice backend(rhi::BindlessDesc{16, 8});
        backend.LimitDispatchGroups({1, 1, 1});
        auto scene = Take(RenderScene::Create({1, 2, 1, 6}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto cube = test::Cube();
        const auto faces = test::Faces(material);
        const auto geometry =
            Take(scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), faces},
                                      {cube.positions, cube.triangleIndices, cube.normals}));
        static_cast<void>(Take(scene.CreateInstance({geometry})));
        const auto session = Take(SceneSession::Create(backend.GetDevice(), scene, shaders,
                                                       limitDescriptors ? 16 * 1024 : 816));
        const auto before = session->GetState();
        const auto result = session->SubmitView({.view = {.extent = {16, 16}}});
        const auto& error = std::get<SceneSessionError>(result);
        const auto after = session->GetState();
        core::Require(error.kind == SceneSessionErrorKind::InvalidWork &&
                          !after.publishedRevision && after.sequence == before.sequence &&
                          after.acceptedRevision == before.acceptedRevision &&
                          backend.GetBeginAttempts() == 0,
                      "An impossible view cannot be retried or recorded");
        if (limitDescriptors)
        {
            const auto& demand = std::get<SceneDescriptorCapacityError>(error.cause);
            core::Require(demand.required == 34 && demand.capacity == 16,
                          "A clear that exceeds the entire heap must not wait for descriptors");
        }
        else
        {
            const auto& failure = std::get<SceneResidencyError>(error.cause);
            core::Require(
                failure.reason == SceneResidencyFailure::BlockTooLarge && !failure.waitFor &&
                    failure.geometry == geometry && failure.requiredBlockBytes == 768 &&
                    failure.before.blockCapacityBytes == 752 && failure.before.freeBytes == 752,
                "The reported maximum must exclude the directory");
        }
        core::Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                      "Rejected geometry left work pending");
    }

    void CheckGeometryRetirement(const SceneShaderArtifacts& shaders, bool roomForBoth)
    {
        rhi::test::TestDevice backend(rhi::BindlessDesc{128, 8});
        auto scene = Take(RenderScene::Create({1, 2, 1, 12}));
        const auto color = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto faces = test::Faces(color);
        const auto create = [&](float size)
        {
            auto cube = test::Cube();
            for (auto& position : cube.positions)
            {
                position *= size;
            }
            return Take(scene.CreateGeometry({24, 12, glm::vec3(-size), glm::vec3(size), faces},
                                             {cube.positions, cube.triangleIndices, cube.normals}));
        };
        const auto a = create(1);
        const auto b = create(2);
        const auto instance = Take(scene.CreateInstance({a}));
        const auto session = Take(
            SceneSession::Create(backend.GetDevice(), scene, shaders, roomForBoth ? 1600 : 832));
        const SceneViewDesc view{.extent = {16, 16}};
        const auto first = Take(session->SubmitView({.view = view})).publication;
        backend.Complete(first.point);
        {
            const auto read = Take(session->SubmitView({.view = view}));
            core::Require(!read.raster.geometryUploads && !read.raster.geometryClearBytes &&
                              !scene.SetInstanceGeometry(instance, b) && !scene.DestroyGeometry(a),
                          "Replacement must follow an upload-free read");
            const auto before = session->GetState();
            if (!roomForBoth)
            {
                backend.Complete(read.publication.point);
                const auto reject = [&]()
                {
                    const auto failed = session->SubmitView({.view = view});
                    const auto* error = std::get_if<SceneSessionError>(&failed);
                    const auto* cause =
                        error ? std::get_if<SceneResidencyError>(&error->cause) : nullptr;
                    const auto after = session->GetState();
                    core::Require(cause &&
                                      cause->reason == SceneResidencyFailure::PublishRequired &&
                                      cause->geometry == b && cause->requiredBlockBytes == 768 &&
                                      !cause->waitFor && cause->before.freeBytes == 0 &&
                                      before.publishedRevision == after.publishedRevision &&
                                      before.acceptedRevision == after.acceptedRevision &&
                                      before.sequence == after.sequence,
                                  "No implicit publication is allowed");
                };
                reject();
                backend.RejectNextSubmit();
                const auto cancelled = session->Publish();
                core::Require(std::get<SceneSessionError>(cancelled).kind ==
                                  SceneSessionErrorKind::Retry,
                              "A rejected tombstone must cancel");
                reject();
                const auto deletion = Take(session->Publish());
                core::Require(deletion.revision == before.acceptedRevision &&
                                  deletion.sequence == before.sequence + 1,
                              "Explicit deletion publication");
            }
            const auto last = [&]()
            {
                const auto frame = Take(session->SubmitView({.view = view}));
                core::Require(frame.raster.geometryUploads == 1 &&
                                  !frame.raster.geometryClearBytes &&
                                  frame.raster.geometryDirectoryBytes == 32 &&
                                  frame.publication.revision == before.acceptedRevision &&
                                  (roomForBoth || frame.publication.uploadBytes == 0),
                              "Replace one block without disturbing the previous reader");
                return frame.publication.point;
            }();
            backend.Complete(last);
        }
        core::Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                      "Storage reuse violated the queue lifetime");
    }

    void CheckViewSettlement(const SceneShaderArtifacts& shaders)
    {
        namespace rg = rendergraph;
        rhi::test::TestDevice testDevice(rhi::BindlessDesc{128, 8});
        auto& device = testDevice.GetDevice();
        auto scene = Take(RenderScene::Create({1, 3, 1, 4}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const std::array sections{GeometrySection{0, 1, material}};
        const GeometryDesc desc{3, 1, {}, {1, 1, 0}, sections};
        constexpr std::array<glm::vec3, 3> vertices{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
        constexpr std::array<uint32_t, 3> indices{0, 1, 2};
        const auto mesh = Take(scene.CreateGeometry(desc, {vertices, indices}));
        const auto instance = Take(scene.CreateInstance({mesh}));
        auto session = Take(SceneSession::Create(device, scene, shaders, 1024));
        const SceneViewDesc view{.extent = {16, 16}};

        testDevice.FailNextEnd();
        const auto unrecorded = session->SubmitView({.view = view});
        const auto* recordingError = std::get_if<SceneSessionError>(&unrecorded);
        core::Require(
            recordingError && recordingError->kind == SceneSessionErrorKind::InvalidWork &&
                session->GetState().sequence == 0 && testDevice.GetLastSubmittedValue() == 0,
            "Recording failure published a view");
        testDevice.RejectNextSubmit();
        const auto rejected = session->SubmitView({.view = view});
        const auto* submitError = std::get_if<SceneSessionError>(&rejected);
        core::Require(submitError && submitError->kind == SceneSessionErrorKind::Retry &&
                          session->GetState().sequence == 0 &&
                          testDevice.GetLastSubmittedValue() == 0,
                      "Rejected submission published a view");

        std::optional first{Take(session->SubmitView({.view = view}))};
        core::Require(first->raster.geometryUploads == 1,
                      "Retry did not upload the uncommitted mesh");
        const auto colorRevision = first->color.GetContentRevision();
        const auto replacement = Take(scene.CreateGeometry(desc, {vertices, indices}));
        core::Require(!scene.SetInstanceGeometry(instance, replacement) &&
                          !scene.DestroyGeometry(mesh),
                      "Could not retire a mesh while its first view was pending");
        std::optional second{Take(session->SubmitView({.view = view}))};
        core::Require(second->raster.geometryUploads == 1, "Replacement geometry was not uploaded");

        const rhi::TextureDesc outputDesc{16, 16, rhi::TextureFormat::Rgba8Unorm,
                                          rhi::TextureUsage::ColorAttachment};
        const auto target = Take(device.CreateTexture(outputDesc));
        rg::ImportedResource targetState(target.GetHandle());
        rg::Graph graph;
        // Use the source name for the destination too, then reverse the binding list.
        const auto version = graph.ImportTexture("Scene Color", target.GetHandle(), outputDesc,
                                                 targetState.GetSnapshot());
        std::vector imports{rg::ImportBinding{version.GetResourceIndex(), targetState}};
        std::vector<rg::PassCallback> callbacks;
        const auto composite = Take(session->AddCompositePass(
            graph, imports, callbacks, first->color, {version, view.extent, outputDesc.format}));
        const auto plan = Take(graph.Compile({.attachmentLoadStore = true}));
        std::ranges::reverse(imports);
        const auto& source = composite.sceneColor;
        const auto binding =
            std::ranges::find(imports, source.resource, &rg::ImportBinding::resource);
        core::Require(binding != imports.end() && &binding->state.get() == &source.state.get(),
                      "Composite source must identify a bound resource");
        const auto producer = source.state.get().GetLastUse();
        const auto& ranges = plan.GetResources()[source.resource].initial.ranges;
        core::Require(source.resource != version.GetResourceIndex() &&
                          composite.output.version.GetResourceIndex() ==
                              version.GetResourceIndex() &&
                          producer && producer->GetValue() == first->publication.point.GetValue() &&
                          ranges.size() == 1 && ranges.front().contentRevision == colorRevision,
                      "Composite did not identify its source and destination");
        auto output = Take(rg::RecordOffscreen(plan, device, imports, callbacks));
        core::Require(!output.GetRecordingError(), "Could not record the output graph");
        std::vector<rg::RecordedReadback> reads;
        std::vector<rg::CaptureReadback> captures;
        const auto submitted = output.Submit(reads, captures);
        const auto point = std::get<rhi::SyncPoint>(submitted);
        first.reset();
        testDevice.Complete(second->publication.point);

        const auto blocked = session->SubmitView({.view = view});
        const auto* pending = std::get_if<SceneSessionError>(&blocked);
        const auto* reason = pending ? std::get_if<SceneError>(&pending->cause) : nullptr;
        core::Require(pending && pending->kind == SceneSessionErrorKind::Retry && reason &&
                          reason->field == "colorSlots" && session->GetState().sequence == 2,
                      "Dropping the CPU lease must not recycle color still sampled by output");
        testDevice.Complete(point);
        std::optional third{Take(session->SubmitView({.view = view}))};
        core::Require(
            third->raster.geometryUploads == 0 && third->color.GetContentRevision() > colorRevision,
            "Completed color slot must be reused while the replacement mesh remains resident");
        const auto scenePoint = third->publication.point;
        third.reset();
        second.reset();
        core::Require(!session->Close().canDestroy, "Close ignored the pending scene point");
        testDevice.Complete(scenePoint);
        core::Require(session->Close().canDestroy && !testDevice.HasBackendViolations(),
                      "Scene view resources did not settle cleanly");
    }

    void CheckLightingValidation(const SceneShaderArtifacts& shaders)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{128, 8});
        auto scene = Take(RenderScene::Create({1, 2, 1, 2}));
        const auto material = Take(scene.CreateMaterial({{1, 1, 1, 1}}));
        const std::array sections{GeometrySection{0, 1, material}};
        const GeometryDesc desc{3, 1, {}, {1, 1, 0}, sections};
        constexpr std::array<glm::vec3, 3> positions{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
        constexpr std::array<uint32_t, 3> indices{0, 1, 2};
        const auto unlit = Take(scene.CreateGeometry(desc, {positions, indices}));
        const auto instance = Take(scene.CreateInstance({unlit}));
        auto session = Take(SceneSession::Create(fixture.GetDevice(), scene, shaders, 1024));
        SceneViewDesc view{.extent = {16, 16}, .directionalLight = SceneDirectionalLight{}};
        const auto reject = [&](std::string_view field, SceneErrorKind kind,
                                std::optional<InstanceId> identity = {})
        {
            const auto before = session->GetState();
            const auto result = session->SubmitView({.view = view});
            const auto* error = std::get_if<SceneSessionError>(&result);
            const auto* cause = error ? std::get_if<SceneError>(&error->cause) : nullptr;
            const auto after = session->GetState();
            core::Require(
                cause && error->kind == SceneSessionErrorKind::InvalidWork && cause->kind == kind &&
                    cause->field == field &&
                    (!identity || (std::get_if<InstanceId>(&cause->object) &&
                                   std::get<InstanceId>(cause->object) == *identity)) &&
                    !after.publishedRevision && after.sequence == 0 &&
                    before.acceptedRevision == after.acceptedRevision &&
                    fixture.GetSubmitAttempts() == 0,
                "Invalid lit view must identify its cause before publishing or enqueueing");
        };
        view.directionalLight->towardLight = {};
        reject("lightDirection", SceneErrorKind::InvalidScene);
        view.directionalLight->towardLight.x = std::numeric_limits<float>::infinity();
        reject("lightDirection", SceneErrorKind::InvalidScene);
        view.directionalLight = SceneDirectionalLight{};
        view.directionalLight->ambient = -0.1f;
        reject("lightIntensity", SceneErrorKind::InvalidScene);
        view.directionalLight->ambient = std::numeric_limits<float>::max();
        view.directionalLight->intensity = std::numeric_limits<float>::max();
        reject("lightIntensity", SceneErrorKind::InvalidScene);
        view.directionalLight = SceneDirectionalLight{};
        reject("geometryNormals", SceneErrorKind::InvalidGeometry, instance);

        constexpr glm::vec3 kNormal(0, 0, 1);
        constexpr std::array normals{kNormal, kNormal, kNormal};
        const auto lit = Take(scene.CreateGeometry(desc, {positions, indices, normals}));
        auto thin = glm::mat4(1);
        thin[2].z = 1e-9f;
        core::Require(!scene.SetInstanceGeometry(instance, lit) &&
                          !scene.SetTransform(instance, thin),
                      "The CPU scene must still accept invertible affine transforms");
        reject("normalMatrix", SceneErrorKind::InvalidTransform, instance);
        core::Require(!scene.SetInstanceGeometry(instance, unlit) &&
                          !scene.SetRasterEnabled(instance, false),
                      "Could not hide the mesh without normals");
        {
            const auto blank = Take(session->SubmitView({.view = view}));
            core::Require(blank.raster.draws == 0, "Hidden unlit geometry cannot block a lit view");
            fixture.Complete(blank.publication.point);
        }
        core::Require(!scene.SetInstanceGeometry(instance, lit) &&
                          !scene.SetRasterEnabled(instance, true) &&
                          !scene.SetTransform(instance, glm::mat4(1)),
                      "Could not fix the rejected instance");
        const auto point = [&]
        {
            const auto frame = Take(session->SubmitView({.view = view}));
            core::Require(frame.raster.draws == 1 && frame.raster.geometryUploads == 1,
                          "A corrected lit view must draw the instance");
            return frame.publication.point;
        }();
        fixture.Complete(point);
        core::Require(!fixture.HasBackendViolations(),
                      "Fake backend reported a lighting violation");
        core::Require(session->Close().canDestroy, "The corrected lit view must settle cleanly");
    }

    void CheckPublishFailureClassification(const SceneShaderArtifacts& shaders)
    {
        rhi::test::TestDevice device{rhi::BindlessDesc{64, 8}};
        auto scene = Take(RenderScene::Create({1, 1, 1, 1}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto session = Take(SceneSession::Create(device.GetDevice(), scene, shaders));
        const auto checkUnpublished = [&]
        {
            const auto state = session->GetState();
            const auto settlement = session->Poll().settlement;
            core::Require(
                !state.publishedRevision && state.sequence == 0 &&
                    !settlement.cancellationPending && !settlement.pendingPoint &&
                    device.GetLastSubmittedValue() == 0 && device.GetSubmitAttempts() == 1,
                "Failed publications must leave no revision, pending cancellation or GPU point");
        };

        device.RejectNextSubmit();
        const auto rejected = session->Publish();
        const auto* rejection = std::get_if<SceneSessionError>(&rejected);
        const auto* submitCause =
            rejection ? std::get_if<rhi::RhiError>(&rejection->cause) : nullptr;
        core::Require(rejection && rejection->kind == SceneSessionErrorKind::Retry && submitCause &&
                          submitCause->kind == rhi::RhiErrorKind::Backend &&
                          submitCause->operation == "fake submit" &&
                          submitCause->message == "not enqueued",
                      "A definitely rejected submission must return Retry with the original cause");
        checkUnpublished();

        core::Require(!scene.SetMaterialColor(material, {0, 1, 0, 1}),
                      "Could not stage the next edit");
        device.FailNextEnd();
        const auto unfinished = session->Publish();
        const auto* failure = std::get_if<SceneSessionError>(&unfinished);
        const auto* endCause = failure ? std::get_if<rhi::RhiError>(&failure->cause) : nullptr;
        core::Require(
            failure && failure->kind == SceneSessionErrorKind::InvalidWork && endCause &&
                endCause->kind == rhi::RhiErrorKind::Backend && endCause->operation == "fake end",
            "A command finalization failure must return InvalidWork with the original cause");
        checkUnpublished();

        core::Require(!scene.SetMaterialColor(material, {0, 0, 1, 1}),
                      "Could not stage the latest edit");
        const auto accepted = session->GetState().acceptedRevision;
        const auto published = Take(session->Publish());
        core::Require(
            published.revision == accepted && published.sequence == 1 &&
                published.uploadCounts[2] == 1 && device.GetSubmitAttempts() == 2,
            "A later publication must upload the latest edit and advance the sequence once");
        device.Complete(published.point);
        core::Require(session->Close().canDestroy && !device.HasBackendViolations(),
                      "The session must close after the successful publication completes");
    }

    void DestroyWithPendingFirstCancellation(const SceneShaderArtifacts& shaders)
    {
        rhi::test::TestDevice device{rhi::BindlessDesc{64, 8}};
        auto scene = Take(RenderScene::Create({1, 1, 1, 1}));
        Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        CancelControl cancel;
        auto session = Take(SceneSession::Create(device.GetDevice(), scene, shaders));
        device.RejectNextSubmit();
        const auto result = session->Publish();
        const auto* error = std::get_if<SceneSessionError>(&result);
        core::Require(
            error && error->kind == SceneSessionErrorKind::CancellationPending &&
                !session->GetState().publishedRevision && cancel.attempts == 1,
            "The first publication must leave a pending cancellation and no published state");
        // The parent checks the assertion on stderr. Exit without an OS crash dialog.
#if defined(_MSC_VER)
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
        std::signal(SIGABRT, [](int) { std::_Exit(1); });
        session.reset();
    }

    void CheckFixedCoverage()
    {
        namespace rg = rendergraph;
        constexpr rg::AccessUse uav{rg::Usage::StructuredUav, rhi::PipelineStage::ComputeShader};
        constexpr rhi::BufferRange range{0, 400};
        for (bool initialize : {false, true})
        {
            rg::Graph graph;
            auto fixed = graph.CreateBuffer(
                "Fixed work", {range.sizeBytes, rhi::MemoryUsage::GpuOnly,
                               rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource});
            if (initialize)
            {
                const auto clear = graph.AddPass("Clear", rg::PassKind::Compute);
                fixed =
                    graph.Write(clear, fixed, uav, range, rg::WriteCoverage::FullOverwrite).version;
            }
            const auto build = graph.AddPass("Build", rg::PassKind::Compute);
            const auto output = initialize ? graph.Write(build, fixed, uav, range,
                                                         rg::WriteCoverage::PartialOrUnknown)
                                           : graph.ReadWrite(build, fixed, uav, range);
            const auto copy = graph.AddPass("Read back", rg::PassKind::Copy);
            static_cast<void>(graph.Read(copy, output.version, {rg::Usage::CopySource}, range));
            const auto failure = std::get<rg::GraphDiagnostic>(graph.Compile());
            core::Require(failure.code == rg::DiagnosticCode::UndefinedRead &&
                              failure.pass == (initialize ? 2u : 0u),
                          "Uninitialized or partially overwritten work was readable");
        }
    }

    enum class CollectionPath
    {
        Retry,
        Poll,
        Close
    };

    struct MapFault
    {
        rhi::RhiErrorKind kind;
        bool failChecks;
    };

    void CheckWorkSettlement(const SceneShaderArtifacts& shaders,
                             std::variant<CollectionPath, MapFault> scenario,
                             std::variant<test::FixedWorkMode, GeometryWorkInspection> mode,
                             const std::filesystem::path& directory = {})
    {
        using core::Require;
        constexpr uint32_t kFaces = 6;
        rhi::test::TestDevice backend{rhi::BindlessDesc{64, 8}};
        auto scene = Take(RenderScene::Create({1, 1, 1, kFaces}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto cube = test::Cube();
        const auto faces = test::Faces(material);
        const auto mesh =
            Take(scene.CreateGeometry({24, 12, glm::vec3(-1), glm::vec3(1), faces},
                                      {cube.positions, cube.triangleIndices, cube.normals}));
        const auto instance = Take(scene.CreateInstance({mesh}));
        const auto* inspection = std::get_if<GeometryWorkInspection>(&mode);
        const bool statistics = inspection && *inspection == GeometryWorkInspection::Statistics;
        const bool detailed = inspection && *inspection == GeometryWorkInspection::Detailed;
        const bool compact =
            inspection || test::ComparesCompact(std::get<test::FixedWorkMode>(mode));
        constexpr test::WorkBudget budget{kFaces, kFaces};
        const uint64_t workBytes = statistics ? test::kStatisticsBytes
                                   : detailed ? budget.ConsumptionBytes()
                                   : compact  ? budget.ComparisonBytes()
                                              : kFaces * test::kItemBytes;
        std::optional<test::FixedWorkFixture> work;
        const std::array probes{SceneProbeRequest{instance, 4}};
        SceneViewRequest request{{.extent = {16, 16}}, probes, true};
        if (inspection)
        {
            request.geometryWork = GeometryWorkRequest{.inspection = *inspection};
        }
        else
        {
            work.emplace(backend.GetDevice(), directory);
        }
        auto session = Take(SceneSession::Create(backend.GetDevice(), scene, shaders, 1024,
                                                 {.maxOutstandingBytes = 2 * workBytes}));
        const auto submit = [&]
        {
            return work ? work->Submit(*session, request, std::get<test::FixedWorkMode>(mode))
                        : session->SubmitView(request);
        };
        const auto submitMixed = [&]
        {
            auto frame = Take(submit());
            Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted &&
                        frame.publication.probeStatus == SceneProbeStatus::Submitted,
                    "Expected both work and probe observations to enter the queue");
            return frame;
        };
        const auto script = [&](const ScenePublishReceipt& receipt, size_t before, bool enabled)
        {
            const test::WorkReadbackIds ids(backend.GetReadbackIds().subspan(before), probes.size(),
                                            compact, {.consume = detailed}, statistics);
            SceneAbi::ProbeResult data{};
            data.valid = 1;
            data.revisionLow = static_cast<uint32_t>(receipt.revision);
            data.serialLow = static_cast<uint32_t>(receipt.sequence);
            data.instanceSlot = instance.GetSlot();
            data.instanceGeneration = instance.GetGeneration();
            data.geometrySlot = mesh.GetSlot();
            data.geometryGeneration = mesh.GetGeneration();
            data.materialSlot = material.GetSlot();
            data.materialGeneration = material.GetGeneration();
            data.flags = enabled ? SceneAbi::kRasterEnabled : 0;
            backend.SetReadbackBytes(ids.firstProbe, core::Bytes(data));
            const uint32_t count = enabled ? kFaces : 0;
            if (!statistics)
            {
                std::array<SceneAbi::WorkItem, kFaces> items{};
                for (uint32_t i = 0; i < count; ++i)
                {
                    items[i] = {instance.GetSlot(), i, instance.GetGeneration(),
                                mesh.GetGeneration()};
                }
                backend.SetReadbackBytes(ids.fixed, core::Bytes(items));
                if (compact)
                {
                    backend.SetReadbackBytes(ids.list, core::Bytes(items));
                }
            }
            if (compact)
            {
                backend.SetReadbackBytes(
                    ids.counts, core::Bytes(SceneAbi::WorkCounts{enabled, enabled, count, 0}));
                backend.SetReadbackBytes(ids.bucket,
                                         core::Bytes(SceneAbi::WorkBucket{count, count, 0, 0}));
                backend.SetReadbackBytes(ids.diagnostics, core::Bytes(SceneAbi::WorkDiagnostics{
                                                              0, 0, data.serialLow, 0}));
            }
            if (detailed)
            {
                std::array<SceneAbi::WorkCheck, kFaces> checks{};
                for (uint32_t i = 0; i < count; ++i)
                {
                    const auto& position = cube.positions[4 * i];
                    checks[i] = {.instanceSlot = instance.GetSlot(),
                                 .instanceGeneration = instance.GetGeneration(),
                                 .sectionIndex = i,
                                 .mapSlot = i,
                                 .geometrySlot = mesh.GetSlot(),
                                 .geometryGeneration = mesh.GetGeneration(),
                                 .materialSlot = material.GetSlot(),
                                 .materialGeneration = material.GetGeneration(),
                                 .firstTriangle = 2 * i,
                                 .triangleCount = 2,
                                 .index0 = 4 * i,
                                 .index1 = 4 * i + 1,
                                 .index2 = 4 * i + 2,
                                 .status = SceneAbi::kWorkSuccess,
                                 .localPosition = {{position.x, position.y, position.z, 1}},
                                 .worldPosition = {{position.x, position.y, position.z, 1}}};
                }
                backend.SetReadbackBytes(ids.checks, core::Bytes(checks));
            }
            return ids;
        };
        const auto first = submitMixed().publication;
        const auto ids = script(first, 0, true);
        const size_t copies = backend.GetReadbackIds().size();
        if (const auto* fault = std::get_if<MapFault>(&scenario))
        {
            backend.FailReadback(fault->failChecks ? ids.checks : ids.firstProbe, fault->kind);
            // Keep a second mixed submission in flight when the first group faults.
            const auto second = submitMixed().publication;
            backend.Complete(first.point);
            const auto failed = session->Poll();
            const auto& diagnostic = failed.settlement.diagnostic;
            Require(diagnostic && diagnostic->kind == SceneSessionErrorKind::Terminal &&
                        std::get<rhi::RhiError>(diagnostic->cause).kind == fault->kind &&
                        failed.geometryWork.empty() &&
                        failed.probes.size() == (fault->failChecks ? 1u : 0u) &&
                        (!fault->failChecks ||
                         (failed.probes.front().publication.sequence == first.sequence &&
                          Take(failed.probes.front().value).material == material)) &&
                        !failed.settlement.probesPending &&
                        !failed.settlement.geometryWorkPending && !failed.settlement.pendingPoint,
                    "A terminal map must preserve only already delivered observations");
            const auto closed = session->Close();
            const auto again = session->Poll();
            Require(closed.status == SceneCloseStatus::Faulted && closed.canDestroy &&
                        again.probes.empty() && again.geometryWork.empty() &&
                        std::get<SceneSessionError>(submit()).kind ==
                            SceneSessionErrorKind::Terminal &&
                        session->GetState().sequence == second.sequence &&
                        backend.GetSubmitAttempts() == 2 && !backend.GetWaitAttempts() &&
                        backend.GetMapAttempts() == (fault->failChecks ? copies : 1u) &&
                        backend.RetainsNativeDevice() ==
                            (fault->kind == rhi::RhiErrorKind::ExecutionUnknown),
                    "Quarantine retried a mixed submission or lost its in-flight ownership");
            session.reset();
            const auto shutdown = std::move(backend.GetDevice()).Shutdown();
            Require(shutdown && shutdown->kind == fault->kind && !backend.HasBackendViolations(),
                    "Fault settlement lost the original error or released in-flight resources");
            return;
        }
        const auto path = std::get<CollectionPath>(scenario);
        const auto& graph =
            *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(first.graphDiagnostics);
        size_t viewReads = 0;
        for (size_t i = 0; i < graph.run.commands.size(); ++i)
        {
            const auto& command = graph.run.commands[i];
            if (command.name != "Build fixed work" && command.name != "Append work" &&
                command.name != "Consume work" && command.name != "Draw geometry section")
            {
                continue;
            }
            const auto bytes = backend.GetRecordedConstantBytes(i);
            SceneAbi::SceneViewConstants view{};
            Require(bytes.size() >= sizeof(view), "Missing frozen view constants");
            std::memcpy(&view, bytes.data(), sizeof(view));
            Require(view.scene.serialLow == first.sequence && view.scene.serialHigh == 0 &&
                        view.scene.revisionLow == first.revision,
                    "Wrong frozen scene root");
            ++viewReads;
        }
        Require(viewReads == kFaces + !statistics + compact + detailed,
                "Unexpected frozen view reader count");

        CancelControl cancel;
        request.view.extent = {32, 32};
        Require(!scene.SetRasterEnabled(instance, false), "Failed to disable the next view");
        backend.RejectNextSubmit();
        const auto attempt = submit();
        Require(std::get<SceneSessionError>(attempt).kind ==
                        SceneSessionErrorKind::CancellationPending &&
                    session->GetState().sequence == first.sequence && cancel.attempts == 1 &&
                    backend.GetLastSubmittedValue() == first.point.GetValue() &&
                    backend.GetReadbackIds().size() == 2 * copies,
                "Cancellation published a view or did not retain a second mixed batch");
        const auto early = session->Poll();
        Require(early.settlement.cancellationPending && early.settlement.geometryWorkPending &&
                    early.settlement.probesPending && early.settlement.pendingPoint &&
                    early.settlement.pendingPoint->GetValue() == first.point.GetValue() &&
                    early.probes.empty() && early.geometryWork.empty() && !backend.GetMapAttempts(),
                "An in-flight observation was mapped or cancellation invented a wait point");
        if (path == CollectionPath::Close)
        {
            const auto closing = session->Close();
            Require(!closing.canDestroy && closing.settlement.pendingPoint &&
                        Take(backend.GetDevice().GetGraphicsQueue().Wait(
                            *closing.settlement.pendingPoint, 0)) == rhi::CompletionStatus::Timeout,
                    "The pending publication must time out before completion");
            const auto timeout = session->Close();
            Require(timeout.status == SceneCloseStatus::Pending && !timeout.canDestroy &&
                        timeout.settlement.cancellationPending &&
                        timeout.settlement.probesPending &&
                        timeout.settlement.geometryWorkPending && timeout.settlement.pendingPoint &&
                        timeout.settlement.pendingPoint->GetValue() == first.point.GetValue() &&
                        !backend.GetMapAttempts(),
                    "Timeout released or mapped pending work");
        }
        backend.Complete(first.point);
        if (path == CollectionPath::Close)
        {
            const auto close = session->Close();
            Require(!close.canDestroy && !close.settlement.pendingPoint &&
                        close.settlement.geometryWorkPending && close.settlement.probesPending &&
                        !backend.GetMapAttempts(),
                    "Close consumed the completed observation");
        }
        else if (path == CollectionPath::Retry)
        {
            Require(std::get<SceneSessionError>(submit()).kind ==
                        SceneSessionErrorKind::CancellationPending,
                    "Retry slipped past cancellation");
        }
        const auto delivered = session->Poll();
        const auto& value = std::get<GeometryWorkData>(delivered.geometryWork.at(0).value);
        Require(delivered.settlement.cancellationPending && !delivered.settlement.pendingPoint &&
                    !delivered.settlement.geometryWorkPending &&
                    !delivered.settlement.probesPending && delivered.probes.size() == 1 &&
                    delivered.geometryWork.size() == 1 &&
                    delivered.probes[0].publication.sequence == first.sequence &&
                    Take(delivered.probes[0].value).material == material &&
                    delivered.geometryWork[0].publication.sequence == first.sequence &&
                    delivered.geometryWork[0].view.extent == rhi::Extent2D{16, 16} &&
                    value.fixed.has_value() == !statistics &&
                    (!value.fixed || value.fixed->at(4).sectionIndex == 4) &&
                    value.statistics.has_value() == compact &&
                    (!compact || (value.statistics->requestedCount == kFaces &&
                                  value.statistics->observedSequence == first.sequence)) &&
                    value.list.has_value() == (compact && !statistics) &&
                    (!value.list || value.list->at(4).sectionIndex == 4) &&
                    value.checks.has_value() == detailed &&
                    (!detailed ||
                     (value.checks->size() == kFaces && value.checks->at(4).sectionIndex == 4 &&
                      value.checks->at(4).status == GeometryWorkStatus::Success &&
                      value.checks->at(4).index0 == 16)) &&
                    backend.GetMapAttempts() == copies,
                "Earlier observations did not survive cancellation");
        cancel.allow = true;
        const auto settled = session->Poll();
        Require(!settled.settlement.cancellationPending && settled.geometryWork.empty() &&
                    settled.probes.empty() && backend.GetMapAttempts() == copies,
                "Cancelled observations reached delivery");
        if (path != CollectionPath::Close)
        {
            const auto before = backend.GetReadbackIds().size();
            const auto retry = submitMixed();
            Require(retry.publication.sequence == first.sequence + 1 && retry.raster.draws == 0 &&
                        retry.publication.revision > first.revision,
                    "Cancellation must preserve the edit and release its reservation");
            script(retry.publication, before, false);
            backend.Complete(retry.publication.point);
            const auto result = session->Poll();
            const auto& workData = std::get<GeometryWorkData>(result.geometryWork.at(0).value);
            Require(result.geometryWork.size() == 1 && result.probes.size() == 1 &&
                        result.probes.front().publication.sequence == retry.publication.sequence &&
                        !Take(result.probes.front().value).IsRasterEnabled() &&
                        result.geometryWork.front().publication.sequence ==
                            retry.publication.sequence &&
                        result.geometryWork.front().view.extent == rhi::Extent2D{32, 32} &&
                        (!compact ||
                         (workData.statistics && !workData.statistics->requestedCount &&
                          workData.statistics->observedSequence == retry.publication.sequence)) &&
                        (!detailed ||
                         (workData.checks && workData.checks->size() == kFaces &&
                          std::ranges::all_of(
                              *workData.checks, [](const auto& check)
                              { return check.status == GeometryWorkStatus::Unwritten; }))) &&
                        !result.settlement.probesPending &&
                        !result.settlement.geometryWorkPending &&
                        backend.GetMapAttempts() == 2 * copies,
                    "The corrected view lost its observations or reused the rejected batch");
        }
        const auto again = session->Poll();
        const auto closed = session->Close();
        Require(again.geometryWork.empty() && again.probes.empty() &&
                    backend.GetMapAttempts() ==
                        (path == CollectionPath::Close ? copies : 2 * copies) &&
                    closed.status == SceneCloseStatus::Closed && closed.canDestroy &&
                    !backend.HasBackendViolations(),
                "Mixed observations were repeated or leaked at close");
    }

    void CheckPoll(const SceneShaderArtifacts& shaders)
    {
        Fixture fixture(shaders);
        auto& session = *fixture.session;
        const auto pending = session.Poll();
        core::Require(pending.settlement.cancellationPending && pending.settlement.probesPending &&
                          pending.probes.empty() && fixture.device.GetMapAttempts() == 0,
                      "Polling alone must retry B and leave A unmapped while A is outstanding");
        fixture.CompleteProbe();
        const auto polled = session.Poll();
        core::Require(
            polled.settlement.cancellationPending && !polled.settlement.pendingPoint &&
                fixture.cancel.attempts == 3,
            "A must complete while B stays held, even without any point left to wait for");
        fixture.CheckReadback(polled);
        fixture.cancel.allow = true;
        const auto settled = session.Poll();
        core::Require(
            !settled.settlement.cancellationPending && settled.probes.empty() &&
                fixture.cancel.attempts == 4 && fixture.device.GetWaitAttempts() == 0,
            "Polling without a new publication must settle B without waiting or mapping again");
        core::Require(session.Close().canDestroy, "A settled session must close");
        fixture.CheckPublication();
    }

    void CheckClose(const SceneShaderArtifacts& shaders)
    {
        Fixture fixture(shaders);
        auto& session = *fixture.session;
        const auto pending = session.Close();
        core::Require(
            pending.status == SceneCloseStatus::Pending && !pending.canDestroy &&
                pending.settlement.cancellationPending && fixture.cancel.attempts == 2,
            "Close must attempt cancellation on the first call and keep the batch on deferral");
        fixture.cancel.allow = true;
        const auto closing = session.Close();
        core::Require(
            closing.status == SceneCloseStatus::Pending && !closing.canDestroy &&
                !closing.settlement.cancellationPending && closing.settlement.pendingPoint &&
                closing.settlement.pendingPoint->GetValue() == fixture.first.point.GetValue() &&
                fixture.cancel.attempts == 3 && fixture.device.GetMapAttempts() == 0 &&
                fixture.device.GetWaitAttempts() == 0,
            "Close retries B by itself and returns only the real point of A");
        fixture.CompleteProbe();
        const auto unread = session.Close();
        core::Require(unread.status == SceneCloseStatus::Pending && !unread.canDestroy &&
                          unread.settlement.probesPending && !unread.settlement.pendingPoint &&
                          fixture.device.GetMapAttempts() == 0,
                      "Close must retain probes until Poll has delivered them");
        fixture.CheckReadback(session.Poll());
        const auto closed = session.Close();
        core::Require(closed.status == SceneCloseStatus::Closed && closed.canDestroy &&
                          session.Close().status == SceneCloseStatus::Closed &&
                          session.Poll().probes.empty() && fixture.cancel.attempts == 3,
                      "Repeated close and poll must leave a closed session settled");
        fixture.CheckPublication();
    }

    void CheckTimeout(const SceneShaderArtifacts& shaders)
    {
        Fixture fixture(shaders);
        auto& session = *fixture.session;
        auto& queue = fixture.device.GetDevice().GetGraphicsQueue();
        const auto closing = session.Close();
        core::Require(closing.settlement.pendingPoint.has_value(),
                      "A must have an actual wait target");
        // The host budget expires while neither the submitted point nor cancellation can finish.
        const bool exitFailed =
            Take(queue.Wait(*closing.settlement.pendingPoint, 0)) == rhi::CompletionStatus::Timeout;
        const auto timeout = session.Close();
        core::Require(exitFailed && timeout.status == SceneCloseStatus::Pending &&
                          !timeout.canDestroy && timeout.settlement.cancellationPending &&
                          timeout.settlement.probesPending && timeout.settlement.pendingPoint &&
                          timeout.settlement.pendingPoint->GetValue() ==
                              fixture.first.point.GetValue() &&
                          fixture.device.GetMapAttempts() == 0 && fixture.cancel.attempts == 3,
                      "An exhausted host wait must keep the same owners, batch, probe and point");
        fixture.CheckPublication();
        fixture.cancel.allow = true;
        fixture.CompleteProbe();
        fixture.CheckReadback(session.Poll());
        core::Require(
            session.Close().canDestroy && exitFailed,
            "Cleanup after timeout may finish without changing the host's failure result");
        fixture.CheckPublication();
    }

    void CheckFault(const SceneShaderArtifacts& shaders, rhi::RhiErrorKind kind)
    {
        Fixture fixture(shaders);
        auto& session = *fixture.session;
        const bool lost = kind == rhi::RhiErrorKind::DeviceLost;
        if (lost)
        {
            fixture.cancel.allow = true;
            fixture.device.FailNextReset(kind);
        }
        else
        {
            fixture.device.FailNextQuery(kind);
            const auto failure = session.Poll();
            core::Require(failure.probes.empty() && failure.settlement.diagnostic &&
                              failure.settlement.diagnostic->kind ==
                                  SceneSessionErrorKind::Terminal,
                          "Completion failure must stop normal Poll and enter fault settlement");
        }

        const auto fault = session.Close();
        const auto& diagnostic = fault.settlement.diagnostic;
        const auto* cause = diagnostic ? std::get_if<rhi::RhiError>(&diagnostic->cause) : nullptr;
        core::Require(
            fault.status == SceneCloseStatus::Faulted && fault.canDestroy &&
                !fault.settlement.cancellationPending && !fault.settlement.probesPending &&
                !fault.settlement.pendingPoint && cause && cause->kind == kind &&
                cause->operation == (lost ? "fake reset" : "fake query"),
            "Fault settlement must release CPU ownership and preserve the original RHI error");
        core::Require(
            session.Poll().probes.empty() && session.Close().status == SceneCloseStatus::Faulted &&
                fixture.cancel.attempts == 2 && fixture.device.GetMapAttempts() == 0 &&
                fixture.device.GetWaitAttempts() == 0 &&
                fixture.device.RetainsNativeDevice() == !lost,
            "Terminal settlement must stop retrying or mapping and retain only unknown work");
        fixture.CheckPublication();
        fixture.session.reset();
        const auto shutdown = std::move(fixture.device.GetDevice()).Shutdown();
        core::Require(shutdown && shutdown->kind == kind && !fixture.device.HasBackendViolations(),
                      "RHI must accept teardown after CPU settlement and return the same fault");
    }

    const SceneGraphDiagnostics& CheckRecordedPoint(const ScenePublishReceipt& receipt,
                                                    const rhi::Queue& queue)
    {
        const auto* snapshot =
            std::get_if<std::shared_ptr<const SceneGraphDiagnostics>>(&receipt.graphDiagnostics);
        core::Require(snapshot && *snapshot,
                      "A requested Scene submission must include graph diagnostics");
        const auto& point = (*snapshot)->run.point;
        core::Require(point && queue.Owns(*point) && queue.Owns(receipt.point) &&
                          point->GetValue() == receipt.point.GetValue(),
                      "The graph run and publication must carry the same submitted queue point");
        return **snapshot;
    }

    void CheckGraphDiagnostics(const SceneShaderArtifacts& shaders)
    {
        namespace rg = rendergraph;
        Fixture fixture(shaders, true);
        auto& session = *fixture.session;
        auto& queue = fixture.device.GetDevice().GetGraphicsQueue();
        const auto& first = CheckRecordedPoint(fixture.first, queue);
        core::Require(Take(queue.Query(*first.run.point)) == rhi::CompletionStatus::Pending,
                      "The recorded point must refer to A even before A completes");
        const auto copy = std::ranges::find(first.graph.passes, "Copy scene probe result",
                                            &rg::PlannedPass::name);
        core::Require(copy != first.graph.passes.end(), "A's plan must include the probe copy");
        const auto copyPass = static_cast<rg::PassIndex>(copy - first.graph.passes.begin());
        core::Require(std::ranges::find(first.run.passes, copyPass) != first.run.passes.end() &&
                          std::ranges::count(first.run.commands, "Clear scene table",
                                             &rg::RecordedCommand::name) == 4 &&
                          std::ranges::count(first.run.commands, "Probe scene",
                                             &rg::RecordedCommand::name) == 1,
                      "A's run must show the recorded copy and dispatches");

        const auto probeBarrier = [&](const rg::PlannedBarrier& barrier)
        {
            return !barrier.beforePass &&
                   barrier.resource == copy->accesses.back().input.resource &&
                   barrier.source ==
                       rhi::AccessScope{rhi::PipelineStage::Copy, rhi::Access::CopyWrite} &&
                   barrier.destination ==
                       rhi::AccessScope{rhi::PipelineStage::Host, rhi::Access::HostRead};
        };
        core::Require(std::ranges::any_of(first.graph.synchronization.barriers, probeBarrier) &&
                          std::ranges::any_of(first.run.barriers, probeBarrier,
                                              &rg::RecordedBarrier::barrier),
                      "A's snapshot and recorded run must carry the actual probe export barrier");

        fixture.CheckPublication();
        fixture.cancel.allow = true;
        fixture.CompleteProbe();
        const auto polled = session.Poll();
        fixture.CheckReadback(polled);
        core::Require(&CheckRecordedPoint(polled.probes.front().publication, queue) == &first,
                      "The deferred probe must retain A's diagnostics");

        const auto skipped = Take(session.Publish());
        core::Require(std::holds_alternative<std::monostate>(skipped.graphDiagnostics),
                      "A publication without a diagnostic request must omit the snapshot");
        const auto later = Take(session.Publish(std::span(&fixture.request, 1), true));
        const auto& latest = CheckRecordedPoint(later, queue);
        core::Require(
            later.point.GetValue() > fixture.first.point.GetValue() &&
                latest.run.commands.size() == 1 &&
                latest.run.commands.front().name == "Probe scene" &&
                first.run.allocations.size() == 1 && latest.run.allocations.size() == 1 &&
                latest.run.allocations.front().allocation ==
                    first.run.allocations.front().allocation,
            "The later no-edit Scene submission must have its own point and reuse A's probe "
            "allocation");
        const auto reuseBarrier = [&](const rg::PlannedBarrier& barrier)
        {
            return barrier.beforePass == latest.run.commands.front().pass &&
                   barrier.resource == latest.run.allocations.front().resource &&
                   barrier.source ==
                       rhi::AccessScope{rhi::PipelineStage::Copy, rhi::Access::CopyRead} &&
                   barrier.destination == rhi::AccessScope{rhi::PipelineStage::ComputeShader,
                                                           rhi::Access::ShaderReadWrite};
        };
        core::Require(
            std::ranges::any_of(latest.graph.synchronization.barriers, reuseBarrier) &&
                std::ranges::any_of(latest.run.barriers, reuseBarrier,
                                    &rg::RecordedBarrier::barrier),
            "The captured plan must show the actual dependency from the pool's prior use");
        fixture.CompleteProbe(later, 8);
        const auto laterReadback = session.Poll();
        core::Require(laterReadback.probes.size() == 1 &&
                          &CheckRecordedPoint(laterReadback.probes.front().publication, queue) ==
                              &latest,
                      "The later probe must retain the newer publication diagnostics");
        core::Require(session.Close().canDestroy,
                      "The diagnosed session must close after completion");
        fixture.session.reset();
        core::Require(first.run.point->GetValue() == fixture.first.point.GetValue() &&
                          !first.run.commands.empty() &&
                          Take(queue.Query(*first.run.point)) == rhi::CompletionStatus::Completed &&
                          !fixture.device.HasBackendViolations(),
                      "A's value snapshot must survive later submissions and session destruction");
    }
}

namespace origo::render::detail
{
    std::optional<rhi::RhiError> SceneGpu::Work::CancelBatch()
    {
        // A quarantined publication must settle through the real RHI fault path.
        if (auto* control = CancelControl::active; control && !m_Gpu.m_Scene.IsPublicationUnknown())
        {
            if (!control->attempts++)
            {
                control->original = &*m_Batch;
            }
            core::Require(control->original == &*m_Batch && m_Batch->HasPendingList(),
                          "Cancellation must keep the same batch and list until settlement");
            if (!control->allow)
            {
                return rhi::RhiError{"fake cancel", "retain this batch for the next attempt"};
            }
            CancelControl::active = nullptr;
        }
        return m_Batch->Cancel();
    }
}

int main(int argc, char** argv)
try
{
    core::Require(argc >= 2 && argc == (std::string_view(argv[1]) == "fixed-work" ? 4 : 3),
                  "usage: render-scene-session poll|close|timeout|fault|diagnostics|"
                  "publish-failure|view-settlement|lighting-validation|geometry-storage|"
                  "destroy-pending|fixed-work|detailed-work <shader directory> "
                  "[test shader directory for fixed-work]");
    const std::string_view test(argv[1]);
    const std::filesystem::path directory(argv[2]);
    const auto clear = Load(directory / "ClearSceneTable.orsc");
    const auto scatter = Load(directory / "ScatterSceneTable.orsc");
    const auto probe = Load(directory / "ProbeScene.orsc");
    const SceneShaderArtifacts shaders{clear, scatter, probe};
    if (test == "poll")
    {
        CheckPoll(shaders);
    }
    else if (test == "close")
    {
        CheckClose(shaders);
    }
    else if (test == "timeout")
    {
        CheckTimeout(shaders);
    }
    else if (test == "diagnostics")
    {
        CheckGraphDiagnostics(shaders);
    }
    else if (test == "publish-failure")
    {
        CheckPublicationDescriptors(shaders);
        CheckPublishFailureClassification(shaders);
    }
    else if (test == "view-settlement" || test == "lighting-validation" ||
             test == "geometry-storage" || test == "fixed-work" || test == "detailed-work")
    {
        const auto geometry = Load(directory / "Geometry.orsc");
        const auto composite = Load(directory / "Composite.orsc");
        const auto clearGeometry = Load(directory / "ClearGeometry.orsc");
        const SceneShaderArtifacts raster{clear,    scatter,   probe,
                                          geometry, composite, clearGeometry};
        if (test == "fixed-work" || test == "detailed-work")
        {
            const auto reset = Load(directory / "ClearCompactWork.orsc");
            const auto append = Load(directory / "AppendWork.orsc");
            const auto finalize = Load(directory / "FinalizeWork.orsc");
            auto programs = raster;
            programs.clearCompactWork = reset;
            programs.appendWork = append;
            programs.finalizeWork = finalize;
            constexpr std::array paths{CollectionPath::Retry, CollectionPath::Poll,
                                       CollectionPath::Close};
            if (test == "fixed-work")
            {
                CheckFixedCoverage();
                test::CheckSceneObservations(programs, argv[3]);
                for (auto path : paths)
                {
                    CheckWorkSettlement(raster, path, test::FixedWorkMode::All, argv[3]);
                    CheckWorkSettlement(programs, path, test::FixedWorkMode::CompareFrustum,
                                        argv[3]);
                    CheckWorkSettlement(programs, path, GeometryWorkInspection::Statistics);
                }
            }
            else
            {
                const auto clearFixed = Load(directory / "ClearFixedWork.orsc");
                const auto buildFixed = Load(directory / "BuildFixedWork.orsc");
                const auto clearChecks = Load(directory / "ClearWorkChecks.orsc");
                const auto consume = Load(directory / "ConsumeWork.orsc");
                programs.clearFixedWork = clearFixed;
                programs.buildFixedWork = buildFixed;
                programs.clearWorkChecks = clearChecks;
                programs.consumeWork = consume;
                test::CheckDetailedBudget(programs);
                test::CheckDetailedObservations(programs);
                for (auto path : paths)
                {
                    CheckWorkSettlement(programs, path, GeometryWorkInspection::Detailed);
                }
                for (auto kind :
                     {rhi::RhiErrorKind::DeviceLost, rhi::RhiErrorKind::ExecutionUnknown})
                {
                    for (bool failChecks : {false, true})
                    {
                        CheckWorkSettlement(programs, MapFault{kind, failChecks},
                                            GeometryWorkInspection::Detailed);
                    }
                }
            }
        }
        else if (test == "geometry-storage")
        {
            CheckStorageLimits(raster);
            CheckDescriptorCapacity(raster);
            CheckPermanentGeometryFailure(raster, false);
            CheckPermanentGeometryFailure(raster, true);
            CheckGeometryRetirement(raster, true);
            CheckGeometryRetirement(raster, false);
        }
        else if (test == "view-settlement")
        {
            CheckViewSettlement(raster);
        }
        else
        {
            CheckLightingValidation(raster);
        }
    }
    else if (test == "destroy-pending")
    {
        DestroyWithPendingFirstCancellation(shaders);
    }
    else
    {
        core::Require(test == "fault", "Unknown scene session test case");
        CheckFault(shaders, rhi::RhiErrorKind::DeviceLost);
        CheckFault(shaders, rhi::RhiErrorKind::ExecutionUnknown);
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
