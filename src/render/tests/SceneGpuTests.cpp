#include "SceneGpu.h"
#include "consumer/SceneTestSupport.h"

#include <origo/rhi/Device.h>
#include <origo/rhi/Instance.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>

namespace
{
    namespace rg = origo::rendergraph;
    namespace rhi = origo::rhi;
    using namespace origo::render;
    using namespace origo::render::detail;
    using test::Require;

    void Check(const std::optional<rhi::RhiError>& error)
    {
        if (error)
        {
            throw std::runtime_error(error->operation + ": " + error->message);
        }
    }

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        return std::visit(
            [](auto&& value) -> T
            {
                using Value = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<Value, T>)
                {
                    return std::move(value);
                }
                else if constexpr (std::is_same_v<Value, rhi::RhiError>)
                {
                    throw std::runtime_error(value.operation + ": " + value.message);
                }
                else if constexpr (std::is_same_v<Value, rg::GraphDiagnostic>)
                {
                    throw std::runtime_error(std::format("graph diagnostic {}, pass {}",
                                                         static_cast<int>(value.code),
                                                         value.pass.value_or(size_t(-1))));
                }
                else if constexpr (std::is_same_v<Value, SceneError>)
                {
                    throw std::runtime_error(std::format(
                        "{}: {} ({})", value.operation, value.field, static_cast<int>(value.kind)));
                }
                else if constexpr (std::is_same_v<Value, rg::CaptureDiagnostic>)
                {
                    throw std::runtime_error(std::format("capture diagnostic {}, request {}",
                                                         static_cast<int>(value.code),
                                                         value.request));
                }
                else
                {
                    throw std::runtime_error(std::format("scene storage rejected {} entries for {}",
                                                         value.requestedEntries,
                                                         DescribeSceneTable(value.table).name));
                }
            },
            std::move(result));
    }

    void Wait(rhi::Device& device, rhi::SyncPoint point)
    {
        Require(Take(device.GetGraphicsQueue().Wait(point, 5'000'000'000)) ==
                    rhi::CompletionStatus::Completed,
                "Timed out waiting for scene readback");
    }

    std::vector<std::byte> Load(const std::filesystem::path& path)
    {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        const auto size = stream.tellg();
        Require(size > 0, "Missing scene shader artifact " + path.string());
        std::vector<std::byte> bytes(static_cast<size_t>(size));
        stream.seekg(0);
        Require(static_cast<bool>(stream.read(reinterpret_cast<char*>(bytes.data()), size)),
                "Could not load " + path.string());
        return bytes;
    }

    SceneAbi::ProbeResult ReadProbe(rhi::Device& device, const SceneV1& v1, size_t probe)
    {
        const auto& read = v1.readbacks.at(probe);
        // The copied output itself is the authoritative source for this query's result.
        Require(read.buffer == v1.readbackBuffers.at(probe).GetHandle(),
                "Unexpected readback order");
        const auto mapping = Take(device.MapReadback(read.buffer, read.record));
        const auto bytes = mapping.GetBytes();
        SceneAbi::ProbeResult result;
        Require(bytes.size() == sizeof(result), "Incorrect probe readback byte size");
        std::memcpy(&result, bytes.data(), sizeof(result));
        return result;
    }

    void CheckProbe(const SceneAbi::ProbeResult& actual, const SceneAbi::ProbeResult& expected)
    {
        if (std::memcmp(&actual, &expected, sizeof(actual)) != 0)
        {
            const auto a = std::as_bytes(std::span{&actual, 1});
            const auto e = std::as_bytes(std::span{&expected, 1});
            const auto difference = std::ranges::mismatch(a, e);
            throw std::runtime_error(std::format("probe instance {} map base {} revision {} V1 {} "
                                                 "differs at byte {}: actual {} expected {}",
                                                 expected.instanceSlot, expected.materialMapBase,
                                                 expected.revisionLow, expected.serialLow,
                                                 difference.in1 - a.begin(),
                                                 std::to_integer<unsigned>(*difference.in1),
                                                 std::to_integer<unsigned>(*difference.in2)));
        }
    }

    SceneAbi::ProbeResult EmptyProbe(const SceneV1& v1)
    {
        return {.revisionLow = static_cast<uint32_t>(v1.revision),
                .revisionHigh = static_cast<uint32_t>(v1.revision >> 32),
                .serialLow = static_cast<uint32_t>(v1.sequence),
                .serialHigh = static_cast<uint32_t>(v1.sequence >> 32)};
    }

    void Report(std::string_view label, const SceneV1& v1)
    {
        std::cout << std::format("{}: V1={} point={} revision={} clear={} scatter={} "
                                 "uploads=[{},{},{},{}] bytes={} probes={}\n",
                                 label, v1.sequence, v1.point.GetValue(), v1.revision,
                                 v1.clearDispatches, v1.scatterDispatches, v1.uploads[0],
                                 v1.uploads[1], v1.uploads[2], v1.uploads[3], v1.uploadBytes,
                                 v1.readbacks.size());
    }
}

namespace origo::render::detail
{
    struct SceneGpuTestAccess
    {
        static auto CreateCopyable(RenderScene& scene, rhi::Device& device,
                                   const SceneShaderArtifacts& artifacts)
        {
            using enum rhi::BufferUsage;
            return SceneGpu::Create(scene, device, artifacts,
                                    ShaderRead | ShaderReadWrite | CopySource | CopyDestination);
        }

        // Verify every byte of the actual resident tables, including shader ABI padding and
        // the last record of the partial initialization group.
        static void SeedTables(SceneGpu& gpu)
        {
            constexpr auto expected = std::byte{0xa5};
            auto& device = gpu.m_Device;
            rg::Graph graph;
            std::vector<rg::ImportBinding> imports;
            std::vector<rg::PassCallback> callbacks;
            auto versions = gpu.ImportTables(graph, imports);
            struct Buffer
            {
                Buffer(rhi::Device& device, const rhi::BufferDesc& desc)
                    : owned(Take(device.CreateBuffer(desc))), state(owned.GetHandle())
                {
                }
                rhi::OwnedBuffer owned;
                rg::ImportedResource state;
            };
            std::deque<Buffer> buffers;
            const auto import = [&](const rhi::BufferDesc& desc, std::span<const std::byte> bytes)
            {
                auto& buffer = buffers.emplace_back(device, desc);
                if (!bytes.empty())
                {
                    Check(buffer.state.WriteBuffer(device, 0, bytes));
                }
                const auto version = graph.ImportBuffer(desc.debugName, buffer.owned.GetHandle(),
                                                        desc, buffer.state.GetSnapshot());
                rg::AddImportBinding(imports, {version.GetResourceIndex(), buffer.state});
                return version;
            };
            const auto copy = [&](const char* name, rg::BufferVersion source,
                                  rg::BufferVersion dest, rhi::BufferRange range)
            {
                const auto pass = graph.AddPass(name, rg::PassKind::Copy);
                const auto read = graph.Read(pass, source, {rg::Usage::CopySource}, range);
                const auto write = graph.Write(pass, dest, {rg::Usage::CopyDestination}, range,
                                               rg::WriteCoverage::FullOverwrite);
                callbacks.push_back(
                    {pass, rg::CopyCallback{[=](rg::CopyContext& context)
                                            {
                                                static_cast<void>(context.CopyBuffer(
                                                    read, write.token, {0, 0, range.sizeBytes}));
                                            }}});
                return write.version;
            };
            for (size_t i = 0; i < versions.size(); ++i)
            {
                const auto range = gpu.m_Tables[i]->srv.GetRange();
                const std::vector<std::byte> pattern(static_cast<size_t>(range.sizeBytes),
                                                     expected);
                const auto upload = import({range.sizeBytes, rhi::MemoryUsage::Dynamic,
                                            rhi::BufferUsage::CopySource, "Seed pattern"},
                                           pattern);
                versions[i] = copy("Seed resident scene table", upload, versions[i], range);

                const auto host = import({range.sizeBytes, rhi::MemoryUsage::Readback,
                                          rhi::BufferUsage::CopyDestination, "Table readback"},
                                         {});
                graph.Export(copy("Read resident scene table", versions[i], host, range),
                             {rg::Usage::HostRead}, range);
            }
            const auto plan = Take(graph.Compile());
            auto batch = Take(rg::RecordOffscreen(plan, device, imports, callbacks));
            if (const auto error = batch.GetRecordingError())
            {
                Check(batch.Cancel());
                Check(error);
            }
            auto submission = batch.Submit();
            if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&submission))
            {
                Check(batch.Cancel());
                Check(rejected->error);
            }
            if (const auto* fault = std::get_if<rhi::RhiError>(&submission))
            {
                if (fault->kind != rhi::RhiErrorKind::DeviceLost &&
                    fault->kind != rhi::RhiErrorKind::ExecutionUnknown)
                {
                    Check(batch.Cancel());
                }
                Check(*fault);
            }
            const auto& result = std::get<rg::SubmittedGraph>(submission);
            Wait(device, result.point);
            Require(result.readbacks.size() == versions.size(),
                    "Expected a readback for all four tables");
            for (size_t i = 0; i < result.readbacks.size(); ++i)
            {
                const auto& read = result.readbacks[i];
                const auto mapping = Take(device.MapReadback(read.buffer, read.record));
                const auto bytes = mapping.GetBytes();
                const auto name = DescribeSceneTable(kSceneTables[i]).name;
                Require(bytes.size() == gpu.m_Tables[i]->desc.sizeBytes,
                        "Table readback size differs");
                const auto mismatch =
                    std::ranges::find_if(bytes, [](std::byte b) { return b != expected; });
                Require(mismatch == bytes.end(), std::format("Prefill: {} differs at byte {}", name,
                                                             mismatch - bytes.begin()));
                std::cout << std::format("Prefill: {} all {} bytes, entries 0 through 64\n", name,
                                         bytes.size());
            }
        }

        static auto PublishWithClearCapture(SceneGpu& gpu, std::span<const SceneProbeQuery> queries,
                                            rg::CapturePool& pool)
        {
            return gpu.Publish(queries, &pool);
        }
    };
}

