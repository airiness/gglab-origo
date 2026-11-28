#include "Manifest.h"

#include "Fnv1a.h"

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
            std::uint64_t id = kFnv1aOffsetBasis;
            for (const auto ch : name)
            {
                AppendFnv1aByte(id, static_cast<unsigned char>(ch));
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

        fs::path RelativeFile(std::string_view text)
        {
            const fs::path path(std::u8string(text.begin(), text.end()));
            if (path.has_root_path() ||
                text.find_first_of(":\\;\"\r\n") != std::string_view::npos || text.contains("$<") ||
                text.find('\0') != std::string_view::npos ||
                std::ranges::find(path, fs::path("..")) != path.end())
            {
                return {};
            }
            return path;
        }

        ShaderProgram ParseProgram(const Json& object, const std::string& nameSpace,
                                   const fs::path& origin, ShaderIdRegistry& ids)
        {
            CheckFields(object, {"name", "source", "entryPoints", "variants", "sharedHeaders",
                                 "binding", "bindlessStructuredTypes"});
            auto name = object.at("name").get<std::string>();
            if (!IsPascalIdentifier(name))
            {
                throw std::runtime_error("Invalid program name '" + name + "'");
            }
            const auto source = object.at("source").get<std::string>();
            const auto relative = RelativeFile(source);
            if (relative.extension() != ".slang")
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
                                  {},
                                  {},
                                  {}};
            if (const auto entries = object.find("entryPoints"); entries != object.end())
            {
                if (!entries->is_array() || entries->empty())
                {
                    throw std::runtime_error("entryPoints must be a nonempty array in program '" +
                                             qualified + "'");
                }
                for (const auto& value : *entries)
                {
                    if (!value.is_string() || !IsIdentifier(value.get_ref<const std::string&>()))
                    {
                        throw std::runtime_error("Invalid entry point name in program '" +
                                                 qualified + "'");
                    }
                    program.entryPoints.push_back(value.get<std::string>());
                }
                std::ranges::sort(program.entryPoints);
                const auto duplicate = std::ranges::adjacent_find(program.entryPoints);
                if (duplicate != program.entryPoints.end())
                {
                    throw std::runtime_error("Duplicate entry point '" + *duplicate +
                                             "' in program '" + qualified + "'");
                }
            }
            if (const auto binding = object.find("binding"); binding != object.end())
            {
                if (*binding != "bindless")
                {
                    throw std::runtime_error("Expected binding to be 'bindless'");
                }
                program.bindless = true;
            }
            if (const auto types = object.find("bindlessStructuredTypes"); types != object.end())
            {
                if (!program.bindless || !types->is_array())
                {
                    throw std::runtime_error(
                        "bindlessStructuredTypes requires bindless and an array of types");
                }
                for (const auto& value : *types)
                {
                    auto type = value.get<std::string>();
                    std::string_view rest = type;
                    for (;;)
                    {
                        const auto separator = rest.find("::");
                        if (!IsIdentifier(rest.substr(0, separator)))
                        {
                            throw std::runtime_error("Invalid bindless structured type '" + type +
                                                     "'");
                        }
                        if (separator == std::string_view::npos)
                        {
                            break;
                        }
                        rest.remove_prefix(separator + 2);
                    }
                    auto& names = program.bindlessStructuredTypes;
                    if (std::ranges::find(names, type) != names.end())
                    {
                        throw std::runtime_error("Duplicate bindless structured type '" + type +
                                                 "'");
                    }
                    names.push_back(std::move(type));
                }
            }
            if (const auto headers = object.find("sharedHeaders"); headers != object.end())
            {
                if (!headers->is_array())
                {
                    throw std::runtime_error("Expected sharedHeaders to be a JSON array");
                }
                for (const auto& value : *headers)
                {
                    auto includeName = value.get<std::string>();
                    const auto header = RelativeFile(includeName);
                    if (header.extension() != ".h" && header.extension() != ".hpp")
                    {
                        throw std::runtime_error(
                            "Shared header must be a relative .h or .hpp path");
                    }
                    program.sharedHeaders.push_back(
                        {std::move(includeName),
                         fs::absolute(origin.parent_path() / header).lexically_normal()});
                }
            }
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
