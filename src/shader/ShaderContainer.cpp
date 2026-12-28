#include <origo/shader/ShaderContainer.h>

#include "ShaderContainerFormat.h"
#include "ShaderVersions.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/core/Fnv1a.h>
#include <origo/shader/BindlessAbi.h>

#include <algorithm>

namespace origo::shader
{
    namespace
    {
        using Bytes = std::span<const std::byte>;
        using wire::Read;

        struct ByteRange
        {
            std::uint64_t offset;
            std::uint64_t size;
        };

        ByteRange NameRange(Bytes record)
        {
            return {Read<std::uint64_t>(record, wire::kNameOffset),
                    Read<std::uint32_t>(record, wire::kNameSizeOffset)};
        }

        ByteRange BytecodeRange(Bytes record)
        {
            return {Read<std::uint64_t>(record, wire::kBytecodeOffset),
                    Read<std::uint64_t>(record, wire::kBytecodeSizeOffset)};
        }

        Bytes Slice(Bytes bytes, ByteRange range)
        {
            return bytes.subspan(static_cast<std::size_t>(range.offset),
                                 static_cast<std::size_t>(range.size));
        }

        std::array<std::uint32_t, 3> ThreadGroup(Bytes record)
        {
            return {
                Read<std::uint32_t>(record, wire::kGroupSizeOffset),
                Read<std::uint32_t>(record, wire::kGroupSizeOffset + sizeof(std::uint32_t)),
                Read<std::uint32_t>(record, wire::kGroupSizeOffset + 2 * sizeof(std::uint32_t))};
        }

        bool IsKnown(const ShaderKey& key)
        {
            const bool compatible = (key.profile == TargetProfile::VulkanSpirv16 &&
                                     (key.binding == BindingStrategy::Default ||
                                      key.binding == BindingStrategy::VulkanMutableV1)) ||
                                    (key.profile == TargetProfile::D3d12Sm66 &&
                                     (key.binding == BindingStrategy::Default ||
                                      key.binding == BindingStrategy::D3d12DirectV1));
            return compatible &&
                   (key.stage == ShaderStage::Vertex || key.stage == ShaderStage::Fragment ||
                    key.stage == ShaderStage::Compute || key.stage == ShaderStage::Mesh);
        }

        ShaderEntry ReadEntry(Bytes bytes, Bytes record)
        {
            ShaderEntry entry{wire::ReadKey(record), wire::Text(Slice(bytes, NameRange(record))),
                              ThreadGroup(record), Slice(bytes, BytecodeRange(record))};
            if (record.size() == wire::kMeshProgramEntrySize)
            {
                entry.maxOutputVertices = Read<std::uint32_t>(record, wire::kMaxVerticesOffset);
                entry.maxOutputPrimitives = Read<std::uint32_t>(record, wire::kMaxPrimitivesOffset);
                entry.passSizeBytes = Read<std::uint32_t>(record, wire::kPassBytesOffset);
                entry.pushSizeBytes = Read<std::uint32_t>(record, wire::kPushBytesOffset);
            }
            return entry;
        }

        bool ValidBlocks(const ShaderEntry& entry)
        {
            constexpr std::uint32_t kSharedStructAlignment = 16;
            if (entry.key.binding == BindingStrategy::Default)
            {
                return !entry.passSizeBytes && !entry.pushSizeBytes;
            }
            return entry.passSizeBytes <= bindless::kMaxPassConstantBytes &&
                   entry.passSizeBytes % kSharedStructAlignment == 0 &&
                   entry.pushSizeBytes <= bindless::kPushDataSizeBytes &&
                   entry.pushSizeBytes % sizeof(std::uint32_t) == 0;
        }

