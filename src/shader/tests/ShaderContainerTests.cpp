#include <origo/shader/ShaderContainer.h>

#include "ShaderContainerFormat.h"
#include <origo/shader/ShaderContainerWriter.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{
    using namespace origo::shader;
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
                        reinterpret_cast<const char*>(
                            bytes.data() + wire::Read<std::uint64_t>(record, wire::kNameOffset)) &&
                    entry.bytecode.data() ==
                        bytes.data() + wire::Read<std::uint64_t>(record, wire::kBytecodeOffset),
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
        const auto name = wire::Read<std::uint64_t>(record, wire::kNameOffset);
        const auto code = wire::Read<std::uint64_t>(record, wire::kBytecodeOffset);
        bad(wire::kMagicOffset, std::uint32_t{0}, ContainerError::InvalidMagic);
        bad(wire::kVersionOffset, std::uint32_t{3}, ContainerError::UnsupportedVersion);
        bad(entry + wire::kStageOffset, static_cast<std::uint32_t>(ShaderStage::Mesh),
            ContainerError::UnknownKey);
        bad(wire::kSizeOffset, std::uint64_t{1}, ContainerError::InvalidSize);
        bad(wire::kEntryCountOffset, (std::numeric_limits<std::uint32_t>::max)(),
            ContainerError::InvalidDirectory);
        bad(wire::kSlangVersionSizeOffset, std::uint32_t{0}, ContainerError::InvalidProvenance);
        bad(entry + wire::kStageOffset, std::uint32_t{0}, ContainerError::UnknownKey);
        bad(entry + wire::kBindingOffset,
            static_cast<std::uint32_t>(BindingStrategy::D3d12DirectV1), ContainerError::UnknownKey);
        constexpr std::uint32_t kUnknownBindingEncoding = 3;
        bad(entry + wire::kBindingOffset, kUnknownBindingEncoding, ContainerError::UnknownKey);
        bad(entry + wire::kEntrySize + wire::kProfileOffset, std::uint32_t{1},
            ContainerError::DuplicateKey);
        auto unsorted = bytes;
        wire::Store(unsorted, entry + wire::kEntrySize + wire::kProfileOffset, std::uint32_t{1});
        wire::Store(unsorted, entry + wire::kEntrySize + wire::kVariantOffset, std::uint64_t{26});
        ExpectError(ShaderContainer::Open(unsorted), ContainerError::UnsortedDirectory,
                    "Unsorted directory");
        bad(entry + wire::kGroupSizeOffset, std::uint32_t{0}, ContainerError::InvalidThreadGroup);
        bad(entry + wire::kBytecodeOffset, (std::numeric_limits<std::uint64_t>::max)(),
            ContainerError::RangeOverflow);
        bad(entry + wire::kNameOffset, static_cast<std::uint64_t>(bytes.size()),
            ContainerError::OutOfBounds);
        bad(entry + wire::kNameSizeOffset, std::uint32_t{0}, ContainerError::InvalidEntryPoint);
        bad(static_cast<std::size_t>(name), std::uint8_t{0}, ContainerError::InvalidEntryPoint);
        bad(static_cast<std::size_t>(name), std::uint8_t{0xff}, ContainerError::InvalidEntryPoint);
        bad(entry + wire::kBytecodeOffset, code + 1, ContainerError::InvalidBytecode);
        bad(entry + wire::kBytecodeSizeOffset, std::uint64_t{3}, ContainerError::InvalidBytecode);
        bad(entry + wire::kBytecodeSizeOffset, std::uint64_t{0}, ContainerError::InvalidBytecode);
        bad(entry + wire::kBytecodeOffset, code + 4, ContainerError::InvalidDirectory);
    }

    void CheckMeshProgram()
    {
        constexpr ShaderProvenance provenance{"2026.22.1", {}, 14, 78};
        constexpr ShaderKey key{TargetProfile::VulkanSpirv16, BindingStrategy::VulkanMutableV1, 27,
                                ShaderStage::Mesh};
        constexpr ShaderEntry mesh{key, "emitMesh", {4, 2, 1}, kSpirvBytes, 12, 5, 80, 16};
        auto fragment = mesh;
        fragment.key.stage = ShaderStage::Fragment;
        fragment.entryPoint = "shade";
        fragment.threadGroupSize = {};
        fragment.maxOutputVertices = fragment.maxOutputPrimitives = 0;
        const ShaderEntry pair[]{mesh, fragment};
        const auto encoded = EncodeShaderContainer(kIdentity, provenance, pair);
        Require(std::holds_alternative<std::vector<std::byte>>(encoded), "Mesh pair rejected");
        const auto& bytes = std::get<std::vector<std::byte>>(encoded);
        std::vector<std::byte> unaligned{std::byte{0}};
        unaligned.insert(unaligned.end(), bytes.begin(), bytes.end());
        const auto parsed = ShaderContainer::Open(Bytes(unaligned).subspan(1));
        Require(std::holds_alternative<ShaderContainer>(parsed), "Unaligned mesh container");
        const auto& container = std::get<ShaderContainer>(parsed);
        Require(container.GetVersion() == 2 && container.GetEntryCount() == 2 &&
                    container.GetProvenance().slangVersion == provenance.slangVersion,
                "Mesh format or provenance");
        const auto found = container.FindEntry(kIdentity, key);
        Require(std::holds_alternative<ShaderEntry>(found), "Missing mesh");
        const auto& entry = std::get<ShaderEntry>(found);
        Require(entry.threadGroupSize == mesh.threadGroupSize &&
                    entry.maxOutputVertices == mesh.maxOutputVertices &&
                    entry.maxOutputPrimitives == mesh.maxOutputPrimitives &&
                    entry.passSizeBytes == mesh.passSizeBytes &&
                    entry.pushSizeBytes == mesh.pushSizeBytes &&
                    entry.entryPoint == mesh.entryPoint &&
                    std::ranges::equal(entry.bytecode, mesh.bytecode),
                "Mesh metadata or payload");
        auto other = key;
        other.stage = ShaderStage::Vertex;
        ExpectError(container.FindEntry(kIdentity, other), ContainerError::EntryNotFound,
                    "Mesh is not a vertex entry");
        other = key;
        other.binding = BindingStrategy::Default;
        ExpectError(container.FindEntry(kIdentity, other), ContainerError::EntryNotFound,
                    "Mesh binding mismatch");
        ExpectError(ShaderContainer::Open(Bytes(bytes).first(bytes.size() - 1)),
                    ContainerError::Truncated, "Truncated mesh container");
        auto changed = bytes;
        const auto record = wire::Record(bytes, 1);
        changed[wire::Read<std::uint64_t>(record, wire::kBytecodeOffset)] ^= std::byte{1};
        ExpectError(ShaderContainer::Open(changed), ContainerError::ChecksumMismatch,
                    "Corrupt mesh bytecode");
        auto legacy = kEntries[0];
        legacy.maxOutputVertices = 1;
        ExpectError(EncodeShaderContainer(kIdentity, kProvenance, std::span(&legacy, 1)),
                    ContainerError::InvalidMeshOutput, "Compute with mesh metadata");
        ExpectError(EncodeShaderContainer(kIdentity, provenance, std::span(pair).first(1)),
                    ContainerError::InvalidStageCombination, "Missing fragment");
        const auto reject = [&](std::size_t offset, std::uint32_t value, ContainerError error)
        {
            auto copy = bytes;
            wire::Store(copy, offset, value);
            ExpectError(ShaderContainer::Open(copy), error, "Corrupt mesh program");
        };
        constexpr auto first = wire::kHeaderSize;
        constexpr auto second = first + wire::kMeshProgramEntrySize;
        reject(wire::kVersionOffset, 3, ContainerError::UnsupportedVersion);
        reject(first + wire::kMaxPrimitivesOffset, 1, ContainerError::InvalidMeshOutput);
        reject(second + wire::kMaxVerticesOffset, 0, ContainerError::InvalidMeshOutput);
        reject(second + wire::kMaxVerticesOffset, 11, ContainerError::ChecksumMismatch);
        reject(second + wire::kGroupSizeOffset, 1, ContainerError::ChecksumMismatch);
        reject(second + wire::kMaxPrimitivesOffset, 0, ContainerError::InvalidMeshOutput);
        reject(second + wire::kGroupSizeOffset, 0, ContainerError::InvalidThreadGroup);
        reject(first + wire::kPassBytesOffset, 64, ContainerError::InvalidBindingLayout);
        reject(second + wire::kPushBytesOffset, 3, ContainerError::InvalidBindingLayout);
        reject(second + wire::kVariantOffset, 28, ContainerError::InvalidStageCombination);
        reject(second + wire::kStageOffset, static_cast<std::uint32_t>(ShaderStage::Compute),
               ContainerError::InvalidStageCombination);
        auto downgraded = bytes;
        wire::Store(downgraded, wire::kVersionOffset, std::uint32_t{1});
        Require(std::holds_alternative<ContainerError>(ShaderContainer::Open(downgraded)),
                "Mesh directory accepted as original format");
    }

    void CheckBindlessKeys()
    {
        auto spirv = kEntries[1];
        auto dxil = kEntries[0];
        spirv.key.binding = BindingStrategy::VulkanMutableV1;
        dxil.key.binding = BindingStrategy::D3d12DirectV1;
        const ShaderEntry entries[]{spirv, dxil};
        const auto encoded = EncodeShaderContainer(kIdentity, kProvenance, entries);
        Require(std::holds_alternative<std::vector<std::byte>>(encoded), "Bindless keys rejected");
        const auto parsed = ShaderContainer::Open(std::get<std::vector<std::byte>>(encoded));
        Require(std::holds_alternative<ShaderContainer>(parsed), "Bindless directory rejected");
        const auto& container = std::get<ShaderContainer>(parsed);
        for (const auto& entry : entries)
        {
            Require(std::holds_alternative<ShaderEntry>(container.FindEntry(kIdentity, entry.key)),
                    "Bindless key lookup failed");
        }
        ExpectError(container.FindEntry(kIdentity, kSpirv), ContainerError::EntryNotFound,
                    "Bindless is not the default strategy");
        std::swap(dxil.key.binding, spirv.key.binding);
        const ShaderEntry wrongProfile[]{spirv, dxil};
        ExpectError(EncodeShaderContainer(kIdentity, kProvenance, wrongProfile),
                    ContainerError::UnknownKey, "Crossed bindless strategies");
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
    CheckBindlessKeys();
    CheckMeshProgram();
    const ShaderEntry duplicates[]{kEntries[1], kEntries[1]};
    ExpectError(EncodeShaderContainer(kIdentity, {"2026.22.1", {}, 0, 0}, duplicates),
                ContainerError::DuplicateKey, "Writer duplicate detection");
}