namespace
{
    void CheckFirstClear(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        auto scene = Take(RenderScene::Create({65, 65, 65, 65}));
        const auto gpu = Take(SceneGpuTestAccess::CreateCopyable(scene, device, artifacts));
        SceneGpuTestAccess::SeedTables(*gpu);
        const std::array queries{SceneProbeQuery{0, 0}, SceneProbeQuery{64, 0}};
        constexpr std::array sizes{
            65 * sizeof(SceneAbi::InstanceRecord), 65 * sizeof(SceneAbi::GeometryRecord),
            65 * sizeof(SceneAbi::MaterialRecord), 65 * sizeof(SceneAbi::MaterialMapRecord)};
        rg::CapturePool pool(device, {sizes.size(), sizes[0] + sizes[1] + sizes[2] + sizes[3]});
        auto first = Take(SceneGpuTestAccess::PublishWithClearCapture(*gpu, queries, pool));
        Wait(device, first.point);
        Require(first.sequence == 1 && first.revision == 0 && first.clearDispatches == 4 &&
                    first.scatterDispatches == 0 && first.uploadBytes == 0,
                "An empty first V1 must still clear all four tables");
        for (size_t i = 0; i < queries.size(); ++i)
        {
            CheckProbe(ReadProbe(device, first, i), EmptyProbe(first));
        }
        Require(first.clearedTables.size() == sizes.size(), "Expected four cleared table captures");
        for (size_t i = 0; i < sizes.size(); ++i)
        {
            const auto captured = Take(first.clearedTables[i].Read());
            const auto name = DescribeSceneTable(kSceneTables[i]).name;
            Require(captured.bytes.size() == sizes[i], "Cleared table readback size differs");
            const auto mismatch = std::ranges::find_if(captured.bytes, [](std::byte value)
                                                       { return value != std::byte{0}; });
            Require(mismatch == captured.bytes.end(),
                    std::format("Clear: {} differs at byte {}", name,
                                mismatch - captured.bytes.begin()));
            std::cout << std::format("First clear: {} all {} bytes, entries 0 through 64\n", name,
                                     captured.bytes.size());
        }
        Report("Empty first V1", first);
    }

