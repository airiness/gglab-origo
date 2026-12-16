#pragma once

#include "ContractTestSupport.h"

#include <origo/core/Require.h>

#include <array>
#include <cstddef>
#include <span>

namespace origo::rhi::tests
{
    inline constexpr rhi::BindlessDesc kSmall{2, 4};
    inline constexpr rhi::BufferUsage kShaderData =
        rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ConstantBuffer;
    inline constexpr std::array kBytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    inline constexpr rhi::BufferRange kView{64, 64};

    using RawHandle = rhi::DescriptorHandle<rhi::DescriptorKind::RawBufferSrv>;

    inline void RequireKind(const std::optional<rhi::RhiError>& error, RhiErrorKind kind)
    {
        core::Require(error && error->kind == kind, "unexpected optional RHI error for bindless");
    }

    template <typename... Results>
    void RequireKind(const std::variant<Results...>& result, RhiErrorKind kind)
    {
        const auto* error = std::get_if<rhi::RhiError>(&result);
        core::Require(error && error->kind == kind, "unexpected RHI result for bindless");
    }

    inline size_t CallIndex(const fake::Gpu& gpu, Operation operation, size_t after = 0)
    {
        for (size_t index = after; index < gpu.calls.size(); ++index)
        {
            if (gpu.calls[index].operation == operation)
            {
                return index;
            }
        }
        throw std::runtime_error("expected operation missing from fake call log");
    }

    inline rhi::Device CreateBindlessDevice(rhi::Instance& instance,
                                            rhi::BindlessDesc desc = kSmall)
    {
        const auto candidates = Take(instance.EnumerateAdapters({.bindless = desc}));
        core::Require(candidates.size() == 1 && candidates.front().rejectionReasons.empty(),
                      "the fake adapter did not qualify for bindless");
        return Take(instance.CreateDevice(candidates.front().id, {.bindless = desc}));
    }

    inline rhi::OwnedBuffer MakeDynamic(rhi::Device& device, std::string_view name = {})
    {
        return Take(
            device.CreateBuffer({1024, rhi::MemoryUsage::Dynamic, kShaderData, std::string(name)}));
    }

    inline PipelineShader FakeShader(ShaderStage stage)
    {
        return {stage, ShaderProfile::VulkanSpirv16, BindlessStrategy::VulkanMutableV1, "main",
                kBytes};
    }

    inline OwnedComputePipeline MakeComputePipeline(Device& device, uint32_t passSizeBytes = 0,
                                                    uint32_t pushSizeBytes = 0)
    {
        auto shader = FakeShader(ShaderStage::Compute);
        shader.passSizeBytes = passSizeBytes;
        shader.pushSizeBytes = pushSizeBytes;
        return Take(device.CreateComputePipeline({shader, {1, 1, 1}}));
    }

    struct ContractCase
    {
        std::string_view name;
        void (*check)();
    };

    inline bool RunContractCase(std::string_view name, std::span<const ContractCase> cases)
    {
        for (const auto& test : cases)
        {
            if (test.name == name)
            {
                test.check();
                return true;
            }
        }
        return false;
    }
}
