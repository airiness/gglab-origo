#include "Triangle.h"

#include <DrawTriangle.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/shader/ShaderContainer.h>

#include <filesystem>
#include <format>
#include <iostream>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace consumer
{
    namespace rhi = origo::rhi;
    namespace shader = origo::shader;
    namespace ids = shader::ids::ToolchainSample::DrawTriangle;
    using origo::core::Require;

    namespace
    {
        std::filesystem::path ProgramPath()
        {
            // Maximum extended-length Windows path including the terminator.
            std::array<wchar_t, 32768> path{};
            const auto size =
                GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            Require(size && size < path.size(), "Cannot locate consumer");
            return std::filesystem::path(path.data()).parent_path() / "DrawTriangle.orsc";
        }

        std::string Digest(std::vector<std::byte>& bytes)
        {
            std::array<UCHAR, 32> hash{};
            Require(bytes.size() <= ULONG_MAX &&
                        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                                   reinterpret_cast<PUCHAR>(bytes.data()),
                                   static_cast<ULONG>(bytes.size()), hash.data(),
                                   static_cast<ULONG>(hash.size())) == 0,
                    "Cannot hash DrawTriangle.orsc");
            std::string result;
            for (auto value : hash)
            {
                result += std::format("{:02x}", value);
            }
            return result;
        }
    }

    rhi::OwnedGraphicsPipeline LoadTriangle(rhi::Device& device)
    {
        const auto enabled = device.GetBindlessInfo();
        Require(enabled && enabled->resourceCapacity >= kBindings.resourceCapacity &&
                    enabled->samplerCapacity >= kBindings.samplerCapacity,
                "DrawTriangle requires bindless");
        const bool vk = enabled->strategy == rhi::BindlessStrategy::VulkanMutableV1;
        Require(vk || enabled->strategy == rhi::BindlessStrategy::D3d12DirectV1,
                "Unknown DrawTriangle binding strategy");
        const auto profile =
            vk ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66;
        const auto binding =
            vk ? shader::BindingStrategy::VulkanMutableV1 : shader::BindingStrategy::D3d12DirectV1;
        const auto path = ProgramPath();
        const auto filename = path.u8string();
        const auto context = std::format("Triangle requires {} ({}, default)",
                                         reinterpret_cast<const char*>(filename.c_str()),
                                         vk ? "spirv_1_6 VulkanMutableV1" : "sm_6_6 D3d12DirectV1");
        auto file = origo::core::ReadBinaryFile(path);
        if (const auto* error = std::get_if<origo::core::BinaryFileError>(&file))
        {
            throw std::runtime_error(context + (*error == origo::core::BinaryFileError::Open
                                                    ? ": cannot open"
                                                    : ": cannot read"));
        }
        auto& bytes = std::get<std::vector<std::byte>>(file);
        const auto opened = shader::ShaderContainer::Open(bytes);
        if (const auto* error = std::get_if<shader::ContainerError>(&opened))
        {
            throw std::runtime_error(
                std::format("{}: {}", context, shader::DescribeContainerError(*error)));
        }
        const auto& container = std::get<shader::ShaderContainer>(opened);
        const auto stage = [&](bool vertex)
        {
            const auto found = container.FindEntry(
                {ids::kProgramId, ids::kLayoutSignature},
                {profile, binding, ids::kDefaultVariantId,
                 vertex ? shader::ShaderStage::Vertex : shader::ShaderStage::Fragment});
            if (const auto* error = std::get_if<shader::ContainerError>(&found))
            {
                if (*error == shader::ContainerError::EntryNotFound)
                {
                    bool hasProfile = false;
                    bool hasBinding = false;
                    for (size_t i = 0; i < container.GetEntryCount(); ++i)
                    {
                        const auto key = container.GetEntry(i)->key;
                        if (key.profile == profile)
                        {
                            hasProfile = true;
                            hasBinding |= key.binding == binding;
                        }
                    }
                    Require(hasProfile, context + ": missing device profile");
                    Require(hasBinding, context + ": incompatible binding");
                }
                throw std::runtime_error(std::format("{} {}: {}", context,
                                                     vertex ? "vertex" : "fragment",
                                                     shader::DescribeContainerError(*error)));
            }
            const auto& entry = std::get<shader::ShaderEntry>(found);
            Require(entry.entryPoint == (vertex ? "drawTriangle" : "shadeTriangle"),
                    context + ": unexpected entry point");
            return rhi::PipelineShader{
                vertex ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment,
                vk ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                enabled->strategy,
                entry.entryPoint,
                entry.bytecode,
                vertex ? ids::kDefaultVertexPassSizeBytes : ids::kDefaultFragmentPassSizeBytes,
                vertex ? ids::kDefaultVertexPushSizeBytes : ids::kDefaultFragmentPushSizeBytes};
        };
        const rhi::GraphicsPipelineDesc desc{.vertex = stage(true), .fragment = stage(false)};
        const auto digest = Digest(bytes);
        Require(digest == TRIANGLE_SHA256,
                context + ": stale or substituted container, got " + digest);
        std::cout << context << " sha256=" << digest << " id=" << ids::kProgramId
                  << " layout=" << ids::kLayoutSignature << " variant=" << ids::kDefaultVariantId
                  << " vertex=" << desc.vertex.entryPoint
                  << " fragment=" << desc.fragment.entryPoint << '\n';
        auto created = device.CreateGraphicsPipeline(desc);
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
        return std::get<rhi::OwnedGraphicsPipeline>(std::move(created));
    }
}
