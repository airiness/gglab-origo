#pragma once

#include <slang.h>

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace origo::shaderc
{
    enum class LayoutKind : std::uint64_t
    {
        Scalar = 1,
        Vector = 2,
        Matrix = 3,
        Array = 4,
        Struct = 5
    };

    enum class LayoutScalar : std::uint64_t
    {
        None = 0,
        Float = 1,
        Int = 2,
        Uint = 3
    };

    enum class LayoutUse : std::uint64_t
    {
        ConstantBuffer = 1,
        StructuredBuffer = 2
    };

    inline constexpr std::uint64_t kSharedStructAlignment = 16;
    [[nodiscard]] std::uint64_t GetSharedConstantSize(slang::TypeLayoutReflection& type,
                                                      const std::string& name);

    struct LayoutNode
    {
        LayoutKind kind{};
        LayoutScalar scalar{};
        std::string typeName;
        std::string fieldName;
        std::uint64_t fieldOffset{};
        std::uint64_t size{};
        std::uint64_t stride{};
        std::uint64_t rows{};
        std::uint64_t columns{};
        std::uint64_t count{};
        bool columnMajor{};
        std::vector<LayoutNode> children;
    };

    class SharedLayout
    {
    public:
        void Add(slang::ProgramLayout& layout, std::string_view variant, std::string_view profile,
                 const std::vector<std::string>& bindlessStructuredTypes = {});
        [[nodiscard]] bool UsesUserTypes() const;
        [[nodiscard]] std::uint64_t GetSignature() const;
        void AppendAssertions(std::string& header) const;

    private:
        using Key = std::pair<std::string, LayoutUse>;

        struct Use
        {
            LayoutNode layout;
            std::uint64_t recordStride;
            std::string origin;
        };

        struct Variant
        {
            std::set<Key> keys;
            std::string profile;
        };

        [[nodiscard]] static std::map<Key, Use>
        CollectUses(slang::ProgramLayout& program, const std::string& location,
                    const std::vector<std::string>& bindlessStructuredTypes);

        std::map<Key, Use> m_Uses;
        std::map<std::string, Variant, std::less<>> m_Variants;
    };
}