    void CheckIncremental(rhi::Device& device, const SceneShaderArtifacts& artifacts)
    {
        auto scene = Take(RenderScene::Create({2, 2, 3, 4}));
        const auto gpu = Take(SceneGpu::Create(scene, device, artifacts));
        const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        const auto blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
        const std::array quadSections{GeometrySection{0, 1, red}, GeometrySection{1, 1, green}};
        const std::array triangleSections{GeometrySection{0, 1, green}};
        const auto quad = Take(scene.CreateGeometry({.vertexCount = 4,
                                                     .triangleCount = 2,
                                                     .boundsMax = {1, 1, 0},
                                                     .sections = quadSections}));
        static_cast<void>(Take(scene.CreateGeometry({.vertexCount = 3,
                                                     .triangleCount = 1,
                                                     .boundsMax = {2, 1, 0},
                                                     .sections = triangleSections})));
        const auto left = Take(scene.CreateInstance({.geometry = quad}));
        const auto right = Take(scene.CreateInstance({.geometry = quad}));
        Require(!scene.SetMaterialOverride(right, 1, blue),
                "Could not set the right material override");
        const std::array queries{
            SceneProbeQuery{left.GetSlot(), 0}, SceneProbeQuery{left.GetSlot(), 1},
            SceneProbeQuery{right.GetSlot(), 0}, SceneProbeQuery{right.GetSlot(), 1}};
        const auto check = [&](const SceneV1& v1, float x)
        {
            Wait(device, v1.point);
            Require(v1.readbacks.size() == queries.size(),
                    "Expected one output for each probe query");
            const std::array ids{left, left, right, right};
            const std::array materials{red, green, red, blue};
            using Float4 = decltype(SceneAbi::ProbeResult::baseColor);
            const std::array colors{Float4{{1, 0, 0, 1}}, Float4{{0, 1, 0, 1}},
                                    Float4{{1, 0, 0, 1}}, Float4{{0, 0, 1, 1}}};
            for (size_t i = 0; i < queries.size(); ++i)
            {
                const bool isRight = i >= 2;
                auto expected = EmptyProbe(v1);
                expected.valid = 1;
                expected.instanceSlot = ids[i].GetSlot();
                expected.instanceGeneration = ids[i].GetGeneration();
                expected.geometrySlot = quad.GetSlot();
                expected.geometryGeneration = quad.GetGeneration();
                expected.materialSlot = materials[i].GetSlot();
                expected.materialGeneration = materials[i].GetGeneration();
                expected.flags = SceneAbi::kRasterEnabled;
                expected.vertexCount = 4;
                expected.triangleCount = 2;
                expected.sectionCount = 2;
                expected.materialMapBase = isRight ? 2u : 0u;
                expected.baseColor = colors[i];
                expected.boundsMax = {{1, 1, 0, 0}};
                expected.transformedPoint = {{isRight ? x : 1.0f, 2, 3, 1}};
                CheckProbe(ReadProbe(device, v1, i), expected);
            }
        };

        const auto first = Take(gpu->Publish(queries));
        Require(first.sequence == 1 && first.revision == 8 && first.clearDispatches == 4 &&
                    first.scatterDispatches == 4 &&
                    first.uploads == SceneUpdateCounts{2, 2, 3, 4} && first.uploadBytes == 624,
                "Unexpected first V1 upload totals");
        check(first, 1.0f);
        Report("Initial shared scene", first);

        glm::mat4 transform{1.0f};
        transform[3][0] = 5.0f;
        Require(!scene.SetTransform(right, transform), "Could not move the right instance");
        const auto moved = Take(gpu->Publish(queries));
        Require(moved.sequence == 2 && moved.revision == first.revision + 1 &&
                    moved.clearDispatches == 0 && moved.scatterDispatches == 1 &&
                    moved.uploads == SceneUpdateCounts{1, 0, 0, 0} && moved.uploadBytes == 112,
                "Moving only R must upload exactly one 112-byte record");
        check(moved, 6.0f);
        Report("Move right instance (left x=1, right x=6)", moved);

        const auto unchanged = Take(gpu->Publish(queries));
        Require(
            unchanged.sequence == 3 && unchanged.revision == moved.revision &&
                unchanged.clearDispatches == 0 && unchanged.scatterDispatches == 0 &&
                unchanged.uploads == SceneUpdateCounts{} && unchanged.uploadBytes == 0,
            "An unchanged V1 must keep the revision, advance the sequence and upload zero bytes");
        check(unchanged, 6.0f);
        check(first, 1.0f);
        Require(first.readbacks.front().buffer != moved.readbacks.front().buffer &&
                    moved.readbacks.front().buffer != unchanged.readbacks.front().buffer,
                "Each V1 must hold independent readback storage");
        Report("No scene edits (left x=1, right x=6)", unchanged);
    }
}

