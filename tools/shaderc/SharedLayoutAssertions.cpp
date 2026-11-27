#include "SharedLayout.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace origo::shaderc
{
    namespace
    {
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
            Assert(header, "alignof(" + type + ") == " + std::to_string(kSharedStructAlignment),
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

    bool SharedLayout::UsesUserTypes() const
    {
        return std::ranges::any_of(m_Uses, [](const auto& entry)
                                   { return entry.second.layout.kind == LayoutKind::Struct; });
    }

    void SharedLayout::AppendAssertions(std::string& header) const
    {
        for (const auto& [key, use] : m_Uses)
        {
            if (use.layout.kind == LayoutKind::Scalar)
            {
                Assert(header,
                       "sizeof(" + ScalarName(use.layout.scalar) +
                           ") == " + std::to_string(use.recordStride),
                       key.first + " structured record stride");
                continue;
            }
            AssertStruct(header, use.layout);
            if (key.second == LayoutUse::StructuredBuffer)
            {
                Assert(header, "sizeof(::" + key.first + ") == " + std::to_string(use.recordStride),
                       key.first + " structured record stride");
            }
        }
    }
}
