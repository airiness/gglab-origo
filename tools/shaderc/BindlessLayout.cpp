#include "BindlessLayout.h"
#include "SharedLayout.h"

#include <origo/shader/BindlessAbi.h>

#include <stdexcept>

namespace origo::shaderc
{
    namespace
    {
        using Kind = slang::TypeReflection::Kind;
        using Category = slang::ParameterCategory;
        using Type = slang::TypeLayoutReflection;
        namespace abi = shader::bindless;

        std::size_t PushWords(Type& type)
        {
            constexpr auto wordBytes = sizeof(std::uint32_t);
            switch (type.getKind())
            {
            case Kind::Struct:
            {
                std::size_t used = 0;
                for (unsigned index = 0; index < type.getFieldCount(); ++index)
                {
                    auto* field = type.getFieldByIndex(index);
                    if (field->getOffset() != used)
                    {
                        throw std::runtime_error(
                            "Bindless push block must explicitly declare its padding");
                    }
                    used += PushWords(*field->getTypeLayout());
                    if (used > abi::kPushDataSizeBytes)
                    {
                        break;
                    }
                }
                if (used && used == type.getSize())
                {
                    return used;
                }
                break;
            }
            case Kind::Array:
            {
                const auto count = type.getElementCount();
                const auto element = PushWords(*type.getElementTypeLayout());
                if (count && count <= abi::kPushDataSizeBytes / element &&
                    type.getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM) == element &&
                    type.getSize() == count * element)
                {
                    return count * element;
                }
                break;
            }
            case Kind::Scalar:
            case Kind::Vector:
            {
                using Scalar = slang::TypeReflection::ScalarType;
                const auto scalar = type.getScalarType();
                const auto size =
                    type.getKind() == Kind::Scalar ? wordBytes : wordBytes * type.getColumnCount();
                if ((scalar == Scalar::UInt32 || scalar == Scalar::Int32 ||
                     scalar == Scalar::Float32) &&
                    size != 0 && size == type.getSize())
                {
                    return size;
                }
                break;
            }
            default:
                break;
            }
            throw std::runtime_error("Bindless push block requires explicitly packed 32-bit words");
        }

        bool IsVarying(slang::VariableLayoutReflection& parameter)
        {
            for (unsigned index = 0; index < parameter.getCategoryCount(); ++index)
            {
                const auto category = parameter.getCategoryByIndex(index);
                if (category != Category::VaryingInput && category != Category::VaryingOutput)
                {
                    return false;
                }
            }
            return true;
        }

        bool HasCategory(slang::VariableLayoutReflection& parameter, Category expected)
        {
            for (unsigned index = 0; index < parameter.getCategoryCount(); ++index)
            {
                if (parameter.getCategoryByIndex(index) == expected)
                {
                    return true;
                }
            }
            return false;
        }

        void AddParameter(BindlessBlocks& blocks, slang::VariableLayoutReflection& parameter,
                          shader::TargetProfile profile, bool entryPoint)
        {
            auto* type = parameter.getTypeLayout();
            if (type->getKind() != Kind::ConstantBuffer)
            {
                if (entryPoint && IsVarying(parameter))
                {
                    return;
                }
                throw std::runtime_error("Unexpected traditional binding '" +
                                         std::string(parameter.getName()) +
                                         "' in bindless program");
            }
            bool push = false;
            const bool spirv = profile == shader::TargetProfile::VulkanSpirv16;
            const auto category = parameter.getCategory();
            if (spirv && HasCategory(parameter, Category::PushConstantBuffer))
            {
                // Slang reflects the explicit HLSL register on this declaration as an
                // additional slot even when the SPIR-V variable uses PushConstant storage.
                if (parameter.getOffset(Category::PushConstantBuffer) !=
                    abi::kVulkanPushOffsetBytes)
                {
                    throw std::runtime_error("Bindless push block must start at byte zero");
                }
                push = true;
            }
            else
            {
                const auto expected =
                    spirv ? Category::DescriptorTableSlot : Category::ConstantBuffer;
                const auto space = parameter.getBindingSpace(expected);
                const auto slot = parameter.getOffset(expected);
                const auto passSpace =
                    spirv ? abi::kVulkanPassSet : abi::kD3d12ConstantRegisterSpace;
                const auto passSlot = spirv ? abi::kVulkanPassBinding : abi::kD3d12PassRegister;
                push = !spirv && slot == abi::kD3d12PushRegister;
                if (category != expected || space != passSpace || (!push && slot != passSlot))
                {
                    throw std::runtime_error("Bindless parameter '" +
                                             std::string(parameter.getName()) +
                                             "' occupies a binding outside the ABI");
                }
            }
            auto& block = push ? blocks.push : blocks.pass;
            if (block)
            {
                throw std::runtime_error("Multiple declarations occupy one bindless constant slot");
            }
            auto* element = type->getElementTypeLayout();
            if (!element || element->getKind() != Kind::Struct)
            {
                throw std::runtime_error("Bindless constants require a shared struct");
            }
            auto* attribute = element->getType()->findUserAttributeByName("OrigoShared");
            std::size_t length = 0;
            const auto* name = attribute ? attribute->getArgumentValueString(0, &length) : nullptr;
            if (!name || length == 0)
            {
                throw std::runtime_error("Bindless constant struct is missing OrigoShared");
            }
            const std::string sharedType(name, length);
            const auto size =
                push ? PushWords(*element) : GetSharedConstantSize(*element, sharedType);
            if (size == 0 || size > (push ? abi::kPushDataSizeBytes : abi::kMaxPassConstantBytes))
            {
                throw std::runtime_error("Bindless constant block exceeds the ABI size limit");
            }
            block = BindlessBlock{sharedType, static_cast<std::uint32_t>(size)};
        }

        void MatchSlot(std::optional<BindlessBlock>& expected,
                       const std::optional<BindlessBlock>& actual)
        {
            if (!expected)
            {
                expected = actual;
            }
            else if (actual && expected != actual)
            {
                throw std::runtime_error(
                    "Shader stages disagree on the layout of a bindless constant slot");
            }
        }
    }

    std::vector<BindlessBlocks> ValidateBindlessLayout(slang::ProgramLayout& layout,
                                                       shader::TargetProfile profile)
    {
        BindlessBlocks global;
        for (unsigned index = 0; index < layout.getParameterCount(); ++index)
        {
            AddParameter(global, *layout.getParameterByIndex(index), profile, false);
        }
        BindlessBlocks shared;
        std::vector<BindlessBlocks> entries;
        for (SlangUInt index = 0; index < layout.getEntryPointCount(); ++index)
        {
            auto* entry = layout.getEntryPointByIndex(index);
            auto blocks = global;
            for (unsigned parameter = 0; parameter < entry->getParameterCount(); ++parameter)
            {
                AddParameter(blocks, *entry->getParameterByIndex(parameter), profile, true);
            }
            MatchSlot(shared.pass, blocks.pass);
            MatchSlot(shared.push, blocks.push);
            entries.push_back(std::move(blocks));
        }
        return entries;
    }
}