        // Sorted keys put the fragment immediately before its mesh for each target and variant.
        std::optional<ContainerError> ValidateMeshProgram(Bytes bytes, std::size_t count)
        {
            if (count % 2 != 0)
            {
                return ContainerError::InvalidStageCombination;
            }
            for (std::size_t i = 0; i < count; i += 2)
            {
                const auto fragment = ReadEntry(bytes, wire::Record(bytes, i));
                const auto mesh = ReadEntry(bytes, wire::Record(bytes, i + 1));
                auto expected = fragment.key;
                expected.stage = ShaderStage::Mesh;
                if (fragment.key.stage != ShaderStage::Fragment || mesh.key != expected)
                {
                    return ContainerError::InvalidStageCombination;
                }
                if (!mesh.maxOutputVertices || !mesh.maxOutputPrimitives ||
                    fragment.maxOutputVertices || fragment.maxOutputPrimitives)
                {
                    return ContainerError::InvalidMeshOutput;
                }
                const auto compatible = [](auto a, auto b) { return !a || !b || a == b; };
                if (!ValidBlocks(mesh) || !ValidBlocks(fragment) ||
                    !compatible(mesh.passSizeBytes, fragment.passSizeBytes) ||
                    !compatible(mesh.pushSizeBytes, fragment.pushSizeBytes))
                {
                    return ContainerError::InvalidBindingLayout;
                }
            }
            return std::nullopt;
        }

        bool IsUtf8(std::string_view text)
        {
            while (!text.empty())
            {
                const auto lead = static_cast<unsigned char>(text.front());
                text.remove_prefix(1);
                if (lead == 0)
                {
                    return false;
                }
                if (lead < 0x80)
                {
                    continue;
                }
                std::size_t count;
                std::uint32_t codePoint;
                std::uint32_t minimum;
                if (lead >= 0xc2 && lead <= 0xdf)
                {
                    count = 1;
                    codePoint = lead & 0x1f;
                    minimum = 0x80;
                }
                else if (lead >= 0xe0 && lead <= 0xef)
                {
                    count = 2;
                    codePoint = lead & 0x0f;
                    minimum = 0x800;
                }
                else if (lead >= 0xf0 && lead <= 0xf4)
                {
                    count = 3;
                    codePoint = lead & 0x07;
                    minimum = 0x10000;
                }
                else
                {
                    return false;
                }
                if (count > text.size())
                {
                    return false;
                }
                for (const char ch : text.substr(0, count))
                {
                    const auto byte = static_cast<unsigned char>(ch);
                    if ((byte & 0xc0) != 0x80)
                    {
                        return false;
                    }
                    codePoint = (codePoint << 6) | (byte & 0x3f);
                }
                if (codePoint < minimum || codePoint > 0x10ffff ||
                    (codePoint >= 0xd800 && codePoint <= 0xdfff))
                {
                    return false;
                }
                text.remove_prefix(count);
            }
            return true;
        }

