#include <origo/shader/ShaderContainerWriter.h>

#include "ShaderContainerFormat.h"
#include "ShaderVersions.h"

#include <origo/core/Fnv1a.h>

#include <algorithm>
#include <limits>

namespace origo::shader
{
    namespace
    {
        void AppendText(std::vector<std::byte>& bytes, std::string_view text)
        {
            const auto data = std::as_bytes(std::span(text));
            bytes.insert(bytes.end(), data.begin(), data.end());
        }
    }

    std::variant<std::vector<std::byte>, ContainerError>
    EncodeShaderContainer(ShaderIdentity identity, ShaderProvenance provenance,
                          std::span<const ShaderEntry> entries)
    {
        constexpr auto maxU32 = (std::numeric_limits<std::uint32_t>::max)();
        if (entries.empty() || entries.size() > maxU32)
        {
            return ContainerError::InvalidDirectory;
        }
        if (provenance.slangVersion.size() > maxU32 || provenance.dxcVersion.size() > maxU32)
        {
            return ContainerError::InvalidProvenance;
        }
        const bool mesh = std::ranges::any_of(entries, [](const ShaderEntry& entry)
                                              { return entry.key.stage == ShaderStage::Mesh; });
        const auto version = mesh ? kContainerFormatVersion : wire::kOriginalVersion;
        const auto stride = wire::EntrySize(version);
        std::vector<std::byte> bytes;
        if (entries.size() > (bytes.max_size() - wire::kHeaderSize) / stride)
        {
            return ContainerError::RangeOverflow;
        }
        std::vector<ShaderEntry> ordered(entries.begin(), entries.end());
        std::ranges::sort(ordered, {}, &ShaderEntry::key);

        bytes.resize(wire::kHeaderSize + ordered.size() * stride);
        wire::Store(bytes, wire::kMagicOffset, wire::kMagic);
        wire::Store(bytes, wire::kVersionOffset, version);
        wire::Store(bytes, wire::kProgramIdOffset, identity.programId);
        wire::Store(bytes, wire::kLayoutSignatureOffset, identity.layoutSignature);
        wire::Store(bytes, wire::kCompilerOptionsHashOffset, provenance.compilerOptionsHash);
        wire::Store(bytes, wire::kSourceHashOffset, provenance.sourceHash);
        wire::Store(bytes, wire::kEntryCountOffset, static_cast<std::uint32_t>(ordered.size()));
        wire::Store(bytes, wire::kSlangVersionSizeOffset,
                    static_cast<std::uint32_t>(provenance.slangVersion.size()));
        wire::Store(bytes, wire::kDxcVersionSizeOffset,
                    static_cast<std::uint32_t>(provenance.dxcVersion.size()));
        AppendText(bytes, provenance.slangVersion);
        AppendText(bytes, provenance.dxcVersion);

        for (std::size_t i = 0; i < ordered.size(); ++i)
        {
            const auto& entry = ordered[i];
            if (entry.entryPoint.size() > maxU32)
            {
                return ContainerError::InvalidEntryPoint;
            }
            if (entry.entryPoint.size() > bytes.max_size() - bytes.size())
            {
                return ContainerError::RangeOverflow;
            }
            const auto nameEnd = bytes.size() + entry.entryPoint.size();
            const auto padding = wire::Padding(nameEnd);
            if (padding > bytes.max_size() - nameEnd ||
                entry.bytecode.size() > bytes.max_size() - nameEnd - padding)
            {
                return ContainerError::RangeOverflow;
            }
            auto record = std::span(bytes).subspan(wire::kHeaderSize + i * stride, stride);
            if (mesh)
            {
                wire::Store(record, wire::kMaxVerticesOffset, entry.maxOutputVertices);
                wire::Store(record, wire::kMaxPrimitivesOffset, entry.maxOutputPrimitives);
                wire::Store(record, wire::kPassBytesOffset, entry.passSizeBytes);
                wire::Store(record, wire::kPushBytesOffset, entry.pushSizeBytes);
            }
            else if (entry.maxOutputVertices || entry.maxOutputPrimitives)
            {
                return ContainerError::InvalidMeshOutput;
            }
            else if (entry.passSizeBytes || entry.pushSizeBytes)
            {
                return ContainerError::InvalidBindingLayout;
            }
            wire::Store(record, wire::kProfileOffset,
                        static_cast<std::uint32_t>(entry.key.profile));
            wire::Store(record, wire::kBindingOffset,
                        static_cast<std::uint32_t>(entry.key.binding));
            wire::Store(record, wire::kVariantOffset, entry.key.variantId);
            wire::Store(record, wire::kStageOffset, static_cast<std::uint32_t>(entry.key.stage));
            for (std::size_t axis = 0; axis < entry.threadGroupSize.size(); ++axis)
            {
                wire::Store(record, wire::kGroupSizeOffset + sizeof(std::uint32_t) * axis,
                            entry.threadGroupSize[axis]);
            }
            wire::Store(record, wire::kNameSizeOffset,
                        static_cast<std::uint32_t>(entry.entryPoint.size()));
            wire::Store(record, wire::kNameOffset, static_cast<std::uint64_t>(bytes.size()));
            wire::Store(record, wire::kBytecodeOffset,
                        static_cast<std::uint64_t>(nameEnd + padding));
            wire::Store(record, wire::kBytecodeSizeOffset,
                        static_cast<std::uint64_t>(entry.bytecode.size()));
            AppendText(bytes, entry.entryPoint);
            bytes.resize(nameEnd + padding);
            bytes.insert(bytes.end(), entry.bytecode.begin(), entry.bytecode.end());
        }
        const auto payloadEnd = bytes.size();
        if (mesh)
        {
            if (sizeof(std::uint64_t) > bytes.max_size() - payloadEnd)
            {
                return ContainerError::RangeOverflow;
            }
            bytes.resize(payloadEnd + sizeof(std::uint64_t));
        }
        wire::Store(bytes, wire::kSizeOffset, static_cast<std::uint64_t>(bytes.size()));
        if (mesh)
        {
            auto hash = core::kFnv1aOffsetBasis;
            core::AppendFnv1aBytes(hash, std::span(bytes).first(payloadEnd));
            wire::Store(bytes, payloadEnd, hash);
        }
        const auto validated = ShaderContainer::Open(bytes);
        if (const auto* error = std::get_if<ContainerError>(&validated))
        {
            return *error;
        }
        return bytes;
    }
}
