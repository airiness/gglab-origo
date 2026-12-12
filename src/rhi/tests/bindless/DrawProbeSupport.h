#pragma once

#include "ContractTestSupport.h"

#include <origo/core/Require.h>
#include <origo/shader/ShaderContainer.h>

#include <iostream>

namespace origo::rhi::test::drawprobe
{
    template <typename T> T TakeShader(std::variant<T, shader::ContainerError> result)
    {
        if (const auto* error = std::get_if<shader::ContainerError>(&result))
        {
            throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
        }
        return std::get<T>(std::move(result));
    }

    inline shader::ShaderEntry FindStage(const shader::ShaderContainer& container,
                                         shader::ShaderIdentity identity, uint64_t variant,
                                         shader::ShaderStage stage, BindlessStrategy strategy)
    {
        const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
        return TakeShader(container.FindEntry(
            identity,
            {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
             vulkan ? shader::BindingStrategy::VulkanMutableV1
                    : shader::BindingStrategy::D3d12DirectV1,
             variant, stage}));
    }

    inline PipelineShader DescribeStage(const shader::ShaderEntry& entry, ShaderStage stage,
                                        BindlessStrategy strategy, uint32_t passBytes,
                                        uint32_t pushBytes)
    {
        return {stage,
                strategy == BindlessStrategy::VulkanMutableV1 ? ShaderProfile::VulkanSpirv16
                                                              : ShaderProfile::D3d12Sm66,
                strategy,
                entry.entryPoint,
                entry.bytecode,
                passBytes,
                pushBytes};
    }

    using Pixel = std::array<uint8_t, 4>;

    inline std::span<const std::byte> ReadPixel(const ReadbackBufferMapping& pixels, uint32_t x,
                                                uint32_t y)
    {
        constexpr size_t channels = std::tuple_size_v<Pixel>;
        return pixels.GetBytes().subspan(y * pixels.GetLayout().rowPitchBytes + x * channels,
                                         channels);
    }

    inline void CheckPixel(const ReadbackBufferMapping& pixels, std::string_view label, uint32_t x,
                           uint32_t y, const Pixel& color)
    {
        const auto expected = std::as_bytes(std::span{color});
        const auto actual = ReadPixel(pixels, x, y);
        const auto result =
            std::format("{} pixel ({},{}) = #{:02x}{:02x}{:02x}{:02x}", label, x, y,
                        std::to_integer<unsigned>(actual[0]), std::to_integer<unsigned>(actual[1]),
                        std::to_integer<unsigned>(actual[2]), std::to_integer<unsigned>(actual[3]));
        core::Require(std::ranges::equal(actual, expected),
                      result + " did not match the expected color");
        std::cout << result << '\n';
    }

    struct OffscreenResult
    {
        OffscreenResult(Device& device, const TextureDesc& target, const CopyFootprint& footprint)
            : texture(tests::Take(device.CreateTexture(target))),
              readback(tests::Take(device.CreateReadbackBuffer(footprint.sizeBytes)))
        {
        }

        ReadbackRecord Copy(CommandList& list, BufferImageLayout layout) const
        {
            constexpr AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                             Access::ColorAttachmentWrite};
            constexpr AccessScope copyRead{PipelineStage::Copy, Access::CopyRead};
            constexpr AccessScope copyWrite{PipelineStage::Copy, Access::CopyWrite};
            constexpr AccessScope hostRead{PipelineStage::Host, Access::HostRead};
            const auto image = texture.GetHandle();
            tests::Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                              colorWrite, copyRead}));
            const auto buffer = readback.GetHandle();
            const auto record = tests::Take(list.CopyTextureToBuffer(image, buffer, layout));
            tests::Check(list.Barrier(buffer, copyWrite, hostRead));
            return record;
        }

        OwnedTexture texture;
        OwnedBuffer readback;
    };
}
