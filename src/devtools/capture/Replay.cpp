#include "Replay.h"

#include "Archive.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string_view>

namespace origo::capture::detail
{
    namespace
    {
        using Path = std::filesystem::path;
        constexpr char kSchema[] = "origo.replay/1";
        constexpr unsigned kCourtyardMaps = 25;

        struct ReplayCase
        {
            std::string_view id;
            unsigned version;
            std::string_view start;
            std::string_view inputName;
            std::string_view inputDigest;
            Json dependencies;
            Json observations;
            Json cutoff;
            std::string_view criterion;
            Json allowed;
            Json capabilities;
        };

        // These are protocol identities, never executable names or paths from an input file.
        const auto& Registry()
        {
            static const std::array cases{
                ReplayCase{"offscreen-clear",
                           1,
                           "empty-target",
                           "red-cyan.json",
                           kClearRecipeDigest,
                           {"rhi-readback/1"},
                           {{"capture", "color"}},
                           {{"domain", "clear-submission"}, {"count", 2u}},
                           "rgba8-exact/1",
                           {"configuration"},
                           {"color-readback"}},
                ReplayCase{"independent-graph",
                           1,
                           "empty-graph-history",
                           "quadrants-clear.json",
                           "0ccafc963feee4c1388ff097d3a25b74ea60cb08e53aad032c47dd0f18d4678d",
                           {"graph-runner/1", "composite-shaders/1"},
                           {{"capture", "graph-snapshots"}, {"timing", "graphs-and-first-clear"}},
                           {{"domain", "primary-submission"}, {"count", 2u}},
                           "quadrants-and-clear/1",
                           {"configuration"},
                           {"color-readback", "graph-timing", "selected-pass-timing"}},
                ReplayCase{"viewer-courtyard",
                           1,
                           "fresh-courtyard",
                           "reverse.json",
                           "b40818fa70281d591deaae8c4f5e1b5a5ddef797b77bda2402fcc8361ee9f962",
                           {"viewer/1", "scene-shaders/1"},
                           {{"capture", "color"},
                            {"graphs", "scene-and-output"},
                            {"inspection", "statistics"}},
                           {{"domain", "scene-publication"}, {"count", 2u}},
                           "courtyard-color-and-work/1",
                           {"configuration", "capacity", "inspection"},
                           {"color-readback", "graph-diagnostics", "work-statistics"}},
                ReplayCase{"viewer-measurement",
                           1,
                           "fresh-courtyard",
                           "overview.json",
                           "f375e2f331aca0396f9ad1c290d2ea46f1b51e47982c6b4445f0274180f6f944",
                           {"viewer/1", "scene-shaders/1", "profiler/1"},
                           {{"mode", "all"}, {"inspection", "statistics"}},
                           {{"domain", "measurement-member"}, {"count", 300u}},
                           "frozen-measurement/1",
                           {"configuration"},
                           {"work-statistics", "graph-timing", "pass-timing"}}};
            return cases;
        }

        struct Rejection
        {
            std::string code;
            std::string field;
        };

        void Require(bool ok, std::string_view code, std::string_view field)
        {
            if (!ok)
            {
                throw Rejection{std::string(code), std::string(field)};
            }
        }

        void Fields(const Json& object, std::string_view path,
                    std::initializer_list<std::string_view> keys)
        {
            Require(object.is_object(), "expected-object", path);
            for (const auto key : keys)
            {
                if (!object.contains(key))
                {
                    throw Rejection{"missing-field", std::string(path) + "." + std::string(key)};
                }
            }
            Require(object.size() == keys.size(), "unexpected-field", path);
        }

        std::string ReadBytes(const Path& file, std::string_view field)
        {
            std::error_code error;
            const auto status = std::filesystem::symlink_status(file, error);
            Require(status.type() != std::filesystem::file_type::not_found, "missing-file", field);
            try
            {
                return ReadFileBytes(file, FileRole::Metadata);
            }
            catch (const std::exception&)
            {
                throw Rejection{"invalid-file", std::string(field)};
            }
        }

        Json Document(std::string_view bytes, std::string_view field)
        {
            try
            {
                return Parse(bytes);
            }
            catch (const std::exception&)
            {
                throw Rejection{"invalid-json", std::string(field)};
            }
        }

        bool Contains(const Json& values, const Json& value)
        {
            return std::ranges::find(values, value) != values.end();
        }

        void Names(const Json& values, std::string_view field)
        {
            Require(values.is_array(), "expected-array", field);
            std::set<std::string_view> seen;
            for (const auto& item : values)
            {
                Require(item.is_string(), "invalid-name", field);
                const auto& name = item.get_ref<const std::string&>();
                Require(!name.empty() &&
                            name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-/") ==
                                std::string::npos &&
                            seen.insert(name).second,
                        "invalid-name", field);
            }
        }

