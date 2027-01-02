#include "MeshEvidence.h"

#include "SceneShaderFixture.h"
#include "consumer/GeometryFixture.h"

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace origo::render::test::mesh
{
    Cubes::Cubes()
    {
        constexpr float radius = 0.5f;
        auto data = Cube();
        for (auto& v : data.positions)
        {
            v *= radius;
        }
        const auto faces = Faces(red);
        geometry = Take(scene.CreateGeometry(
            {kCubeVertices, kCubeTriangles, glm::vec3(-radius), glm::vec3(radius), faces},
            {data.positions, data.triangleIndices, data.normals}));
        a = Take(scene.CreateInstance({geometry}));
        const std::array overrides{MaterialOverride{1, green}};
        b = Take(scene.CreateInstance({.geometry = geometry, .materialOverrides = overrides}));
        view.worldToView[3] = {0, -0.26f, -2, 1};
        Place(-0.625f, 0.625f);
    }

    void Cubes::Place(float left, float right)
    {
        // Two distinct, fixed turns about +Y, expressed as 53-bit fractions of one revolution.
        const auto place = [&](InstanceId id, float x, double turn)
        {
            const auto angle = turn * 2.0 * std::numbers::pi / 0x1p53;
            const auto c = static_cast<float>(0.5 * std::cos(angle)),
                       s = static_cast<float>(0.5 * std::sin(angle));
            glm::mat4 transform(1);
            transform[0] = {c, 0, -s, 0};
            transform[1] = {0, 0.5f, 0, 0};
            transform[2] = {s, 0, c, 0};
            transform[3] = {x, 0.26f, 0, 1};
            Require(!scene.SetTransform(id, transform), "Cannot place cube");
        };
        place(a, left, 2688133479351102.0);
        place(b, right, 3435967894806604.0);
    }

    void Save(const fs::path& path, std::span<const std::byte> bytes)
    {
        Require(!fs::exists(path), "Use a fresh run directory");
        std::ofstream out(path, std::ios::binary);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.close();
    }

    void Complete(rhi::Device& device, rhi::SyncPoint point, rhi::test::TestDevice* script)
    {
        if (script)
        {
            script->Complete(point);
        }
        constexpr uint64_t timeoutNs = 10'000'000'000;
        Require(Take(device.GetGraphicsQueue().Wait(point, timeoutNs)) ==
                    rhi::CompletionStatus::Completed,
                "Scene submission did not complete");
    }

    void PublicPath(rhi::test::TestDevice& backend, const SceneShaderArtifacts& shaders)
    {
        Cubes cubes;
        auto& device = backend.GetDevice();
        auto wrong = shaders;
        std::swap(wrong.mesh->visibility, wrong.mesh->resolve);
        Require(std::holds_alternative<SceneSessionError>(
                    SceneSession::Create(device, cubes.scene, wrong, kBytes)),
                "Wrong shader identity accepted");
        auto session = Take(SceneSession::Create(device, cubes.scene, shaders, kBytes, {65536, 1}));
        try
        {
            const auto publication = Take(session->Publish());
            Complete(device, publication.point, &backend);
            static_cast<void>(session->Poll());
            SceneViewRequest q{.view = cubes.view, .includeGraphDiagnostics = true};
            const auto reject = [&](SceneSessionErrorKind expected)
            {
                const auto before = session->GetState();
                const auto failure = std::get<SceneSessionError>(session->SubmitView(q));
                Require(failure.kind == expected && before.sequence == session->GetState().sequence,
                        "Invalid publication advanced");
            };
            bool testedFaults = false;
            const auto tick = [&](uint32_t expected, bool complete = true)
            {
                const auto draws = backend.GetRecordedMeshDraws().size();
                const auto copies = backend.GetRecordedBufferCopyBytes();
                const auto counts = backend.GetObservationCounts();
                const auto before = session->GetState();
                const auto frame = Take(session->SubmitView(q));
                Require(frame.publication.sequence == before.sequence + 1 &&
                            frame.mesh.has_value() == q.mesh.has_value() &&
                            backend.GetRecordedMeshDraws().size() == draws + expected,
                        "Wrong publication or mesh command count");
                const auto capacity = q.mesh ? q.mesh->experimentalCapacity.value_or(12) : 0;
                if (q.mesh)
                {
                    Require(frame.mesh->capacity == capacity &&
                                frame.mesh->frustumCulling == q.mesh->frustumCulling &&
                                frame.mesh->mayTruncate == (capacity < 12) &&
                                frame.mesh->indirectDraws == expected && !frame.raster.draws &&
                                !frame.raster.triangles,
                            "Wrong Mesh receipt");
                }
                else
                {
                    Require(frame.raster.draws == 12 && frame.raster.triangles == 24,
                            "Lost Direct");
                }
                if (q.mesh && !q.geometryWork)
                {
                    const auto after = backend.GetObservationCounts();
                    Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::None &&
                                backend.GetRecordedBufferCopyBytes() == copies &&
                                after.waits == counts.waits && after.maps == counts.maps &&
                                after.submissions == counts.submissions + 1,
                            "Unexpected copy, wait, map or submission");
                }
                if (!q.includeGraphDiagnostics)
                {
                    Require(frame.publication.graphDiagnostics.index() == 0,
                            "Unexpected graph snapshot");
                }
                else if (q.mesh && !q.geometryWork)
                {
                    const auto& d = *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                        frame.publication.graphDiagnostics);
                    Require(d.run.point &&
                                d.run.point->GetValue() == frame.publication.point.GetValue(),
                            "Wrong graph execution");
                    CheckBindings(d, capacity, expected ? 12 : 0);
                    if (!testedFaults)
                    {
                        CheckBindingFaults(d);
                        testedFaults = true;
                    }
                }
                if (complete)
                {
                    Complete(device, frame.publication.point, &backend);
                    static_cast<void>(session->Poll());
                }
                std::cout << "session " << frame.publication.sequence << " capacity=" << capacity
                          << " indirect=" << expected
                          << " diagnostics=" << q.includeGraphDiagnostics
                          << " observation=" << int(frame.geometryWorkStatus) << '\n';
                return frame.geometryWorkStatus;
            };
            q.view.directionalLight.emplace();
            tick(0);
            q.mesh.emplace();
            reject(SceneSessionErrorKind::InvalidWork);
            q.view.directionalLight.reset();
            q.mesh->experimentalCapacity = 13;
            reject(SceneSessionErrorKind::InvalidWork);
            for (uint32_t capacity : {12, 6, 8, 0, 12})
            {
                q.mesh->experimentalCapacity = capacity;
                tick(capacity ? 1 : 0);
            }
            q.mesh->experimentalCapacity.reset();
            q.includeGraphDiagnostics = false;
            tick(1);
            backend.RejectNextSubmit();
            reject(SceneSessionErrorKind::Retry);
            tick(1);
            q.geometryWork.emplace();
            Require(tick(1, false) == GeometryWorkObservationStatus::Submitted,
                    "Missing observation");
            Require(tick(1) == GeometryWorkObservationStatus::BudgetFull,
                    "Missing budget pressure");
            q.geometryWork->inspection = GeometryWorkInspection::Detailed;
            tick(1);
            q.includeGraphDiagnostics = true;
            q.geometryWork.reset();
            q.mesh.reset();
            tick(0);
            Require(session->Close().canDestroy, "Session still busy");
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            if (auto point = session->Close().settlement.pendingPoint)
            {
                backend.Complete(*point);
            }
            static_cast<void>(session->Close());
            throw;
        }
    }

    // Exercise the public entry without extra resource usage or a color pass.
    void CheckSession(rhi::Device& device, const SceneShaderArtifacts& shaders,
                      rhi::test::TestDevice* script)
    {
        Cubes cubes;
        auto session = Take(SceneSession::Create(device, cubes.scene, shaders, kBytes));
        try
        {
            const auto tick = [&](std::optional<uint32_t> capacity, bool diagnostics)
            {
                SceneViewRequest q{.view = cubes.view, .includeGraphDiagnostics = diagnostics};
                if (capacity)
                {
                    q.mesh.emplace().experimentalCapacity = capacity;
                }
                const auto receipt = Take(session->SubmitView(q));
                const auto& pub = receipt.publication;
                Complete(device, pub.point, script);
                Require(receipt.geometryWorkStatus == GeometryWorkObservationStatus::None &&
                            receipt.workCapture.index() == 0 &&
                            receipt.mesh.has_value() == capacity.has_value(),
                        "Unexpected work observation or path switch");
                if (capacity)
                {
                    Require(receipt.mesh->capacity == *capacity &&
                                receipt.mesh->indirectDraws == uint32_t(*capacity != 0) &&
                                !receipt.raster.draws,
                            "Wrong public mesh command");
                }
                else
                {
                    Require(receipt.raster.draws == 12 && receipt.raster.triangles == 24,
                            "Missing public Direct");
                }
                if (diagnostics)
                {
                    const auto& d = *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                        pub.graphDiagnostics);
                    Require(d.run.point.value().GetValue() == pub.point.GetValue(),
                            "Public submission mismatch");
                    CheckBindings(d, capacity.value(), *capacity ? 12 : 0);
                }
                else
                {
                    Require(pub.graphDiagnostics.index() == 0, "Unexpected diagnostics");
                }
                std::cout << "public sequence=" << pub.sequence << " point=" << pub.point.GetValue()
                          << " mesh=" << bool(capacity) << " capacity=" << capacity.value_or(0)
                          << " diagnostics=" << diagnostics << '\n';
                static_cast<void>(session->Poll());
            };
            tick({}, false);
            tick(12, true);
            tick(12, false);
            tick(0, true);
            tick(12, true);
            tick({}, false);
            Require(session->Close().canDestroy, "Public session busy");
        }
        catch (...)
        {
            static_cast<void>(session->Close());
            throw;
        }
    }

    // The runner checks the layer's actual output from this process before allowing work.
    void AwaitValidation(std::string_view phase)
    {
        Require(std::fflush(nullptr) == 0, "Cannot flush validation log");
        std::cout << "validation checkpoint " << phase << std::endl;
        std::string answer;
        Require(std::getline(std::cin, answer) && answer == phase,
                "Missing validation confirmation from mesh_evidence.py");
    }

    std::optional<rhi::AdapterCandidate> ExactAdapter(std::vector<rhi::AdapterCandidate> adapters,
                                                      std::string_view name, std::string_view luid)
    {
        if (luid.empty())
        {
            // Legacy Vulkan invocations can select by unique name.
            const auto match = [&](const auto& entry) { return entry.adapter.name == name; };
            if (std::ranges::count_if(adapters, match) != 1)
            {
                return {};
            }
            return std::move(*std::ranges::find_if(adapters, match));
        }
        // SelectAdapters rejects duplicate LUIDs even when one candidate is unusable.
        const auto id = rhi::ParseAdapterRequest("luid:" + std::string(luid));
        if (!id || std::get<rhi::AdapterLuid>(*id) == rhi::AdapterLuid{})
        {
            return {};
        }
        auto selection = rhi::SelectAdapters(std::move(adapters), id);
        if (selection.attempts.size() != 1)
        {
            return {};
        }
        auto& selected = selection.candidates[selection.attempts.front()];
        if (selected.adapter.name != name)
        {
            return {};
        }
        return std::move(selected);
    }

    void CheckAdapterIdentity()
    {
        rhi::AdapterCandidate first;
        first.adapter.name = "sample";
        first.adapter.deviceLuid = rhi::AdapterLuid{1};
        auto second = first;
        second.adapter.deviceLuid = rhi::AdapterLuid{2};
        const auto key = rhi::FormatAdapterLuid(*second.adapter.deviceLuid);
        const auto chosen = ExactAdapter({first, second}, "sample", key);
        Require(chosen && chosen->adapter.deviceLuid == second.adapter.deviceLuid &&
                    !ExactAdapter({first, second}, "sample", "") &&
                    !ExactAdapter({first}, "sample", key) &&
                    !ExactAdapter({second}, "wrong", key) &&
                    !ExactAdapter({second, second}, "sample", key),
                "Adapter identity matching failed");
        first.adapter.deviceLuid.reset();
        Require(!ExactAdapter({first}, "sample", key), "Missing LUID accepted");
        first.adapter.deviceLuid = second.adapter.deviceLuid;
        first.adapter.name = "other";
        first.rejectionReasons.emplace_back("unavailable");
        Require(!ExactAdapter({first, second}, "sample", key), "Duplicate LUID accepted");
    }

    void Run(const fs::path& programs, const fs::path& probes, const fs::path& output,
             std::string_view name, rhi::BackendKind backend, std::string_view luid)
    {
        SceneShaderFixture fixture(programs);
        const auto shaders =
            fixture.Mesh(fixture.Detailed(fixture.Compact(fixture.Raster(fixture.Metadata()))));
        if (name.empty())
        {
            Require(output.empty() || fs::create_directory(output), "Use a new script directory");
            CheckAdapterIdentity();
            CheckMixedBudget(shaders);
            rhi::test::TestDevice script(kHeap, false, 64 * 1024, kLimits);
            auto& device = script.GetDevice();
            PublicPath(script, shaders);
            CheckGraphFaults(device, shaders);
            Qualify(device, programs, probes, output, &script);
            RunEvidence(device, shaders, probes, output, &script);
            CheckSession(device, shaders, &script);
            const auto marker = MarkerPipeline(device, probes);
            RunEvidence(device, shaders, probes, output.empty() ? output : output / "markers",
                        &script, marker.GetHandle());
            RunMixed(device, shaders, probes, output, &script, marker.GetHandle());
            RunDynamic(device, shaders, probes, output, &script, marker.GetHandle());
            Require(!script.HasBackendViolations(), "Scripted device lifetime violation");
            return;
        }
        Require(fs::create_directory(output), "Use a new output directory");
        const bool vulkan = backend == rhi::BackendKind::Vulkan;
        auto instance = Take(rhi::Instance::Create({backend}));
        Require(instance.GetBackendKind() == backend, "Wrong backend");
        if (!vulkan)
        {
            const auto& details = instance.GetBackendDetails();
            const auto detailValue = [&](std::string_view key) -> const std::string&
            {
                const auto it = std::ranges::find(details, key, &rhi::BackendDetail::key);
                Require(it != details.end(), "Missing D3D12 runtime detail");
                return it->value;
            };
            const auto& requested = detailValue("requestedSdkVersion");
            const auto& loaded = detailValue("sdkVersion");
            Require(requested != "none" && requested == loaded, "D3D12 SDK version mismatch");
            std::cout << "D3D12 sdk=" << requested << " loaded=" << loaded
                      << " core=" << detailValue("corePath") << '\n';
        }
        const auto choice =
            ExactAdapter(Take(instance.EnumerateAdapters({.bindless = kHeap})), name, luid);
        Require(choice.has_value(), "Missing or ambiguous adapter identity");
        const auto& selected = *choice;
        if (!luid.empty())
        {
            Require(selected.adapter.deviceLuid &&
                        rhi::FormatAdapterLuid(*selected.adapter.deviceLuid) == luid,
                    "Requested adapter LUID mismatch");
            std::cout << "selected luid=" << luid << '\n';
        }
        Require(selected.rejectionReasons.empty() && selected.meshShader &&
                    !detail::CheckMeshShader(*selected.meshShader),
                "Adapter lacks requested Mesh limits");
        auto device = Take(instance.CreateDevice(selected.id, {.bindless = kHeap}));
        const auto& adapter = device.GetAdapterInfo();
        const auto info = device.GetBindlessInfo().value();
        Require(adapter.name == name &&
                    (vulkan ? adapter.deviceUuid.has_value() : adapter.deviceLuid.has_value()) &&
                    adapter.deviceUuid == selected.adapter.deviceUuid &&
                    adapter.deviceLuid == selected.adapter.deviceLuid && info.meshShader &&
                    !detail::CheckMeshShader(*info.meshShader) &&
                    info.strategy == (vulkan ? rhi::BindlessStrategy::VulkanMutableV1
                                             : rhi::BindlessStrategy::D3d12DirectV1),
                "Wrong device, strategy or enabled limits");
        std::cout << (vulkan ? "" : "D3D12 adapter=") << adapter.name;
        if (vulkan)
        {
            std::cout << " uuid=" << rhi::FormatAdapterUuid(*adapter.deviceUuid);
        }
        std::cout << '\n';
        if (adapter.deviceLuid)
        {
            std::cout << "luid=" << rhi::FormatAdapterLuid(*adapter.deviceLuid) << '\n';
        }
        const auto& m = *info.meshShader;
        std::cout << std::format("{} resources={} samplers={} storageBytes={} "
                                 "storageAlignment={} constantsBytes={} constantAlignment={}\n",
                                 vulkan ? "VulkanMutableV1" : "D3d12DirectV1",
                                 info.resourceCapacity, info.samplerCapacity,
                                 info.maxStorageRangeBytes, info.storageOffsetAlignmentBytes,
                                 info.maxConstantRangeBytes, info.constantOffsetAlignmentBytes);
        std::cout << std::format("local={},{},{} invocations={} vertices={} primitives={} "
                                 "output={} shared={} grid={},{},{} total={}\n",
                                 m.localSize[0], m.localSize[1], m.localSize[2], m.invocations,
                                 m.outputVertices, m.outputPrimitives, m.outputMemoryBytes,
                                 m.sharedMemoryBytes, m.groupCount[0], m.groupCount[1],
                                 m.groupCount[2], m.totalGroupCount);
        // Load and validate the production programs before submitting even a probe.
        {
            Cubes cubes;
            auto gpu = Take(detail::SceneGpu::Create(cubes.scene, device, shaders, kBytes));
            Require(gpu->HasMeshPrograms() && !gpu->Close(),
                    "Failed to qualify production pipelines");
        }
        const auto marker = MarkerPipeline(device, probes);
        AwaitValidation("device");
        Qualify(device, programs, probes, output, nullptr);
        AwaitValidation("probes");
        RunEvidence(device, shaders, probes, output, nullptr);
        CheckSession(device, shaders, nullptr);
        RunEvidence(device, shaders, probes, output / "markers", nullptr, marker.GetHandle());
        RunMixed(device, shaders, probes, output, nullptr, marker.GetHandle());
        RunDynamic(device, shaders, probes, output, nullptr, marker.GetHandle());
    }
}

int main(int argc, char** argv)
try
{
    std::cout << std::unitbuf;
    const bool d3d = argc == 7 && std::string_view(argv[1]) == "d3d12";
    const bool vulkan = (argc == 6 || argc == 7) && std::string_view(argv[1]) == "vulkan";
    const bool gpu = (d3d || vulkan) && *argv[5] && (argc == 6 || *argv[6]);
    origo::core::Require(
        gpu || ((argc == 4 || (argc == 5 && *argv[4])) && std::string_view(argv[1]) == "scripted"),
        "Expected scripted <programs> <probes> [graphs] or vulkan|d3d12 <programs> <probes> "
        "<output> <adapter> <luid required for d3d12>");
    origo::render::test::mesh::Run(argv[2], argv[3], argc >= 5 ? argv[4] : "", gpu ? argv[5] : "",
                                   d3d ? origo::rhi::BackendKind::D3D12
                                       : origo::rhi::BackendKind::Vulkan,
                                   argc == 7 ? argv[6] : "");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
