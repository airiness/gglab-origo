#include "../ReadbackDiagnostics.h"
#include "../TestExitCode.h"

#include <ToolchainSample/DrawTriangle.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/platform/ExecutableDirectory.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/rhi/test/TriangleCapture.h>
#include <origo/shader/ShaderContainer.h>

#include <filesystem>
#include <format>
#include <iostream>
#include <stdexcept>

namespace origo::rhi::tests
{
    namespace
    {
        namespace ids = shader::ids::ToolchainSample::DrawTriangle;
        constexpr BindlessDesc kBindings{2, 3};
        constexpr uint64_t kWaitNs = 5'000'000'000;

        OwnedGraphicsPipeline LoadPipeline(Device& device, TextureFormat format)
        {
            const auto directory = platform::GetExecutableDirectory();
            if (const auto* error = std::get_if<std::error_code>(&directory))
            {
                throw std::runtime_error("locate triangle executable: " + error->message());
            }
            const auto path = std::get<std::filesystem::path>(directory) /
                              "shaders/ToolchainSample/DrawTriangle.orsc";
            const auto bytes = core::ReadBinaryFile(path);
            if (const auto* error = std::get_if<core::BinaryFileError>(&bytes))
            {
                throw std::runtime_error(std::format(
                    "load DrawTriangle.orsc: cannot {} {}",
                    *error == core::BinaryFileError::Open ? "open" : "read", path.string()));
            }
            const auto opened =
                shader::ShaderContainer::Open(std::get<std::vector<std::byte>>(bytes));
            if (const auto* error = std::get_if<shader::ContainerError>(&opened))
            {
                throw std::runtime_error(std::format("load DrawTriangle.orsc: {}",
                                                     shader::DescribeContainerError(*error)));
            }
            const auto& container = std::get<shader::ShaderContainer>(opened);
            const auto& enabled = device.GetBindlessInfo();
            core::Require(enabled && enabled->resourceCapacity >= kBindings.resourceCapacity &&
                              enabled->samplerCapacity >= kBindings.samplerCapacity,
                          "DrawTriangle bindless capacities were not enabled");
            const auto strategy = enabled->strategy;
            const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
            const auto stage = [&](bool vertex)
            {
                const auto entry = container.FindEntry(
                    {ids::kProgramId, ids::kLayoutSignature},
                    {vulkan ? shader::TargetProfile::VulkanSpirv16
                            : shader::TargetProfile::D3d12Sm66,
                     vulkan ? shader::BindingStrategy::VulkanMutableV1
                            : shader::BindingStrategy::D3d12DirectV1,
                     ids::kDefaultVariantId,
                     vertex ? shader::ShaderStage::Vertex : shader::ShaderStage::Fragment});
                if (const auto* error = std::get_if<shader::ContainerError>(&entry))
                {
                    throw std::runtime_error(std::format(
                        "load DrawTriangle.orsc: {} {}: {}", vulkan ? "spirv_1_6" : "sm_6_6",
                        vertex ? "vertex" : "fragment", shader::DescribeContainerError(*error)));
                }
                const auto& data = std::get<shader::ShaderEntry>(entry);
                return PipelineShader{
                    vertex ? ShaderStage::Vertex : ShaderStage::Fragment,
                    vulkan ? ShaderProfile::VulkanSpirv16 : ShaderProfile::D3d12Sm66,
                    strategy,
                    data.entryPoint,
                    data.bytecode,
                    vertex ? ids::kDefaultVertexPassSizeBytes : ids::kDefaultFragmentPassSizeBytes,
                    vertex ? ids::kDefaultVertexPushSizeBytes : ids::kDefaultFragmentPushSizeBytes};
            };
            return Take(device.CreateGraphicsPipeline(
                {.vertex = stage(true), .fragment = stage(false), .colorFormat = format}));
        }

        struct Options
        {
            std::optional<BackendKind> backend;
            std::optional<AdapterRequest> adapter;
            std::string_view timing = "off";
            std::string_view desktop;
        };

