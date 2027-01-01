#pragma once

#include "Offscreen.h"

#include <SceneRasterPrograms.h>
#include <origo/core/BinaryFile.h>
#include <origo/shader/ShaderContainer.h>
#include <FoundryWorkPrograms.h>

#include <algorithm>
#include <charconv>
#include <format>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace origo::foundry
{
    namespace detail
    {
        template <typename T> T Number(std::string_view text)
        {
            T value{};
            const auto end = text.data() + text.size();
            const auto result = std::from_chars(text.data(), end, value);
            Require(result.ec == std::errc{} && result.ptr == end, "Expected an unsigned integer");
            return value;
        }
    }

    inline Plan ParsePlan(int argc, const char* const* argv)
    {
        Require(argc >= 7, "Expected vulkan|d3d12 adapter case recipe destination mode [options]");
        const std::string_view mode = argv[6];
        Plan plan{argv[3], argv[4], argv[5], mode != "plain", mode == "limited" ? 1u : 8u, true};
        if (plan.IsPressure())
        {
            plan.workGroups = 2;
            if (argc >= 8 && std::string_view(argv[7]) == "--mesh")
            {
                Require((plan.name == "outside" || plan.name == "empty") &&
                            (mode == "plain" || mode == "statistics" || mode == "capture") &&
                            (argc == 8 || argc == 9),
                        "Expected outside or empty with plain|statistics|capture --mesh [C]");
                auto& mesh = plan.mesh.emplace();
                if (argc == 9)
                {
                    mesh.experimentalCapacity = detail::Number<uint32_t>(argv[8]);
                    Require(*mesh.experimentalCapacity <= plan.PressureMaps(),
                            "Mesh capacity exceeds the material map");
                }
                if (plan.observe)
                {
                    plan.workCapacity = mesh.experimentalCapacity.value_or(plan.PressureMaps());
                }
            }
            else
            {
                Require((mode == "plain" && argc == 7) || (mode == "statistics" && argc == 8) ||
                            (mode == "capture" && (argc == 8 || argc == 9)),
                        "Expected plain, statistics C or capture C [pair-budget-bytes]");
                if (plan.observe)
                {
                    plan.workCapacity = detail::Number<uint32_t>(argv[7]);
                    Require(*plan.workCapacity <= plan.PressureMaps(),
                            "Capacity exceeds the material map");
                }
                if (argc == 9)
                {
                    plan.pairBudget = detail::Number<uint64_t>(argv[8]);
                }
            }
            if (mode == "statistics")
            {
                plan.inspection = render::GeometryWorkInspection::Statistics;
            }
        }
        else
        {
            Require(mode == "plain" || mode == "capture" ||
                        (mode == "limited" && plan.name == "bindings"),
                    "Expected plain, capture or limited (bindings only)");
            Require(argc == 7 || (argc == 8 && std::string_view(argv[7]) == "--no-output"),
                    "Unexpected options");
            plan.output = argc == 7;
        }
        return plan;
    }

    inline rhi::BindlessDesc OffscreenBindings(bool mesh)
    {
        // Descriptors for resident tables, two views and their Detailed passes.
        return {512, 8, mesh};
    }

    namespace detail
    {
        using Bytes = std::vector<std::byte>;

        inline std::string Digest(Bytes& bytes)
        {
            std::array<UCHAR, 32> hash{};
            Require(bytes.size() <= ULONG_MAX &&
                        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                                   reinterpret_cast<PUCHAR>(bytes.data()),
                                   static_cast<ULONG>(bytes.size()), hash.data(),
                                   static_cast<ULONG>(hash.size())) == 0,
                    "SHA-256 failed");
            std::string result;
            for (auto value : hash)
            {
                result += std::format("{:02x}", value);
            }
            return result;
        }

        inline rhi::BindlessStrategy CheckBinding(const rhi::Device& device, bool vulkan, bool mesh)
        {
            const auto binding = device.GetBindlessInfo();
            const auto expected = vulkan ? rhi::BindlessStrategy::VulkanMutableV1
                                         : rhi::BindlessStrategy::D3d12DirectV1;
            Require(binding && binding->strategy == expected, "Wrong device binding");
            if (mesh)
            {
                Require(binding->meshShader.has_value(), "Mesh shaders were not enabled");
                const auto& limits = *binding->meshShader;
                std::cout << "meshShader=enabled localX=" << limits.localSize[0]
                          << " invocations=" << limits.invocations
                          << " vertices=" << limits.outputVertices
                          << " primitives=" << limits.outputPrimitives
                          << " outputBytes=" << limits.outputMemoryBytes
                          << " sharedBytes=" << limits.sharedMemoryBytes
                          << " groups=" << limits.groupCount[0] << ',' << limits.groupCount[1]
                          << ',' << limits.groupCount[2] << " total=" << limits.totalGroupCount
                          << '\n';
            }
            return expected;
        }

        inline fs::path ShaderDirectory()
        {
            std::array<wchar_t, 32768> path{};
            const auto length =
                GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            Require(length && length < path.size(), "Cannot locate executable");
            return fs::path(path.data()).parent_path() / "SceneShaders";
        }

        template <typename Execute>
        void WithShaders(const fs::path& root, rhi::BindlessStrategy strategy, bool detailed,
                         bool mesh, Execute execute)
        {
            const bool vk = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            Require(vk || strategy == rhi::BindlessStrategy::D3d12DirectV1, "Unsupported binding");
            const auto profile =
                vk ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66;
            const auto binding = vk ? shader::BindingStrategy::VulkanMutableV1
                                    : shader::BindingStrategy::D3d12DirectV1;
            std::cout << (vk ? "spirv_1_6 VulkanMutableV1" : "sm_6_6 D3d12DirectV1") << '\n';

            const auto load = [&](const auto& programs, size_t count = SIZE_MAX)
            {
                std::array<Bytes, std::tuple_size_v<std::remove_cvref_t<decltype(programs)>>> files;
                for (size_t i = 0; i < std::min(count, files.size()); ++i)
                {
                    auto& bytes = files[i];
                    const auto& program = programs[i];
                    const auto file = root / program.filename;
                    Require(fs::is_regular_file(file), "Missing " + file.string());
                    bytes = Take(core::ReadBinaryFile(file));
                    Require(Digest(bytes) == program.sha256,
                            "Unexpected bytes in " + file.string());
                    const auto container = Take(shader::ShaderContainer::Open(bytes));
                    bool found = false;
                    for (size_t j = 0; j < container.GetEntryCount(); ++j)
                    {
                        const auto entry = container.GetEntry(j).value();
                        if (entry.key.profile == profile)
                        {
                            Require(entry.key.binding == binding, "Wrong program binding");
                            found = true;
                        }
                    }
                    Require(found, "Missing device profile in " + file.string());
                    std::cout << program.filename << " " << program.sha256 << '\n';
                }
                return files;
            };
            const auto [clear, scatter, probe, geometry, composite, clearGeometry] =
                load(render::kSceneRasterPrograms);
            render::SceneShaderArtifacts shaders{clear,    scatter,   probe,
                                                 geometry, composite, clearGeometry};
            if (!detailed && !mesh)
            {
                execute(shaders);
                return;
            }
            // The first three programs generate compact work even without observation.
            constexpr size_t kCompactPrograms = 3;
            const auto [compact, append, finalize, fixed, build, checks, consume] =
                load(kWorkPrograms, detailed ? kWorkPrograms.size() : kCompactPrograms);
            shaders.work = render::CompactWorkShaders{compact, append, finalize};
            if (detailed)
            {
                shaders.work->detailed = render::DetailedWorkShaders{fixed, build, checks, consume};
            }
            if (mesh)
            {
                const auto [clearGroups, expand, draw, visibility, resolve] = load(kMeshPrograms);
                shaders.mesh =
                    render::SceneMeshShaders{clearGroups, expand, draw, visibility, resolve};
                execute(shaders);
                return;
            }
            execute(shaders);
        }
    }

    template <typename Execute>
    void WithDevice(std::string_view backend, std::string_view adapter, bool detailed,
                    Execute execute, bool mesh = false)
    {
        const auto request = rhi::ParseAdapterRequest(adapter);
        Require(request.has_value(), "Specify a device UUID or luid:<hex>");
        Require(backend == "vulkan" || backend == "d3d12", "Unknown backend");
        auto instance = Take(rhi::Instance::Create(
            {backend == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
        for (const auto& detail : instance.GetBackendDetails())
        {
            std::cout << detail.key << '=' << detail.value << '\n';
        }
        const auto bindings = OffscreenBindings(mesh);
        auto candidates = Take(instance.EnumerateAdapters({.bindless = bindings}));
        if (mesh)
        {
            if (const auto* uuid = std::get_if<rhi::AdapterUuid>(&*request))
            {
                Require(std::ranges::count_if(candidates, [&](const auto& candidate)
                                              { return candidate.adapter.deviceUuid == *uuid; }) ==
                            1,
                        "Mesh requires one matching adapter UUID");
            }
            for (auto& candidate : candidates)
            {
                if (!candidate.meshShader)
                {
                    candidate.rejectionReasons.emplace_back("Missing Mesh shader limits");
                }
            }
        }
        auto selection = rhi::SelectAdapters(std::move(candidates), request);
        Require(!mesh || selection.attempts.size() <= 1, "Ambiguous Mesh adapter");
        auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "foundry", [&](const rhi::AdapterId& id)
            { return instance.CreateDevice(id, {.bindless = bindings}); }));
        try
        {
            const auto& info = device.GetAdapterInfo();
            if (mesh)
            {
                const auto& selected = selection.candidates.at(selection.attempts.at(0)).adapter;
                Require(info.deviceUuid == selected.deviceUuid &&
                            info.deviceLuid == selected.deviceLuid,
                        "Created Mesh device does not match the selected adapter");
            }
            std::cout << "adapter=" << info.name
                      << " request=" << rhi::FormatAdapterRequest(*request);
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
            const auto strategy = detail::CheckBinding(device, backend == "vulkan", mesh);
            detail::WithShaders(detail::ShaderDirectory(), strategy, detailed, mesh,
                                [&](const auto& shaders) { execute(device, shaders); });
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
    }
}
