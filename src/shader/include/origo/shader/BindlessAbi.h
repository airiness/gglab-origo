#pragma once

#include <cstdint>

namespace origo::shader::bindless
{
    inline constexpr std::uint32_t kVulkanGlobalSet = 0;
    inline constexpr std::uint32_t kVulkanSamplerBinding = 0;
    inline constexpr std::uint32_t kVulkanResourceBinding = 2;
    inline constexpr std::uint32_t kVulkanPassSet = 1;
    inline constexpr std::uint32_t kVulkanSetCount = kVulkanPassSet + 1;
    inline constexpr std::uint32_t kVulkanPassBinding = 0;
    inline constexpr std::uint32_t kVulkanPushOffsetBytes = 0;

    inline constexpr std::uint32_t kD3d12ConstantRegisterSpace = 1;
    inline constexpr std::uint32_t kD3d12PassRegister = 0;
    inline constexpr std::uint32_t kD3d12PushRegister = 1;

    inline constexpr std::uint32_t kMaxPassConstantBytes = 65'536;
    inline constexpr std::uint32_t kPushDataSizeBytes = 64;
    inline constexpr std::uint32_t kPushWordCount = kPushDataSizeBytes / sizeof(std::uint32_t);
}