int wmain(int argc, wchar_t** argv)
try
{
    Require(argc == 3, "usage: render-scene-gpu vulkan|d3d12 <shader directory>");
    const std::wstring_view backend = argv[1];
    Require(backend == L"vulkan" || backend == L"d3d12", "Unknown backend");
    auto instance = Take(rhi::Instance::Create(
        {backend == L"vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    const rhi::BindlessDesc bindless{64, 8};
    auto selection = rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindless})));
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "scene GPU test", [&](const rhi::AdapterId& adapter)
        { return instance.CreateDevice(adapter, {.bindless = bindless}); }));
    const auto& adapter = device.GetAdapterInfo();
    std::cout << (backend == L"vulkan" ? "Vulkan: " : "D3D12: ") << adapter.name << '\n';
    if (adapter.driver)
    {
        std::cout << adapter.driver->name << ' ' << adapter.driver->info << '\n';
    }
    for (const auto& detail : adapter.backendDetails)
    {
        std::cout << detail.label << ": " << detail.value << '\n';
    }

    const std::filesystem::path directory(argv[2]);
    const auto clear = Load(directory / "ClearSceneTable.orsc");
    const auto scatter = Load(directory / "ScatterSceneTable.orsc");
    const auto probe = Load(directory / "ProbeScene.orsc");
    const SceneShaderArtifacts artifacts{clear, scatter, probe};
    CheckFirstClear(device, artifacts);
    CheckIncremental(device, artifacts);
    Check(std::move(device).Shutdown());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
