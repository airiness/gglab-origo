#pragma once

#include <origo/shader/ShaderContainer.h>

namespace origo::shader::wire
{
    inline constexpr std::uint32_t kMagic = 0x4353524f; // ORSC
    inline constexpr std::uint32_t kOriginalVersion = 1;

    // Header fields and directory fields are serialized individually in little-endian byte order.
    inline constexpr std::size_t kMagicOffset = 0;
    inline constexpr std::size_t kVersionOffset = 4;
    inline constexpr std::size_t kSizeOffset = 8;
    inline constexpr std::size_t kProgramIdOffset = 16;
    inline constexpr std::size_t kLayoutSignatureOffset = 24;
    inline constexpr std::size_t kCompilerOptionsHashOffset = 32;
    inline constexpr std::size_t kSourceHashOffset = 40;
    inline constexpr std::size_t kEntryCountOffset = 48;
    inline constexpr std::size_t kSlangVersionSizeOffset = 52;
    inline constexpr std::size_t kDxcVersionSizeOffset = 56;
    inline constexpr std::size_t kHeaderSize = 60;

    inline constexpr std::size_t kProfileOffset = 0;
    inline constexpr std::size_t kBindingOffset = 4;
    inline constexpr std::size_t kVariantOffset = 8;
    inline constexpr std::size_t kStageOffset = 16;
    inline constexpr std::size_t kGroupSizeOffset = 20;
    inline constexpr std::size_t kNameSizeOffset = 32;
    inline constexpr std::size_t kNameOffset = 36;
    inline constexpr std::size_t kBytecodeOffset = 44;
    inline constexpr std::size_t kBytecodeSizeOffset = 52;
    inline constexpr std::size_t kEntrySize = 60;
    inline constexpr std::size_t kMaxVerticesOffset = kEntrySize;
    inline constexpr std::size_t kMaxPrimitivesOffset = 64;
    inline constexpr std::size_t kPassBytesOffset = 68;
    inline constexpr std::size_t kPushBytesOffset = 72;
    inline constexpr std::size_t kMeshProgramEntrySize = 76;
    inline constexpr std::size_t kBytecodeAlignment = 4;

    inline std::size_t EntrySize(std::uint32_t version)
    {
        return version == kOriginalVersion ? kEntrySize : kMeshProgramEntrySize;
    }

    template <typename UInt> UInt Read(std::span<const std::byte> bytes, std::size_t offset)
    {
        UInt value = 0;
        for (std::size_t i = 0; i < sizeof(UInt); ++i)
        {
            value |= std::to_integer<UInt>(bytes[offset + i]) << (8 * i);
        }
        return value;
    }

    template <typename UInt> void Store(std::span<std::byte> bytes, std::size_t offset, UInt value)
    {
        for (std::size_t i = 0; i < sizeof(UInt); ++i)
        {
            bytes[offset + i] = static_cast<std::byte>((value >> (8 * i)) & 0xff);
        }
    }

    inline std::span<const std::byte> Record(std::span<const std::byte> bytes, std::size_t index)
    {
        const auto stride = EntrySize(Read<std::uint32_t>(bytes, kVersionOffset));
        return bytes.subspan(kHeaderSize + index * stride, stride);
    }

    inline std::string_view Text(std::span<const std::byte> bytes)
    {
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }

    inline ShaderKey ReadKey(std::span<const std::byte> record)
    {
        return {
            static_cast<TargetProfile>(Read<std::uint32_t>(record, kProfileOffset)),
            static_cast<BindingStrategy>(Read<std::uint32_t>(record, kBindingOffset)),
            Read<std::uint64_t>(record, kVariantOffset),
            static_cast<ShaderStage>(Read<std::uint32_t>(record, kStageOffset)),
        };
    }

    inline std::size_t Padding(std::size_t size)
    {
        return (kBytecodeAlignment - size % kBytecodeAlignment) % kBytecodeAlignment;
    }
}
