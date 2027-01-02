#include "Output.h"
#include "Squares.h"

#if defined(SCENE_COLOR_PASS)
#include "ColorPass.h"
#endif

#if defined(SCENE_MESH_COLOR)
#include <MeshPrograms.h>
#include <origo/shader/ShaderContainer.h>
#else
#include <SceneRasterPrograms.h>
#endif
#include <origo/core/BinaryFile.h>
#include <origo/rhi/Instance.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <iostream>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace
{
    using namespace standalone;
    namespace rhi = origo::rhi;

    auto ApplicationDirectory()
    {
        // Maximum extended Windows path including the terminator.
        std::array<wchar_t, 32768> path{};
        const auto length =
            GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        Require(length && length < path.size(), "Cannot locate executable");
        return std::filesystem::path(path.data()).parent_path();
    }

#if !defined(SCENE_MESH_COLOR)
    constexpr auto& kScenePrograms = render::kSceneRasterPrograms;
#endif

    auto ReadProgram(const std::filesystem::path& root, const char* name, const char* expected)
    {
        auto file = origo::core::ReadBinaryFile(root / name);
        Require(!file.index(), std::string("Cannot read scene program ") + name);
        auto bytes = Take(std::move(file));
        std::array<UCHAR, 32> digest{};
        Require(bytes.size() <= ULONG_MAX &&
                    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                               reinterpret_cast<PUCHAR>(bytes.data()),
                               static_cast<ULONG>(bytes.size()), digest.data(),
                               static_cast<ULONG>(digest.size())) == 0,
                "Cannot hash scene program");
        std::string actual;
        for (auto byte : digest)
        {
            actual += std::format("{:02x}", byte);
        }
        Require(actual == expected, std::string("Wrong scene program ") + name);
        std::cout << "program=" << name << " sha256=" << actual << '\n';
#if defined(SCENE_MESH_COLOR)
        namespace shader = origo::shader;
        const auto container = Take(shader::ShaderContainer::Open(bytes));
        constexpr auto kProfile = ORIGO_RHI_HAS_VULKAN ? shader::TargetProfile::VulkanSpirv16
                                                       : shader::TargetProfile::D3d12Sm66;
        constexpr auto kBinding = ORIGO_RHI_HAS_VULKAN ? shader::BindingStrategy::VulkanMutableV1
                                                       : shader::BindingStrategy::D3d12DirectV1;
        bool found = false;
        for (size_t i = 0; i < container.GetEntryCount(); ++i)
        {
            const auto entry = container.GetEntry(i).value();
            if (entry.key.profile == kProfile && entry.key.binding == kBinding)
            {
                found = true;
                std::cout << "entry=" << entry.entryPoint << " stage=" << int(entry.key.stage)
                          << " profile=" << int(kProfile) << " binding=" << int(kBinding)
                          << " file=" << name << '\n';
            }
        }
        Require(found, std::string("Missing target profile or binding in ") + name);
#endif
        return bytes;
    }

    using ProgramFiles = std::array<std::vector<std::byte>, kScenePrograms.size()>;

    ProgramFiles LoadPrograms(const std::filesystem::path& root)
    {
        ProgramFiles files;
        for (size_t i = 0; i < files.size(); ++i)
        {
            const auto& [name, expected] = kScenePrograms[i];
            files[i] = ReadProgram(root, name, expected);
        }
        return files;
    }

    render::SceneShaderArtifacts Artifacts(const ProgramFiles& files)
    {
#if defined(SCENE_MESH_COLOR)
        const auto& [clear, scatter, probe, geometry, composite, reset, compact, append, finalize,
                     clearGroups, expand, draw, visibility, resolve] = files;
        return {clear,
                scatter,
                probe,
                geometry,
                composite,
                reset,
                render::CompactWorkShaders{compact, append, finalize},
                render::SceneMeshShaders{clearGroups, expand, draw, visibility, resolve}};
#else
        const auto& [clear, scatter, probe, geometry, composite, reset] = files;
        return {clear, scatter, probe, geometry, composite, reset};
#endif
    }

