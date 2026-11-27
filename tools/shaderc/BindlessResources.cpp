#include "BindlessResources.h"

#include <origo/shader/BindlessAbi.h>

#include <slang-com-ptr.h>

#include <format>
#include <map>
#include <ranges>
#include <stdexcept>

namespace origo::shaderc
{
    namespace
    {
        constexpr std::string_view kResourceHeap = "GetDynamicResourceHeap(";
        constexpr std::string_view kLoadResource = "LoadResourceDescriptorFromHeap(";
        constexpr std::string_view kLoadSampler = "LoadSamplerDescriptorFromHeap(";
        constexpr std::string_view kExport = "[export(\"";
        constexpr std::string_view kNameHint = "[nameHint(\"";
        constexpr std::string_view kAnnotationEnd = "\")]";
        constexpr std::string_view kStruct = "struct ";
        constexpr std::string_view kOperationSeparator = "\t= ";
        constexpr std::string_view kTypeSeparator = "\t: ";
        constexpr std::string_view kIrDumpEnd = "\n###\n";

        std::string_view Trim(std::string_view text)
        {
            const auto first = text.find_first_not_of(" \t\r");
            return first == text.npos
                       ? std::string_view{}
                       : text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
        }

        struct HeapUse
        {
            std::string_view type;
            bool sampler;
        };

        struct RecordIdentity
        {
            std::string_view linkage;
            std::string_view name;
        };

        HeapUse GetHeapUse(std::string_view type, std::string_view op, bool spirv)
        {
            if (!spirv && !op.starts_with(kResourceHeap))
            {
                return {type, op.starts_with(kLoadSampler)};
            }
            constexpr std::string_view array = "UnsizedArray(";
            static const auto samplerHeap =
                std::format("{}{} : UInt)", kResourceHeap, shader::bindless::kVulkanSamplerBinding);
            static const auto resourceHeap = std::format("{}{} : UInt)", kResourceHeap,
                                                         shader::bindless::kVulkanResourceBinding);
            if (spirv && type.starts_with(array) && type.ends_with(')'))
            {
                const auto element = type.substr(array.size(), type.size() - array.size() - 1);
                if (op == samplerHeap)
                {
                    return {element, true};
                }
                if (op == resourceHeap)
                {
                    return {element, false};
                }
            }
            throw std::runtime_error("Bindless resource heap is outside the v1 ABI");
        }

        void CheckHeapUse(const HeapUse& use, shader::ShaderStage stage,
                          const BindlessRecordTypes& records,
                          const std::map<std::string_view, RecordIdentity>& structures)
        {
            if (use.sampler && use.type == "SamplerState")
            {
                return;
            }
            // In the pinned Slang IR, float4 and the 2D shape are followed by the array,
            // multisample, sample count, access, shadow, combined sampler and format operands.
            // The zero values select a plain, read-only Texture2D with an unspecified format.
            constexpr std::string_view sampledTexture2dPrefix =
                "TextureType(Vec(Float, 4 : Int), TextureShape2DType, "
                "0 : Int, 0 : Int, 0 : Int, 0 : Int, 0 : Int, 0 : Int, 0 : Int, ";
            if (!use.sampler &&
                (use.type == "ByteAddressBuffer" || use.type.starts_with(sampledTexture2dPrefix)))
            {
                return;
            }
            constexpr std::string_view srv = "StructuredBuffer(";
            constexpr std::string_view uav = "RWStructuredBuffer(";
            const bool writable = use.type.starts_with(uav);
            if (use.sampler || (!writable && !use.type.starts_with(srv)))
            {
                throw std::runtime_error("Resource type is outside the bindless v1 ABI: " +
                                         std::string(use.type));
            }
            if (writable && stage != shader::ShaderStage::Compute)
            {
                throw std::runtime_error("Bindless structured UAV access requires a compute entry");
            }

            auto args = use.type.substr(writable ? uav.size() : srv.size());
            const auto separator = args.find(',');
            if (separator == args.npos || !args.substr(separator).starts_with(", DefaultLayout, "))
            {
                throw std::runtime_error(
                    "Bindless structured records require the default layout: " +
                    std::string(use.type));
            }
            auto record = args.substr(0, separator);
            if (record == "UInt")
            {
                if (records.contains(record))
                {
                    return;
                }
                record = "uint";
            }
            else if (const auto it = structures.find(record); it != structures.end())
            {
                if (records.contains(it->second.linkage))
                {
                    return;
                }
                record = it->second.name.empty() ? record : it->second.name;
            }
            if (record.starts_with('%'))
            {
                record.remove_prefix(1);
            }
            throw std::runtime_error("Bindless structured record '" + std::string(record) +
                                     "' is missing from bindlessStructuredTypes");
        }
    }

