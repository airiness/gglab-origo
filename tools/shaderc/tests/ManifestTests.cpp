#include "Manifest.h"

#include <origo/core/Fnv1a.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo::shaderc;

    constexpr std::string_view kFirst = R"json({
        "namespace":"Tests::Toolchain",
        "programs":[
            {"name":"WriteBuffer","source":"WriteBuffer.slang","variants":{"Wide":{"WIDTH":"16","ACTIVE":"1"},"Boosted":{"BOOST":"1"}}},
            {"name":"Draw","source":"Triangle.slang"}
        ]
    })json";
    constexpr std::string_view kReordered = R"json({
        "programs":[
            {"source":"Triangle.slang","name":"Draw"},
            {"variants":{"Boosted":{"BOOST":"1"},"Wide":{"ACTIVE":"1","WIDTH":"16"}},"source":"WriteBuffer.slang","name":"WriteBuffer"}
        ],
        "namespace":"Tests::Toolchain"
    })json";
    constexpr std::uint64_t kWriteBufferId = 0xaafddd58ce63fdfcull;
    constexpr std::uint64_t kDefaultId = 0xf93164d137856c22ull;
    constexpr std::uint64_t kWideId = 0x4e2dc62573cae70eull;

    static_assert(
        []
        {
            constexpr std::array kPrefix{std::byte{0}, std::byte{0x80}, std::byte{0xff}};
            std::uint64_t hash = 0x123456789abcdef0ull;
            origo::core::AppendFnv1aBytes(hash, kPrefix);
            origo::core::AppendFnv1aLittleEndian64(hash, 0x0102030405060708ull);
            return hash == 0x261ac61fa11d871dull;
        }());

    void Require(bool condition, std::string_view description)
    {
        if (!condition)
        {
            std::cerr << description << '\n';
            std::exit(1);
        }
    }

    void ExpectError(const auto& operation, std::string_view diagnostic)
    {
        try
        {
            operation();
        }
        catch (const std::runtime_error& error)
        {
            if (std::string_view(error.what()).contains(diagnostic))
            {
                return;
            }
            std::cerr << error.what() << '\n';
        }
        Require(false, diagnostic);
    }

    void CheckIds()
    {
        ShaderIdRegistry first;
        ShaderIdRegistry second;
        const auto ordered = ParseManifest(kFirst, "programs.json", first);
        const auto shuffled = ParseManifest(kReordered, "other.json", second);
        for (const auto& program : ordered)
        {
            const auto match =
                std::ranges::find(shuffled, program.qualifiedName, &ShaderProgram::qualifiedName);
            Require(match != shuffled.end() && match->id == program.id &&
                        match->variants.size() == program.variants.size(),
                    "Reordering changed the set of program and variant IDs");
            for (std::size_t i = 0; i < program.variants.size(); ++i)
            {
                const auto& variant = program.variants[i];
                const auto& other = match->variants[i];
                Require(variant.name == other.name && variant.id == other.id &&
                            variant.macros == other.macros,
                        "Variant order or ID changed");
            }
        }
        const auto& write = ordered.front();
        Require(write.id == kWriteBufferId && write.variants.front().id == kDefaultId &&
                    write.variants.front().macros.empty() && write.variants.back().id == kWideId,
                "Stable ID encoding or implicit default changed");

        ExpectError([&] { ParseManifest(kReordered, "duplicate.json", first); },
                    "Duplicate shader name");
        ShaderIdRegistry collision;
        collision.Add(kWriteBufferId, "program:Other::Existing");
        ExpectError([&] { ParseManifest(kFirst, "collision.json", collision); },
                    "Shader ID collision");
    }

    void CheckInvalidManifest(std::string_view source, std::string_view diagnostic)
    {
        ShaderIdRegistry ids;
        ExpectError([&] { ParseManifest(source, "invalid.json", ids); }, diagnostic);
    }
}

int main()
{
    CheckIds();
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"One.slang","entryPoints":[]}]})",
        "entryPoints must be a nonempty array");
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"One.slang","entryPoints":[7]}]})",
        "Invalid entry point name");
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"One.slang","entryPoints":["first","last","first"]}]})",
        "Duplicate entry point 'first'");
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"One.slang"},{"name":"One","source":"Two.slang"}]})",
        "Duplicate shader name");
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"One.slang","variants":{"Boosted":{},"Boosted":{}}}]})",
        "Duplicate JSON key 'Boosted'");
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"One.slang","variants":{"Default":{}}}]})",
        "Invalid named variant 'Default'");
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"One.slang","variants":{"Wide":{"WIDTH":16}}}]})",
        "Invalid variant macro 'WIDTH'");
    CheckInvalidManifest(
        R"({"namespace":"Tests","programs":[{"name":"One","source":"../One.slang"}]})",
        "Program source must be a relative .slang path");
}