#if !defined(SCENE_COLOR_PASS)
    void Draw(rhi::Device& device, render::SceneSession& session, bool observe)
    {
        auto frame = Take(
            session.SubmitView({.view = {.extent = kExtent}, .includeGraphDiagnostics = observe}));
        const auto& pub = frame.publication;
        const auto state = session.GetState();
        Require(pub.sceneId == state.sceneId && pub.sequence == state.sequence &&
                    pub.revision == state.publishedRevision &&
                    pub.revision == state.acceptedRevision,
                "Inconsistent scene publication");
        const auto& raster = frame.raster;
        if (observe)
        {
            const auto* snapshot =
                std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    &pub.graphDiagnostics);
            Require(snapshot && *snapshot, "Missing scene graph");
            const auto& run = (*snapshot)->run;
            Require(run.point && device.GetGraphicsQueue().Owns(*run.point) &&
                        run.point->GetValue() == pub.point.GetValue() &&
                        std::ranges::count_if(run.commands,
                                              [](const auto& command)
                                              {
                                                  return std::holds_alternative<rhi::DrawArguments>(
                                                      command.arguments);
                                              }) == raster.draws,
                    "Scene graph draws or submission disagree");
        }
        else
        {
            Require(std::holds_alternative<std::monostate>(pub.graphDiagnostics),
                    "Unrequested scene graph");
        }
        WriteOutput(device, session, frame);
        const auto& [instances, meshes, materials, mappings] = pub.uploadCounts;
        std::cout << " instances=" << instances << " meshes=" << meshes
                  << " materials=" << materials << " mappings=" << mappings
                  << " tableBytes=" << pub.uploadBytes << " draws=" << raster.draws
                  << " triangles=" << raster.triangles << " uploads=" << raster.geometryUploads
                  << " streams=" << raster.geometryUploadBytes
                  << " sections=" << raster.geometrySectionBytes
                  << " directory=" << raster.geometryDirectoryBytes
                  << " padding=" << raster.geometryPaddingBytes
                  << " clear=" << raster.geometryClearBytes << " diagnostics=" << observe << '\n';
    }

#endif

    void Close(render::SceneSession& session, rhi::Queue& queue)
    {
        const auto deadline = std::chrono::steady_clock::now() + kTimeout;
        for (;;)
        {
            const auto result = session.Close();
            if (result.canDestroy)
            {
                Require(result.status == render::SceneCloseStatus::Closed, "Scene close fault");
                return;
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                StopPending("Scene close pending");
            }
            if (const auto point = result.settlement.pendingPoint)
            {
                constexpr uint64_t kPollIntervalNs = 1'000'000;
                static_cast<void>(queue.Wait(*point, kPollIntervalNs));
            }
            static_cast<void>(session.Poll());
        }
    }

    void Run(rhi::Device& device, bool observe)
    {
        const auto& info = device.GetAdapterInfo();
        std::cout << "adapter=" << info.name;
        if (info.deviceLuid)
        {
            std::cout << " luid=" << rhi::FormatAdapterLuid(*info.deviceLuid);
        }
        if (info.deviceUuid)
        {
            std::cout << " uuid=" << rhi::FormatAdapterUuid(*info.deviceUuid);
        }
        if (info.driver)
        {
            std::cout << " driver=" << info.driver->name << " " << info.driver->info;
        }
        std::cout << '\n';
        for (const auto& detail : info.backendDetails)
        {
            std::cout << detail.key << '=' << detail.value << '\n';
        }
        const auto strategy = device.GetBindlessInfo().value().strategy;
        Require(strategy == rhi::BindlessStrategy::VulkanMutableV1 ||
                    strategy == rhi::BindlessStrategy::D3d12DirectV1,
                "Unexpected device binding strategy");
        std::cout << "binding="
                  << (strategy == rhi::BindlessStrategy::VulkanMutableV1 ? "VulkanMutableV1"
                                                                         : "D3d12DirectV1")
                  << '\n';
        const auto root = ApplicationDirectory();
#if defined(SCENE_MESH_COLOR)
        const auto binding = device.GetBindlessInfo().value();
        Require(binding.meshShader &&
                    strategy == (ORIGO_RHI_HAS_VULKAN ? rhi::BindlessStrategy::VulkanMutableV1
                                                      : rhi::BindlessStrategy::D3d12DirectV1),
                "Mesh not enabled with the requested binding strategy");
        const auto& limits = *binding.meshShader;
        std::cout << "meshEnabled=1 invocations=" << limits.invocations
                  << " vertices=" << limits.outputVertices
                  << " primitives=" << limits.outputPrimitives
                  << " groupCount=" << limits.groupCount[0] << "," << limits.groupCount[1] << ","
                  << limits.groupCount[2] << " total=" << limits.totalGroupCount << '\n';
#endif
        const auto files = LoadPrograms(root / "SceneShaders");
#if defined(SCENE_COLOR_PASS)
        rhi::OwnedGraphicsPipeline pipeline;
#endif
        Squares pair;
        // One directory entry and one aligned mesh with two sections.
        constexpr uint64_t kGeometryBudgetBytes = 4096;
        auto session = Take(render::SceneSession::Create(device, pair.scene, Artifacts(files),
                                                         kGeometryBudgetBytes));
        try
        {
#if defined(SCENE_COLOR_PASS)
            RunColorPass(device, *session, pipeline, root, observe);
#else
            Draw(device, *session, observe);
            Require(!pair.scene.SetTransform(pair.right, Place(4)), "Cannot move Right");
            Draw(device, *session, observe);
            Draw(device, *session, observe);
            Require(!pair.scene.SetMaterialOverride(pair.right, 1, std::nullopt),
                    "Cannot restore the default material");
            Draw(device, *session, observe);
            Require(!pair.scene.SetRasterEnabled(pair.right, false), "Cannot hide Right");
            Draw(device, *session, observe);
#endif
        }
        catch (...)
        {
            Close(*session, device.GetGraphicsQueue());
            throw;
        }
        Close(*session, device.GetGraphicsQueue());
    }
}