    BindlessRecordTypes GetBindlessRecordTypes(slang::ProgramLayout& layout,
                                               const std::vector<std::string>& names)
    {
        BindlessRecordTypes records;
        for (const auto& name : names)
        {
            if (name == "uint")
            {
                records.emplace("UInt");
                continue;
            }
            auto* type = layout.findTypeByName(name.c_str());
            Slang::ComPtr<slang::IBlob> identity;
            if (!type ||
                SLANG_FAILED(
                    layout.getSession()->getTypeRTTIMangledName(type, identity.writeRef())) ||
                !identity)
            {
                throw std::runtime_error("Cannot identify bindless structured type '" + name + "'");
            }
            records.emplace(static_cast<const char*>(identity->getBufferPointer()));
        }
        return records;
    }

    BindlessCodegenDiagnostics SplitBindlessDiagnostics(std::string_view diagnostics)
    {
        const std::string start = std::string("### BEFORE ") + kBindlessResourcePass + ":\n";
        const auto begin = diagnostics.find(start);
        const auto end = begin == diagnostics.npos
                             ? diagnostics.npos
                             : diagnostics.find(kIrDumpEnd, begin + start.size());
        if (end == diagnostics.npos)
        {
            return {{}, diagnostics, {}};
        }
        return {diagnostics.substr(begin + start.size(), end - begin - start.size()),
                diagnostics.substr(0, begin), diagnostics.substr(end + kIrDumpEnd.size())};
    }

    bool ValidateBindlessResources(std::string_view ir, const shader::ShaderKey& key,
                                   const BindlessRecordTypes& records)
    {
        const bool spirv = key.profile == shader::TargetProfile::VulkanSpirv16;
        std::map<std::string_view, RecordIdentity> structures;
        std::vector<HeapUse> uses;
        RecordIdentity identity;
        for (const auto& raw : ir | std::views::split('\n'))
        {
            const auto line = Trim(std::string_view(raw.begin(), raw.end()));
            if (line.starts_with(kExport) && line.ends_with(kAnnotationEnd))
            {
                identity.linkage = line.substr(kExport.size(), line.size() - kExport.size() -
                                                                   kAnnotationEnd.size());
            }
            else if (line.starts_with(kNameHint) && line.ends_with(kAnnotationEnd))
            {
                identity.name = line.substr(kNameHint.size(),
                                            line.size() - kNameHint.size() - kAnnotationEnd.size());
            }
            else if (line.starts_with(kStruct))
            {
                const auto symbol = line.substr(kStruct.size());
                structures.emplace(symbol.substr(0, symbol.find_first_of(" \t:")), identity);
                identity = {};
            }
            else if (!line.starts_with('['))
            {
                identity = {};
            }

            const auto operation = line.find(kOperationSeparator);
            if (!line.starts_with("let ") || operation == line.npos)
            {
                continue;
            }
            const auto op = line.substr(operation + kOperationSeparator.size());
            if (op.starts_with(kResourceHeap) || op.starts_with(kLoadResource) ||
                op.starts_with(kLoadSampler))
            {
                const auto type = line.find(kTypeSeparator);
                if (type == line.npos || type >= operation)
                {
                    throw std::runtime_error("Cannot read Slang's bindless resource type");
                }
                const auto typeStart = type + kTypeSeparator.size();
                uses.push_back(
                    GetHeapUse(line.substr(typeStart, operation - typeStart), op, spirv));
            }
        }
        for (const auto& use : uses)
        {
            CheckHeapUse(use, key.stage, records, structures);
        }
        return !uses.empty();
    }
}
