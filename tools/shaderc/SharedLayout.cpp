#include "SharedLayout.h"

#include "Fnv1a.h"

#include "Manifest.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/core/Require.h>

#include <optional>
#include <stdexcept>

namespace origo::shaderc
{
    namespace
    {
        using Kind = slang::TypeReflection::Kind;
        using Type = slang::TypeLayoutReflection;
        constexpr std::uint64_t kScalarSize = 4;
        constexpr char kSizeOverflow[] = "Shared layout size overflows";
        constexpr char kStrideOverflow[] = "Shared layout stride overflows";

        std::uint64_t FixedSize(std::size_t value, std::string_view path)
        {
            if (value >= SLANG_UNKNOWN_SIZE)
            {
                throw std::runtime_error(std::string(path) + " has an unknown or unbounded size");
            }
            return value;
        }

        std::string Name(Type& type)
        {
            auto* marker = type.getType()->findUserAttributeByName("OrigoShared");
            if (!marker)
            {
                return {};
            }
            std::size_t size = 0;
            const char* value = marker->getArgumentValueString(0, &size);
            if (!value)
            {
                throw std::runtime_error("OrigoShared requires the qualified C++ type name");
            }
            std::string_view rest(value, size);
            while (true)
            {
                const auto split = rest.find("::");
                if (!IsIdentifier(rest.substr(0, split)))
                {
                    throw std::runtime_error("Invalid C++ type name in OrigoShared");
                }
                if (split == std::string_view::npos)
                {
                    return std::string(value, size);
                }
                rest.remove_prefix(split + 2);
            }
        }

        LayoutScalar GetScalar(Type& type, const std::string& path)
        {
            using Scalar = slang::TypeReflection::ScalarType;
            switch (type.getScalarType())
            {
            case Scalar::Float32:
                return LayoutScalar::Float;
            case Scalar::Int32:
                return LayoutScalar::Int;
            case Scalar::UInt32:
                return LayoutScalar::Uint;
            default:
                throw std::runtime_error(path + " must use a 32-bit float, int or uint");
            }
        }

        struct Reflected
        {
            LayoutNode node;
            std::uint64_t usedBytes{};
        };