#if defined(SCENE_MESH_COLOR)
std::vector<std::byte> standalone::ReadSwapProgram(const std::filesystem::path& root)
{
    return ReadProgram(root / "Project", "SwapChannels.orsc", kSwapDigest);
}
#endif

int main(int argc, char** argv)
try
{
#if defined(SCENE_MESH_COLOR)
    if (argc == 2 && std::string_view(argv[1]) == "--check-programs")
    {
        const auto root = ApplicationDirectory();
        const auto files = LoadPrograms(root / "SceneShaders");
        const auto shaders = Artifacts(files);
        Require(shaders.mesh->Complete() && shaders.work->Complete(), "Incomplete Mesh package");
        static_cast<void>(ReadSwapProgram(root));
        return 0;
    }
#endif
    const bool observe = argc == 3 && std::string_view(argv[2]) == "--diagnostics";
    Require(argc == 2 || observe, "Expected adapter UUID or luid:<hex> [--diagnostics]");
    const auto request = rhi::ParseAdapterRequest(argv[1]);
    Require(request.has_value(), "Invalid adapter");
#if ORIGO_RHI_HAS_D3D12
    constexpr auto kBackend = rhi::BackendKind::D3D12;
#else
    constexpr auto kBackend = rhi::BackendKind::Vulkan;
#endif
    auto instance = Take(rhi::Instance::Create({kBackend}));
    for (const auto& detail : instance.GetBackendDetails())
    {
        std::cout << detail.key << '=' << detail.value << '\n';
    }
    // A small heap for one resident table and a single view at a time.
#if defined(SCENE_MESH_COLOR)
    constexpr rhi::BindlessDesc kBindings{256, 8, true};
#else
    constexpr rhi::BindlessDesc kBindings{256, 8};
#endif
    auto selection =
        rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = kBindings})), request);
#if defined(SCENE_MESH_COLOR)
    if (const auto* uuid = std::get_if<rhi::AdapterUuid>(&*request))
    {
        Require(std::ranges::count_if(selection.candidates, [&](const auto& adapter)
                                      { return adapter.adapter.deviceUuid == *uuid; }) == 1,
                "Missing or ambiguous Mesh adapter");
    }
    Require(selection.attempts.size() == 1 &&
                selection.candidates.at(selection.attempts.front()).meshShader,
            "Requested adapter unavailable or missing Mesh support");
#endif
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "scene", [&](const rhi::AdapterId& id)
        { return instance.CreateDevice(id, {.bindless = kBindings}); }));
    try
    {
        Run(device, observe);
    }
    catch (...)
    {
        if (auto error = std::move(device).Shutdown())
        {
            std::cerr << rhi::FormatError(*error) << '\n';
        }
        throw;
    }
    if (auto error = std::move(device).Shutdown())
    {
        throw std::runtime_error(rhi::FormatError(*error));
    }
    std::cout << "shutdown=ok\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
