#include "Storm.h"

#include <origo/core/BinaryFile.h>
#include <SceneRasterPrograms.h>
#include <FoundryWorkPrograms.h>
#include <ImGuiProgram.h>

#include <algorithm>
#include <array>
#include <format>
#include <thread>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace origo::foundry
{
    std::string Digest(std::span<std::byte> bytes)
    {
        std::array<unsigned char, 32> hash{};
        Require(bytes.size() <= ULONG_MAX &&
                    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                               reinterpret_cast<PUCHAR>(bytes.data()),
                               static_cast<ULONG>(bytes.size()), hash.data(),
                               static_cast<ULONG>(hash.size())) == 0,
                "SHA-256 failed");
        std::string actual;
        for (auto byte : hash)
        {
            actual += std::format("{:02x}", byte);
        }
        return actual;
    }

    namespace
    {
        using Bytes = std::vector<std::byte>;

        void Verify(Bytes& bytes, const char* expected)
        {
            Require(Digest(bytes) == expected, "Unexpected deployed program digest");
        }

        template <typename Owner, typename Body>
        void Use(Owner& owner, app::RunResult& result, Body body)
        {
            std::exception_ptr failed;
            try
            {
                body();
            }
            catch (...)
            {
                failed = std::current_exception();
            }
            if (auto error = std::move(owner).Shutdown())
            {
                result.cleanupFailed = true;
                result.error = rhi::FormatError(*error);
                std::cerr << "Storm shutdown failed " << result.error << std::endl;
            }
            if (failed)
                std::rethrow_exception(failed);
            Require(!result.cleanupFailed, "Storm shutdown failed");
        }
    }

    void RunSession(Storm& storm, rhi::Device& device, const fs::path& root, app::RunResult& result,
                    const std::function<void(render::SceneSession&)>& body)
    {
        result.stage = "programs";
        const auto load = [&](const auto& programs)
        {
            std::array<Bytes, std::tuple_size_v<std::remove_cvref_t<decltype(programs)>>> bytes;
            for (size_t i = 0; i < programs.size(); ++i)
            {
                const auto source = root / "SceneShaders" / programs[i].filename;
                Require(fs::is_regular_file(source), "Missing " + source.string());
                bytes[i] = Check(core::ReadBinaryFile(source));
                Verify(bytes[i], programs[i].sha256);
            }
            return bytes;
        };
        auto [clear, scatter, probe, geometry, composite, clearGeometry] =
            load(render::kSceneRasterPrograms);
        auto [compact, append, finalize, fixed, build, checks, consume] = load(kWorkPrograms);
        render::SceneShaderArtifacts programs{
            clear,
            scatter,
            probe,
            geometry,
            composite,
            clearGeometry,
            render::CompactWorkShaders{compact, append, finalize,
                                       render::DetailedWorkShaders{fixed, build, checks, consume}}};
        std::array<Bytes, kMeshPrograms.size()> mesh;
        if (storm.options.mesh)
        {
            mesh = load(kMeshPrograms);
            programs.mesh = render::SceneMeshShaders{mesh[0], mesh[1], mesh[2], mesh[3], mesh[4]};
            for (const auto& program : kMeshPrograms)
                std::cout << program.filename << " sha256=" << program.sha256 << '\n';
        }
        result.stage = "scene";
        constexpr uint64_t kGeometryBytes = 8 * 1024 * 1024;
        constexpr uint64_t kInspectionBytes = 64 * 1024 * 1024;
        auto session =
            Check(render::SceneSession::Create(device, storm.stage->scene, programs, kGeometryBytes,
                                               {storm.study      ? storm.options.budget
                                                : storm.pressure ? storm.pressure->budget
                                                                 : kInspectionBytes,
                                                2}));
        std::exception_ptr failed;
        try
        {
            body(*session);
        }
        catch (...)
        {
            failed = std::current_exception();
        }
        // Drain even when the host failed after a successful scene submission.
        const auto deadline = Clock::now() + std::chrono::seconds(15);
        for (;;)
        {
            try
            {
                storm.Collect(*session, true);
            }
            catch (...)
            {
                if (!failed)
                    failed = std::current_exception();
            }
            const auto closed = session->Close();
            if (closed.canDestroy)
            {
                if (closed.status != render::SceneCloseStatus::Closed)
                    result.cleanupFailed = true;
                break;
            }
            if (Clock::now() > deadline)
            {
                std::cerr << "Storm session did not settle" << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
            std::this_thread::yield();
        }
        if (failed)
            std::rethrow_exception(failed);
        Require(!result.cleanupFailed, "Scene close fault");
    }

    void Storm::Seal(bool cancelled)
    {
        if (study && !cancelled)
            study->Seal(*this);
        if (!options.output.empty())
        {
            if (live && State().tick)
            {
                SavePrefix(options.output / "recording.txt");
            }
            Log({{"closed", true},
                 {"status", cancelled ? "cancelled" : "complete"},
                 {"sequence", sequence},
                 {"tick", State().tick},
                 {"discardedSeconds", discarded}});
            journal.close();
            checkpoints.close();
        }
    }

    app::RunResult Run(int argc, const char* const* argv)
    {
        app::RunResult result;
        try
        {
            Launch launch;
            bool budgetSet = false;
            auto backend =
                ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
            std::optional<rhi::AdapterRequest> adapter;
            for (int i = 1; i < argc; ++i)
            {
                const std::string_view key = argv[i];
                const auto value = [&]()
                {
                    Require(++i < argc, "Missing argument");
                    return argv[i];
                };
                if (key == "--backend")
                {
                    const std::string_view api = value();
                    Require(api == "vulkan" || api == "d3d12", "Expected vulkan or d3d12");
                    backend = api == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
                }
                else if (key == "--adapter")
                {
                    adapter = rhi::ParseAdapterRequest(value());
                    Require(adapter.has_value(), "Invalid adapter");
                }
                else if (key == "--window-diagnostics")
                    launch.diagnostics = true;
                else if (key == "--pressure")
                {
                    launch.pressure = true;
                }
                else if (key == "--frustum")
                {
                    launch.frustum = true;
                }
                else if (key == "--constant-work")
                    launch.study = true;
                else if (key == "--rain")
                    launch.rain = true;
                else if (key == "--allow-gap")
                    launch.allowGap = true;
                else if (key == "--collect-after-removal")
                    launch.afterRemoval = true;
                else if (key == "--share-bookmark")
                    launch.share = true;
                else if (key == "--restricted")
                    launch.restricted = true;
                else if (key == "--capacity")
                {
                    const std::string_view capacity = value();
                    Require(capacity == "6" || capacity == "12", "Expected C=6 or 12");
                    launch.capacity = capacity == "6" ? 6 : 12;
                }
                else if (key == "--work-budget")
                {
                    const std::string_view amount = value();
                    Require(amount == "1824" || amount == "3168", "Expected 1824 or 3168 bytes");
                    launch.budget = amount == "1824" ? kPairBudget : kFullBudget;
                    budgetSet = true;
                }
                else if (key == "--paused")
                    launch.paused = true;
                else if (key == "--mesh")
                    launch.mesh = true;
                else if (key == "--offscreen")
                    launch.offscreen = true;
                else if (key == "--no-work")
                    launch.observe = false;
                else if (key == "--exit-at-end")
                    launch.exitAtEnd = true;
                else if (key == "--hide-controls")
                    launch.hideControls = true;
                else if (key == "--replay")
                    launch.replay = value();
                else if (key == "--out")
                    launch.output = value();
                else
                    throw std::runtime_error("Unknown Geometry Storm argument");
            }
            if (budgetSet && !launch.study)
                launch.pressure = true;
            Require(launch.study ||
                        !(launch.rain || launch.share || launch.allowGap || launch.afterRemoval ||
                          launch.restricted || launch.capacity != 6),
                    "Investigation options require --constant-work");
            Require(!launch.study || !(launch.pressure || launch.frustum), "Choose one experiment");
            Require(!launch.exitAtEnd || launch.study || !launch.replay.empty(),
                    "--exit-at-end needs a plan");
            Require(!launch.hideControls || (launch.exitAtEnd && !launch.study && !launch.paused),
                    "--hide-controls needs an automatic Storm replay");
            Require(!(launch.pressure && launch.frustum), "Choose one experiment");
            Require(!(launch.pressure || launch.frustum) || launch.replay.empty(),
                    "Replay owns its Work plan");
            Require(!launch.mesh || adapter, "Mesh requires a UUID or LUID");
            if (launch.offscreen)
            {
                Require(!launch.replay.empty() && !launch.output.empty() && !launch.paused,
                        "Offscreen needs automatic pressure replay and a new --out directory");
                launch.exitAtEnd = launch.hideControls = true;
            }
            result.stage = "programs";
            std::array<wchar_t, 32768> path{};
            const auto size =
                GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            Require(size && size < path.size(), "Missing executable directory");
            const auto root = fs::path(path.data()).parent_path();
            std::optional<Storm> current(std::in_place, launch);
            result.stage = "device";
            result.backend = backend == rhi::BackendKind::Vulkan ? "Vulkan" : "D3D12";
            std::optional<app::Window> window;
            if (!launch.offscreen)
                window.emplace(
                    app::WindowDesc{L"OrigoGeometryFoundry",
                                    L"Geometry Storm",
                                    {current->study ? 720u : 1024u, current->study ? 720u : 640u},
                                    launch.diagnostics});
            try
            {
                auto instance = Check(rhi::Instance::Create({backend, !launch.offscreen}));
                std::optional<rhi::Surface> surface;
                if (window)
                    surface.emplace(Check(window->CreateSurface(instance)));
                auto* presentation = surface ? &*surface : nullptr;
                const rhi::BindlessDesc bindings{1024, 16, launch.mesh};
                auto candidates = Check(instance.EnumerateAdapters({presentation, bindings}));
                if (launch.mesh)
                {
                    const auto matches = [&](const auto& candidate)
                    {
                        if (const auto* uuid = std::get_if<rhi::AdapterUuid>(&*adapter))
                            return candidate.adapter.deviceUuid == *uuid;
                        return candidate.adapter.deviceLuid == std::get<rhi::AdapterLuid>(*adapter);
                    };
                    Require(std::ranges::count_if(candidates, matches) == 1,
                            "Expected one Mesh adapter");
                    for (auto& candidate : candidates)
                        if (!candidate.meshShader)
                            candidate.rejectionReasons.emplace_back("Missing Mesh shader limits");
                }
                auto selection = rhi::SelectAdapters(std::move(candidates), adapter);
                Require(!launch.mesh || selection.attempts.size() == 1,
                        "Mesh adapter is unavailable");
                auto device = Check(rhi::CreateOnSelectedAdapter<rhi::Device>(
                    selection, "Geometry Storm",
                    [&](const rhi::AdapterId& id)
                    {
                        return instance.CreateDevice(
                            id, {.presentation = presentation, .bindless = bindings});
                    }));
                Use(device, result,
                    [&]
                    {
                        const auto& info = device.GetAdapterInfo();
                        if (launch.mesh)
                        {
                            const auto& selected =
                                selection.candidates.at(selection.attempts.front()).adapter;
                            const auto enabled = device.GetBindlessInfo();
                            Require(selected.deviceUuid == info.deviceUuid &&
                                        selected.deviceLuid == info.deviceLuid && enabled &&
                                        enabled->resourceCapacity == bindings.resourceCapacity &&
                                        enabled->samplerCapacity == bindings.samplerCapacity &&
                                        enabled->strategy ==
                                            (backend == rhi::BackendKind::Vulkan
                                                 ? rhi::BindlessStrategy::VulkanMutableV1
                                                 : rhi::BindlessStrategy::D3d12DirectV1) &&
                                        enabled->meshShader,
                                    "Mesh device identity or enablement mismatch");
                            const auto& limits = *enabled->meshShader;
                            std::cout << "Mesh local=" << limits.localSize[0] << ","
                                      << limits.localSize[1] << "," << limits.localSize[2]
                                      << " invocations=" << limits.invocations
                                      << " vertices=" << limits.outputVertices
                                      << " primitives=" << limits.outputPrimitives
                                      << " outputBytes=" << limits.outputMemoryBytes
                                      << " sharedBytes=" << limits.sharedMemoryBytes
                                      << " groups=" << limits.groupCount[0] << ","
                                      << limits.groupCount[1] << "," << limits.groupCount[2]
                                      << " total=" << limits.totalGroupCount << '\n';
                            std::cout << "Mesh enabled resources=" << enabled->resourceCapacity
                                      << " samplers=" << enabled->samplerCapacity << '\n';
                        }
                        result.adapter = info.name;
                        std::cout << "Storm run=" << current->run
                                  << " thread=" << GetCurrentThreadId()
                                  << " backend=" << result.backend << " adapter=" << info.name;
                        if (info.deviceUuid)
                            std::cout << " uuid=" << rhi::FormatAdapterUuid(*info.deviceUuid);
                        if (info.deviceLuid)
                            std::cout << " luid=" << rhi::FormatAdapterLuid(*info.deviceLuid);
                        if (info.driver)
                            std::cout << " driver=" << info.driver->name << ' '
                                      << info.driver->info;
                        std::cout << std::endl;
                        for (const auto& item : instance.GetBackendDetails())
                            std::cout << item.label << ": " << item.value << '\n';
                        for (const auto& item : info.backendDetails)
                            std::cout << item.label << ": " << item.value << '\n';
                        if (!window)
                        {
                            RunSession(*current, device, root, result,
                                       [&](auto& session)
                                       {
                                           result.stage = "offscreen";
                                           current->ReplayPressure(device, session);
                                       });
                            return;
                        }
                        const auto extent = window->GetClientExtent();
                        auto chain = Check(rhi::Swapchain::Create(
                            device, device.GetGraphicsQueue(), *surface,
                            {{extent.width, extent.height}, rhi::PresentMode::Fifo}));
                        Use(chain, result,
                            [&]
                            {
                                for (;;)
                                {
                                    auto overlay =
                                        app::ReadImGuiShader(root / app::kImGuiProgram, "Storm");
                                    Verify(overlay, app::kImGuiSha256);
                                    app::ImGuiSession ui(device, overlay);
                                    ui.UploadFont();
                                    RunSession(
                                        *current, device, root, result,
                                        [&](auto& session)
                                        {
                                            result.stage = "window";
                                            window->Show();
                                            if (current->study)
                                                current->study->backend =
                                                    result.backend == "Vulkan" ? "vulkan" : "d3d12";
                                            current->Draw(*window, device, chain, ui, session);
                                        });
                                    if (!current->next)
                                    {
                                        break;
                                    }
                                    auto next = *current->next;
                                    current->Seal(false);
                                    current.emplace(next);
                                    std::cout << (current->study     ? "Constant work"
                                                  : current->frustum ? "Frustum"
                                                                     : "Pressure")
                                              << " run=" << current->run << std::endl;
                                }
                            });
                    });
            }
            catch (...)
            {
                result.threadQuit = window && window->HasThreadQuit();
                throw;
            }
            result.threadQuit = window && window->HasThreadQuit();
            std::cout << "Storm shutdown run=" << current->run
                      << " device=closed tick=" << current->State().tick
                      << " sequence=" << current->sequence << " collected=" << current->workSequence
                      << std::endl;
            // Closing the device settles submitted work, even for an incomplete replay.
            result.cancelled = current->replay && !current->end;
            if (result.cancelled)
            {
                std::cout << "Storm replay cancelled after " << current->sequence << " of "
                          << current->planned << std::endl;
            }
            result.stage = "save";
            current->Seal(result.cancelled);
            result.stage = result.cancelled ? "cancelled" : "complete";
            result.exitCode = result.cancelled ? 130 : 0;
        }
        catch (const std::exception& error)
        {
            result.error = error.what();
            std::cerr << "Storm " << result.stage << " failed: " << error.what() << std::endl;
        }
        return result;
    }
}