        bool IsConfiguration(const Json& value)
        {
            return value == "Debug" || value == "Develop" || value == "Release";
        }

        bool IsAdapter(std::string_view id, bool vulkan)
        {
            // Use canonical lower-case IDs so the two declarations compare byte-for-byte.
            constexpr std::string_view hex = "0123456789abcdef";
            constexpr std::string_view luid = "luid:";
            constexpr std::size_t luidBytes = 8;
            constexpr std::string_view uuid = "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx";
            if (id.starts_with(luid))
            {
                id.remove_prefix(luid.size());
                return id.size() == 2 * luidBytes &&
                       id.find_first_not_of(hex) == std::string_view::npos;
            }
            if (!vulkan || id.size() != uuid.size())
            {
                return false;
            }
            for (std::size_t i = 0; i < id.size(); ++i)
            {
                const bool separator = uuid[i] == '-';
                if (separator ? id[i] != '-' : hex.find(id[i]) == std::string_view::npos)
                {
                    return false;
                }
            }
            return true;
        }

        void Conditions(const ReplayCase& entry, const Json& conditions)
        {
            Fields(conditions, "conditions",
                   {"backend", "adapter", "configuration", "binding", "fallback"});
            const bool vulkan = conditions.at("backend") == "vulkan";
            Require(vulkan || conditions.at("backend") == "d3d12", "unsupported-backend",
                    "conditions.backend");
            const auto& adapter = conditions.at("adapter");
            Require(adapter.is_string() && IsAdapter(adapter.get_ref<const std::string&>(), vulkan),
                    "invalid-adapter", "conditions.adapter");
            Require(IsConfiguration(conditions.at("configuration")), "unsupported-configuration",
                    "conditions.configuration");
            const auto binding = entry.id == "offscreen-clear" ? "none"
                                 : vulkan                      ? "VulkanMutableV1"
                                                               : "D3d12DirectV1";
            Require(conditions.at("binding") == binding, "incompatible", "conditions.binding");
            Require(conditions.at("fallback") == "none", "unsupported-fallback",
                    "conditions.fallback");
        }

        Json Baseline(const ReplayCase& entry)
        {
            return {{"schema", kSchema},
                    {"case", entry.id},
                    {"caseVersion", entry.version},
                    {"start", entry.start},
                    {"inputSha256", entry.inputDigest},
                    {"dependencies", entry.dependencies},
                    {"observations", entry.observations},
                    {"cutoff", entry.cutoff},
                    {"criterion", entry.criterion},
                    {"allow", entry.allowed},
                    {"mode", "original"},
                    {"overrides", Json::object()}};
        }

        const ReplayCase& Lookup(const Json& recipe)
        {
            Require(recipe.is_object() && recipe.contains("schema") &&
                        recipe.at("schema") == kSchema,
                    "unsupported-version", "schema");
            Fields(recipe, "recipe",
                   {"schema", "case", "caseVersion", "start", "inputSha256", "dependencies",
                    "conditions", "observations", "cutoff", "criterion", "allow", "mode",
                    "overrides"});
            const auto& cases = Registry();
            const auto& id = recipe.at("case");
            Require(id.is_string(), "unknown-case", "case");
            const auto found =
                std::ranges::find(cases, id.get_ref<const std::string&>(), &ReplayCase::id);
            Require(found != cases.end(), "unknown-case", "case");
            const auto& version = recipe.at("caseVersion");
            Require(version.is_number_unsigned() && version == found->version,
                    "unsupported-version", "caseVersion");
            const auto baseline = Baseline(*found);
            for (const auto field : {"start", "dependencies", "criterion", "cutoff"})
            {
                Require(recipe.at(field) == baseline.at(field), "incompatible", field);
            }
            // JSON compares integral floating-point values equal to their integer counterparts.
            Require(recipe.at("cutoff").at("count").is_number_unsigned(), "incompatible",
                    "cutoff.count");
            auto observations = found->observations;
            if (found->id == "viewer-courtyard" &&
                recipe.at("observations").contains("inspection") &&
                recipe.at("observations").at("inspection") == "detailed")
            {
                observations["inspection"] = "detailed";
            }
            Require(recipe.at("observations") == observations, "incompatible", "observations");
            Conditions(*found, recipe.at("conditions"));
            return *found;
        }