        std::optional<ContainerError> Validate(Bytes bytes)
        {
            if (bytes.size() < wire::kHeaderSize)
            {
                return ContainerError::Truncated;
            }
            if (Read<std::uint32_t>(bytes, wire::kMagicOffset) != wire::kMagic)
            {
                return ContainerError::InvalidMagic;
            }
            const auto version = Read<std::uint32_t>(bytes, wire::kVersionOffset);
            if (version != wire::kOriginalVersion && version != kContainerFormatVersion)
            {
                return ContainerError::UnsupportedVersion;
            }
            const std::uint64_t declaredSize = Read<std::uint64_t>(bytes, wire::kSizeOffset);
            if (declaredSize > bytes.size())
            {
                return ContainerError::Truncated;
            }
            if (declaredSize != bytes.size())
            {
                return ContainerError::InvalidSize;
            }
            const std::size_t count = Read<std::uint32_t>(bytes, wire::kEntryCountOffset);
            const auto stride = wire::EntrySize(version);
            if (count == 0 || count > (bytes.size() - wire::kHeaderSize) / stride)
            {
                return ContainerError::InvalidDirectory;
            }
            std::size_t cursor = wire::kHeaderSize + count * stride;
            const std::size_t slangSize = Read<std::uint32_t>(bytes, wire::kSlangVersionSizeOffset);
            const std::size_t dxcSize = Read<std::uint32_t>(bytes, wire::kDxcVersionSizeOffset);
            if (slangSize == 0 || slangSize > bytes.size() - cursor ||
                dxcSize > bytes.size() - cursor - slangSize ||
                !IsUtf8(wire::Text(bytes.subspan(cursor, slangSize))) ||
                !IsUtf8(wire::Text(bytes.subspan(cursor + slangSize, dxcSize))))
            {
                return ContainerError::InvalidProvenance;
            }
            cursor += slangSize + dxcSize;

            std::optional<ShaderKey> previous;
            bool hasDxil = false;
            for (std::size_t i = 0; i < count; ++i)
            {
                const Bytes record = wire::Record(bytes, i);
                const ShaderKey key = wire::ReadKey(record);
                if (!IsKnown(key) ||
                    (version == wire::kOriginalVersion && key.stage == ShaderStage::Mesh))
                {
                    return ContainerError::UnknownKey;
                }
                if (previous && key <= *previous)
                {
                    return key == *previous ? ContainerError::DuplicateKey
                                            : ContainerError::UnsortedDirectory;
                }
                previous = key;
                hasDxil |= key.profile == TargetProfile::D3d12Sm66;

                const ByteRange name = NameRange(record);
                const ByteRange code = BytecodeRange(record);
                for (const ByteRange range : {name, code})
                {
                    const auto end = core::TryAdd(range.offset, range.size);
                    if (!end)
                    {
                        return ContainerError::RangeOverflow;
                    }
                    if (*end > bytes.size())
                    {
                        return ContainerError::OutOfBounds;
                    }
                }
                if (name.size == 0 || !IsUtf8(wire::Text(Slice(bytes, name))))
                {
                    return ContainerError::InvalidEntryPoint;
                }
                if (code.size == 0 || code.offset % wire::kBytecodeAlignment != 0 ||
                    (key.profile == TargetProfile::VulkanSpirv16 &&
                     code.size % wire::kBytecodeAlignment != 0))
                {
                    return ContainerError::InvalidBytecode;
                }
                const auto group = ThreadGroup(record);
                if ((key.stage == ShaderStage::Compute || key.stage == ShaderStage::Mesh)
                        ? std::ranges::find(group, std::uint32_t{0}) != group.end()
                        : group != std::array<std::uint32_t, 3>{})
                {
                    return ContainerError::InvalidThreadGroup;
                }
                const auto nameEnd = static_cast<std::size_t>(name.offset + name.size);
                const auto padding = wire::Padding(nameEnd);
                if (name.offset != cursor || padding > bytes.size() - nameEnd ||
                    code.offset != nameEnd + padding ||
                    std::ranges::any_of(bytes.subspan(nameEnd, padding),
                                        [](std::byte value) { return value != std::byte{}; }))
                {
                    return ContainerError::InvalidDirectory;
                }
                cursor = static_cast<std::size_t>(code.offset + code.size);
            }
            if (hasDxil != (dxcSize != 0))
            {
                return ContainerError::InvalidProvenance;
            }
            if (version != wire::kOriginalVersion)
            {
                if (bytes.size() - cursor != sizeof(std::uint64_t))
                {
                    return ContainerError::InvalidSize;
                }
                if (auto error = ValidateMeshProgram(bytes, count))
                {
                    return error;
                }
                // A changed output bound can still be a legal integer. Check the metadata
                // and its bytecode together before exposing either to the caller.
                auto hash = core::kFnv1aOffsetBasis;
                core::AppendFnv1aBytes(hash, bytes.first(cursor));
                if (hash != Read<std::uint64_t>(bytes, cursor))
                {
                    return ContainerError::ChecksumMismatch;
                }
            }
            else if (cursor != bytes.size())
            {
                return ContainerError::InvalidSize;
            }
            return std::nullopt;
        }
    }