        Options Parse(int argc, char** argv, TrianglePath path, bool windowed)
        {
            Options options;
            for (int i = 1; i < argc; i += 2)
            {
                const std::string_view arg = argv[i];
                if (i + 1 == argc)
                {
                    throw std::invalid_argument("Missing value for " + std::string(arg));
                }
                const std::string_view value = argv[i + 1];
                if (arg == "--backend" && !options.backend &&
                    (value == "vulkan" || value == "d3d12"))
                {
                    options.backend = value == "vulkan" ? BackendKind::Vulkan : BackendKind::D3D12;
                }
                else if (arg == "--adapter" && !options.adapter)
                {
                    options.adapter = ParseAdapterRequest(value);
                    if (!options.adapter)
                    {
                        throw std::invalid_argument(
                            "Expected an adapter UUID or luid:<16 hex digits>");
                    }
                }
                else if (windowed && arg == "--desktop" && options.desktop.empty() &&
                         !value.empty())
                {
                    options.desktop = value;
                }
                else if (arg == "--gpu-timing" && path == TrianglePath::Graph &&
                         options.timing == "off" &&
                         (value == "graph" || value == "draw" || value == "all"))
                {
                    options.timing = value;
                }
                else
                {
                    throw std::invalid_argument(
                        std::format("Unexpected option: {} {}", arg, value));
                }
            }
            if (!options.backend)
            {
                throw std::invalid_argument("Expected --backend vulkan|d3d12");
            }
            if ((*options.backend == BackendKind::Vulkan && !ORIGO_TRIANGLE_HAS_SPIRV) ||
                (*options.backend == BackendKind::D3D12 && !ORIGO_TRIANGLE_HAS_DXIL))
            {
                throw std::invalid_argument(
                    std::format("DrawTriangle: {} is unavailable in this build",
                                *options.backend == BackendKind::Vulkan ? "vulkan" : "d3d12"));
            }
            return options;
        }
    }

    void TriangleCapture::Read(SyncPoint point, const ReadbackRecord& record) const
    {
        auto& queue = device.GetGraphicsQueue();
        core::Require(queue.Owns(point) && point.GetValue() == 1,
                      "DrawTriangle must be the first graphics submission");
        core::Require(Take(queue.Wait(point, kWaitNs)) == CompletionStatus::Completed,
                      "DrawTriangle readback timed out");
        const auto mapping = Take(device.MapReadback(readback, record));
        core::Require(mapping.GetLayout().offsetBytes == layout.offsetBytes &&
                          mapping.GetLayout().rowPitchBytes == layout.rowPitchBytes,
                      "DrawTriangle readback layout changed");
        ReportFrame(0, point, mapping);
    }

    int RunTriangle(int argc, char** argv, TrianglePath path,
                    void (*draw)(const TriangleCapture&, std::string_view), TriangleWindow window)
    {
        const bool windowed = window && argc > 1 && std::string_view(argv[1]) == "--window";
        Options options;
        try
        {
            options =
                windowed ? Parse(argc - 1, argv + 1, path, true) : Parse(argc, argv, path, false);
        }
        catch (const std::invalid_argument& error)
        {
            std::cerr << error.what() << '\n';
            return static_cast<int>(ExitCode::InvalidArguments);
        }
        if (windowed)
        {
            return window(*options.backend, options.adapter, options.desktop, kBindings,
                          LoadPipeline);
        }
        try
        {
            auto instance = Take(Instance::Create({*options.backend}));
            auto selection = SelectAdapters(
                Take(instance.EnumerateAdapters({.bindless = kBindings})), options.adapter);
            PrintAdapters(instance, selection);
            core::Require(!HasAmbiguousUuid(selection), "Requested adapter UUID is ambiguous");
            for (const auto index : selection.attempts)
            {
                const auto& candidate = selection.candidates[index];
                auto created = instance.CreateDevice(candidate.id, {.bindless = kBindings});
                if (const auto* rejected = std::get_if<AdapterRejection>(&created))
                {
                    for (const auto& reason : rejected->reasons)
                    {
                        std::cout << "Rejected " << candidate.adapter.name << ": " << reason
                                  << '\n';
                    }
                    continue;
                }
                auto device = Take(std::move(created));
                const auto& info = device.GetAdapterInfo();
                core::Require(info.deviceUuid == candidate.adapter.deviceUuid &&
                                  info.deviceLuid == candidate.adapter.deviceLuid,
                              "Created device differs from the selected candidate");
                ReportDevice(instance, info);
                std::cout << "ORIGO_READBACK path "
                          << (path == TrianglePath::Manual ? "manual" : "graph") << std::endl;
                {
                    const auto pipeline = LoadPipeline(device, kTriangleColor.format);
                    const auto copy = Take(device.GetCopyFootprint(kTriangleColor));
                    const uint64_t offset =
                        *options.backend == BackendKind::D3D12 ? copy.offsetAlignment : 0;
                    const auto size = offset + copy.sizeBytes;
                    auto buffer = Take(device.CreateReadbackBuffer(size));
                    draw({device,
                          pipeline.GetHandle(),
                          buffer.GetHandle(),
                          size,
                          {offset, copy.rowPitchBytes}},
                         options.timing);
                }
                Check(std::move(device).Shutdown());
                return 0;
            }
            std::cerr << FormatError(DescribeSelectionFailure(selection, "DrawTriangle device"))
                      << '\n';
            if (!options.adapter)
            {
                std::cout << "ORIGO_READBACK no-adapter\n";
                return static_cast<int>(ExitCode::NoAdapter);
            }
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
        }
        return static_cast<int>(ExitCode::Failure);
    }
}
