#include <origo/shader/ShaderContainer.h>

#include "ShaderContainerFormat.h"
#include "ShaderContainerWriter.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{
    using namespace origo::shader;
    using U32 = std::uint32_t;
    using U64 = std::uint64_t;
    using Bytes = std::span<const std::byte>;

    constexpr ShaderIdentity kIdentity{0x01928475abcdef11ull, 0xfe38757601254612ull};
    constexpr ShaderProvenance kProvenance{"2026.22.1", "1.9.2609.5", 14, 78};
    constexpr ShaderKey kSpirv{TargetProfile::VulkanSpirv16, BindingStrategy::Default, 27,
                               ShaderStage::Compute};
    constexpr ShaderKey kDxil{TargetProfile::D3d12Sm66, BindingStrategy::Default, 27,
                              ShaderStage::Compute};
    constexpr std::array kSpirvBytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    constexpr std::array kDxilBytes{std::byte{7}, std::byte{8}, std::byte{9}};
    constexpr ShaderEntry kEntries[]{
        {kDxil, "writeBuffer", {8, 2, 1}, kDxilBytes},
        {kSpirv,
         "\xe5\x86\x99"
         "Buffer",
         {4, 2, 1},
         kSpirvBytes},
    };

    void Require(bool condition, std::string_view description)
    {
        if (!condition)
        {
            std::cerr << description << '\n';
            std::exit(1);
        }
    }

    void ExpectError(const auto& result, ContainerError error, std::string_view description)
    {
        const auto* actual = std::get_if<ContainerError>(&result);
        if (!actual || *actual != error)
        {
            std::cerr << description << ": expected " << DescribeContainerError(error) << ", got "
                      << (actual ? DescribeContainerError(*actual) : "success") << '\n';
            std::exit(1);
        }
    }

    void CheckViews(Bytes bytes)
    {
        const auto parsed = ShaderContainer::Open(bytes);
        Require(std::holds_alternative<ShaderContainer>(parsed), "Valid container rejected");
        const auto& container = std::get<ShaderContainer>(parsed);
        Require(container.GetVersion() == 1 && container.GetEntryCount() == 2 &&
                    !container.GetEntry(2),
                "Container directory or version is wrong");
        const auto provenance = container.GetProvenance();
        Require(provenance.slangVersion == kProvenance.slangVersion &&
                    provenance.dxcVersion == kProvenance.dxcVersion &&
                    provenance.compilerOptionsHash == kProvenance.compilerOptionsHash &&
                    provenance.sourceHash == kProvenance.sourceHash,
                "Compiler provenance round-trip failed");
        const auto result = container.FindEntry(kIdentity, kSpirv);
        Require(std::holds_alternative<ShaderEntry>(result), "SPIR-V entry lookup failed");
        const auto& entry = std::get<ShaderEntry>(result);
        Require(entry.entryPoint == kEntries[1].entryPoint &&
                    entry.threadGroupSize == kEntries[1].threadGroupSize &&
                    std::ranges::equal(entry.bytecode, kSpirvBytes),
                "Incorrect SPIR-V entry");
        const auto record = wire::Record(bytes, 0);
        Require(entry.entryPoint.data() ==
                        reinterpret_cast<const char*>(bytes.data() +
                                                      wire::Read<U64>(record, wire::kNameOffset)) &&
                    entry.bytecode.data() ==
                        bytes.data() + wire::Read<U64>(record, wire::kBytecodeOffset),
                "Entries must reference the caller's original buffer");
        const auto dxil = container.FindEntry(kIdentity, kDxil);
        Require(std::holds_alternative<ShaderEntry>(dxil) &&
                    std::ranges::equal(std::get<ShaderEntry>(dxil).bytecode, kDxilBytes),
                "DXIL entry lookup failed");
        ExpectError(container.FindEntry({0, kIdentity.layoutSignature}, kSpirv),
                    ContainerError::ProgramMismatch, "Program ID");
        ExpectError(container.FindEntry({kIdentity.programId, 0}, kSpirv),
                    ContainerError::LayoutMismatch, "Layout signature");
        auto missing = kSpirv;
        ++missing.variantId;
        ExpectError(container.FindEntry(kIdentity, missing), ContainerError::EntryNotFound,
                    "Missing key");
    }

    void CheckMalformed(const std::vector<std::byte>& bytes)
    {
        for (std::size_t size = 0; size < bytes.size(); ++size)
        {
            ExpectError(ShaderContainer::Open(Bytes(bytes).first(size)), ContainerError::Truncated,
                        "Truncated prefix");
        }
        const auto bad = [&](std::size_t offset, auto value, ContainerError error)
        {
            auto copy = bytes;
            wire::Store(copy, offset, value);
            ExpectError(ShaderContainer::Open(copy), error, "Malformed container field");
        };
        const auto entry = wire::kHeaderSize;
        const auto record = wire::Record(bytes, 0);
        const auto name = wire::Read<U64>(record, wire::kNameOffset);
        const auto code = wire::Read<U64>(record, wire::kBytecodeOffset);
        bad(wire::kMagicOffset, U32{0}, ContainerError::InvalidMagic);
        bad(wire::kVersionOffset, U32{2}, ContainerError::UnsupportedVersion);
        bad(wire::kSizeOffset, U64{1}, ContainerError::InvalidSize);
        bad(wire::kEntryCountOffset, (std::numeric_limits<U32>::max)(),
            ContainerError::InvalidDirectory);
        bad(wire::kSlangVersionSizeOffset, U32{0}, ContainerError::InvalidProvenance);
        bad(entry + wire::kStageOffset, U32{0}, ContainerError::UnknownKey);
        bad(entry + wire::kEntrySize + wire::kProfileOffset, U32{1}, ContainerError::DuplicateKey);
        auto unsorted = bytes;
        wire::Store(unsorted, entry + wire::kEntrySize + wire::kProfileOffset, U32{1});
        wire::Store(unsorted, entry + wire::kEntrySize + wire::kVariantOffset, U64{26});
        ExpectError(ShaderContainer::Open(unsorted), ContainerError::UnsortedDirectory,
                    "Unsorted directory");
        bad(entry + wire::kGroupSizeOffset, U32{0}, ContainerError::InvalidThreadGroup);
        bad(entry + wire::kBytecodeOffset, (std::numeric_limits<U64>::max)(),
            ContainerError::RangeOverflow);
        bad(entry + wire::kNameOffset, static_cast<U64>(bytes.size()), ContainerError::OutOfBounds);
        bad(entry + wire::kNameSizeOffset, U32{0}, ContainerError::InvalidEntryPoint);
        bad(static_cast<std::size_t>(name), std::uint8_t{0}, ContainerError::InvalidEntryPoint);
        bad(static_cast<std::size_t>(name), std::uint8_t{0xff}, ContainerError::InvalidEntryPoint);
        bad(entry + wire::kBytecodeOffset, code + 1, ContainerError::InvalidBytecode);
        bad(entry + wire::kBytecodeSizeOffset, U64{3}, ContainerError::InvalidBytecode);
        bad(entry + wire::kBytecodeSizeOffset, U64{0}, ContainerError::InvalidBytecode);
        bad(entry + wire::kBytecodeOffset, code + 4, ContainerError::InvalidDirectory);
    }
}

int main()
{
    const auto result = EncodeShaderContainer(kIdentity, kProvenance, kEntries);
    Require(std::holds_alternative<std::vector<std::byte>>(result), "Encoding failed");
    const auto& bytes = std::get<std::vector<std::byte>>(result);
    CheckViews(bytes);
    std::vector<std::byte> unaligned{std::byte{0}};
    unaligned.insert(unaligned.end(), bytes.begin(), bytes.end());
    CheckViews(Bytes(unaligned).subspan(1));
    CheckMalformed(bytes);
    const ShaderEntry duplicates[]{kEntries[1], kEntries[1]};
    ExpectError(EncodeShaderContainer(kIdentity, {"2026.22.1", {}, 0, 0}, duplicates),
                ContainerError::DuplicateKey, "Writer duplicate detection");
}
