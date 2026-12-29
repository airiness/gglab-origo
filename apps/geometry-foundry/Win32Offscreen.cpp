#include "Offscreen.h"

#include <SceneRasterPrograms.h>
#include <origo/core/BinaryFile.h>
#include <origo/shader/ShaderContainer.h>
#if ORIGO_FOUNDRY_CAPTURE
#include <FoundryWorkPrograms.h>
#endif

#include <charconv>
#include <format>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace origo::foundry
{
    namespace
    {
        template <typename T> T Number(std::string_view text)
        {
            T value{};
            const auto end = text.data() + text.size();
            const auto result = std::from_chars(text.data(), end, value);
            Require(result.ec == std::errc{} && result.ptr == end, "Expected an unsigned integer");
            return value;
        }

        using Bytes = std::vector<std::byte>;

        std::string Digest(Bytes& bytes)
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

        void Run(const Plan& plan, rhi::Device& device)
        {
            std::array<wchar_t, 32768> path{};
            const auto length =
                GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            Require(length && length < path.size(), "Cannot locate executable");
            const auto root = fs::path(path.data()).parent_path() / "SceneShaders";
            const auto strategy = device.GetBindlessInfo().value().strategy;
            const bool vk = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            Require(vk || strategy == rhi::BindlessStrategy::D3d12DirectV1, "Unsupported binding");
            const auto profile =
                vk ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66;
            const auto binding = vk ? shader::BindingStrategy::VulkanMutableV1
                                    : shader::BindingStrategy::D3d12DirectV1;
            std::cout << (vk ? "spirv_1_6 VulkanMutableV1" : "sm_6_6 D3d12DirectV1") << '\n';

            const auto load = [&](const auto& programs)
            {
                std::array<Bytes, std::tuple_size_v<std::remove_cvref_t<decltype(programs)>>> files;
                for (size_t i = 0; i < files.size(); ++i)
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
#if ORIGO_FOUNDRY_CAPTURE
            if (plan.observe)
            {
                const auto [compact, append, finalize, fixed, build, checks, consume] =
                    load(kWorkPrograms);
                shaders.work = render::CompactWorkShaders{
                    compact, append, finalize,
                    render::DetailedWorkShaders{fixed, build, checks, consume}};
                ReplayOffscreen(plan, device, shaders);
                return;
            }
#else
            Require(!plan.observe, "Capture components were disabled");
#endif
            ReplayOffscreen(plan, device, shaders);
        }
    }
}

int main(int argc, char** argv)
try
{
    using namespace origo;
    using namespace foundry;
    Require(argc >= 7, "Expected vulkan|d3d12 adapter case recipe destination mode [options]");
    const std::string_view mode = argv[6];
    Plan plan{argv[3], argv[4], argv[5], mode != "plain", mode == "limited" ? 1u : 8u, true};
    if (plan.name == "two-cubes")
    {
        plan.workGroups = 2;
        Require((mode == "plain" && argc == 7) || (mode == "statistics" && argc == 8) ||
                    (mode == "capture" && (argc == 8 || argc == 9)),
                "Expected plain, statistics C or capture C [pair-budget-bytes]");
        if (plan.observe)
        {
            plan.workCapacity = Number<uint32_t>(argv[7]);
            Require(*plan.workCapacity <= kCubes * kSections, "Capacity exceeds the material map");
        }
        if (mode == "statistics")
        {
            plan.inspection = render::GeometryWorkInspection::Statistics;
        }
        if (argc == 9)
        {
            plan.pairBudget = Number<uint64_t>(argv[8]);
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
    const auto request = rhi::ParseAdapterRequest(argv[2]);
    Require(request.has_value(), "Specify a device UUID or luid:<hex>");
    const std::string_view backend = argv[1];
    Require(backend == "vulkan" || backend == "d3d12", "Unknown backend");
    auto instance = Take(rhi::Instance::Create(
        {backend == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12}));
    for (const auto& detail : instance.GetBackendDetails())
    {
        std::cout << detail.key << '=' << detail.value << '\n';
    }
    // Descriptors for resident tables, two views and their Detailed passes.
    const rhi::BindlessDesc bindings{512, 8};
    auto selection =
        rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindings})), request);
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "foundry", [&](const rhi::AdapterId& id)
        { return instance.CreateDevice(id, {.bindless = bindings}); }));
    try
    {
        const auto& info = device.GetAdapterInfo();
        std::cout << "adapter=" << info.name << " request=" << rhi::FormatAdapterRequest(*request);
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
        Run(plan, device);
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