        Json Resolve(const ReplayCase& entry, const Json& recipe, const Json& input)
        {
            const auto& allowed = recipe.at("allow");
            Names(allowed, "allow");
            for (const auto& name : allowed)
            {
                Require(Contains(entry.allowed, name), "unsupported-override", "allow");
            }
            const auto& changes = recipe.at("overrides");
            const auto& mode = recipe.at("mode");
            Require(changes.is_object(), "expected-object", "overrides");
            Require(mode == "original" || mode == "diagnostic" || mode == "variant",
                    "unsupported-mode", "mode");
            Require((mode == "original") == changes.empty(), "mode-mismatch", "overrides");
            auto conditions = recipe.at("conditions");
            auto observations = recipe.at("observations");
            auto parameters = input;
            for (const auto& [key, value] : changes.items())
            {
                Require(Contains(allowed, key), "undeclared-override", "overrides");
                if (key == "inspection")
                {
                    Require(mode == "diagnostic" && observations.at(key) == "statistics" &&
                                value == "detailed",
                            "invalid-override", "overrides.inspection");
                    observations[key] = value;
                }
                else if (key == "capacity")
                {
                    Require(mode == "variant" && value.is_number_unsigned() &&
                                value.get<std::uint64_t>() <= kCourtyardMaps &&
                                value != parameters.at(key),
                            "invalid-override", "overrides.capacity");
                    parameters[key] = value;
                }
                else
                {
                    Require(key == "configuration" && mode == "variant" && IsConfiguration(value) &&
                                value != conditions.at(key),
                            "invalid-override", "overrides.configuration");
                    conditions[key] = value;
                }
            }

            auto capabilities = entry.capabilities;
            if (entry.id == "viewer-courtyard" && observations.at("inspection") == "detailed")
            {
                capabilities.push_back("work-detailed");
            }
            return {{"conditions", conditions},
                    {"parameters", parameters},
                    {"observations", observations},
                    {"capabilities", capabilities}};
        }

        void CheckEnvironment(const Json& env, const Json& plan, const ReplayCase& entry)
        {
            Fields(env, "environment", {"schema", "conditions", "dependencies", "capabilities"});
            Require(env.at("schema") == "origo.replay-environment/1", "unsupported-version",
                    "environment.schema");
            const auto& actual = env.at("conditions");
            Fields(actual, "environment.conditions",
                   {"backend", "adapter", "configuration", "binding", "fallback"});
            for (const auto& [key, value] : plan.at("conditions").items())
            {
                Require(actual.at(key) == value, "incompatible", "environment.conditions." + key);
            }
            const auto& dependencies = env.at("dependencies");
            Names(dependencies, "environment.dependencies");
            for (const auto& name : entry.dependencies)
            {
                Require(Contains(dependencies, name), "missing-dependency",
                        name.get_ref<const std::string&>());
            }
            const auto& capabilities = env.at("capabilities");
            Names(capabilities, "environment.capabilities");
            for (const auto& name : plan.at("capabilities"))
            {
                Require(Contains(capabilities, name), "missing-capability",
                        name.get_ref<const std::string&>());
            }
        }
    }

    std::string ListReplayCases()
    {
        Json cases = Json::array();
        for (const auto& entry : Registry())
        {
            cases.push_back({{"inputName", entry.inputName},
                             {"template", Baseline(entry)},
                             {"capabilities", entry.capabilities}});
        }
        return Json{{"schema", "origo.replay-cases/1"}, {"cases", cases}}.dump();
    }

    RecipeCheck CheckReplayRecipe(const Path& recipe, const Path& input,
                                  const std::optional<Path>& environment)
    {
        Json report{{"schema", "origo.replay-check/1"}, {"execution", "not-started"}};
        try
        {
            const auto source = ReadBytes(recipe, "recipe");
            const auto request = Document(source, "recipe");
            const auto& entry = Lookup(request);
            const auto bytes = ReadBytes(input, "input");
            const auto digest = Sha256(bytes);
            Require(request.at("inputSha256") == digest, "digest-mismatch", "inputSha256");
            // An edited input with a new matching digest still needs a registered fixture.
            Require(digest == entry.inputDigest, "incompatible", "input");
            const auto plan = Resolve(entry, request, Document(bytes, "input"));
            if (environment)
            {
                const auto declared = ReadBytes(*environment, "environment");
                CheckEnvironment(Document(declared, "environment"), plan, entry);
                report["environmentSha256"] = Sha256(declared);
            }
            report["environment"] = environment ? "matched-declaration" : "not-checked";
            report["recipeSha256"] = Sha256(source);
            report["recipe"] = request;
            report["plan"] = plan;
            report["status"] = "valid";
            return {true, report.dump()};
        }
        catch (const Rejection& error)
        {
            report["status"] = "rejected";
            report["code"] = error.code;
            report["field"] = error.field;
            return {false, report.dump()};
        }
    }
}
