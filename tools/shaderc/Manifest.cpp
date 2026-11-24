#include "Manifest.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>

namespace origo::shaderc
{
    namespace
    {
        namespace fs = std::filesystem;
        using Json = nlohmann::json;

        Json ParseJson(std::string_view text)
        {
            // The default JSON object parser would silently discard earlier duplicate keys.
            std::vector<std::set<std::string>> members;
            return Json::parse(text,
                               [&](int, Json::parse_event_t event, Json& value)
                               {
                                   if (event == Json::parse_event_t::object_start)
                                   {
                                       members.emplace_back();
                                   }
                                   else if (event == Json::parse_event_t::object_end)
                                   {
                                       members.pop_back();
                                   }
                                   else if (event == Json::parse_event_t::key)
                                   {
                                       const auto& key = value.get_ref<const std::string&>();
                                       if (!members.back().insert(key).second)
                                       {
                                           throw std::runtime_error("Duplicate JSON key '" + key +
                                                                    "'");
                                       }
                                   }
                                   return true;
                               });
        }

        void CheckFields(const Json& object, std::initializer_list<std::string_view> fields)
        {
            if (!object.is_object())
            {
                throw std::runtime_error("Expected a JSON object");
            }
            for (const auto& [field, value] : object.items())
            {
                if (std::ranges::find(fields, field) == fields.end())
                {
                    throw std::runtime_error("Unknown field '" + field + "'");
                }
            }
        }

        bool IsPascalIdentifier(std::string_view name)
        {
            return IsIdentifier(name) && name.front() >= 'A' && name.front() <= 'Z' &&
                   name.find("__") == std::string_view::npos;
        }

        bool IsNamespace(std::string_view name)
        {
            for (;;)
            {
                const auto separator = name.find("::");
                if (!IsPascalIdentifier(name.substr(0, separator)))
                {
                    return false;
                }
                if (separator == std::string_view::npos)
                {
                    return true;
                }
                name.remove_prefix(separator + 2);
            }
        }

        std::uint64_t StableId(std::string_view name)
        {
            std::uint64_t id = 14695981039346656037ull;
            for (const auto ch : name)
            {
                id = (id ^ static_cast<unsigned char>(ch)) * 1099511628211ull;
            }
            return id;
        }

        ShaderVariant MakeVariant(const ShaderProgram& program, std::string_view name,
                                  ShaderIdRegistry& ids)
        {
            const std::string qualifiedName =
                "variant:" + program.qualifiedName + "::" + std::string(name);
            const auto id = StableId(qualifiedName);
            ids.Add(id, qualifiedName);
            return {std::string(name), id, {}};
        }

        ShaderProgram ParseProgram(const Json& object, const std::string& nameSpace,
                                   const fs::path& origin, ShaderIdRegistry& ids)
        {
            CheckFields(object, {"name", "source", "variants"});
            auto name = object.at("name").get<std::string>();
            if (!IsPascalIdentifier(name))
            {
                throw std::runtime_error("Invalid program name '" + name + "'");
            }
            const auto source = object.at("source").get<std::string>();
            const fs::path relative(std::u8string(source.begin(), source.end()));
            if (relative.has_root_path() || relative.extension() != ".slang" ||
                source.find_first_of(":\\;\r\n") != std::string::npos || source.contains("$<") ||
                source.find('\0') != std::string::npos ||
                std::ranges::find(relative, fs::path("..")) != relative.end())
            {
                throw std::runtime_error("Program source must be a relative .slang path");
            }
            const auto qualified = nameSpace + "::" + name;
            const auto idName = "program:" + qualified;
            const auto id = StableId(idName);
            ids.Add(id, idName);
            ShaderProgram program{std::move(name),
                                  nameSpace,
                                  qualified,
                                  fs::absolute(origin.parent_path() / relative).lexically_normal(),
                                  id,
                                  {}};
            program.variants.push_back(MakeVariant(program, "default", ids));
            const auto variants = object.find("variants");
            if (variants != object.end())
            {
                if (!variants->is_object())
                {
                    throw std::runtime_error("Expected named variants to be a JSON object");
                }
                for (const auto& [variantName, macros] : variants->items())
                {
                    if (!IsPascalIdentifier(variantName) || variantName == "Default" ||
                        !macros.is_object())
                    {
                        throw std::runtime_error("Invalid named variant '" + variantName + "'");
                    }
                    auto& variant =
                        program.variants.emplace_back(MakeVariant(program, variantName, ids));
                    for (const auto& [macro, value] : macros.items())
                    {
                        if (!IsIdentifier(macro) || !value.is_string())
                        {
                            throw std::runtime_error("Invalid variant macro '" + macro + "'");
                        }
                        auto text = value.get<std::string>();
                        if (text.find_first_of("\r\n") != std::string::npos ||
                            text.find('\0') != std::string::npos)
                        {
                            throw std::runtime_error("Invalid single-line macro value for '" +
                                                     macro + "'");
                        }
                        variant.macros.emplace(macro, std::move(text));
                    }
                }
            }
            return program;
        }
    }

    bool IsIdentifier(std::string_view name)
    {
        constexpr std::string_view letters =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_";
        constexpr std::string_view characters =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789";
        return !name.empty() && letters.contains(name.front()) &&
               name.find_first_not_of(characters) == std::string_view::npos;
    }

    void ShaderIdRegistry::Add(std::uint64_t id, std::string_view qualifiedName)
    {
        const auto [position, inserted] = m_Names.try_emplace(id, qualifiedName);
        if (!inserted)
        {
            if (position->second == qualifiedName)
            {
                throw std::runtime_error("Duplicate shader name '" + std::string(qualifiedName) +
                                         "'");
            }
            throw std::runtime_error("Shader ID collision between '" + position->second +
                                     "' and '" + std::string(qualifiedName) + "'");
        }
    }

    std::vector<ShaderProgram> ParseManifest(std::string_view json, const fs::path& origin,
                                             ShaderIdRegistry& ids)
    {
        try
        {
            const auto manifest = ParseJson(json);
            CheckFields(manifest, {"namespace", "programs"});
            const auto nameSpace = manifest.at("namespace").get<std::string>();
            if (!IsNamespace(nameSpace) || !manifest.at("programs").is_array())
            {
                throw std::runtime_error("Expected a PascalCase namespace and a programs array");
            }
            std::vector<ShaderProgram> programs;
            for (const auto& object : manifest.at("programs"))
            {
                programs.push_back(ParseProgram(object, nameSpace, origin, ids));
            }
            return programs;
        }
        catch (const std::exception& error)
        {
            throw std::runtime_error(origin.string() + ": " + error.what());
        }
    }

    std::vector<ShaderProgram> LoadManifests(std::span<const fs::path> manifests)
    {
        ShaderIdRegistry ids;
        std::vector<ShaderProgram> programs;
        for (const auto& path : manifests)
        {
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                throw std::runtime_error("Cannot open shader manifest " + path.string());
            }
            const std::string text{std::istreambuf_iterator<char>{stream},
                                   std::istreambuf_iterator<char>{}};
            auto parsed = ParseManifest(text, path, ids);
            programs.insert(programs.end(), std::make_move_iterator(parsed.begin()),
                            std::make_move_iterator(parsed.end()));
        }
        return programs;
    }
}