        Reflected Reflect(Type& type, const std::string& path)
        {
            Reflected reflected;
            auto& node = reflected.node;
            const std::uint64_t rawSize = FixedSize(type.getSize(), path);
            switch (type.getKind())
            {
            case Kind::Scalar:
                node.kind = LayoutKind::Scalar;
                node.scalar = GetScalar(type, path);
                node.size = kScalarSize;
                reflected.usedBytes = node.size;
                break;
            case Kind::Vector:
                node.kind = LayoutKind::Vector;
                node.scalar = GetScalar(type, path);
                node.columns = type.getColumnCount();
                if (node.columns < 2 || node.columns > 4)
                {
                    throw std::runtime_error(path + " must have two to four vector components");
                }
                node.size = kScalarSize * node.columns;
                reflected.usedBytes = node.size;
                break;
            case Kind::Matrix:
            {
                node.kind = LayoutKind::Matrix;
                node.scalar = GetScalar(type, path);
                node.rows = type.getRowCount();
                node.columns = type.getColumnCount();
                node.columnMajor = type.getMatrixLayoutMode() == SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
                auto* vector = type.getElementTypeLayout();
                if (!node.columnMajor || node.scalar != LayoutScalar::Float || node.rows != 4 ||
                    node.columns != 4 || !vector)
                {
                    throw std::runtime_error(path + " must be a column-major float4x4");
                }
                node.stride = FixedSize(vector->getStride(), path);
                const auto size = core::TryMultiply(node.columns, node.stride);
                core::Require(size.has_value(), kStrideOverflow);
                const auto usedBytes = core::TryAdd(*size - node.stride, 4 * kScalarSize);
                core::Require(usedBytes.has_value(), kSizeOverflow);
                node.size = *size;
                reflected.usedBytes = *usedBytes;
                break;
            }
            case Kind::Array:
            {
                node.kind = LayoutKind::Array;
                node.count = FixedSize(type.getElementCount(), path);
                node.stride =
                    FixedSize(type.getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM), path);
                auto* elementType = type.getElementTypeLayout();
                if (node.count == 0 || node.stride == 0 || !elementType)
                {
                    throw std::runtime_error(path +
                                             " must be a fixed-size array with a byte stride");
                }
                auto element = Reflect(*elementType, path + "[]");
                const auto lastOffset = core::TryMultiply(node.count - 1, node.stride);
                core::Require(lastOffset.has_value(), kStrideOverflow);
                const auto usedBytes = core::TryAdd(*lastOffset, element.usedBytes);
                core::Require(usedBytes.has_value(), kSizeOverflow);
                reflected.usedBytes = *usedBytes;
                const auto size = core::TryMultiply(node.count, node.stride);
                core::Require(size.has_value(), kStrideOverflow);
                node.size = *size;
                node.children.push_back(std::move(element.node));
                break;
            }
            case Kind::Struct:
            {
                node.kind = LayoutKind::Struct;
                node.typeName = Name(type);
                if (node.typeName.empty())
                {
                    throw std::runtime_error(path + " is missing OrigoShared");
                }
                const auto alignment = type.getAlignment();
                if (alignment <= 0 ||
                    kSharedStructAlignment % static_cast<std::uint64_t>(alignment) != 0)
                {
                    throw std::runtime_error(path + " requires alignment " +
                                             std::to_string(alignment) +
                                             ", incompatible with the shared alignment of " +
                                             std::to_string(kSharedStructAlignment));
                }
                for (unsigned i = 0; i < type.getFieldCount(); ++i)
                {
                    auto* field = type.getFieldByIndex(i);
                    const std::string fieldName = field->getName();
                    const auto fieldPath = path + "." + fieldName;
                    auto member = Reflect(*field->getTypeLayout(), fieldPath);
                    member.node.fieldName = fieldName;
                    member.node.fieldOffset = FixedSize(field->getOffset(), fieldPath);
                    const auto end = core::TryAdd(member.node.fieldOffset, member.usedBytes);
                    core::Require(end.has_value(), kSizeOverflow);
                    if (*end > reflected.usedBytes)
                    {
                        reflected.usedBytes = *end;
                    }
                    node.children.push_back(std::move(member.node));
                }
                const auto padding =
                    (kSharedStructAlignment - reflected.usedBytes % kSharedStructAlignment) %
                    kSharedStructAlignment;
                const auto size = core::TryAdd(reflected.usedBytes, padding);
                core::Require(size.has_value(), kSizeOverflow);
                node.size = *size;
                break;
            }
            default:
                throw std::runtime_error(path + " has an unsupported shared field type");
            }
            if (reflected.usedBytes == 0 || rawSize < reflected.usedBytes || rawSize > node.size)
            {
                throw std::runtime_error(path + " has an inconsistent reflected byte size " +
                                         std::to_string(rawSize));
            }
            return reflected;
        }

        std::string_view UseName(LayoutUse use)
        {
            return use == LayoutUse::ConstantBuffer ? "ConstantBuffer" : "StructuredBuffer";
        }

        std::optional<std::string> Difference(const LayoutNode& a, const LayoutNode& b,
                                              const std::string& path)
        {
            if (a.typeName != b.typeName)
            {
                return path + " type " + a.typeName + " vs " + b.typeName;
            }
            if (a.children.size() != b.children.size())
            {
                return path + " field count " + std::to_string(a.children.size()) + " vs " +
                       std::to_string(b.children.size());
            }
            // Check sibling offsets before descending into array strides or nested types.
            for (std::size_t i = 0; i < a.children.size(); ++i)
            {
                const auto& x = a.children[i];
                const auto& y = b.children[i];
                if (x.fieldName != y.fieldName)
                {
                    return path + " field " + x.fieldName + " vs " + y.fieldName;
                }
                if (x.fieldOffset != y.fieldOffset)
                {
                    return path + "." + x.fieldName + " offset " + std::to_string(x.fieldOffset) +
                           " vs " + std::to_string(y.fieldOffset);
                }
            }
            struct Property
            {
                const char* name;
                std::uint64_t expected;
                std::uint64_t actual;
            };
            const Property values[]{
                {"kind", static_cast<std::uint64_t>(a.kind), static_cast<std::uint64_t>(b.kind)},
                {"scalar", static_cast<std::uint64_t>(a.scalar),
                 static_cast<std::uint64_t>(b.scalar)},
                {"rows", a.rows, b.rows},
                {"columns", a.columns, b.columns},
                {"column-major", a.columnMajor, b.columnMajor},
                {"array count", a.count, b.count},
                {"stride", a.stride, b.stride},
            };
            for (const auto& [name, expected, actual] : values)
            {
                if (expected != actual)
                {
                    return path + " " + name + " " + std::to_string(expected) + " vs " +
                           std::to_string(actual);
                }
            }
            for (std::size_t i = 0; i < a.children.size(); ++i)
            {
                const auto& field = a.children[i];
                const auto child =
                    field.fieldName.empty() ? path + "[]" : path + "." + field.fieldName;
                if (auto diff = Difference(field, b.children[i], child))
                {
                    return diff;
                }
            }
            if (a.size != b.size)
            {
                return path + " size " + std::to_string(a.size) + " vs " + std::to_string(b.size);
            }
            return std::nullopt;
        }

