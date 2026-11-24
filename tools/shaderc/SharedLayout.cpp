#include "SharedLayout.h"

#include "Manifest.h"

#include <limits>
#include <optional>
#include <stdexcept>

namespace origo::shaderc
{
    namespace
    {
        using Kind = slang::TypeReflection::Kind;
        using Type = slang::TypeLayoutReflection;
        constexpr std::uint64_t kStructAlignment = 16;
        constexpr std::uint64_t kScalarSize = 4;

        std::uint64_t FixedSize(std::size_t value, std::string_view path)
        {
            if (value >= SLANG_UNKNOWN_SIZE)
            {
                throw std::runtime_error(std::string(path) + " has an unknown or unbounded size");
            }
            return value;
        }

        std::uint64_t Add(std::uint64_t a, std::uint64_t b)
        {
            if (b > (std::numeric_limits<std::uint64_t>::max)() - a)
            {
                throw std::runtime_error("Shared layout size overflows");
            }
            return a + b;
        }

        std::uint64_t Multiply(std::uint64_t a, std::uint64_t b)
        {
            if (a != 0 && b > (std::numeric_limits<std::uint64_t>::max)() / a)
            {
                throw std::runtime_error("Shared layout stride overflows");
            }
            return a * b;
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
                node.size = Multiply(node.columns, node.stride);
                reflected.usedBytes = Add(Multiply(node.columns - 1, node.stride), 4 * kScalarSize);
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
                reflected.usedBytes = Add(Multiply(node.count - 1, node.stride), element.usedBytes);
                node.size = Multiply(node.count, node.stride);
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
                if (alignment <= 0 || kStructAlignment % static_cast<std::uint64_t>(alignment) != 0)
                {
                    throw std::runtime_error(path + " requires alignment " +
                                             std::to_string(alignment) +
                                             ", incompatible with the shared alignment of 16");
                }
                for (unsigned i = 0; i < type.getFieldCount(); ++i)
                {
                    auto* field = type.getFieldByIndex(i);
                    const std::string fieldName = field->getName();
                    const auto fieldPath = path + "." + fieldName;
                    auto member = Reflect(*field->getTypeLayout(), fieldPath);
                    member.node.fieldName = fieldName;
                    member.node.fieldOffset = FixedSize(field->getOffset(), fieldPath);
                    const auto end = Add(member.node.fieldOffset, member.usedBytes);
                    if (end > reflected.usedBytes)
                    {
                        reflected.usedBytes = end;
                    }
                    node.children.push_back(std::move(member.node));
                }
                const auto padding =
                    (kStructAlignment - reflected.usedBytes % kStructAlignment) % kStructAlignment;
                node.size = Add(reflected.usedBytes, padding);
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

        struct LayoutHash
        {
            std::uint64_t value = 14695981039346656037ull;

            void Byte(unsigned char byte) { value = (value ^ byte) * 1099511628211ull; }

            void Number(std::uint64_t number)
            {
                for (unsigned i = 0; i < 64; i += 8)
                {
                    Byte(static_cast<unsigned char>(number >> i));
                }
            }

            void Text(std::string_view text)
            {
                Number(text.size());
                for (char byte : text)
                {
                    Byte(static_cast<unsigned char>(byte));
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

        void Assert(std::string& header, const std::string& test, const std::string& message)
        {
            header += "static_assert(" + test + ", \"Shared ABI " + message + "\");\n";
        }

        std::string ScalarName(LayoutScalar scalar)
        {
            switch (scalar)
            {
            case LayoutScalar::Float:
                return "float";
            case LayoutScalar::Int:
                return "std::int32_t";
            case LayoutScalar::Uint:
                return "std::uint32_t";
            default:
                throw std::logic_error("Missing reflected scalar type");
            }
        }

        void AssertType(std::string& header, const LayoutNode& node, const std::string& type,
                        const std::string& path);

        void AssertStruct(std::string& header, const LayoutNode& node)
        {
            const auto type = "::" + node.typeName;
            Assert(header, "std::is_standard_layout_v<" + type + ">",
                   node.typeName + " standard layout");
            Assert(header, "std::is_trivially_copyable_v<" + type + ">",
                   node.typeName + " copyability");
            Assert(header, "alignof(" + type + ") == " + std::to_string(kStructAlignment),
                   node.typeName + " alignment");
            Assert(header, "sizeof(" + type + ") == " + std::to_string(node.size),
                   node.typeName + " size");
            for (const auto& field : node.children)
            {
                const auto path = node.typeName + "." + field.fieldName;
                Assert(header,
                       "offsetof(" + type + ", " + field.fieldName +
                           ") == " + std::to_string(field.fieldOffset),
                       path + " offset");
                AssertType(header, field, "decltype(" + type + "::" + field.fieldName + ")", path);
            }
        }

        void AssertType(std::string& header, const LayoutNode& node, const std::string& type,
                        const std::string& path)
        {
            if (node.kind == LayoutKind::Array)
            {
                const auto element = "std::remove_extent_t<" + type + ">";
                Assert(header, "std::extent_v<" + type + "> == " + std::to_string(node.count),
                       path + " array extent");
                Assert(header, "sizeof(" + element + ") == " + std::to_string(node.stride),
                       path + " array element stride");
                AssertType(header, node.children.front(), element, path + "[]");
                return;
            }
            std::string expected;
            switch (node.kind)
            {
            case LayoutKind::Struct:
                expected = "::" + node.typeName;
                break;
            case LayoutKind::Scalar:
                expected = ScalarName(node.scalar);
                break;
            case LayoutKind::Vector:
                expected = "::origo::shader::SharedVector<" + ScalarName(node.scalar) + ", " +
                           std::to_string(node.columns) + ">";
                break;
            case LayoutKind::Matrix:
                expected = "::origo::shader::ColumnMajorFloat4x4";
                Assert(header,
                       "sizeof(std::remove_extent_t<decltype(" + expected +
                           "::columns)>) == " + std::to_string(node.stride),
                       path + " matrix column stride");
                break;
            case LayoutKind::Array:
                throw std::logic_error("Array handled separately");
            }
            Assert(header, "std::is_same_v<" + type + ", " + expected + ">", path + " field type");
            Assert(header, "sizeof(" + type + ") == " + std::to_string(node.size),
                   path + " field size");
            if (node.kind == LayoutKind::Struct)
            {
                AssertStruct(header, node);
            }
        }
    }

    void SharedLayout::Add(slang::ProgramLayout& program, std::string_view variant,
                           std::string_view profile)
    {
        const auto location = std::string(profile) + ", variant '" + std::string(variant) + "'";
        std::set<Key> keys;
        std::map<Key, Use> reflected;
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
            const Key key{name, usage};
            const auto description = name + " (" + std::string(UseName(usage)) + ")";
            try
            {
                auto node = Reflect(*element, name).node;
                const auto stride = usage == LayoutUse::StructuredBuffer
                                        ? FixedSize(element->getStride(), name)
                                        : 0;
                const auto [previous, inserted] = reflected.try_emplace(key);
                if (inserted)
                {
                    previous->second = {std::move(node), stride, location};
                }
                else
                {
                    if (auto difference = Difference(previous->second.layout, node, name))
                    {
                        throw std::runtime_error(*difference);
                    }
                    if (previous->second.recordStride != stride)
                    {
                        throw std::runtime_error(name + " record stride " +
                                                 std::to_string(previous->second.recordStride) +
                                                 " vs " + std::to_string(stride));
                    }
                }
                keys.insert(key);
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error("Shared layout " + description + " [" + location +
                                         "]: " + error.what());
            }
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
            auto difference = Difference(existing->second.layout, use.layout, key.first);
            if (!difference && existing->second.recordStride != use.recordStride)
            {
                difference = key.first + " record stride " +
                             std::to_string(existing->second.recordStride) + " vs " +
                             std::to_string(use.recordStride);
            }
            if (difference)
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
        hash.Number(1);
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

    void SharedLayout::AppendAssertions(std::string& header) const
    {
        for (const auto& [key, use] : m_Uses)
        {
            AssertStruct(header, use.layout);
            if (key.second == LayoutUse::StructuredBuffer)
            {
                Assert(header, "sizeof(::" + key.first + ") == " + std::to_string(use.recordStride),
                       key.first + " structured record stride");
            }
        }
    }
}