    std::string_view DescribeContainerError(ContainerError error)
    {
        switch (error)
        {
        case ContainerError::Truncated:
            return "container is truncated";
        case ContainerError::InvalidMagic:
            return "invalid container magic";
        case ContainerError::UnsupportedVersion:
            return "unsupported container format version";
        case ContainerError::InvalidSize:
            return "container size does not match its contents";
        case ContainerError::InvalidDirectory:
            return "invalid directory or payload placement";
        case ContainerError::UnknownKey:
            return "unknown profile, binding strategy, or stage";
        case ContainerError::DuplicateKey:
            return "duplicate directory key";
        case ContainerError::UnsortedDirectory:
            return "directory keys are out of order";
        case ContainerError::RangeOverflow:
            return "directory byte range overflows";
        case ContainerError::OutOfBounds:
            return "directory byte range is outside the container";
        case ContainerError::InvalidEntryPoint:
            return "entry point must be nonempty UTF-8 without NUL";
        case ContainerError::InvalidBytecode:
            return "invalid bytecode length or alignment";
        case ContainerError::InvalidThreadGroup:
            return "invalid thread group size for shader stage";
        case ContainerError::InvalidProvenance:
            return "invalid compiler provenance";
        case ContainerError::ProgramMismatch:
            return "program ID does not match";
        case ContainerError::LayoutMismatch:
            return "shared data layout signature does not match";
        case ContainerError::EntryNotFound:
            return "requested shader entry was not found";
        case ContainerError::InvalidStageCombination:
            return "mesh programs require exactly mesh and fragment per target and variant";
        case ContainerError::InvalidMeshOutput:
            return "invalid mesh output bounds for shader stage";
        case ContainerError::InvalidBindingLayout:
            return "invalid binding block sizes for shader program";
        case ContainerError::ChecksumMismatch:
            return "container checksum mismatch";
        }
        return "unknown shader container error";
    }

    std::variant<ShaderContainer, ContainerError> ShaderContainer::Open(Bytes bytes)
    {
        if (auto error = Validate(bytes))
        {
            return *error;
        }
        return ShaderContainer(bytes);
    }

    std::uint32_t ShaderContainer::GetVersion() const
    {
        return Read<std::uint32_t>(m_Bytes, wire::kVersionOffset);
    }

    ShaderIdentity ShaderContainer::GetIdentity() const
    {
        return {Read<std::uint64_t>(m_Bytes, wire::kProgramIdOffset),
                Read<std::uint64_t>(m_Bytes, wire::kLayoutSignatureOffset)};
    }

    ShaderProvenance ShaderContainer::GetProvenance() const
    {
        const auto strings =
            m_Bytes.subspan(wire::kHeaderSize + GetEntryCount() * wire::EntrySize(GetVersion()));
        const auto slangSize = Read<std::uint32_t>(m_Bytes, wire::kSlangVersionSizeOffset);
        const auto dxcSize = Read<std::uint32_t>(m_Bytes, wire::kDxcVersionSizeOffset);
        return {wire::Text(strings.first(slangSize)),
                wire::Text(strings.subspan(slangSize, dxcSize)),
                Read<std::uint64_t>(m_Bytes, wire::kCompilerOptionsHashOffset),
                Read<std::uint64_t>(m_Bytes, wire::kSourceHashOffset)};
    }

    std::size_t ShaderContainer::GetEntryCount() const
    {
        return Read<std::uint32_t>(m_Bytes, wire::kEntryCountOffset);
    }

    std::optional<ShaderEntry> ShaderContainer::GetEntry(std::size_t index) const
    {
        if (index >= GetEntryCount())
        {
            return std::nullopt;
        }
        return ReadEntry(m_Bytes, wire::Record(m_Bytes, index));
    }

    std::variant<ShaderEntry, ContainerError> ShaderContainer::FindEntry(ShaderIdentity expected,
                                                                         const ShaderKey& key) const
    {
        const ShaderIdentity actual = GetIdentity();
        if (expected.programId != actual.programId)
        {
            return ContainerError::ProgramMismatch;
        }
        if (expected.layoutSignature != actual.layoutSignature)
        {
            return ContainerError::LayoutMismatch;
        }
        std::size_t first = 0;
        std::size_t last = GetEntryCount();
        while (first < last)
        {
            const std::size_t middle = first + (last - first) / 2;
            const auto entry = *GetEntry(middle);
            if (entry.key == key)
            {
                return entry;
            }
            if (entry.key < key)
            {
                first = middle + 1;
            }
            else
            {
                last = middle;
            }
        }
        return ContainerError::EntryNotFound;
    }
}