        std::optional<std::string> UseDifference(const LayoutNode& a, std::uint64_t aRecordStride,
                                                 const LayoutNode& b, std::uint64_t bRecordStride,
                                                 const std::string& path)
        {
            if (auto difference = Difference(a, b, path))
            {
                return difference;
            }
            if (aRecordStride != bRecordStride)
            {
                return path + " record stride " + std::to_string(aRecordStride) + " vs " +
                       std::to_string(bRecordStride);
            }
            return std::nullopt;
        }

        constexpr std::uint64_t kLayoutSignatureEncodingVersion = 1;

        struct LayoutHash
        {
            std::uint64_t value = kFnv1aOffsetBasis;

            void Number(std::uint64_t number)
            {
                for (unsigned i = 0; i < 64; i += 8)
                {
                    AppendFnv1aByte(value, static_cast<unsigned char>(number >> i));
                }
            }

            void Text(std::string_view text)
            {
                Number(text.size());
                for (char byte : text)
                {
                    AppendFnv1aByte(value, static_cast<unsigned char>(byte));
                }
            }

            void Node(const LayoutNode& node)
            {
                Number(static_cast<std::uint64_t>(node.kind));
                Number(static_cast<std::uint64_t>(node.scalar));
                Text(node.typeName);
                Number(node.size);
                Number(node.stride);
                Number(node.rows);
                Number(node.columns);
                Number(node.count);
                Number(node.columnMajor);
                Number(node.children.size());
                for (const auto& child : node.children)
                {
                    Text(child.fieldName);
                    Number(child.fieldOffset);
                    Node(child);
                }
            }
        };
    }

    std::map<SharedLayout::Key, SharedLayout::Use>
    SharedLayout::CollectUses(slang::ProgramLayout& program, const std::string& location,
                              const std::vector<std::string>& bindlessStructuredTypes)
    {
        std::map<Key, Use> reflected;
        const auto add = [&](Type& type, const Key& key, bool checkStride = false)
        {
            const auto& [name, usage] = key;
            const auto description = name + " (" + std::string(UseName(usage)) + ")";
            try
            {
                auto node = Reflect(type, name).node;
                const auto stride =
                    usage == LayoutUse::StructuredBuffer ? FixedSize(type.getStride(), name) : 0;
                if (checkStride && stride != node.size)
                {
                    throw std::runtime_error(name + " has structured record stride " +
                                             std::to_string(stride) + " vs shared size " +
                                             std::to_string(node.size));
                }
                const auto [previous, inserted] = reflected.try_emplace(key);
                if (inserted)
                {
                    previous->second = {std::move(node), stride, location};
                }
                else if (auto difference =
                             UseDifference(previous->second.layout, previous->second.recordStride,
                                           node, stride, name))
                {
                    throw std::runtime_error(*difference);
                }
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error("Shared layout " + description + " [" + location +
                                         "]: " + error.what());
            }
        };
        const auto addParameter = [&](const auto& visit, Type* resource) -> void
        {
            if (!resource)
            {
                return;
            }
            if (resource->getKind() == Kind::Array || resource->getKind() == Kind::ParameterBlock)
            {
                visit(visit, resource->getElementTypeLayout());
                return;
            }
            if (resource->getKind() == Kind::Struct && Name(*resource).empty())
            {
                for (unsigned field = 0; field < resource->getFieldCount(); ++field)
                {
                    visit(visit, resource->getFieldByIndex(field)->getTypeLayout());
                }
                return;
            }
            LayoutUse usage;
            if (resource->getKind() == Kind::ConstantBuffer)
            {
                usage = LayoutUse::ConstantBuffer;
            }
            else if (resource->getKind() == Kind::Resource &&
                     (resource->getResourceShape() & SLANG_RESOURCE_BASE_SHAPE_MASK) ==
                         SLANG_STRUCTURED_BUFFER)
            {
                usage = LayoutUse::StructuredBuffer;
            }
            else
            {
                return;
            }
            auto* element = resource->getElementTypeLayout();
            const auto name = element ? Name(*element) : std::string{};
            if (name.empty())
            {
                return;
            }
            add(*element, {name, usage});
        };
        for (unsigned i = 0; i < program.getParameterCount(); ++i)
        {
            addParameter(addParameter, program.getParameterByIndex(i)->getTypeLayout());
        }
        for (SlangUInt i = 0; i < program.getEntryPointCount(); ++i)
        {
            auto* entry = program.getEntryPointByIndex(i);
            for (unsigned parameter = 0; parameter < entry->getParameterCount(); ++parameter)
            {
                addParameter(addParameter, entry->getParameterByIndex(parameter)->getTypeLayout());
            }
        }

        for (const auto& name : bindlessStructuredTypes)
        {
            auto* type = program.findTypeByName(name.c_str());
            auto* layout =
                type ? program.getTypeLayout(type, slang::LayoutRules::DefaultStructuredBuffer)
                     : nullptr;
            if (!layout)
            {
                throw std::runtime_error("Unknown bindless structured type '" + name + "' [" +
                                         location + "]");
            }
            if (name == "uint" && layout->getKind() == Kind::Scalar &&
                layout->getScalarType() == slang::TypeReflection::ScalarType::UInt32)
            {
                add(*layout, {name, LayoutUse::StructuredBuffer}, true);
                continue;
            }
            const auto sharedName = Name(*layout);
            if (layout->getKind() != Kind::Struct || sharedName.empty())
            {
                throw std::runtime_error("Bindless structured type '" + name +
                                         "' is missing OrigoShared [" + location + "]");
            }
            add(*layout, {sharedName, LayoutUse::StructuredBuffer}, true);
        }
        return reflected;
    }

    std::uint64_t GetSharedConstantSize(slang::TypeLayoutReflection& type, const std::string& name)
    {
        return Reflect(type, name).node.size;
    }

    void SharedLayout::Add(slang::ProgramLayout& program, std::string_view variant,
                           std::string_view profile,
                           const std::vector<std::string>& bindlessStructuredTypes)
    {
        const auto location = std::string(profile) + ", variant '" + std::string(variant) + "'";
        auto reflected = CollectUses(program, location, bindlessStructuredTypes);
        std::set<Key> keys;
        for (const auto& entry : reflected)
        {
            keys.insert(entry.first);
        }

        const auto [previous, inserted] =
            m_Variants.try_emplace(std::string(variant), Variant{keys, std::string(profile)});
        if (!inserted && previous->second.keys != keys)
        {
            const auto reportMissing = [&](const std::set<Key>& from, const std::set<Key>& to)
            {
                for (const auto& [name, use] : from)
                {
                    if (!to.contains({name, use}))
                    {
                        throw std::runtime_error("Shared interface key " + name + " (" +
                                                 std::string(UseName(use)) + ") differs between " +
                                                 previous->second.profile + " and " + location);
                    }
                }
            };
            reportMissing(previous->second.keys, keys);
            reportMissing(keys, previous->second.keys);
        }
        for (auto& [key, use] : reflected)
        {
            const auto [existing, fresh] = m_Uses.try_emplace(key, std::move(use));
            if (fresh)
            {
                continue;
            }
            if (auto difference =
                    UseDifference(existing->second.layout, existing->second.recordStride,
                                  use.layout, use.recordStride, key.first))
            {
                throw std::runtime_error("Shared layout mismatch (" +
                                         std::string(UseName(key.second)) + "): " + *difference +
                                         " [" + existing->second.origin + " vs " + location + "]");
            }
        }
    }

    std::uint64_t SharedLayout::GetSignature() const
    {
        LayoutHash hash;
        hash.Text("OrigoSharedLayout");
        hash.Number(kLayoutSignatureEncodingVersion);
        hash.Number(m_Uses.size());
        for (const auto& [key, use] : m_Uses)
        {
            hash.Text(key.first);
            hash.Number(static_cast<std::uint64_t>(key.second));
            hash.Number(use.recordStride);
            hash.Node(use.layout);
        }
        return hash.value;
    }
}
